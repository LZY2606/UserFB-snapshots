/*
Production implementation of drwav_init_wavl_memory().

The wavl image is parsed once at initialization time into a compact segment
table (one fixed-size record per "data"/"slnt" sub-chunk). The drwav object
is then wired up with callbacks that present the segments as a single
virtual PCM byte stream, so all of the regular drwav read/seek entry points
work unmodified. "slnt" frames are synthesized on demand inside the read
callback, so a long silence never costs more than one segment record.
*/

#include "wavl_read.h"

#include <stdlib.h>
#include <string.h>

typedef struct
{
    drwav_uint64 startFrame;    /* Index of the segment's first frame on the virtual timeline. */
    drwav_uint64 frameCount;    /* Number of PCM frames contributed by this segment. */
    drwav_uint64 dataOffset;    /* Byte offset of the samples in the source image ("data" segments only). */
    drwav_uint8  hold[4];       /* Frame to repeat ("slnt" segments only): 2 bytes per channel, little-endian. */
    drwav_uint8  isSilence;     /* DRWAV_TRUE for "slnt" segments. */
} wavl_segment;

typedef struct
{
    const drwav_uint8* data;    /* Source image. Owned by the caller. */
    drwav_uint32 channels;
    drwav_uint32 bytesPerFrame;
    drwav_uint64 totalFrames;
    drwav_uint64 cursor;        /* Current byte position in the virtual PCM stream. */
    size_t cachedSegment;       /* Segment containing the cursor; amortizes sequential scans. */
    size_t segmentCount;
    wavl_segment segments[1];   /* Over-allocated at initialization time. */
} wavl_context;

static const wavl_segment* wavl__segment_at_frame(wavl_context* pCtx, drwav_uint64 frameIndex)
{
    size_t i = pCtx->cachedSegment;

    if (i >= pCtx->segmentCount || frameIndex < pCtx->segments[i].startFrame) {
        i = 0;  /* Moved backwards: rescan from the start. */
    }

    while (i < pCtx->segmentCount && frameIndex >= pCtx->segments[i].startFrame + pCtx->segments[i].frameCount) {
        i += 1;
    }

    if (i == pCtx->segmentCount) {
        return NULL;    /* Past the last frame. */
    }

    pCtx->cachedSegment = i;
    return &pCtx->segments[i];
}

static size_t wavl__on_read(void* pUserData, void* pBufferOut, size_t bytesToRead)
{
    wavl_context* pCtx = (wavl_context*)pUserData;
    drwav_uint8* pOut = (drwav_uint8*)pBufferOut;
    drwav_uint64 totalBytes = pCtx->totalFrames * pCtx->bytesPerFrame;
    size_t totalRead = 0;

    while (bytesToRead > 0 && pCtx->cursor < totalBytes) {
        const wavl_segment* pSegment = wavl__segment_at_frame(pCtx, pCtx->cursor / pCtx->bytesPerFrame);
        drwav_uint64 segmentByteOffset;
        drwav_uint64 bytesAvailable;
        drwav_uint64 bytesThisSegment;
        drwav_uint64 iByte;

        if (pSegment == NULL) {
            break;  /* Should never happen while cursor < totalBytes, but stay safe. */
        }

        segmentByteOffset = pCtx->cursor - pSegment->startFrame * pCtx->bytesPerFrame;
        bytesAvailable    = pSegment->frameCount * pCtx->bytesPerFrame - segmentByteOffset;
        bytesThisSegment  = (bytesAvailable < (drwav_uint64)bytesToRead) ? bytesAvailable : (drwav_uint64)bytesToRead;

        if (pSegment->isSilence) {
            /* Synthesize the held frame byte-by-byte; never materializes the whole run. */
            for (iByte = 0; iByte < bytesThisSegment; iByte += 1) {
                pOut[iByte] = pSegment->hold[(segmentByteOffset + iByte) % pCtx->bytesPerFrame];
            }
        } else {
            memcpy(pOut, pCtx->data + pSegment->dataOffset + segmentByteOffset, (size_t)bytesThisSegment);
        }

        pOut         += bytesThisSegment;
        pCtx->cursor += bytesThisSegment;
        totalRead    += (size_t)bytesThisSegment;
        bytesToRead  -= (size_t)bytesThisSegment;
    }

    return totalRead;
}

