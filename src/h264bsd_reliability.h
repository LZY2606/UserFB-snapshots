/*
 * Reliability (per-sample untrusted map) tracking for h264bsd.
 *
 * This header is both the public API of the optional reliability feature
 * (h264bsdEnableReliability / h264bsdGetOutputReliability /
 * h264bsdReliability) and the single integration point used by the decoder
 * core, prediction, concealment and deblocking modules.  In the target build
 * task_support/build.sh force-includes this header into every production
 * translation unit, so the internal hooks below are visible everywhere.
 *
 * The feature is disabled by default.  When disabled (or when the decoder was
 * built/used without enabling it) every hook is a cheap no-op and the decoded
 * pixels and return states are identical to the stock decoder.
 */

#ifndef H264BSD_RELIABILITY_H
#define H264BSD_RELIABILITY_H

#include "basetype.h"
/* The public consumer (task_support/api_consumer.c) includes only this
 * header, so bring in the decoder/storage API as well.  Include guards make
 * this safe when the header is force-included into every production TU. */
#include "h264bsd_decoder.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

/*
 * One byte per sample for each of the three planes (Y, Cb, Cr).
 * A byte value of 1 marks the sample as structurally untrusted; 0 means
 * trusted.  width/height are the coded luma picture dimensions in pixels
 * (the supported scope has no cropping and dimensions that are multiples of
 * 16).  stride[p] is the byte stride of plane p in the borrowed arrays.
 * untrusted[p] is the number of 1 bytes in plane p.
 */
typedef struct h264bsdReliability
{
    const u8 *planes[3];
    u32 stride[3];
    u32 width;
    u32 height;
    u32 untrusted[3];
} h264bsdReliability;

/*
 * Enable (enabled == 1) or disable (enabled == 0) reliability tracking.
 * Only valid after h264bsdInit() and before the first h264bsdDecode() call.
 * Returns 0 on success, 1 when a parameter or the call timing is invalid
 * (the decoder state is then left unchanged).
 */
u32 h264bsdEnableReliability(storage_t *pStorage, u32 enabled);

/*
 * Fetch the reliability map of the picture most recently returned by
 * h264bsdNextOutputPicture().  Returns 0 and fills *pInfo on success.
 * Returns 1 (and zeroes *pInfo when it is non-NULL) when no picture has
 * just been fetched successfully, the last NextOutputPicture returned NULL,
 * the feature is disabled or an argument is invalid.
 *
 * The borrowed plane pointers remain valid until the next h264bsdDecode(),
 * h264bsdNextOutputPicture(), h264bsdFlushBuffer() or h264bsdShutdown().
 * Repeated calls with no intervening decoder call return identical data.
 */
u32 h264bsdGetOutputReliability(storage_t *pStorage,
    h264bsdReliability *pInfo);

/* ------------------------------------------------------------------ */
/* Internal integration hooks (called from the production decoder)      */
/* ------------------------------------------------------------------ */

/* One-time per storage_t setup/teardown (h264bsdInit / h264bsdShutdown). */
void h264bsdRelStorageInit(storage_t *pStorage);
void h264bsdRelStorageShutdown(storage_t *pStorage);

/* Marks the first h264bsdDecode() call (locks the enable window). */
void h264bsdRelDecodeStart(storage_t *pStorage);

/* The DPB (re)initialised: allocate one shadow map per live image slot. */
void h264bsdRelOnDpbReset(storage_t *pStorage);

/*
 * A fresh current picture image has just received its DPB pixel pointer
 * (currImage->data).  Resolve its shadow map, clear it and bind it to
 * currImage->reliabilityMap.
 */
void h264bsdRelBindImage(storage_t *pStorage, image_t *pImage);

/*
 * Scope enforcement while reliability is enabled: coded intra macroblock
 * types other than I_PCM are outside the supported scope and must make the
 * slice decode fail with H264BSD_ERROR.  Returns 1 for a forbidden type,
 * 0 when allowed (or tracking is disabled).
 */
u32 h264bsdRelMbTypeAllowed(storage_t *pStorage, u32 mbType);

/* Mark a whole macroblock rectangle (value 1: actual concealment;
 * value 0: successful I_PCM clears any stale mark). */
void h264bsdRelMarkMb(image_t *pImage, u32 mbNum, u32 untrusted);

/* Mark every sample of the current picture (whole-picture concealment). */
void h264bsdRelMarkWholePicture(image_t *pImage);

/*
 * Propagate reference marks through one inter prediction partition using
 * the partition's own final motion vector and the exact interpolation tap
 * footprint (luma six-tap/quarter combinations, chroma bilinear), with
 * coordinates clamped the same way as the real edge extension.
 */
void h264bsdRelPropagatePartition(image_t *pDstImage, const u8 *pRefData,
    const mv_t *pMv, u32 xA, u32 yA, u32 partX, u32 partY,
    u32 partWidth, u32 partHeight);

/*
 * Conservative deblocking upper bound for one macroblock, driven from
 * inside h264bsdFilterPicture() with the exact production bS array and
 * geometry.  The implementation mirrors the FilterLuma/FilterChroma edge
 * traversal order so later edges observe marks spread by earlier ones.
 * pBsys points at the production bS[16] array (struct { u32 top, left }).
 */
void h264bsdRelDeblockMb(image_t *pImage, const void *pBsys,
    u32 mbRow, u32 mbCol, u32 picWidthInMbs);

/*
 * Record the picture just handed out by h264bsdNextOutputPicture()
 * (pPictureData == NULL for a NULL result).  The getter reports the map of
 * exactly this picture, never the state of the frame currently decoding.
 */
void h264bsdRelNoteOutput(storage_t *pStorage, const u8 *pPictureData);

#ifdef __cplusplus
}
#endif

#endif /* H264BSD_RELIABILITY_H */
