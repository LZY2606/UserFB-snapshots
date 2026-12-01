/*
 * Reliability map tracking for h264bsd.
 *
 * The module keeps one byte-per-sample "untrusted" map for every live DPB
 * image slot (allocated together with the DPB pictures, so memory grows only
 * with the number of live slots and the coded picture size).  Maps are keyed
 * by the pixel base pointer of the shadowed picture, which makes the marks
 * follow picture identity through DPB slot sorting, data-pointer swaps,
 * reference list reordering, slot reuse, IDR recovery and flush.
 *
 * Propagation rules implemented here (structural dependency only, no
 * judgement about whether numerical cancellation removed an error):
 *
 *  - Actually concealed macroblocks mark all three planes of the MB as 1;
 *    successfully decoded I_PCM macroblocks clear their rectangle to 0.
 *  - Normal inter samples OR the marks of every nonzero interpolation tap
 *    of the selected reference picture; fractional coordinates are clamped
 *    exactly like the decoder's edge extension.  The partition's own final
 *    motion vector and the real tap geometry (luma six-tap / quarter
 *    combinations, chroma bilinear) are used.
 *  - After reconstruction a fixed conservative upper bound is propagated
 *    along the production deblock edges, reusing the production boundary
 *    qualification and bS values and mirroring the exact edge processing
 *    order so that later edges observe marks already spread by earlier ones.
 *
 * When the feature is disabled the state pointer exists but every hook
 * returns immediately and no map memory is allocated.
 */

#include "h264bsd_reliability.h"

#include <stdlib.h>
#include <string.h>

/*------------------------------------------------------------------------------
 * Internal types
 *----------------------------------------------------------------------------*/

#define H264BSD_REL_MAGIC 0x52454C31u /* 'REL1' */

typedef struct h264bsdRelMap
{
    u8 *plane[3];      /* 0: Y (stride[0] == coded width)
                        * 1: Cb, 2: Cr (stride[p] == coded width/2) */
    u32 stride[3];
    u32 width;
    u32 height;
    u8 *key;           /* pixel base pointer (dpbPicture_t.data) shadowed */
    struct h264bsdRelState *state;
} h264bsdRelMap_t;

typedef struct h264bsdRelState
{
    u32 magic;
    u32 enabled;
    u32 decodeStarted;
    u32 width;         /* coded luma width in pixels */
    u32 height;        /* coded luma height in pixels */
    u32 slots;         /* number of shadow maps (dpbSize + 1) */
    h264bsdRelMap_t *maps;
    h264bsdRelMap_t *lastMap; /* map of the most recently output picture */
    u32 haveLast;
} h264bsdRelState_t;

/* Mirrors the file-local bS_t in h264bsd_deblocking.c (two u32 fields). */
typedef struct h264bsdRelBs
{
    u32 top;
    u32 left;
} h264bsdRelBs_t;

/* The production bS_t in h264bsd_deblocking.c is the same two-u32 layout;
 * the per-MB hook receives it as an opaque pointer. */

/*------------------------------------------------------------------------------
 * Small helpers
 *----------------------------------------------------------------------------*/

static h264bsdRelState_t *relState(storage_t *pStorage)
{
    if (pStorage == NULL)
        return NULL;
    return (h264bsdRelState_t *)pStorage->reliability;
}

static h264bsdRelMap_t *relMapForData(h264bsdRelState_t *st,
    const u8 *pData)
{
    u32 i;

    if (st == NULL || st->maps == NULL || pData == NULL)
        return NULL;
    for (i = 0; i < st->slots; i++)
    {
        if (st->maps[i].key == pData)
            return &st->maps[i];
    }
    return NULL;
}

static u32 relClampCoord(i32 v, u32 limit)
{
    if (v < 0)
        return 0;
    if ((u32)v >= limit)
        return limit - 1;
    return (u32)v;
}

