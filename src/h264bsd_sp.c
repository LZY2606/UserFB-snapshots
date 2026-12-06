/*
 * Copyright (C) 2026 The h264bsd contributors
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/*------------------------------------------------------------------------------

    Table of contents

     1. Include headers
     2. Module defines / tables
     3. Local transform and rounding helpers
     4. Luma 4x4 SP synthesis
     5. Chroma DC/AC SP synthesis
     6. h264bsdSpReconstructMb

    The integer arithmetic follows H.264 clause 8.6 and the reference
    decoder process (itrans_sp / itrans_sp_cr), using the raw CAVLC levels
    already parsed into pMbLayer->residual.level instead of recovering them
    from the normally dequantized coefficient plane.

------------------------------------------------------------------------------*/

#include "h264bsd_sp.h"
#include "h264bsd_util.h"

/*------------------------------------------------------------------------------
    2. Module defines / tables
------------------------------------------------------------------------------*/

/* Inverse quantization level scale V for QP % 6, indexed by raster position
 * within a 4x4 block (the same values as the H.264 levelScale table laid out
 * in raster order). */
static const i32 spV[6][4][4] = {
    { {10, 13, 10, 13}, {13, 16, 13, 16},
      {10, 13, 10, 13}, {13, 16, 13, 16} },
    { {11, 14, 11, 14}, {14, 18, 14, 18},
      {11, 14, 11, 14}, {14, 18, 14, 18} },
    { {13, 16, 13, 16}, {16, 20, 16, 20},
      {13, 16, 13, 16}, {16, 20, 16, 20} },
    { {14, 18, 14, 18}, {18, 23, 18, 23},
      {14, 18, 14, 18}, {18, 23, 18, 23} },
    { {16, 20, 16, 20}, {20, 25, 20, 25},
      {16, 20, 16, 20}, {20, 25, 20, 25} },
    { {18, 23, 18, 23}, {23, 29, 23, 29},
      {18, 23, 18, 23}, {23, 29, 23, 29} }
};

/* Quantization multiplier MF for QP % 6, raster position. */
static const i32 spMF[6][4][4] = {
    { {13107,  8066, 13107,  8066}, { 8066,  5243,  8066,  5243},
      {13107,  8066, 13107,  8066}, { 8066,  5243,  8066,  5243} },
    { {11916,  7490, 11916,  7490}, { 7490,  4660,  7490,  4660},
      {11916,  7490, 11916,  7490}, { 7490,  4660,  7490,  4660} },
    { {10082,  6554, 10082,  6554}, { 6554,  4194,  6554,  4194},
      {10082,  6554, 10082,  6554}, { 6554,  4194,  6554,  4194} },
    { { 9362,  5825,  9362,  5825}, { 5825,  3647,  5825,  3647},
      { 9362,  5825,  9362,  5825}, { 5825,  3647,  5825,  3647} },
    { { 8192,  5243,  8192,  5243}, { 5243,  3355,  5243,  3355},
      { 8192,  5243,  8192,  5243}, { 5243,  3355,  5243,  3355} },
    { { 7282,  4559,  7282,  4559}, { 4559,  2893,  4559,  2893},
      { 7282,  4559,  7282,  4559}, { 4559,  2893,  4559,  2893} }
};

/* SP decoding scaling matrix (H.264 EQ. 8-425), raster position. */
static const i32 spA[4][4] = {
    { 16, 20, 16, 20},
    { 20, 25, 20, 25},
    { 16, 20, 16, 20},
    { 20, 25, 20, 25}
};

/* CAVLC zig-zag scan index for each raster index r*4+c. The residual level
 * arrays store coefficients in scan order. */
static const u8 spRasterToScan[16] = {
    0, 1, 5, 6,
    2, 4, 7, 12,
    3, 8, 11, 13,
    9, 10, 14, 15
};

