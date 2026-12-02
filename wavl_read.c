/*
Opt-in reader for little-endian RIFF WAVE files that keep their audio in a
"wavl" LIST instead of a top-level "data" chunk.

The wavl sub-chunks are interpreted as a virtual, frame-aligned byte stream:

    data  -> the sub-chunk's raw PCM16 bytes
    slnt  -> the last PCM frame of the preceding data sub-chunk, repeated for
             the sub-chunk's declared frame count (zeros if no data preceded)
    other -> skipped (zero-length in the timeline)

Because "slnt" only stores a frame count, no memory proportional to its length
is ever allocated. The caller-owned input buffer is referenced directly, so its
lifetime must outlive the drwav object.

The drwav object is wired up with custom read/seek/tell callbacks that map the
virtual stream onto the real file buffer. That lets all of the regular drwav
APIs (drwav_read_pcm_frames, drwav_read_pcm_frames_s16,
drwav_read_pcm_frames_f32, drwav_seek_to_pcm_frame,
drwav_get_cursor_in_pcm_frames, drwav_get_length_in_pcm_frames,
drwav_uninit) operate on top of it unchanged.
*/

#include "wavl_read.h"

#include <string.h>

typedef struct
{
    drwav_uint64 listStart;     /* Absolute file offset of the first wavl sub-chunk header. */
    drwav_uint64 listEnd;       /* Absolute file offset of the end of the wavl LIST body. */
} wavl_list_bounds;

typedef struct
{
    drwav_bool32 isSlnt;
    drwav_uint64 chunkBytes;    /* Virtual bytes contributed by this sub-chunk. */
    drwav_uint64 offsetInChunk; /* Virtual byte offset within the sub-chunk. */
    drwav_uint64 fileOffset;    /* Absolute file offset for "data" sub-chunks. */
    const drwav_uint8* pHoldFrame;  /* Last data frame preceding this sub-chunk. */
} wavl_location;

static drwav_uint16 wavl__u16(const drwav_uint8* p)
{
    return (drwav_uint16)((drwav_uint16)p[0] | ((drwav_uint16)p[1] << 8));
}

static drwav_uint32 wavl__u32(const drwav_uint8* p)
{
    return (drwav_uint32)p[0] |
           ((drwav_uint32)p[1] << 8) |
           ((drwav_uint32)p[2] << 16) |
           ((drwav_uint32)p[3] << 24);
}

static drwav_bool32 wavl__fourcc(const drwav_uint8* p, const char* id)
{
    return memcmp(p, id, 4) == 0 ? DRWAV_TRUE : DRWAV_FALSE;
}

/* Advances past a chunk body, accounting for RIFF's 2-byte alignment. */
static drwav_bool32 wavl__chunk_next(drwav_uint64 bodyStart, drwav_uint64 chunkSize, drwav_uint64 limit, drwav_uint64* pNext)
{
    drwav_uint64 bodyEnd = bodyStart + chunkSize;
    drwav_uint64 next    = bodyEnd;

    if ((chunkSize & 1) != 0) {
        next += 1;
    }

    if (next > limit) {
        /*
        A final odd-sized chunk may omit its padding byte. That's tolerated as
        long as the body itself fits.
        */
        if (bodyEnd == limit) {
            next = limit;
        } else {
            return DRWAV_FALSE; /* Padding (or body) runs past the container. */
        }
    }

    *pNext = next;
    return DRWAV_TRUE;
}

static drwav_uint32 wavl__bytes_per_frame(drwav* pWav)
{
    return (drwav_uint32)pWav->channels * 2;    /* PCM16 only. */
}