static void relFreeMaps(h264bsdRelState_t *st)
{
    u32 i, p;

    if (st->maps == NULL)
    {
        st->slots = 0;
        return;
    }
    for (i = 0; i < st->slots; i++)
    {
        for (p = 0; p < 3; p++)
        {
            free(st->maps[i].plane[p]);
            st->maps[i].plane[p] = NULL;
        }
    }
    free(st->maps);
    st->maps = NULL;
    st->slots = 0;
    st->lastMap = NULL;
    st->haveLast = 0;
}

static u32 relCountPlane(const u8 *plane, u32 stride, u32 width, u32 height)
{
    u32 y, x, count = 0;

    for (y = 0; y < height; y++)
    {
        const u8 *row = plane + (size_t)y * stride;
        for (x = 0; x < width; x++)
            count += row[x] != 0;
    }
    return count;
}

/*------------------------------------------------------------------------------
 * Public API
 *----------------------------------------------------------------------------*/

u32 h264bsdEnableReliability(storage_t *pStorage, u32 enabled)
{
    h264bsdRelState_t *st = relState(pStorage);

    /* Invalid parameter or decoder instance that was never initialised. */
    if (pStorage == NULL || st == NULL || st->magic != H264BSD_REL_MAGIC)
        return 1;
    if (enabled > 1)
        return 1;
    /* The window closes with the first h264bsdDecode() call. */
    if (st->decodeStarted)
        return 1;

    st->enabled = enabled;
    return 0;
}

u32 h264bsdGetOutputReliability(storage_t *pStorage,
    h264bsdReliability *pInfo)
{
    h264bsdRelState_t *st;
    h264bsdRelMap_t *m;

    if (pInfo != NULL)
        memset(pInfo, 0, sizeof(*pInfo));

    if (pStorage == NULL || pInfo == NULL)
        return 1;

    st = relState(pStorage);
    if (st == NULL || st->magic != H264BSD_REL_MAGIC || !st->enabled ||
        !st->haveLast || st->lastMap == NULL)
        return 1;

    m = st->lastMap;

    pInfo->planes[0] = m->plane[0];
    pInfo->planes[1] = m->plane[1];
    pInfo->planes[2] = m->plane[2];
    pInfo->stride[0] = m->stride[0];
    pInfo->stride[1] = m->stride[1];
    pInfo->stride[2] = m->stride[2];
    pInfo->width = m->width;
    pInfo->height = m->height;
    pInfo->untrusted[0] = relCountPlane(m->plane[0], m->stride[0],
        m->width, m->height);
    pInfo->untrusted[1] = relCountPlane(m->plane[1], m->stride[1],
        m->width / 2, m->height / 2);
    pInfo->untrusted[2] = relCountPlane(m->plane[2], m->stride[2],
        m->width / 2, m->height / 2);

    return 0;
}

/*------------------------------------------------------------------------------
 * Lifecycle hooks
 *----------------------------------------------------------------------------*/

void h264bsdRelStorageInit(storage_t *pStorage)
{
    h264bsdRelState_t *st;

    if (pStorage == NULL)
        return;

    st = (h264bsdRelState_t *)calloc(1, sizeof(h264bsdRelState_t));
    if (st == NULL)
    {
        pStorage->reliability = NULL;
        return;
    }
    st->magic = H264BSD_REL_MAGIC;
    st->enabled = 0; /* default off */
    pStorage->reliability = st;
}

void h264bsdRelStorageShutdown(storage_t *pStorage)
{
    h264bsdRelState_t *st = relState(pStorage);

    if (st == NULL)
        return;

    relFreeMaps(st);
    free(st);
    pStorage->reliability = NULL;
}

void h264bsdRelDecodeStart(storage_t *pStorage)
{
    h264bsdRelState_t *st = relState(pStorage);

    if (st != NULL && st->magic == H264BSD_REL_MAGIC)
        st->decodeStarted = 1;
}

