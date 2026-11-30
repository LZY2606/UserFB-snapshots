/*
Regression tests for the seekable RIFF PCM16/PCM24 "PEAK" chunk writer added to dr_wav.

The tests drive the existing streaming write entry points through a hand-rolled in-memory
writer, independently reconstruct the expected little-endian PEAK chunk, and compare it against
the bytes actually emitted together with the RIFF and data chunk sizes. A normal dr_wav reader is
then used to verify the PCM samples and frame counts round-trip.

There is no main() in this file: task_review/driver.c supplies one and runs the cases registered
in task_cases below.
*/
#define DR_WAV_IMPLEMENTATION
#include "dr_wav.h"

#include "task_review/check.h"

#include <string.h>

#define TEST_TIMESTAMP   0x01234567u
#define TEST_SAMPLE_RATE 48000u

/* A growable byte buffer with the dr_wav write/seek callback pair on top. */
typedef struct
{
    drwav_uint8* data;
    size_t size;
    size_t capacity;
    size_t cursor;
} mem_writer;

static void mem_writer_reset(mem_writer* m)
{
    free(m->data);
    m->data = NULL;
    m->size = 0;
    m->capacity = 0;
    m->cursor = 0;
}

static size_t mem_on_write(void* pUserData, const void* pData, size_t bytesToWrite)
{
    mem_writer* m = (mem_writer*)pUserData;

    if (m->cursor + bytesToWrite > m->capacity) {
        size_t newCapacity = (m->capacity == 0) ? 256 : m->capacity;
        void* newData;

        while (newCapacity < m->cursor + bytesToWrite) {
            newCapacity *= 2;
        }

        newData = realloc(m->data, newCapacity);
        if (newData == NULL) {
            return 0;
        }

        m->data = (drwav_uint8*)newData;
        m->capacity = newCapacity;
    }

    memcpy(m->data + m->cursor, pData, bytesToWrite);
    m->cursor += bytesToWrite;
    if (m->cursor > m->size) {
        m->size = m->cursor;
    }

    return bytesToWrite;
}

static drwav_bool32 mem_on_seek(void* pUserData, int offset, drwav_seek_origin origin)
{
    mem_writer* m = (mem_writer*)pUserData;
    drwav_int64 target;

    if (origin == DRWAV_SEEK_SET) {
        target = (drwav_int64)offset;
    } else if (origin == DRWAV_SEEK_CUR) {
        target = (drwav_int64)m->cursor + offset;
    } else {
        target = (drwav_int64)m->size + offset;
    }

    if (target < 0 || (size_t)target > m->size) {
        return DRWAV_FALSE;
    }

    m->cursor = (size_t)target;
    return DRWAV_TRUE;
}

/* A writer that fails permanently once it has accepted failAfterBytes in total. */
typedef struct
{
    mem_writer base;
    size_t failAfterBytes;
    drwav_bool32 armed;
} fault_writer;

static size_t fault_on_write(void* pUserData, const void* pData, size_t bytesToWrite)
{
    fault_writer* f = (fault_writer*)pUserData;
    size_t acceptedSoFar = f->base.size;
    size_t allowed;

    if (!f->armed || acceptedSoFar >= f->failAfterBytes) {
        return 0;
    }

    allowed = f->failAfterBytes - acceptedSoFar;
    if (bytesToWrite > allowed) {
        bytesToWrite = allowed;
    }

    return mem_on_write(&f->base, pData, bytesToWrite);
}

static drwav_bool32 fault_on_seek(void* pUserData, int offset, drwav_seek_origin origin)
{
    fault_writer* f = (fault_writer*)pUserData;
    return mem_on_seek(&f->base, offset, origin);
}

/* A writer that only accepts up to maxBytesPerCall bytes per call while armed (the PCM phase). */
typedef struct
{
    mem_writer base;
    size_t maxBytesPerCall;
    drwav_bool32 armed;
} chunk_writer;

static size_t chunk_on_write(void* pUserData, const void* pData, size_t bytesToWrite)
{
    chunk_writer* c = (chunk_writer*)pUserData;
    if (c->armed && bytesToWrite > c->maxBytesPerCall) {
        bytesToWrite = c->maxBytesPerCall;
    }
    return mem_on_write(&c->base, pData, bytesToWrite);
}

static drwav_bool32 chunk_on_seek(void* pUserData, int offset, drwav_seek_origin origin)
{
    chunk_writer* c = (chunk_writer*)pUserData;
    return mem_on_seek(&c->base, offset, origin);
}

/* A seekable memory writer whose seek callback can be disabled to simulate a back-fill failure. */
typedef struct
{
    mem_writer base;
    drwav_bool32 seekFails;
} seekfail_writer;

static size_t seekfail_on_write(void* pUserData, const void* pData, size_t bytesToWrite)
{
    seekfail_writer* s = (seekfail_writer*)pUserData;
    return mem_on_write(&s->base, pData, bytesToWrite);
}

static drwav_bool32 seekfail_on_seek(void* pUserData, int offset, drwav_seek_origin origin)
{
    seekfail_writer* s = (seekfail_writer*)pUserData;
    if (s->seekFails) {
        return DRWAV_FALSE;
    }
    return mem_on_seek(&s->base, offset, origin);
}

