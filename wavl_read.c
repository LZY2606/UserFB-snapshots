/*
This translation unit deliberately does not define DR_WAV_IMPLEMENTATION. The
build links it alongside another TU (the test/probe driver) that owns the dr_wav
implementation, so only the public API and struct layout are used here. The single
sealed state block is released through the allocation callbacks by drwav_uninit().
*/
#include "dr_wav.h"
#include "wavl_read.h"

#include <stdlib.h>
#include <string.h>

/*
Implementation notes
====================

The dr_wav read/seek engine only knows how to walk one contiguous, byte-addressed
PCM region. A wavl timeline is not contiguous on disk: "slnt" subchunks contribute
frames that are not stored anywhere. We therefore present the engine with a virtual
byte stream of totalPCMFrameCount * bytesPerFrame bytes and back it with three
callbacks (read/seek/tell) that materialize frames on demand:

  - a frame inside a "data" segment is copied straight from the source buffer;
  - a frame inside a "slnt" segment is the frame most recently decoded before the
    silence run (zero if the run starts at the beginning of the timeline).

Because every slnt frame is synthesized, a silence run can be arbitrarily long
without any allocation proportional to its length. At init time the timeline is
described by a small segment descriptor array; the state block and that array are
sealed into a single allocation which is handed to drwav_uninit() through pMetadata.

Seeking is expressed by the engine purely as byte offsets into this virtual stream,
so backwards seeks, seeks that land in the middle of an slnt run and seeks to the
very end all resolve to exactly the same frames a sequential read would produce.

The source buffer is referenced, never copied. Its lifetime stays with the caller.
*/

typedef enum
{
    WAVL_SEGMENT_DATA = 0,
    WAVL_SEGMENT_SLNT = 1
} wavl_segment_type;

typedef struct
{
    wavl_segment_type type;
    drwav_uint64 startFrame;   /* First frame (inclusive) of this segment on the timeline. */
    drwav_uint64 frameCount;   /* Frames contributed by this segment (always > 0). */

    /* DATA: byte offset in the source buffer of the first frame. */
    /* SLNT: byte offset in the source buffer of the frame to repeat, when holdValid is set. */
    size_t dataOffset;
    drwav_bool32 holdValid;    /* SLNT only: DRWAV_FALSE means hold silence (zero). */
} wavl_segment;

typedef struct
{
    const drwav_uint8* buffer;
    size_t bufferSize;

    drwav_uint16 channels;
    drwav_uint32 bytesPerFrame;

    wavl_segment* segments;    /* After sealing, points one past this header, inside the same block. */
    size_t segmentCount;
    size_t segmentCapacity;
    drwav_bool32 sealed;       /* DRWAV_TRUE once segments live inline and must not be freed separately. */

    drwav_uint64 totalFrames;
    drwav_uint64 totalBytes;

    drwav_uint64 virtualPos;   /* Current byte position in the virtual PCM stream. */
} wavl_state;

/* ------------------------------------------------------------------ */
/* Allocation callbacks. drwav_uninit() frees pMetadata through these, */
/* which is how the single sealed state block is released.             */
/* ------------------------------------------------------------------ */

static void* wavl_malloc(size_t sz, void* userData)
{
    (void)userData;
    return malloc(sz);
}

static void* wavl_realloc(void* p, size_t sz, void* userData)
{
    (void)userData;
    return realloc(p, sz);
}

static void wavl_free(void* p, void* userData)
{
    (void)userData;
    free(p);
}

/* ------------------------------------------------------------------ */
/* Bounds-checked little-endian readers over the source buffer.        */
/* ------------------------------------------------------------------ */

static const drwav_uint8* wavl_peek(const wavl_state* st, size_t offset, size_t size)
{
    if (size > st->bufferSize || offset > st->bufferSize - size) {
        return NULL;
    }

    return st->buffer + offset;
}

static drwav_bool32 wavl_read_u16(const wavl_state* st, size_t offset, drwav_uint16* valueOut)
{
    const drwav_uint8* p = wavl_peek(st, offset, 2);
    if (p == NULL) {
        return DRWAV_FALSE;
    }

    *valueOut = drwav_bytes_to_u16(p);
    return DRWAV_TRUE;
}

