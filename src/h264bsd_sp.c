/*
 * Copyright (C) 2026 h264bsd SP switching extension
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
     2. Module defines
     3. Local tables
     4. Local functions
     5. h264bsdSpReconstructInterMb

    The integer process implemented here is the H.264 clause 8.6 SP/SI
    sample construction, with the same rounding and scaling constants as
    the JM reference decoder (itrans_sp / itrans_sp_cr). The two branches
    are selected by sp_for_switch_flag:
      - flag == 1 : secondary/switching SP, the Qs-quantized prediction
                    transform coefficients are added to the coded levels in
                    the Qs domain;
      - flag == 0 : primary/normal SP, the coded residual is scaled with
                    the normal QP, added to the forward-transformed
                    prediction and the sum is quantized/dequantized with Qs.

------------------------------------------------------------------------------*/

#include "h264bsd_sp.h"
#include "h264bsd_util.h"

/* Switch off signed-shift lint noise, the code mirrors the reference
 * integer process which relies on arithmetic right shifts. */
/*lint -e701 -e702 */

/*------------------------------------------------------------------------------
    2. Module defines
------------------------------------------------------------------------------*/

#define SP_Q_BITS 15
#define SP_DQ_BITS 6

/*------------------------------------------------------------------------------
    3. Local tables

    Inverse quantization scale V for the default 4x4 scaling list, indexed
    by QP % 6 and raster position [row][col] (identical to the H.264
    LevelScale table arranged as a 4x4 matrix).
------------------------------------------------------------------------------*/

static const i32 spDequant[6][4][4] = {
    { { 10, 13, 10, 13},
      { 13, 16, 13, 16},
      { 10, 13, 10, 13},
      { 13, 16, 13, 16}},
    { { 11, 14, 11, 14},
      { 14, 18, 14, 18},
      { 11, 14, 11, 14},
      { 14, 18, 14, 18}},
    { { 13, 16, 13, 16},
      { 16, 20, 16, 20},
      { 13, 16, 13, 16},
      { 16, 20, 16, 20}},
    { { 14, 18, 14, 18},
      { 18, 23, 18, 23},
      { 14, 18, 14, 18},
      { 18, 23, 18, 23}},
    { { 16, 20, 16, 20},
      { 20, 25, 20, 25},
      { 16, 20, 16, 20},
      { 20, 25, 20, 25}},
    { { 18, 23, 18, 23},
      { 23, 29, 23, 29},
      { 18, 23, 18, 23},
      { 23, 29, 23, 29}}
};

/* Quantization reciprocal scale MF for the default 4x4 scaling list. */
static const i32 spQuant[6][4][4] = {
    { { 13107,  8066, 13107,  8066},
      {  8066,  5243,  8066,  5243},
      { 13107,  8066, 13107,  8066},
      {  8066,  5243,  8066,  5243}},
    { { 11916,  7490, 11916,  7490},
      {  7490,  4660,  7490,  4660},
      { 11916,  7490, 11916,  7490},
      {  7490,  4660,  7490,  4660}},
    { { 10082,  6554, 10082,  6554},
      {  6554,  4194,  6554,  4194},
      { 10082,  6554, 10082,  6554},
      {  6554,  4194,  6554,  4194}},
    { {  9362,  5825,  9362,  5825},
      {  5825,  3647,  5825,  3647},
      {  9362,  5825,  9362,  5825},
      {  5825,  3647,  5825,  3647}},
    { {  8192,  5243,  8192,  5243},
      {  5243,  3355,  5243,  3355},
      {  8192,  5243,  8192,  5243},
      {  5243,  3355,  5243,  3355}},
    { {  7282,  4559,  7282,  4559},
      {  4559,  2893,  4559,  2893},
      {  7282,  4559,  7282,  4559},
      {  4559,  2893,  4559,  2893}}
};

/* SP branch-B normalization matrix A (clause 8.6, equation 8-425 area). */
static const i32 spA[4][4] = {
    { 16, 20, 16, 20},
    { 20, 25, 20, 25},
    { 16, 20, 16, 20},
    { 20, 25, 20, 25}
};

/* Zig-zag scan index -> raster linear index (row*4 + col) for a 4x4
 * frame block. Scan index 0 is the DC coefficient. */