void h264bsdRelOnDpbReset(storage_t *pStorage)
{
    h264bsdRelState_t *st = relState(pStorage);
    u32 w, h, slots, i, p;

    if (st == NULL || st->magic != H264BSD_REL_MAGIC)
        return;

    relFreeMaps(st);

    if (!st->enabled)
        return;

    if (pStorage->activeSps != NULL)
    {
        w = (u32)pStorage->activeSps->picWidthInMbs * 16u;
        h = (u32)pStorage->activeSps->picHeightInMbs * 16u;
    }
    else
    {
        w = pStorage->currImage->width * 16u;
        h = pStorage->currImage->height * 16u;
    }
    slots = (u32)pStorage->dpb->dpbSize + 1u;

    st->width = w;
    st->height = h;
    st->slots = slots;
    st->maps = (h264bsdRelMap_t *)calloc(slots, sizeof(h264bsdRelMap_t));
    if (st->maps == NULL)
    {
        st->slots = 0;
        st->enabled = 0; /* out of memory: feature stays inert */
        return;
    }

    for (i = 0; i < slots; i++)
    {
        h264bsdRelMap_t *m = &st->maps[i];
        m->state = st;
        m->width = w;
        m->height = h;
        m->stride[0] = w;
        m->stride[1] = w / 2u;
        m->stride[2] = w / 2u;
        m->key = pStorage->dpb->buffer[i].data;

        m->plane[0] = (u8 *)malloc((size_t)w * h);
        m->plane[1] = (u8 *)malloc((size_t)(w / 2u) * (h / 2u));
        m->plane[2] = (u8 *)malloc((size_t)(w / 2u) * (h / 2u));
        for (p = 0; p < 3; p++)
        {
            if (m->plane[p] == NULL)
            {
                /* Allocation failure: drop the whole feature. */
                u32 j, q;
                for (j = 0; j <= i; j++)
                    for (q = 0; q < 3; q++)
                    {
                        free(st->maps[j].plane[q]);
                        st->maps[j].plane[q] = NULL;
                    }
                free(st->maps);
                st->maps = NULL;
                st->slots = 0;
                st->enabled = 0;
                return;
            }
            memset(m->plane[p], 0,
                (size_t)m->stride[p] * (p == 0 ? h : h / 2u));
        }
    }
}

void h264bsdRelBindImage(storage_t *pStorage, image_t *pImage)
{
    h264bsdRelState_t *st = relState(pStorage);
    h264bsdRelMap_t *m;

    if (pImage == NULL)
        return;
    pImage->reliabilityMap = NULL;

    if (st == NULL || st->magic != H264BSD_REL_MAGIC || !st->enabled ||
        st->maps == NULL)
        return;

    m = relMapForData(st, pImage->data);
    if (m == NULL)
        return;

    /* A DPB slot is reused for a new picture: its map starts clean. */
    memset(m->plane[0], 0, (size_t)m->stride[0] * m->height);
    memset(m->plane[1], 0, (size_t)m->stride[1] * (m->height / 2u));
    memset(m->plane[2], 0, (size_t)m->stride[2] * (m->height / 2u));
    pImage->reliabilityMap = m;
}

u32 h264bsdRelMbTypeAllowed(storage_t *pStorage, u32 mbType)
{
    h264bsdRelState_t *st = relState(pStorage);

    if (st == NULL || st->magic != H264BSD_REL_MAGIC || !st->enabled)
        return 0;

    /* mbType_e: 0..5 are P inter types (including P_Skip), 6..30 are
     * coded intra types other than I_PCM, 31 is I_PCM. */
    if (mbType > 5u && mbType != 31u)
        return 1;
    return 0;
}

void h264bsdRelNoteOutput(storage_t *pStorage, const u8 *pPictureData)
{
    h264bsdRelState_t *st = relState(pStorage);
    h264bsdRelMap_t *m;

    if (st == NULL || st->magic != H264BSD_REL_MAGIC)
        return;

    st->haveLast = 0;
    st->lastMap = NULL;

    if (!st->enabled || st->maps == NULL || pPictureData == NULL)
        return;

    m = relMapForData(st, pPictureData);
    if (m != NULL)
    {
        st->lastMap = m;
        st->haveLast = 1;
    }
}

/*------------------------------------------------------------------------------
 * Macroblock / whole-picture marking
 *----------------------------------------------------------------------------*/

