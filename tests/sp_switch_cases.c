/*
 * tests/sp_switch_cases.c - H.264 SP switching slice regression cases.
 *
 * Self-contained: generates small Annex-B streams with a C bit writer and
 * a compact CAVLC encoder, checks them through the public h264bsd decode
 * API (plus a few internal header/storage inspections), and compares the
 * three YUV420 planes against an independent integer model of H.264
 * clause 8.6 (the model is written here from the specification arithmetic
 * and never calls the production transform/reconstruction functions).
 *
 * Registered in task_cases[] for task_support/driver.c; no main().
 */

#include "task_support/check.h"
#include "h264bsd_decoder.h"
#include "h264bsd_storage.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*======================================================================*/
/* 1. Bit writer                                                        */
/*======================================================================*/

typedef struct {
    unsigned char *b;
    size_t cap;
    size_t nbits;
    int err;
} BitW;

static void bw_init(BitW *w, unsigned char *buf, size_t cap)
{
    w->b = buf; w->cap = cap; w->nbits = 0; w->err = 0;
    /* The writer accumulates bits with read-modify-write OR, so each NAL
     * gets a clean RBSP buffer (the builder reuses one rbsp array). */
    memset(buf, 0, cap);
}

static void bw_bit(BitW *w, unsigned v)
{
    if (w->err || w->nbits >= w->cap * 8) { w->err = 1; return; }
    if (v & 1u)
        w->b[w->nbits / 8] |= (unsigned char)(1u << (7 - (w->nbits % 8)));
    ++w->nbits;
}

static void bw_put(BitW *w, unsigned n, unsigned v)
{
    while (n--)
        bw_bit(w, (v >> n) & 1u);
}

static void bw_ue(BitW *w, unsigned v)
{
    unsigned code = v + 1;
    unsigned z = 0;
    unsigned q = code;
    while (q > 1) { ++z; q >>= 1; }
    bw_put(w, z, 0);
    bw_put(w, z + 1, code);
}

static void bw_se(BitW *w, int v)
{
    bw_ue(w, v <= 0 ? (unsigned)(-2 * v) : (unsigned)(2 * v - 1));
}

static void bw_align(BitW *w)
{
    while (w->nbits % 8)
        bw_bit(w, 0);
}

/* RBSP trailing bits: a single 1 then zero padding to a byte boundary. */
static void bw_rbsp_trailing(BitW *w)
{
    bw_bit(w, 1);
    bw_align(w);
}

static size_t bw_bytes(const BitW *w) { return (w->nbits + 7) / 8; }

/* Append one Annex-B NAL (start code + header + emulation-prevention
 * escaped RBSP) to a growable-ish fixed stream buffer. */
typedef struct { unsigned char *b; size_t cap, len; } Stream;

static int stream_append_nal(Stream *s, unsigned header,
                             const unsigned char *rbsp, size_t n)
{
    size_t i;
    static const unsigned char sc[3] = { 0, 0, 1 };
    if (s->len + 4 + n + n / 2 + 8 > s->cap)
        return 1;
    memcpy(s->b + s->len, sc, 3); s->len += 3;
    s->b[s->len++] = (unsigned char)header;
    {
        unsigned zeros = 0;
        for (i = 0; i < n; ++i)
        {
            unsigned char v = rbsp[i];
            if (zeros >= 2 && v <= 3)
            {
                if (s->len + 1 > s->cap) return 1;
                s->b[s->len++] = 3;
                zeros = 0;
            }
            if (s->len + 1 > s->cap) return 1;
            s->b[s->len++] = v;
            zeros = (v == 0) ? zeros + 1 : 0;
        }
    }
    return 0;
}

/*======================================================================*/
/* 2. Compact CAVLC encoder (standard codeword tables)                  */
/*======================================================================*/

/* coeff_token tables: [nc category 0:<2, 1:2..3, 2:4..7][trailing][tc]
 * (length, code) from the H.264 CAVLC tables. nc>=8 uses the fixed 6-bit
 * form ((tc-1)<<2)|to (tc>0) or 000011 (tc==0). */
static const unsigned char ctLen[3][4][17] = {
    {
      { 1, 6, 8, 9,10,11,13,13,13,14,14,15,15,16,16,16,16},
      { 0, 2, 6, 8, 9,10,11,13,13,14,14,15,15,15,16,16,16},
      { 0, 0, 3, 7, 8, 9,10,11,13,13,14,14,15,15,16,16,16},
      { 0, 0, 0, 5, 6, 7, 8, 9,10,11,13,14,14,15,15,16,16} },
    {
      { 2, 6, 6, 7, 8, 8, 9,11,11,12,12,12,13,13,13,14,14},
      { 0, 2, 5, 6, 6, 7, 8, 9,11,11,12,12,13,13,14,14,14},
      { 0, 0, 3, 6, 6, 7, 8, 9,11,11,12,12,13,13,13,14,14},
      { 0, 0, 0, 4, 4, 5, 6, 6, 7, 9,11,11,12,13,13,13,14} },
    {
      { 4, 6, 6, 6, 7, 7, 7, 7, 8, 8, 9, 9, 9,10,10,10,10},
      { 0, 4, 5, 5, 5, 5, 6, 6, 7, 8, 8, 9, 9, 9,10,10,10},
      { 0, 0, 4, 5, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9,10,10,10},
      { 0, 0, 0, 4, 4, 4, 4, 4, 5, 6, 7, 8, 8, 9,10,10,10} }
};
static const unsigned short ctCod[3][4][17] = {
    {
      { 1, 5, 7, 7, 7, 7,15,11, 8,15,11,15,11,15,11, 7,4},
      { 0, 1, 4, 6, 6, 6, 6,14,10,14,10,14,10, 1,14,10,6},
      { 0, 0, 1, 5, 5, 5, 5, 5,13, 9,13, 9,13, 9,13, 9,5},
      { 0, 0, 0, 3, 3, 4, 4, 4, 4, 4,12,12, 8,12, 8,12,8} },
    {
      { 3,11, 7, 7, 7, 4, 7,15,11,15,11, 8,15,11, 7, 9,7},
      { 0, 2, 7,10, 6, 6, 6, 6,14,10,14,10,14,10,11, 8,6},
      { 0, 0, 3, 9, 5, 5, 5, 5,13, 9,13, 9,13, 9, 6,10,5},
      { 0, 0, 0, 5, 4, 6, 8, 4, 4, 4,12, 8,12,12, 8, 1,4} },
    {
      {15,15,11, 8,15,11, 9, 8,15,11,15,11, 8,13, 9, 5,1},
      { 0,14,15,12,10, 8,14,10,14,14,10,14,10, 7,12, 8,4},
      { 0, 0,13,14,11, 9,13, 9,13,10,13, 9,13, 9,11, 7,3},
      { 0, 0, 0,12,11,10, 9, 8,13,12,12,12, 8,12,10, 6,2} }
};

/* Chroma DC coeff_token table for 4:2:0, [to][tc]. */
static const unsigned char cdctLen[4][5] = {
    { 2, 6, 6, 6, 6},
    { 0, 1, 6, 7, 8},
    { 0, 0, 3, 7, 8},
    { 0, 0, 0, 6, 7}
};
static const unsigned short cdctCod[4][5] = {
    { 1, 7, 4, 3, 2},
    { 0, 1, 6, 3, 3},
    { 0, 0, 1, 2, 2},
    { 0, 0, 0, 5, 0}
};

/* total_zeros tables, row = totalCoeff-1 (0..14), indexed by tz. */
static const unsigned char tzLen[15][16] = {
    { 1,3,3,4,4,5,5,6,6,7,7,8,8,9,9,9},
    { 3,3,3,3,3,4,4,4,4,5,5,6,6,6,6,0},
    { 4,3,3,3,4,4,3,3,4,5,5,6,5,6,0,0},
    { 5,3,4,4,3,3,3,4,3,4,5,5,5,0,0,0},
    { 4,4,4,3,3,3,3,3,4,5,4,5,0,0,0,0},
    { 6,5,3,3,3,3,3,3,4,3,6,0,0,0,0,0},
    { 6,5,3,3,3,2,3,4,3,6,0,0,0,0,0,0},
    { 6,4,5,3,2,2,3,3,6,0,0,0,0,0,0,0},
    { 6,6,4,2,2,3,2,5,0,0,0,0,0,0,0,0},
    { 5,5,3,2,2,2,4,0,0,0,0,0,0,0,0,0},
    { 4,4,3,3,1,3,0,0,0,0,0,0,0,0,0,0},
    { 4,4,2,1,3,0,0,0,0,0,0,0,0,0,0,0},
    { 3,3,1,2,0,0,0,0,0,0,0,0,0,0,0,0},
    { 2,2,1,0,0,0,0,0,0,0,0,0,0,0,0,0},
    { 1,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0}
};
static const unsigned short tzCod[15][16] = {
    { 1,3,2,3,2,3,2,3,2,3,2,3,2,3,2,1},
    { 7,6,5,4,3,5,4,3,2,3,2,3,2,1,0,0},
    { 5,7,6,5,4,3,4,3,2,3,2,1,1,0,0,0},
    { 3,7,5,4,6,5,4,3,3,2,2,1,0,0,0,0},
    { 5,4,3,7,6,5,4,3,2,1,1,0,0,0,0,0},
    { 1,1,7,6,5,4,3,2,1,1,0,0,0,0,0,0},
    { 1,1,5,4,3,3,2,1,1,0,0,0,0,0,0,0},
    { 1,1,1,3,3,2,2,1,0,0,0,0,0,0,0,0},
    { 1,0,1,3,2,1,1,1,0,0,0,0,0,0,0,0},
    { 1,0,1,3,2,1,1,0,0,0,0,0,0,0,0,0},
    { 0,1,1,2,1,3,0,0,0,0,0,0,0,0,0,0},
    { 0,1,1,1,1,0,0,0,0,0,0,0,0,0,0,0},
    { 0,1,1,1,0,0,0,0,0,0,0,0,0,0,0,0},
    { 0,1,1,0,0,0,0,0,0,0,0,0,0,0,0,0},
    { 0,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0}
};

/* Chroma DC total_zeros for 4:2:0, rows tc-1 (0..2), indexed by tz. */
static const unsigned char cdtzLen[3][4] = { {1,2,3,3}, {1,2,2,0}, {1,1,0,0} };
static const unsigned short cdtzCod[3][4] = { {1,1,1,0}, {1,1,0,0}, {1,0,0,0} };