static drwav_bool32 wavl_read_u32(const wavl_state* st, size_t offset, drwav_uint32* valueOut)
{
    const drwav_uint8* p = wavl_peek(st, offset, 4);
    if (p == NULL) {
        return DRWAV_FALSE;
    }

    *valueOut = drwav_bytes_to_u32(p);
    return DRWAV_TRUE;
}

/* ------------------------------------------------------------------ */
/* Segment list growth (only used before sealing).                     */
/* ------------------------------------------------------------------ */

static drwav_bool32 wavl_push_segment(wavl_state* st, const wavl_segment* segment)
{
    wavl_segment* grown;
    size_t newCapacity;

    if (segment->frameCount == 0) {
        return DRWAV_TRUE;  /* Zero-length segments contribute nothing. */
    }

    if (st->segmentCount == st->segmentCapacity) {
        newCapacity = (st->segmentCapacity == 0) ? 8 : st->segmentCapacity * 2;
        grown = (wavl_segment*)realloc(st->segments, newCapacity * sizeof(*grown));
        if (grown == NULL) {
            return DRWAV_FALSE;
        }

        st->segments = grown;
        st->segmentCapacity = newCapacity;
    }

    st->segments[st->segmentCount] = *segment;
    st->segmentCount += 1;
    return DRWAV_TRUE;
}

/* Collapse the state header and the segment array into one heap block. */
static drwav_bool32 wavl_seal(wavl_state** pState)
{
    wavl_state* st = *pState;
    wavl_segment* oldSegments = st->segments;
    wavl_state* combined;

    combined = (wavl_state*)realloc(st, sizeof(*st) + st->segmentCount * sizeof(wavl_segment));
    if (combined == NULL) {
        return DRWAV_FALSE;
    }

    st = combined;
    if (st->segmentCount > 0) {
        memcpy((drwav_uint8*)st + sizeof(*st), oldSegments, st->segmentCount * sizeof(wavl_segment));
    }
    free(oldSegments);

    st->segments = (wavl_segment*)((drwav_uint8*)st + sizeof(*st));
    st->segmentCapacity = st->segmentCount;
    st->sealed = DRWAV_TRUE;
    *pState = st;
    return DRWAV_TRUE;
}

/* Largest index whose startFrame is <= frame. Segments tile [0, totalFrames). */
static size_t wavl_find_segment(const wavl_state* st, drwav_uint64 frame)
{
    size_t lo = 0;
    size_t hi = st->segmentCount;

    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (st->segments[mid].startFrame <= frame) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }

    return (lo == 0) ? 0 : lo - 1;
}

/* ------------------------------------------------------------------ */
/* Virtual stream callbacks handed to the dr_wav engine.               */
/* ------------------------------------------------------------------ */

static size_t wavl_on_read(void* pUserData, void* pBufferOut, size_t bytesToRead)
{
    wavl_state* st = (wavl_state*)pUserData;
    drwav_uint8* out;
    drwav_uint64 startFrame;
    drwav_uint64 framesToEmit;
    drwav_uint64 frameIndex;
    size_t segmentIndex;
    size_t i;

    if (st == NULL || pBufferOut == NULL || bytesToRead == 0) {
        return 0;
    }

    /* Never read past the end of the virtual stream. */
    if ((drwav_uint64)bytesToRead > st->totalBytes - st->virtualPos) {
        bytesToRead = (size_t)(st->totalBytes - st->virtualPos);
    }

    if (bytesToRead == 0 || st->bytesPerFrame == 0) {
        return 0;
    }

    /* The engine always requests whole PCM frames; drop any partial tail defensively. */
    framesToEmit = bytesToRead / st->bytesPerFrame;
    startFrame = st->virtualPos / st->bytesPerFrame;
    segmentIndex = wavl_find_segment(st, startFrame);
    frameIndex = startFrame;
    out = (drwav_uint8*)pBufferOut;

    for (i = 0; i < framesToEmit; ++i) {
        const wavl_segment* segment;
        drwav_uint64 localFrame;
        const drwav_uint8* src;

        while (segmentIndex + 1 < st->segmentCount &&
               frameIndex >= st->segments[segmentIndex].startFrame + st->segments[segmentIndex].frameCount) {
            segmentIndex += 1;
        }

        segment = &st->segments[segmentIndex];
        localFrame = frameIndex - segment->startFrame;

        if (segment->type == WAVL_SEGMENT_DATA) {
            src = st->buffer + segment->dataOffset + (size_t)(localFrame * st->bytesPerFrame);
            memcpy(out, src, st->bytesPerFrame);
        } else if (segment->holdValid) {
            src = st->buffer + segment->dataOffset;
            memcpy(out, src, st->bytesPerFrame);
        } else {
            memset(out, 0, st->bytesPerFrame);  /* Silence before the first data. */
        }

        out += st->bytesPerFrame;
        frameIndex += 1;
    }

    st->virtualPos += bytesToRead;
    return bytesToRead;
}

