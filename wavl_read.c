/*
Opt-in WAVL reader. See wavl_read.h for the supported subset.

Design notes:
  The audio payload is never copied out of the caller's buffer. A "slnt" gap is
  represented by one small segment that carries the frame to repeat, so a gap
  of any length costs a constant amount of memory.

  The drwav object is given a synthetic, contiguous byte stream made of the
  data chunks and generated slnt frames. Its own read/seek machinery (and
  therefore drwav_read_pcm_frames(), the s16/f32 converters, seek and cursor
  reporting) then operates unchanged on top of two small callbacks.

  Segment storage lives in a single allocation which is reachable through
  pWav->pMetadata so that the stock drwav_uninit() releases it.
*/

#include "wavl_read.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

typedef struct
{
    drwav_uint8  isSlnt;
    drwav_uint8  padding[3];
    drwav_uint64 frames;
    const drwav_uint8* pData;   /* "data" segments only. */
    drwav_int16  hold[2];       /* "slnt" segments only: frame to repeat. */
} wavl_seg;

typedef struct
{
    wavl_seg*    pSegs;
    drwav_uint32 segCount;
    drwav_uint32 bytesPerFrame;
    drwav_uint64 totalBytes;
    drwav_uint64 cursor;        /* Current position in the synthetic stream. */
    drwav_uint32 curSeg;
    drwav_uint64 curSegStart;   /* Synthetic byte offset where curSeg starts. */
} wavl_state;


static void* wavl__malloc(size_t sz, void* pUserData)
{
    (void)pUserData;
    return malloc(sz);
}

static void wavl__free(void* p, void* pUserData)
{
    (void)pUserData;
    free(p);
}

static drwav_uint16 wavl__u16le(const drwav_uint8* p)
{
    return (drwav_uint16)((drwav_uint16)p[0] | ((drwav_uint16)p[1] << 8));
}

static drwav_uint32 wavl__u32le(const drwav_uint8* p)
{
    return ((drwav_uint32)p[0] << 0) | ((drwav_uint32)p[1] << 8) | ((drwav_uint32)p[2] << 16) | ((drwav_uint32)p[3] << 24);
}

static drwav_bool32 wavl__fourcc(const drwav_uint8* p, const char* fourcc)
{
    return p[0] == (drwav_uint8)fourcc[0] && p[1] == (drwav_uint8)fourcc[1] && p[2] == (drwav_uint8)fourcc[2] && p[3] == (drwav_uint8)fourcc[3];
}

static drwav_int16 wavl__s16le(const drwav_uint8* p)
{
    drwav_uint16 u = wavl__u16le(p);
    if (u >= 0x8000) {
        return (drwav_int16)((drwav_int32)u - 65536);
    } else {
        return (drwav_int16)u;
    }
}

static drwav_uint64 wavl__seg_bytes(const wavl_state* pState, const wavl_seg* pSeg)
{
    return pSeg->frames * (drwav_uint64)pState->bytesPerFrame;
}

/*
Moves the (curSeg, curSegStart) pair to the segment containing the synthetic
byte position "abs". Zero-length segments are skipped naturally.
*/
static void wavl__locate(wavl_state* pState, drwav_uint64 abs)
{
    drwav_uint32 i;
    drwav_uint64 pos;

    if (abs < pState->curSegStart) {
        i = 0;
        pos = 0;
    } else {
        i = pState->curSeg;
        pos = pState->curSegStart;
    }

    while (i < pState->segCount) {
        drwav_uint64 segBytes = wavl__seg_bytes(pState, &pState->pSegs[i]);
        if (abs < pos + segBytes) {
            break;
        }
        pos += segBytes;
        i += 1;
    }

    pState->curSeg      = i;
    pState->curSegStart = pos;
}

static void wavl__build_slnt_pattern(const wavl_seg* pSeg, drwav_uint8* pPattern)
{
    pPattern[0] = (drwav_uint8)((drwav_uint16)pSeg->hold[0] >> 0);
    pPattern[1] = (drwav_uint8)((drwav_uint16)pSeg->hold[0] >> 8);
    pPattern[2] = (drwav_uint8)((drwav_uint16)pSeg->hold[1] >> 0);
    pPattern[3] = (drwav_uint8)((drwav_uint16)pSeg->hold[1] >> 8);
}

