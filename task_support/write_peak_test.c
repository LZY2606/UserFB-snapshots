/*
 * task_support/write_peak_test.c
 *
 * Regression tests for the opt-in seekable RIFF PCM16/PCM24 PEAK writer added
 * to dr_wav (drwav_init_write_peak()).
 *
 * The tests drive a self-made growable in-memory writer through dr_wav's
 * existing streaming callback / PCM-frame entry points. The expected PEAK
 * chunk and the RIFF/data sizes are assembled independently in this file and
 * compared byte-for-byte with what dr_wav produced. The normal memory reader
 * entry is then used to compare the actual PCM samples and frame counts.
 *
 * This file is compiled together with task_review/driver.c by
 * task_review/run.sh (the compiler wrapper attaches the driver), which runs the
 * normal / boundary / compatibility case groups and prints TASK_TARGET_OK.
 * It intentionally defines no main().
 */

#include "task_review/check.h"

#define DR_WAV_IMPLEMENTATION
#include "dr_wav.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WRITE_PEAK_TEST_TIMESTAMP 0x1A2B3C4Du

/* ------------------------------------------------------------------------- */
/* Little-endian / float helpers used by the independent reference assembly.  */
/* ------------------------------------------------------------------------- */

static unsigned wp_rd_u16le(const unsigned char* p)
{
    return (unsigned)p[0] | ((unsigned)p[1] << 8);
}

static unsigned wp_rd_u32le(const unsigned char* p)
{
    return (unsigned)p[0] | ((unsigned)p[1] << 8) |
           ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
}

static void wp_wr_u16be(unsigned char* p, unsigned v)
{
    p[0] = (unsigned char)((v >> 8) & 0xFFu);
    p[1] = (unsigned char)(v & 0xFFu);
}

static void wp_wr_u32le(unsigned char* p, unsigned v)
{
    p[0] = (unsigned char)(v & 0xFFu);
    p[1] = (unsigned char)((v >> 8) & 0xFFu);
    p[2] = (unsigned char)((v >> 16) & 0xFFu);
    p[3] = (unsigned char)((v >> 24) & 0xFFu);
}

static void wp_wr_f32le(unsigned char* p, float v)
{
    unsigned bits;
    memcpy(&bits, &v, sizeof(bits));
    wp_wr_u32le(p, bits);
}