void h264bsdRelMarkMb(image_t *pImage, u32 mbNum, u32 untrusted)
{
    h264bsdRelMap_t *m;
    u32 wmb, row, col, x, y;
    u8 v = untrusted ? 1u : 0u;

    if (pImage == NULL || pImage->reliabilityMap == NULL)
        return;
    m = (h264bsdRelMap_t *)pImage->reliabilityMap;

    wmb = m->width / 16u;
    row = mbNum / wmb;
    col = mbNum % wmb;

    for (y = 0; y < 16; y++)
    {
        u8 *rowPtr = m->plane[0] + (size_t)(row * 16 + y) * m->stride[0]
                   + col * 16;
        for (x = 0; x < 16; x++)
            rowPtr[x] = v;
    }
    for (y = 0; y < 8; y++)
    {
        u8 *cbRow = m->plane[1] + (size_t)(row * 8 + y) * m->stride[1]
                  + col * 8;
        u8 *crRow = m->plane[2] + (size_t)(row * 8 + y) * m->stride[2]
                  + col * 8;
        for (x = 0; x < 8; x++)
        {
            cbRow[x] = v;
            crRow[x] = v;
        }
    }
}

void h264bsdRelMarkWholePicture(image_t *pImage)
{
    h264bsdRelMap_t *m;

    if (pImage == NULL || pImage->reliabilityMap == NULL)
        return;
    m = (h264bsdRelMap_t *)pImage->reliabilityMap;

    memset(m->plane[0], 1, (size_t)m->stride[0] * m->height);
    memset(m->plane[1], 1, (size_t)m->stride[1] * (m->height / 2u));
    memset(m->plane[2], 1, (size_t)m->stride[2] * (m->height / 2u));
}

/*------------------------------------------------------------------------------
 * Inter prediction tap propagation
 *
 * The coordinate geometry below mirrors h264bsdPredictSamples() /
 * PredictChroma() in h264bsd_reconstruct.c for the non-OMXDL build.
 *----------------------------------------------------------------------------*/

/* OR one luma reference tap into the destination sample. */
static void relOrLumaTap(h264bsdRelMap_t *pDst, h264bsdRelMap_t *pSrc,
    i32 refX, i32 refY, u32 dstX, u32 dstY)
{
    u32 sx = relClampCoord(refX, pSrc->width);
    u32 sy = relClampCoord(refY, pSrc->height);

    if (pSrc->plane[0][(size_t)sy * pSrc->stride[0] + sx])
    {
        if (dstX < pDst->width && dstY < pDst->height)
            pDst->plane[0][(size_t)dstY * pDst->stride[0] + dstX] = 1;
    }
}

/* OR the bilinear chroma tap set (up to 2x2) for one chroma sample. */
static void relOrChromaTaps(h264bsdRelMap_t *pDst, h264bsdRelMap_t *pSrc,
    i32 baseX, i32 baseY, u32 fracX, u32 fracY, u32 dstX, u32 dstY)
{
    u32 dx, dy;

    for (dy = 0; dy < (fracY ? 2u : 1u); dy++)
    {
        for (dx = 0; dx < (fracX ? 2u : 1u); dx++)
        {
            u32 sx = relClampCoord(baseX + (i32)dx, pSrc->width / 2u);
            u32 sy = relClampCoord(baseY + (i32)dy, pSrc->height / 2u);
            u8 mark;

            mark = pSrc->plane[1][(size_t)sy * pSrc->stride[1] + sx]
                 | pSrc->plane[2][(size_t)sy * pSrc->stride[2] + sx];
            if (mark)
            {
                if (dstX < pDst->width / 2u && dstY < pDst->height / 2u)
                {
                    pDst->plane[1][(size_t)dstY * pDst->stride[1] + dstX] = 1;
                    pDst->plane[2][(size_t)dstY * pDst->stride[2] + dstX] = 1;
                }
            }
        }
    }
}