static drwav_bool32 wavl_on_seek(void* pUserData, int offset, drwav_seek_origin origin)
{
    wavl_state* st = (wavl_state*)pUserData;
    drwav_int64 newPos;

    if (st == NULL) {
        return DRWAV_FALSE;
    }

    if (origin == DRWAV_SEEK_SET) {
        newPos = 0;
    } else if (origin == DRWAV_SEEK_CUR) {
        newPos = (drwav_int64)st->virtualPos;
    } else if (origin == DRWAV_SEEK_END) {
        newPos = (drwav_int64)st->totalBytes;
    } else {
        return DRWAV_FALSE;
    }

    newPos += offset;
    if (newPos < 0 || (drwav_uint64)newPos > st->totalBytes) {
        return DRWAV_FALSE;
    }

    st->virtualPos = (drwav_uint64)newPos;
    return DRWAV_TRUE;
}

static drwav_bool32 wavl_on_tell(void* pUserData, drwav_int64* pCursor)
{
    wavl_state* st = (wavl_state*)pUserData;

    if (st == NULL || pCursor == NULL) {
        return DRWAV_FALSE;
    }

    *pCursor = (drwav_int64)st->virtualPos;
    return DRWAV_TRUE;
}

/* ------------------------------------------------------------------ */
/* Parsing                                                             */
/* ------------------------------------------------------------------ */

/* Parse the subchunks of one LIST/wavl region. [contentStart, contentEnd). */
static drwav_bool32 wavl_parse_wavl(wavl_state* st, size_t contentStart, size_t contentEnd,
                                    drwav_uint64* timelineFrames)
{
    size_t pos = contentStart;
    drwav_uint64 timeline = *timelineFrames;
    size_t lastDataOffset = 0;
    drwav_uint64 lastDataFrameCount = 0;
    drwav_bool32 hasLastData = DRWAV_FALSE;

    while (pos < contentEnd) {
        const drwav_uint8* header;
        drwav_uint32 subSize;
        size_t bodyStart;
        size_t paddedEnd;
        drwav_uint8 id[4];
        drwav_uint64 frameCount;

        /* A subchunk header needs 8 bytes; a 1..7 byte remainder is truncation. */
        header = wavl_peek(st, pos, 8);
        if (header == NULL) {
            return DRWAV_FALSE;
        }

        memcpy(id, header, 4);
        subSize = drwav_bytes_to_u32(header + 4);
        bodyStart = pos + 8;

        if (subSize > contentEnd - bodyStart) {
            return DRWAV_FALSE;  /* Subchunk body (and its padding) must fit the parent LIST. */
        }

        paddedEnd = bodyStart + subSize + (subSize & 1);
        if (paddedEnd > contentEnd) {
            return DRWAV_FALSE;
        }

        if (drwav_fourcc_equal(id, "data")) {
            wavl_segment segment;

            if ((subSize % st->bytesPerFrame) != 0) {
                return DRWAV_FALSE;  /* data must hold whole frames. */
            }

            frameCount = subSize / st->bytesPerFrame;
            if (frameCount > 0) {
                segment.type = WAVL_SEGMENT_DATA;
                segment.startFrame = timeline;
                segment.frameCount = frameCount;
                segment.dataOffset = bodyStart;
                segment.holdValid = DRWAV_FALSE;
                if (!wavl_push_segment(st, &segment)) {
                    return DRWAV_FALSE;
                }

                lastDataOffset = bodyStart;
                lastDataFrameCount = frameCount;
                hasLastData = DRWAV_TRUE;
            }

            timeline += frameCount;
        } else if (drwav_fourcc_equal(id, "slnt")) {
            drwav_uint32 silenceFrames;
            wavl_segment segment;

            if (subSize != 4) {
                return DRWAV_FALSE;  /* slnt must be exactly one little-endian uint32. */
            }

            if (!wavl_read_u32(st, bodyStart, &silenceFrames)) {
                return DRWAV_FALSE;
            }

            segment.type = WAVL_SEGMENT_SLNT;
            segment.startFrame = timeline;
            segment.frameCount = silenceFrames;
            segment.holdValid = hasLastData;
            segment.dataOffset = hasLastData
                ? lastDataOffset + (size_t)((lastDataFrameCount - 1) * st->bytesPerFrame)
                : 0;
            if (!wavl_push_segment(st, &segment)) {
                return DRWAV_FALSE;
            }

            timeline += silenceFrames;
        }
        /* Any other subchunk id is unknown and skipped, but still bounds-checked above. */

        pos = paddedEnd;
    }

    *timelineFrames = timeline;
    return DRWAV_TRUE;
}