static int wp_mem_contains(const unsigned char* hay, size_t haySize, const char* needle)
{
    size_t n = strlen(needle);
    size_t i;
    if (n == 0 || haySize < n) {
        return 0;
    }
    for (i = 0; i + n <= haySize; ++i) {
        if (memcmp(hay + i, needle, n) == 0) {
            return 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Self-made in-memory streaming writer with seek support and fault injection.*/
/* ------------------------------------------------------------------------- */

typedef struct
{
    unsigned char* buf;
    size_t size;          /* Valid bytes currently in buf. */
    size_t capacity;
    size_t pos;           /* Current write cursor. */

    /* Fault injection, armed after initialization for the failure cases. */
    int armed;
    int mode;             /* 0 = normal; 1 = every audio write fails;
                           * 2 = one half-frame write then failure;
                           * 3 = seek calls fail (backfill failure). */
    unsigned halfFrameBytes;
    int partialDelivered;
    unsigned writeCallCount;
} wp_mem_writer;

static int wp_mem_ensure(wp_mem_writer* m, size_t need)
{
    unsigned char* newBuf;
    size_t newCapacity;

    if (need <= m->capacity) {
        return 0;
    }

    newCapacity = (m->capacity == 0) ? 256u : m->capacity * 2u;
    if (newCapacity < need) {
        newCapacity = need;
    }

    newBuf = (unsigned char*)realloc(m->buf, newCapacity);
    if (newBuf == NULL) {
        return -1;
    }

    m->buf = newBuf;
    m->capacity = newCapacity;
    return 0;
}

static size_t wp_mem_write(void* pUserData, const void* pData, size_t bytesToWrite)
{
    wp_mem_writer* m = (wp_mem_writer*)pUserData;
    const unsigned char* src = (const unsigned char*)pData;
    size_t take = bytesToWrite;

    ++m->writeCallCount;

    if (m->armed && m->mode == 1) {
        return 0; /* Simulated write callback error. */
    }

    if (m->armed && m->mode == 2) {
        /* Faulty writer that commits exactly one half sample frame and then
         * stops accepting data. */
        if (m->partialDelivered) {
            return 0;
        }
        take = (size_t)m->halfFrameBytes;
        if (take > bytesToWrite) {
            take = bytesToWrite;
        }
        if (wp_mem_ensure(m, m->pos + take) != 0) {
            return 0;
        }
        memcpy(m->buf + m->pos, src, take);
        m->pos += take;
        if (m->size < m->pos) {
            m->size = m->pos;
        }
        m->partialDelivered = 1;
        return take;
    }

    if (wp_mem_ensure(m, m->pos + bytesToWrite) != 0) {
        return 0;
    }
    memcpy(m->buf + m->pos, pData, bytesToWrite);
    m->pos += bytesToWrite;
    if (m->size < m->pos) {
        m->size = m->pos;
    }
    return bytesToWrite;
}

static drwav_bool32 wp_mem_seek(void* pUserData, int offset, drwav_seek_origin origin)
{
    wp_mem_writer* m = (wp_mem_writer*)pUserData;
    long long newCursor;

    if (m->armed && m->mode == 3) {
        return DRWAV_FALSE; /* Simulated inability to backfill lengths. */
    }

    if (origin == DRWAV_SEEK_SET) {
        newCursor = 0;
    } else if (origin == DRWAV_SEEK_CUR) {
        newCursor = (long long)m->pos;
    } else {
        newCursor = (long long)m->size;
    }
    newCursor += offset;

    if (newCursor < 0 || (size_t)newCursor > m->size) {
        return DRWAV_FALSE;
    }

    m->pos = (size_t)newCursor;
    return DRWAV_TRUE;
}

/* ------------------------------------------------------------------------- */
/* Minimal RIFF chunk walker for independent layout verification.            */
/* ------------------------------------------------------------------------- */

typedef struct
{
    char id[5];
    size_t offset;   /* Offset of the chunk FourCC. */
    unsigned size;   /* Chunk data size as stored. */
    size_t dataOff;  /* Offset of the chunk data. */
} wp_chunk;

#define WP_MAX_CHUNKS 32

static int wp_parse_riff_chunks(const unsigned char* buf, size_t size, wp_chunk* chunks)
{
    size_t pos = 12; /* Skip "RIFF" + size + "WAVE". */
    int count = 0;

    while (pos + 8 <= size && count < WP_MAX_CHUNKS) {
        wp_chunk* c = &chunks[count++];
        unsigned pad;

        memcpy(c->id, buf + pos, 4);
        c->id[4] = '\0';
        c->offset = pos;
        c->size = wp_rd_u32le(buf + pos + 4);
        c->dataOff = pos + 8;

        pad = c->size & 1u; /* RIFF word alignment. */
        pos += 8 + (size_t)c->size + pad;
        if (pos > size) {
            break;
        }
    }

    return count;
}

static const wp_chunk* wp_find_chunk(const wp_chunk* chunks, int count, const char* id)
{
    int i;
    for (i = 0; i < count; ++i) {
        if (memcmp(chunks[i].id, id, 4) == 0) {
            return &chunks[i];
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------------- */
/* Independent PEAK reference model and byte assembler.                       */
/* ------------------------------------------------------------------------- */

typedef struct
{
    float peak;
    unsigned position;
} wp_ref_peak;

static void wp_ref_peaks_s16(const drwav_int16* samples, unsigned frames, unsigned channels,
                            wp_ref_peak* out)
{
    unsigned absMax[8];
    unsigned pos[8];
    unsigned f, c;

    for (c = 0; c < channels; ++c) {
        absMax[c] = 0;
        pos[c] = 0;
    }

    for (f = 0; f < frames; ++f) {
        for (c = 0; c < channels; ++c) {
            long sample = (long)samples[(size_t)f * channels + c];
            unsigned magnitude = (sample < 0) ? (unsigned)(-sample) : (unsigned)sample;
            if (magnitude > absMax[c]) {
                absMax[c] = magnitude;
                pos[c] = f; /* Earliest frame wins on ties (strict >). */
            }
        }
    }

    for (c = 0; c < channels; ++c) {
        out[c].position = pos[c];
        out[c].peak = (float)absMax[c] / (float)32768u; /* Negative full-scale range. */
    }
}

static void wp_ref_peaks_s24(const unsigned char* packed, unsigned frames, unsigned channels,
                            wp_ref_peak* out)
{
    unsigned absMax[8];
    unsigned pos[8];
    unsigned fullScale = 8388608u; /* 2^23, the magnitude of the negative minimum. */
    unsigned f, c;

    for (c = 0; c < channels; ++c) {
        absMax[c] = 0;
        pos[c] = 0;
    }

    for (f = 0; f < frames; ++f) {
        for (c = 0; c < channels; ++c) {
            const unsigned char* p = packed + ((size_t)f * channels + c) * 3u;
            drwav_int32 sample = (drwav_int32)(
                (unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16));
            unsigned magnitude;

            if ((sample & 0x00800000) != 0) {
                sample |= (drwav_int32)0xFF000000; /* Sign extend. */
            }
            magnitude = (sample < 0) ? (unsigned)(-sample) : (unsigned)sample;

            if (magnitude > absMax[c]) {
                absMax[c] = magnitude;
                pos[c] = f;
            }
        }
    }

    for (c = 0; c < channels; ++c) {
        out[c].position = pos[c];
        out[c].peak = (float)absMax[c] / (float)fullScale;
    }
}

/* Assembles the complete PEAK chunk (FourCC + size + body) the spec requires. */
static size_t wp_build_expected_peak(unsigned char* out, unsigned channels, drwav_uint32 timestamp,
                                   const wp_ref_peak* peaks)
{
    size_t o = 0;
    unsigned c;

    memcpy(out + o, "PEAK", 4);
    o += 4;
    wp_wr_u32le(out + o, 8u + 8u * channels); /* Chunk data size. */
    o += 4;
    wp_wr_u32le(out + o, 1u);                 /* Version 1. */
    o += 4;
    wp_wr_u32le(out + o, timestamp);         /* Fixed caller-provided timestamp. */
    o += 4;
    for (c = 0; c < channels; ++c) {
        wp_wr_f32le(out + o, peaks[c].peak);
        o += 4;
        wp_wr_u32le(out + o, peaks[c].position);
        o += 4;
    }
    return o;
}

/* ------------------------------------------------------------------------- */
/* Writer open helpers.                                                       */
/* ------------------------------------------------------------------------- */

static int wp_open_peak(drwav* w, wp_mem_writer* m, unsigned channels, unsigned sampleRate,
                       unsigned bitsPerSample, drwav_uint32 timestamp,
                       drwav_metadata* metadata, unsigned metadataCount)
{
    drwav_data_format format;
    drwav_peak_write_options options;

    memset(&format, 0, sizeof(format));
    memset(&options, 0, sizeof(options));
    memset(w, 0, sizeof(*w));
    memset(m, 0, sizeof(*m));

    format.container = drwav_container_riff;
    format.format = DR_WAVE_FORMAT_PCM;
    format.channels = (drwav_uint32)channels;
    format.sampleRate = (drwav_uint32)sampleRate;
    format.bitsPerSample = (drwav_uint32)bitsPerSample;

    options.timestamp = timestamp;
    options.pMetadata = metadata;
    options.metadataCount = metadataCount;

    return drwav_init_write_peak(w, &format, &options,
                                wp_mem_write, wp_mem_seek, m, NULL) ? 0 : 1;
}

static int wp_open_plain(drwav* w, wp_mem_writer* m, drwav_container container,
                        unsigned channels, unsigned sampleRate, unsigned bitsPerSample)
{
    drwav_data_format format;

    memset(&format, 0, sizeof(format));
    memset(w, 0, sizeof(*w));
    memset(m, 0, sizeof(*m));

    format.container = container;
    format.format = DR_WAVE_FORMAT_PCM;
    format.channels = (drwav_uint32)channels;
    format.sampleRate = (drwav_uint32)sampleRate;
    format.bitsPerSample = (drwav_uint32)bitsPerSample;

    return drwav_init_write(w, &format, wp_mem_write, wp_mem_seek, m, NULL) ? 0 : 1;
}

static int wp_open_sequential(drwav* w, wp_mem_writer* m, unsigned channels, unsigned sampleRate,
                             unsigned bitsPerSample, unsigned totalFrames)
{
    drwav_data_format format;

    memset(&format, 0, sizeof(format));
    memset(w, 0, sizeof(*w));
    memset(m, 0, sizeof(*m));

    format.container = drwav_container_riff;
    format.format = DR_WAVE_FORMAT_PCM;
    format.channels = (drwav_uint32)channels;
    format.sampleRate = (drwav_uint32)sampleRate;
    format.bitsPerSample = (drwav_uint32)bitsPerSample;

    return drwav_init_write_sequential_pcm_frames(w, &format, (drwav_uint64)totalFrames,
                                                 wp_mem_write, m, NULL) ? 0 : 1;
}

/* ------------------------------------------------------------------------- */
/* Reader verification helpers (the ordinary read entry).                    */
/* ------------------------------------------------------------------------- */

static int wp_readback_s16(const unsigned char* data, size_t size, unsigned frames,
                          unsigned channels, const drwav_int16* expected)
{
    drwav reader;
    drwav_int16* got;
    size_t sampleCount = (size_t)frames * channels;
    int rc = 0;

    memset(&reader, 0, sizeof(reader));
    if (!drwav_init_memory(&reader, data, size, 0)) {
        return 1;
    }
    if (reader.totalPCMFrameCount != (drwav_uint64)frames) {
        rc = 2;
        goto done;
    }

    got = (drwav_int16*)malloc(sampleCount * sizeof(drwav_int16));
    if (got == NULL) {
        rc = 3;
        goto done;
    }

    if (drwav_read_pcm_frames_s16(&reader, (drwav_uint64)frames, got) != (drwav_uint64)frames) {
        free(got);
        rc = 4;
        goto done_reader;
    }

    if (memcmp(got, expected, sampleCount * sizeof(drwav_int16)) != 0) {
        rc = 5;
    }
    free(got);

done_reader:
    drwav_uninit(&reader);
    return rc;

done:
    drwav_uninit(&reader);
    return rc;
}

static int wp_readback_s24_s32(const unsigned char* data, size_t size, unsigned frames,
                              unsigned channels, const unsigned char* packed24)
{
    drwav reader;
    drwav_int32* got;
    drwav_int32* expected;
    size_t sampleCount = (size_t)frames * channels;
    unsigned i;
    int rc = 0;

    memset(&reader, 0, sizeof(reader));
    if (!drwav_init_memory(&reader, data, size, 0)) {
        return 1;
    }
    if (reader.totalPCMFrameCount != (drwav_uint64)frames) {
        rc = 2;
        goto done;
    }

    got = (drwav_int32*)malloc(sampleCount * sizeof(drwav_int32));
    expected = (drwav_int32*)malloc(sampleCount * sizeof(drwav_int32));
    if (got == NULL || expected == NULL) {
        free(got);
        free(expected);
        rc = 3;
        goto done;
    }

    for (i = 0; i < sampleCount; ++i) {
        const unsigned char* p = packed24 + i * 3u;
        /* Mirror drwav__s24_to_s32() on a little-endian host: the packed
         * 24-bit sample is sign-aligned into the high 24 bits of int32. */
        expected[i] = (drwav_int32)(((unsigned)p[0] << 8) |
                                   ((unsigned)p[1] << 16) |
                                   ((unsigned)p[2] << 24));
    }

    if (drwav_read_pcm_frames_s32(&reader, (drwav_uint64)frames, got) != (drwav_uint64)frames) {
        rc = 4;
    } else if (memcmp(got, expected, sampleCount * sizeof(drwav_int32)) != 0) {
        rc = 5;
    }

    free(got);
    free(expected);

done:
    drwav_uninit(&reader);
    return rc;
}

/* Verifies the common PEAK layout/bytes for a finished peak-mode buffer. */
static int wp_verify_peak_buffer(const wp_mem_writer* m, unsigned channels, unsigned frames,
                                unsigned bitsPerSample, drwav_uint32 timestamp,
                                const void* referenceSamples, int referenceIsPacked24,
                                const wp_chunk* chunks, int chunkCount, const wp_chunk* peak,
                                size_t expectedFileSize)
{
    wp_ref_peak ref[8];
    unsigned char expectedPeak[256];
    size_t expectedPeakBytes;
    size_t soundBytes = (size_t)frames * channels * (bitsPerSample / 8u);
    unsigned dataPadding = (unsigned)(soundBytes & 1u);
    size_t expectedPeakTotal = 8u + 8u + 8u * channels;
    const wp_chunk* dataChunk;

    if (peak == NULL) {
        return 10;
    }
    if (m->size != expectedFileSize) {
        return 11;
    }
    if (wp_rd_u32le(m->buf + 4) != (unsigned)(expectedFileSize - 8u)) {
        return 12; /* Outer RIFF size. */
    }

    dataChunk = wp_find_chunk(chunks, chunkCount, "data");
    if (dataChunk == NULL) {
        return 13;
    }
    if (dataChunk->size != (unsigned)soundBytes) {
        return 14; /* data size is the sound length only. */
    }
    /* The data size field sits at dataOff - 4 and must equal the sound length. */
    if (wp_rd_u32le(m->buf + dataChunk->dataOff - 4) != (unsigned)soundBytes) {
        return 15;
    }

    /* PEAK sits immediately after the data payload and its alignment padding. */
    if (peak->offset != dataChunk->dataOff + soundBytes + dataPadding) {
        return 16;
    }
    if (peak->size != 8u + 8u * channels) {
        return 17;
    }
    if (wp_rd_u32le(m->buf + peak->dataOff) != 1u) {
        return 18; /* version 1. */
    }
    if (wp_rd_u32le(m->buf + peak->dataOff + 4) != timestamp) {
        return 19;
    }

    if (referenceIsPacked24) {
        wp_ref_peaks_s24((const unsigned char*)referenceSamples, frames, channels, ref);
    } else {
        wp_ref_peaks_s16((const drwav_int16*)referenceSamples, frames, channels, ref);
    }
    expectedPeakBytes = wp_build_expected_peak(expectedPeak, channels, timestamp, ref);
    if (memcmp(m->buf + peak->offset, expectedPeak, expectedPeakBytes) != 0) {
        return 20; /* Independently assembled PEAK differs. */
    }
    if (expectedPeakTotal != expectedPeakBytes) {
        return 21;
    }

    /* The PEAK chunk must be the last chunk in the file. */
    if (chunks[chunkCount - 1].offset != peak->offset) {
        return 22;
    }

    return 0;
}

/* ========================================================================= */
/* normal group                                                              */
/* ========================================================================= */

static int case_normal_stereo_distinct_positions(void)
{
    drwav w;
    wp_mem_writer m;
    wp_chunk chunks[WP_MAX_CHUNKS];
    int chunkCount;
    const wp_chunk* peak;
    const wp_chunk* dataChunk;
    drwav_int16 samples[6 * 2] = {
        /* frame 0 */ 100,   -50,
        /* frame 1 */ 12000,  200,    /* L maximum at frame 1. */
        /* frame 2 */ -12000, 3000,   /* L ties 12000 in magnitude -> keep frame 1. */
        /* frame 3 */ 500,   -20000,
        /* frame 4 */ 700,    25000,  /* R maximum at frame 4. */
        /* frame 5 */ -900,   25000    /* R ties -> keep frame 4. */
    };
    wp_ref_peak ref[2];
    size_t expectedFileSize;
    drwav_result closeResult;

    TASK_CHECK(wp_open_peak(&w, &m, 2, 48000, 16, WRITE_PEAK_TEST_TIMESTAMP, NULL, 0) == 0);
    TASK_CHECK(drwav_write_pcm_frames(&w, 6, samples) == 6);
    closeResult = drwav_uninit(&w);
    TASK_CHECK(closeResult == DRWAV_SUCCESS);

    chunkCount = wp_parse_riff_chunks(m.buf, m.size, chunks);
    TASK_CHECK(chunkCount == 3); /* fmt, data, PEAK. */
    TASK_CHECK(memcmp(m.buf, "RIFF", 4) == 0);
    TASK_CHECK(memcmp(m.buf + 8, "WAVE", 4) == 0);

    {
        const wp_chunk* fmt = wp_find_chunk(chunks, chunkCount, "fmt ");
        TASK_CHECK(fmt != NULL);
        TASK_CHECK(fmt->size == 16);
        TASK_CHECK(wp_rd_u16le(m.buf + fmt->dataOff + 0) == DR_WAVE_FORMAT_PCM);
        TASK_CHECK(wp_rd_u16le(m.buf + fmt->dataOff + 2) == 2);
        TASK_CHECK(wp_rd_u32le(m.buf + fmt->dataOff + 4) == 48000);
        TASK_CHECK(wp_rd_u32le(m.buf + fmt->dataOff + 8) == 48000 * 2 * 2);
        TASK_CHECK(wp_rd_u16le(m.buf + fmt->dataOff + 12) == 4);
        TASK_CHECK(wp_rd_u16le(m.buf + fmt->dataOff + 14) == 16);
    }

    dataChunk = wp_find_chunk(chunks, chunkCount, "data");
    TASK_CHECK(dataChunk != NULL);
    TASK_CHECK(dataChunk->dataOff == 44);
    TASK_CHECK(dataChunk->size == 24);
    TASK_CHECK(memcmp(m.buf + dataChunk->dataOff, samples, sizeof(samples)) == 0);

    peak = wp_find_chunk(chunks, chunkCount, "PEAK");
    TASK_CHECK(peak != NULL);

    wp_ref_peaks_s16(samples, 6, 2, ref);
    TASK_CHECK(ref[0].position == 1);
    TASK_CHECK(ref[1].position == 4);
    TASK_CHECK(wp_rd_u32le(m.buf + peak->dataOff + 8 + 4) == 1); /* L position at body+8. */
    TASK_CHECK(wp_rd_u32le(m.buf + peak->dataOff + 16 + 4) == 4); /* R position at body+16. */

    expectedFileSize = 12 + 24 + (8 + 24) + (8 + (8 + 8 * 2));
    TASK_CHECK(wp_verify_peak_buffer(&m, 2, 6, 16, WRITE_PEAK_TEST_TIMESTAMP,
                                    samples, 0, chunks, chunkCount, peak,
                                    expectedFileSize) == 0);

    /* The ordinary reader entry must see exactly the written PCM and frames. */
    TASK_CHECK(wp_readback_s16(m.buf, m.size, 6, 2, samples) == 0);
    {
        drwav reader;
        drwav_int16 oneFrame[2];
        memset(&reader, 0, sizeof(reader));
        TASK_CHECK(drwav_init_memory(&reader, m.buf, m.size, 0) != 0);
        TASK_CHECK(reader.totalPCMFrameCount == 6);
        TASK_CHECK(drwav_seek_to_pcm_frame(&reader, 4) != 0);
        TASK_CHECK(drwav_read_pcm_frames_s16(&reader, 1, oneFrame) == 1);
        TASK_CHECK(oneFrame[0] == 700);
        TASK_CHECK(oneFrame[1] == 25000);
        drwav_uninit(&reader);
    }

    free(m.buf);
    return 0;
}

static int case_normal_pcm24_peak_readback(void)
{
    drwav w;
    wp_mem_writer m;
    wp_chunk chunks[WP_MAX_CHUNKS];
    int chunkCount;
    const wp_chunk* peak;
    const wp_chunk* dataChunk;
    /* Stereo PCM24, 4 frames, little-endian packed. */
    unsigned char samples24[4 * 2 * 3] = {
        /* f0 L= 100000 */ 0x60, 0x18, 0x01,
        /* f0 R=-100000 */ 0xA0, 0xE7, 0xFE,
        /* f1 L= 5000000 (L peak) */ 0x00, 0x0C, 0x4C,
        /* f1 R= 200000 */ 0x40, 0x09, 0x03,
        /* f2 L=-4000000 */ 0x00, 0x34, 0xC1,
        /* f2 R= 1000000 */ 0x40, 0x42, 0x0F,
        /* f3 L=  900000 */ 0x88, 0xDB, 0x0D,
        /* f3 R=-6000000 (R peak) */ 0x00, 0x63, 0xA4
    };
    wp_ref_peak ref[2];
    size_t expectedFileSize;

    TASK_CHECK(wp_open_peak(&w, &m, 2, 44100, 24, WRITE_PEAK_TEST_TIMESTAMP, NULL, 0) == 0);
    TASK_CHECK(drwav_write_pcm_frames(&w, 4, samples24) == 4);
    TASK_CHECK(drwav_uninit(&w) == DRWAV_SUCCESS);

    chunkCount = wp_parse_riff_chunks(m.buf, m.size, chunks);
    TASK_CHECK(chunkCount == 3);

    {
        const wp_chunk* fmt = wp_find_chunk(chunks, chunkCount, "fmt ");
        TASK_CHECK(fmt != NULL);
        TASK_CHECK(wp_rd_u16le(m.buf + fmt->dataOff + 2) == 2);
        TASK_CHECK(wp_rd_u32le(m.buf + fmt->dataOff + 4) == 44100);
        TASK_CHECK(wp_rd_u32le(m.buf + fmt->dataOff + 8) == 44100 * 6);
        TASK_CHECK(wp_rd_u16le(m.buf + fmt->dataOff + 12) == 6);
        TASK_CHECK(wp_rd_u16le(m.buf + fmt->dataOff + 14) == 24);
    }

    dataChunk = wp_find_chunk(chunks, chunkCount, "data");
    TASK_CHECK(dataChunk != NULL);
    TASK_CHECK(dataChunk->size == 24); /* 4 frames * 2 ch * 3 bytes (even length). */
    TASK_CHECK(memcmp(m.buf + dataChunk->dataOff, samples24, sizeof(samples24)) == 0);

    peak = wp_find_chunk(chunks, chunkCount, "PEAK");
    TASK_CHECK(peak != NULL);
    wp_ref_peaks_s24(samples24, 4, 2, ref);
    TASK_CHECK(ref[0].position == 1);
    TASK_CHECK(ref[1].position == 3);

    expectedFileSize = 12 + 24 + (8 + 24) + (8 + (8 + 8 * 2));
    TASK_CHECK(wp_verify_peak_buffer(&m, 2, 4, 24, WRITE_PEAK_TEST_TIMESTAMP,
                                    samples24, 1, chunks, chunkCount, peak,
                                    expectedFileSize) == 0);

    TASK_CHECK(wp_readback_s24_s32(m.buf, m.size, 4, 2, samples24) == 0);

    free(m.buf);
    return 0;
}

static int case_normal_eight_channels_multi_calls(void)
{
    drwav w;
    wp_mem_writer m;
    wp_chunk chunks[WP_MAX_CHUNKS];
    int chunkCount;
    const wp_chunk* peak;
    drwav_int16 callA[2 * 8];
    drwav_int16 callB[3 * 8];
    drwav_int16 callC[1 * 8];
    drwav_int16 all[6 * 8];
    wp_ref_peak ref[8];
    size_t expectedFileSize;
    unsigned f, c, i;

    /* Deterministic per-channel patterns; specific global frames carry maxima. */
    for (f = 0; f < 2; ++f) {
        for (c = 0; c < 8; ++c) {
            drwav_int16 v = (drwav_int16)(1000 + f * 100 + c * 137);
            callA[f * 8 + c] = v;
            all[f * 8 + c] = v;
        }
    }
    /* ch0 reaches 30000 at global frame 1 (callA frame 1). */
    callA[1 * 8 + 0] = 30000;
    all[1 * 8 + 0] = 30000;

    for (f = 0; f < 3; ++f) {
        for (c = 0; c < 8; ++c) {
            drwav_int16 v = (drwav_int16)(2000 + f * 200 + c * 211);
            callB[f * 8 + c] = v;
            all[(2 + f) * 8 + c] = v;
        }
    }
    /* ch7 reaches 31000 at global frame 4 (callB local frame 2). */
    callB[2 * 8 + 7] = 31000;
    all[4 * 8 + 7] = 31000;

    for (c = 0; c < 8; ++c) {
        callC[c] = (drwav_int16)(3000 + c * 53);
        all[5 * 8 + c] = callC[c];
    }
    /* ch3 reaches -29000 at global frame 5 (the single callC frame). */
    callC[3] = -29000;
    all[5 * 8 + 3] = -29000;

    TASK_CHECK(wp_open_peak(&w, &m, 8, 32000, 16, WRITE_PEAK_TEST_TIMESTAMP, NULL, 0) == 0);
    TASK_CHECK(drwav_write_pcm_frames(&w, 2, callA) == 2);
    TASK_CHECK(drwav_write_pcm_frames(&w, 3, callB) == 3);
    TASK_CHECK(drwav_write_pcm_frames(&w, 1, callC) == 1);
    TASK_CHECK(drwav_uninit(&w) == DRWAV_SUCCESS);

    chunkCount = wp_parse_riff_chunks(m.buf, m.size, chunks);
    TASK_CHECK(chunkCount == 3);
    peak = wp_find_chunk(chunks, chunkCount, "PEAK");
    TASK_CHECK(peak != NULL);

    wp_ref_peaks_s16(all, 6, 8, ref);
    TASK_CHECK(ref[0].position == 1);
    TASK_CHECK(ref[3].position == 5);
    TASK_CHECK(ref[7].position == 4);
    for (i = 0; i < 8; ++i) {
        TASK_CHECK(wp_rd_u32le(m.buf + peak->dataOff + 8 + i * 8 + 4) == ref[i].position);
    }

    expectedFileSize = 12 + 24 + (8 + 6 * 8 * 2) + (8 + (8 + 8 * 8));
    TASK_CHECK(wp_verify_peak_buffer(&m, 8, 6, 16, WRITE_PEAK_TEST_TIMESTAMP,
                                    all, 0, chunks, chunkCount, peak,
                                    expectedFileSize) == 0);
    TASK_CHECK(wp_readback_s16(m.buf, m.size, 6, 8, all) == 0);

    free(m.buf);
    return 0;
}

/* ========================================================================= */
/* boundary group                                                            */
/* ========================================================================= */

static int case_boundary_equal_max_keeps_earliest(void)
{
    drwav w;
    wp_mem_writer m;
    wp_chunk chunks[WP_MAX_CHUNKS];
    int chunkCount;
    const wp_chunk* peak;
    drwav_int16 samples[6 * 2] = {
        /* L: max magnitude 5000 first at frame 1, tied at frames 2 and 5. */
        10,   0,
        5000, -100,
        5000, -4000,  /* R max abs 4000 at frame 2. */
        -5000, -4000, /* R tie at frame 3. */
        20,   4000,   /* R tie at frame 4. */
        5000, 1
    };
    wp_ref_peak ref[2];

    TASK_CHECK(wp_open_peak(&w, &m, 2, 44100, 16, WRITE_PEAK_TEST_TIMESTAMP, NULL, 0) == 0);
    TASK_CHECK(drwav_write_pcm_frames(&w, 6, samples) == 6);
    TASK_CHECK(drwav_uninit(&w) == DRWAV_SUCCESS);

    chunkCount = wp_parse_riff_chunks(m.buf, m.size, chunks);
    peak = wp_find_chunk(chunks, chunkCount, "PEAK");
    TASK_CHECK(peak != NULL);

    wp_ref_peaks_s16(samples, 6, 2, ref);
    TASK_CHECK(ref[0].position == 1); /* Earliest of the 5000 ties. */
    TASK_CHECK(ref[1].position == 2); /* Earliest of the 4000 ties. */

    TASK_CHECK(wp_rd_u32le(m.buf + peak->dataOff + 8 + 0 * 8 + 4) == 1);
    TASK_CHECK(wp_rd_u32le(m.buf + peak->dataOff + 8 + 1 * 8 + 4) == 2);
    {
        float lPeak;
        unsigned lBits;
        float expectedL = (float)5000u / (float)32768u;
        unsigned expectedLBits;
        memcpy(&lPeak, m.buf + peak->dataOff + 8 + 0 * 8 + 0, 4);
        memcpy(&lBits, &lPeak, 4);
        memcpy(&expectedLBits, &expectedL, 4);
        TASK_CHECK(lBits == expectedLBits);
    }

    TASK_CHECK(wp_verify_peak_buffer(&m, 2, 6, 16, WRITE_PEAK_TEST_TIMESTAMP,
                                    samples, 0, chunks, chunkCount, peak,
                                    12 + 24 + (8 + 24) + (8 + 24)) == 0);

    free(m.buf);
    return 0;
}

static int case_boundary_min_negative_fullscale(void)
{
    drwav w;
    wp_mem_writer m;
    wp_chunk chunks[WP_MAX_CHUNKS];
    int chunkCount;
    const wp_chunk* peak;
    drwav_int16 samples[3 * 2] = {
        -32768, 0,       /* L is the negative full-scale minimum at frame 0. */
        0,      32767,   /* R is the positive maximum at frame 1. */
        -32768, 32767    /* Equal maxima repeat; earliest frames must be kept. */
    };
    unsigned oneBits;
    float one = 1.0f;

    memcpy(&oneBits, &one, 4);
    TASK_CHECK(oneBits == 0x3F800000u);

    TASK_CHECK(wp_open_peak(&w, &m, 2, 48000, 16, WRITE_PEAK_TEST_TIMESTAMP, NULL, 0) == 0);
    TASK_CHECK(drwav_write_pcm_frames(&w, 3, samples) == 3);
    TASK_CHECK(drwav_uninit(&w) == DRWAV_SUCCESS);

    chunkCount = wp_parse_riff_chunks(m.buf, m.size, chunks);
    peak = wp_find_chunk(chunks, chunkCount, "PEAK");
    TASK_CHECK(peak != NULL);

    /* L: -32768 / 32768 must normalize to exactly 1.0f (bytes 00 00 80 3F). */
    TASK_CHECK(wp_rd_u32le(m.buf + peak->dataOff + 8 + 0 * 8 + 0) == 0x3F800000u);
    TASK_CHECK(m.buf[peak->dataOff + 8 + 0 * 8 + 0] == 0x00);
    TASK_CHECK(m.buf[peak->dataOff + 8 + 0 * 8 + 1] == 0x00);
    TASK_CHECK(m.buf[peak->dataOff + 8 + 0 * 8 + 2] == 0x80);
    TASK_CHECK(m.buf[peak->dataOff + 8 + 0 * 8 + 3] == 0x3F);
    TASK_CHECK(wp_rd_u32le(m.buf + peak->dataOff + 8 + 0 * 8 + 4) == 0);

    /* R: +32767 / 32768 with earliest frame 1. */
    TASK_CHECK(wp_rd_u32le(m.buf + peak->dataOff + 8 + 1 * 8 + 4) == 1);
    {
        float rPeak;
        unsigned rBits;
        float expected = (float)32767u / (float)32768u;
        unsigned expectedBits;
        memcpy(&rPeak, m.buf + peak->dataOff + 8 + 1 * 8, 4);
        memcpy(&rBits, &rPeak, 4);
        memcpy(&expectedBits, &expected, 4);
        TASK_CHECK(rBits == expectedBits);
    }

    TASK_CHECK(wp_verify_peak_buffer(&m, 2, 3, 16, WRITE_PEAK_TEST_TIMESTAMP,
                                    samples, 0, chunks, chunkCount, peak,
                                    12 + 24 + (8 + 12) + (8 + 24)) == 0);
    TASK_CHECK(wp_readback_s16(m.buf, m.size, 3, 2, samples) == 0);

    free(m.buf);
    return 0;
}

static int case_boundary_silent_channel_stores_zero(void)
{
    drwav w;
    wp_mem_writer m;
    wp_chunk chunks[WP_MAX_CHUNKS];
    int chunkCount;
    const wp_chunk* peak;
    drwav_int16 samples[5 * 4];
    unsigned c, f;

    for (f = 0; f < 5; ++f) {
        for (c = 0; c < 4; ++c) {
            samples[f * 4 + c] = 0;
        }
    }
    samples[2 * 4 + 0] = 1234; /* Only channel 0 carries signal, at frame 2. */

    TASK_CHECK(wp_open_peak(&w, &m, 4, 44100, 16, WRITE_PEAK_TEST_TIMESTAMP, NULL, 0) == 0);
    TASK_CHECK(drwav_write_pcm_frames(&w, 5, samples) == 5);
    TASK_CHECK(drwav_uninit(&w) == DRWAV_SUCCESS);

    chunkCount = wp_parse_riff_chunks(m.buf, m.size, chunks);
    peak = wp_find_chunk(chunks, chunkCount, "PEAK");
    TASK_CHECK(peak != NULL);

    /* Channel 0: peak 1234/32768 at frame 2. */
    TASK_CHECK(wp_rd_u32le(m.buf + peak->dataOff + 8 + 0 * 8 + 4) == 2);
    /* Channels 1..3 are silent: float 0.0 (all zero bits) and frame 0. */
    for (c = 1; c < 4; ++c) {
        TASK_CHECK(wp_rd_u32le(m.buf + peak->dataOff + 8 + c * 8 + 0) == 0x00000000u);
        TASK_CHECK(wp_rd_u32le(m.buf + peak->dataOff + 8 + c * 8 + 4) == 0);
    }

    TASK_CHECK(wp_verify_peak_buffer(&m, 4, 5, 16, WRITE_PEAK_TEST_TIMESTAMP,
                                    samples, 0, chunks, chunkCount, peak,
                                    12 + 24 + (8 + 40) + (8 + (8 + 8 * 4))) == 0);
    TASK_CHECK(wp_readback_s16(m.buf, m.size, 5, 4, samples) == 0);

    free(m.buf);
    return 0;
}

static int case_boundary_pcm24_odd_data_padding(void)
{
    drwav w;
    wp_mem_writer m;
    wp_chunk chunks[WP_MAX_CHUNKS];
    int chunkCount;
    const wp_chunk* peak;
    const wp_chunk* dataChunk;
    /* Mono PCM24, 5 frames -> 15 sound bytes (odd) -> one RIFF padding byte. */
    unsigned char samples24[5 * 3] = {
        0x10, 0x27, 0x00, /* f0 = 10000 */
        0x00, 0x4C, 0xFF, /* f1 = -20000 */
        0x00, 0x00, 0x80, /* f2 = -8388608 (negative full scale) */
        0xE8, 0x03, 0x00, /* f3 = 1000 */
        0xFF, 0xFF, 0x7F  /* f4 = 8388607 (one below full scale) */
    };
    size_t expectedFileSize;

    TASK_CHECK(wp_open_peak(&w, &m, 1, 48000, 24, WRITE_PEAK_TEST_TIMESTAMP, NULL, 0) == 0);
    TASK_CHECK(drwav_write_pcm_frames(&w, 5, samples24) == 5);
    TASK_CHECK(drwav_uninit(&w) == DRWAV_SUCCESS);

    chunkCount = wp_parse_riff_chunks(m.buf, m.size, chunks);
    TASK_CHECK(chunkCount == 3);
    dataChunk = wp_find_chunk(chunks, chunkCount, "data");
    peak = wp_find_chunk(chunks, chunkCount, "PEAK");
    TASK_CHECK(dataChunk != NULL && peak != NULL);

    TASK_CHECK(dataChunk->dataOff == 44);
    TASK_CHECK(dataChunk->size == 15); /* Sound length excludes padding. */
    /* data size field at offset 40 must be 15, not 16. */
    TASK_CHECK(wp_rd_u32le(m.buf + 40) == 15);
    /* One padding zero byte immediately after the 15 data bytes (offset 59). */
    TASK_CHECK(m.buf[59] == 0x00);
    /* PEAK starts at offset 60, right after the padding. */
    TASK_CHECK(peak->offset == 60);
    TASK_CHECK(peak->size == 16); /* version + timestamp + one (f32,u32) pair. */
    TASK_CHECK(wp_rd_u32le(m.buf + 4) == 76); /* RIFF size = file size - 8 = 84 - 8. */
    TASK_CHECK(m.size == 84);

    /* The minimum negative 24-bit sample normalizes to exactly 1.0f at frame 2. */
    TASK_CHECK(wp_rd_u32le(m.buf + peak->dataOff + 8 + 0) == 0x3F800000u);
    TASK_CHECK(wp_rd_u32le(m.buf + peak->dataOff + 8 + 4) == 2);

    expectedFileSize = 84;
    TASK_CHECK(wp_verify_peak_buffer(&m, 1, 5, 24, WRITE_PEAK_TEST_TIMESTAMP,
                                    samples24, 1, chunks, chunkCount, peak,
                                    expectedFileSize) == 0);
    TASK_CHECK(wp_readback_s24_s32(m.buf, m.size, 5, 1, samples24) == 0);

    free(m.buf);
    return 0;
}

static int case_boundary_half_frame_writer_fails(void)
{
    drwav w;
    wp_mem_writer m;
    drwav_int16 samples[4]; /* Mono PCM16: one frame is 2 bytes; half a frame is 1. */
    drwav_uint64 written;
    drwav_result closeResult;

    samples[0] = 1000;
    samples[1] = -2000;
    samples[2] = 3000;
    samples[3] = -4000;

    TASK_CHECK(wp_open_peak(&w, &m, 1, 44100, 16, WRITE_PEAK_TEST_TIMESTAMP, NULL, 0) == 0);

    /* Arm the faulty writer only after the header was written successfully. */
    m.armed = 1;
    m.mode = 2;
    m.halfFrameBytes = 1u; /* Exactly half of a 2-byte PCM16 mono frame. */

    written = drwav_write_pcm_frames(&w, 4, samples);
    TASK_CHECK(written < 4);

    closeResult = drwav_uninit(&w);
    TASK_CHECK(closeResult != DRWAV_SUCCESS);
    /* No complete PEAK report may have been emitted. */
    TASK_CHECK(!wp_mem_contains(m.buf, m.size, "PEAK"));
    /* Only the header plus the single committed half-frame byte exist. */
    TASK_CHECK(m.size == 45);

    free(m.buf);
    return 0;
}

static int case_boundary_write_callback_error_fails(void)
{
    drwav w;
    wp_mem_writer m;
    drwav_int16 samples[2 * 2];

    samples[0] = 100;
    samples[1] = -200;
    samples[2] = 300;
    samples[3] = -400;

    TASK_CHECK(wp_open_peak(&w, &m, 2, 44100, 16, WRITE_PEAK_TEST_TIMESTAMP, NULL, 0) == 0);

    m.armed = 1;
    m.mode = 1; /* Write callback returns 0 for every audio write. */

    TASK_CHECK(drwav_write_pcm_frames(&w, 2, samples) == 0);
    TASK_CHECK(drwav_uninit(&w) != DRWAV_SUCCESS);
    TASK_CHECK(!wp_mem_contains(m.buf, m.size, "PEAK"));

    free(m.buf);
    return 0;
}

static int case_boundary_backfill_seek_failure_fails(void)
{
    drwav w;
    wp_mem_writer m;
    drwav_int16 samples[2 * 2] = { 1000, -2000, 3000, -4000 };
    drwav_result closeResult;

    TASK_CHECK(wp_open_peak(&w, &m, 2, 44100, 16, WRITE_PEAK_TEST_TIMESTAMP, NULL, 0) == 0);
    TASK_CHECK(drwav_write_pcm_frames(&w, 2, samples) == 2);

    /* Make every seek fail during close so the lengths cannot be backfilled. */
    m.armed = 1;
    m.mode = 3;

    closeResult = drwav_uninit(&w);
    TASK_CHECK(closeResult != DRWAV_SUCCESS);
    TASK_CHECK(closeResult == DRWAV_BAD_SEEK);
    /* The RIFF size field was never backfilled (still the init placeholder 36). */
    TASK_CHECK(wp_rd_u32le(m.buf + 4) == 36);

    free(m.buf);
    return 0;
}

/* ========================================================================= */
/* compatibility group                                                       */
/* ========================================================================= */

static int case_compatibility_plain_riff_unchanged(void)
{
    drwav w;
    wp_mem_writer m;
    wp_chunk chunks[WP_MAX_CHUNKS];
    int chunkCount;
    const wp_chunk* peak;
    drwav_int16 samples[4 * 2] = { 100, -200, 300, -400, 500, -600, 700, -800 };

    /* Ordinary non-PEAK RIFF write via the existing init entry. */
    TASK_CHECK(wp_open_plain(&w, &m, drwav_container_riff, 2, 44100, 16) == 0);
    TASK_CHECK(drwav_write_pcm_frames(&w, 4, samples) == 4);
    TASK_CHECK(drwav_uninit(&w) == DRWAV_SUCCESS);

    chunkCount = wp_parse_riff_chunks(m.buf, m.size, chunks);
    TASK_CHECK(chunkCount == 2); /* fmt + data only. */
    peak = wp_find_chunk(chunks, chunkCount, "PEAK");
    TASK_CHECK(peak == NULL);
    /* 4 stereo PCM16 frames = 4 * 2 channels * 2 bytes = 16 sound bytes. */
    TASK_CHECK(m.size == 44 + 16);
    TASK_CHECK(wp_rd_u32le(m.buf + 4) == 36 + 16); /* Legacy RIFF size formula. */
    TASK_CHECK(wp_readback_s16(m.buf, m.size, 4, 2, samples) == 0);
    free(m.buf);

    /* Plain RIFF PCM24 with an odd data length keeps the old padding/backfill
     * behavior and still produces no PEAK chunk. */
    {
        drwav w2;
        wp_mem_writer m2;
        wp_chunk chunks2[WP_MAX_CHUNKS];
        int count2;
        unsigned char s24[5 * 3] = {
            0x10, 0x27, 0x00, 0x00, 0x4C, 0xFF, 0x00, 0x00, 0x80,
            0xE8, 0x03, 0x00, 0xFF, 0xFF, 0x7F
        };

        TASK_CHECK(wp_open_plain(&w2, &m2, drwav_container_riff, 1, 48000, 24) == 0);
        TASK_CHECK(drwav_write_pcm_frames(&w2, 5, s24) == 5);
        TASK_CHECK(drwav_uninit(&w2) == DRWAV_SUCCESS);

        count2 = wp_parse_riff_chunks(m2.buf, m2.size, chunks2);
        TASK_CHECK(count2 == 2);
        TASK_CHECK(wp_find_chunk(chunks2, count2, "PEAK") == NULL);
        TASK_CHECK(m2.size == 44 + 15 + 1); /* Sound + one RIFF padding byte. */
        TASK_CHECK(wp_rd_u32le(m2.buf + 40) == 15); /* data sound length. */
        TASK_CHECK(wp_rd_u32le(m2.buf + 4) == 52);  /* Includes the data padding. */
        TASK_CHECK(wp_readback_s24_s32(m2.buf, m2.size, 5, 1, s24) == 0);
        free(m2.buf);
    }

    return 0;
}

static int case_compatibility_peak_rejects_raw(void)
{
    drwav w;
    wp_mem_writer m;
    unsigned char rawBytes[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    drwav_int16 samples[2 * 2] = { 111, -222, 333, -444 };
    wp_chunk chunks[WP_MAX_CHUNKS];
    int chunkCount;
    const wp_chunk* peak;
    size_t sizeAfterInit;

    TASK_CHECK(wp_open_peak(&w, &m, 2, 44100, 16, WRITE_PEAK_TEST_TIMESTAMP, NULL, 0) == 0);
    sizeAfterInit = m.size;
    TASK_CHECK(sizeAfterInit == 44);

    /* The public raw entry is rejected in PEAK mode and appends nothing. */
    TASK_CHECK(drwav_write_raw(&w, sizeof(rawBytes), rawBytes) == 0);
    TASK_CHECK(m.size == sizeAfterInit);
    TASK_CHECK(memcmp(m.buf + 44, rawBytes, 0) == 0); /* No raw bytes landed. */

    /* The PCM frame entry still works and produces a valid PEAK report. */
    TASK_CHECK(drwav_write_pcm_frames(&w, 2, samples) == 2);
    TASK_CHECK(drwav_uninit(&w) == DRWAV_SUCCESS);

    chunkCount = wp_parse_riff_chunks(m.buf, m.size, chunks);
    peak = wp_find_chunk(chunks, chunkCount, "PEAK");
    TASK_CHECK(peak != NULL);
    TASK_CHECK(wp_readback_s16(m.buf, m.size, 2, 2, samples) == 0);

    free(m.buf);
    return 0;
}

static int case_compatibility_rf64_and_w64_readback(void)
{
    drwav w;
    wp_mem_writer m;
    drwav_int16 samples[5] = { 1000, -2000, 3000, -4000, 5000 }; /* Mono PCM16. */

    /* RF64 without the PEAK option: unchanged write + normal read-back. */
    TASK_CHECK(wp_open_plain(&w, &m, drwav_container_rf64, 1, 44100, 16) == 0);
    TASK_CHECK(drwav_write_pcm_frames(&w, 5, samples) == 5);
    TASK_CHECK(drwav_uninit(&w) == DRWAV_SUCCESS);
    TASK_CHECK(memcmp(m.buf, "RF64", 4) == 0);
    TASK_CHECK(wp_mem_contains(m.buf, m.size, "ds64"));
    TASK_CHECK(!wp_mem_contains(m.buf, m.size, "PEAK"));
    TASK_CHECK(wp_readback_s16(m.buf, m.size, 5, 1, samples) == 0);
    free(m.buf);

    /* Wave64 without the PEAK option (odd-ish 10-byte data exercises W64 pad). */
    TASK_CHECK(wp_open_plain(&w, &m, drwav_container_w64, 1, 44100, 16) == 0);
    TASK_CHECK(drwav_write_pcm_frames(&w, 5, samples) == 5);
    TASK_CHECK(drwav_uninit(&w) == DRWAV_SUCCESS);
    TASK_CHECK(memcmp(m.buf, drwavGUID_W64_RIFF, 16) == 0);
    TASK_CHECK(memcmp(m.buf + 40, drwavGUID_W64_FMT, 16) == 0);
    TASK_CHECK(!wp_mem_contains(m.buf, m.size, "PEAK"));
    TASK_CHECK(wp_readback_s16(m.buf, m.size, 5, 1, samples) == 0);
    free(m.buf);

    return 0;
}

static int case_compatibility_sequential_write_unchanged(void)
{
    drwav w;
    wp_mem_writer m;
    drwav_int16 samples[4 * 2] = { 10, -20, 30, -40, 50, -60, 70, -80 };

    TASK_CHECK(wp_open_sequential(&w, &m, 2, 48000, 16, 4) == 0);
    TASK_CHECK(drwav_write_pcm_frames(&w, 4, samples) == 4);
    TASK_CHECK(drwav_uninit(&w) == DRWAV_SUCCESS);

    TASK_CHECK(memcmp(m.buf, "RIFF", 4) == 0);
    TASK_CHECK(!wp_mem_contains(m.buf, m.size, "PEAK"));
    TASK_CHECK(m.size == 44 + 4 * 2 * 2);
    TASK_CHECK(wp_readback_s16(m.buf, m.size, 4, 2, samples) == 0);

    free(m.buf);
    return 0;
}

static int case_compatibility_metadata_order_and_manual_peak(void)
{
    drwav w;
    wp_mem_writer m;
    wp_chunk chunks[WP_MAX_CHUNKS];
    int chunkCount;
    const wp_chunk* metaChunk;
    const wp_chunk* dataChunk;
    const wp_chunk* peak;
    drwav_metadata meta[1];
    unsigned char metaPayload[5] = { 'h', 'e', 'l', 'l', 'o' };
    drwav_int16 samples[3 * 2] = { 100, -200, 300, -400, 500, -600 };
    size_t expectedFileSize;
    int orderOk = 1;
    int i;

    memset(meta, 0, sizeof(meta));
    meta[0].type = drwav_metadata_type_unknown;
    meta[0].data.unknown.chunkLocation = drwav_metadata_location_top_level;
    memcpy(meta[0].data.unknown.id, "XYZ!", 4);
    meta[0].data.unknown.dataSizeInBytes = sizeof(metaPayload);
    meta[0].data.unknown.pData = metaPayload;

    /* PEAK option together with existing metadata: metadata keeps its order
     * (after fmt, before data); PEAK is appended after data padding. */
    TASK_CHECK(wp_open_peak(&w, &m, 2, 44100, 16, WRITE_PEAK_TEST_TIMESTAMP, meta, 1) == 0);
    TASK_CHECK(drwav_write_pcm_frames(&w, 3, samples) == 3);
    TASK_CHECK(drwav_uninit(&w) == DRWAV_SUCCESS);

    chunkCount = wp_parse_riff_chunks(m.buf, m.size, chunks);
    TASK_CHECK(chunkCount == 4); /* fmt, XYZ!, data, PEAK. */
    for (i = 0; i < chunkCount; ++i) {
        if (strcmp(chunks[i].id, "fmt ") == 0 && i != 0) orderOk = 0;
        if (strcmp(chunks[i].id, "XYZ!") == 0 && i != 1) orderOk = 0;
        if (strcmp(chunks[i].id, "data") == 0 && i != 2) orderOk = 0;
        if (strcmp(chunks[i].id, "PEAK") == 0 && i != 3) orderOk = 0;
    }
    TASK_CHECK(orderOk);

    metaChunk = wp_find_chunk(chunks, chunkCount, "XYZ!");
    dataChunk = wp_find_chunk(chunks, chunkCount, "data");
    peak = wp_find_chunk(chunks, chunkCount, "PEAK");
    TASK_CHECK(metaChunk != NULL && dataChunk != NULL && peak != NULL);
    TASK_CHECK(metaChunk->size == 5);
    TASK_CHECK(memcmp(m.buf + metaChunk->dataOff, metaPayload, 5) == 0);
    TASK_CHECK(m.buf[metaChunk->dataOff + 5] == 0x00); /* Odd metadata padding. */
    TASK_CHECK(peak->offset == dataChunk->dataOff + dataChunk->size); /* data even: no pad. */

    expectedFileSize = 12 + 24 + (8 + 5 + 1) + (8 + 12) + (8 + (8 + 8 * 2));
    TASK_CHECK(m.size == expectedFileSize);
    TASK_CHECK(wp_verify_peak_buffer(&m, 2, 3, 16, WRITE_PEAK_TEST_TIMESTAMP,
                                    samples, 0, chunks, chunkCount, peak,
                                    expectedFileSize) == 0);
    TASK_CHECK(wp_readback_s16(m.buf, m.size, 3, 2, samples) == 0);
    free(m.buf);

    /* A hand-made PEAK metadata item is rejected by the PEAK option up front. */
    {
        drwav wBad;
        wp_mem_writer mBad;
        drwav_metadata manualPeak[1];
        unsigned char fakePeakData[8] = { 0 };

        memset(manualPeak, 0, sizeof(manualPeak));
        manualPeak[0].type = drwav_metadata_type_unknown;
        manualPeak[0].data.unknown.chunkLocation = drwav_metadata_location_top_level;
        memcpy(manualPeak[0].data.unknown.id, "PEAK", 4);
        manualPeak[0].data.unknown.dataSizeInBytes = sizeof(fakePeakData);
        manualPeak[0].data.unknown.pData = fakePeakData;

        TASK_CHECK(wp_open_peak(&wBad, &mBad, 2, 44100, 16,
                               WRITE_PEAK_TEST_TIMESTAMP, manualPeak, 1) != 0);
        TASK_CHECK(mBad.buf == NULL); /* Init failed before any output. */
    }

    /* Without the option, a manual PEAK metadata chunk is preserved as ordinary
     * metadata and the ordinary writer still succeeds (behavior unchanged). */
    {
        drwav wPlain;
        wp_mem_writer mPlain;
        drwav_metadata manualPeak[1];
        unsigned char fakePeakData[16] = { 0 };
        drwav_int16 s[2] = { 1234, -5678 };
        wp_chunk pc[WP_MAX_CHUNKS];
        int pcc;
        const wp_chunk* foundManual;

        memset(manualPeak, 0, sizeof(manualPeak));
        manualPeak[0].type = drwav_metadata_type_unknown;
        manualPeak[0].data.unknown.chunkLocation = drwav_metadata_location_top_level;
        memcpy(manualPeak[0].data.unknown.id, "PEAK", 4);
        manualPeak[0].data.unknown.dataSizeInBytes = sizeof(fakePeakData);
        manualPeak[0].data.unknown.pData = fakePeakData;

        memset(&wPlain, 0, sizeof(wPlain));
        memset(&mPlain, 0, sizeof(mPlain));
        {
            drwav_data_format fmt;
            memset(&fmt, 0, sizeof(fmt));
            fmt.container = drwav_container_riff;
            fmt.format = DR_WAVE_FORMAT_PCM;
            fmt.channels = 1;
            fmt.sampleRate = 44100;
            fmt.bitsPerSample = 16;
            TASK_CHECK(drwav_init_write_with_metadata(&wPlain, &fmt, wp_mem_write, wp_mem_seek,
                                                     &mPlain, NULL, manualPeak, 1) != 0);
        }
        TASK_CHECK(drwav_write_pcm_frames(&wPlain, 1, s) == 1);
        TASK_CHECK(drwav_uninit(&wPlain) == DRWAV_SUCCESS);

        pcc = wp_parse_riff_chunks(mPlain.buf, mPlain.size, pc);
        foundManual = wp_find_chunk(pc, pcc, "PEAK");
        TASK_CHECK(foundManual != NULL); /* The hand-made chunk is kept. */
        TASK_CHECK(foundManual->offset < wp_find_chunk(pc, pcc, "data")->offset);
        TASK_CHECK(wp_readback_s16(mPlain.buf, mPlain.size, 1, 1, s) == 0);
        free(mPlain.buf);
    }

    return 0;
}

static int case_compatibility_be_entry_byte_order(void)
{
    drwav w;
    wp_mem_writer m;
    wp_chunk chunks[WP_MAX_CHUNKS];
    int chunkCount;
    const wp_chunk* peak;
    const wp_chunk* dataChunk;
    /* Big-endian PCM16 stereo input for drwav_write_pcm_frames_be(). */
    unsigned char beSamples[4 * 2 * 2];
    drwav_int16 nativeSamples[4 * 2];
    static const drwav_int16 values[4][2] = {
        {  1000,  -1123 },
        {  2000,  -2123 },
        { 30000,  -3123 },  /* L maximum at global frame 2. */
        {  4000,  32000 }   /* R maximum at global frame 3. */
    };
    unsigned f, c;

    for (f = 0; f < 4; ++f) {
        for (c = 0; c < 2; ++c) {
            nativeSamples[f * 2 + c] = values[f][c];
            /* Encode the signed sample's two's-complement bit pattern big-endian. */
            wp_wr_u16be(beSamples + (f * 2 + c) * 2,
                        (unsigned)(uint16_t)values[f][c]);
        }
    }

    TASK_CHECK(wp_open_peak(&w, &m, 2, 44100, 16, WRITE_PEAK_TEST_TIMESTAMP, NULL, 0) == 0);
    TASK_CHECK(drwav_write_pcm_frames_be(&w, 4, beSamples) == 4);
    TASK_CHECK(drwav_uninit(&w) == DRWAV_SUCCESS);

    chunkCount = wp_parse_riff_chunks(m.buf, m.size, chunks);
    peak = wp_find_chunk(chunks, chunkCount, "PEAK");
    dataChunk = wp_find_chunk(chunks, chunkCount, "data");
    TASK_CHECK(peak != NULL && dataChunk != NULL);

    /* The committed data must be little-endian and equal the native samples. */
    TASK_CHECK(memcmp(m.buf + dataChunk->dataOff, nativeSamples, sizeof(nativeSamples)) == 0);

    /* Peaks were decoded from the big-endian input: L max 30000 at frame 2,
     * R max 32000 at frame 3. */
    TASK_CHECK(wp_rd_u32le(m.buf + peak->dataOff + 8 + 0 * 8 + 4) == 2);
    TASK_CHECK(wp_rd_u32le(m.buf + peak->dataOff + 8 + 1 * 8 + 4) == 3);

    TASK_CHECK(wp_readback_s16(m.buf, m.size, 4, 2, nativeSamples) == 0);

    free(m.buf);
    return 0;
}

static int case_compatibility_option_validation(void)
{
    drwav w;
    wp_mem_writer m;
    drwav_data_format fmt;
    drwav_peak_write_options opt;
    drwav_metadata manualPeak[1];
    unsigned char fake[4];

    memset(&fmt, 0, sizeof(fmt));
    memset(&opt, 0, sizeof(opt));
    opt.timestamp = WRITE_PEAK_TEST_TIMESTAMP;

    /* NULL / missing callbacks are rejected. */
    TASK_CHECK(drwav_init_write_peak(NULL, &fmt, &opt, wp_mem_write, wp_mem_seek, &m, NULL) == 0);
    fmt.container = drwav_container_riff;
    fmt.format = DR_WAVE_FORMAT_PCM;
    fmt.channels = 2;
    fmt.sampleRate = 44100;
    fmt.bitsPerSample = 16;
    TASK_CHECK(drwav_init_write_peak(&w, NULL, &opt, wp_mem_write, wp_mem_seek, &m, NULL) == 0);
    TASK_CHECK(drwav_init_write_peak(&w, &fmt, NULL, wp_mem_write, wp_mem_seek, &m, NULL) == 0);
    TASK_CHECK(drwav_init_write_peak(&w, &fmt, &opt, NULL, wp_mem_seek, &m, NULL) == 0);
    TASK_CHECK(drwav_init_write_peak(&w, &fmt, &opt, wp_mem_write, NULL, &m, NULL) == 0);

    /* Unsupported containers / formats / widths / channel counts. */
    fmt.container = drwav_container_rf64;
    TASK_CHECK(drwav_init_write_peak(&w, &fmt, &opt, wp_mem_write, wp_mem_seek, &m, NULL) == 0);
    fmt.container = drwav_container_w64;
    TASK_CHECK(drwav_init_write_peak(&w, &fmt, &opt, wp_mem_write, wp_mem_seek, &m, NULL) == 0);
    fmt.container = drwav_container_riff;
    fmt.format = DR_WAVE_FORMAT_IEEE_FLOAT;
    TASK_CHECK(drwav_init_write_peak(&w, &fmt, &opt, wp_mem_write, wp_mem_seek, &m, NULL) == 0);
    fmt.format = DR_WAVE_FORMAT_EXTENSIBLE;
    TASK_CHECK(drwav_init_write_peak(&w, &fmt, &opt, wp_mem_write, wp_mem_seek, &m, NULL) == 0);
    fmt.format = DR_WAVE_FORMAT_ADPCM;
    TASK_CHECK(drwav_init_write_peak(&w, &fmt, &opt, wp_mem_write, wp_mem_seek, &m, NULL) == 0);
    fmt.format = DR_WAVE_FORMAT_PCM;
    fmt.bitsPerSample = 8;
    TASK_CHECK(drwav_init_write_peak(&w, &fmt, &opt, wp_mem_write, wp_mem_seek, &m, NULL) == 0);
    fmt.bitsPerSample = 32;
    TASK_CHECK(drwav_init_write_peak(&w, &fmt, &opt, wp_mem_write, wp_mem_seek, &m, NULL) == 0);
    fmt.bitsPerSample = 16;
    fmt.channels = 0;
    TASK_CHECK(drwav_init_write_peak(&w, &fmt, &opt, wp_mem_write, wp_mem_seek, &m, NULL) == 0);
    fmt.channels = 9;
    TASK_CHECK(drwav_init_write_peak(&w, &fmt, &opt, wp_mem_write, wp_mem_seek, &m, NULL) == 0);

    /* A hand-made PEAK metadata item is rejected. */
    memset(manualPeak, 0, sizeof(manualPeak));
    manualPeak[0].type = drwav_metadata_type_unknown;
    manualPeak[0].data.unknown.chunkLocation = drwav_metadata_location_top_level;
    memcpy(manualPeak[0].data.unknown.id, "PEAK", 4);
    manualPeak[0].data.unknown.dataSizeInBytes = sizeof(fake);
    manualPeak[0].data.unknown.pData = fake;
    opt.pMetadata = manualPeak;
    opt.metadataCount = 1;
    fmt.channels = 2;
    TASK_CHECK(drwav_init_write_peak(&w, &fmt, &opt, wp_mem_write, wp_mem_seek, &m, NULL) == 0);
    opt.pMetadata = NULL;
    opt.metadataCount = 0;

    /* Supported boundary configurations (1 ch / PCM16 and 8 ch / PCM24) work. */
    {
        drwav w1;
        wp_mem_writer m1;
        drwav_int16 s1 = -1;
        TASK_CHECK(wp_open_peak(&w1, &m1, 1, 8000, 16, 0xDEADBEEFu, NULL, 0) == 0);
        TASK_CHECK(drwav_write_pcm_frames(&w1, 1, &s1) == 1);
        TASK_CHECK(drwav_uninit(&w1) == DRWAV_SUCCESS);
        TASK_CHECK(wp_mem_contains(m1.buf, m1.size, "PEAK"));
        free(m1.buf);
    }
    {
        drwav w8;
        wp_mem_writer m8;
        unsigned char s24[8 * 3];
        unsigned c;
        memset(s24, 0, sizeof(s24));
        for (c = 0; c < 8; ++c) {
            s24[c * 3 + 0] = (unsigned char)(c + 1);
        }
        TASK_CHECK(wp_open_peak(&w8, &m8, 8, 48000, 24, 0x00000000u, NULL, 0) == 0);
        TASK_CHECK(drwav_write_pcm_frames(&w8, 1, s24) == 1);
        TASK_CHECK(drwav_uninit(&w8) == DRWAV_SUCCESS);
        TASK_CHECK(wp_mem_contains(m8.buf, m8.size, "PEAK"));
        free(m8.buf);
    }

    return 0;
}

/* ------------------------------------------------------------------------- */
/* Case registration: the three required groups.                             */
/* ------------------------------------------------------------------------- */

const struct task_case task_cases[] = {
    {"normal",       "stereo_distinct_peak_positions",        case_normal_stereo_distinct_positions},
    {"normal",       "pcm24_peak_and_s32_readback",          case_normal_pcm24_peak_readback},
    {"normal",       "eight_channels_multi_calls",           case_normal_eight_channels_multi_calls},

    {"boundary",     "equal_max_keeps_earliest_frame",       case_boundary_equal_max_keeps_earliest},
    {"boundary",     "min_negative_full_scale",              case_boundary_min_negative_fullscale},
    {"boundary",     "silent_channel_stores_zero",           case_boundary_silent_channel_stores_zero},
    {"boundary",     "pcm24_odd_data_length_padding",        case_boundary_pcm24_odd_data_padding},
    {"boundary",     "half_frame_faulty_writer_fails",        case_boundary_half_frame_writer_fails},
    {"boundary",     "write_callback_error_fails",           case_boundary_write_callback_error_fails},
    {"boundary",     "backfill_seek_failure_fails",          case_boundary_backfill_seek_failure_fails},

    {"compatibility","plain_riff_unchanged",                case_compatibility_plain_riff_unchanged},
    {"compatibility","peak_mode_rejects_raw",               case_compatibility_peak_rejects_raw},
    {"compatibility","rf64_and_w64_readback",               case_compatibility_rf64_and_w64_readback},
    {"compatibility","sequential_write_unchanged",          case_compatibility_sequential_write_unchanged},
    {"compatibility","metadata_order_and_manual_peak",      case_compatibility_metadata_order_and_manual_peak},
    {"compatibility","be_entry_byte_order",                  case_compatibility_be_entry_byte_order},
    {"compatibility","option_validation",                    case_compatibility_option_validation}
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