void h264bsdRelPropagatePartition(image_t *pDstImage, const u8 *pRefData,
    const mv_t *pMv, u32 xA, u32 yA, u32 partX, u32 partY,
    u32 partWidth, u32 partHeight)
{
    h264bsdRelMap_t *pDst;
    h264bsdRelState_t *st;
    h264bsdRelMap_t *pSrc;
    i32 mvHor, mvVer;
    u32 fX, fY;
    u32 ox, oy;
    u32 cpw, cph;
    u32 cx, cy;

    if (pDstImage == NULL || pDstImage->reliabilityMap == NULL ||
        pRefData == NULL || pMv == NULL || partWidth == 0 ||
        partHeight == 0)
        return;

    pDst = (h264bsdRelMap_t *)pDstImage->reliabilityMap;
    st = pDst->state;
    if (st == NULL || !st->enabled)
        return;

    pSrc = relMapForData(st, pRefData);
    if (pSrc == NULL)
        return;

    mvHor = (i32)pMv->hor;
    mvVer = (i32)pMv->ver;
    fX = (u32)(mvHor & 0x3);
    fY = (u32)(mvVer & 0x3);

    /* Luma: the six-tap window for a half phase spans offsets -2..+3
     * relative to the floor integer coordinate; quarter averaging adds an
     * integer neighbour that is always inside that window.  Pure integer
     * motion touches the single integer sample.  Two-dimensional fractional
     * modes combine horizontal and vertical six-tap chains, so their full
     * Cartesian window is the structural tap union. */
    for (oy = 0; oy < partHeight; oy++)
    {
        for (ox = 0; ox < partWidth; ox++)
        {
            u32 dstX = xA + partX + ox;
            u32 dstY = yA + partY + oy;
            i32 baseX = (i32)(xA + partX + ox) + (mvHor >> 2);
            i32 baseY = (i32)(yA + partY + oy) + (mvVer >> 2);

            if (fX == 0 && fY == 0)
            {
                relOrLumaTap(pDst, pSrc, baseX, baseY, dstX, dstY);
            }
            else if (fX != 0 && fY == 0)
            {
                i32 k;
                for (k = -2; k <= 3; k++)
                    relOrLumaTap(pDst, pSrc, baseX + k, baseY, dstX, dstY);
            }
            else if (fX == 0 && fY != 0)
            {
                i32 k;
                for (k = -2; k <= 3; k++)
                    relOrLumaTap(pDst, pSrc, baseX, baseY + k, dstX, dstY);
            }
            else
            {
                i32 dy, dx;
                for (dy = -2; dy <= 3; dy++)
                    for (dx = -2; dx <= 3; dx++)
                        relOrLumaTap(pDst, pSrc, baseX + dx, baseY + dy,
                            dstX, dstY);
            }
        }
    }

    /* Chroma: bilinear interpolation at 1/8-pel phase.  The motion vector
     * units are already 1/8 of a chroma sample (one luma quarter unit ==
     * one chroma eighth). */
    cpw = partWidth >> 1;
    cph = partHeight >> 1;
    {
        i32 cBaseShiftX = mvHor >> 3;
        i32 cBaseShiftY = mvVer >> 3;
        u32 cfX = (u32)(mvHor & 0x7);
        u32 cfY = (u32)(mvVer & 0x7);
        u32 originX = (xA + partX) >> 1;
        u32 originY = (yA + partY) >> 1;

        for (cy = 0; cy < cph; cy++)
        {
            for (cx = 0; cx < cpw; cx++)
            {
                u32 dstCX = originX + cx;
                u32 dstCY = originY + cy;
                i32 baseCX = (i32)(originX + cx) + cBaseShiftX;
                i32 baseCY = (i32)(originY + cy) + cBaseShiftY;

                relOrChromaTaps(pDst, pSrc, baseCX, baseCY, cfX, cfY,
                    dstCX, dstCY);
            }
        }
    }
}

/*------------------------------------------------------------------------------
 * Deblocking conservative upper bound
 *
 * These helpers apply exactly the mark rule from the task specification to
 * one edge.  The OR is computed from the pre-operation values and only the
 * specified neighbourhood is written, so repeated/adjacent edges observe
 * results propagated by earlier edges when the traversal drives them in the
 * production order.
 *----------------------------------------------------------------------------*/