/* Locates the one "wavl" LIST in the top-level chunk list. */
static drwav_bool32 wavl__find_list(const drwav_uint8* data, size_t dataSize, wavl_list_bounds* pBounds)
{
    drwav_uint64 riffEnd;
    drwav_uint64 pos;

    if (data == NULL || dataSize < 12 || pBounds == NULL) {
        return DRWAV_FALSE;
    }

    if (!wavl__fourcc(data, "RIFF") || !wavl__fourcc(data + 8, "WAVE")) {
        return DRWAV_FALSE;
    }

    riffEnd = (drwav_uint64)wavl__u32(data + 4) + 8;
    if (riffEnd > dataSize) {
        return DRWAV_FALSE; /* Truncated file. */
    }

    pos = 12;
    while (pos < riffEnd) {
        drwav_uint64 bodyStart;
        drwav_uint64 chunkSize;
        drwav_uint64 next;

        if (riffEnd - pos < 8) {
            return DRWAV_FALSE; /* Truncated chunk header. */
        }

        chunkSize = wavl__u32(data + pos + 4);
        bodyStart = pos + 8;
        if (chunkSize > riffEnd - bodyStart) {
            return DRWAV_FALSE; /* Truncated chunk body. */
        }

        if (wavl__fourcc(data + pos, "LIST") && chunkSize >= 4 && wavl__fourcc(data + bodyStart, "wavl")) {
            pBounds->listStart = bodyStart + 4;
            pBounds->listEnd   = bodyStart + chunkSize;
            return DRWAV_TRUE;
        }

        if (!wavl__chunk_next(bodyStart, chunkSize, riffEnd, &next)) {
            return DRWAV_FALSE;
        }
        pos = next;
    }

    return DRWAV_FALSE; /* No wavl LIST. */
}

/* Validates the wavl sub-chunks and returns the total number of PCM frames. */
static drwav_bool32 wavl__count_frames(const drwav_uint8* data, const wavl_list_bounds* pBounds, drwav_uint32 bytesPerFrame, drwav_uint64* pTotalFrames)
{
    drwav_uint64 pos   = pBounds->listStart;
    drwav_uint64 total = 0;

    while (pos < pBounds->listEnd) {
        drwav_uint64 chunkSize;
        drwav_uint64 bodyStart;
        drwav_uint64 frames;
        drwav_uint64 next;

        if (pBounds->listEnd - pos < 8) {
            return DRWAV_FALSE; /* Truncated sub-chunk header. */
        }

        chunkSize = wavl__u32(data + pos + 4);
        bodyStart = pos + 8;
        if (chunkSize > pBounds->listEnd - bodyStart) {
            return DRWAV_FALSE; /* Truncated sub-chunk body. */
        }

        if (wavl__fourcc(data + pos, "data")) {
            if (bytesPerFrame == 0 || (chunkSize % bytesPerFrame) != 0) {
                return DRWAV_FALSE; /* "data" must contain whole frames. */
            }
            frames = chunkSize / bytesPerFrame;
        } else if (wavl__fourcc(data + pos, "slnt")) {
            if (chunkSize != 4) {
                return DRWAV_FALSE; /* "slnt" is exactly one uint32 frame count. */
            }
            frames = wavl__u32(data + bodyStart);
        } else {
            frames = 0; /* Unknown sub-chunk: skipped. */
        }

        if (frames > (drwav_uint64)-1 - total) {
            return DRWAV_FALSE; /* Frame count overflow. */
        }
        total += frames;

        if (!wavl__chunk_next(bodyStart, chunkSize, pBounds->listEnd, &next)) {
            return DRWAV_FALSE;
        }
        pos = next;
    }

    *pTotalFrames = total;
    return DRWAV_TRUE;
}

/* A zero PCM frame (stereo 16-bit is 4 bytes; mono uses the first 2). */
static const drwav_uint8 wavl__silentFrame[4] = {0, 0, 0, 0};