/* Position (x,y) in pixels of the 16 luma 4x4 blocks inside a macroblock;
 * same ordering as h264bsdBlockX/h264bsdBlockY. */
static const u8 spBlockX[16] = { 0, 4, 0, 4, 8, 12, 8, 12,
                                 0, 4, 0, 4, 8, 12, 8, 12 };
static const u8 spBlockY[16] = { 0, 0, 4, 4, 0, 0, 4, 4,
                                 8, 8, 12, 12, 8, 8, 12, 12 };

#define SP_Q_BITS 15
#define SP_DQ_BITS 6

/*------------------------------------------------------------------------------
    3. Local transform and rounding helpers
------------------------------------------------------------------------------*/

/* Rounding right shift with round-to-nearest ties-up in magnitude domain,
 * identical to the reference `rshift_rnd_sf(x, a) = (x + 1 << (a-1)) >> a`. */
static i32 spRndShift(i32 x, u32 a)
{
    return (x + (i32)(1u << (a - 1))) >> (i32)a;
}

static i32 spAbs(i32 x)
{
    return x < 0 ? -x : x;
}

/* sign(a) * round(|a| * mf / 2^bits), with the rounding performed by
 * spRndShift exactly as in the clause 8.6 quantization steps. */
static i32 spQuantize(i32 value, i32 mf, u32 bits)
{
    i32 q = spRndShift(spAbs(value) * mf, bits);
    return value < 0 ? -q : q;
}

/* Forward 4x4 integer transform (core butterfly, no scaling), operating
 * on a raster-order 4x4 block. */
static void spForward4x4(const i32 src[4][4], i32 dst[4][4])
{
    i32 tmp[16];
    i32 r, c;

    for (r = 0; r < 4; r++)
    {
        i32 p0 = src[r][0], p1 = src[r][1], p2 = src[r][2], p3 = src[r][3];
        i32 t0 = p0 + p3, t1 = p1 + p2, t2 = p1 - p2, t3 = p0 - p3;
        tmp[r * 4 + 0] = t0 + t1;
        tmp[r * 4 + 1] = (t3 << 1) + t2;
        tmp[r * 4 + 2] = t0 - t1;
        tmp[r * 4 + 3] = t3 - (t2 << 1);
    }

    for (c = 0; c < 4; c++)
    {
        i32 p0 = tmp[0 * 4 + c], p1 = tmp[1 * 4 + c];
        i32 p2 = tmp[2 * 4 + c], p3 = tmp[3 * 4 + c];
        i32 t0 = p0 + p3, t1 = p1 + p2, t2 = p1 - p2, t3 = p0 - p3;
        dst[0][c] = t0 + t1;
        dst[1][c] = t2 + (t3 << 1);
        dst[2][c] = t0 - t1;
        dst[3][c] = t3 - (t2 << 1);
    }
}

/* Inverse 4x4 integer transform (core butterfly, no final scaling shift). */
static void spInverse4x4(const i32 src[4][4], i32 dst[4][4])
{
    i32 tmp[16];
    i32 r, c;

    for (r = 0; r < 4; r++)
    {
        i32 t0 = src[r][0], t1 = src[r][1];
        i32 t2 = src[r][2], t3 = src[r][3];
        i32 p0 = t0 + t2, p1 = t0 - t2;
        i32 p2 = (t1 >> 1) - t3, p3 = t1 + (t3 >> 1);
        tmp[r * 4 + 0] = p0 + p3;
        tmp[r * 4 + 1] = p1 + p2;
        tmp[r * 4 + 2] = p1 - p2;
        tmp[r * 4 + 3] = p0 - p3;
    }

    for (c = 0; c < 4; c++)
    {
        i32 t0 = tmp[0 * 4 + c], t1 = tmp[1 * 4 + c];
        i32 t2 = tmp[2 * 4 + c], t3 = tmp[3 * 4 + c];
        i32 p0 = t0 + t2, p1 = t0 - t2;
        i32 p2 = (t1 >> 1) - t3, p3 = t1 + (t3 >> 1);
        dst[0][c] = p0 + p3;
        dst[1][c] = p1 + p2;
        dst[2][c] = p1 - p2;
        dst[3][c] = p0 - p3;
    }
}