DRWAV_API drwav_bool32 drwav_init_wavl_memory(drwav* pWav, const void* data, size_t dataSize)
{
    wavl_state* st;
    const drwav_uint8* buffer;
    drwav_uint32 riffSize;
    size_t riffEnd;
    size_t pos;
    drwav_fmt fmt;
    drwav_bool32 haveFmt = DRWAV_FALSE;
    drwav_bool32 haveWavl = DRWAV_FALSE;
    drwav_uint64 timelineFrames = 0;

    if (pWav == NULL || data == NULL || dataSize == 0) {
        return DRWAV_FALSE;
    }

    /* Leave a clean object even if parsing later fails, mirroring drwav_preinit(). */
    memset(pWav, 0, sizeof(*pWav));

    st = (wavl_state*)calloc(1, sizeof(*st));
    if (st == NULL) {
        return DRWAV_FALSE;
    }

    buffer = (const drwav_uint8*)data;
    st->buffer = buffer;
    st->bufferSize = dataSize;

    /* RIFF header: "RIFF", size, "WAVE". */
    if (wavl_peek(st, 0, 12) == NULL ||
        !drwav_fourcc_equal(buffer, "RIFF") ||
        !drwav_fourcc_equal(buffer + 8, "WAVE")) {
        goto fail;
    }

    riffSize = drwav_bytes_to_u32(buffer + 4);
    if (riffSize > dataSize - 8) {
        riffEnd = dataSize;  /* Declared size runs past the buffer; the real bound is the buffer. */
    } else {
        riffEnd = 8 + (size_t)riffSize;
    }

    memset(&fmt, 0, sizeof(fmt));

    for (pos = 12; pos < riffEnd; ) {
        const drwav_uint8* header;
        drwav_uint32 chunkSize;
        size_t bodyStart;
        size_t paddedEnd;
        drwav_uint8 chunkId[4];

        header = wavl_peek(st, pos, 8);
        if (header == NULL) {
            goto fail;  /* Truncated chunk header. */
        }

        memcpy(chunkId, header, 4);
        chunkSize = drwav_bytes_to_u32(header + 4);
        bodyStart = pos + 8;

        if (chunkSize > riffEnd - bodyStart) {
            goto fail;  /* Truncated chunk body. */
        }

        paddedEnd = bodyStart + chunkSize + (chunkSize & 1);
        if (paddedEnd > riffEnd) {
            goto fail;
        }

        if (drwav_fourcc_equal(chunkId, "fmt ")) {
            drwav_uint16 formatTag;
            drwav_uint16 channels;
            drwav_uint16 blockAlign;
            drwav_uint16 bitsPerSample;
            drwav_uint32 sampleRate;
            drwav_uint32 avgBytesPerSec;

            if (chunkSize < 16) {
                goto fail;
            }
            if (!wavl_read_u16(st, bodyStart + 0, &formatTag) ||
                !wavl_read_u16(st, bodyStart + 2, &channels) ||
                !wavl_read_u32(st, bodyStart + 4, &sampleRate) ||
                !wavl_read_u32(st, bodyStart + 8, &avgBytesPerSec) ||
                !wavl_read_u16(st, bodyStart + 12, &blockAlign) ||
                !wavl_read_u16(st, bodyStart + 14, &bitsPerSample)) {
                goto fail;
            }

            /* Little-endian RIFF PCM16, mono or stereo only. */
            if (formatTag != DR_WAVE_FORMAT_PCM || bitsPerSample != 16 ||
                (channels != 1 && channels != 2) || blockAlign != (drwav_uint16)(channels * 2)) {
                goto fail;
            }

            fmt.formatTag = formatTag;
            fmt.channels = channels;
            fmt.sampleRate = sampleRate;
            fmt.avgBytesPerSec = avgBytesPerSec;
            fmt.blockAlign = blockAlign;
            fmt.bitsPerSample = bitsPerSample;
            st->channels = channels;
            st->bytesPerFrame = (drwav_uint32)channels * 2;
            haveFmt = DRWAV_TRUE;
        } else if (drwav_fourcc_equal(chunkId, "data")) {
            /* A top-level data chunk means this is not a wavl file. */
            goto fail;
        } else if (drwav_fourcc_equal(chunkId, "LIST")) {
            drwav_uint8 listType[4];
            size_t contentStart;
            size_t contentEnd;

            if (chunkSize < 4 || wavl_peek(st, bodyStart, 4) == NULL) {
                goto fail;
            }

            memcpy(listType, buffer + bodyStart, 4);
            contentStart = bodyStart + 4;
            contentEnd = bodyStart + chunkSize;  /* Subchunks live inside the declared LIST size. */

            if (drwav_fourcc_equal(listType, "wavl")) {
                if (haveWavl) {
                    goto fail;  /* Only one wavl list is allowed. */
                }
                if (!haveFmt) {
                    goto fail;  /* Need the frame size from fmt before interpreting subchunks. */
                }
                if (!wavl_parse_wavl(st, contentStart, contentEnd, &timelineFrames)) {
                    goto fail;
                }
                haveWavl = DRWAV_TRUE;
            }
            /* Any other LIST type (INFO, adtl, ...) is skipped as an ordinary unknown chunk. */
        }

        pos = paddedEnd;
    }

    if (!haveFmt || !haveWavl) {
        goto fail;
    }

    /* Guard against overflow when turning the frame timeline into a byte size. */
    if (st->bytesPerFrame == 0 || timelineFrames > (drwav_uint64)(-1) / st->bytesPerFrame) {
        goto fail;
    }

    /* One allocation for the header and the segment table, owned by drwav_uninit(). */
    if (!wavl_seal(&st)) {
        goto fail;
    }

    st->totalFrames = timelineFrames;
    st->totalBytes = timelineFrames * st->bytesPerFrame;
    st->virtualPos = 0;

    /*
    Hand the synthesized stream to the stock dr_wav engine. drwav_preinit() is
    private; the object was zeroed above, so install the virtual-stream callbacks
    and the allocation callbacks used later by drwav_uninit().
    */
    pWav->onRead = wavl_on_read;
    pWav->onSeek = wavl_on_seek;
    pWav->onTell = wavl_on_tell;
    pWav->pUserData = st;
    pWav->allocationCallbacks.pUserData = NULL;
    pWav->allocationCallbacks.onMalloc = wavl_malloc;
    pWav->allocationCallbacks.onRealloc = wavl_realloc;
    pWav->allocationCallbacks.onFree = wavl_free;

    pWav->container = drwav_container_riff;
    pWav->fmt = fmt;
    pWav->sampleRate = fmt.sampleRate;
    pWav->channels = fmt.channels;
    pWav->bitsPerSample = fmt.bitsPerSample;
    pWav->translatedFormatTag = DR_WAVE_FORMAT_PCM;

    pWav->dataChunkDataPos = 0;
    pWav->dataChunkDataSize = st->totalBytes;
    pWav->bytesRemaining = st->totalBytes;
    pWav->readCursorInPCMFrames = 0;
    pWav->totalPCMFrameCount = st->totalFrames;

    /*
    drwav_uninit() releases pMetadata through the allocation callbacks above.
    Alias the single sealed state block there so the existing uninit path frees it.
    No metadata objects are exposed, so metadataCount stays zero.
    */
    pWav->pMetadata = (drwav_metadata*)st;
    pWav->metadataCount = 0;

    return DRWAV_TRUE;

fail:
    if (st != NULL) {
        if (!st->sealed) {
            free(st->segments);
        }
        free(st);
    }
    return DRWAV_FALSE;
}