/*
Maps a virtual byte position onto the corresponding wavl sub-chunk, tracking
the frame that "slnt" sub-chunks repeat. The walk always restarts from the
beginning of the list so the held frame is correct without any cached state.
*/
static drwav_bool32 wavl__locate(drwav* pWav, drwav_uint64 virtualPos, wavl_location* pLoc)
{
    const drwav_uint8* data = pWav->memoryStream.data;
    wavl_list_bounds bounds;
    drwav_uint32 bytesPerFrame = wavl__bytes_per_frame(pWav);
    drwav_uint64 pos;
    drwav_uint64 cursor = 0;
    const drwav_uint8* pHoldFrame = wavl__silentFrame;

    if (!wavl__find_list(data, pWav->memoryStream.dataSize, &bounds)) {
        return DRWAV_FALSE;
    }

    pos = bounds.listStart;
    while (pos < bounds.listEnd) {
        drwav_uint64 chunkSize = wavl__u32(data + pos + 4);
        drwav_uint64 bodyStart = pos + 8;
        drwav_uint64 chunkBytes = 0;
        drwav_uint64 next;

        if (wavl__fourcc(data + pos, "data")) {
            drwav_uint64 frames = chunkSize / bytesPerFrame;

            chunkBytes = frames * (drwav_uint64)bytesPerFrame;

            if (frames > 0) {
                pHoldFrame = data + bodyStart + chunkSize - bytesPerFrame;
            }

            if (virtualPos >= cursor && virtualPos < cursor + chunkBytes) {
                pLoc->isSlnt        = DRWAV_FALSE;
                pLoc->chunkBytes    = chunkBytes;
                pLoc->offsetInChunk = virtualPos - cursor;
                pLoc->fileOffset    = bodyStart;
                pLoc->pHoldFrame    = pHoldFrame;
                return DRWAV_TRUE;
            }
        } else if (wavl__fourcc(data + pos, "slnt")) {
            drwav_uint64 frames = wavl__u32(data + bodyStart);

            chunkBytes = frames * (drwav_uint64)bytesPerFrame;

            if (virtualPos >= cursor && virtualPos < cursor + chunkBytes) {
                pLoc->isSlnt        = DRWAV_TRUE;
                pLoc->chunkBytes    = chunkBytes;
                pLoc->offsetInChunk = virtualPos - cursor;
                pLoc->fileOffset    = 0;
                pLoc->pHoldFrame    = pHoldFrame;
                return DRWAV_TRUE;
            }
        } else {
            chunkBytes = 0; /* Unknown sub-chunk. */
        }

        cursor += chunkBytes;

        if (!wavl__chunk_next(bodyStart, chunkSize, bounds.listEnd, &next)) {
            return DRWAV_FALSE;
        }
        pos = next;
    }

    return DRWAV_FALSE; /* Position not covered by the timeline. */
}

static size_t wavl__on_read(void* pUserData, void* pBufferOut, size_t bytesToRead)
{
    drwav* pWav = (drwav*)pUserData;
    drwav_uint32 bytesPerFrame;
    drwav_uint64 virtualEnd;
    size_t bytesRemaining;
    size_t totalRead = 0;
    drwav_uint8* pDst = (drwav_uint8*)pBufferOut;

    if (pWav == NULL || pDst == NULL || bytesToRead == 0) {
        return 0;
    }

    bytesPerFrame = wavl__bytes_per_frame(pWav);
    if (bytesPerFrame == 0) {
        return 0;
    }

    virtualEnd = pWav->dataChunkDataSize;
    if (pWav->memoryStream.currentReadPos >= virtualEnd) {
        return 0;
    }

    bytesRemaining = (size_t)(virtualEnd - pWav->memoryStream.currentReadPos);
    if (bytesToRead > bytesRemaining) {
        bytesToRead = bytesRemaining;
    }

    while (totalRead < bytesToRead) {
        wavl_location loc;
        drwav_uint64 pos = (drwav_uint64)pWav->memoryStream.currentReadPos;
        size_t avail;
        size_t n;

        if (!wavl__locate(pWav, pos, &loc)) {
            break; /* Should not happen for a validated file. */
        }

        avail = (size_t)(loc.chunkBytes - loc.offsetInChunk);
        if (avail == 0) {
            /* A zero-frame sub-chunk occupies no virtual bytes; skip it. */
            pWav->memoryStream.currentReadPos += 1;
            continue;
        }

        n = bytesToRead - totalRead;
        if (n > avail) {
            n = avail;
        }

        if (!loc.isSlnt) {
            memcpy(pDst + totalRead, pWav->memoryStream.data + loc.fileOffset + loc.offsetInChunk, n);
        } else {
            /*
            Repeat the held frame byte by byte. bytesPerFrame is at most 4, so
            this stays cheap while never allocating a silence buffer.
            */
            size_t phase = (size_t)(loc.offsetInChunk % bytesPerFrame);
            size_t i;

            for (i = 0; i < n; ++i) {
                pDst[totalRead + i] = loc.pHoldFrame[(phase + i) % bytesPerFrame];
            }
        }

        pWav->memoryStream.currentReadPos += n;
        totalRead += n;
    }

    return totalRead;
}