/* Final inverse-transform scaling, rounding and 8-bit clipping. */
static u8 spFinalSample(i32 residual)
{
    i32 v = spRndShift(residual, SP_DQ_BITS);
    return (u8)CLIP1(v);
}

/*------------------------------------------------------------------------------
    4. Luma 4x4 SP synthesis
------------------------------------------------------------------------------*/

static u32 spLumaBlock(const u8 *pred, u32 predStride,
    const i32 levels[16], u32 qpY, u32 qsY, u32 spForSwitch,
    u8 *out, u32 outStride)
{
    i32 p[4][4], f[4][4], w[4][4], r[4][4];
    i32 levelRaster[16];
    u32 qpRem = qpY % 6, qpDiv = qpY / 6;
    u32 qsRem = qsY % 6, qsDiv = qsY / 6;
    u32 qBitsSp = SP_Q_BITS + qsDiv;
    u32 pos, j, i;

    for (j = 0; j < 4; j++)
        for (i = 0; i < 4; i++)
            p[j][i] = (i32)pred[j * predStride + i];

    for (pos = 0; pos < 16; pos++)
        levelRaster[pos] = levels[spRasterToScan[pos]];

    spForward4x4(p, f);

    if (spForSwitch)
    {
        /* Switching SP branch (clause 8.6): quantize the transformed
         * prediction with Qs, add the coded levels, dequantize with Qs. */
        for (j = 0; j < 4; j++)
        {
            for (i = 0; i < 4; i++)
            {
                i32 qPred = spQuantize(f[j][i], spMF[qsRem][j][i], qBitsSp);
                i32 sum = qPred + levelRaster[j * 4 + i];
                w[j][i] = (sum * spV[qsRem][j][i]) << (i32)qsDiv;
            }
        }
    }
    else
    {
        /* Ordinary SP branch: rebuild the QP-domain residual in the forward
         * transform domain, add it to the transformed prediction, then
         * re-quantize and dequantize the sum with Qs. */
        for (j = 0; j < 4; j++)
        {
            for (i = 0; i < 4; i++)
            {
                i32 icof = levelRaster[j * 4 + i];
                i32 resFwd =
                    ((icof * spV[qpRem][j][i] * spA[j][i]) << (i32)qpDiv) >> 6;
                i32 total = f[j][i] + resFwd;
                i32 q = spQuantize(total, spMF[qsRem][j][i], qBitsSp);
                w[j][i] = (q * spV[qsRem][j][i]) << (i32)qsDiv;
            }
        }
    }

    spInverse4x4(w, r);

    for (j = 0; j < 4; j++)
        for (i = 0; i < 4; i++)
            out[j * outStride + i] = spFinalSample(r[j][i]);

    return HANTRO_OK;
}

/*------------------------------------------------------------------------------
    5. Chroma DC/AC SP synthesis (4:2:0, one 8x8 component plane)
------------------------------------------------------------------------------*/