/*
Read callback for the synthetic stream. If pBufferOut is NULL this behaves like
a seek, which keeps it correct should a caller ever use it that way.
*/
static size_t wavl__on_read(void* pUserData, void* pBufferOut, size_t bytesToRead)
{
    wavl_state* pState = (wavl_state*)pUserData;
    size_t bytesRead = 0;
    drwav_uint8* pOut = (drwav_uint8*)pBufferOut;

    if (pState == NULL) {
        return 0;
    }
    if (pState->cursor >= pState->totalBytes) {
        return 0;
    }

    {
        drwav_uint64 remainingInStream = pState->totalBytes - pState->cursor;
        if ((drwav_uint64)bytesToRead > remainingInStream) {
            bytesToRead = (size_t)remainingInStream;
        }
    }

    /*
    Re-locate defensively: curSeg/curSegStart are a cache and this keeps the
    subtraction below well-defined even if they were ever left inconsistent.
    */
    wavl__locate(pState, pState->cursor);

    while (bytesRead < bytesToRead) {
        wavl_seg* pSeg;
        drwav_uint64 segBytes;
        drwav_uint64 offsetInSeg;
        size_t n;

        if (pState->curSeg >= pState->segCount) {
            break;
        }

        pSeg = &pState->pSegs[pState->curSeg];
        segBytes = wavl__seg_bytes(pState, pSeg);
        offsetInSeg = pState->cursor - pState->curSegStart;

        {
            drwav_uint64 available = segBytes - offsetInSeg;
            size_t stillWant = bytesToRead - bytesRead;
            n = (size_t)((drwav_uint64)stillWant < available ? (drwav_uint64)stillWant : available);
        }

        if (pBufferOut != NULL && n > 0) {
            if (pSeg->isSlnt) {
                drwav_uint8 pattern[4];
                size_t i;
                wavl__build_slnt_pattern(pSeg, pattern);
                for (i = 0; i < n; ++i) {
                    pOut[bytesRead + i] = pattern[(size_t)((offsetInSeg + (drwav_uint64)i) % pState->bytesPerFrame)];
                }
            } else {
                memcpy(pOut + bytesRead, pSeg->pData + offsetInSeg, n);
            }
        }

        bytesRead += n;
        pState->cursor += n;

        if (offsetInSeg + n >= segBytes) {
            /* Segment exhausted (this also advances past zero-length segments). */
            pState->curSegStart += segBytes;
            pState->curSeg += 1;
        }
    }

    return bytesRead;
}

static drwav_bool32 wavl__on_seek(void* pUserData, int offset, drwav_seek_origin origin)
{
    wavl_state* pState = (wavl_state*)pUserData;
    drwav_int64 base;

    if (pState == NULL) {
        return DRWAV_FALSE;
    }

    if (origin == DRWAV_SEEK_SET) {
        base = 0;
    } else if (origin == DRWAV_SEEK_CUR) {
        base = (drwav_int64)pState->cursor;
    } else if (origin == DRWAV_SEEK_END) {
        base = (drwav_int64)pState->totalBytes;
    } else {
        return DRWAV_FALSE;
    }

    {
        drwav_int64 newCursor = base + (drwav_int64)offset;
        if (newCursor < 0) {
            return DRWAV_FALSE;
        }
        if ((drwav_uint64)newCursor > pState->totalBytes) {
            return DRWAV_FALSE;
        }

        pState->cursor = (drwav_uint64)newCursor;
        wavl__locate(pState, pState->cursor);
    }

    return DRWAV_TRUE;
}