static drwav_bool32 wavl__on_seek(void* pUserData, int offset, drwav_seek_origin origin)
{
    drwav* pWav = (drwav*)pUserData;
    drwav_int64 base;

    if (pWav == NULL) {
        return DRWAV_FALSE;
    }

    if (origin == DRWAV_SEEK_SET) {
        base = 0;
    } else if (origin == DRWAV_SEEK_CUR) {
        base = (drwav_int64)pWav->memoryStream.currentReadPos;
    } else if (origin == DRWAV_SEEK_END) {
        base = (drwav_int64)pWav->dataChunkDataSize;
    } else {
        return DRWAV_FALSE;
    }

    base += offset;

    if (base < 0) {
        return DRWAV_FALSE;
    }
    if ((drwav_uint64)base > pWav->dataChunkDataSize) {
        return DRWAV_FALSE;
    }

    pWav->memoryStream.currentReadPos = (size_t)base;
    return DRWAV_TRUE;
}

static drwav_bool32 wavl__on_tell(void* pUserData, drwav_int64* pCursor)
{
    drwav* pWav = (drwav*)pUserData;

    if (pWav == NULL || pCursor == NULL) {
        return DRWAV_FALSE;
    }

    *pCursor = (drwav_int64)pWav->memoryStream.currentReadPos;
    return DRWAV_TRUE;
}