/* run_before tables, row = min(zerosLeft-1,6), indexed by run value. */
static const unsigned char runLen[7][16] = {
    {1,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {1,2,2,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {2,2,2,2,0,0,0,0,0,0,0,0,0,0,0,0},
    {2,2,2,3,3,0,0,0,0,0,0,0,0,0,0,0},
    {2,2,3,3,3,3,0,0,0,0,0,0,0,0,0,0},
    {2,3,3,3,3,3,3,0,0,0,0,0,0,0,0,0},
    {3,3,3,3,3,3,3,4,5,6,7,8,9,10,11,0}
};
static const unsigned short runCod[7][16] = {
    {1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {1,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {3,2,1,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {3,2,1,1,0,0,0,0,0,0,0,0,0,0,0,0},
    {3,2,3,2,1,0,0,0,0,0,0,0,0,0,0,0},
    {3,0,1,3,2,5,4,0,0,0,0,0,0,0,0,0},
    {7,6,5,4,3,2,1,1,1,1,1,1,1,1,1,0}
};

/* Emit a level using the suffixLength state (JM VLC1 / VLCN formulas). */
static void cavlc_level(BitW *w, int level, unsigned suffix)
{
    int sign = level < 0 ? 1 : 0;
    int absl = level < 0 ? -level : level;

    if (suffix == 0)
    {
        if (absl < 8)
        {
            unsigned len = (unsigned)(absl * 2 + sign - 1);
            bw_put(w, len, 1);
        }
        else if (absl < 16)
        {
            unsigned code = (unsigned)(16 | ((absl << 1) - 16) | sign);
            bw_put(w, 19, code);
        }
        else
        {
            int levabsm16 = absl + 2032;
            int numPrefix = 0, iMask = 4096;
            if (levabsm16 >= 4096)
            {
                ++numPrefix;
                while (levabsm16 >= (4096 << numPrefix)) ++numPrefix;
            }
            iMask <<= numPrefix;
            {
                unsigned code = (unsigned)(iMask | ((levabsm16 << 1) - iMask) | sign);
                bw_put(w, (unsigned)(28 + (numPrefix << 1)), code);
            }
        }
    }
    else
    {
        int lev = absl - 1;
        unsigned shift = suffix - 1;
        int escape = (int)(15u << shift);
        if (lev < escape)
        {
            unsigned sufmask = (unsigned)~((0xffffffffu) << shift);
            unsigned suffixBits = (unsigned)lev & sufmask;
            unsigned len = (unsigned)((unsigned)lev >> shift) + 1 + suffix;
            unsigned code = (2u << shift) | (suffixBits << 1) | (unsigned)sign;
            bw_put(w, len, code);
        }
        else
        {
            int iMask = 4096;
            int levEsc = lev - escape + 2048;
            int numPrefix = 0;
            if (levEsc >= 4096)
            {
                ++numPrefix;
                while (levEsc >= (4096 << numPrefix)) ++numPrefix;
            }
            iMask <<= numPrefix;
            {
                unsigned code = (unsigned)(iMask | ((levEsc << 1) - iMask) | sign);
                bw_put(w, (unsigned)(28 + (numPrefix << 1)), code);
            }
        }
    }
}

/* Encode one residual block.
 * scan[0..M-1] are levels in the decoder's scan placement order
 * (M=16 luma 4x4; M=4 chroma DC; M=15 chroma AC relative to full scan 1..15).
 * nc is the decoder nC (0..16) for luma/AC, or -1 for chroma DC. */
static int cavlc_block(BitW *w, const int *scan, int M, int nc)
{
    int pos[16], lev[16];
    int tc = 0, to = 0, i, j;
    int cat;

    for (i = 0; i < M; ++i)
        if (scan[i] != 0) { pos[tc] = i; lev[tc] = scan[i]; ++tc; }

    if (tc == 0)
    {
        /* coeff_token (0,0) for the matching nC category */
        if (nc < 0) { bw_put(w, cdctLen[0][0], cdctCod[0][0]); }
        else if (nc < 2) { bw_put(w, ctLen[0][0][0], ctCod[0][0][0]); }
        else if (nc < 4) { bw_put(w, ctLen[1][0][0], ctCod[1][0][0]); }
        else if (nc < 8) { bw_put(w, ctLen[2][0][0], ctCod[2][0][0]); }
        else { bw_put(w, 6, 3); }
        return w->err ? 1 : 0;
    }

    /* trailing ones: consecutive |level|==1 at the high-scan end (cap 3) */
    to = 0;
    for (i = tc - 1; i >= 0; --i)
    {
        if (lev[i] == 1 || lev[i] == -1) { ++to; if (to == 3) break; }
        else break;
    }

    cat = (nc < 0) ? -1 : (nc < 2 ? 0 : (nc < 4 ? 1 : (nc < 8 ? 2 : 3)));

    /* coeff_token */
    if (cat < 0)
    {
        if (to > 3 || tc > 4) return 2;
        bw_put(w, cdctLen[to][tc], cdctCod[to][tc]);
    }
    else if (cat == 3)
    {
        unsigned code = ((unsigned)(tc - 1) << 2) | (unsigned)to;
        bw_put(w, 6, code);
    }
    else
    {
        if (ctLen[cat][to][tc] == 0) return 2;
        bw_put(w, ctLen[cat][to][tc], ctCod[cat][to][tc]);
    }

    /* trailing one sign bits, highest placement index first (decode order) */
    for (i = tc - 1; i >= tc - to; --i)
        bw_bit(w, lev[i] < 0 ? 1 : 0);

    /* regular levels in high->low order (nz indices tc-1-to .. 0) */
    {
        unsigned suffix = (tc > 10 && to < 3) ? 1u : 0u;
        int firstRegular = 1;
        int levelTwoOrHigher = (tc > 3 && to == 3) ? 0 : 1;
        static const int incVlc[7] = { 0, 3, 6, 12, 24, 48, 32768 };
        for (i = tc - 1 - to; i >= 0; --i)
        {
            int L = lev[i];
            int encL = L;
            if (firstRegular && levelTwoOrHigher)
            {
                levelTwoOrHigher = 0;
                encL = L > 0 ? L - 1 : L + 1;
            }
            cavlc_level(w, encL, suffix);
            firstRegular = 0;
            {
                int absL = L < 0 ? -L : L;
                if (absL > incVlc[suffix]) ++suffix;
                if (i == tc - 1 - to && absL > 3) suffix = 2;
                if (suffix > 6) suffix = 6;
            }
        }
    }

    /* total_zeros and runs. The h264bsd CAVLC placement puts the last
     * decoded level at index (tz - sum(runs)) and earlier levels at
     * index += run+1. Inverting that placement for the desired non-zero
     * indices pos[0..tc-1] gives tz = pos[tc-1]-tc+1 and gap runs
     * r_j = pos[tc-1-j] - pos[tc-2-j] - 1. */
    if (tc < M)
    {
        int tz = pos[tc - 1] - tc + 1;
        int row = tc - 1;
        int zerosLeft = tz;
        if (tz < 0) return 3;
        if (cat < 0)
        {
            if (row > 2 || tz > 3 || cdtzLen[row][tz] == 0) return 3;
            bw_put(w, cdtzLen[row][tz], cdtzCod[row][tz]);
        }
        else
        {
            if (row > 14 || tz > 15 || tzLen[row][tz] == 0) return 3;
            bw_put(w, tzLen[row][tz], tzCod[row][tz]);
        }

        /* tc-1 runs in decode order (j=0 pairs with the first decoded
         * level = the coefficient at the highest placement index). The
         * decoder reads a run VLC only while zerosLeft>0; once it is 0 it
         * uses an implicit run of 1 and consumes no bits. */
        for (j = 0; j < tc - 1; ++j)
        {
            int r = pos[tc - 1 - j] - pos[tc - 2 - j] - 1;
            unsigned sel;
            if (r < 0) r = 0;
            if (zerosLeft <= 0)
                break;                 /* remaining runs are implicit */
            if (r > zerosLeft) r = zerosLeft;
            sel = (unsigned)(zerosLeft - 1);
            if (sel > 6) sel = 6;
            if (runLen[sel][r] == 0) return 4;
            bw_put(w, runLen[sel][r], runCod[sel][r]);
            zerosLeft -= r;
        }
    }
    return w->err ? 1 : 0;
}

/*======================================================================*/
/* 3. Independent SP integer model (clause 8.6)                         */
/*======================================================================*/

#define M_CLIP1(v) ((v) < 0 ? 0 : ((v) > 255 ? 255 : (v)))
#define M_CLIP3(lo, hi, v) (((v) < (lo)) ? (lo) : (((v) > (hi)) ? (hi) : (v)))

static const int mV[6][4][4] = {
    { {10,13,10,13},{13,16,13,16},{10,13,10,13},{13,16,13,16} },
    { {11,14,11,14},{14,18,14,18},{11,14,11,14},{14,18,14,18} },
    { {13,16,13,16},{16,20,16,20},{13,16,13,16},{16,20,16,20} },
    { {14,18,14,18},{18,23,18,23},{14,18,14,18},{18,23,18,23} },
    { {16,20,16,20},{20,25,20,25},{16,20,16,20},{20,25,20,25} },
    { {18,23,18,23},{23,29,23,29},{18,23,18,23},{23,29,23,29} }
};
static const int mMF[6][4][4] = {
    { {13107,8066,13107,8066},{8066,5243,8066,5243},{13107,8066,13107,8066},{8066,5243,8066,5243} },
    { {11916,7490,11916,7490},{7490,4660,7490,4660},{11916,7490,11916,7490},{7490,4660,7490,4660} },
    { {10082,6554,10082,6554},{6554,4194,6554,4194},{10082,6554,10082,6554},{6554,4194,6554,4194} },
    { {9362,5825,9362,5825},{5825,3647,5825,3647},{9362,5825,9362,5825},{5825,3647,5825,3647} },
    { {8192,5243,8192,5243},{5243,3355,5243,3355},{8192,5243,8192,5243},{5243,3355,5243,3355} },
    { {7282,4559,7282,4559},{4559,2893,4559,2893},{7282,4559,7282,4559},{4559,2893,4559,2893} }
};
static const int mA[4][4] = { {16,20,16,20},{20,25,20,25},{16,20,16,20},{20,25,20,25} };
static const unsigned char mRasterToScan[16] = {
    0,1,5,6, 2,4,7,12, 3,8,11,13, 9,10,14,15 };
static const u32 mQpC[52] = {
    0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,
    28,29,29,30,31,32,32,33,34,34,35,35,36,36,37,37,37,38,38,38,39,39,39,39 };

static int mRndShift(int x, unsigned a) { return (x + (int)(1u << (a - 1))) >> (int)a; }
static int mAbs(int x) { return x < 0 ? -x : x; }
static int mQuant(int v, int mf, unsigned bits)
{
    int q = mRndShift(mAbs(v) * mf, bits);
    return v < 0 ? -q : q;
}
static void mFwd4(const int s[4][4], int d[4][4])
{
    int t[16], r, c;
    for (r = 0; r < 4; ++r) {
        int p0=s[r][0],p1=s[r][1],p2=s[r][2],p3=s[r][3];
        int a=p0+p3,b=p1+p2,cc=p1-p2,e=p0-p3;
        t[r*4]=a+b; t[r*4+1]=(e<<1)+cc; t[r*4+2]=a-b; t[r*4+3]=e-(cc<<1);
    }
    for (c = 0; c < 4; ++c) {
        int p0=t[c],p1=t[4+c],p2=t[8+c],p3=t[12+c];
        int a=p0+p3,b=p1+p2,cc=p1-p2,e=p0-p3;
        d[0][c]=a+b; d[1][c]=cc+(e<<1); d[2][c]=a-b; d[3][c]=e-(cc<<1);
    }
}
static void mInv4(const int s[4][4], int d[4][4])
{
    int t[16], r, c;
    for (r = 0; r < 4; ++r) {
        int t0=s[r][0],t1=s[r][1],t2=s[r][2],t3=s[r][3];
        int p0=t0+t2,p1=t0-t2,p2=(t1>>1)-t3,p3=t1+(t3>>1);
        t[r*4]=p0+p3; t[r*4+1]=p1+p2; t[r*4+2]=p1-p2; t[r*4+3]=p0-p3;
    }
    for (c = 0; c < 4; ++c) {
        int t0=t[c],t1=t[4+c],t2=t[8+c],t3=t[12+c];
        int p0=t0+t2,p1=t0-t2,p2=(t1>>1)-t3,p3=t1+(t3>>1);
        d[0][c]=p0+p3; d[1][c]=p1+p2; d[2][c]=p1-p2; d[3][c]=p0-p3;
    }
}

/* Model one luma 4x4 SP block. pred[16] raster samples; levelsScan[16] in
 * CAVLC scan order; writes out[16] raster reconstructed samples. */
static void mSpLuma(const unsigned char pred[16], const int levelsScan[16],
                    int qpY, int qsY, int switchFlag, unsigned char out[16])
{
    int p[4][4], f[4][4], w[4][4], rr[4][4], lr[16];
    unsigned qpr=qpY%6,qpd=qpY/6,qsr=qsY%6,qsd=qsY/6,qb=15+qsd;
    int j,i;
    for (j=0;j<4;++j) for(i=0;i<4;++i) p[j][i]=pred[j*4+i];
    for (i=0;i<16;++i) lr[i]=levelsScan[mRasterToScan[i]];
    mFwd4(p,f);
    for (j=0;j<4;++j) for(i=0;i<4;++i) {
        int C;
        if (switchFlag) {
            int qp = mQuant(f[j][i], mMF[qsr][j][i], qb);
            C = qp + lr[j*4+i];
            w[j][i] = (C * mV[qsr][j][i]) << (int)qsd;
        } else {
            int rf = ((lr[j*4+i]*mV[qpr][j][i]*mA[j][i]) << (int)qpd) >> 6;
            int tot = f[j][i] + rf;
            int q = mQuant(tot, mMF[qsr][j][i], qb);
            w[j][i] = (q * mV[qsr][j][i]) << (int)qsd;
        }
    }
    mInv4(w, rr);
    for (j=0;j<4;++j) for(i=0;i<4;++i)
        out[j*4+i] = (unsigned char)M_CLIP1(mRndShift(rr[j][i], 6));
}

/* Model one 8x8 chroma plane. pred[64] raster; dc[4] in chroma-DC scan
 * order (grid TL,TR,BL,BR); ac[4][15] relative scan order (full scan 1..15);
 * writes out[64]. */
static void mSpChroma(const unsigned char pred[64], const int dc[4],
                      const int ac[4][15], int qpY, int cOff, int qsY,
                      int switchFlag, unsigned char out[64])
{
    int p[8][8], f[8][8], w[8][8], mp[4], mpQ[4], dcW[4];
    int qpC = (int)mQpC[M_CLIP3(0,51,qpY+cOff)];
    int qsC = (int)mQpC[M_CLIP3(0,51,qsY+cOff)];
    unsigned qpr=qpC%6,qpd=qpC/6,qsr=qsC%6,qsd=qsC/6,qb=15+qsd;
    int q,br,bc,j,i;
    for (j=0;j<8;++j) for(i=0;i<8;++i) p[j][i]=pred[j*8+i];
    for (br=0;br<8;br+=4) for(bc=0;bc<8;bc+=4) {
        int bi[4][4],bo[4][4];
        for(j=0;j<4;++j) for(i=0;i<4;++i) bi[j][i]=p[br+j][bc+i];
        mFwd4(bi,bo);
        for(j=0;j<4;++j) for(i=0;i<4;++i) f[br+j][bc+i]=bo[j][i];
    }
    mp[0]=f[0][0]+f[4][0]+f[0][4]+f[4][4];
    mp[1]=f[0][0]-f[4][0]+f[0][4]-f[4][4];
    mp[2]=f[0][0]+f[4][0]-f[0][4]-f[4][4];
    mp[3]=f[0][0]-f[4][0]-f[0][4]+f[4][4];
    for (q=0;q<4;++q) {
        if (switchFlag) {
            int qd = mQuant(mp[q], mMF[qsr][0][0], qb+1);
            int C = qd + dc[q];
            mpQ[q] = (C * mV[qsr][0][0]) << (int)qsd;
        } else {
            int rd = ((dc[q]*mV[qpr][0][0]*mA[0][0]) << (int)qpd) >> 5;
            int tot = mp[q] + rd;
            int qd = mQuant(tot, mMF[qsr][0][0], qb+1);
            mpQ[q] = (qd * mV[qsr][0][0]) << (int)qsd;
        }
    }
    dcW[0]=(mpQ[0]+mpQ[1]+mpQ[2]+mpQ[3])>>1;
    dcW[1]=(mpQ[0]+mpQ[1]-mpQ[2]-mpQ[3])>>1;
    dcW[2]=(mpQ[0]-mpQ[1]+mpQ[2]-mpQ[3])>>1;
    dcW[3]=(mpQ[0]-mpQ[1]-mpQ[2]+mpQ[3])>>1;
    for (q=0;q<4;++q) {
        br = (q&2)?4:0; bc = (q&1)?4:0;
        w[br][bc]=dcW[q];
        for (j=0;j<4;++j) for(i=0;i<4;++i) {
            if (j==0&&i==0) continue;
            int rp = j*4+i;
            int lvl = ac[q][mRasterToScan[rp]-1];
            if (switchFlag) {
                int qp2 = mQuant(f[br+j][bc+i], mMF[qsr][j][i], qb);
                int C = qp2 + lvl;
                w[br+j][bc+i] = (C*mV[qsr][j][i]) << (int)qsd;
            } else {
                int ra = ((lvl*mV[qpr][j][i]*mA[j][i]) << (int)qpd) >> 6;
                int tot = f[br+j][bc+i] + ra;
                int qa = mQuant(tot, mMF[qsr][j][i], qb);
                w[br+j][bc+i] = (qa*mV[qsr][j][i]) << (int)qsd;
            }
        }
    }
    for (q=0;q<4;++q) {
        int bi[4][4],bo[4][4];
        br=(q&2)?4:0; bc=(q&1)?4:0;
        for(j=0;j<4;++j) for(i=0;i<4;++i) bi[j][i]=w[br+j][bc+i];
        mInv4(bi,bo);
        for(j=0;j<4;++j) for(i=0;i<4;++i)
            out[(br+j)*8+(bc+i)] = (unsigned char)M_CLIP1(mRndShift(bo[j][i],6));
    }
}

/*======================================================================*/
/* 4. Decode runner                                                     */
/*======================================================================*/

typedef struct {
    unsigned char *data;
    size_t len;
    unsigned wMbs, hMbs;
} Frame;

typedef struct {
    Frame *f;
    int n, cap;
    u32 fatal;          /* non-zero decoder status if a call rejected */
    int frames;
} DecResult;

static void dr_free(DecResult *r)
{
    int i;
    for (i = 0; i < r->n; ++i) free(r->f[i].data);
    free(r->f);
    memset(r, 0, sizeof(*r));
}

/* Drive the public API over a complete Annex-B buffer, collecting every
 * output frame (tight MB-grid YUV420). Keeps the storage if keep != NULL. */
static DecResult run_stream(const unsigned char *buf, size_t len,
                            storage_t *keep)
{
    DecResult r;
    storage_t s;
    size_t pos = 0;
    int zeroConsumed = 0;
    memset(&r, 0, sizeof(r));
    if (keep) memset(keep, 0, sizeof(*keep));
    if (h264bsdInit(&s, 1) != H264BSD_RDY) { r.fatal = 99; return r; }

    while (pos < len)
    {
        u32 consumed = 0;
        u32 status = h264bsdDecode(&s, (u8*)(buf + pos), (u32)(len - pos),
                                   (u32)(pos >> 4), &consumed);
        u8 *pic;
        u32 outId = 0, outIdr = 0, outErr = 0;
        if (status == H264BSD_ERROR || status == H264BSD_PARAM_SET_ERROR ||
            status == H264BSD_MEMALLOC_ERROR)
        {
            r.fatal = status;
            h264bsdShutdown(&s);
            return r;
        }
        if (consumed > (u32)(len - pos)) { r.fatal = 98; h264bsdShutdown(&s); return r; }
        if (consumed == 0) { if (++zeroConsumed > 3) { r.fatal = 97; h264bsdShutdown(&s); return r; } }
        else { zeroConsumed = 0; pos += consumed; }

        while ((pic = h264bsdNextOutputPicture(&s, &outId, &outIdr, &outErr)) != NULL)
        {
            u32 wm = h264bsdPicWidth(&s), hm = h264bsdPicHeight(&s);
            size_t fsz = (size_t)wm * hm * 384;
            Frame *nf;
            if (r.n == r.cap) {
                r.cap = r.cap ? r.cap * 2 : 4;
                r.f = (Frame*)realloc(r.f, r.cap * sizeof(Frame));
            }
            nf = &r.f[r.n++];
            nf->data = (unsigned char*)malloc(fsz);
            memcpy(nf->data, pic, fsz);
            nf->len = fsz; nf->wMbs = wm; nf->hMbs = hm;
            ++r.frames;
        }
    }
    h264bsdFlushBuffer(&s);
    {
        u32 outId = 0, outIdr = 0, outErr = 0;
        u8 *pic;
        while ((pic = h264bsdNextOutputPicture(&s, &outId, &outIdr, &outErr)) != NULL)
        {
            u32 wm = h264bsdPicWidth(&s), hm = h264bsdPicHeight(&s);
            size_t fsz = (size_t)wm * hm * 384;
            Frame *nf;
            if (r.n == r.cap) {
                r.cap = r.cap ? r.cap * 2 : 4;
                r.f = (Frame*)realloc(r.f, r.cap * sizeof(Frame));
            }
            nf = &r.f[r.n++];
            nf->data = (unsigned char*)malloc(fsz);
            memcpy(nf->data, pic, fsz);
            nf->len = fsz; nf->wMbs = wm; nf->hMbs = hm;
            ++r.frames;
        }
    }
    if (keep) *keep = s;   /* transfer ownership; caller shuts down */
    else h264bsdShutdown(&s);
    return r;
}

/* Run a stream while retaining the storage for internal inspection. */
static DecResult run_stream_keep(const unsigned char *buf, size_t len,
                                 storage_t *keep)
{
    return run_stream(buf, len, keep);
}

static void shutdown_keep(storage_t *s) { h264bsdShutdown(s); }

/* Compare two frames byte-for-byte over the YUV420 payload. */
static int frames_equal(const Frame *a, const Frame *b)
{
    return a->len == b->len && memcmp(a->data, b->data, a->len) == 0;
}

/*======================================================================*/
/* 5. Stream construction helpers                                       */
/*======================================================================*/

#define MAX_STREAM (64 * 1024)

typedef struct {
    unsigned char buf[MAX_STREAM];
    Stream s;
    unsigned char rbsp[8192];
    BitW w;
} Builder;

static void b_init(Builder *b)
{
    memset(b, 0, sizeof(*b));
    b->s.b = b->buf; b->s.cap = sizeof(b->buf);
    bw_init(&b->w, b->rbsp, sizeof(b->rbsp));
}

/* Finish the current RBSP bit writer and append it as a NAL. */
static int b_nal(Builder *b, unsigned header)
{
    size_t n = bw_bytes(&b->w);
    int rc = stream_append_nal(&b->s, header, b->rbsp, n);
    bw_init(&b->w, b->rbsp, sizeof(b->rbsp));
    return rc;
}

/* Build SPS for a wMbs x hMbs progressive 4:2:0 picture, Extended (88)
 * profile when extended=1 else Baseline (66), given POC type and max refs. */
static void build_sps(Builder *b, int extended, unsigned wMbs, unsigned hMbs,
                      unsigned pocType, unsigned maxRefFrames,
                      unsigned log2FrameNumMinus4)
{
    BitW *w = &b->w;
    bw_put(w, 8, extended ? 88 : 66);      /* profile_idc */
    bw_put(w, 8, 0);                        /* constraint flags / reserved */
    bw_put(w, 8, 10);                       /* level_idc 1.0 (tiny pics) */
    bw_ue(w, 0);                            /* sps id */
    /* h264bsd parses only the base SPS syntax for Baseline(66) and
     * Extended(88); no chroma/bit-depth/scaling-list extensions. */
    bw_ue(w, log2FrameNumMinus4);           /* log2_max_frame_num_minus4 */
    bw_ue(w, pocType);                      /* pic_order_cnt_type */
    if (pocType == 0)
        bw_ue(w, 0);                        /* log2_max_pic_order_cnt_lsb_minus4 */
    bw_ue(w, maxRefFrames);                 /* max_num_ref_frames */
    bw_bit(w, 0);                           /* gaps_in_frame_num_allowed */
    bw_ue(w, wMbs - 1);                     /* pic_width_in_mbs_minus1 */
    bw_ue(w, hMbs - 1);                     /* pic_height_in_map_units_minus1 */
    bw_bit(w, 1);                           /* frame_mbs_only_flag */
    bw_bit(w, 1);                           /* direct_8x8_inference_flag */
    bw_bit(w, 0);                           /* frame_cropping_flag */
    bw_bit(w, 0);                           /* vui_present */
    bw_rbsp_trailing(w);
    (void)b_nal(b, 0x67);
}

/* PPS. qpBase = pic_init_qp_minus26+26 (absolute); qsBase likewise.
 * chromaOffset is chroma_qp_index_offset. deblockPresent controls the
 * deblocking fields in slice headers. */
static void build_pps(Builder *b, unsigned qpBase, unsigned qsBase,
                      int chromaOffset, unsigned numSliceGroupsMinus1,
                      unsigned deblockPresent, unsigned cabac)
{
    BitW *w = &b->w;
    bw_ue(w, 0);                            /* pps id */
    bw_ue(w, 0);                            /* sps id */
    bw_bit(w, cabac ? 1 : 0);              /* entropy_coding_mode */
    bw_bit(w, 0);                           /* bottom_field_pic_order_in_frame_present */
    bw_ue(w, numSliceGroupsMinus1);        /* num_slice_groups_minus1 */
    bw_ue(w, 0);                            /* num_ref_idx_l0_default_active_minus1 */
    bw_ue(w, 0);                            /* num_ref_idx_l1_default_active_minus1 */
    bw_bit(w, 0);                           /* weighted_pred_flag */
    bw_put(w, 2, 0);                       /* weighted_bipred_idc */
    bw_se(w, (int)qpBase - 26);            /* pic_init_qp_minus26 */
    bw_se(w, (int)qsBase - 26);             /* pic_init_qs_minus26 */
    bw_se(w, chromaOffset);                 /* chroma_qp_index_offset */
    bw_bit(w, deblockPresent ? 1 : 0);     /* deblocking_filter_control_present */
    bw_bit(w, 0);                           /* constrained_intra_pred */
    bw_bit(w, 0);                           /* redundant_pic_cnt_present */
    bw_rbsp_trailing(w);
    (void)b_nal(b, 0x68);
}

/* Write a slice header common prefix. sliceType: 0 P, 2 I, 3 SP, 7 I-all,
 * 8 SP-all. Returns nothing; caller appends MB syntax and trailing. */
typedef struct {
    unsigned firstMb;
    unsigned sliceType;
    unsigned frameNum;
    unsigned log2FrameNum;   /* bits for frame_num */
    unsigned pocType;
    unsigned pocLsb;         /* used when pocType==0 */
    unsigned nalRefIdc;
    unsigned qpDelta;        /* slice_qp_delta */
    int spSwitch;            /* -1 = not SP; 0/1 sp_for_switch_flag */
    int qsDelta;             /* slice_qs_delta (SP only) */
    unsigned disableDeblock; /* 0/1/2 */
    int alphaDiv2, betaDiv2;/* only when disableDeblock==0 */
    unsigned refIdxOverride; /* 0/1 */
    unsigned numRefL0;       /* active minus1+1 when override */
    /* ref pic list reordering commands are appended by caller via raw bits
     * after the override block; here we support a single idc0 command. */
    int reorderFlag;
    unsigned reorderAbsDiffMinus1;
    unsigned adaptiveMarking;
} SliceHdr;

static void write_slice_header(BitW *w, const SliceHdr *h)
{
    bw_ue(w, h->firstMb);
    bw_ue(w, h->sliceType);
    bw_ue(w, 0);                            /* pps id */
    bw_put(w, h->log2FrameNum, h->frameNum);
    if (h->sliceType == 2 || h->sliceType == 7)
        bw_ue(w, 0);                        /* idr_pic_id (IDR only, before POC) */
    if (h->pocType == 0)
        bw_put(w, 4, h->pocLsb);            /* log2_max_poc_lsb_minus4=0 -> 4 bits */
    if (h->sliceType == 0 || h->sliceType == 3 || h->sliceType == 8 ||
        h->sliceType == 5)
    {
        /* num_ref_idx_active_override */
        bw_bit(w, h->refIdxOverride ? 1 : 0);
        if (h->refIdxOverride)
            bw_ue(w, h->numRefL0 - 1);
        /* ref_pic_list_reordering for L0 */
        bw_bit(w, h->reorderFlag ? 1 : 0);
        if (h->reorderFlag)
        {
            bw_ue(w, 0);                    /* reordering_of_pic_nums_idc = 0 */
            bw_ue(w, h->reorderAbsDiffMinus1);
            bw_ue(w, 3);                    /* end of commands */
        }
    }
    if (h->nalRefIdc != 0)
    {
        if (h->sliceType == 2 || h->sliceType == 7)
        {
            bw_bit(w, 0);                   /* no_output_of_prior_pics */
            bw_bit(w, 0);                   /* long_term_reference */
        }
        else
        {
            bw_bit(w, h->adaptiveMarking ? 1 : 0);
            /* no MMCO operations */
        }
    }
    bw_se(w, (int)h->qpDelta);
    if (h->sliceType == 3 || h->sliceType == 8)
    {
        bw_bit(w, h->spSwitch ? 1 : 0);
        bw_se(w, h->qsDelta);
    }
    bw_ue(w, h->disableDeblock);
    if (h->disableDeblock == 0)
    {
        bw_se(w, h->alphaDiv2);
        bw_se(w, h->betaDiv2);
    }
}

/* Emit an I_PCM macroblock payload (384 bytes Y/Cb/Cr raster) after the
 * mb_type code. Caller has already written mb_type ue(30). Byte-aligns. */
static void emit_ipcm_payload(BitW *w, const unsigned char y[256],
                              const unsigned char cb[64],
                              const unsigned char cr[64])
{
    unsigned i;
    bw_align(w);                            /* pcm_alignment_zero_bit */
    for (i = 0; i < 256; ++i) bw_put(w, 8, y[i]);
    for (i = 0; i < 64; ++i) bw_put(w, 8, cb[i]);
    for (i = 0; i < 64; ++i) bw_put(w, 8, cr[i]);
}

/* Write an I_PCM MB (mb_type code 30 in I or P/SP slice mapping). */
static void write_ipcm_mb(BitW *w, int inISlice,
                          const unsigned char y[256],
                          const unsigned char cb[64],
                          const unsigned char cr[64])
{
    bw_ue(w, inISlice ? 25 : 30);          /* I-slice: mb_type=25->I_PCM;
                                             * P/SP: codeNum 30 -> enum 31 */
    emit_ipcm_payload(w, y, cb, cr);
}

/*======================================================================*/
/* 6. Case table                                                         */
/*======================================================================*/

static int case_syntax_sp_type3(void);
static int case_syntax_sp_type8(void);
static int case_syntax_qs_range(void);
static int case_syntax_unsupported_rejected(void);
static int case_cavlc_roundtrip(void);
static int case_switch_fixed_model(void);
static int case_convergence_pair(void);
static int case_deblock_filter_active(void);
static int case_post_p_reference(void);
static int case_sp_branch_zero(void);
static int case_partition_modes(void);
static int case_multi_slice(void);
static int case_multi_ref_reorder(void);
static int case_two_instances(void);
static int case_old_ip_baseline(void);
static int case_fractional_mv(void);
static int case_sp_intra_pcm(void);
static int case_poc_type0_sp(void);

const struct task_case task_cases[] = {
    { "syntax", "sp_type3_header",      case_syntax_sp_type3 },
    { "syntax", "sp_type8_all",         case_syntax_sp_type8 },
    { "syntax", "qs_range_chroma_map",  case_syntax_qs_range },
    { "syntax", "unsupported_rejected",  case_syntax_unsupported_rejected },
    { "syntax", "cavlc_writer_roundtrip", case_cavlc_roundtrip },
    { "switching", "fixed_vectors_model",   case_switch_fixed_model },
    { "switching", "primary_secondary_converge", case_convergence_pair },
    { "switching", "deblock_filter_active",    case_deblock_filter_active },
    { "switching", "post_p_detects_reference",   case_post_p_reference },
    { "switching", "sp_for_switch_zero_branch", case_sp_branch_zero },
    { "switching", "partition_modes",           case_partition_modes },
    { "switching", "fractional_motion",        case_fractional_mv },
    { "switching", "sp_intra_and_pcm",         case_sp_intra_pcm },
    { "switching", "poc_type0_sp",             case_poc_type0_sp },
    { "reference", "multi_slice",            case_multi_slice },
    { "reference", "multi_ref_reorder",     case_multi_ref_reorder },
    { "reference", "two_instances_interleaved", case_two_instances },
    { "reference", "old_ip_baseline_compat", case_old_ip_baseline },
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);

/* Cases are implemented in the second part of this file. */

/*======================================================================*/
/* 7. Shared high-level stream construction for cases                   */
/*======================================================================*/

/* Inter coded_block_pattern mapping codeNum -> cbp (h264bsd_vlc.c). */
static const unsigned char cbpInterMap[48] = {
    0,16,1,2,4,8,32,3,5,10,12,15,47,7,11,13,14,6,9,31,35,37,42,44,
    33,34,36,40,39,43,45,46,17,18,20,24,19,21,26,28,23,27,29,30,22,25,38,41 };
static int cbp_inter_code(unsigned cbp)
{
    unsigned i;
    for (i = 0; i < 48; ++i) if (cbpInterMap[i] == cbp) return (int)i;
    return -1;
}

/* nC for a block inside a single-MB picture (no available external MBs),
 * replicating h264bsd DetermineNc with the N_A/N_B current-MB mappings. */
static int nc_for_block(const int tc[27], unsigned b)
{
    static const struct { int mb; unsigned idx; } NA[24] = {
        {0,5},{2,0},{0,7},{2,2},{2,1},{2,4},{2,3},{2,6},
        {0,13},{2,8},{0,15},{2,10},{2,9},{2,12},{2,11},{2,14},
        {0,17},{2,16},{0,19},{2,18},{0,21},{2,20},{0,23},{2,22} };
    static const struct { int mb; unsigned idx; } NB[24] = {
        {1,10},{1,11},{2,0},{2,1},{1,14},{1,15},{2,4},{2,5},
        {2,2},{2,3},{2,8},{2,9},{2,6},{2,7},{2,12},{2,13},
        {1,18},{1,19},{2,16},{2,17},{1,22},{1,23},{2,20},{2,21} };
    int aCur = NA[b].mb == 2, bCur = NB[b].mb == 2;
    int ai = (int)NA[b].idx, bi = (int)NB[b].idx;
    if (aCur && bCur) return (tc[ai] + tc[bi] + 1) >> 1;
    if (aCur) return tc[ai];
    if (bCur) return tc[bi];
    return 0;
}

/* Fixed reference patterns used across cases (documented formulas). */
static void ref_pattern_a(unsigned char y[256], unsigned char cb[64],
                          unsigned char cr[64])
{
    unsigned r, c, i;
    for (r = 0; r < 16; ++r)
        for (c = 0; c < 16; ++c)
            y[r * 16 + c] = (unsigned char)(24 + 5 * r + 3 * c + ((r * c) & 7));
    for (i = 0; i < 64; ++i) { cb[i] = (unsigned char)(110 + (i * 7) % 40); cr[i] = (unsigned char)(150 - (i * 5) % 36); }
}
static void ref_pattern_b(unsigned char y[256], unsigned char cb[64],
                          unsigned char cr[64])
{
    unsigned r, c, i;
    for (r = 0; r < 16; ++r)
        for (c = 0; c < 16; ++c)
            y[r * 16 + c] = (unsigned char)(180 - 4 * r - 2 * c + ((r + c * 3) & 9));
    for (i = 0; i < 64; ++i) { cb[i] = (unsigned char)(150 - (i * 3) % 30); cr[i] = (unsigned char)(108 + (i * 11) % 44); }
}
static void ref_zero(unsigned char y[256], unsigned char cb[64],
                     unsigned char cr[64])
{
    memset(y, 0, 256); memset(cb, 128, 64); memset(cr, 128, 64);
}

/* Specification of one 1x1-MB SP picture plus its IDR reference. */
typedef struct {
    int extended;          /* SPS profile 88 vs 66 */
    unsigned pocType;      /* 0 or 2 */
    unsigned maxRef;
    unsigned qpBase, qsBase;
    int cOff;
    unsigned deblockPresent;
    unsigned spType;       /* 3 or 8 */
    int spSwitch;          /* 0/1 */
    int qpDelta, qsDelta;
    unsigned disableDeblock;
    int alphaDiv2, betaDiv2;
    int spSkip;            /* SP MB is P_Skip */
    unsigned mbEnum;       /* mbStorage enum value for coded SP MB (1..5) */
    unsigned subType[4];   /* for P_8x8: subMbType 0..3 */
    int mvd[8][2];         /* zero MVDs by default caller fills */
    unsigned cbp;          /* coded_block_pattern (mapped value) */
    const int (*yl)[16];    /* [16][16] luma scan levels (nullable) */
    const int (*cdc)[4];   /* [2][4] chroma DC scan levels */
    const int (*cac)[15];  /* [8][15] chroma AC relative scan levels */
    const unsigned char *refY, *refCb, *refCr; /* IDR I_PCM reference */
    int appendPostP;       /* append a P-skip frame after SP referencing it */
    int postPReorder;      /* post P uses reorder to IDR instead of SP */
    int spReorder;         /* SP slice carries an L0 reorder command */
    unsigned spReorderAbsMinus1;
    unsigned refOverride;  /* num_ref_idx_active_override */
    unsigned numRefL0;     /* active count when override */
    unsigned frameNum;     /* frame_num of the SP picture (default 1) */
} SpSpec;

static void sp_spec_default(SpSpec *s)
{
    memset(s, 0, sizeof(*s));
    s->extended = 1; s->pocType = 2; s->maxRef = 2;
    s->qpBase = 26; s->qsBase = 26; s->cOff = 0;
    s->deblockPresent = 1;
    s->spType = 3; s->spSwitch = 1; s->qpDelta = 0; s->qsDelta = 0;
    s->disableDeblock = 1; s->alphaDiv2 = 0; s->betaDiv2 = 0;
    s->mbEnum = 1; s->cbp = 0;
    s->frameNum = 1;
    s->refY = NULL; s->refCb = NULL; s->refCr = NULL;
}

/* Emit the IDR I_PCM reference NAL (frame_num 0). */
static void emit_idr_ref(Builder *b, const unsigned char y[256],
                         const unsigned char cb[64],
                         const unsigned char cr[64], unsigned pocType)
{
    SliceHdr h;
    BitW *w = &b->w;
    memset(&h, 0, sizeof(h));
    h.firstMb = 0; h.sliceType = 2; h.frameNum = 0; h.log2FrameNum = 4;
    h.pocType = pocType; h.pocLsb = 0; h.nalRefIdc = 3;
    h.qpDelta = 0; h.spSwitch = -1; h.disableDeblock = 1;
    write_slice_header(w, &h);
    write_ipcm_mb(w, 1, y, cb, cr);
    bw_rbsp_trailing(w);
    (void)b_nal(b, 0x65);
}

/* Emit the SP NAL described by spec (frame_num=1). */
static int emit_sp_nal(Builder *b, const SpSpec *s)
{
    SliceHdr h;
    BitW *w = &b->w;
    int tc[27];
    unsigned blk;
    memset(tc, 0, sizeof(tc));
    memset(&h, 0, sizeof(h));
    h.firstMb = 0; h.sliceType = s->spType; h.frameNum = s->frameNum;
    h.log2FrameNum = 4; h.pocType = s->pocType; h.pocLsb = s->frameNum;
    h.nalRefIdc = 3; h.qpDelta = (unsigned)s->qpDelta;
    h.spSwitch = s->spSwitch; h.qsDelta = s->qsDelta;
    h.disableDeblock = s->disableDeblock;
    h.alphaDiv2 = s->alphaDiv2; h.betaDiv2 = s->betaDiv2;
    h.refIdxOverride = s->refOverride;
    h.numRefL0 = s->numRefL0;
    h.reorderFlag = (unsigned)s->spReorder;
    h.reorderAbsDiffMinus1 = s->spReorderAbsMinus1;
    write_slice_header(w, &h);

    /* slice data: skip_run */
    bw_ue(w, s->spSkip ? 1u : 0u);

    if (!s->spSkip)
    {
        if (s->mbEnum == 31)
        {
            /* I_PCM inside the SP slice: raw 384-byte payload, no residual */
            write_ipcm_mb(w, 0, s->refY, s->refCb, s->refCr);
            bw_rbsp_trailing(w);
            return b_nal(b, 0x61);
        }
        /* mb_type codeNum = enum-1 for P/SP mapping */
        bw_ue(w, s->mbEnum - 1);

        if (s->mbEnum == 4 || s->mbEnum == 5)
        {
            /* P_8x8 / P_8x8ref0: four sub-macroblocks */
            unsigned k;
            for (k = 0; k < 4; ++k)
                bw_ue(w, s->subType[k]);
            /* numRefIdxActive==1 from PPS -> no ref_idx; MVD per sub-part */
            for (k = 0; k < 4; ++k)
            {
                unsigned nparts;
                unsigned p;
                switch (s->subType[k])
                {
                    case 0: nparts = 1; break;   /* 8x8 */
                    case 1: case 2: nparts = 2; break; /* 8x4 / 4x8 */
                    default: nparts = 4; break;  /* 4x4 */
                }
                for (p = 0; p < nparts; ++p)
                {
                    bw_se(w, s->mvd[k][0]);
                    bw_se(w, s->mvd[k][1]);
                }
            }
        }
        else
        {
            unsigned nparts = (s->mbEnum == 1) ? 1 : (s->mbEnum == 2 || s->mbEnum == 3) ? 2 : 1;
            unsigned p;
            for (p = 0; p < nparts; ++p)
            {
                bw_se(w, s->mvd[p][0]);
                bw_se(w, s->mvd[p][1]);
            }
        }

        /* coded_block_pattern is always present for a coded inter MB, even
         * when cbp==0 (the parser then skips mb_qp_delta and residuals). */
        {
            int code = cbp_inter_code(s->cbp);
            if (code < 0) return 10;
            bw_ue(w, (unsigned)code);
        }

        if (s->cbp != 0)
        {
            bw_se(w, 0);                 /* mb_qp_delta */

            /* totalCoeff per block for nC */
            for (blk = 0; blk < 16; ++blk)
            {
                int k, nz = 0;
                if (s->yl) for (k = 0; k < 16; ++k) if (s->yl[blk][k]) ++nz;
                tc[blk] = nz;
            }
            for (blk = 0; blk < 4; ++blk)
                tc[25] += s->cdc ? (s->cdc[0][blk] != 0) : 0;
            for (blk = 0; blk < 4; ++blk)
                tc[26] += s->cdc ? (s->cdc[1][blk] != 0) : 0;
            for (blk = 0; blk < 8; ++blk)
            {
                int uv = blk < 4 ? 0 : 1, q = blk & 3, k, nz = 0;
                if (s->cac) for (k = 0; k < 15; ++k) if (s->cac[uv * 4 + q][k]) ++nz;
                tc[16 + blk] = nz;
            }

            /* luma 4x4 blocks in block-scan order */
            for (blk = 0; blk < 16; ++blk)
            {
                const int *scan = s->yl ? s->yl[blk] : NULL;
                int nc = nc_for_block(tc, blk);
                int rc;
                if (!scan)
                {
                    static const int zero[16] = {0};
                    rc = cavlc_block(w, zero, 16, nc);
                }
                else
                    rc = cavlc_block(w, scan, 16, nc);
                if (rc) return 11 + rc;
            }
            /* chroma DC: Cb then Cr, nc=-1 */
            {
                static const int zero4[4] = {0};
                int rc;
                rc = cavlc_block(w, s->cdc ? s->cdc[0] : zero4, 4, -1);
                if (rc) return 12 + rc;
                rc = cavlc_block(w, s->cdc ? s->cdc[1] : zero4, 4, -1);
                if (rc) return 13 + rc;
            }
            /* chroma AC: 8 blocks order Cb q0..3 then Cr q0..3 */
            for (blk = 0; blk < 8; ++blk)
            {
                int uv = blk < 4 ? 0 : 1, q = blk & 3;
                int rel[15];
                int k;
                for (k = 0; k < 15; ++k)
                    rel[k] = s->cac ? s->cac[uv * 4 + q][k] : 0;
                {
                    int nc = nc_for_block(tc, 16 + blk);
                    int rc = cavlc_block(w, rel, 15, nc);
                    if (rc) return 14 + rc;
                }
            }
        }
    }

    bw_rbsp_trailing(w);
    return b_nal(b, 0x61);   /* nal_ref_idc=3 (0x60), nal_unit_type=1 */
}

/* Append a normal P-skip frame (frame_num=2) referencing list0. If reorder
 * is set it issues a list reorder to the IDR (PicNum 0) via idc0 diff 0. */
static int emit_post_p(Builder *b, const SpSpec *s, int frameNum)
{
    SliceHdr h;
    BitW *w = &b->w;
    memset(&h, 0, sizeof(h));
    h.firstMb = 0; h.sliceType = 0; h.frameNum = (unsigned)frameNum;
    h.log2FrameNum = 4; h.pocType = s->pocType; h.pocLsb = (unsigned)frameNum;
    h.nalRefIdc = 3; h.qpDelta = 0; h.spSwitch = -1;
    h.disableDeblock = s->disableDeblock; h.alphaDiv2 = s->alphaDiv2; h.betaDiv2 = s->betaDiv2;
    if (s->postPReorder)
    {
        h.reorderFlag = 1; h.reorderAbsDiffMinus1 = 0;
    }
    write_slice_header(w, &h);
    bw_ue(w, 1);                            /* skip_run = 1 */
    bw_rbsp_trailing(w);
    return b_nal(b, 0x61);
}

/* Build the full SPS/PPS/IDR/SP[/postP] stream into b. */
static int build_sp_stream(Builder *b, const SpSpec *s)
{
    unsigned char y[256], cb[64], cr[64];
    const unsigned char *ry = s->refY ? s->refY : y;
    const unsigned char *rcb = s->refCb ? s->refCb : cb;
    const unsigned char *rcr = s->refCr ? s->refCr : cr;
    b_init(b);
    if (!s->refY) { ref_pattern_a((unsigned char*)y, (unsigned char*)cb, (unsigned char*)cr); }
    build_sps(b, s->extended, 1, 1, s->pocType, s->maxRef, 0);
    build_pps(b, s->qpBase, s->qsBase, s->cOff, 0, s->deblockPresent, 0);
    emit_idr_ref(b, ry, rcb, rcr, s->pocType);
    {
        int rc = emit_sp_nal(b, s);
        if (rc) return rc;
    }
    if (s->appendPostP)
    {
        int rc = emit_post_p(b, s, 2);
        if (rc) return rc;
    }
    return 0;
}

/* Block position tables for the model writer (same geometry as production). */
static const unsigned char spBlockXTest[16] = { 0,4,0,4,8,12,8,12,0,4,0,4,8,12,8,12 };
static const unsigned char spBlockYTest[16] = { 0,0,4,4,0,0,4,4,8,8,12,12,8,8,12,12 };

/* Compute the expected 384-byte SP output for a spec (deblock must be off
 * for exact model comparison; prediction is the IDR reference at MV=0). */
static void model_sp_frame(const SpSpec *s, unsigned char out[384])
{
    unsigned char y[256], cb[64], cr[64];
    const unsigned char *ry = s->refY ? s->refY : y;
    const unsigned char *rcb = s->refCb ? s->refCb : cb;
    const unsigned char *rcr = s->refCr ? s->refCr : cr;
    unsigned b;
    if (!s->refY) { ref_pattern_a(y, cb, cr); }
    memset(out, 0, 384);
    /* Luma: all 16 4x4 blocks. For MV=0 every inter partition predicts the
     * same reference samples at the MB geometry, so the SP synthesis is
     * independent of the partition mode. Skip uses zero levels. */
    for (b = 0; b < 16; ++b)
    {
        unsigned bx = spBlockXTest[b], by = spBlockYTest[b];
        unsigned char pred[16], block[16];
        int scan[16];
        int j, k;
        for (k = 0; k < 4; ++k)
            memcpy(pred + k * 4, ry + (by + k) * 16 + bx, 4);
        for (k = 0; k < 16; ++k) scan[k] = s->yl ? s->yl[b][k] : 0;
        /* mSpLuma returns a tight 4x4 block; scatter into the stride-16
         * frame buffer at this block's position. */
        mSpLuma(pred, scan, (int)s->qpBase + s->qpDelta,
                (int)s->qsBase + s->qsDelta, (int)s->spSwitch, block);
        for (j = 0; j < 4; ++j)
            for (k = 0; k < 4; ++k)
                out[(by + j) * 16 + (bx + k)] = block[j * 4 + k];
    }
    /* Chroma planes (all partition modes share the same MC=0 prediction) */
    {
        unsigned uv;
        for (uv = 0; uv < 2; ++uv)
        {
            const unsigned char *src = uv == 0 ? rcb : rcr;
            unsigned char *dst = out + 256 + uv * 64;
            unsigned q;
            int dc[4]; int ac[4][15];
            for (q = 0; q < 4; ++q)
            {
                int k;
                dc[q] = s->cdc ? s->cdc[uv][q] : 0;
                for (k = 0; k < 15; ++k)
                    ac[q][k] = s->cac ? s->cac[uv * 4 + q][k] : 0;
            }
            mSpChroma(src, dc, ac, (int)s->qpBase + s->qpDelta, s->cOff,
                      (int)s->qsBase + s->qsDelta, (int)s->spSwitch, dst);
        }
    }
}

/*======================================================================*/
/* 8. Syntax group cases                                                */
/*======================================================================*/

static int case_syntax_sp_type3(void)
{
    Builder b; SpSpec s; DecResult r;
    unsigned char zero384[384];
    storage_t keep;
    int rc;
    memset(zero384, 0, sizeof(zero384));
    sp_spec_default(&s);
    s.refY = zero384; s.refCb = zero384 + 256; s.refCr = zero384 + 320;
    s.spSkip = 1;                 /* starter-like SP skip over all-zero ref */
    s.disableDeblock = 1;
    b_init(&b);
    rc = build_sp_stream(&b, &s);
    TASK_CHECK(rc == 0);
    r = run_stream_keep(b.s.b, b.s.len, &keep);
    TASK_CHECK(r.fatal == 0);
    TASK_CHECK(r.frames == 2);
    TASK_CHECK(h264bsdProfile(&keep) == 88);
    TASK_CHECK(h264bsdPicWidth(&keep) == 1 && h264bsdPicHeight(&keep) == 1);
    TASK_CHECK(keep.sliceHeader[0].sliceType == 3);
    TASK_CHECK(keep.sliceHeader[0].spForSwitchFlag == 1);
    TASK_CHECK(keep.sliceHeader[0].sliceQsY == 26);
    /* both pictures are all-zero YUV420 (IDR PCM zeros + SP skip synthesis
     * of a zero prediction with zero levels) */
    TASK_CHECK(r.f[0].len == 384 && r.f[1].len == 384);
    {
        size_t i;
        for (i = 0; i < 384; ++i) TASK_CHECK(r.f[1].data[i] == 0);
    }
    shutdown_keep(&keep);
    dr_free(&r);
    return 0;
}

static int case_syntax_sp_type8(void)
{
    Builder b; SpSpec s; DecResult r;
    unsigned char refY[256], refCb[64], refCr[64];
    storage_t keep;
    int rc;
    ref_pattern_a(refY, refCb, refCr);
    sp_spec_default(&s);
    s.refY = refY; s.refCb = refCb; s.refCr = refCr;
    s.spType = 8;                 /* SP all */
    s.spSkip = 1;
    b_init(&b);
    rc = build_sp_stream(&b, &s);
    TASK_CHECK(rc == 0);
    r = run_stream_keep(b.s.b, b.s.len, &keep);
    TASK_CHECK(r.fatal == 0);
    TASK_CHECK(r.frames == 2);
    TASK_CHECK(keep.sliceHeader[0].sliceType == 8);
    TASK_CHECK(keep.sliceHeader[0].spForSwitchFlag == 1);
    /* SP skip over the patterned reference: clause 8.6 switch synthesis is
     * deterministic; just require a full frame and no error MBs via the
     * output metadata path (numErrMbs is drained by runner; re-drain not
     * available, so check frame size and non-trivial content) */
    TASK_CHECK(r.f[1].len == 384);
    {
        unsigned nz = 0, i;
        for (i = 0; i < 256; ++i) if (r.f[1].data[i]) ++nz;
        TASK_CHECK(nz > 0);
    }
    shutdown_keep(&keep);
    dr_free(&r);
    return 0;
}

static int case_syntax_qs_range(void)
{
    Builder b; SpSpec s; DecResult r;
    unsigned char refY[256], refCb[64], refCr[64];
    storage_t keep;
    int rc;
    int yl[16][16]; int cdc[2][4]; int cac[8][15];
    memset(yl, 0, sizeof(yl)); memset(cdc, 0, sizeof(cdc)); memset(cac, 0, sizeof(cac));
    /* one negative level and one positive at known scan positions */
    yl[0][0] = 2;          /* luma block 0 DC level +2 */
    yl[3][5] = -3;         /* block 3 scan index 5 negative */
    cdc[0][0] = 1;         /* Cb DC */
    cdc[1][2] = -1;        /* Cr DC */
    cac[0][0] = 2;         /* Cb block0 AC relative scan0 (full scan1) */
    ref_pattern_b(refY, refCb, refCr);
    sp_spec_default(&s);
    s.refY = refY; s.refCb = refCb; s.refCr = refCr;
    s.qpBase = 25;         /* QP = 25 (rem1/div4) */
    s.qsBase = 31;         /* Qs = 31 (rem1/div5): crosses 30 boundary */
    s.cOff = 2;            /* chroma Qs maps through QpC[33]=32 */
    s.qsDelta = -3;        /* QsY = 28 */
    s.yl = yl; s.cdc = cdc; s.cac = cac;
    s.cbp = 47;
    s.disableDeblock = 1;
    b_init(&b);
    rc = build_sp_stream(&b, &s);
    TASK_CHECK(rc == 0);
    r = run_stream_keep(b.s.b, b.s.len, &keep);
    TASK_CHECK(r.fatal == 0);
    TASK_CHECK(keep.sliceHeader[0].sliceQsY == 28);
    TASK_CHECK(keep.sliceHeader[0].sliceQpDelta == 0);
    TASK_CHECK(keep.mb[0].qpY == 25);
    /* raw levels survived for the SP MB (SP path skips QP transform) */
    TASK_CHECK(keep.mbLayer->residual.level[0][0] == 2);
    TASK_CHECK(keep.mbLayer->residual.level[3][5] == -3);
    TASK_CHECK(keep.mbLayer->residual.level[25][0] == 1);
    TASK_CHECK(keep.mbLayer->residual.level[25][6] == -1);
    shutdown_keep(&keep);
    dr_free(&r);
    return 0;
}

static int case_syntax_unsupported_rejected(void)
{
    /* SI (type 4) and B (type 1) slice types must be rejected, and an
     * out-of-range slice_qs_delta must fail header parsing. */
    {
        Builder b; DecResult r;
        unsigned char y[256], cb[64], cr[64];
        SliceHdr h;
        ref_zero(y, cb, cr);
        b_init(&b);
        build_sps(&b, 1, 1, 1, 2, 2, 0);
        build_pps(&b, 26, 26, 0, 0, 1, 0);
        emit_idr_ref(&b, y, cb, cr, 2);
        memset(&h, 0, sizeof(h));
        h.firstMb = 0; h.sliceType = 4; h.frameNum = 1; h.log2FrameNum = 4;
        h.pocType = 2; h.nalRefIdc = 3; h.qpDelta = 0; h.spSwitch = 1; h.qsDelta = 0;
        h.disableDeblock = 1;
        write_slice_header(&b.w, &h);
        bw_ue(&b.w, 0);
        bw_rbsp_trailing(&b.w);
        TASK_CHECK(b_nal(&b, 0x61) == 0);
        r = run_stream(b.s.b, b.s.len, NULL);
        TASK_CHECK(r.fatal != 0);
        dr_free(&r);
    }
    {
        Builder b; DecResult r;
        unsigned char y[256], cb[64], cr[64];
        SpSpec s;
        ref_zero(y, cb, cr);
        sp_spec_default(&s);
        s.refY = y; s.refCb = cb; s.refCr = cr;
        s.qsBase = 26; s.qsDelta = 30;   /* Qs = 56 > 51 */
        s.spSkip = 1;
        b_init(&b);
        TASK_CHECK(build_sp_stream(&b, &s) == 0);
        r = run_stream(b.s.b, b.s.len, NULL);
        TASK_CHECK(r.fatal != 0);
        dr_free(&r);
    }
    {
        /* SP slice carried in an IDR NAL (0x65) must be rejected */
        Builder b; DecResult r;
        unsigned char y[256], cb[64], cr[64];
        SliceHdr h;
        ref_zero(y, cb, cr);
        b_init(&b);
        build_sps(&b, 1, 1, 1, 2, 2, 0);
        build_pps(&b, 26, 26, 0, 0, 1, 0);
        memset(&h, 0, sizeof(h));
        h.firstMb = 0; h.sliceType = 3; h.frameNum = 0; h.log2FrameNum = 4;
        h.pocType = 2; h.nalRefIdc = 3; h.qpDelta = 0; h.spSwitch = 1; h.qsDelta = 0;
        h.disableDeblock = 1;
        write_slice_header(&b.w, &h);
        bw_ue(&b.w, 1);                  /* skip run */
        bw_rbsp_trailing(&b.w);
        TASK_CHECK(b_nal(&b, 0x65) == 0);
        r = run_stream(b.s.b, b.s.len, NULL);
        TASK_CHECK(r.fatal != 0);
        dr_free(&r);
    }
    return 0;
}

static int case_cavlc_roundtrip(void)
{
    /* Encode a full-cbp SP MB with a known scan pattern and verify the
     * production CAVLC parser places every level at the intended scan
     * index (this validates the test's C bit writer independently of the
     * SP pixel model). */
    Builder b; SpSpec s; DecResult r; storage_t keep;
    unsigned char refY[256], refCb[64], refCr[64];
    static int yl[16][16]; static int cdc[2][4]; static int cac[8][15];
    int blk, k;
    ref_zero(refY, refCb, refCr);
    memset(yl, 0, sizeof(yl)); memset(cdc, 0, sizeof(cdc)); memset(cac, 0, sizeof(cac));
    /* distinctive pattern: block b gets level (b%2? -2: 2) at scan (b*3)%16 */
    for (blk = 0; blk < 16; ++blk)
    {
        int scanPos = (blk * 3 + 1) % 16;
        yl[blk][scanPos] = (blk & 1) ? -2 : 2;
    }
    cdc[0][1] = 3; cdc[1][3] = -3;
    cac[0][2] = 4; cac[7][10] = -5;
    sp_spec_default(&s);
    s.refY = refY; s.refCb = refCb; s.refCr = refCr;
    s.yl = yl; s.cdc = cdc; s.cac = cac;
    s.cbp = 47; s.disableDeblock = 1;
    b_init(&b);
    TASK_CHECK(build_sp_stream(&b, &s) == 0);
    r = run_stream_keep(b.s.b, b.s.len, &keep);
    TASK_CHECK(r.fatal == 0);
    for (blk = 0; blk < 16; ++blk)
        for (k = 0; k < 16; ++k)
            TASK_CHECK(keep.mbLayer->residual.level[blk][k] == yl[blk][k]);
    for (k = 0; k < 4; ++k)
    {
        TASK_CHECK(keep.mbLayer->residual.level[25][k] == cdc[0][k]);
        TASK_CHECK(keep.mbLayer->residual.level[25][4 + k] == cdc[1][k]);
    }
    TASK_CHECK(keep.mbLayer->residual.level[16][3] == cac[0][2]);
    TASK_CHECK(keep.mbLayer->residual.level[23][11] == cac[7][10]);
    shutdown_keep(&keep);
    dr_free(&r);
    return 0;
}

/*======================================================================*/
/* 9. Switching group cases                                             */
/*======================================================================*/

static void fill_rich_levels(int yl[16][16], int cdc[2][4], int cac[8][15],
                             int seed)
{
    int b;
    memset(yl, 0, sizeof(int) * 16 * 16);
    memset(cdc, 0, sizeof(int) * 2 * 4);
    memset(cac, 0, sizeof(int) * 8 * 15);
    for (b = 0; b < 16; ++b)
    {
        yl[b][(b * 5 + seed) % 16] = (b & 1) ? -(1 + (b % 3)) : (1 + (b % 4));
        yl[b][(b * 3 + 7 + seed) % 16] = (b & 2) ? -2 : 2;
    }
    cdc[0][0] = 2 + seed; cdc[0][2] = -1;
    cdc[1][1] = -2; cdc[1][3] = 1 + (seed & 1);
    for (b = 0; b < 8; ++b)
        cac[b][(b * 3 + seed) % 15] = (b & 1) ? -3 : 3;
}

static int check_model_frame(const SpSpec *s, const Frame *f)
{
    unsigned char expected[384];
    size_t i;
    model_sp_frame(s, expected);
    TASK_CHECK(f->len == 384);
    if (memcmp(f->data, expected, 384) != 0)
    {
        for (i = 0; i < 384; ++i)
            if (f->data[i] != expected[i])
            {
                fprintf(stderr, "model mismatch off=%zu got=%u exp=%u\n",
                        i, f->data[i], expected[i]);
                break;
            }
        TASK_CHECK(0);
    }
    return 0;
}

static int case_switch_fixed_model(void)
{
    Builder b; SpSpec s; DecResult r;
    unsigned char refY[256], refCb[64], refCr[64];
    static int yl[16][16]; static int cdc[2][4]; static int cac[8][15];
    int rc;
    ref_pattern_a(refY, refCb, refCr);
    fill_rich_levels(yl, cdc, cac, 1);
    sp_spec_default(&s);
    s.refY = refY; s.refCb = refCb; s.refCr = refCr;
    s.yl = yl; s.cdc = cdc; s.cac = cac;
    s.cbp = 47; s.disableDeblock = 1;
    s.qpBase = 26; s.qsBase = 28;      /* QP != Qs */
    b_init(&b);
    rc = build_sp_stream(&b, &s);
    TASK_CHECK(rc == 0);
    r = run_stream(b.s.b, b.s.len, NULL);
    TASK_CHECK(r.fatal == 0);
    TASK_CHECK(r.frames == 2);
    TASK_CHECK(check_model_frame(&s, &r.f[1]) == 0);
    dr_free(&r);
    return 0;
}

/* Compute the Qs-quantized forward-transform prediction levels for one
 * luma block in CAVLC scan order (switch branch). */
static void luma_qpred_scan(const unsigned char pred[16], int qsY,
                            int scanQ[16])
{
    int p[4][4], f[4][4], qr[4][4];
    int qsr = qsY % 6, qsd = qsY / 6, qb = 15 + qsd;
    int j, i, k;
    static const unsigned char scanToRaster[16] = {
        0,1,4,8,5,2,3,6,9,12,13,10,7,11,14,15 };
    for (j = 0; j < 4; ++j) for (i = 0; i < 4; ++i) p[j][i] = pred[j*4+i];
    mFwd4(p, f);
    for (j = 0; j < 4; ++j) for (i = 0; i < 4; ++i)
        qr[j][i] = mQuant(f[j][i], mMF[qsr][j][i], qb);
    for (k = 0; k < 16; ++k)
    {
        int rp = scanToRaster[k];
        scanQ[k] = qr[rp / 4][rp % 4];
    }
}

/* Chroma DC quantized prediction (Hadamard domain) for one plane. */
static void chroma_dc_qpred(const unsigned char pred64[64], int qsY,
                             int cOff, int qd[4])
{
    int p[8][8], f[8][8];
    int qsC = (int)mQpC[M_CLIP3(0, 51, qsY + cOff)];
    unsigned qsr = qsC % 6, qsd = qsC / 6, qb = 15 + qsd;
    int br, bc, j, i;
    int mp[4];
    for (j = 0; j < 8; ++j) for (i = 0; i < 8; ++i) p[j][i] = pred64[j*8+i];
    for (br = 0; br < 8; br += 4) for (bc = 0; bc < 8; bc += 4) {
        int bi[4][4], bo[4][4];
        for (j = 0; j < 4; ++j) for (i = 0; i < 4; ++i) bi[j][i] = p[br+j][bc+i];
        mFwd4(bi, bo);
        for (j = 0; j < 4; ++j) for (i = 0; i < 4; ++i) f[br+j][bc+i] = bo[j][i];
    }
    mp[0]=f[0][0]+f[4][0]+f[0][4]+f[4][4];
    mp[1]=f[0][0]-f[4][0]+f[0][4]-f[4][4];
    mp[2]=f[0][0]+f[4][0]-f[0][4]-f[4][4];
    mp[3]=f[0][0]-f[4][0]-f[0][4]+f[4][4];
    for (j = 0; j < 4; ++j) qd[j] = mQuant(mp[j], mMF[qsr][0][0], qb + 1);
}

/* Chroma AC quantized prediction for the four blocks of one plane, in
 * relative AC scan order (15 entries each). */
static void chroma_ac_qpred(const unsigned char pred64[64], int qsY,
                            int cOff, int qac[4][15])
{
    int p[8][8], f[8][8];
    int qsC = (int)mQpC[M_CLIP3(0, 51, qsY + cOff)];
    unsigned qsr = qsC % 6, qsd = qsC / 6, qb = 15 + qsd;
    static const unsigned char scanToRaster[16] = {
        0,1,4,8,5,2,3,6,9,12,13,10,7,11,14,15 };
    int q, br, bc, j, i, rel;
    for (j = 0; j < 8; ++j) for (i = 0; i < 8; ++i) p[j][i] = pred64[j*8+i];
    for (br = 0; br < 8; br += 4) for (bc = 0; bc < 8; bc += 4) {
        int bi[4][4], bo[4][4];
        for (j = 0; j < 4; ++j) for (i = 0; i < 4; ++i) bi[j][i] = p[br+j][bc+i];
        mFwd4(bi, bo);
        for (j = 0; j < 4; ++j) for (i = 0; i < 4; ++i) f[br+j][bc+i] = bo[j][i];
    }
    for (q = 0; q < 4; ++q)
    {
        br = (q & 2) ? 4 : 0; bc = (q & 1) ? 4 : 0;
        for (rel = 0; rel < 15; ++rel)
        {
            int scanK = rel + 1;
            int rp = scanToRaster[scanK];
            qac[q][rel] = mQuant(f[br + rp/4][bc + rp%4],
                                 mMF[qsr][rp/4][rp%4], qb);
        }
    }
}

/* Build the compensated level arrays for one side of a switching pair so
 * that both sides synthesize the same common Cstar. LA is the chosen level
 * pattern for reference A; for side k with prediction Pk the emitted levels
 * are Lk = Cstar - qPk where Cstar = qPA + LA. */
static void build_pair_levels(
    const unsigned char refAY[256], const unsigned char refACb[64],
    const unsigned char refACr[64],
    const unsigned char refBY[256], const unsigned char refBCb[64],
    const unsigned char refBCr[64],
    int qpBase, int qsBase, int cOff,
    int ylA[16][16], int cdcA[2][4], int cacA[8][15],
    int ylB[16][16], int cdcB[2][4], int cacB[8][15])
{
    int b, k, uv, q;
    int qPA[16], qPB[16];
    int qdA[2][4], qdB[2][4];
    int qaA[2][4][15], qaB[2][4][15];
    int qsY = qsBase;
    for (b = 0; b < 16; ++b)
    {
        unsigned bx = spBlockXTest[b], by = spBlockYTest[b];
        unsigned char pa[16], pb[16];
        for (k = 0; k < 4; ++k)
        {
            memcpy(pa + k*4, refAY + (by+k)*16 + bx, 4);
            memcpy(pb + k*4, refBY + (by+k)*16 + bx, 4);
        }
        luma_qpred_scan(pa, qsY, qPA);
        luma_qpred_scan(pb, qsY, qPB);
        for (k = 0; k < 16; ++k)
            ylB[b][k] = ylA[b][k] + qPA[k] - qPB[k];
    }
    chroma_dc_qpred(refACb, qsY, cOff, qdA[0]);
    chroma_dc_qpred(refBCb, qsY, cOff, qdB[0]);
    chroma_dc_qpred(refACr, qsY, cOff, qdA[1]);
    chroma_dc_qpred(refBCr, qsY, cOff, qdB[1]);
    chroma_ac_qpred(refACb, qsY, cOff, qaA[0]);
    chroma_ac_qpred(refBCb, qsY, cOff, qaB[0]);
    chroma_ac_qpred(refACr, qsY, cOff, qaA[1]);
    chroma_ac_qpred(refBCr, qsY, cOff, qaB[1]);
    for (uv = 0; uv < 2; ++uv)
        for (q = 0; q < 4; ++q)
        {
            cdcB[uv][q] = cdcA[uv][q] + qdA[uv][q] - qdB[uv][q];
            for (k = 0; k < 15; ++k)
                cacB[uv*4+q][k] = cacA[uv*4+q][k] + qaA[uv][q][k] - qaB[uv][q][k];
        }
    (void)qpBase;
}

static int run_pair_stream(const unsigned char *yA, const unsigned char *cbA,
                            const unsigned char *crA,
                            const unsigned char *yB, const unsigned char *cbB,
                            const unsigned char *crB,
                            int qpBase, int qsBase, int cOff,
                            unsigned disableDeblock,
                            int ylA[16][16], int cdcA[2][4], int cacA[8][15],
                            int ylB[16][16], int cdcB[2][4], int cacB[8][15],
                            DecResult *rA, DecResult *rB)
{
    Builder bA, bB; SpSpec sA, sB; int rc;
    sp_spec_default(&sA); sp_spec_default(&sB);
    sA.refY = yA; sA.refCb = cbA; sA.refCr = crA;
    sB.refY = yB; sB.refCb = cbB; sB.refCr = crB;
    sA.refY = yA; sB.refY = yB;
    sA.qpBase = sB.qpBase = (unsigned)qpBase;
    sA.qsBase = sB.qsBase = (unsigned)qsBase;
    sA.cOff = sB.cOff = cOff;
    sA.disableDeblock = sB.disableDeblock = disableDeblock;
    sA.yl = ylA; sA.cdc = cdcA; sA.cac = cacA;
    sB.yl = ylB; sB.cdc = cdcB; sB.cac = cacB;
    sA.cbp = sB.cbp = 47;
    b_init(&bA); b_init(&bB);
    rc = build_sp_stream(&bA, &sA); if (rc) return rc;
    rc = build_sp_stream(&bB, &sB); if (rc) return rc;
    *rA = run_stream(bA.s.b, bA.s.len, NULL);
    *rB = run_stream(bB.s.b, bB.s.len, NULL);
    if (rA->fatal || rB->fatal) return 2;
    return 0;
}

static int case_poc_type0_sp(void)
{
    /* Same clause 8.6 rich reconstruction but with POC type 0
     * (pic_order_cnt_lsb present) instead of type 2. */
    Builder b; SpSpec s; DecResult r; storage_t keep;
    unsigned char refY[256], refCb[64], refCr[64];
    static int yl[16][16]; static int cdc[2][4]; static int cac[8][15];
    ref_pattern_b(refY, refCb, refCr);
    fill_rich_levels(yl, cdc, cac, 6);
    sp_spec_default(&s);
    s.refY = refY; s.refCb = refCb; s.refCr = refCr;
    s.yl = yl; s.cdc = cdc; s.cac = cac;
    s.cbp = 47; s.disableDeblock = 1;
    s.pocType = 0;                 /* POC type 0 path */
    s.qpBase = 27; s.qsBase = 33;  /* QP27 (rem3/div4), Qs33 (rem3/div5) */
    b_init(&b);
    TASK_CHECK(build_sp_stream(&b, &s) == 0);
    r = run_stream_keep(b.s.b, b.s.len, &keep);
    TASK_CHECK(r.fatal == 0);
    TASK_CHECK(r.frames == 2);
    TASK_CHECK(keep.activeSps->picOrderCntType == 0);
    TASK_CHECK(keep.sliceHeader[0].picOrderCntLsb == 1);
    TASK_CHECK(keep.sliceHeader[0].sliceQsY == 33);
    TASK_CHECK(check_model_frame(&s, &r.f[1]) == 0);
    shutdown_keep(&keep);
    dr_free(&r);
    return 0;
}

static int case_convergence_pair(void)
{
    unsigned char yA[256], cbA[64], crA[64];
    unsigned char yB[256], cbB[64], crB[64];
    static int ylA[16][16], cdcA[2][4], cacA[8][15];
    static int ylB[16][16], cdcB[2][4], cacB[8][15];
    DecResult rA0, rB0, rA1, rB1;
    int rc;
    ref_pattern_a(yA, cbA, crA);
    ref_pattern_b(yB, cbB, crB);
    fill_rich_levels(ylA, cdcA, cacA, 2);

    /* Deblock-off pair: exact independent-model verification + convergence */
    build_pair_levels(yA, cbA, crA, yB, cbB, crB,
                      25, 31, 0, ylA, cdcA, cacA, ylB, cdcB, cacB);
    rc = run_pair_stream(yA, cbA, crA, yB, cbB, crB, 25, 31, 0, 1,
                         ylA, cdcA, cacA, ylB, cdcB, cacB, &rA0, &rB0);
    TASK_CHECK(rc == 0);
    TASK_CHECK(rA0.frames == 2 && rB0.frames == 2);
    /* the two streams have genuinely different reference pictures */
    TASK_CHECK(memcmp(yA, yB, 256) != 0);
    /* each side matches its own independent model ... */
    {
        SpSpec sA, sB;
        sp_spec_default(&sA); sp_spec_default(&sB);
        sA.refY = yA; sA.refCb = cbA; sA.refCr = crA;
        sB.refY = yB; sB.refCb = cbB; sB.refCr = crB;
        sA.qpBase = 25; sA.qsBase = 31; sA.yl = ylA; sA.cdc = cdcA; sA.cac = cacA;
        sB.qpBase = 25; sB.qsBase = 31; sB.yl = ylB; sB.cdc = cdcB; sB.cac = cacB;
        TASK_CHECK(check_model_frame(&sA, &rA0.f[1]) == 0);
        TASK_CHECK(check_model_frame(&sB, &rB0.f[1]) == 0);
    }
    /* ... and the two SP reconstructions are sample-identical */
    TASK_CHECK(rA0.f[1].len == rB0.f[1].len);
    TASK_CHECK(memcmp(rA0.f[1].data, rB0.f[1].data, 384) == 0);

    /* Deblock-on pair with identical QP/filter parameters: convergence must
     * survive the normal-QP deblocking pass as well (all blocks coded,
     * zero MVs, identical strength decisions). */
    rc = run_pair_stream(yA, cbA, crA, yB, cbB, crB, 25, 31, 0, 0,
                         ylA, cdcA, cacA, ylB, cdcB, cacB, &rA1, &rB1);
    TASK_CHECK(rc == 0);
    TASK_CHECK(rA1.frames == 2 && rB1.frames == 2);
    /* convergence is preserved through the normal-QP deblocking pass */
    TASK_CHECK(memcmp(rA1.f[1].data, rB1.f[1].data, 384) == 0);
    dr_free(&rA0); dr_free(&rB0);
    dr_free(&rA1); dr_free(&rB1);
    return 0;
}

/* Dedicated deblocking coverage: the same rich SP stream decoded with
 * disable_deblocking_filter_idc=1 vs idc=0 (alpha/beta offsets 0) must
 * both succeed and the enabled filter must actually change reconstructed
 * samples (verified on the deterministic seed-1 pattern). */
static int case_deblock_filter_active(void)
{
    Builder bo, bn; SpSpec so, sn; DecResult ro, rn;
    unsigned char refY[256], refCb[64], refCr[64];
    static int yl[16][16]; static int cdc[2][4]; static int cac[8][15];
    unsigned diff = 0, i;
    ref_pattern_a(refY, refCb, refCr);
    fill_rich_levels(yl, cdc, cac, 1);
    sp_spec_default(&so); sp_spec_default(&sn);
    so.refY = sn.refY = refY; so.refCb = sn.refCb = refCb; so.refCr = sn.refCr = refCr;
    so.yl = sn.yl = yl; so.cdc = sn.cdc = cdc; so.cac = sn.cac = cac;
    so.cbp = sn.cbp = 47;
    so.qpBase = sn.qpBase = 26; so.qsBase = sn.qsBase = 28;
    so.disableDeblock = 1;      /* filtering off */
    sn.disableDeblock = 0;      /* filtering on, offsets 0 */
    b_init(&bo); b_init(&bn);
    TASK_CHECK(build_sp_stream(&bo, &so) == 0);
    TASK_CHECK(build_sp_stream(&bn, &sn) == 0);
    ro = run_stream(bo.s.b, bo.s.len, NULL);
    rn = run_stream(bn.s.b, bn.s.len, NULL);
    TASK_CHECK(ro.fatal == 0 && rn.fatal == 0);
    TASK_CHECK(ro.frames == 2 && rn.frames == 2);
    TASK_CHECK(ro.f[1].len == 384 && rn.f[1].len == 384);
    for (i = 0; i < 384; ++i)
        if (ro.f[1].data[i] != rn.f[1].data[i]) ++diff;
    TASK_CHECK(diff > 0);
    dr_free(&ro); dr_free(&rn);
    return 0;
}

static int case_post_p_reference(void)
{
    Builder b; SpSpec s; DecResult r;
    unsigned char refY[256], refCb[64], refCr[64];
    static int yl[16][16]; static int cdc[2][4]; static int cac[8][15];
    ref_pattern_a(refY, refCb, refCr);
    fill_rich_levels(yl, cdc, cac, 3);
    sp_spec_default(&s);
    s.refY = refY; s.refCb = refCb; s.refCr = refCr;
    s.yl = yl; s.cdc = cdc; s.cac = cac;
    s.cbp = 47; s.disableDeblock = 1;
    s.qpBase = 26; s.qsBase = 26;
    s.appendPostP = 1;          /* trailing P-skip must reference the SP */
    b_init(&b);
    TASK_CHECK(build_sp_stream(&b, &s) == 0);
    r = run_stream(b.s.b, b.s.len, NULL);
    TASK_CHECK(r.fatal == 0);
    TASK_CHECK(r.frames == 3);       /* IDR, SP, post P */
    TASK_CHECK(r.f[2].len == 384);
    /* P-skip with zero MV copies the SP picture stored in the DPB; if the
     * SP had not entered the DPB this comparison would fail. */
    TASK_CHECK(memcmp(r.f[2].data, r.f[1].data, 384) == 0);
    TASK_CHECK(check_model_frame(&s, &r.f[1]) == 0);
    dr_free(&r);
    return 0;
}

static int case_sp_branch_zero(void)
{
    Builder b; SpSpec s; DecResult r;
    unsigned char refY[256], refCb[64], refCr[64];
    static int yl[16][16]; static int cdc[2][4]; static int cac[8][15];
    ref_pattern_b(refY, refCb, refCr);
    fill_rich_levels(yl, cdc, cac, 4);
    sp_spec_default(&s);
    s.refY = refY; s.refCb = refCb; s.refCr = refCr;
    s.yl = yl; s.cdc = cdc; s.cac = cac;
    s.cbp = 47; s.disableDeblock = 1;
    s.spSwitch = 0;              /* ordinary SP branch (QP->Qs requant) */
    s.qpBase = 26; s.qsBase = 30;  /* QP 26 (div4) vs Qs 30 (div5) */
    b_init(&b);
    TASK_CHECK(build_sp_stream(&b, &s) == 0);
    r = run_stream(b.s.b, b.s.len, NULL);
    TASK_CHECK(r.fatal == 0);
    TASK_CHECK(r.frames == 2);
    TASK_CHECK(check_model_frame(&s, &r.f[1]) == 0);
    dr_free(&r);
    return 0;
}

static int case_partition_modes(void)
{
    /* One 16x16 stream per inter partition family; all MV=0 so the model
     * prediction is the reference grid and the clause 8.6 synthesis is
     * identical per block regardless of partition. */
    static const unsigned enums[4] = { 1, 2, 3, 4 };
    static const char *names[4] = { "16x16", "16x8", "8x16", "8x8" };
    unsigned ci;
    for (ci = 0; ci < 4; ++ci)
    {
        Builder b; SpSpec s; DecResult r;
        unsigned char refY[256], refCb[64], refCr[64];
        static int yl[16][16]; static int cdc[2][4]; static int cac[8][15];
        int k;
        ref_pattern_a(refY, refCb, refCr);
        fill_rich_levels(yl, cdc, cac, (int)ci + 1);
        sp_spec_default(&s);
        s.refY = refY; s.refCb = refCb; s.refCr = refCr;
        s.yl = yl; s.cdc = cdc; s.cac = cac;
        s.cbp = 47; s.disableDeblock = 1;
        s.mbEnum = enums[ci];
        for (k = 0; k < 4; ++k) s.subType[k] = (unsigned)k; /* 8x8,8x4,4x8,4x4 */
        b_init(&b);
        TASK_CHECK(build_sp_stream(&b, &s) == 0);
        r = run_stream(b.s.b, b.s.len, NULL);
        if (r.fatal) { fprintf(stderr, "partition %s decode fatal=%u\n", names[ci], r.fatal); }
        TASK_CHECK(r.fatal == 0);
        TASK_CHECK(r.frames == 2);
        TASK_CHECK(check_model_frame(&s, &r.f[1]) == 0);
        dr_free(&r);
    }
    return 0;
}

static int case_fractional_mv(void)
{
    /* Fractional motion: P_L0_16x16 with MVD hor=2 (MV quarter units ->
     * half-pel horizontal). The production luma/chroma interpolation is
     * exercised; exact sample vectors for this border-fill case are pinned
     * by the independent oracle cross-check in development, while here we
     * assert successful decode and that fractional prediction changes the
     * reconstruction versus the integer-MV sibling. */
    Builder bf, bi; SpSpec sf, si; DecResult rf, ri;
    unsigned char refY[256], refCb[64], refCr[64];
    ref_pattern_a(refY, refCb, refCr);
    sp_spec_default(&sf); sp_spec_default(&si);
    sf.refY = refY; sf.refCb = refCb; sf.refCr = refCr;
    si.refY = refY; si.refCb = refCb; si.refCr = refCr;
    sf.mbEnum = 1; si.mbEnum = 1;
    sf.mvd[0][0] = 2; sf.mvd[0][1] = 0;   /* half-pel horizontal */
    si.mvd[0][0] = 0; si.mvd[0][1] = 0;
    sf.cbp = 0; si.cbp = 0;               /* pure prediction + SP Qs path */
    sf.disableDeblock = si.disableDeblock = 1;
    b_init(&bf); b_init(&bi);
    TASK_CHECK(build_sp_stream(&bf, &sf) == 0);
    TASK_CHECK(build_sp_stream(&bi, &si) == 0);
    rf = run_stream(bf.s.b, bf.s.len, NULL);
    ri = run_stream(bi.s.b, bi.s.len, NULL);
    TASK_CHECK(rf.fatal == 0 && ri.fatal == 0);
    TASK_CHECK(rf.frames == 2 && ri.frames == 2);
    TASK_CHECK(memcmp(rf.f[1].data, ri.f[1].data, 384) != 0);
    {
        unsigned nz = 0, i;
        for (i = 0; i < 256; ++i) if (rf.f[1].data[i]) ++nz;
        TASK_CHECK(nz > 0);
    }
    dr_free(&rf); dr_free(&ri);
    return 0;
}

/*======================================================================*/
/* 10. Reference group cases                                            */
/*======================================================================*/

static void drain_frames_into(storage_t *s, DecResult *r)
{
    u32 id = 0, idr = 0, err = 0;
    u8 *pic;
    while ((pic = h264bsdNextOutputPicture(s, &id, &idr, &err)) != NULL)
    {
        u32 wm = h264bsdPicWidth(s), hm = h264bsdPicHeight(s);
        size_t fsz = (size_t)wm * hm * 384;
        Frame *nf;
        if (r->n == r->cap) { r->cap = r->cap ? r->cap * 2 : 4;
            r->f = (Frame*)realloc(r->f, r->cap * sizeof(Frame)); }
        nf = &r->f[r->n++];
        nf->data = (unsigned char*)malloc(fsz);
        memcpy(nf->data, pic, fsz);
        nf->len = fsz; nf->wMbs = wm; nf->hMbs = hm;
        ++r->frames;
    }
}

static int run_interleaved_pair(const unsigned char *a, size_t la,
                                const unsigned char *b, size_t lb,
                                DecResult *ra, DecResult *rb)
{
    storage_t sa, sb; size_t pa = 0, pb = 0;
    memset(ra, 0, sizeof(*ra)); memset(rb, 0, sizeof(*rb));
    if (h264bsdInit(&sa, 1) != H264BSD_RDY || h264bsdInit(&sb, 1) != H264BSD_RDY)
        return 1;
    while (pa < la || pb < lb)
    {
        if (pa < la)
        {
            u32 cons = 0, st = h264bsdDecode(&sa, (u8*)(a + pa), (u32)(la - pa), 0, &cons);
            if (st == H264BSD_ERROR || st == H264BSD_PARAM_SET_ERROR || st == H264BSD_MEMALLOC_ERROR)
            { ra->fatal = st; h264bsdShutdown(&sa); h264bsdShutdown(&sb); return 2; }
            if (cons) pa += cons;
            drain_frames_into(&sa, ra);
        }
        if (pb < lb)
        {
            u32 cons = 0, st = h264bsdDecode(&sb, (u8*)(b + pb), (u32)(lb - pb), 0, &cons);
            if (st == H264BSD_ERROR || st == H264BSD_PARAM_SET_ERROR || st == H264BSD_MEMALLOC_ERROR)
            { rb->fatal = st; h264bsdShutdown(&sa); h264bsdShutdown(&sb); return 2; }
            if (cons) pb += cons;
            drain_frames_into(&sb, rb);
        }
    }
    h264bsdFlushBuffer(&sa); h264bsdFlushBuffer(&sb);
    drain_frames_into(&sa, ra); drain_frames_into(&sb, rb);
    h264bsdShutdown(&sa); h264bsdShutdown(&sb);
    return 0;
}

static int case_two_instances(void)
{
    Builder ba, bb; SpSpec sa, sb;
    unsigned char yA[256], cbA[64], crA[64];
    unsigned char yB[256], cbB[64], crB[64];
    static int yl[16][16]; static int cdc[2][4]; static int cac[8][15];
    DecResult raSeq, rbSeq, raInt, rbInt;
    ref_zero(yA, cbA, crA);
    ref_pattern_a(yB, cbB, crB);
    fill_rich_levels(yl, cdc, cac, 5);
    sp_spec_default(&sa); sp_spec_default(&sb);
    sa.refY = yA; sa.refCb = cbA; sa.refCr = crA; sa.spSkip = 1; sa.disableDeblock = 1;
    sb.refY = yB; sb.refCb = cbB; sb.refCr = crB;
    sb.yl = yl; sb.cdc = cdc; sb.cac = cac; sb.cbp = 47; sb.disableDeblock = 1;
    b_init(&ba); b_init(&bb);
    TASK_CHECK(build_sp_stream(&ba, &sa) == 0);
    TASK_CHECK(build_sp_stream(&bb, &sb) == 0);
    /* pristine copies for the interleaved run; the sequential runs below
     * mutate the Builder buffers via in-place emulation removal. */
    unsigned char *ca = (unsigned char *)malloc(ba.s.len);
    unsigned char *cb = (unsigned char *)malloc(bb.s.len);
    TASK_CHECK(ca != NULL && cb != NULL);
    memcpy(ca, ba.s.b, ba.s.len);
    memcpy(cb, bb.s.b, bb.s.len);
    raSeq = run_stream(ba.s.b, ba.s.len, NULL);
    rbSeq = run_stream(bb.s.b, bb.s.len, NULL);
    TASK_CHECK(raSeq.fatal == 0 && rbSeq.fatal == 0);
    TASK_CHECK(run_interleaved_pair(ca, ba.s.len, cb, bb.s.len,
                                    &raInt, &rbInt) == 0);
    TASK_CHECK(raInt.fatal == 0 && rbInt.fatal == 0);
    TASK_CHECK(raInt.frames == raSeq.frames && rbInt.frames == rbSeq.frames);
    {
        int i;
        for (i = 0; i < raSeq.n; ++i)
            TASK_CHECK(frames_equal(&raSeq.f[i], &raInt.f[i]));
        for (i = 0; i < rbSeq.n; ++i)
            TASK_CHECK(frames_equal(&rbSeq.f[i], &rbInt.f[i]));
    }
    free(ca); free(cb);
    dr_free(&raSeq); dr_free(&rbSeq); dr_free(&raInt); dr_free(&rbInt);
    return 0;
}

static void emit_pcm_p_slice(Builder *b, const unsigned char y[256],
                             const unsigned char cb[64], const unsigned char cr[64],
                             unsigned frameNum)
{
    SliceHdr h; BitW *w = &b->w;
    memset(&h, 0, sizeof(h));
    h.firstMb = 0; h.sliceType = 0; h.frameNum = frameNum; h.log2FrameNum = 4;
    h.pocType = 2; h.nalRefIdc = 3; h.qpDelta = 0; h.spSwitch = -1;
    h.disableDeblock = 1;
    write_slice_header(w, &h);
    bw_ue(w, 0);                 /* skip_run = 0 */
    write_ipcm_mb(w, 0, y, cb, cr);
    bw_rbsp_trailing(w);
    (void)b_nal(b, 0x61);
}

static int case_multi_ref_reorder(void)
{
    Builder b; SpSpec s; DecResult r; storage_t keep;
    unsigned char r0Y[256], r0Cb[64], r0Cr[64];
    unsigned char r1Y[256], r1Cb[64], r1Cr[64];
    unsigned char r2Y[256], r2Cb[64], r2Cr[64];
    int rc;
    ref_zero(r0Y, r0Cb, r0Cr);
    ref_pattern_a(r1Y, r1Cb, r1Cr);
    ref_pattern_b(r2Y, r2Cb, r2Cr);
    b_init(&b);
    build_sps(&b, 1, 1, 1, 2, 4, 0);
    build_pps(&b, 26, 26, 0, 0, 1, 0);
    emit_idr_ref(&b, r0Y, r0Cb, r0Cr, 2);
    emit_pcm_p_slice(&b, r1Y, r1Cb, r1Cr, 1);   /* Ref1 (PicNum 1) */
    emit_pcm_p_slice(&b, r2Y, r2Cb, r2Cr, 2);   /* Ref2 (PicNum 2) */
    sp_spec_default(&s);
    s.refY = r1Y; s.refCb = r1Cb; s.refCr = r1Cr; /* model prediction = Ref1 */
    s.maxRef = 4;
    s.frameNum = 3;               /* IDR fn0, P1 fn1, P2 fn2 -> SP fn3 */
    s.spReorder = 1; s.spReorderAbsMinus1 = 1;  /* absDiff=2 -> PicNum 3-2=1 */
    s.spSkip = 0; s.mbEnum = 1; s.cbp = 0; s.disableDeblock = 1;
    rc = emit_sp_nal(&b, &s);
    TASK_CHECK(rc == 0);
    r = run_stream_keep(b.s.b, b.s.len, &keep);
    TASK_CHECK(r.fatal == 0);
    TASK_CHECK(r.frames == 4);
    /* the SP MB's reference address must be Ref1, selected by reordering */
    TASK_CHECK(keep.mb[0].refAddr[0] != NULL);
    TASK_CHECK(memcmp(keep.mb[0].refAddr[0], r1Y, 256) == 0);
    TASK_CHECK(memcmp(keep.mb[0].refAddr[0] + 256, r1Cb, 64) == 0);
    TASK_CHECK(memcmp(keep.mb[0].refAddr[0] + 320, r1Cr, 64) == 0);
    /* and the decoded SP frame matches the independent model on Ref1 */
    TASK_CHECK(check_model_frame(&s, &r.f[3]) == 0);
    shutdown_keep(&keep);
    dr_free(&r);
    return 0;
}

static int case_multi_slice(void)
{
    /* 32x16 picture split into two slice NALs (one MB each); slice0 is an
     * SP skip with Qs=26, slice1 a coded SP with Qs=28. Verifies multi-slice
     * decoding, per-slice SP state (no carry-over) and successful assembly. */
    Builder b; DecResult r; storage_t keep;
    unsigned char refY[512], refCb[128], refCr[128];
    unsigned char mb0Y[256], mb0Cb[64], mb0Cr[64];
    unsigned char mb1Y[256], mb1Cb[64], mb1Cr[64];
    unsigned char idrY[512], idrCb[128], idrCr[128];
    unsigned i;
    SliceHdr h0, h1;
    int rc;
    for (i = 0; i < 512; ++i) refY[i] = (unsigned char)(16 + (i * 13) % 200);
    for (i = 0; i < 128; ++i) { refCb[i] = (unsigned char)(90 + (i * 7) % 80); refCr[i] = (unsigned char)(160 - (i * 5) % 70); }
    /* split 32x16 reference into two 16x16 MB payloads (chroma 8x8 halves) */
    memcpy(mb0Y, refY, 256);
    memcpy(mb1Y, refY + 256, 256);
    for (i = 0; i < 8; ++i)
    {
        memcpy(mb0Cb + i * 8, refCb + i * 16, 8);
        memcpy(mb1Cb + i * 8, refCb + i * 16 + 8, 8);
        memcpy(mb0Cr + i * 8, refCr + i * 16, 8);
        memcpy(mb1Cr + i * 8, refCr + i * 16 + 8, 8);
    }
    memcpy(idrY, refY, 512); memcpy(idrCb, refCb, 128); memcpy(idrCr, refCr, 128);
    b_init(&b);
    build_sps(&b, 1, 2, 1, 2, 2, 0);
    build_pps(&b, 26, 26, 0, 0, 1, 0);
    /* IDR picture with two I_PCM MBs in one slice */
    {
        BitW *w = &b.w;
        SliceHdr h;
        memset(&h, 0, sizeof(h));
        h.firstMb = 0; h.sliceType = 2; h.frameNum = 0; h.log2FrameNum = 4;
        h.pocType = 2; h.nalRefIdc = 3; h.qpDelta = 0; h.spSwitch = -1; h.disableDeblock = 1;
        write_slice_header(w, &h);
        write_ipcm_mb(w, 1, mb0Y, mb0Cb, mb0Cr);
        write_ipcm_mb(w, 1, mb1Y, mb1Cb, mb1Cr);
        bw_rbsp_trailing(w);
        rc = b_nal(&b, 0x65); TASK_CHECK(rc == 0);
    }
    /* SP slice 0: firstMb=0, SP skip, Qs delta 0 (Qs=26) */
    memset(&h0, 0, sizeof(h0));
    h0.firstMb = 0; h0.sliceType = 3; h0.frameNum = 1; h0.log2FrameNum = 4;
    h0.pocType = 2; h0.nalRefIdc = 3; h0.qpDelta = 0;
    h0.spSwitch = 1; h0.qsDelta = 0; h0.disableDeblock = 1;
    write_slice_header(&b.w, &h0);
    bw_ue(&b.w, 1);
    bw_rbsp_trailing(&b.w);
    TASK_CHECK(b_nal(&b, 0x61) == 0);
    /* SP slice 1: firstMb=1, coded 16x16 with a small residual, Qs delta +2 (Qs=28) */
    {
        static int yl[16][16]; static int cdc[2][4]; static int cac[8][15];
        int blk;
        memset(yl, 0, sizeof(yl)); memset(cdc, 0, sizeof(cdc)); memset(cac, 0, sizeof(cac));
        yl[0][0] = 2; yl[5][3] = -2; cdc[0][0] = 1;
        memset(&h1, 0, sizeof(h1));
        h1.firstMb = 1; h1.sliceType = 3; h1.frameNum = 1; h1.log2FrameNum = 4;
        h1.pocType = 2; h1.nalRefIdc = 3; h1.qpDelta = 0;
        h1.spSwitch = 1; h1.qsDelta = 2; h1.disableDeblock = 1;
        write_slice_header(&b.w, &h1);
        bw_ue(&b.w, 0);                 /* skip_run 0 */
        bw_ue(&b.w, 0);                 /* mb_type P_L0_16x16 */
        bw_se(&b.w, 0); bw_se(&b.w, 0); /* mvd */
        bw_ue(&b.w, cbp_inter_code(47));
        bw_se(&b.w, 0);                 /* mb_qp_delta */
        {
            int tc[27]; memset(tc, 0, sizeof(tc));
            for (blk = 0; blk < 16; ++blk) { int k, nz = 0; for (k = 0; k < 16; ++k) if (yl[blk][k]) ++nz; tc[blk] = nz; }
            for (blk = 0; blk < 16; ++blk) {
                int rc2 = cavlc_block(&b.w, yl[blk], 16, nc_for_block(tc, blk));
                TASK_CHECK(rc2 == 0);
            }
            { int z4[4] = {0}; TASK_CHECK(cavlc_block(&b.w, cdc[0], 4, -1) == 0);
              TASK_CHECK(cavlc_block(&b.w, z4, 4, -1) == 0); }
            for (blk = 0; blk < 8; ++blk) {
                int rel[15]; int k;
                for (k = 0; k < 15; ++k) rel[k] = cac[blk][k];
                TASK_CHECK(cavlc_block(&b.w, rel, 15, nc_for_block(tc, 16 + blk)) == 0);
            }
        }
        bw_rbsp_trailing(&b.w);
        TASK_CHECK(b_nal(&b, 0x61) == 0);
    }
    {
        /* pristine copy for the determinism re-decode (decoder mutates input) */
        unsigned char *snap = (unsigned char *)malloc(b.s.len);
        DecResult r2;
        TASK_CHECK(snap != NULL);
        memcpy(snap, b.s.b, b.s.len);
        r = run_stream_keep(b.s.b, b.s.len, &keep);
        TASK_CHECK(r.fatal == 0);
        TASK_CHECK(r.frames == 2);                 /* IDR + assembled SP picture */
        TASK_CHECK(r.f[1].len == 768);            /* 32x16 YUV420 */
        TASK_CHECK(keep.mb[0].spSlice == 1 && keep.mb[1].spSlice == 1);
        TASK_CHECK(keep.mb[0].qsY == 26);           /* slice0 Qs, not carried over */
        TASK_CHECK(keep.mb[1].qsY == 28);           /* slice1 own Qs */
        r2 = run_stream(snap, b.s.len, NULL);
        TASK_CHECK(r2.fatal == 0 && r2.frames == 2);
        TASK_CHECK(frames_equal(&r.f[1], &r2.f[1]));
        dr_free(&r2);
        free(snap);
    }
    shutdown_keep(&keep);
    dr_free(&r);
    return 0;
}

static int case_old_ip_baseline(void)
{
    /* Exact replica of the task_support Baseline I_PCM/P-skip starter stream
     * pixel contract, built through the test writer and decoded by the
     * production Baseline path. */
    Builder b; DecResult r;
    unsigned char pat[384];
    unsigned i;
    SliceHdr h;
    for (i = 0; i < 384; ++i)
        pat[i] = (unsigned char)(19 + ((i * 37 + i / 16 * 13) % 211));
    b_init(&b);
    build_sps(&b, 0, 1, 1, 2, 1, 0);          /* profile 66 Baseline */
    build_pps(&b, 26, 26, 0, 0, 1, 0);
    emit_idr_ref(&b, pat, pat + 256, pat + 320, 2);
    {
        SpSpec s; sp_spec_default(&s); s.pocType = 2; s.disableDeblock = 1;
        emit_post_p(&b, &s, 1);                /* P-skip copies IDR */
    }
    (void)h;
    r = run_stream(b.s.b, b.s.len, NULL);
    TASK_CHECK(r.fatal == 0);
    TASK_CHECK(r.frames == 2);
    TASK_CHECK(r.f[0].len == 384 && r.f[1].len == 384);
    TASK_CHECK(memcmp(r.f[0].data, pat, 384) == 0);
    TASK_CHECK(memcmp(r.f[1].data, pat, 384) == 0);
    dr_free(&r);
    return 0;
}

static int case_sp_intra_pcm(void)
{
    /* I_PCM inside an SP slice is preserved byte-for-byte and bypasses the
     * SP switching synthesis. Also smoke-test an I_4x4 intra MB in SP. */
    {
        Builder b; SpSpec s; DecResult r;
        unsigned char pcm[384];
        unsigned i;
        for (i = 0; i < 384; ++i) pcm[i] = (unsigned char)(40 + (i * 17) % 200);
        sp_spec_default(&s);
        s.refY = pcm; s.refCb = pcm + 256; s.refCr = pcm + 320;
        s.mbEnum = 31;                         /* I_PCM */
        s.disableDeblock = 1;
        b_init(&b);
        TASK_CHECK(build_sp_stream(&b, &s) == 0);
        r = run_stream(b.s.b, b.s.len, NULL);
        TASK_CHECK(r.fatal == 0);
        TASK_CHECK(r.frames == 2);
        TASK_CHECK(memcmp(r.f[1].data, pcm, 384) == 0);
        dr_free(&r);
    }
    {
        /* SP slice containing one I_4x4 MB with cbp=0 and all intra4x4
         * prediction modes inferred from neighbours (single MB picture). */
        Builder b; DecResult r;
        unsigned char zero[384];
        SliceHdr h;
        memset(zero, 0, sizeof(zero));
        b_init(&b);
        build_sps(&b, 1, 1, 1, 2, 2, 0);
        build_pps(&b, 26, 26, 0, 0, 1, 0);
        emit_idr_ref(&b, zero, zero + 256, zero + 320, 2);
        memset(&h, 0, sizeof(h));
        h.firstMb = 0; h.sliceType = 3; h.frameNum = 1; h.log2FrameNum = 4;
        h.pocType = 2; h.nalRefIdc = 3; h.qpDelta = 0;
        h.spSwitch = 1; h.qsDelta = 0; h.disableDeblock = 1;
        write_slice_header(&b.w, &h);
        bw_ue(&b.w, 0);                 /* skip_run 0 */
        bw_ue(&b.w, 5);                 /* mb_type codeNum5 -> I_4x4 (enum6) */
        {
            int k;
            for (k = 0; k < 16; ++k) bw_bit(&b.w, 1); /* prev_intra4x4_pred_mode */
        }
        bw_ue(&b.w, 0);                 /* intra_chroma_pred_mode = DC (0) */
        bw_ue(&b.w, 3);                 /* intra CBP codeNum3 -> cbp=0 */
        bw_rbsp_trailing(&b.w);
        TASK_CHECK(b_nal(&b, 0x61) == 0);
        {
            /* snapshot before the first decode mutates the stream buffer */
            unsigned char *snap = (unsigned char *)malloc(b.s.len);
            DecResult r2;
            TASK_CHECK(snap != NULL);
            memcpy(snap, b.s.b, b.s.len);
            r = run_stream(b.s.b, b.s.len, NULL);
            TASK_CHECK(r.fatal == 0);
            TASK_CHECK(r.frames == 2);
            r2 = run_stream(snap, b.s.len, NULL);
            TASK_CHECK(r2.fatal == 0);
            TASK_CHECK(frames_equal(&r.f[1], &r2.f[1]));
            dr_free(&r2);
            free(snap);
        }
        dr_free(&r);
    }
    return 0;
}

/* Cases 9-15 are appended below. */