static u32 spChromaPlane(const u8 *pred8, const i32 dcLevels[4],
    const i32 *acLevels[4], u32 qpY, i32 chromaQpOffset,
    u32 qsY, u32 spForSwitch, u8 *out8)
{
    i32 p[8][8], f[8][8];
    i32 w[8][8];
    i32 mp[4], mpQ[4], dcW[4];
    u32 qpC = h264bsdQpC[CLIP3(0, 51, (i32)qpY + chromaQpOffset)];
    u32 qsC = h264bsdQpC[CLIP3(0, 51, (i32)qsY + chromaQpOffset)];
    u32 qpRem = qpC % 6, qpDiv = qpC / 6;
    u32 qsRem = qsC % 6, qsDiv = qsC / 6;
    u32 qBitsSp = SP_Q_BITS + qsDiv;
    u32 q, br, bc, j, i;

    for (j = 0; j < 8; j++)
        for (i = 0; i < 8; i++)
            p[j][i] = (i32)pred8[j * 8 + i];

    /* forward transform each of the four 4x4 chroma blocks */
    for (br = 0; br < 8; br += 4)
    {
        for (bc = 0; bc < 8; bc += 4)
        {
            i32 blockIn[4][4], blockOut[4][4];
            for (j = 0; j < 4; j++)
                for (i = 0; i < 4; i++)
                    blockIn[j][i] = p[br + j][bc + i];
            spForward4x4(blockIn, blockOut);
            for (j = 0; j < 4; j++)
                for (i = 0; i < 4; i++)
                    f[br + j][bc + i] = blockOut[j][i];
        }
    }

    /* 2x2 Hadamard of the four block DC coefficients, ordered as the
     * chroma DC scan: [TL, TR, BL, BR] in the level placement but the
     * reference arithmetic uses the permuted basis below. */
    mp[0] = f[0][0] + f[4][0] + f[0][4] + f[4][4];
    mp[1] = f[0][0] - f[4][0] + f[0][4] - f[4][4];
    mp[2] = f[0][0] + f[4][0] - f[0][4] - f[4][4];
    mp[3] = f[0][0] - f[4][0] - f[0][4] + f[4][4];

    /* DC synthesis. dcLevels[q] belongs to grid position q:
     * 0 -> (row0,col0), 1 -> (row0,col4), 2 -> (row4,col0),
     * 3 -> (row4,col4). */
    for (q = 0; q < 4; q++)
    {
        if (spForSwitch)
        {
            i32 qPred = spQuantize(mp[q], spMF[qsRem][0][0],
                qBitsSp + 1);
            i32 sum = qPred + dcLevels[q];
            mpQ[q] = (sum * spV[qsRem][0][0]) << (i32)qsDiv;
        }
        else
        {
            i32 resDc =
                ((dcLevels[q] * spV[qpRem][0][0] * spA[0][0]) <<
                 (i32)qpDiv) >> 5;
            i32 total = mp[q] + resDc;
            i32 qD = spQuantize(total, spMF[qsRem][0][0], qBitsSp + 1);
            mpQ[q] = (qD * spV[qsRem][0][0]) << (i32)qsDiv;
        }
    }

    /* inverse 2x2 transform, mapping the Hadamard domain back to the four
     * block DC positions (plain >>1 as in the reference process). */
    dcW[0] = (mpQ[0] + mpQ[1] + mpQ[2] + mpQ[3]) >> 1;
    dcW[1] = (mpQ[0] + mpQ[1] - mpQ[2] - mpQ[3]) >> 1;
    dcW[2] = (mpQ[0] - mpQ[1] + mpQ[2] - mpQ[3]) >> 1;
    dcW[3] = (mpQ[0] - mpQ[1] - mpQ[2] + mpQ[3]) >> 1;

    /* AC coefficients of the four blocks; DC positions take the 2x2
     * inverse-transformed values computed above. */
    for (q = 0; q < 4; q++)
    {
        br = (q & 2) ? 4 : 0;
        bc = (q & 1) ? 4 : 0;

        w[br][bc] = dcW[q];

        for (j = 0; j < 4; j++)
        {
            for (i = 0; i < 4; i++)
            {
                if (j == 0 && i == 0)
                    continue;

                {
                    u32 rasterPos = j * 4 + i;
                    i32 level = acLevels[q][spRasterToScan[rasterPos]];

                    if (spForSwitch)
                    {
                        i32 qPred = spQuantize(f[br + j][bc + i],
                            spMF[qsRem][j][i], qBitsSp);
                        i32 sum = qPred + level;
                        w[br + j][bc + i] =
                            (sum * spV[qsRem][j][i]) << (i32)qsDiv;
                    }
                    else
                    {
                        i32 resAc =
                            ((level * spV[qpRem][j][i] * spA[j][i]) <<
                             (i32)qpDiv) >> 6;
                        i32 total = f[br + j][bc + i] + resAc;
                        i32 qA = spQuantize(total, spMF[qsRem][j][i],
                            qBitsSp);
                        w[br + j][bc + i] =
                            (qA * spV[qsRem][j][i]) << (i32)qsDiv;
                    }
                }
            }
        }
    }

    /* inverse 4x4 transform per chroma block and write clipped samples */
    for (q = 0; q < 4; q++)
    {
        i32 blockIn[4][4], blockOut[4][4];
        br = (q & 2) ? 4 : 0;
        bc = (q & 1) ? 4 : 0;
        for (j = 0; j < 4; j++)
            for (i = 0; i < 4; i++)
                blockIn[j][i] = w[br + j][bc + i];
        spInverse4x4(blockIn, blockOut);
        for (j = 0; j < 4; j++)
            for (i = 0; i < 4; i++)
                out8[(br + j) * 8 + (bc + i)] =
                    spFinalSample(blockOut[j][i]);
    }

    return HANTRO_OK;
}