DRWAV_API drwav_bool32 drwav_init_wavl_memory(drwav* pWav, const void* data, size_t dataSize)
{
    const drwav_uint8* bytes = (const drwav_uint8*)data;
    drwav_uint64 riffEnd;
    drwav_uint64 pos;
    drwav_uint64 fmtBodyStart = 0;
    drwav_uint32 fmtChunkSize = 0;
    wavl_list_bounds bounds;
    drwav_bool32 haveFmt  = DRWAV_FALSE;
    drwav_bool32 haveWavl = DRWAV_FALSE;
    drwav_uint16 formatTag;
    drwav_uint16 channels;
    drwav_uint32 sampleRate;
    drwav_uint16 blockAlign;
    drwav_uint16 bitsPerSample;
    drwav_uint32 bytesPerFrame;
    drwav_uint64 totalFrames;
    drwav_uint64 totalBytes;

    if (pWav == NULL || data == NULL || dataSize < 12) {
        return DRWAV_FALSE;
    }

    memset(pWav, 0, sizeof(*pWav));

    if (!wavl__fourcc(bytes, "RIFF") || !wavl__fourcc(bytes + 8, "WAVE")) {
        return DRWAV_FALSE;
    }

    riffEnd = (drwav_uint64)wavl__u32(bytes + 4) + 8;
    if (riffEnd > dataSize) {
        return DRWAV_FALSE; /* Truncated file. */
    }

    /*
    Pass 1: walk the top-level chunks. Record the fmt chunk and the wavl LIST,
    reject a top-level data chunk and a second wavl LIST, and reject truncated
    chunks.
    */
    pos = 12;
    while (pos < riffEnd) {
        drwav_uint64 bodyStart;
        drwav_uint64 chunkSize;
        drwav_uint64 next;

        if (riffEnd - pos < 8) {
            return DRWAV_FALSE; /* Truncated chunk header. */
        }

        chunkSize = wavl__u32(bytes + pos + 4);
        bodyStart = pos + 8;
        if (chunkSize > riffEnd - bodyStart) {
            return DRWAV_FALSE; /* Truncated chunk body. */
        }

        if (wavl__fourcc(bytes + pos, "data")) {
            return DRWAV_FALSE; /* These files must not have a top-level data chunk. */
        } else if (wavl__fourcc(bytes + pos, "fmt ")) {
            if (!haveFmt) {
                if (chunkSize < 16) {
                    return DRWAV_FALSE;
                }
                fmtBodyStart = bodyStart;
                fmtChunkSize = (drwav_uint32)chunkSize;
                haveFmt = DRWAV_TRUE;
            }
        } else if (wavl__fourcc(bytes + pos, "LIST")) {
            if (chunkSize >= 4 && wavl__fourcc(bytes + bodyStart, "wavl")) {
                if (haveWavl) {
                    return DRWAV_FALSE; /* Only one wavl LIST is supported. */
                }
                bounds.listStart = bodyStart + 4;
                bounds.listEnd   = bodyStart + chunkSize;
                haveWavl = DRWAV_TRUE;
            }
        }

        if (!wavl__chunk_next(bodyStart, chunkSize, riffEnd, &next)) {
            return DRWAV_FALSE;
        }
        pos = next;
    }

    if (!haveFmt || !haveWavl) {
        return DRWAV_FALSE;
    }

    /* Validate the format: little-endian RIFF PCM, 16-bit, mono or stereo. */
    if (fmtChunkSize < 16) {
        return DRWAV_FALSE;
    }
    formatTag     = wavl__u16(bytes + fmtBodyStart + 0);
    channels      = wavl__u16(bytes + fmtBodyStart + 2);
    sampleRate    = wavl__u32(bytes + fmtBodyStart + 4);
    blockAlign    = wavl__u16(bytes + fmtBodyStart + 12);
    bitsPerSample = wavl__u16(bytes + fmtBodyStart + 14);

    if (formatTag != DR_WAVE_FORMAT_PCM) {
        return DRWAV_FALSE;
    }
    if (channels != 1 && channels != 2) {
        return DRWAV_FALSE;
    }
    if (bitsPerSample != 16) {
        return DRWAV_FALSE;
    }

    bytesPerFrame = (drwav_uint32)channels * 2;
    if (blockAlign != bytesPerFrame) {
        return DRWAV_FALSE;
    }

    /* Pass 2: validate the wavl sub-chunks and compute the total frame count. */
    if (!wavl__count_frames(bytes, &bounds, bytesPerFrame, &totalFrames)) {
        return DRWAV_FALSE;
    }

    if (bytesPerFrame == 0 || totalFrames > ((drwav_uint64)-1) / bytesPerFrame) {
        return DRWAV_FALSE; /* Timeline byte count overflow. */
    }
    totalBytes = totalFrames * bytesPerFrame;

    /* Wire up the drwav object. No allocation is performed. */
    pWav->onRead    = wavl__on_read;
    pWav->onSeek    = wavl__on_seek;
    pWav->onTell    = wavl__on_tell;
    pWav->pUserData = pWav;
    pWav->container = drwav_container_riff;

    pWav->fmt.formatTag     = (drwav_uint16)formatTag;
    pWav->fmt.channels      = channels;
    pWav->fmt.sampleRate    = sampleRate;
    pWav->fmt.avgBytesPerSec = sampleRate * bytesPerFrame;
    pWav->fmt.blockAlign    = (drwav_uint16)bytesPerFrame;
    pWav->fmt.bitsPerSample = 16;

    pWav->sampleRate          = sampleRate;
    pWav->channels            = channels;
    pWav->bitsPerSample       = 16;
    pWav->translatedFormatTag = DR_WAVE_FORMAT_PCM;

    pWav->totalPCMFrameCount  = totalFrames;
    pWav->dataChunkDataSize   = totalBytes;
    pWav->dataChunkDataPos    = 0;   /* The virtual timeline starts at offset 0. */
    pWav->bytesRemaining      = totalBytes;
    pWav->readCursorInPCMFrames = 0;

    pWav->memoryStream.data           = bytes;
    pWav->memoryStream.dataSize       = dataSize;
    pWav->memoryStream.currentReadPos = 0;

    return DRWAV_TRUE;
}