/* Vertical luma edge; pData points at q0 of the first of 4 sample rows. */
static void relDeblockLumaVer(u8 *pData, u32 bS, i32 stride)
{
    u32 row;

    for (row = 0; row < 4; row++, pData += stride)
    {
        u8 v;

        if (bS == 4)
        {
            v = (u8)(pData[-4] | pData[-3] | pData[-2] | pData[-1] |
                     pData[0] | pData[1] | pData[2] | pData[3]);
            pData[-3] = v;
            pData[-2] = v;
            pData[-1] = v;
            pData[0] = v;
            pData[1] = v;
            pData[2] = v;
        }
        else
        {
            v = (u8)(pData[-3] | pData[-2] | pData[-1] |
                     pData[0] | pData[1] | pData[2]);
            pData[-2] = v;
            pData[-1] = v;
            pData[0] = v;
            pData[1] = v;
        }
    }
}

/* Horizontal luma edge; pData points at q0 of the first column.
 * columns is 4 (separate 4-pixel edges) or 16 (equal-bS grouped edge). */
static void relDeblockLumaHor(u8 *pData, u32 bS, i32 stride, u32 columns)
{
    u32 col;

    for (col = 0; col < columns; col++, pData++)
    {
        u8 v;

        if (bS == 4)
        {
            v = (u8)(pData[-4 * stride] | pData[-3 * stride] |
                     pData[-2 * stride] | pData[-stride] | pData[0] |
                     pData[stride] | pData[2 * stride] |
                     pData[3 * stride]);
            pData[-3 * stride] = v;
            pData[-2 * stride] = v;
            pData[-stride] = v;
            pData[0] = v;
            pData[stride] = v;
            pData[2 * stride] = v;
        }
        else
        {
            v = (u8)(pData[-3 * stride] | pData[-2 * stride] |
                     pData[-stride] | pData[0] | pData[stride] |
                     pData[2 * stride]);
            pData[-2 * stride] = v;
            pData[-stride] = v;
            pData[0] = v;
            pData[stride] = v;
        }
    }
}

/* Vertical chroma edge; the production filter handles 2 sample rows. */
static void relDeblockChromaVer(u8 *pData, i32 stride)
{
    u32 row;

    for (row = 0; row < 2; row++, pData += stride)
    {
        u8 v = (u8)(pData[-2] | pData[-1] | pData[0] | pData[1]);
        pData[-1] = v; /* p0 */
        pData[0] = v;  /* q0 */
    }
}

/* Horizontal chroma edge; columns is 2 (separate edges) or 8 (grouped). */
static void relDeblockChromaHor(u8 *pData, i32 stride, u32 columns)
{
    u32 col;

    for (col = 0; col < columns; col++, pData++)
    {
        u8 v = (u8)(pData[-2 * stride] | pData[-stride] |
                     pData[0] | pData[stride]);
        pData[-stride] = v; /* p0 */
        pData[0] = v;       /* q0 */
    }
}