/*------------------------------------------------------------------------------
    6. h264bsdSpReconstructMb
------------------------------------------------------------------------------*/

u32 h264bsdSpReconstructMb(mbStorage_t *pMb,
    macroblockLayer_t *pMbLayer, u8 *data)
{
    u32 b, q;
    u32 isSkip = (pMb->mbType == P_Skip);
    i32 zeroLuma[16];
    i32 zeroChromaAc[4][16];

    for (b = 0; b < 16; b++)
        zeroLuma[b] = 0;
    for (q = 0; q < 4; q++)
        for (u32 m = 0; m < 16; m++)
            zeroChromaAc[q][m] = 0;

    /* Luma: 16 4x4 blocks. The parsed level arrays stay in scan order;
     * for skipped macroblocks every level is implicitly zero. */
    for (b = 0; b < 16; b++)
    {
        const i32 *levels = isSkip ? zeroLuma : pMbLayer->residual.level[b];
        u8 *predBlock;
        u8 *outBlock;
        u32 x = spBlockX[b];
        u32 y = spBlockY[b];

        predBlock = data + y * 16 + x;
        outBlock = data + y * 16 + x;

        if (spLumaBlock(predBlock, 16, levels, pMb->qpY, pMb->qsY,
                pMb->spForSwitch, outBlock, 16) != HANTRO_OK)
            return HANTRO_NOK;
    }

    /* Chroma: Cb plane at data+256, Cr plane at data+320, 8x8 stride 8.
     * Chroma DC levels are packed in residual.level[25][0..3] (Cb) and
     * [4..7] (Cr); the eight chroma AC blocks are residual.level[16..23]. */
    for (q = 0; q < 2; q++)
    {
        i32 dcLevels[4];
        const i32 *acLevels[4];
        u8 *chromaData = data + 256 + q * 64;
        u32 k;

        for (k = 0; k < 4; k++)
            dcLevels[k] = isSkip ? 0 :
                pMbLayer->residual.level[25][q * 4 + k];

        for (k = 0; k < 4; k++)
        {
            u32 blockIndex = 16 + q * 4 + k;
            acLevels[k] = isSkip ? zeroChromaAc[k] :
                pMbLayer->residual.level[blockIndex];
        }

        if (spChromaPlane(chromaData, dcLevels, acLevels,
                pMb->qpY, pMb->chromaQpIndexOffset, pMb->qsY,
                pMb->spForSwitch, chromaData) != HANTRO_OK)
            return HANTRO_NOK;
    }

    return HANTRO_OK;
}