static const u8 spScanToRaster[16] = {
    0,  1,  4,  8,  5,  2,  3,  6,
    9, 12, 13, 10,  7, 11, 14, 15
};

/* Block origin (x,y) in pixels inside a 16x16 MB for residual block
 * index 0..15; mirrors h264bsdBlockX/h264bsdBlockY. */
static const u8 spBlockX[16] = {
    0, 4, 0, 4, 8, 12, 8, 12, 0, 4, 0, 4, 8, 12, 8, 12
};
static const u8 spBlockY[16] = {
    0, 0, 4, 4, 0, 0, 4, 4, 8, 8, 12, 12, 8, 8, 12, 12
};

/*------------------------------------------------------------------------------
    4. Local functions
------------------------------------------------------------------------------*/

/* Rounding right shift with the H.264 bias (x + 2^(a-1)) >> a.
 * 64-bit intermediates keep large (but syntactically possible) levels
 * overflow-free; the arithmetic shift of a signed negative value matches
 * the reference integer process. */
static long long spRndShift(long long x, int a)
{
    return (x + ((long long)1 << (a - 1))) >> a;
}

static int spClipByte(long long x)
{
    if (x < 0)
        return 0;
    if (x > 255)
        return 255;
    return (int)x;
}

/* Forward 4x4 integer transform (same butterflies as JM forward4x4). */
static void spForward4x4(long long b[4][4])
{
    int r, c;
    long long tmp[16];

    /* horizontal */
    for (r = 0; r < 4; r++)
    {
        long long p0 = b[r][0], p1 = b[r][1], p2 = b[r][2], p3 = b[r][3];
        long long t0 = p0 + p3, t1 = p1 + p2, t2 = p1 - p2, t3 = p0 - p3;
        tmp[r * 4 + 0] = t0 + t1;
        tmp[r * 4 + 1] = (t3 << 1) + t2;
        tmp[r * 4 + 2] = t0 - t1;
        tmp[r * 4 + 3] = t3 - (t2 << 1);
    }
    /* vertical */
    for (c = 0; c < 4; c++)
    {
        long long p0 = tmp[0 * 4 + c], p1 = tmp[1 * 4 + c];
        long long p2 = tmp[2 * 4 + c], p3 = tmp[3 * 4 + c];
        long long t0 = p0 + p3, t1 = p1 + p2, t2 = p1 - p2, t3 = p0 - p3;
        b[0][c] = t0 + t1;
        b[1][c] = t2 + (t3 << 1);
        b[2][c] = t0 - t1;
        b[3][c] = t3 - (t2 << 1);
    }
}

/* Inverse 4x4 core transform (no final scaling shift), same as JM
 * inverse4x4. Output is the unscaled residual transform. */
static void spInverse4x4(long long t[4][4], long long b[4][4])
{
    int r, c;
    long long tmp[16];

    /* horizontal */
    for (r = 0; r < 4; r++)
    {
        long long t0 = t[r][0], t1 = t[r][1], t2 = t[r][2], t3 = t[r][3];
        long long p0 = t0 + t2;
        long long p1 = t0 - t2;
        long long p2 = (t1 >> 1) - t3;
        long long p3 = t1 + (t3 >> 1);
        tmp[r * 4 + 0] = p0 + p3;
        tmp[r * 4 + 1] = p1 + p2;
        tmp[r * 4 + 2] = p1 - p2;
        tmp[r * 4 + 3] = p0 - p3;
    }
    /* vertical */
    for (c = 0; c < 4; c++)
    {
        long long t0 = tmp[0 * 4 + c], t1 = tmp[1 * 4 + c];
        long long t2 = tmp[2 * 4 + c], t3 = tmp[3 * 4 + c];
        long long p0 = t0 + t2;
        long long p1 = t0 - t2;
        long long p2 = (t1 >> 1) - t3;
        long long p3 = t1 + (t3 >> 1);
        b[0][c] = p0 + p3;
        b[1][c] = p1 + p2;
        b[2][c] = p1 - p2;
        b[3][c] = p0 - p3;
    }
}

/* SP synthesis for one 4x4 block.
 * pred    : 16 prediction bytes of the block in raster order
 * scanLev : 16 raw CAVLC levels in zig-zag scan order (NULL -> all zero)
 * qp/qs   : normal QP and switching Qs for this plane
 * flag    : sp_for_switch_flag (1 = secondary branch)
 * out     : 16 reconstructed bytes in raster order */