static drwav_uint32 read_le_u32(const drwav_uint8* p)
{
    return (drwav_uint32)p[0] | ((drwav_uint32)p[1] << 8) | ((drwav_uint32)p[2] << 16) | ((drwav_uint32)p[3] << 24);
}

static drwav_uint32 f32_to_bits(float value)
{
    drwav_uint32 bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

/* Returns the offset of a four-character chunk ID, or the buffer length if it is absent. */
static size_t find_fourcc(const mem_writer* m, const char* id)
{
    size_t i;

    for (i = 0; i + 4 <= m->size; ++i) {
        if (memcmp(m->data + i, id, 4) == 0) {
            return i;
        }
    }

    return m->size;
}

/*
Locates the PEAK chunk the same way a downstream RIFF parser would and validates its layout.
Returns the byte offset of the "PEAK" ID and fills the parsed fields through the out parameters.
*/
static size_t parse_peak_chunk(const mem_writer* m, drwav_uint32 channels, drwav_uint32* outTimestamp,
                               float outPeak[8], drwav_uint32 outFrame[8])
{
    size_t pos = find_fourcc(m, "PEAK");
    drwav_uint32 chunkSize;
    drwav_uint32 version;
    drwav_uint32 channel;

    TASK_CHECK(pos + 8 <= m->size);
    chunkSize = read_le_u32(m->data + pos + 4);
    TASK_CHECK(chunkSize == 8 + (channels * 8));

    version = read_le_u32(m->data + pos + 8);
    TASK_CHECK(version == 1u);
    *outTimestamp = read_le_u32(m->data + pos + 12);

    TASK_CHECK(pos + 8 + chunkSize <= m->size);

    for (channel = 0; channel < channels; ++channel) {
        const drwav_uint8* record = m->data + pos + 16 + (channel * 8);
        drwav_uint32 bits = read_le_u32(record);
        memcpy(&outPeak[channel], &bits, sizeof(bits));
        outFrame[channel] = read_le_u32(record + 4);
    }

    return pos;
}

/* Independently builds the PEAK chunk body the library ought to have written. */
static void build_expected_peak(drwav_uint32 channels, drwav_uint32 timestamp,
                                const float expectedPeak[8], const drwav_uint32 expectedFrame[8],
                                drwav_uint8 out[128])
{
    drwav_uint32 chunkSize = 8 + (channels * 8);
    drwav_uint32 channel;
    size_t pos = 0;

    memcpy(out + pos, "PEAK", 4); pos += 4;
    out[pos++] = (drwav_uint8)(chunkSize);
    out[pos++] = (drwav_uint8)(chunkSize >> 8);
    out[pos++] = (drwav_uint8)(chunkSize >> 16);
    out[pos++] = (drwav_uint8)(chunkSize >> 24);

    out[pos++] = 1; out[pos++] = 0; out[pos++] = 0; out[pos++] = 0;             /* version 1 */
    out[pos++] = (drwav_uint8)(timestamp);
    out[pos++] = (drwav_uint8)(timestamp >> 8);
    out[pos++] = (drwav_uint8)(timestamp >> 16);
    out[pos++] = (drwav_uint8)(timestamp >> 24);

    for (channel = 0; channel < channels; ++channel) {
        drwav_uint32 peakBits = f32_to_bits(expectedPeak[channel]);
        drwav_uint32 frame = expectedFrame[channel];

        out[pos++] = (drwav_uint8)(peakBits);
        out[pos++] = (drwav_uint8)(peakBits >> 8);
        out[pos++] = (drwav_uint8)(peakBits >> 16);
        out[pos++] = (drwav_uint8)(peakBits >> 24);
        out[pos++] = (drwav_uint8)(frame);
        out[pos++] = (drwav_uint8)(frame >> 8);
        out[pos++] = (drwav_uint8)(frame >> 16);
        out[pos++] = (drwav_uint8)(frame >> 24);
    }
}

static drwav_data_format make_format(drwav_container container, drwav_uint16 channels, drwav_uint16 bitsPerSample)
{
    drwav_data_format format;
    format.container = container;
    format.format = DR_WAVE_FORMAT_PCM;
    format.channels = channels;
    format.sampleRate = TEST_SAMPLE_RATE;
    format.bitsPerSample = bitsPerSample;
    return format;
}

/* normal: stereo PCM16 with different left/right peak positions and an equal-magnitude tie. */
static int case_stereo_s16_peaks(void)
{
    mem_writer mem;
    drwav wav;
    drwav_data_format format = make_format(drwav_container_riff, 2, 16);
    const drwav_int16 frames[5][2] = {
        {    0,    0},
        {  100,  -50},
        { -200,  150},
        {  200, -200},   /* Left channel ties frame 2; the earlier frame must win. */
        {   50,  300}    /* Right channel peak lands later than the left one. */
    };
    const drwav_uint32 dataBytes = sizeof(frames);
    const drwav_uint32 peakChunkBytes = 8 + 8 + (2 * 8);
    const drwav_uint32 expectedRiffSize = 4 + 24 + 8 + dataBytes + peakChunkBytes; /* No padding: 20 is even. */
    drwav_uint32 timestamp;
    float peak[8];
    drwav_uint32 peakFrame[8];
    float expectedPeak[8];
    drwav_uint32 expectedFrame[8];
    drwav_uint8 expectedChunk[128];
    size_t peakPos;
    drwav reader;
    drwav_int16 readBack[5 * 2];
    drwav_uint64 framesRead;

    memset(&mem, 0, sizeof(mem));

    TASK_CHECK(drwav_init_write_with_peak(&wav, &format, TEST_TIMESTAMP, mem_on_write, mem_on_seek, &mem, NULL, NULL, 0));
    TASK_CHECK(drwav_write_pcm_frames(&wav, 5, frames) == 5);
    TASK_CHECK(drwav_uninit(&wav) == DRWAV_SUCCESS);

    /* Outer RIFF size covers the PEAK chunk; the data size must not. */
    TASK_CHECK(memcmp(mem.data, "RIFF", 4) == 0);
    TASK_CHECK(read_le_u32(mem.data + 4) == expectedRiffSize);
    TASK_CHECK(mem.size == 8 + expectedRiffSize);
    TASK_CHECK(read_le_u32(mem.data + 40) == dataBytes);

    peakPos = parse_peak_chunk(&mem, 2, &timestamp, peak, peakFrame);
    TASK_CHECK(timestamp == TEST_TIMESTAMP);

    expectedPeak[0] = 200.0f / 32768.0f; expectedFrame[0] = 2;
    expectedPeak[1] = 300.0f / 32768.0f; expectedFrame[1] = 4;
    TASK_CHECK(f32_to_bits(peak[0]) == f32_to_bits(expectedPeak[0]));
    TASK_CHECK(f32_to_bits(peak[1]) == f32_to_bits(expectedPeak[1]));
    TASK_CHECK(peakFrame[0] == 2);
    TASK_CHECK(peakFrame[1] == 4);

    build_expected_peak(2, TEST_TIMESTAMP, expectedPeak, expectedFrame, expectedChunk);
    TASK_CHECK(memcmp(mem.data + peakPos, expectedChunk, peakChunkBytes) == 0);

    /* Round-trip through the ordinary reader entry point. */
    TASK_CHECK(drwav_init_memory(&reader, mem.data, mem.size, NULL));
    TASK_CHECK(reader.channels == 2);
    TASK_CHECK(reader.bitsPerSample == 16);
    TASK_CHECK(reader.totalPCMFrameCount == 5);
    framesRead = drwav_read_pcm_frames_s16(&reader, 5, readBack);
    TASK_CHECK(framesRead == 5);
    TASK_CHECK(memcmp(readBack, frames, sizeof(frames)) == 0);
    drwav_uninit(&reader);

    mem_writer_reset(&mem);
    return 0;
}

/* normal: mono PCM16 where the same magnitude repeats; the earliest frame is retained. */
static int case_equal_magnitude_keeps_earliest(void)
{
    mem_writer mem;
    drwav wav;
    drwav_data_format format = make_format(drwav_container_riff, 1, 16);
    const drwav_int16 frames[4] = { 100, -100, 100, -100 };
    drwav_uint32 timestamp;
    float peak[8];
    drwav_uint32 peakFrame[8];

    memset(&mem, 0, sizeof(mem));

    TASK_CHECK(drwav_init_write_with_peak(&wav, &format, TEST_TIMESTAMP, mem_on_write, mem_on_seek, &mem, NULL, NULL, 0));
    TASK_CHECK(drwav_write_pcm_frames(&wav, 4, frames) == 4);
    TASK_CHECK(drwav_uninit(&wav) == DRWAV_SUCCESS);

    parse_peak_chunk(&mem, 1, &timestamp, peak, peakFrame);
    TASK_CHECK(timestamp == TEST_TIMESTAMP);
    TASK_CHECK(f32_to_bits(peak[0]) == f32_to_bits(100.0f / 32768.0f));
    TASK_CHECK(peakFrame[0] == 0);

    mem_writer_reset(&mem);
    return 0;
}

/* normal: PCM24 with an odd data length forces one alignment padding byte before PEAK. */
static int case_pcm24_odd_data_length(void)
{
    mem_writer mem;
    drwav wav;
    drwav_data_format format = make_format(drwav_container_riff, 1, 24);
    drwav_uint8 frames[3][3];
    const drwav_int32 sampleValues[3] = { 1, -8388608, 8388607 };
    const drwav_uint32 dataBytes = 9;             /* Odd: one RIFF padding byte is required. */
    const drwav_uint32 peakChunkBytes = 8 + 8 + 8;
    const drwav_uint32 expectedRiffSize = 4 + 24 + 8 + dataBytes + 1 + peakChunkBytes;
    drwav_uint32 timestamp;
    float peak[8];
    drwav_uint32 peakFrame[8];
    size_t peakPos;
    drwav reader;
    drwav_int32 readBack[3];
    drwav_uint64 framesRead;
    int i;

    memset(&mem, 0, sizeof(mem));

    for (i = 0; i < 3; ++i) {
        drwav_uint32 bits = (drwav_uint32)sampleValues[i];
        frames[i][0] = (drwav_uint8)(bits);
        frames[i][1] = (drwav_uint8)(bits >> 8);
        frames[i][2] = (drwav_uint8)(bits >> 16);
    }

    TASK_CHECK(drwav_init_write_with_peak(&wav, &format, TEST_TIMESTAMP, mem_on_write, mem_on_seek, &mem, NULL, NULL, 0));
    TASK_CHECK(drwav_write_pcm_frames(&wav, 3, frames) == 3);
    TASK_CHECK(drwav_uninit(&wav) == DRWAV_SUCCESS);

    TASK_CHECK(read_le_u32(mem.data + 4) == expectedRiffSize);
    TASK_CHECK(mem.size == 8 + expectedRiffSize);
    TASK_CHECK(read_le_u32(mem.data + 40) == dataBytes);   /* Padding is not part of the data length. */

    /* The byte between the odd data and the PEAK ID must be the zero alignment pad. */
    peakPos = parse_peak_chunk(&mem, 1, &timestamp, peak, peakFrame);
    TASK_CHECK(peakPos == 44 + dataBytes + 1);
    TASK_CHECK(mem.data[44 + dataBytes] == 0);

    /* Negative full scale (-2^23) wins over positive max (2^23 - 1), first seen at frame 1. */
    TASK_CHECK(f32_to_bits(peak[0]) == f32_to_bits(1.0f));
    TASK_CHECK(peakFrame[0] == 1);

    TASK_CHECK(drwav_init_memory(&reader, mem.data, mem.size, NULL));
    TASK_CHECK(reader.totalPCMFrameCount == 3);
    framesRead = drwav_read_pcm_frames_s32(&reader, 3, readBack);
    TASK_CHECK(framesRead == 3);
    for (i = 0; i < 3; ++i) {
        /* dr_wav scales 24-bit samples into the 32-bit range by shifting left 8 bits. */
        drwav_int32 expected32 = (drwav_int32)((drwav_uint32)sampleValues[i] << 8);
        TASK_CHECK(readBack[i] == expected32);
    }
    drwav_uninit(&reader);

    mem_writer_reset(&mem);
    return 0;
}

/* boundary: the most negative integer at both supported widths normalizes to exactly 1.0. */
static int case_min_negative_full_scale(void)
{
    static const struct { drwav_uint16 bits; drwav_int32 sample; } variants[2] = {
        { 16, -32768 },
        { 24, -8388608 }
    };
    int v;

    for (v = 0; v < 2; ++v) {
        mem_writer mem;
        drwav wav;
        drwav_data_format format = make_format(drwav_container_riff, 1, variants[v].bits);
        drwav_uint8 frameBytes[3];
        drwav_uint32 bits = (drwav_uint32)variants[v].sample;
        drwav_uint32 timestamp;
        float peak[8];
        drwav_uint32 peakFrame[8];
        drwav_uint32 byteCount = variants[v].bits / 8;
        drwav_uint32 b;

        memset(&mem, 0, sizeof(mem));
        for (b = 0; b < byteCount; ++b) {
            frameBytes[b] = (drwav_uint8)(bits >> (8 * b));
        }

        TASK_CHECK(drwav_init_write_with_peak(&wav, &format, TEST_TIMESTAMP, mem_on_write, mem_on_seek, &mem, NULL, NULL, 0));
        TASK_CHECK(drwav_write_pcm_frames(&wav, 1, frameBytes) == 1);
        TASK_CHECK(drwav_uninit(&wav) == DRWAV_SUCCESS);

        parse_peak_chunk(&mem, 1, &timestamp, peak, peakFrame);
        TASK_CHECK(f32_to_bits(peak[0]) == f32_to_bits(1.0f));
        TASK_CHECK(peakFrame[0] == 0);

        mem_writer_reset(&mem);
    }

    return 0;
}

/* boundary: silent channels store a zero peak value and frame index. */
static int case_silent_channels_store_zero(void)
{
    mem_writer mem;
    drwav wav;
    drwav_data_format format = make_format(drwav_container_riff, 3, 16);
    const drwav_int16 frames[2][3] = { { 0, 0, 0 }, { 0, 0, 0 } };
    drwav_uint32 timestamp;
    float peak[8];
    drwav_uint32 peakFrame[8];
    int channel;

    memset(&mem, 0, sizeof(mem));

    TASK_CHECK(drwav_init_write_with_peak(&wav, &format, TEST_TIMESTAMP, mem_on_write, mem_on_seek, &mem, NULL, NULL, 0));
    TASK_CHECK(drwav_write_pcm_frames(&wav, 2, frames) == 2);
    TASK_CHECK(drwav_uninit(&wav) == DRWAV_SUCCESS);

    parse_peak_chunk(&mem, 3, &timestamp, peak, peakFrame);
    for (channel = 0; channel < 3; ++channel) {
        TASK_CHECK(f32_to_bits(peak[channel]) == 0u);
        TASK_CHECK(peakFrame[channel] == 0);
    }

    mem_writer_reset(&mem);
    return 0;
}

/* boundary: all eight supported channels are measured in channel order. */
static int case_eight_channels(void)
{
    mem_writer mem;
    drwav wav;
    drwav_data_format format = make_format(drwav_container_riff, 8, 16);
    drwav_int16 frames[2][8];
    drwav_uint32 timestamp;
    float peak[8];
    drwav_uint32 peakFrame[8];
    int channel;

    memset(&mem, 0, sizeof(mem));
    memset(frames, 0, sizeof(frames));

    /* Frame 1 gives every channel a distinct magnitude at its own channel position. */
    for (channel = 0; channel < 8; ++channel) {
        frames[1][channel] = (drwav_int16)(100 + channel);
    }

    TASK_CHECK(drwav_init_write_with_peak(&wav, &format, TEST_TIMESTAMP, mem_on_write, mem_on_seek, &mem, NULL, NULL, 0));
    TASK_CHECK(drwav_write_pcm_frames(&wav, 2, frames) == 2);
    TASK_CHECK(drwav_uninit(&wav) == DRWAV_SUCCESS);

    parse_peak_chunk(&mem, 8, &timestamp, peak, peakFrame);
    for (channel = 0; channel < 8; ++channel) {
        TASK_CHECK(f32_to_bits(peak[channel]) == f32_to_bits((float)(100 + channel) / 32768.0f));
        TASK_CHECK(peakFrame[channel] == 1);
    }

    mem_writer_reset(&mem);
    return 0;
}

/* boundary: the big-endian input entry point still produces little-endian data and correct peaks. */
static int case_big_endian_input_entry_point(void)
{
    mem_writer mem;
    drwav wav;
    drwav_data_format format = make_format(drwav_container_riff, 2, 16);
    const drwav_int16 native[3][2] = { { 100, -200 }, { -300, 400 }, { 50, -32768 } };
    drwav_uint8 bigEndian[3][4];
    drwav_uint32 timestamp;
    float peak[8];
    drwav_uint32 peakFrame[8];
    drwav reader;
    drwav_int16 readBack[3 * 2];
    int frame, sample;

    memset(&mem, 0, sizeof(mem));

    for (frame = 0; frame < 3; ++frame) {
        for (sample = 0; sample < 2; ++sample) {
            drwav_uint16 v = (drwav_uint16)native[frame][sample];
            bigEndian[frame][sample * 2]     = (drwav_uint8)(v >> 8);
            bigEndian[frame][sample * 2 + 1] = (drwav_uint8)(v);
        }
    }

    TASK_CHECK(drwav_init_write_with_peak(&wav, &format, TEST_TIMESTAMP, mem_on_write, mem_on_seek, &mem, NULL, NULL, 0));
    TASK_CHECK(drwav_write_pcm_frames_be(&wav, 3, bigEndian) == 3);
    TASK_CHECK(drwav_uninit(&wav) == DRWAV_SUCCESS);

    parse_peak_chunk(&mem, 2, &timestamp, peak, peakFrame);
    TASK_CHECK(f32_to_bits(peak[0]) == f32_to_bits(300.0f / 32768.0f));
    TASK_CHECK(peakFrame[0] == 1);
    TASK_CHECK(f32_to_bits(peak[1]) == f32_to_bits(1.0f));   /* -32768 normalizes to 1.0. */
    TASK_CHECK(peakFrame[1] == 2);

    TASK_CHECK(drwav_init_memory(&reader, mem.data, mem.size, NULL));
    TASK_CHECK(reader.totalPCMFrameCount == 3);
    TASK_CHECK(drwav_read_pcm_frames_s16(&reader, 3, readBack) == 3);
    TASK_CHECK(memcmp(readBack, native, sizeof(native)) == 0);
    drwav_uninit(&reader);

    mem_writer_reset(&mem);
    return 0;
}

/* boundary: a writer that accepts only part of a frame per call still measures whole frames. */
static int case_chunked_writer_reassembles_frames(void)
{
    chunk_writer chunk;
    drwav wav;
    drwav_data_format format = make_format(drwav_container_riff, 2, 16);   /* One frame is 4 bytes. */
    const drwav_int16 frames[4][2] = {
        {   0,    0},
        { 256, -512},
        {-256,  512},   /* Equal magnitudes: the earlier frame (1) is retained for each channel. */
        { 128,  128}
    };
    drwav_uint32 timestamp;
    float peak[8];
    drwav_uint32 peakFrame[8];
    drwav reader;
    drwav_int16 readBack[4 * 2];

    memset(&chunk, 0, sizeof(chunk));
    chunk.maxBytesPerCall = 1;   /* Every 4-byte frame is delivered across four callbacks. */

    TASK_CHECK(drwav_init_write_with_peak(&wav, &format, TEST_TIMESTAMP, chunk_on_write, chunk_on_seek, &chunk, NULL, NULL, 0));
    chunk.armed = DRWAV_TRUE;    /* Throttle only the PCM writes; the header and PEAK chunk are written whole. */
    TASK_CHECK(drwav_write_pcm_frames(&wav, 4, frames) == 4);
    chunk.armed = DRWAV_FALSE;
    TASK_CHECK(drwav_uninit(&wav) == DRWAV_SUCCESS);

    parse_peak_chunk(&chunk.base, 2, &timestamp, peak, peakFrame);
    TASK_CHECK(f32_to_bits(peak[0]) == f32_to_bits(256.0f / 32768.0f));
    TASK_CHECK(peakFrame[0] == 1);
    TASK_CHECK(f32_to_bits(peak[1]) == f32_to_bits(512.0f / 32768.0f));
    TASK_CHECK(peakFrame[1] == 1);

    TASK_CHECK(drwav_init_memory(&reader, chunk.base.data, chunk.base.size, NULL));
    TASK_CHECK(reader.totalPCMFrameCount == 4);
    TASK_CHECK(drwav_read_pcm_frames_s16(&reader, 4, readBack) == 4);
    TASK_CHECK(memcmp(readBack, frames, sizeof(frames)) == 0);
    drwav_uninit(&reader);

    mem_writer_reset(&chunk.base);
    return 0;
}

/* compatibility: a writer that only accepts half a sample frame must fail at close, with no PEAK emitted. */
static int case_half_frame_fault_writer(void)
{
    fault_writer fault;
    drwav wav;
    drwav_data_format format = make_format(drwav_container_riff, 2, 16);   /* One frame is 4 bytes. */
    const drwav_int16 frames[3][2] = { { 1, 2 }, { 3, 4 }, { 5, 6 } };
    const size_t headerSize = 44;

    memset(&fault, 0, sizeof(fault));
    fault.failAfterBytes = headerSize + 2;   /* Only half of the first frame can ever be accepted. */
    fault.armed = DRWAV_TRUE;

    TASK_CHECK(drwav_init_write_with_peak(&wav, &format, TEST_TIMESTAMP, fault_on_write, fault_on_seek, &fault, NULL, NULL, 0));
    TASK_CHECK(drwav_write_pcm_frames(&wav, 3, frames) == 0);   /* No whole frame was committed. */
    TASK_CHECK(drwav_uninit(&wav) != DRWAV_SUCCESS);            /* Half frame: no plausible peak report. */

    /* Nothing beyond the two dangling sound bytes was written, and no PEAK chunk exists. */
    TASK_CHECK(fault.base.size == headerSize + 2);
    TASK_CHECK(find_fourcc(&fault.base, "PEAK") == fault.base.size);

    mem_writer_reset(&fault.base);
    return 0;
}

/* compatibility: a seek failure while back-filling chunk lengths must be reported, not silently succeed. */
static int case_backfill_seek_failure(void)
{
    seekfail_writer sf;
    drwav wav;
    drwav_data_format format = make_format(drwav_container_riff, 1, 16);
    const drwav_int16 frames[2] = { 100, -200 };

    memset(&sf, 0, sizeof(sf));

    TASK_CHECK(drwav_init_write_with_peak(&wav, &format, TEST_TIMESTAMP, seekfail_on_write, seekfail_on_seek, &sf, NULL, NULL, 0));
    TASK_CHECK(drwav_write_pcm_frames(&wav, 2, frames) == 2);

    sf.seekFails = DRWAV_TRUE;   /* The RIFF/data length back-fill seeks now fail. */
    TASK_CHECK(drwav_uninit(&wav) != DRWAV_SUCCESS);

    mem_writer_reset(&sf.base);
    return 0;
}

/* compatibility: raw writes are rejected in PEAK mode and append no bytes. */
static int case_raw_write_rejected(void)
{
    mem_writer mem;
    drwav wav;
    drwav_data_format format = make_format(drwav_container_riff, 1, 16);
    const drwav_int16 frames[2] = { 123, -456 };
    const drwav_uint8 rogue[2] = { 0xAA, 0x55 };
    size_t sizeAfterHeader;
    drwav_uint32 timestamp;
    float peak[8];
    drwav_uint32 peakFrame[8];

    memset(&mem, 0, sizeof(mem));

    TASK_CHECK(drwav_init_write_with_peak(&wav, &format, TEST_TIMESTAMP, mem_on_write, mem_on_seek, &mem, NULL, NULL, 0));
    sizeAfterHeader = mem.size;

    TASK_CHECK(drwav_write_raw(&wav, sizeof(rogue), rogue) == 0);
    TASK_CHECK(mem.size == sizeAfterHeader);                 /* No bytes appended. */
    TASK_CHECK(find_fourcc(&mem, "PEAK") == mem.size);

    TASK_CHECK(drwav_write_pcm_frames(&wav, 2, frames) == 2);
    TASK_CHECK(drwav_uninit(&wav) == DRWAV_SUCCESS);

    parse_peak_chunk(&mem, 1, &timestamp, peak, peakFrame);
    TASK_CHECK(f32_to_bits(peak[0]) == f32_to_bits(456.0f / 32768.0f));
    TASK_CHECK(peakFrame[0] == 1);

    mem_writer_reset(&mem);
    return 0;
}

/* compatibility: unsupported containers, formats and channel counts are rejected up front. */
static int case_unsupported_configurations_rejected(void)
{
    mem_writer mem;
    drwav wav;
    drwav_data_format format;
    drwav_metadata handWrittenPeak;
    static const drwav_uint8 dummyPeakBody[4] = { 1, 0, 0, 0 };

    memset(&mem, 0, sizeof(mem));
    memset(&handWrittenPeak, 0, sizeof(handWrittenPeak));

    /* Non-RIFF containers keep their existing behavior and are not upgraded. */
    format = make_format(drwav_container_rf64, 2, 16);
    TASK_CHECK(!drwav_init_write_with_peak(&wav, &format, TEST_TIMESTAMP, mem_on_write, mem_on_seek, &mem, NULL, NULL, 0));
    format = make_format(drwav_container_w64, 2, 16);
    TASK_CHECK(!drwav_init_write_with_peak(&wav, &format, TEST_TIMESTAMP, mem_on_write, mem_on_seek, &mem, NULL, NULL, 0));

    /* Only 16/24-bit integer PCM is measured. */
    format = make_format(drwav_container_riff, 2, 8);
    TASK_CHECK(!drwav_init_write_with_peak(&wav, &format, TEST_TIMESTAMP, mem_on_write, mem_on_seek, &mem, NULL, NULL, 0));
    format = make_format(drwav_container_riff, 2, 32);
    TASK_CHECK(!drwav_init_write_with_peak(&wav, &format, TEST_TIMESTAMP, mem_on_write, mem_on_seek, &mem, NULL, NULL, 0));
    format = make_format(drwav_container_riff, 2, 16);
    format.format = DR_WAVE_FORMAT_IEEE_FLOAT;
    TASK_CHECK(!drwav_init_write_with_peak(&wav, &format, TEST_TIMESTAMP, mem_on_write, mem_on_seek, &mem, NULL, NULL, 0));

    /* Channel count is constrained to 1..8. */
    format = make_format(drwav_container_riff, 0, 16);
    TASK_CHECK(!drwav_init_write_with_peak(&wav, &format, TEST_TIMESTAMP, mem_on_write, mem_on_seek, &mem, NULL, NULL, 0));
    format = make_format(drwav_container_riff, 9, 16);
    TASK_CHECK(!drwav_init_write_with_peak(&wav, &format, TEST_TIMESTAMP, mem_on_write, mem_on_seek, &mem, NULL, NULL, 0));

    /* A hand-written PEAK metadata chunk must not be duplicated. */
    handWrittenPeak.type = drwav_metadata_type_unknown;
    handWrittenPeak.data.unknown.chunkLocation = drwav_metadata_location_top_level;
    memcpy(handWrittenPeak.data.unknown.id, "PEAK", 4);
    handWrittenPeak.data.unknown.dataSizeInBytes = sizeof(dummyPeakBody);
    handWrittenPeak.data.unknown.pData = (drwav_uint8*)dummyPeakBody;
    format = make_format(drwav_container_riff, 2, 16);
    TASK_CHECK(!drwav_init_write_with_peak(&wav, &format, TEST_TIMESTAMP, mem_on_write, mem_on_seek, &mem, NULL, &handWrittenPeak, 1));

    TASK_CHECK(mem.size == 0);   /* Every rejection happened before any byte was emitted. */

    mem_writer_reset(&mem);
    return 0;
}

/* compatibility: writers without the option keep their exact on-disk layout, including sequential mode. */
static int case_plain_writers_unchanged(void)
{
    static const drwav_container containers[3] = {
        drwav_container_riff, drwav_container_rf64, drwav_container_w64
    };
    const drwav_int16 frames[5][2] = {
        {  10, -20}, { 30, -40}, { 50, -60}, {70, -80}, {90, -100}
    };
    int i;

    for (i = 0; i < 3; ++i) {
        mem_writer mem;
        drwav wav;
        drwav_data_format format = make_format(containers[i], 2, 16);

        memset(&mem, 0, sizeof(mem));

        TASK_CHECK(drwav_init_write(&wav, &format, mem_on_write, mem_on_seek, &mem, NULL));
        TASK_CHECK(drwav_write_pcm_frames(&wav, 5, frames) == 5);
        TASK_CHECK(drwav_uninit(&wav) == DRWAV_SUCCESS);
        TASK_CHECK(find_fourcc(&mem, "PEAK") == mem.size);   /* No PEAK chunk is added. */

        mem_writer_reset(&mem);
    }

    /* Plain RIFF layout is byte-for-byte the old size accounting (44 header + 20 data, no PEAK). */
    {
        mem_writer mem;
        drwav wav;
        drwav_data_format format = make_format(drwav_container_riff, 2, 16);

        memset(&mem, 0, sizeof(mem));
        TASK_CHECK(drwav_init_write(&wav, &format, mem_on_write, mem_on_seek, &mem, NULL));
        TASK_CHECK(drwav_write_pcm_frames(&wav, 5, frames) == 5);
        TASK_CHECK(drwav_uninit(&wav) == DRWAV_SUCCESS);
        TASK_CHECK(mem.size == 64);
        TASK_CHECK(read_le_u32(mem.data + 4) == 56u);
        TASK_CHECK(read_le_u32(mem.data + 40) == 20u);
        mem_writer_reset(&mem);
    }

    /* Sequential (non-seekable) writing remains available and never gains a PEAK chunk. */
    {
        mem_writer mem;
        drwav wav;
        drwav_data_format format = make_format(drwav_container_riff, 2, 16);

        memset(&mem, 0, sizeof(mem));
        TASK_CHECK(drwav_init_write_sequential_pcm_frames(&wav, &format, 5, mem_on_write, &mem, NULL));
        TASK_CHECK(drwav_write_pcm_frames(&wav, 5, frames) == 5);
        TASK_CHECK(drwav_uninit(&wav) == DRWAV_SUCCESS);
        TASK_CHECK(find_fourcc(&mem, "PEAK") == mem.size);
        mem_writer_reset(&mem);
    }

    return 0;
}

/* normal: attached metadata keeps its write order and is still accounted for alongside PEAK. */
static int case_metadata_order_preserved(void)
{
    mem_writer mem;
    drwav wav;
    drwav_data_format format = make_format(drwav_container_riff, 2, 16);
    drwav_metadata metadata[2];
    static const drwav_uint8 abcBody[2] = { 0x11, 0x22 };
    static const drwav_uint8 defBody[4] = { 0x33, 0x44, 0x55, 0x66 };
    const drwav_int16 frames[1][2] = { { 123, -456 } };
    const drwav_uint32 metadataBytes = (8 + 2) + (8 + 4);   /* Two even-sized top-level chunks. */
    const drwav_uint32 dataBytes = 4;
    const drwav_uint32 peakChunkBytes = 8 + 8 + (2 * 8);
    const drwav_uint32 expectedRiffSize = 4 + 24 + metadataBytes + 8 + dataBytes + peakChunkBytes;
    drwav_uint32 timestamp;
    float peak[8];
    drwav_uint32 peakFrame[8];
    size_t abcPos, defPos, dataPos, peakPos;
    drwav reader;
    drwav_int16 readBack[2];

    memset(&mem, 0, sizeof(mem));
    memset(metadata, 0, sizeof(metadata));

    metadata[0].type = drwav_metadata_type_unknown;
    metadata[0].data.unknown.chunkLocation = drwav_metadata_location_top_level;
    memcpy(metadata[0].data.unknown.id, "abc ", 4);
    metadata[0].data.unknown.dataSizeInBytes = sizeof(abcBody);
    metadata[0].data.unknown.pData = (drwav_uint8*)abcBody;

    metadata[1].type = drwav_metadata_type_unknown;
    metadata[1].data.unknown.chunkLocation = drwav_metadata_location_top_level;
    memcpy(metadata[1].data.unknown.id, "def ", 4);
    metadata[1].data.unknown.dataSizeInBytes = sizeof(defBody);
    metadata[1].data.unknown.pData = (drwav_uint8*)defBody;

    TASK_CHECK(drwav_init_write_with_peak(&wav, &format, TEST_TIMESTAMP, mem_on_write, mem_on_seek, &mem, NULL, metadata, 2));
    TASK_CHECK(drwav_write_pcm_frames(&wav, 1, frames) == 1);
    TASK_CHECK(drwav_uninit(&wav) == DRWAV_SUCCESS);

    abcPos = find_fourcc(&mem, "abc ");
    defPos = find_fourcc(&mem, "def ");
    dataPos = find_fourcc(&mem, "data");
    peakPos = parse_peak_chunk(&mem, 2, &timestamp, peak, peakFrame);

    /* fmt, then metadata in its original order, then data, then the PEAK chunk. */
    TASK_CHECK(abcPos < defPos);
    TASK_CHECK(defPos < dataPos);
    TASK_CHECK(dataPos < peakPos);
    TASK_CHECK(memcmp(mem.data + abcPos + 8, abcBody, sizeof(abcBody)) == 0);
    TASK_CHECK(memcmp(mem.data + defPos + 8, defBody, sizeof(defBody)) == 0);

    TASK_CHECK(read_le_u32(mem.data + 4) == expectedRiffSize);
    TASK_CHECK(mem.size == 8 + expectedRiffSize);
    TASK_CHECK(read_le_u32(mem.data + dataPos + 4) == dataBytes);  /* Metadata and PEAK stay out of data length. */

    TASK_CHECK(drwav_init_memory(&reader, mem.data, mem.size, NULL));
    TASK_CHECK(reader.totalPCMFrameCount == 1);
    TASK_CHECK(drwav_read_pcm_frames_s16(&reader, 1, readBack) == 1);
    TASK_CHECK(memcmp(readBack, frames, sizeof(frames)) == 0);
    drwav_uninit(&reader);

    mem_writer_reset(&mem);
    return 0;
}

const struct task_case task_cases[] = {
    { "normal",        "stereo_s16_peaks",                 case_stereo_s16_peaks },
    { "normal",        "equal_magnitude_keeps_earliest",   case_equal_magnitude_keeps_earliest },
    { "normal",        "pcm24_odd_data_length",            case_pcm24_odd_data_length },
    { "normal",        "metadata_order_preserved",         case_metadata_order_preserved },
    { "boundary",      "min_negative_full_scale",          case_min_negative_full_scale },
    { "boundary",      "silent_channels_store_zero",       case_silent_channels_store_zero },
    { "boundary",      "eight_channels",                   case_eight_channels },
    { "boundary",      "big_endian_input_entry_point",     case_big_endian_input_entry_point },
    { "boundary",      "chunked_writer_reassembles_frames", case_chunked_writer_reassembles_frames },
    { "compatibility", "half_frame_fault_writer",          case_half_frame_fault_writer },
    { "compatibility", "backfill_seek_failure",            case_backfill_seek_failure },
    { "compatibility", "raw_write_rejected",               case_raw_write_rejected },
    { "compatibility", "unsupported_configurations_rejected", case_unsupported_configurations_rejected },
    { "compatibility", "plain_writers_unchanged",          case_plain_writers_unchanged }
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