DRWAV_API drwav_bool32 drwav_init_wavl_memory(drwav* pWav, const void* pData, size_t dataSize)
{
    const drwav_uint8* data = (const drwav_uint8*)pData;
    drwav_uint64 riffEnd;
    drwav_uint64 pos;
    drwav_uint32 riffSize;
    drwav_bool32 haveFmt  = DRWAV_FALSE;
    drwav_bool32 haveWavl = DRWAV_FALSE;
    drwav_uint8  fmtData[16];
    drwav_uint64 wavlPayload;
    drwav_uint64 wavlSize = 0;
    drwav_uint16 channels = 0;
    drwav_uint16 sampleRate = 0;
    drwav_uint32 bytesPerFrame = 0;
    drwav_uint64 totalFrames = 0;
    drwav_uint32 segCount = 0;
    size_t blockSize;
    size_t segsOffset;
    void* pBlock;
    wavl_state* pState;
    wavl_seg* pSegs;
    drwav_uint64 childPos;
    drwav_uint64 childEnd;
    drwav_uint32 iSeg;
    drwav_int16 hold[2];

    if (pWav == NULL || pData == NULL) {
        return DRWAV_FALSE;
    }

    memset(pWav, 0, sizeof(*pWav));

    /* RIFF header and top-level chunk walk. */
    if (dataSize < 12) {
        return DRWAV_FALSE;
    }
    if (!wavl__fourcc(data, "RIFF") || !wavl__fourcc(data + 8, "WAVE")) {
        return DRWAV_FALSE;
    }

    riffSize = wavl__u32le(data + 4);
    if (riffSize < 4) {
        return DRWAV_FALSE;
    }
    if ((drwav_uint64)riffSize > (drwav_uint64)dataSize - 8) {
        return DRWAV_FALSE;   /* Declared RIFF payload is truncated. */
    }
    riffEnd = 8 + (drwav_uint64)riffSize;

    pos = 12;
    while (pos < riffEnd) {
        drwav_uint64 chunkSize;
        drwav_uint64 payload;
        drwav_uint64 next;

        if (riffEnd - pos < 8) {
            return DRWAV_FALSE;   /* Trailing bytes do not form a chunk header. */
        }

        chunkSize = (drwav_uint64)wavl__u32le(data + pos + 4);
        payload   = pos + 8;
        if (chunkSize > riffEnd - payload) {
            return DRWAV_FALSE;   /* Top-level chunk payload truncated. */
        }

        next = payload + chunkSize;
        if (chunkSize & 1) {
            next += 1;
        }
        if (next > riffEnd) {
            return DRWAV_FALSE;   /* Missing alignment byte. */
        }

        if (wavl__fourcc(data + pos, "fmt ")) {
            if (chunkSize < 16) {
                return DRWAV_FALSE;
            }
            if (!haveFmt) {
                memcpy(fmtData, data + payload, sizeof(fmtData));
                haveFmt = DRWAV_TRUE;
            }
        } else if (wavl__fourcc(data + pos, "data")) {
            /* A normal data chunk at the top level is not a WAVL file. */
            return DRWAV_FALSE;
        } else if (wavl__fourcc(data + pos, "LIST") && chunkSize >= 4) {
            if (wavl__fourcc(data + payload, "wavl")) {
                if (haveWavl) {
                    return DRWAV_FALSE;   /* More than one wavl list. */
                }
                haveWavl   = DRWAV_TRUE;
                wavlPayload = payload;
                wavlSize    = chunkSize;
            }
        }

        pos = next;
    }

    if (pos != riffEnd || !haveFmt || !haveWavl) {
        return DRWAV_FALSE;
    }

    /* Format validation: PCM16, mono or stereo. */
    if (wavl__u16le(fmtData + 0) != DR_WAVE_FORMAT_PCM) {
        return DRWAV_FALSE;
    }
    channels = wavl__u16le(fmtData + 2);
    if (channels != 1 && channels != 2) {
        return DRWAV_FALSE;
    }
    if (wavl__u16le(fmtData + 12) != (drwav_uint16)(channels * 2)) {
        return DRWAV_FALSE;   /* Block align must match 16-bit samples. */
    }
    if (wavl__u16le(fmtData + 14) != 16) {
        return DRWAV_FALSE;
    }
    sampleRate    = wavl__u16le(fmtData + 4);
    bytesPerFrame = (drwav_uint32)channels * 2u;

    /*
    First pass over the wavl children: validate boundaries and count segments
    so segment memory can be a single allocation.
    */
    if (wavlSize < 4) {
        return DRWAV_FALSE;
    }
    childPos = wavlPayload + 4;
    childEnd = wavlPayload + wavlSize;

    while (childPos < childEnd) {
        drwav_uint64 chunkSize;
        drwav_uint64 payload;
        drwav_uint64 next;
        drwav_uint64 frames = 0;

        if (childEnd - childPos < 8) {
            return DRWAV_FALSE;   /* Trailing bytes, or a truncated child header. */
        }

        chunkSize = (drwav_uint64)wavl__u32le(data + childPos + 4);
        payload   = childPos + 8;
        if (chunkSize > childEnd - payload) {
            return DRWAV_FALSE;   /* Child payload runs past the parent LIST. */
        }

        next = payload + chunkSize;
        if (chunkSize & 1) {
            next += 1;
        }
        if (next > childEnd) {
            return DRWAV_FALSE;   /* Alignment byte runs past the parent LIST. */
        }

        if (wavl__fourcc(data + childPos, "data")) {
            if (chunkSize % bytesPerFrame != 0) {
                return DRWAV_FALSE;   /* Data must contain whole PCM frames. */
            }
            frames = chunkSize / bytesPerFrame;
            segCount += 1;
        } else if (wavl__fourcc(data + childPos, "slnt")) {
            if (chunkSize != 4) {
                return DRWAV_FALSE;   /* Exactly one uint32 frame count. */
            }
            frames = (drwav_uint64)wavl__u32le(data + payload);
            segCount += 1;
        }

        if (frames > (drwav_uint64)-1 - totalFrames) {
            return DRWAV_FALSE;
        }
        totalFrames += frames;

        childPos = next;
    }

    if (childPos != childEnd) {
        return DRWAV_FALSE;
    }

    if (totalFrames > ((drwav_uint64)-1) / (drwav_uint64)bytesPerFrame) {
        return DRWAV_FALSE;   /* Synthetic byte length would overflow. */
    }

    /* Size the single allocation that holds the state plus all segments. */
    segsOffset = sizeof(wavl_state);
    {
        size_t align = sizeof(drwav_uint64);
        segsOffset = (segsOffset + align - 1) / align * align;
    }
    if ((size_t)segCount > ((size_t)-1 - segsOffset) / sizeof(wavl_seg)) {
        return DRWAV_FALSE;
    }
    blockSize = segsOffset + (size_t)segCount * sizeof(wavl_seg);

    pBlock = malloc(blockSize);
    if (pBlock == NULL) {
        return DRWAV_FALSE;
    }
    memset(pBlock, 0, blockSize);

    pState = (wavl_state*)pBlock;
    pSegs  = (wavl_seg*)((drwav_uint8*)pBlock + segsOffset);

    /*
    Second pass: fill the segments and compute the frame held across slnt gaps.
    */
    hold[0] = 0;
    hold[1] = 0;
    iSeg = 0;
    childPos = wavlPayload + 4;
    while (childPos < childEnd) {
        drwav_uint64 chunkSize = (drwav_uint64)wavl__u32le(data + childPos + 4);
        drwav_uint64 payload   = childPos + 8;

        if (wavl__fourcc(data + childPos, "data")) {
            wavl_seg* pSeg = &pSegs[iSeg];
            pSeg->isSlnt = 0;
            pSeg->frames = chunkSize / bytesPerFrame;
            pSeg->pData  = data + payload;

            if (pSeg->frames > 0) {
                const drwav_uint8* pLast = data + payload + (pSeg->frames - 1) * bytesPerFrame;
                hold[0] = wavl__s16le(pLast + 0);
                if (channels == 2) {
                    hold[1] = wavl__s16le(pLast + 2);
                } else {
                    hold[1] = 0;
                }
            }
            iSeg += 1;
        } else if (wavl__fourcc(data + childPos, "slnt")) {
            wavl_seg* pSeg = &pSegs[iSeg];
            pSeg->isSlnt = 1;
            pSeg->frames = (drwav_uint64)wavl__u32le(data + payload);
            pSeg->hold[0] = hold[0];
            pSeg->hold[1] = hold[1];
            iSeg += 1;
        }

        childPos = payload + chunkSize + (chunkSize & 1);
    }

    /* Populate the synthetic stream. */
    pState->pSegs          = pSegs;
    pState->segCount       = iSeg;
    pState->bytesPerFrame  = bytesPerFrame;
    pState->totalBytes     = totalFrames * (drwav_uint64)bytesPerFrame;
    pState->cursor         = 0;
    pState->curSeg         = 0;
    pState->curSegStart    = 0;

    pWav->onRead     = wavl__on_read;
    pWav->onSeek     = wavl__on_seek;
    pWav->onTell     = NULL;
    pWav->pUserData  = pState;
    pWav->allocationCallbacks.pUserData = NULL;
    pWav->allocationCallbacks.onMalloc  = wavl__malloc;
    pWav->allocationCallbacks.onRealloc = NULL;
    pWav->allocationCallbacks.onFree    = wavl__free;

    pWav->container          = drwav_container_riff;
    pWav->sampleRate         = sampleRate;
    pWav->channels           = channels;
    pWav->bitsPerSample      = 16;
    pWav->translatedFormatTag = DR_WAVE_FORMAT_PCM;

    pWav->fmt.formatTag       = DR_WAVE_FORMAT_PCM;
    pWav->fmt.channels        = channels;
    pWav->fmt.sampleRate      = sampleRate;
    pWav->fmt.avgBytesPerSec  = (drwav_uint32)sampleRate * bytesPerFrame;
    pWav->fmt.blockAlign      = (drwav_uint16)bytesPerFrame;
    pWav->fmt.bitsPerSample   = 16;
    pWav->fmt.extendedSize    = 0;
    pWav->fmt.validBitsPerSample = 16;

    pWav->totalPCMFrameCount = totalFrames;
    pWav->dataChunkDataSize  = pState->totalBytes;
    pWav->dataChunkDataPos   = 0;
    pWav->bytesRemaining     = pState->totalBytes;
    pWav->readCursorInPCMFrames = 0;

    /*
    The stock drwav_uninit() frees pMetadata with the object's allocation
    callbacks. Parking the single allocation there gives us cleanup without
    touching any other drwav_init path.
    */
    pWav->pMetadata     = (drwav_metadata*)pBlock;
    pWav->metadataCount = 0;

    return DRWAV_TRUE;
}