static void spProcessBlock(const u8 *pred, const i32 *scanLev,
    u32 qp, u32 qs, u32 flag, u8 *out)
{
    long long P[4][4], F[4][4], C[4][4], R[4][4];
    i32 L[4][4] = {{0, 0, 0, 0}, {0, 0, 0, 0},
                   {0, 0, 0, 0}, {0, 0, 0, 0}};
    int r, c, k;
    int qpRem = (int)(qp % 6), qpPer = (int)(qp / 6);
    int qsRem = (int)(qs % 6), qsPer = (int)(qs / 6);
    int qBitsSp = SP_Q_BITS + qsPer;

    for (r = 0; r < 4; r++)
        for (c = 0; c < 4; c++)
            P[r][c] = pred[r * 4 + c];

    if (scanLev)
    {
        for (k = 0; k < 16; k++)
        {
            int idx = spScanToRaster[k];
            L[idx >> 2][idx & 3] = scanLev[k];
        }
    }

    /* Forward transform of the motion-compensated prediction block. */
    for (r = 0; r < 4; r++)
        for (c = 0; c < 4; c++)
            F[r][c] = P[r][c];
    spForward4x4(F);

    for (r = 0; r < 4; r++)
    {
        for (c = 0; c < 4; c++)
        {
            long long icof = L[r][c];
            long long synth;

            if (flag)
            {
                /* Secondary/switching SP (clause 8.6 branch 1):
                 * quantize the prediction coefficient with Qs, add the
                 * coded level in the Qs level domain, dequantize. */
                long long qP = spRndShift((F[r][c] < 0 ? -F[r][c] : F[r][c]) *
                                        spQuant[qsRem][r][c],
                                    qBitsSp);
                if (F[r][c] < 0)
                    qP = -qP;
                synth = qP + icof;
                C[r][c] = synth * spDequant[qsRem][r][c] << qsPer;
            }
            else
            {
                /* Primary/normal SP (clause 8.6 branch 2): scale the
                 * coded residual with the normal QP (including the A
                 * normalization and the >>6 stage), add it to the
                 * forward-transformed prediction, then quantize and
                 * dequantize the sum with Qs. */
                long long rQ = ((long long)icof * spDequant[qpRem][r][c] *
                              spA[r][c] << qpPer) >> 6;
                long long sum = F[r][c] + rQ;
                long long qS = spRndShift((sum < 0 ? -sum : sum) *
                                        spQuant[qsRem][r][c],
                                    qBitsSp);
                if (sum < 0)
                    qS = -qS;
                C[r][c] = qS * spDequant[qsRem][r][c] << qsPer;
            }
        }
    }

    spInverse4x4(C, R);

    for (r = 0; r < 4; r++)
        for (c = 0; c < 4; c++)
            out[r * 4 + c] = (u8)spClipByte(spRndShift(R[r][c], SP_DQ_BITS));
}

/* SP synthesis for one chroma component (8x8, 4:2:0).
 * plane     : pointer to the 64 prediction bytes (stride 8)
 * dcLevels  : 4 raw chroma DC (2x2 Hadamard-domain) CAVLC levels in
 *             Hadamard order TL,TR,BL,BR
 * acLevels  : the four residual.level[blockIndex] arrays (16 entries each,
 *             only indices 1..15 hold AC scan levels)
 * Returns HANTRO_NOK if an unexpected internal condition occurs. */