static drwav_bool32 wavl__on_seek(void* pUserData, int offset, drwav_seek_origin origin)
{
    wavl_context* pCtx = (wavl_context*)pUserData;
    drwav_uint64 totalBytes = pCtx->totalFrames * pCtx->bytesPerFrame;
    drwav_int64 newPos;

    if (origin == DRWAV_SEEK_SET) {
        newPos = offset;
    } else if (origin == DRWAV_SEEK_CUR) {
        newPos = (drwav_int64)pCtx->cursor + offset;
    } else if (origin == DRWAV_SEEK_END) {
        newPos = (drwav_int64)totalBytes + offset;
    } else {
        return DRWAV_FALSE;
    }

    if (newPos < 0) {
        return DRWAV_FALSE;
    }
    if ((drwav_uint64)newPos > totalBytes) {
        newPos = (drwav_int64)totalBytes;   /* Clamp to the end of the virtual stream. */
    }

    pCtx->cursor = (drwav_uint64)newPos;
    return DRWAV_TRUE;
}

static drwav_bool32 wavl__on_tell(void* pUserData, drwav_int64* pCursor)
{
    if (pCursor == NULL) {
        return DRWAV_FALSE;
    }

    *pCursor = (drwav_int64)((wavl_context*)pUserData)->cursor;
    return DRWAV_TRUE;
}

static void* wavl__on_malloc(size_t sz, void* pUserData)
{
    (void)pUserData;
    return malloc(sz);
}

static void* wavl__on_realloc(void* p, size_t sz, void* pUserData)
{
    (void)pUserData;
    return realloc(p, sz);
}

static void wavl__on_free(void* p, void* pUserData)
{
    (void)pUserData;
    free(p);
}

/*
Validates the sub-chunks of the wavl list and counts the segments and total
frames. When pCtx is not NULL the segment table is also filled in. Returns
DRWAV_FALSE as soon as anything is malformed.
*/
static drwav_bool32 wavl__parse_wavl_list(const drwav_uint8* data, drwav_uint64 listStart, drwav_uint64 listEnd,
                                          drwav_uint32 blockAlign, wavl_context* pCtx,
                                          size_t* pSegmentCount, drwav_uint64* pTotalFrames)
{
    drwav_uint64 pos = listStart;
    drwav_uint64 startFrame = 0;
    drwav_uint8 hold[4] = {0, 0, 0, 0}; /* Frames before the first "data" sub-chunk are silent. */
    size_t segmentCount = 0;

    while (pos < listEnd) {
        drwav_uint64 chunkSize;
        drwav_uint64 frameCount = 0;
        drwav_bool32 isData;
        drwav_bool32 isSlnt;

        if (pos + 8 > listEnd) {
            return DRWAV_FALSE; /* Truncated sub-chunk header. */
        }

        chunkSize = drwav_bytes_to_u32(data + pos + 4);
        if (pos + 8 + chunkSize > listEnd) {
            return DRWAV_FALSE; /* Truncated sub-chunk body. */
        }

        isData = drwav_fourcc_equal(data + pos, "data");
        isSlnt = drwav_fourcc_equal(data + pos, "slnt");

        if (isData) {
            if (chunkSize % blockAlign != 0) {
                return DRWAV_FALSE; /* "data" must contain a whole number of frames. */
            }
            frameCount = chunkSize / blockAlign;
        } else if (isSlnt) {
            if (chunkSize != 4) {
                return DRWAV_FALSE; /* "slnt" holds exactly one little-endian uint32 frame count. */
            }
            frameCount = drwav_bytes_to_u32(data + pos + 8);
        }
        /* Anything else is an unknown sub-chunk and is skipped. */

        if (frameCount > 0 && (isData || isSlnt)) {
            if (pCtx != NULL) {
                wavl_segment* pSegment = pCtx->segments + segmentCount;
                pSegment->startFrame = startFrame;
                pSegment->frameCount = frameCount;
                pSegment->isSilence  = (drwav_uint8)isSlnt;
                if (isData) {
                    pSegment->dataOffset = pos + 8;
                } else {
                    memcpy(pSegment->hold, hold, blockAlign);
                }
            }

            segmentCount += 1;
            startFrame   += frameCount;
        }

        if (isData && frameCount > 0) {
            /* The next "slnt" run repeats the last frame of this one. */
            memcpy(hold, data + pos + 8 + (frameCount - 1) * blockAlign, blockAlign);
        }

        pos += 8 + chunkSize + (chunkSize & 1); /* Sub-chunks are 2-byte aligned. */
    }

    *pSegmentCount = segmentCount;
    *pTotalFrames  = startFrame;
    return DRWAV_TRUE;
}