void h264bsdRelDeblockMb(image_t *pImage, const void *pBsys,
    u32 mbRow, u32 mbCol, u32 picWidthInMbs)
{
    h264bsdRelMap_t *m;
    const h264bsdRelBs_t *bS;
    const h264bsdRelBs_t *tmp;
    u8 *pLuma;
    u8 *pCb;
    u8 *pCr;
    u8 *pCbCur;
    u8 *pCrCur;
    u32 blockRow;
    i32 lumaStride, chromaStride;

    (void)picWidthInMbs; /* geometry derived from the map strides */

    if (pImage == NULL || pImage->reliabilityMap == NULL || pBsys == NULL)
        return;

    m = (h264bsdRelMap_t *)pImage->reliabilityMap;
    if (m->state == NULL || !m->state->enabled)
        return;

    bS = (const h264bsdRelBs_t *)pBsys;
    lumaStride = (i32)m->stride[0];
    chromaStride = (i32)m->stride[1];

    /* ---- Luma: mirror FilterLuma() traversal ---- */
    pLuma = m->plane[0]
          + (size_t)(mbRow * 16) * lumaStride
          + (size_t)(mbCol * 16);
    tmp = bS;
            for (blockRow = 4; blockRow--;)
            {
                if (tmp[0].left)
                    relDeblockLumaVer(pLuma, tmp[0].left, lumaStride);
                if (tmp[1].left)
                    relDeblockLumaVer(pLuma + 4, tmp[1].left, lumaStride);
                if (tmp[2].left)
                    relDeblockLumaVer(pLuma + 8, tmp[2].left, lumaStride);
                if (tmp[3].left)
                    relDeblockLumaVer(pLuma + 12, tmp[3].left, lumaStride);

                if (tmp[0].top == tmp[1].top &&
                    tmp[1].top == tmp[2].top &&
                    tmp[2].top == tmp[3].top)
                {
                    if (tmp[0].top)
                        relDeblockLumaHor(pLuma, tmp[0].top, lumaStride, 16);
                }
                else
                {
                    if (tmp[0].top)
                        relDeblockLumaHor(pLuma, tmp[0].top, lumaStride, 4);
                    if (tmp[1].top)
                        relDeblockLumaHor(pLuma + 4, tmp[1].top,
                            lumaStride, 4);
                    if (tmp[2].top)
                        relDeblockLumaHor(pLuma + 8, tmp[2].top,
                            lumaStride, 4);
                    if (tmp[3].top)
                        relDeblockLumaHor(pLuma + 12, tmp[3].top,
                            lumaStride, 4);
                }

                pLuma += (size_t)lumaStride * 4;
                tmp += 4;
            }

            /* ---- Chroma: mirror FilterChroma() traversal (Cb and Cr) ---- */
            pCb = m->plane[1]
                + (size_t)(mbRow * 8) * chromaStride
                + (size_t)(mbCol * 8);
            pCr = m->plane[2]
                + (size_t)(mbRow * 8) * chromaStride
                + (size_t)(mbCol * 8);
            tmp = bS;
            pCbCur = pCb;
            pCrCur = pCr;
            for (blockRow = 2; blockRow--;)
            {
                if (tmp[0].left)
                {
                    relDeblockChromaVer(pCbCur, chromaStride);
                    relDeblockChromaVer(pCrCur, chromaStride);
                }
                if (tmp[4].left)
                {
                    relDeblockChromaVer(pCbCur + 2 * chromaStride,
                        chromaStride);
                    relDeblockChromaVer(pCrCur + 2 * chromaStride,
                        chromaStride);
                }
                if (tmp[2].left)
                {
                    relDeblockChromaVer(pCbCur + 4, chromaStride);
                    relDeblockChromaVer(pCrCur + 4, chromaStride);
                }
                if (tmp[6].left)
                {
                    relDeblockChromaVer(pCbCur + 2 * chromaStride + 4,
                        chromaStride);
                    relDeblockChromaVer(pCrCur + 2 * chromaStride + 4,
                        chromaStride);
                }

                if (tmp[0].top == tmp[1].top &&
                    tmp[1].top == tmp[2].top &&
                    tmp[2].top == tmp[3].top)
                {
                    if (tmp[0].top)
                    {
                        relDeblockChromaHor(pCbCur, chromaStride, 8);
                        relDeblockChromaHor(pCrCur, chromaStride, 8);
                    }
                }
                else
                {
                    if (tmp[0].top)
                    {
                        relDeblockChromaHor(pCbCur, chromaStride, 2);
                        relDeblockChromaHor(pCrCur, chromaStride, 2);
                    }
                    if (tmp[1].top)
                    {
                        relDeblockChromaHor(pCbCur + 2, chromaStride, 2);
                        relDeblockChromaHor(pCrCur + 2, chromaStride, 2);
                    }
                    if (tmp[2].top)
                    {
                        relDeblockChromaHor(pCbCur + 4, chromaStride, 2);
                        relDeblockChromaHor(pCrCur + 4, chromaStride, 2);
                    }
                    if (tmp[3].top)
                    {
                        relDeblockChromaHor(pCbCur + 6, chromaStride, 2);
                        relDeblockChromaHor(pCrCur + 6, chromaStride, 2);
                    }
                }

                tmp += 8;
                pCbCur += (size_t)chromaStride * 4;
                pCrCur += (size_t)chromaStride * 4;
            }
}