static u32 spProcessChroma(u8 *plane, const i32 dcLevels[4],
    const i32 *acBlocks[4], u32 qpY, i32 chromaQpOffset, u32 qsY,
    u32 flag)
{
    long long P[8][8], PB[8][8], R[4][4];
    long long mp[4], cdc[4];
    int k, r, c, br, bc;
    u32 qpC = h264bsdQpC[CLIP3(0, 51, (i32)qpY + chromaQpOffset)];
    u32 qsC = h264bsdQpC[CLIP3(0, 51, (i32)qsY + chromaQpOffset)];
    int qpRem = (int)(qpC % 6), qpPer = (int)(qpC / 6);
    int qsRem = (int)(qsC % 6), qsPer = (int)(qsC / 6);
    int qBitsAc = SP_Q_BITS + qsPer;
    int qBitsDc = SP_Q_BITS + qsPer + 1;

    for (r = 0; r < 8; r++)
        for (c = 0; c < 8; c++)
            P[r][c] = plane[r * 8 + c];

    /* Forward 4x4 transform of each of the four chroma blocks. */
    for (br = 0; br < 2; br++)
    {
        for (bc = 0; bc < 2; bc++)
        {
            long long blk[4][4];
            int y0 = br * 4, x0 = bc * 4;
            for (r = 0; r < 4; r++)
                for (c = 0; c < 4; c++)
                    blk[r][c] = P[y0 + r][x0 + c];
            spForward4x4(blk);
            for (r = 0; r < 4; r++)
                for (c = 0; c < 4; c++)
                    PB[y0 + r][x0 + c] = blk[r][c];
        }
    }

    /* Forward 2x2 Hadamard of the four prediction block DC coefficients,
     * using the exact JM itrans_sp_cr ordering: a=TL P[0][0], b=BL
     * P[4][0], c=TR P[0][4], d=BR P[4][4]. */
    {
        long long a = PB[0][0], b = PB[4][0];
        long long c = PB[0][4], d = PB[4][4];
        mp[0] = a + b + c + d;
        mp[1] = a - b + c - d;
        mp[2] = a + b - c - d;
        mp[3] = a - b - c + d;
    }

    /* SP synthesis in the chroma DC Hadamard domain with Qs. */
    for (k = 0; k < 4; k++)
    {
        long long synth;
        if (flag)
        {
            long long qP = spRndShift((mp[k] < 0 ? -mp[k] : mp[k]) *
                                    spQuant[qsRem][0][0],
                                qBitsDc);
            if (mp[k] < 0)
                qP = -qP;
            synth = qP + dcLevels[k];
            mp[k] = synth * spDequant[qsRem][0][0] << qsPer;
        }
        else
        {
            long long rQ = ((long long)dcLevels[k] * spDequant[qpRem][0][0] *
                          spA[0][0] << qpPer) >> 5;
            long long sum = mp[k] + rQ;
            long long qS = spRndShift((sum < 0 ? -sum : sum) *
                                    spQuant[qsRem][0][0],
                                qBitsDc);
            if (sum < 0)
                qS = -qS;
            mp[k] = qS * spDequant[qsRem][0][0] << qsPer;
        }
    }

    /* Inverse 2x2 Hadamard (with the reference >>1 normalization) back to
     * the four block DC positions. */
    cdc[0] = (mp[0] + mp[1] + mp[2] + mp[3]) >> 1; /* (y=0,x=0) */
    cdc[1] = (mp[0] + mp[1] - mp[2] - mp[3]) >> 1; /* (y=0,x=4) */
    cdc[2] = (mp[0] - mp[1] + mp[2] - mp[3]) >> 1; /* (y=4,x=0) */
    cdc[3] = (mp[0] - mp[1] - mp[2] + mp[3]) >> 1; /* (y=4,x=4) */

    /* Per-block AC SP synthesis; the DC position is supplied by the
     * Hadamard stage above. */
    for (k = 0; k < 4; k++)
    {
        int y0 = (k >> 1) * 4, x0 = (k & 1) * 4;
        i32 L[4][4] = {{0, 0, 0, 0}, {0, 0, 0, 0},
                       {0, 0, 0, 0}, {0, 0, 0, 0}};
        const i32 *scan = acBlocks[k];
        long long Cblk[4][4];

        if (scan)
        {
            /* AC levels occupy scan positions 1..15; level[b][k] for
             * k=1..15 is the level at full zig-zag scan index k. */
            for (int sk = 1; sk < 16; sk++)
            {
                int idx = spScanToRaster[sk];
                L[idx >> 2][idx & 3] = scan[sk];
            }
        }

        /* DC coefficient of this block comes from the Hadamard stage. */
        Cblk[0][0] = cdc[k];

        for (r = 0; r < 4; r++)
        {
            for (c = 0; c < 4; c++)
            {
                if (r == 0 && c == 0)
                    continue;
                {
                    long long icof = L[r][c];
                    long long synth;
                    if (flag)
                    {
                        long long qP = spRndShift(
                            (PB[y0 + r][x0 + c] < 0 ?
                                 -PB[y0 + r][x0 + c] :
                                 PB[y0 + r][x0 + c]) *
                                spQuant[qsRem][r][c],
                            qBitsAc);
                        if (PB[y0 + r][x0 + c] < 0)
                            qP = -qP;
                        synth = qP + icof;
                        Cblk[r][c] =
                            synth * spDequant[qsRem][r][c] << qsPer;
                    }
                    else
                    {
                        long long rQ = ((long long)icof * spDequant[qpRem][r][c] *
                                      spA[r][c] << qpPer) >> 6;
                        long long sum = PB[y0 + r][x0 + c] + rQ;
                        long long qS = spRndShift(
                            (sum < 0 ? -sum : sum) *
                                spQuant[qsRem][r][c],
                            qBitsAc);
                        if (sum < 0)
                            qS = -qS;
                        Cblk[r][c] =
                            qS * spDequant[qsRem][r][c] << qsPer;
                    }
                }
            }
        }

        spInverse4x4(Cblk, R);
        for (r = 0; r < 4; r++)
        {
            for (c = 0; c < 4; c++)
            {
                u8 v = (u8)spClipByte(
                    spRndShift(R[r][c], SP_DQ_BITS));
                plane[(y0 + r) * 8 + (x0 + c)] = v;
            }
        }
    }

    return HANTRO_OK;
}