DRWAV_API drwav_bool32 drwav_init_wavl_memory(drwav* pWav, const void* data, size_t dataSize)
{
    const drwav_uint8* pData = (const drwav_uint8*)data;
    drwav_uint64 riffEnd;
    drwav_uint64 pos;
    drwav_uint64 wavlStart = 0;
    drwav_uint64 wavlEnd = 0;
    drwav_bool32 foundFmt  = DRWAV_FALSE;
    drwav_bool32 foundWavl = DRWAV_FALSE;
    drwav_uint16 formatTag      = 0;
    drwav_uint16 channels       = 0;
    drwav_uint32 sampleRate     = 0;
    drwav_uint32 avgBytesPerSec = 0;
    drwav_uint16 blockAlign     = 0;
    drwav_uint16 bitsPerSample  = 0;
    size_t segmentCount = 0;
    drwav_uint64 totalFrames = 0;
    wavl_context* pCtx;

    if (pWav == NULL || data == NULL) {
        return DRWAV_FALSE;
    }

    memset(pWav, 0, sizeof(*pWav));

    if (dataSize < 12 || !drwav_fourcc_equal(pData, "RIFF") || !drwav_fourcc_equal(pData + 8, "WAVE")) {
        return DRWAV_FALSE;
    }

    riffEnd = 8 + (drwav_uint64)drwav_bytes_to_u32(pData + 4);
    if (riffEnd > (drwav_uint64)dataSize) {
        return DRWAV_FALSE; /* The image is truncated. */
    }

    /* Walk the top-level chunks looking for "fmt " and the LIST/wavl chunk. */
    pos = 12;
    while (pos + 8 <= riffEnd) {
        drwav_uint64 chunkSize = drwav_bytes_to_u32(pData + pos + 4);
        drwav_uint64 contentPos = pos + 8;

        if (contentPos + chunkSize > riffEnd) {
            return DRWAV_FALSE; /* Truncated chunk. */
        }

        if (drwav_fourcc_equal(pData + pos, "fmt ")) {
            if (chunkSize < 16) {
                return DRWAV_FALSE;
            }
            formatTag      = drwav_bytes_to_u16(pData + contentPos + 0);
            channels       = drwav_bytes_to_u16(pData + contentPos + 2);
            sampleRate     = drwav_bytes_to_u32(pData + contentPos + 4);
            avgBytesPerSec = drwav_bytes_to_u32(pData + contentPos + 8);
            blockAlign     = drwav_bytes_to_u16(pData + contentPos + 12);
            bitsPerSample  = drwav_bytes_to_u16(pData + contentPos + 14);
            foundFmt = DRWAV_TRUE;
        } else if (drwav_fourcc_equal(pData + pos, "data")) {
            return DRWAV_FALSE; /* A plain WAV: use drwav_init_memory() instead. */
        } else if (drwav_fourcc_equal(pData + pos, "LIST")) {
            if (chunkSize >= 4 && drwav_fourcc_equal(pData + contentPos, "wavl")) {
                if (foundWavl) {
                    return DRWAV_FALSE; /* A second wavl list is not supported. */
                }
                foundWavl = DRWAV_TRUE;
                wavlStart = contentPos + 4;
                wavlEnd   = contentPos + chunkSize;
            }
        }
        /* Unknown top-level chunks are skipped. */

        pos = contentPos + chunkSize + (chunkSize & 1);
    }

    if (!foundFmt || !foundWavl) {
        return DRWAV_FALSE;
    }

    /* This loader only handles little-endian RIFF PCM16 mono/stereo. */
    if (formatTag != DR_WAVE_FORMAT_PCM || (channels != 1 && channels != 2) ||
        bitsPerSample != 16 || blockAlign != (drwav_uint16)(channels * 2)) {
        return DRWAV_FALSE;
    }

    /* First pass: validate the wavl list and count segments and frames. */
    if (!wavl__parse_wavl_list(pData, wavlStart, wavlEnd, blockAlign, NULL, &segmentCount, &totalFrames)) {
        return DRWAV_FALSE;
    }

    pCtx = (wavl_context*)malloc(sizeof(wavl_context) + (segmentCount > 0 ? (segmentCount - 1) * sizeof(wavl_segment) : 0));
    if (pCtx == NULL) {
        return DRWAV_FALSE;
    }

    pCtx->data          = pData;
    pCtx->channels      = channels;
    pCtx->bytesPerFrame = blockAlign;
    pCtx->totalFrames   = totalFrames;
    pCtx->cursor        = 0;
    pCtx->cachedSegment = 0;
    pCtx->segmentCount  = segmentCount;

    /* Second pass: fill in the segment table. */
    {
        size_t checkSegmentCount = 0;
        drwav_uint64 checkTotalFrames = 0;
        if (!wavl__parse_wavl_list(pData, wavlStart, wavlEnd, blockAlign, pCtx, &checkSegmentCount, &checkTotalFrames) ||
            checkSegmentCount != segmentCount || checkTotalFrames != totalFrames) {
            free(pCtx); /* Cannot happen: the list was validated above. */
            return DRWAV_FALSE;
        }
    }

    pWav->onRead    = wavl__on_read;
    pWav->onSeek    = wavl__on_seek;
    pWav->onTell    = wavl__on_tell;
    pWav->pUserData = pCtx;

    pWav->allocationCallbacks.pUserData = NULL;
    pWav->allocationCallbacks.onMalloc  = wavl__on_malloc;
    pWav->allocationCallbacks.onRealloc = wavl__on_realloc;
    pWav->allocationCallbacks.onFree    = wavl__on_free;

    pWav->container = drwav_container_riff;

    pWav->fmt.formatTag      = formatTag;
    pWav->fmt.channels       = channels;
    pWav->fmt.sampleRate     = sampleRate;
    pWav->fmt.avgBytesPerSec = avgBytesPerSec;
    pWav->fmt.blockAlign     = blockAlign;
    pWav->fmt.bitsPerSample  = bitsPerSample;

    pWav->sampleRate          = sampleRate;
    pWav->channels            = channels;
    pWav->bitsPerSample       = bitsPerSample;
    pWav->translatedFormatTag = DR_WAVE_FORMAT_PCM;
    pWav->totalPCMFrameCount  = totalFrames;

    /* The virtual PCM stream starts at offset 0 for the callbacks above. */
    pWav->dataChunkDataSize     = totalFrames * blockAlign;
    pWav->dataChunkDataPos      = 0;
    pWav->bytesRemaining        = pWav->dataChunkDataSize;
    pWav->readCursorInPCMFrames = 0;

    /*
    drwav_uninit() releases pMetadata through the allocation callbacks when
    the object was opened for reading, so hanging the context off this field
    keeps drwav_uninit() sufficient for cleanup. metadataCount stays 0; the
    pointer is never exposed as metadata by any of the read paths.
    */
    pWav->pMetadata     = (drwav_metadata*)pCtx;
    pWav->metadataCount = 0;

    return DRWAV_TRUE;
}