/*------------------------------------------------------------------------------
    5. Public entry point
------------------------------------------------------------------------------*/

u32 h264bsdSpReconstructInterMb(mbStorage_t *pMb,
    macroblockLayer_t *pMbLayer, u32 qpY, u32 qsY, u32 spFlag,
    u8 *predData)
{
    int b;
    int isSkip = (pMb->mbType == P_Skip);

    ASSERT(pMb);
    ASSERT(pMbLayer);
    ASSERT(predData);
    ASSERT(qsY <= 51);

    /* Luma: 16 4x4 blocks in residual block order. A skipped MB has no
     * parsed residual (the persistent mbLayer may hold stale levels from
     * the previous MB), so all levels are taken as zero. */
    for (b = 0; b < 16; b++)
    {
        u8 predBlk[16];
        u8 outBlk[16];
        int ox = spBlockX[b], oy = spBlockY[b];
        int r, c;
        const i32 *lev = isSkip ? NULL : pMbLayer->residual.level[b];

        for (r = 0; r < 4; r++)
            for (c = 0; c < 4; c++)
                predBlk[r * 4 + c] = predData[(oy + r) * 16 + (ox + c)];

        spProcessBlock(predBlk, lev, qpY, qsY, spFlag, outBlk);

        for (r = 0; r < 4; r++)
            for (c = 0; c < 4; c++)
                predData[(oy + r) * 16 + (ox + c)] = outBlk[r * 4 + c];
    }

    /* Chroma Cb (plane at offset 256, residual blocks 16..19 and DC at
     * level[25][0..3]) and Cr (offset 320, blocks 20..23, DC [4..7]). */
    {
        const i32 *cbAc[4] = {
            pMbLayer->residual.level[16],
            pMbLayer->residual.level[17],
            pMbLayer->residual.level[18],
            pMbLayer->residual.level[19]
        };
        const i32 *crAc[4] = {
            pMbLayer->residual.level[20],
            pMbLayer->residual.level[21],
            pMbLayer->residual.level[22],
            pMbLayer->residual.level[23]
        };
        const i32 zeroDc[4] = {0, 0, 0, 0};
        const i32 *zeroAc[4] = {NULL, NULL, NULL, NULL};
        const i32 *cbDc = isSkip ? zeroDc : &pMbLayer->residual.level[25][0];
        const i32 *crDc = isSkip ? zeroDc : &pMbLayer->residual.level[25][4];

        if (spProcessChroma(predData + 256, cbDc,
                isSkip ? zeroAc : cbAc,
                qpY, pMb->chromaQpIndexOffset, qsY, spFlag) != HANTRO_OK)
            return HANTRO_NOK;

        if (spProcessChroma(predData + 320, crDc,
                isSkip ? zeroAc : crAc,
                qpY, pMb->chromaQpIndexOffset, qsY, spFlag) != HANTRO_OK)
            return HANTRO_NOK;
    }

    return HANTRO_OK;
}

/*lint +e701 +e702 */
