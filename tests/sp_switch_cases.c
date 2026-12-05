/*
 * tests/sp_switch_cases.c — H.264 SP (switching P) slice regression for
 * the h264bsd native C path.
 *
 * The small Annex-B streams are generated here with a C bit writer and a
 * self-contained CAVLC encoder. Expected pixels come from an independent
 * integer model of H.264 clause 8.6 (SP synthesis), the motion
 * compensation filters and the deblocking process; production transform
 * functions are never used to generate expectations.
 *
 * The file is compiled together with task_support/driver.c (which owns
 * main and task_check). A development dump main is available with
 * -DSP_DEV_MAIN for cross-checking the generated streams with an external
 * reference decoder; it is not part of the run.sh target build.
 */

#include "task_support/check.h"
#include "h264bsd_decoder.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Embedded exact CAVLC code tables (generated from the
 * h264bsd VLC tables; see task support tooling). */
/* Auto-generated exact CAVLC code tables for tests/sp_switch_cases.c. */
static const unsigned short tzCode[16][16][2] = {
  [ 0] = {{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0}},
  [ 1] = {{1,1},{3,3},{2,3},{3,4},{2,4},{3,5},{2,5},{3,6},{2,6},{3,7},{2,7},{3,8},{2,8},{3,9},{2,9},{1,9}},
  [ 2] = {{7,3},{6,3},{5,3},{4,3},{3,3},{5,4},{4,4},{3,4},{2,4},{3,5},{2,5},{3,6},{2,6},{1,6},{0,6},{0,0}},
  [ 3] = {{5,4},{7,3},{6,3},{5,3},{4,4},{3,4},{4,3},{3,3},{2,4},{3,5},{2,5},{1,6},{1,5},{0,6},{0,0},{0,0}},
  [ 4] = {{3,5},{7,3},{5,4},{4,4},{6,3},{5,3},{4,3},{3,4},{3,3},{2,4},{2,5},{1,5},{0,5},{0,0},{0,0},{0,0}},
  [ 5] = {{5,4},{4,4},{3,4},{7,3},{6,3},{5,3},{4,3},{3,3},{2,4},{1,5},{1,4},{0,5},{0,0},{0,0},{0,0},{0,0}},
  [ 6] = {{1,6},{1,5},{7,3},{6,3},{5,3},{4,3},{3,3},{2,3},{1,4},{1,3},{0,6},{0,0},{0,0},{0,0},{0,0},{0,0}},
  [ 7] = {{1,6},{1,5},{5,3},{4,3},{3,3},{3,2},{2,3},{1,4},{1,3},{0,6},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0}},
  [ 8] = {{1,6},{1,4},{1,5},{3,3},{3,2},{2,2},{2,3},{1,3},{0,6},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0}},
  [ 9] = {{1,6},{0,6},{1,4},{3,2},{2,2},{1,3},{1,2},{1,5},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0}},
  [10] = {{1,5},{0,5},{1,3},{3,2},{2,2},{1,2},{1,4},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0}},
  [11] = {{0,4},{1,4},{1,3},{2,3},{1,1},{3,3},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0}},
  [12] = {{0,4},{1,4},{1,2},{1,1},{1,3},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0}},
  [13] = {{0,3},{1,3},{1,1},{1,2},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0}},
  [14] = {{0,2},{1,2},{1,1},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0}},
  [15] = {{0,1},{1,1},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0}},
};
static const unsigned short rbCode[16][16][2] = {
  [ 0] = {{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0}},
  [ 1] = {{1,1},{0,1},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0}},
  [ 2] = {{1,1},{1,2},{0,2},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0}},
  [ 3] = {{3,2},{2,2},{1,2},{0,2},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0}},
  [ 4] = {{3,2},{2,2},{1,2},{1,3},{0,3},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0}},
  [ 5] = {{3,2},{2,2},{3,3},{2,3},{1,3},{0,3},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0}},
  [ 6] = {{3,2},{0,3},{1,3},{3,3},{2,3},{5,3},{4,3},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0}},
  [ 7] = {{7,3},{6,3},{5,3},{4,3},{3,3},{2,3},{1,3},{1,4},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0}},
  [ 8] = {{7,3},{6,3},{5,3},{4,3},{3,3},{2,3},{1,3},{1,4},{1,5},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0}},
  [ 9] = {{7,3},{6,3},{5,3},{4,3},{3,3},{2,3},{1,3},{1,4},{1,5},{1,6},{0,0},{0,0},{0,0},{0,0},{0,0},{0,0}},
  [10] = {{7,3},{6,3},{5,3},{4,3},{3,3},{2,3},{1,3},{1,4},{1,5},{1,6},{1,7},{0,0},{0,0},{0,0},{0,0},{0,0}},
  [11] = {{7,3},{6,3},{5,3},{4,3},{3,3},{2,3},{1,3},{1,4},{1,5},{1,6},{1,7},{1,8},{0,0},{0,0},{0,0},{0,0}},
  [12] = {{7,3},{6,3},{5,3},{4,3},{3,3},{2,3},{1,3},{1,4},{1,5},{1,6},{1,7},{1,8},{1,9},{0,0},{0,0},{0,0}},
  [13] = {{7,3},{6,3},{5,3},{4,3},{3,3},{2,3},{1,3},{1,4},{1,5},{1,6},{1,7},{1,8},{1,9},{1,10},{0,0},{0,0}},
  [14] = {{7,3},{6,3},{5,3},{4,3},{3,3},{2,3},{1,3},{1,4},{1,5},{1,6},{1,7},{1,8},{1,9},{1,10},{1,11},{0,0}},
  [15] = {{7,3},{6,3},{5,3},{4,3},{3,3},{2,3},{1,3},{1,4},{1,5},{1,6},{1,7},{1,8},{1,9},{1,10},{1,11},{0,0}},
};
/* ctCode[class][T][T1] = {code,len}; class 0=chromaDC,1=nC<2,2=nC<4,3=nC<8,4=nC>=8 */
static const unsigned short ctCode[5][17][4][2] = {
  /* class 0 DC (nc=-1) */
  [0][ 0] = {{1,2},{0,0},{0,0},{0,0}},
  [0][ 1] = {{7,6},{1,1},{0,0},{0,0}},
  [0][ 2] = {{4,6},{6,6},{1,3},{0,0}},
  [0][ 3] = {{3,6},{3,7},{2,7},{5,6}},
  [0][ 4] = {{2,6},{3,8},{2,8},{0,7}},
  [0][ 5] = {{0,0},{0,0},{0,0},{0,0}},
  [0][ 6] = {{0,0},{0,0},{0,0},{0,0}},
  [0][ 7] = {{0,0},{0,0},{0,0},{0,0}},
  [0][ 8] = {{0,0},{0,0},{0,0},{0,0}},
  [0][ 9] = {{0,0},{0,0},{0,0},{0,0}},
  [0][10] = {{0,0},{0,0},{0,0},{0,0}},
  [0][11] = {{0,0},{0,0},{0,0},{0,0}},
  [0][12] = {{0,0},{0,0},{0,0},{0,0}},
  [0][13] = {{0,0},{0,0},{0,0},{0,0}},
  [0][14] = {{0,0},{0,0},{0,0},{0,0}},
  [0][15] = {{0,0},{0,0},{0,0},{0,0}},
  [0][16] = {{0,0},{0,0},{0,0},{0,0}},
  /* class 1 nC0-1 (nc=0) */
  [1][ 0] = {{1,1},{0,0},{0,0},{0,0}},
  [1][ 1] = {{5,6},{1,2},{0,0},{0,0}},
  [1][ 2] = {{7,8},{4,6},{1,3},{0,0}},
  [1][ 3] = {{7,9},{6,8},{5,7},{3,5}},
  [1][ 4] = {{7,10},{6,9},{5,8},{3,6}},
  [1][ 5] = {{7,11},{6,10},{5,9},{4,7}},
  [1][ 6] = {{15,13},{6,11},{5,10},{4,8}},
  [1][ 7] = {{11,13},{14,13},{5,11},{4,9}},
  [1][ 8] = {{8,13},{10,13},{13,13},{4,10}},
  [1][ 9] = {{15,14},{14,14},{9,13},{4,11}},
  [1][10] = {{11,14},{10,14},{13,14},{12,13}},
  [1][11] = {{15,15},{14,15},{9,14},{12,14}},
  [1][12] = {{11,15},{10,15},{13,15},{8,14}},
  [1][13] = {{15,16},{1,15},{9,15},{12,15}},
  [1][14] = {{11,16},{14,16},{13,16},{8,15}},
  [1][15] = {{7,16},{10,16},{9,16},{12,16}},
  [1][16] = {{4,16},{6,16},{5,16},{8,16}},
  /* class 2 nC2-3 (nc=2) */
  [2][ 0] = {{3,2},{0,0},{0,0},{0,0}},
  [2][ 1] = {{11,6},{2,2},{0,0},{0,0}},
  [2][ 2] = {{7,6},{7,5},{3,3},{0,0}},
  [2][ 3] = {{7,7},{10,6},{9,6},{5,4}},
  [2][ 4] = {{7,8},{6,6},{5,6},{4,4}},
  [2][ 5] = {{4,8},{6,7},{5,7},{6,5}},
  [2][ 6] = {{7,9},{6,8},{5,8},{8,6}},
  [2][ 7] = {{15,11},{6,9},{5,9},{4,6}},
  [2][ 8] = {{11,11},{14,11},{13,11},{4,7}},
  [2][ 9] = {{15,12},{10,11},{9,11},{4,9}},
  [2][10] = {{11,12},{14,12},{13,12},{12,11}},
  [2][11] = {{8,12},{10,12},{9,12},{8,11}},
  [2][12] = {{15,13},{14,13},{13,13},{12,12}},
  [2][13] = {{11,13},{10,13},{9,13},{12,13}},
  [2][14] = {{7,13},{11,14},{6,13},{8,13}},
  [2][15] = {{9,14},{8,14},{10,14},{1,13}},
  [2][16] = {{7,14},{6,14},{5,14},{4,14}},
  /* class 3 nC4-7 (nc=4) */
  [3][ 0] = {{15,4},{0,0},{0,0},{0,0}},
  [3][ 1] = {{15,6},{14,4},{0,0},{0,0}},
  [3][ 2] = {{11,6},{15,5},{13,4},{0,0}},
  [3][ 3] = {{8,6},{12,5},{14,5},{12,4}},
  [3][ 4] = {{15,7},{10,5},{11,5},{11,4}},
  [3][ 5] = {{11,7},{8,5},{9,5},{10,4}},
  [3][ 6] = {{9,7},{14,6},{13,6},{9,4}},
  [3][ 7] = {{8,7},{10,6},{9,6},{8,4}},
  [3][ 8] = {{15,8},{14,7},{13,7},{13,5}},
  [3][ 9] = {{11,8},{14,8},{10,7},{12,6}},
  [3][10] = {{15,9},{10,8},{13,8},{12,7}},
  [3][11] = {{11,9},{14,9},{9,8},{12,8}},
  [3][12] = {{8,9},{10,9},{13,9},{8,8}},
  [3][13] = {{13,10},{7,9},{9,9},{12,9}},
  [3][14] = {{9,10},{12,10},{11,10},{10,10}},
  [3][15] = {{5,10},{8,10},{7,10},{6,10}},
  [3][16] = {{1,10},{4,10},{3,10},{2,10}},
  /* class 4 nC8-16 (nc=8) */
  [4][ 0] = {{3,6},{0,0},{0,0},{0,0}},
  [4][ 1] = {{0,6},{1,6},{0,0},{0,0}},
  [4][ 2] = {{4,6},{5,6},{6,6},{0,0}},
  [4][ 3] = {{8,6},{9,6},{10,6},{11,6}},
  [4][ 4] = {{12,6},{13,6},{14,6},{15,6}},
  [4][ 5] = {{16,6},{17,6},{18,6},{19,6}},
  [4][ 6] = {{20,6},{21,6},{22,6},{23,6}},
  [4][ 7] = {{24,6},{25,6},{26,6},{27,6}},
  [4][ 8] = {{28,6},{29,6},{30,6},{31,6}},
  [4][ 9] = {{32,6},{33,6},{34,6},{35,6}},
  [4][10] = {{36,6},{37,6},{38,6},{39,6}},
  [4][11] = {{40,6},{41,6},{42,6},{43,6}},
  [4][12] = {{44,6},{45,6},{46,6},{47,6}},
  [4][13] = {{48,6},{49,6},{50,6},{51,6}},
  [4][14] = {{52,6},{53,6},{54,6},{55,6}},
  [4][15] = {{56,6},{57,6},{58,6},{59,6}},
  [4][16] = {{60,6},{61,6},{62,6},{63,6}},
};


/* Reuse the task-provided zero-sample I/P and SP starter streams for the
 * original I/P compatibility check (its static bit writer has distinct
 * helper names from the tw_* writer used here). */
#include "../task_support/fixture.c"

/* =====================================================================
 * 1. Bit writer and Annex-B stream assembly
 * ===================================================================== */

typedef struct {
    unsigned char *b;
    size_t cap;
    size_t bit;
} TW;

static void tw_bit(TW *w, unsigned v)
{
    if (w->bit >= w->cap * 8) {
        fprintf(stderr, "TW overflow\n");
        exit(2);
    }
    unsigned char mask = (unsigned char)(0x80u >> (w->bit & 7));
    if (v & 1)
        w->b[w->bit >> 3] |= mask;
    else
        w->b[w->bit >> 3] &= (unsigned char)~mask;
    w->bit++;
}

static void tw_put(TW *w, unsigned n, unsigned v)
{
    while (n--)
        tw_bit(w, (v >> n) & 1u);
}

static void tw_ue(TW *w, unsigned v)
{
    unsigned code = v + 1;
    unsigned z = 0;
    unsigned t = code;
    while (t > 1) { t >>= 1; z++; }
    tw_put(w, z, 0);
    tw_put(w, z + 1, code);
}

static void tw_se(TW *w, int v)
{
    unsigned u = (v <= 0) ? (unsigned)(-2 * v) : (unsigned)(2 * v - 1);
    tw_ue(w, u);
}

static void tw_rbsp_stop(TW *w)
{
    tw_bit(w, 1);
    while (w->bit & 7)
        tw_bit(w, 0);
}

typedef struct {
    unsigned char *d;
    size_t n, cap;
} SB;

static void sb_init(SB *s)
{
    s->cap = 1 << 16;
    s->d = (unsigned char *)malloc(s->cap);
    s->n = 0;
    if (!s->d) { fprintf(stderr, "OOM\n"); exit(2); }
}

static void sb_put(SB *s, const unsigned char *p, size_t n)
{
    if (s->n + n > s->cap) {
        size_t nc = s->cap * 2;
        while (nc < s->n + n) nc *= 2;
        s->d = (unsigned char *)realloc(s->d, nc);
        s->cap = nc;
    }
    memcpy(s->d + s->n, p, n);
    s->n += n;
}

static void sb_byte(SB *s, unsigned v)
{
    unsigned char c = (unsigned char)v;
    sb_put(s, &c, 1);
}

/* Append one NAL unit with start code and emulation-prevention bytes. */
static void sb_nal(SB *s, unsigned header, const unsigned char *rbsp, size_t rn)
{
    static const unsigned char sc[3] = {0, 0, 1};
    sb_put(s, sc, 3);
    sb_byte(s, header);
    unsigned zeros = 0;
    for (size_t i = 0; i < rn; i++) {
        unsigned v = rbsp[i];
        if (zeros >= 2 && v <= 3) {
            sb_byte(s, 3);
            zeros = 0;
        }
        sb_byte(s, v);
        zeros = (v == 0) ? zeros + 1 : 0;
    }
}

/* Build a NAL from a bit writer (finish RBSP, then pack). */
static void sb_nal_w(SB *s, unsigned header, TW *w)
{
    tw_rbsp_stop(w);
    size_t n = (w->bit + 7) / 8;
    sb_nal(s, header, w->b, n);
}

/* =====================================================================
 * 2. Parameter sets
 * ===================================================================== */

typedef struct {
    int wmb, hmb;          /* picture size in macroblocks */
    int pocType;           /* 0 or 2 */
    int maxRefFrames;
    int levelIdc;
    int qpInit;            /* pic_init_qp_minus26 + 26 */
    int qsInit;            /* pic_init_qs_minus26 + 26 */
    int chromaQpOffset;
    int deblockPresent;
    int numRefL0Default;   /* minus1 + 1 active default */
} PS;

static void build_sps(SB *s, const PS *p)
{
    unsigned char buf[4096];
    TW w; w.b = buf; w.cap = sizeof buf; w.bit = 0;
    tw_put(&w, 8, 88);              /* profile_idc = Extended */
    tw_put(&w, 1, 0);               /* constrained_set0 */
    tw_put(&w, 1, 0);               /* constrained_set1 */
    tw_put(&w, 1, 0);               /* constrained_set2 */
    tw_put(&w, 5, 0);               /* reserved */
    tw_put(&w, 8, (unsigned)p->levelIdc);
    tw_ue(&w, 0);                   /* sps id */
    tw_ue(&w, 0);                   /* log2_max_frame_num_minus4 -> 4 bits */
    tw_ue(&w, (unsigned)p->pocType);
    if (p->pocType == 0)
        tw_ue(&w, 0);               /* log2_max_pic_order_cnt_lsb_minus4 */
    /* max_num_ref_frames is a raw ue codeNum (no minus-1). */
    tw_ue(&w, (unsigned)p->maxRefFrames);
    tw_bit(&w, 0);                  /* gaps_in_frame_num_allowed */
    tw_ue(&w, (unsigned)(p->wmb - 1));
    tw_ue(&w, (unsigned)(p->hmb - 1));
    tw_bit(&w, 1);                  /* frame_mbs_only */
    tw_bit(&w, 1);                  /* direct_8x8_inference */
    tw_bit(&w, 0);                  /* frame cropping */
    tw_bit(&w, 0);                  /* vui present */
    sb_nal_w(s, 0x67, &w);
}

static void build_pps(SB *s, const PS *p)
{
    unsigned char buf[4096];
    TW w; w.b = buf; w.cap = sizeof buf; w.bit = 0;
    tw_ue(&w, 0);                   /* pps id */
    tw_ue(&w, 0);                   /* sps id */
    tw_bit(&w, 0);                  /* entropy_coding_mode = CAVLC */
    tw_bit(&w, 0);                  /* bottom_field_poc_in_frame_present */
    tw_ue(&w, 0);                   /* num_slice_groups_minus1 */
    tw_ue(&w, (unsigned)(p->numRefL0Default - 1));
    tw_ue(&w, 0);                   /* num_ref_idx_l1_default_minus1 */
    tw_bit(&w, 0);                  /* weighted_pred_flag */
    tw_put(&w, 2, 0);               /* weighted_bipred_idc */
    tw_se(&w, p->qpInit - 26);
    tw_se(&w, p->qsInit - 26);
    tw_se(&w, p->chromaQpOffset);
    tw_bit(&w, (unsigned)p->deblockPresent);
    tw_bit(&w, 0);                  /* constrained_intra_pred */
    tw_bit(&w, 0);                  /* redundant_pic_cnt_present */
    sb_nal_w(s, 0x68, &w);
}

/* =====================================================================
 * 3. Independent picture / frame model (tight Y / Cb / Cr planes)
 * ===================================================================== */

typedef struct {
    int w, h;          /* pixel dimensions (multiple of 16) */
    int wmb, hmb;
    unsigned char *y, *cb, *cr;
} TF;

static TF *tf_new(int wmb, int hmb)
{
    TF *f = (TF *)calloc(1, sizeof(TF));
    f->wmb = wmb; f->hmb = hmb;
    f->w = wmb * 16; f->h = hmb * 16;
    size_t ys = (size_t)f->w * f->h;
    size_t cs = (size_t)(f->w / 2) * (f->h / 2);
    f->y = (unsigned char *)malloc(ys);
    f->cb = (unsigned char *)malloc(cs);
    f->cr = (unsigned char *)malloc(cs);
    memset(f->y, 0, ys); memset(f->cb, 128, cs); memset(f->cr, 128, cs);
    return f;
}

static void tf_free(TF *f)
{
    if (!f) return;
    free(f->y); free(f->cb); free(f->cr); free(f);
}

/* Deterministic, distinct textures. mode selects the vector family. */
static void tf_pattern(TF *f, int mode)
{
    int x, y;
    for (y = 0; y < f->h; y++)
        for (x = 0; x < f->w; x++) {
            unsigned v;
            switch (mode) {
            case 0: v = (unsigned)(19 + (x * 37 + y * 13 + (x / 16) * 13) % 211); break;
            case 1: v = (unsigned)(40 + (x * 53 + y * 29 + (x * y) % 97) % 180); break;
            case 2: v = (unsigned)((x * 17 + y * 31 + (x & 7) * 9) % 256); break;
            case 3: v = (unsigned)(128 + ((x - f->w / 2) + (y - f->h / 2)) * 2 % 120); break;
            default: v = (unsigned)((x * 7 + y * 11 + mode * 31) % 256); break;
            }
            f->y[y * f->w + x] = (unsigned char)v;
        }
    int cw = f->w / 2, ch = f->h / 2;
    for (y = 0; y < ch; y++)
        for (x = 0; x < cw; x++) {
            f->cb[y * cw + x] = (unsigned char)((mode * 40 + x * 13 + y * 7 + 30) % 256);
            f->cr[y * cw + x] = (unsigned char)((mode * 70 + x * 5 + y * 17 + 90) % 256);
        }
}

/* Copy one MB's plane-local 384-byte layout (as produced by the decoder
 * MB buffer: Y 16x16 stride16, Cb 8x8 stride8, Cr 8x8 stride8) into a TF. */
static void tf_write_mb384(TF *f, int mbAddr, const unsigned char *d)
{
    int r = mbAddr / f->wmb, c = mbAddr % f->wmb;
    int x0 = c * 16, y0 = r * 16, i, j;
    for (j = 0; j < 16; j++)
        for (i = 0; i < 16; i++)
            f->y[(y0 + j) * f->w + (x0 + i)] = d[j * 16 + i];
    int cx = c * 8, cy = r * 8, cw = f->w / 2;
    for (j = 0; j < 8; j++)
        for (i = 0; i < 8; i++)
            f->cb[(cy + j) * cw + (cx + i)] = d[256 + j * 8 + i];
    for (j = 0; j < 8; j++)
        for (i = 0; i < 8; i++)
            f->cr[(cy + j) * cw + (cx + i)] = d[320 + j * 8 + i];
}

/* Extract one MB as the 384-byte MB-local layout from a TF (for I_PCM). */
static void tf_read_mb384(const TF *f, int mbAddr, unsigned char *d)
{
    int r = mbAddr / f->wmb, c = mbAddr % f->wmb;
    int x0 = c * 16, y0 = r * 16, i, j;
    for (j = 0; j < 16; j++)
        for (i = 0; i < 16; i++)
            d[j * 16 + i] = f->y[(y0 + j) * f->w + (x0 + i)];
    int cx = c * 8, cy = r * 8, cw = f->w / 2;
    for (j = 0; j < 8; j++)
        for (i = 0; i < 8; i++)
            d[256 + j * 8 + i] = f->cb[(cy + j) * cw + (cx + i)];
    for (j = 0; j < 8; j++)
        for (i = 0; i < 8; i++)
            d[320 + j * 8 + i] = f->cr[(cy + j) * cw + (cx + i)];
}

/* Compare a decoded output picture (tight YUV420, w*h*3/2 bytes) to TF.
 * Returns 1 on exact match. Mismatch detail is reported by the TASK_CHECK
 * failure line in the driver. */
static int tf_compare_bytes(const TF *f, const unsigned char *p, size_t n,
                            const char *tag)
{
    (void)tag;
    size_t want = (size_t)f->w * f->h * 3 / 2;
    if (n != want)
        return 0;
    size_t ysz = (size_t)f->w * f->h;
    const unsigned char *yp = p;
    const unsigned char *cbp = p + ysz;
    const unsigned char *crp = p + ysz + (ysz / 4);
    int cw = f->w / 2, ch = f->h / 2;
    for (size_t i = 0; i < ysz; i++)
        if (yp[i] != f->y[i])
            return 0;
    for (int j = 0; j < ch; j++)
        for (int i = 0; i < cw; i++) {
            size_t k = (size_t)j * cw + i;
            if (cbp[k] != f->cb[k] || crp[k] != f->cr[k])
                return 0;
        }
    return 1;
}

/* =====================================================================
 * 4. Independent SP clause-8.6 integer model
 * ===================================================================== */

static const int spDq[6][4][4] = {
    {{10,13,10,13},{13,16,13,16},{10,13,10,13},{13,16,13,16}},
    {{11,14,11,14},{14,18,14,18},{11,14,11,14},{14,18,14,18}},
    {{13,16,13,16},{16,20,16,20},{13,16,13,16},{16,20,16,20}},
    {{14,18,14,18},{18,23,18,23},{14,18,14,18},{18,23,18,23}},
    {{16,20,16,20},{20,25,20,25},{16,20,16,20},{20,25,20,25}},
    {{18,23,18,23},{23,29,23,29},{18,23,18,23},{23,29,23,29}}
};
static const int spQq[6][4][4] = {
    {{13107,8066,13107,8066},{8066,5243,8066,5243},{13107,8066,13107,8066},{8066,5243,8066,5243}},
    {{11916,7490,11916,7490},{7490,4660,7490,4660},{11916,7490,11916,7490},{7490,4660,7490,4660}},
    {{10082,6554,10082,6554},{6554,4194,6554,4194},{10082,6554,10082,6554},{6554,4194,6554,4194}},
    {{9362,5825,9362,5825},{5825,3647,5825,3647},{9362,5825,9362,5825},{5825,3647,5825,3647}},
    {{8192,5243,8192,5243},{5243,3355,5243,3355},{8192,5243,8192,5243},{5243,3355,5243,3355}},
    {{7282,4559,7282,4559},{4559,2893,4559,2893},{7282,4559,7282,4559},{4559,2893,4559,2893}}
};
static const int spA[4][4] = {
    {16,20,16,20},{20,25,20,25},{16,20,16,20},{20,25,20,25}
};
static const unsigned spScan[16] = {0,1,4,8,5,2,3,6,9,12,13,10,7,11,14,15};
static const unsigned char spQpC[52] = {
    0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,
    20,21,22,23,24,25,26,27,28,29,29,30,31,32,32,33,34,34,35,35,36,36,37,37,37,
    38,38,38,39,39,39,39};

static long long spRnd(long long x, int a) { return (x + (1LL << (a - 1))) >> a; }
static int spClip(long long x) { return x < 0 ? 0 : (x > 255 ? 255 : (int)x); }

static void spFwd4(long long b[4][4])
{
    int r, c; long long t[16];
    for (r = 0; r < 4; r++) {
        long long p0=b[r][0],p1=b[r][1],p2=b[r][2],p3=b[r][3];
        long long t0=p0+p3,t1=p1+p2,t2=p1-p2,t3=p0-p3;
        t[r*4+0]=t0+t1; t[r*4+1]=(t3<<1)+t2; t[r*4+2]=t0-t1; t[r*4+3]=t3-(t2<<1);
    }
    for (c = 0; c < 4; c++) {
        long long p0=t[0*4+c],p1=t[1*4+c],p2=t[2*4+c],p3=t[3*4+c];
        long long t0=p0+p3,t1=p1+p2,t2=p1-p2,t3=p0-p3;
        b[0][c]=t0+t1; b[1][c]=t2+(t3<<1); b[2][c]=t0-t1; b[3][c]=t3-(t2<<1);
    }
}

static void spInv4(long long t[4][4], long long b[4][4])
{
    int r, c; long long tmp[16];
    for (r = 0; r < 4; r++) {
        long long t0=t[r][0],t1=t[r][1],t2=t[r][2],t3=t[r][3];
        long long p0=t0+t2,p1=t0-t2,p2=(t1>>1)-t3,p3=t1+(t3>>1);
        tmp[r*4+0]=p0+p3; tmp[r*4+1]=p1+p2; tmp[r*4+2]=p1-p2; tmp[r*4+3]=p0-p3;
    }
    for (c = 0; c < 4; c++) {
        long long t0=tmp[0*4+c],t1=tmp[1*4+c],t2=tmp[2*4+c],t3=tmp[3*4+c];
        long long p0=t0+t2,p1=t0-t2,p2=(t1>>1)-t3,p3=t1+(t3>>1);
        b[0][c]=p0+p3; b[1][c]=p1+p2; b[2][c]=p1-p2; b[3][c]=p0-p3;
    }
}

/* Quantize one transform coefficient with Qs; returns signed Qs level. */
static long long spQsQ(long long coef, int rem, int per, int extra)
{
    int qb = 15 + per + extra;
    long long m = coef < 0 ? -coef : coef;
    long long q = spRnd(m * spQq[rem][0][0], qb); /* caller fixes [r][c] */
    (void)q;
    return 0;
}

/* SP synthesis of one luma/chroma-AC 4x4 block.
 * pred[16] : prediction bytes raster order
 * scan[16] : levels in zig-zag scan order (NULL => zero)
 * qp/qs    : plane QP / Qs (already chroma-mapped)
 * flag     : sp_for_switch_flag
 * out[16]  : reconstructed bytes raster order
 * kOut[16] : if non-NULL, receives the Qs-domain quantized level K
 *            (branch B qS; branch A qP+icof) in raster order, which is
 *            the shared synthesis coefficient used for convergence. */
static void spBlock(const unsigned char *pred, const int *scan,
                    int qp, int qs, int flag, unsigned char *out,
                    long long *kOut)
{
    long long F[4][4], C[4][4], R[4][4], K[4][4];
    int L[4][4] = {{0,0,0,0},{0,0,0,0},{0,0,0,0},{0,0,0,0}};
    int qpR = qp % 6, qpP = qp / 6, qsR = qs % 6, qsP = qs / 6;
    int qb = 15 + qsP, r, c, k;
    for (r = 0; r < 4; r++)
        for (c = 0; c < 4; c++)
            F[r][c] = pred[r * 4 + c];
    if (scan)
        for (k = 0; k < 16; k++) {
            int idx = spScan[k];
            L[idx >> 2][idx & 3] = scan[k];
        }
    spFwd4(F);
    for (r = 0; r < 4; r++) {
        for (c = 0; c < 4; c++) {
            long long icof = L[r][c], kk;
            if (flag) {
                long long m = F[r][c] < 0 ? -F[r][c] : F[r][c];
                long long qP = spRnd(m * spQq[qsR][r][c], qb);
                if (F[r][c] < 0) qP = -qP;
                kk = qP + icof;
            } else {
                long long rQ = ((long long)icof * spDq[qpR][r][c] *
                                spA[r][c] << qpP) >> 6;
                long long sum = F[r][c] + rQ;
                long long m = sum < 0 ? -sum : sum;
                long long qS = spRnd(m * spQq[qsR][r][c], qb);
                if (sum < 0) qS = -qS;
                kk = qS;
            }
            K[r][c] = kk;
            C[r][c] = kk * spDq[qsR][r][c] << qsP;
        }
    }
    spInv4(C, R);
    for (r = 0; r < 4; r++)
        for (c = 0; c < 4; c++)
            out[r * 4 + c] = (unsigned char)spClip(spRnd(R[r][c], 6));
    if (kOut)
        for (r = 0; r < 4; r++)
            for (c = 0; c < 4; c++)
                kOut[r * 4 + c] = K[r][c];
}

/* Chroma DC Hadamard stage for one component. dc[4] are the coded
 * 2x2-Hadamard-domain levels in order TL,TR,BL,BR. Returns the four
 * block-DC synthesis coefficients Cdc at raster positions (0,0),(0,4),(4,0),(4,4)
 * and optionally the shared Kdc (Qs-domain) values. */
static void spChromaDc(const unsigned char *plane8, const int dc[4],
                       int qpC, int qsC, int flag,
                       long long cdcOut[4], long long kOut[4])
{
    long long P[8][8], PB[8][8], mp[4], K[4];
    int qpR = qpC % 6, qpP = qpC / 6, qsR = qsC % 6, qsP = qsC / 6;
    int qbDc = 15 + qsP + 1;
    int r, c, k;
    for (r = 0; r < 8; r++)
        for (c = 0; c < 8; c++)
            P[r][c] = plane8[r * 8 + c];
    for (int br = 0; br < 2; br++)
        for (int bc = 0; bc < 2; bc++) {
            long long blk[4][4];
            int y0 = br * 4, x0 = bc * 4;
            for (r = 0; r < 4; r++)
                for (c = 0; c < 4; c++)
                    blk[r][c] = P[y0 + r][x0 + c];
            spFwd4(blk);
            for (r = 0; r < 4; r++)
                for (c = 0; c < 4; c++)
                    PB[y0 + r][x0 + c] = blk[r][c];
        }
    {
        long long a = PB[0][0], b = PB[0][4], cc = PB[4][0], d = PB[4][4];
        mp[0] = a + b + cc + d;
        mp[1] = a - b + cc - d;
        mp[2] = a + b - cc - d;
        mp[3] = a - b - cc + d;
    }
    for (k = 0; k < 4; k++) {
        long long kk;
        if (flag) {
            long long m = mp[k] < 0 ? -mp[k] : mp[k];
            long long qP = spRnd(m * spQq[qsR][0][0], qbDc);
            if (mp[k] < 0) qP = -qP;
            kk = qP + dc[k];
        } else {
            long long rQ = ((long long)dc[k] * spDq[qpR][0][0] *
                            spA[0][0] << qpP) >> 5;
            long long sum = mp[k] + rQ;
            long long m = sum < 0 ? -sum : sum;
            long long qS = spRnd(m * spQq[qsR][0][0], qbDc);
            if (sum < 0) qS = -qS;
            kk = qS;
        }
        K[k] = kk;
        mp[k] = kk * spDq[qsR][0][0] << qsP;
    }
    cdcOut[0] = (mp[0] + mp[1] + mp[2] + mp[3]) >> 1;
    cdcOut[1] = (mp[0] + mp[1] - mp[2] - mp[3]) >> 1;
    cdcOut[2] = (mp[0] - mp[1] + mp[2] - mp[3]) >> 1;
    cdcOut[3] = (mp[0] - mp[1] - mp[2] + mp[3]) >> 1;
    if (kOut)
        for (k = 0; k < 4; k++) kOut[k] = K[k];
}

/* =====================================================================
 * 5. Motion compensation model (integer MVs + half luma / chroma bilinear)
 * ===================================================================== */

static int t_clamp(int x, int lo, int hi) { return x < lo ? lo : (x > hi ? hi : x); }

/* Sample a tight plane with edge replication. */
static unsigned char refAt(const TF *f, int comp, int x, int y)
{
    if (comp == 0) {
        x = t_clamp(x, 0, f->w - 1); y = t_clamp(y, 0, f->h - 1);
        return f->y[y * f->w + x];
    } else {
        int cw = f->w / 2, ch = f->h / 2;
        x = t_clamp(x, 0, cw - 1); y = t_clamp(y, 0, ch - 1);
        return (comp == 1 ? f->cb : f->cr)[y * cw + x];
    }
}

/* Luma 6-tap half-pel filter at integer quarter position.
 * mvx/mvy are quarter-pel MV deltas (final MV relative to MB origin).
 * Writes a 16x16 MB prediction into pred384 (Y region stride 16). */
static void mcLumaMb(const TF *ref, int mbAddr, int wmb,
                     int mvx, int mvy, unsigned char *pred)
{
    int r0 = (mbAddr / wmb) * 16, c0 = (mbAddr % wmb) * 16;
    int xInt = c0 + (mvx >> 2), yInt = r0 + (mvy >> 2);
    int xf = mvx & 3, yf = mvy & 3;
    int y, x;
    if (xf == 0 && yf == 0) {
        for (y = 0; y < 16; y++)
            for (x = 0; x < 16; x++)
                pred[y * 16 + x] = refAt(ref, 0, xInt + x, yInt + y);
        return;
    }
    /* Only the horizontal-half case (xf==2,yf==0) is used by the
     * fractional coverage case; implement the full quarter grid via the
     * standard filters for completeness. */
    for (y = 0; y < 16; y++) {
        for (x = 0; x < 16; x++) {
            int px = xInt + x, py = yInt + y;
            if (xf == 2 && yf == 0) {
                int p0 = refAt(ref,0,px-2,py), p1 = refAt(ref,0,px-1,py);
                int p2 = refAt(ref,0,px,py),   p3 = refAt(ref,0,px+1,py);
                int p4 = refAt(ref,0,px+2,py), p5 = refAt(ref,0,px+3,py);
                int v = (p0 - 5*p1 + 20*p2 + 20*p3 - 5*p4 + p5 + 16) >> 5;
                pred[y*16+x] = (unsigned char)t_clamp(v,0,255);
            } else if (xf == 0 && yf == 2) {
                int p0 = refAt(ref,0,px,py-2), p1 = refAt(ref,0,px,py-1);
                int p2 = refAt(ref,0,px,py),   p3 = refAt(ref,0,px,py+1);
                int p4 = refAt(ref,0,px,py+2), p5 = refAt(ref,0,px,py+3);
                int v = (p0 - 5*p1 + 20*p2 + 20*p3 - 5*p4 + p5 + 16) >> 5;
                pred[y*16+x] = (unsigned char)t_clamp(v,0,255);
            } else {
                /* bilinear fallback for other fractional combos */
                int ax = xf ? (px) : px, ay = yf ? (py) : py;
                int a = refAt(ref,0,ax,ay);
                int b = refAt(ref,0,ax+ (xf?1:0), ay);
                int c = refAt(ref,0,ax, ay+(yf?1:0));
                int d = refAt(ref,0,ax+(xf?1:0), ay+(yf?1:0));
                int v = a;
                if (xf && yf) v = ((8-xf)*(8-yf)*a + xf*(8-yf)*b +
                                   (8-xf)*yf*c + xf*yf*d + 32) >> 6;
                else if (xf) v = ((8-xf)*a + xf*b + 4) >> 3;
                else if (yf) v = ((8-yf)*a + yf*c + 4) >> 3;
                pred[y*16+x] = (unsigned char)t_clamp(v,0,255);
            }
        }
    }
}

static void mcChromaMb(const TF *ref, int mbAddr, int wmb,
                       int mvx, int mvy, unsigned char *pred)
{
    int r0 = (mbAddr / wmb) * 8, c0 = (mbAddr % wmb) * 8;
    int xInt = c0 + (mvx >> 3), yInt = r0 + (mvy >> 3);
    int xf = mvx & 7, yf = mvy & 7;
    int comp, y, x;
    for (comp = 1; comp <= 2; comp++) {
        unsigned char *plane = pred + (comp == 1 ? 256 : 320);
        for (y = 0; y < 8; y++)
            for (x = 0; x < 8; x++) {
                int px = xInt + x, py = yInt + y;
                if (xf == 0 && yf == 0) {
                    plane[y*8+x] = refAt(ref, comp, px, py);
                } else {
                    int a = refAt(ref,comp,px,py);
                    int b = refAt(ref,comp,px+1,py);
                    int c = refAt(ref,comp,px,py+1);
                    int d = refAt(ref,comp,px+1,py+1);
                    int v;
                    if (xf && yf)
                        v = ((8-xf)*(8-yf)*a + xf*(8-yf)*b +
                             (8-xf)*yf*c + xf*yf*d + 32) >> 6;
                    else if (xf) v = ((8-xf)*a + xf*b + 4) >> 3;
                    else v = ((8-yf)*a + yf*c + 4) >> 3;
                    plane[y*8+x] = (unsigned char)t_clamp(v,0,255);
                }
            }
    }
}

/* =====================================================================
 * 6. Decoder runner (public API)
 * ===================================================================== */

typedef struct {
    unsigned char *yuv;   /* tight frame copy, w*h*3/2 */
    size_t bytes;
    unsigned picId, isIdr, errMbs;
} TFrame;

typedef struct {
    TFrame *f;
    size_t n, cap;
} TFrameList;

typedef struct { const unsigned char *p; size_t n; } NalChunk;

static void fl_add(TFrameList *l, unsigned char *p, size_t n,
                   unsigned id, unsigned idr, unsigned err)
{
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 8;
        l->f = (TFrame *)realloc(l->f, l->cap * sizeof(TFrame));
    }
    TFrame *t = &l->f[l->n++];
    t->yuv = (unsigned char *)malloc(n);
    memcpy(t->yuv, p, n);
    t->bytes = n; t->picId = id; t->isIdr = idr; t->errMbs = err;
}

/* Decode a complete Annex-B buffer; returns 0 on full success (no fatal
 * decoder error), 1 if h264bsd returned a fatal status. Frames output so
 * far (including after flush) are collected. */
static int decode_stream(const unsigned char *data, size_t len,
                         int wmb, int hmb, TFrameList *out)
{
    storage_t s;
    memset(&s, 0, sizeof s);
    if (h264bsdInit(&s, 1) != 0) return 2;
    size_t pos = 0;
    unsigned step = 0;
    int fatal = 0;
    while (pos < len && step < 100000) {
        u32 consumed = 0;
        u32 r = h264bsdDecode(&s, (u8 *)(data + pos), (u32)(len - pos),
                              step++, &consumed);
        if (consumed > len - pos) { fatal = 3; break; }
        pos += consumed;
        if (r == H264BSD_ERROR || r == H264BSD_PARAM_SET_ERROR ||
            r == H264BSD_MEMALLOC_ERROR) {
            fatal = (int)r;
            break;
        }
        u32 id, idr, err; u8 *p;
        while ((p = h264bsdNextOutputPicture(&s, &id, &idr, &err)) != NULL) {
            u32 w = h264bsdPicWidth(&s) * 16;
            u32 h = h264bsdPicHeight(&s) * 16;
            size_t n = (size_t)w * h * 3 / 2;
            fl_add(out, p, n, id, idr, err);
        }
    }
    h264bsdFlushBuffer(&s);
    {
        u32 id, idr, err; u8 *p;
        while ((p = h264bsdNextOutputPicture(&s, &id, &idr, &err)) != NULL) {
            u32 w = h264bsdPicWidth(&s) * 16;
            u32 h = h264bsdPicHeight(&s) * 16;
            size_t n = (size_t)w * h * 3 / 2;
            fl_add(out, p, n, id, idr, err);
        }
    }
    h264bsdShutdown(&s);
    (void)wmb; (void)hmb;
    return fatal;
}

static void fl_free(TFrameList *l)
{
    for (size_t i = 0; i < l->n; i++) free(l->f[i].yuv);
    free(l->f);
    l->f = NULL; l->n = l->cap = 0;
}

/* =====================================================================
 * 7. CAVLC encoder (uses the embedded exact code tables)
 * ===================================================================== */

static void ct_put(TW *w, int cls, unsigned T, unsigned T1)
{
    const unsigned short *c = ctCode[cls][T][T1];
    tw_put(w, c[1], c[0]);
}

/* Encode a level code C with the given suffix length state (mirrors the
 * h264bsd level decoder conventions). Updates *suf. */
static void level_put(TW *w, long long C, int *suf)
{
    int s = *suf;
    long long p, suffix;
    if (C < (1LL << s)) {
        /* prefix p=0.. ; C = (p << s) + suffix */
        p = C >> s;
        suffix = C & ((1LL << s) - 1);
    } else {
        /* find prefix p such that C = (p<<s)+suffix with suffix<2^s;
         * for small levels s grows so this branch is rarely needed */
        p = C >> s;
        suffix = C & ((1LL << s) - 1);
    }
    if (p < 14) {
        tw_put(w, (unsigned)p, 0);      /* p leading zeros */
        tw_bit(w, 1);                  /* stopping 1 */
        if (s > 0) tw_put(w, (unsigned)s, (unsigned)suffix);
    } else if (p == 14) {
        int rb = s ? s : 4;
        tw_put(w, 14, 0); tw_bit(w, 1);
        /* C = (14<<s) + suffix where suffix is rb bits */
        long long base = 14LL << s;
        long long sufv = C - base;
        tw_put(w, (unsigned)rb, (unsigned)sufv);
    } else {
        /* long escape: p==15 style */
        if (s == 0) s = 1;
        tw_put(w, 15, 0); tw_bit(w, 1);
        long long sufv = C - (15LL << s);
        tw_put(w, 12, (unsigned)sufv);
    }
    if (*suf == 0) *suf = 1;
}

/* Encode one coefficient set.
 * lev[k] are levels in scan order for n entries (n=16 luma, n=15 chroma
 * AC where lev[1..15] are full-scan levels, n=4 chroma DC).
 * For n==15 pass lev with indices 0 unused and levels at 1..15.
 * ncCls: token table class. */
static void cavlc_block(TW *w, const int *lev, int n, int ncCls,
                        int chromaDc)
{
    int sp[16], lv[16], T = 0, k;
    for (k = 0; k < n; k++) {
        int idx = chromaDc ? k : k; /* caller passes appropriate layout */
        if (lev[idx]) { sp[T] = k; lv[T] = lev[k]; T++; }
    }
    if (T == 0) { ct_put(w, ncCls, 0, 0); return; }

    int T1 = 0;
    while (T1 < 3 && T1 < T && abs(lv[T - 1 - T1]) == 1) T1++;
    ct_put(w, ncCls, (unsigned)T, (unsigned)T1);

    /* trailing-one signs, highest scan first */
    for (k = 0; k < T1; k++)
        tw_bit(w, lv[T - 1 - k] < 0 ? 1 : 0);

    /* non-trailing levels in decode (high->low) order */
    int suf = (T > 10 && T1 < 3) ? 1 : 0;
    int first = 1;
    for (int i = T - 1 - T1; i >= 0; i--) {
        int m = abs(lv[i]), neg = lv[i] < 0;
        long long C;
        if (first && T1 < 3) {
            C = 2LL * m - 4 + (neg ? 1 : 0);
            first = 0;
        } else {
            C = 2LL * m - 2 + (neg ? 1 : 0);
        }
        level_put(w, C, &suf);
        int sm = m;
        if (suf == 0) suf = 1;
        if (sm > (3 << (suf - 1)) && suf < 6) suf++;
    }

    /* total zeros + runs. The h264bsd placement keeps the compact level
     * array in decode order and anchors placement at the totalZeros value
     * = scan position of the highest-scan nonzero; run_before values are
     * the zero gaps between consecutive nonzeros, consumed high->low with
     * the evolving zerosLeft context. Codes come from the tables extracted
     * from h264bsd's own VLC decoders. */
    if (T < n) {
        /* totalZeros = number of zero scan positions up to and including
         * the highest-scan nonzero (zeros after it are implicit). This is
         * the value the h264bsd placement/run bookkeeping anchors on. */
        int Z0 = sp[T - 1] + 1 - T;
        const unsigned short *tz = tzCode[T][Z0];
        if (tz[1] == 0) {
            fprintf(stderr, "no totalzeros code T=%d Z=%d\n", T, Z0);
            exit(4);
        }
        tw_put(w, tz[1], tz[0]);
        int zerosLeft = Z0;
        for (int i = 0; i < T - 1; i++) {
            int k = T - 2 - i;            /* gap nz[k] <-> nz[k+1] */
            int rb = sp[k + 1] - sp[k] - 1;
            if (zerosLeft <= 0) {
                /* Decoder defaults run[i]=1 (run_before=0), no bits. */
                break;
            }
            int zl = zerosLeft;
            if (zl > 15 || rb < 0 || rb > 15) {
                fprintf(stderr, "bad run ctx zl=%d rb=%d T=%d\n", zl, rb, T);
                exit(4);
            }
            const unsigned short *rc = rbCode[zl][rb];
            if (rc[1] == 0) {
                fprintf(stderr, "no run code zl=%d rb=%d\n", zl, rb);
                exit(4);
            }
            tw_put(w, rc[1], rc[0]);
            zerosLeft -= rb;              /* decoder subtracts run_before */
        }
    }
}

/* =====================================================================
 * 8. nC context simulation (mirrors h264bsd DetermineNc + neighbour tables)
 * ===================================================================== */

typedef struct { int mb; int idx; } TNb;
static const TNb tNA[24] = {
    {1,5},{0,0},{1,7},{0,2},{0,1},{0,4},{0,3},{0,6},
    {1,13},{0,8},{1,15},{0,10},{0,9},{0,12},{0,11},{0,14},
    {1,17},{0,16},{1,19},{0,18},{1,21},{0,20},{1,23},{0,22} };
static const TNb tNB[24] = {
    {2,10},{2,11},{0,0},{0,1},{2,14},{2,15},{0,4},{0,5},
    {0,2},{0,3},{0,8},{0,9},{0,6},{0,7},{0,12},{0,13},
    {2,18},{2,19},{0,16},{0,17},{2,22},{2,23},{0,20},{0,21} };
/* mb: 0 = current MB (use curTot), 1 = left MB_A (use aTot),
 *     2 = top MB_B (use bTot); availability flags gate them. */

static int t_nc(int block, const int curTot[27], const int *aTot,
                const int *bTot, int haveA, int haveB)
{
    const TNb *A = &tNA[block], *B = &tNB[block];
    int n = 0, tmp = 0;
    int va = 0, vb = 0, ava = 0, avb = 0;
    if (A->mb == 0) { va = curTot[A->idx]; ava = 1; }
    else if (A->mb == 1 && haveA) { va = aTot[A->idx]; ava = 1; }
    if (B->mb == 0) { vb = curTot[B->idx]; avb = 1; }
    else if (B->mb == 2 && haveB) { vb = bTot[B->idx]; avb = 1; }
    if (ava && avb) n = (va + vb + 1) >> 1;
    else if (ava) n = va;
    else if (avb) n = vb;
    (void)tmp;
    return n;
}

static int t_ncClass(int nc)
{
    if (nc < 2) return 1;
    if (nc < 4) return 2;
    if (nc < 8) return 3;
    return 4;
}

/* =====================================================================
 * 9. Macroblock / slice / scenario builders
 * ===================================================================== */

enum { MB_SKIP = 0, MB_P16 = 1, MB_P16x8 = 2, MB_P8x16 = 3,
       MB_P8x8 = 4, MB_PCM = 31, MB_I16V = 32 };

typedef struct {
    int kind;
    int wireType;          /* ue mb_type code for non-skip */
    int subType[4];        /* P8x8 sub types */
    int mv[16][2];         /* final MV per 4x4 block (quarter pel) */
    int cbp;               /* 6-bit coded_block_pattern */
    int qpDelta;
    /* scan-order levels: yLev[blockIndex 0..15][scan 0..15] */
    int yLev[16][16];
    int cDc[2][4];         /* chroma DC Hadamard levels */
    int cAc[2][4][16];     /* chroma AC [comp][blk][full scan k 1..15] */
    /* totalCoeff counts (filled by builder from levels) for nC sim */
    int tot[27];
} Mb;

typedef struct {
    int sliceType;         /* 3/8 SP, 0 P, 2 I */
    int firstMb;
    int frameNum;
    int pocLsb;            /* used when SPS pocType==0 */
    int nalRefIdc;
    int qpDelta, qsDelta, spFlag;
    int deblockIdc, alphaOff, betaOff;
    int overrideRef;       /* 0 => use PPS default; else active-1 code */
    int numRefActive;
    int reorder;           /* emit ref_pic_list_reordering flag + one cmd */
    int reorderIdc, reorderDiffMinus1;
    int adaptiveMarking;
    const Mb *mbs;
    int nmb;
    const TF *pcmFrame;    /* for MB_PCM: source frame (same size) */
    /* picture-wide context for nC neighbour totals (multi-MB frames) */
    const Mb *pic;
    int picN;
    int picW;              /* picture width in macroblocks */
    const int *mbSlice;    /* slice id per absolute MB address; NULL => all 0 */
    int sliceId;
} Slice;

static void mb_compute_tot(Mb *m)
{
    memset(m->tot, 0, sizeof m->tot);
    for (int b = 0; b < 16; b++) {
        int c = 0;
        for (int k = 0; k < 16; k++) if (m->yLev[b][k]) c++;
        m->tot[b] = c;
    }
    for (int c = 0; c < 2; c++) {
        int dc = 0;
        for (int k = 0; k < 4; k++) if (m->cDc[c][k]) dc++;
        m->tot[25 + c] = dc;
        for (int b = 0; b < 4; b++) {
            int ac = 0;
            for (int k = 1; k < 16; k++) if (m->cAc[c][b][k]) ac++;
            m->tot[16 + c * 4 + b] = ac;
        }
    }
}

/* Emit the motion prediction syntax (ref idx + MVD) for an inter MB.
 * numRefActive==1 in all our streams => no ref_idx fields. */
static void emit_mb_pred(TW *w, const Mb *m, int numRefActive)
{
    int parts;
    if (m->kind == MB_P16) parts = 1;
    else if (m->kind == MB_P16x8 || m->kind == MB_P8x16) parts = 2;
    else parts = 4; /* P8x8 */

    if (m->kind == MB_P8x8) {
        for (int i = 0; i < 4; i++) tw_ue(w, (unsigned)m->subType[i]);
        /* ref_idx per sub-MB omitted: numRefActive==1 and not P_8x8ref0 */
        for (int i = 0; i < 4; i++) {
            int st = m->subType[i];
            int npart = (st == 0) ? 1 : (st == 1 || st == 2) ? 2 : 4;
            for (int j = 0; j < npart; j++) {
                int bi = i * 4 + j * (st == 0 ? 0 : (st == 1 ? 2 : (st == 2 ? 1 : 1)));
                /* map sub-partition to the 4x4 block MV slots used by the
                 * decoder: 8x8 -> slot 4*i; 8x4 -> 4*i+0/2; 4x8 -> +0/+1;
                 * 4x4 -> +0..3 */
                int slot;
                if (st == 0) slot = 4 * i;
                else if (st == 1) slot = 4 * i + (j == 0 ? 0 : 2);
                else if (st == 2) slot = 4 * i + j;
                else slot = 4 * i + j;
                (void)bi;
                tw_se(w, m->mv[slot][0]);
                tw_se(w, m->mv[slot][1]);
            }
        }
    } else {
        for (int p = 0; p < parts; p++) {
            int slot;
            if (m->kind == MB_P16) slot = 0;
            else if (m->kind == MB_P16x8) slot = p == 0 ? 0 : 8;
            else slot = p == 0 ? 0 : 4; /* P8x16 */
            tw_se(w, m->mv[slot][0]);
            tw_se(w, m->mv[slot][1]);
        }
    }
    (void)numRefActive;
}

/* Inverse CBP mapping: codedBlockPatternInter[codeNum]==cbp. */
static unsigned cbp_code_inter(int cbp)
{
    static const unsigned char tab[48] = {
        0,16,1,2,4,8,32,3,5,10,12,15,47,7,11,13,14,6,9,31,35,37,42,44,33,34,36,40,
        39,43,45,46,17,18,20,24,19,21,26,28,23,27,29,30,22,25,38,41};
    for (unsigned i = 0; i < 48; i++) if (tab[i] == (unsigned)cbp) return i;
    fprintf(stderr, "no inter cbp code for %d\n", cbp);
    exit(5);
}

/* Encode one residual block with the writer. totNow is the decoder-view
 * totalCoeff array at the time this block is decoded (for nC). */
static void emit_residual_block(TW *w, const int *levScan, int n,
                                 int nc, int chromaDc)
{
    int cls;
    if (chromaDc) cls = 0;
    else cls = t_ncClass(nc);
    cavlc_block(w, levScan, n, cls, chromaDc);
}

/* Emit the residual syntax of a non-PCM MB (CBP + qp delta + blocks),
 * simulating the decoder's block order and nC context. */
static void emit_mb_residual(TW *w, Mb *m, const Slice *sl, int sliceIdx)
{
    int addr = sl->firstMb + sliceIdx;
    int pw = sl->picW;
    /* CBP is a syntax element only for non-I16 MBs; I_16x16 derives it
     * from mb_type (CbpIntra16x16). */
    if (m->kind != MB_I16V)
        tw_ue(w, cbp_code_inter(m->cbp));
    if (m->cbp || m->kind == MB_I16V)
        tw_se(w, m->qpDelta);

    /* Neighbour MB totalCoeff context for nC. */
    const int *aTot = NULL, *bTot = NULL;
    int haveA = 0, haveB = 0;
    int curSlice = sl->sliceId;
    if (sl->pic && pw > 0) {
        if (addr % pw != 0) {
            int na = addr - 1;
            int sa = sl->mbSlice ? sl->mbSlice[na] : 0;
            if (sa == curSlice) { aTot = sl->pic[na].tot; haveA = 1; }
        }
        if (addr / pw != 0) {
            int nb = addr - pw;
            int sb = sl->mbSlice ? sl->mbSlice[nb] : 0;
            if (sb == curSlice) { bTot = sl->pic[nb].tot; haveB = 1; }
        }
    }

    int curTot[27];
    memcpy(curTot, m->tot, sizeof curTot);

    /* I16 intra16 DC block is always coded (all-zero in our case). */
    if (m->kind == MB_I16V) {
        int zero16[16]; memset(zero16, 0, sizeof zero16);
        int totNow[27]; memcpy(totNow, curTot, sizeof totNow);
        totNow[0] = 0;
        int nc = t_nc(0, totNow, aTot, bTot, haveA, haveB);
        cavlc_block(w, zero16, 16, t_ncClass(nc), 0);
    }

    /* Luma blocks in decode order 0..15, only those whose cbp group bit set */
    int cbpLocal = m->cbp;
    int blockIndex = 0;
    for (int g = 0; g < 4; g++) {
        int coded = cbpLocal & 1;
        cbpLocal >>= 1;
        for (int j = 0; j < 4; j++, blockIndex++) {
            if (coded) {
                int totNow[27];
                memcpy(totNow, curTot, sizeof totNow);
                /* blocks not yet decoded have total 0 in the decoder */
                for (int b = blockIndex + 1; b < 27; b++) totNow[b] = 0;
                totNow[blockIndex] = 0;
                int nc = t_nc(blockIndex, totNow, aTot, bTot, haveA, haveB);
                emit_residual_block(w, m->yLev[blockIndex], 16, nc, 0);
                curTot[blockIndex] = m->tot[blockIndex];
            }
        }
    }
    int chromaCbp = (m->cbp >> 4) & 3;
    if (chromaCbp) {
        /* chroma DC: nc=-1, four coefficients each component */
        cavlc_block(w, m->cDc[0], 4, 0, 1);
        cavlc_block(w, m->cDc[1], 4, 0, 1);
    }
    if (chromaCbp & 2) {
        for (int c = 0; c < 2; c++) {
            for (int b = 0; b < 4; b++, blockIndex++) {
                int bi = 16 + c * 4 + b;
                int totNow[27];
                memcpy(totNow, curTot, sizeof totNow);
                for (int x = blockIndex + 1; x < 27; x++) totNow[x] = 0;
                totNow[blockIndex] = 0;
                int nc = t_nc(bi, totNow, aTot, bTot, haveA, haveB);
                /* AC set is the 15 positions of the chroma 4x4 block
                 * (full zig-zag scan indices 1..15 -> compact 0..14). */
                int ac15[15];
                for (int j = 0; j < 15; j++) ac15[j] = m->cAc[c][b][j + 1];
                emit_residual_block(w, ac15, 15, nc, 0);
                curTot[bi] = m->tot[bi];
            }
        }
    }
}

/* Emit one complete slice NAL into SB. */
static void emit_slice(SB *s, const PS *ps, const Slice *sl)
{
    unsigned char buf[1 << 16];
    TW w; w.b = buf; w.cap = sizeof buf; w.bit = 0;

    tw_ue(&w, (unsigned)sl->firstMb);
    tw_ue(&w, (unsigned)sl->sliceType);
    tw_ue(&w, 0);                   /* pps id */
    /* frame_num: log2_max_frame_num = 4 for our SPS */
    tw_put(&w, 4, (unsigned)sl->frameNum & 0xF);
    if (ps->pocType == 0)
        tw_put(&w, 4, (unsigned)sl->pocLsb & 0xF);

    /* ref idx override + list reordering + dec ref marking order matches
     * this decoder's parse order (override, reorder, marking). */
    if (sl->sliceType == 0 || sl->sliceType == 3 || sl->sliceType == 8) {
        tw_bit(&w, sl->overrideRef ? 1 : 0);
        if (sl->overrideRef)
            tw_ue(&w, (unsigned)(sl->numRefActive - 1));
        tw_bit(&w, sl->reorder ? 1 : 0);
        if (sl->reorder) {
            tw_ue(&w, (unsigned)sl->reorderIdc);
            if (sl->reorderIdc == 0 || sl->reorderIdc == 1)
                tw_ue(&w, (unsigned)sl->reorderDiffMinus1);
            tw_ue(&w, 3);           /* end of reorder commands */
        }
    }
    if (sl->nalRefIdc != 0) {
        tw_bit(&w, sl->adaptiveMarking ? 1 : 0);
        /* no MMCO operations when adaptive flag=0 */
    }

    tw_se(&w, sl->qpDelta);
    if (sl->sliceType == 3 || sl->sliceType == 8) {
        tw_bit(&w, (unsigned)sl->spFlag);
        tw_se(&w, sl->qsDelta);
    }
    if (ps->deblockPresent) {
        tw_ue(&w, (unsigned)sl->deblockIdc);
        if (sl->deblockIdc != 1) {
            tw_se(&w, sl->alphaOff);
            tw_se(&w, sl->betaOff);
        }
    }

    /* Slice data: grammar = (skip_run k)*(k skips) + one non-skip MB layer,
     * repeated; a trailing skip run ends the slice. */
    int i = 0;
    while (i < sl->nmb) {
        int k = 0;
        while (i + k < sl->nmb && sl->mbs[i + k].kind == MB_SKIP) k++;
        tw_ue(&w, (unsigned)k);
        i += k;
        if (i >= sl->nmb) break;
        const Mb *m = &sl->mbs[i];
        Mb mm = *m;
        mb_compute_tot(&mm);
        if (m->kind == MB_PCM) {
            tw_ue(&w, (unsigned)m->wireType); /* 25 for I-slice / 30 P/SP */
            while (w.bit & 7) tw_bit(&w, 0);
            unsigned char mb384[384];
            tf_read_mb384(sl->pcmFrame, sl->firstMb + i, mb384);
            for (int b = 0; b < 384; b++) tw_put(&w, 8, mb384[b]);
        } else {
            tw_ue(&w, (unsigned)m->wireType);
            if (m->kind == MB_I16V) {
                tw_ue(&w, 2);       /* intra chroma pred mode = vertical(2) */
            } else if (m->kind != MB_SKIP) {
                emit_mb_pred(&w, m, sl->numRefActive ? sl->numRefActive : ps->numRefL0Default);
            }
            emit_mb_residual(&w, &mm, sl, i);
        }
        i++;
    }

    unsigned hdr = (unsigned)((sl->nalRefIdc & 3) << 5) | 0x01;
    sb_nal_w(s, hdr, &w);
}

/* Emit an IDR I_PCM picture (all MBs PCM from frame). */
static void emit_idr_pcm(SB *s, const PS *ps, const TF *f)
{
    unsigned char buf[1 << 16];
    TW w; w.b = buf; w.cap = sizeof buf; w.bit = 0;
    tw_ue(&w, 0);                   /* first mb */
    tw_ue(&w, 2);                   /* slice_type I */
    tw_ue(&w, 0);                   /* pps */
    tw_put(&w, 4, 0);              /* frame_num */
    tw_ue(&w, 0);                   /* idr_pic_id */
    if (ps->pocType == 0)
        tw_put(&w, 4, 0);           /* pic_order_cnt_lsb for IDR (must be 0) */
    tw_bit(&w, 0);                  /* no_output_of_prior_pics */
    tw_bit(&w, 0);                  /* long_term_reference */
    tw_se(&w, 0);                   /* slice_qp_delta */
    if (ps->deblockPresent) tw_ue(&w, 1); /* deblock disabled */
    for (int mb = 0; mb < ps->wmb * ps->hmb; mb++) {
        tw_ue(&w, 25);             /* I-slice I_PCM mb_type */
        while (w.bit & 7) tw_bit(&w, 0);
        unsigned char d[384];
        tf_read_mb384(f, mb, d);
        for (int b = 0; b < 384; b++) tw_put(&w, 8, d[b]);
    }
    sb_nal_w(s, 0x65, &w);
}

/* Emit a non-IDR reference picture made entirely of I_PCM MBs. */
static void emit_ref_pcm(SB *s, const PS *ps, const TF *f, int frameNum)
{
    Slice sl; memset(&sl, 0, sizeof sl);
    static Mb mbs[64];
    int n = ps->wmb * ps->hmb;
    for (int i = 0; i < n; i++) {
        memset(&mbs[i], 0, sizeof(Mb));
        mbs[i].kind = MB_PCM;
        mbs[i].wireType = 30;      /* P/SP mapping value+1 => I_PCM(31) */
    }
    sl.sliceType = 0; sl.firstMb = 0; sl.frameNum = frameNum;
    sl.nalRefIdc = 3; sl.qpDelta = 0; sl.deblockIdc = 1;
    sl.mbs = mbs; sl.nmb = n; sl.pcmFrame = f;
    emit_slice(s, ps, &sl);
}

/* =====================================================================
 * 10. Full MB SP model renderer (MC + clause 8.6), with K capture
 * ===================================================================== */

typedef struct {
    long long kY[16][16];
    long long kDc[2][4];
    long long kAc[2][4][16];
} SpK;

static const int tBXY[16][2] = {
    {0,0},{4,0},{0,4},{4,4},{8,0},{12,0},{8,4},{12,4},
    {0,8},{4,8},{0,12},{4,12},{8,8},{12,8},{8,12},{12,12}
};

/* Port of the chroma SP synthesis (mirrors production h264bsd_sp.c). */
static void spChromaCompModel(const unsigned char pred[64],
                              const int dc[4], const int ac[4][16],
                              int qpC, int qsC, int flag,
                              unsigned char out[64], SpK *K, int comp)
{
    long long P[8][8], PB[8][8];
    int qpR = qpC % 6, qpP = qpC / 6, qsR = qsC % 6, qsP = qsC / 6;
    int qbAc = 15 + qsP, qbDc = qbAc + 1;
    int r, c, k;
    for (r = 0; r < 8; r++)
        for (c = 0; c < 8; c++)
            P[r][c] = pred[r * 8 + c];
    for (int br = 0; br < 2; br++)
        for (int bc = 0; bc < 2; bc++) {
            long long blk[4][4];
            int y0 = br * 4, x0 = bc * 4;
            for (r = 0; r < 4; r++)
                for (c = 0; c < 4; c++) blk[r][c] = P[y0 + r][x0 + c];
            spFwd4(blk);
            for (r = 0; r < 4; r++)
                for (c = 0; c < 4; c++) PB[y0 + r][x0 + c] = blk[r][c];
        }
    long long mp[4];
    {
        /* Exact ordering of JM itrans_sp_cr: a=TL P[0][0], b=BL P[4][0],
         * c=TR P[0][4], d=BR P[4][4]. */
        long long a = PB[0][0], b = PB[4][0], c = PB[0][4], d = PB[4][4];
        mp[0] = a + b + c + d;
        mp[1] = a - b + c - d;
        mp[2] = a + b - c - d;
        mp[3] = a - b - c + d;
    }
    long long cdc[4], Kdc[4];
    for (k = 0; k < 4; k++) {
        long long kk;
        if (flag) {
            long long m = mp[k] < 0 ? -mp[k] : mp[k];
            long long qP = spRnd(m * spQq[qsR][0][0], qbDc);
            if (mp[k] < 0) qP = -qP;
            kk = qP + dc[k];
        } else {
            long long rQ = ((long long)dc[k] * spDq[qpR][0][0] *
                            spA[0][0] << qpP) >> 5;
            long long sum = mp[k] + rQ;
            long long m = sum < 0 ? -sum : sum;
            long long qS = spRnd(m * spQq[qsR][0][0], qbDc);
            if (sum < 0) qS = -qS;
            kk = qS;
        }
        Kdc[k] = kk;
        mp[k] = kk * spDq[qsR][0][0] << qsP;
    }
    cdc[0] = (mp[0]+mp[1]+mp[2]+mp[3]) >> 1;
    cdc[1] = (mp[0]+mp[1]-mp[2]-mp[3]) >> 1;
    cdc[2] = (mp[0]-mp[1]+mp[2]-mp[3]) >> 1;
    cdc[3] = (mp[0]-mp[1]-mp[2]+mp[3]) >> 1;
    if (K) for (k = 0; k < 4; k++) K->kDc[comp][k] = Kdc[k];

    for (k = 0; k < 4; k++) {
        int y0 = (k >> 1) * 4, x0 = (k & 1) * 4;
        long long C[4][4], R[4][4], Kk[4][4];
        C[0][0] = cdc[k]; Kk[0][0] = cdc[k];
        for (r = 0; r < 4; r++) {
            for (c = 0; c < 4; c++) {
                if (r == 0 && c == 0) continue;
                int scanK = -1, sk;
                for (sk = 1; sk < 16; sk++)
                    if ((int)(spScan[sk] >> 2) == r &&
                        (int)(spScan[sk] & 3) == c) { scanK = sk; break; }
                long long icof = ac[k][scanK < 0 ? 0 : scanK];
                long long pb = PB[y0 + r][x0 + c];
                long long kk;
                if (flag) {
                    long long m = pb < 0 ? -pb : pb;
                    long long qP = spRnd(m * spQq[qsR][r][c], qbAc);
                    if (pb < 0) qP = -qP;
                    kk = qP + icof;
                } else {
                    long long rQ = ((long long)icof * spDq[qpR][r][c] *
                                    spA[r][c] << qpP) >> 6;
                    long long sum = pb + rQ;
                    long long m = sum < 0 ? -sum : sum;
                    long long qS = spRnd(m * spQq[qsR][r][c], qbAc);
                    if (sum < 0) qS = -qS;
                    kk = qS;
                }
                Kk[r][c] = kk;
                C[r][c] = kk * spDq[qsR][r][c] << qsP;
            }
        }
        spInv4(C, R);
        for (r = 0; r < 4; r++)
            for (c = 0; c < 4; c++)
                out[(y0 + r) * 8 + (x0 + c)] =
                    (unsigned char)spClip(spRnd(R[r][c], 6));
        if (K)
            for (r = 0; r < 4; r++)
                for (c = 0; c < 4; c++)
                    K->kAc[comp][k][r * 4 + c] = Kk[r][c];
    }
}

/* Render one SP inter MB into dst using ref as the reference picture.
 * tChromaOff mirrors the PPS chroma_qp_index_offset for the model. */
static int tChromaOff = 0;
static void spRenderMb(TF *dst, const TF *ref, int mbAddr, int wmb,
                        const Mb *m, int qpY, int qsY, int flag, SpK *K)
{
    unsigned char pred[384];
    memset(pred, 0, sizeof pred);
    mcLumaMb(ref, mbAddr, wmb, m->mv[0][0], m->mv[0][1], pred);
    mcChromaMb(ref, mbAddr, wmb, m->mv[0][0], m->mv[0][1], pred);

    int qpC = spQpC[t_clamp(qpY + tChromaOff, 0, 51)];
    int qsC = spQpC[t_clamp(qsY + tChromaOff, 0, 51)];
    int r0 = (mbAddr / wmb) * 16, c0 = (mbAddr % wmb) * 16;
    int cr0 = (mbAddr / wmb) * 8, cc0 = (mbAddr % wmb) * 8;

    for (int b = 0; b < 16; b++) {
        int ox = tBXY[b][0], oy = tBXY[b][1];
        unsigned char pb[16], ob[16];
        for (int r = 0; r < 4; r++)
            for (int c = 0; c < 4; c++)
                pb[r * 4 + c] = pred[(oy + r) * 16 + (ox + c)];
        spBlock(pb, m->yLev[b], qpY, qsY, flag, ob, K ? K->kY[b] : NULL);
        for (int r = 0; r < 4; r++)
            for (int c = 0; c < 4; c++)
                dst->y[(r0 + oy + r) * dst->w + (c0 + ox + c)] = ob[r * 4 + c];
    }
    for (int comp = 0; comp < 2; comp++) {
        unsigned char plane[64], out[64];
        memcpy(plane, pred + (comp == 0 ? 256 : 320), 64);
        spChromaCompModel(plane, m->cDc[comp], m->cAc[comp],
                          qpC, qsC, flag, out, K, comp);
        int cw = dst->w / 2;
        unsigned char *dstp = comp == 0 ? dst->cb : dst->cr;
        for (int r = 0; r < 8; r++)
            for (int c = 0; c < 8; c++)
                dstp[(cr0 + r) * cw + (cc0 + c)] = out[r * 8 + c];
    }
}

/* =====================================================================
 * 10b. Independent deblocking model for the SP boundary-strength rule
 *      (outer MB edges bS=4, inner 4x4 edges bS=3), ported from the
 *      h264bsd native filter integer process. Uniform QP/zero offsets.
 * ===================================================================== */

static const unsigned char dbAlpha[52] = {
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,4,4,5,6,7,8,9,10,12,13,15,17,20,22,25,28,
    32,36,40,45,50,56,63,71,80,90,101,113,127,144,162,182,203,226,255,255};
static const unsigned char dbBeta[52] = {
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,2,2,2,3,3,3,3,4,4,4,6,6,7,7,8,8,9,9,10,10,
    11,11,12,12,13,13,14,14,15,15,16,16,17,17,18,18};
static const unsigned char dbTc0[52][3] = {
    {0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},
    {0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},
    {0,0,0},{0,0,1},{0,0,1},{0,0,1},{0,0,1},{0,1,1},{0,1,1},{1,1,1},
    {1,1,1},{1,1,1},{1,1,1},{1,1,2},{1,1,2},{1,1,2},{1,1,2},{1,2,3},
    {1,2,3},{2,2,3},{2,2,4},{2,3,4},{2,3,4},{3,3,5},{3,4,6},{3,4,6},
    {4,5,7},{4,5,8},{4,6,9},{5,7,10},{6,8,11},{6,8,13},{7,10,14},{8,11,16},
    {9,12,18},{10,13,20},{11,15,23},{13,17,25}};

static int dbClipI(int x, int lo, int hi) { return x < lo ? lo : (x > hi ? hi : x); }

/* Vertical luma edge: pointer at the q-side pixel of the top row; the
 * edge is between p=df[-1] and q=df[0]; filters 4 rows, stride=W. */
static void dbVerLum(unsigned char *df, int W, int bS, int alpha, int beta, int tc)
{
    for (int i = 0; i < 4; i++, df += W) {
        int p1 = df[-2], p0 = df[-1], q0 = df[0], q1 = df[1];
        if (abs(p0 - q0) >= alpha || abs(p1 - p0) >= beta || abs(q1 - q0) >= beta)
            continue;
        if (bS < 4) {
            int t = tc, tmp = tc;
            int p2 = df[-3], q2 = df[2];
            if (abs(p2 - p0) < beta) {
                int val = (p2 + ((p0 + q0 + 1) >> 1) - (p1 << 1)) >> 1;
                df[-2] = (unsigned char)dbClipI(p1 + dbClipI(val, -t, t), 0, 255);
                tmp++;
            }
            if (abs(q2 - q0) < beta) {
                int val = (q2 + ((p0 + q0 + 1) >> 1) - (q1 << 1)) >> 1;
                df[1] = (unsigned char)dbClipI(q1 + dbClipI(val, -t, t), 0, 255);
                tmp++;
            }
            int val = (((q0 - p0) << 2) + (p1 - q1) + 4) >> 3;
            int delta = dbClipI(val, -tmp, tmp);
            df[-1] = (unsigned char)dbClipI(p0 + delta, 0, 255);
            df[0] = (unsigned char)dbClipI(q0 - delta, 0, 255);
        } else {
            int tf2 = abs(p0 - q0) < ((alpha >> 2) + 2);
            int p2 = df[-3], q2 = df[2];
            if (tf2 && abs(p2 - p0) < beta) {
                int tmp = p1 + p0 + q0;
                df[-1] = (unsigned char)((p2 + 2 * tmp + q1 + 4) >> 3);
                df[-2] = (unsigned char)((p2 + tmp + 2) >> 2);
                df[-3] = (unsigned char)((2 * df[-4] + 3 * p2 + tmp + 4) >> 3);
            } else {
                df[-1] = (unsigned char)((2 * p1 + p0 + q1 + 2) >> 2);
            }
            if (tf2 && abs(q2 - q0) < beta) {
                int tmp = p0 + q0 + q1;
                df[0] = (unsigned char)((p1 + 2 * tmp + q2 + 4) >> 3);
                df[1] = (unsigned char)((tmp + q2 + 2) >> 2);
                df[2] = (unsigned char)((2 * df[3] + 3 * q2 + tmp + 4) >> 3);
            } else {
                df[0] = (unsigned char)((2 * q1 + q0 + p1 + 2) >> 2);
            }
        }
    }
}

/* Horizontal luma edge: pointer at the left q-side pixel; filters 16
 * columns (all four 4-pixel segments share bS), stride=W. */
static void dbHorLum(unsigned char *df, int W, int bS, int alpha, int beta, int tc)
{
    if (bS < 4) {
        int t = tc, tmp = tc;
        for (int i = 0; i < 16; i++, df++) {
            int p1 = df[-W * 2], p0 = df[-W], q0 = df[0], q1 = df[W];
            if (abs(p0 - q0) >= alpha || abs(p1 - p0) >= beta || abs(q1 - q0) >= beta)
                continue;
            int p2 = df[-W * 3];
            if (abs(p2 - p0) < beta) {
                int val = (p2 + ((p0 + q0 + 1) >> 1) - (p1 << 1)) >> 1;
                df[-W * 2] = (unsigned char)dbClipI(p1 + dbClipI(val, -t, t), 0, 255);
                tmp++;
            }
            int q2 = df[W * 2];
            if (abs(q2 - q0) < beta) {
                int val = (q2 + ((p0 + q0 + 1) >> 1) - (q1 << 1)) >> 1;
                df[W] = (unsigned char)dbClipI(q1 + dbClipI(val, -t, t), 0, 255);
                tmp++;
            }
            int val = ((((q0 - p0) << 2) + (p1 - q1) + 4) >> 3);
            int delta = dbClipI(val, -tmp, tmp);
            df[-W] = (unsigned char)dbClipI(p0 + delta, 0, 255);
            df[0] = (unsigned char)dbClipI(q0 - delta, 0, 255);
            tmp = tc;
        }
    } else {
        for (int i = 0; i < 16; i++, df++) {
            int p1 = df[-W * 2], p0 = df[-W], q0 = df[0], q1 = df[W];
            if (abs(p0 - q0) >= alpha || abs(p1 - p0) >= beta || abs(q1 - q0) >= beta)
                continue;
            int tf2 = abs(p0 - q0) < ((alpha >> 2) + 2);
            int p2 = df[-W * 3], q2 = df[W * 2];
            if (tf2 && abs(p2 - p0) < beta) {
                int tmp = p1 + p0 + q0;
                df[-W] = (unsigned char)((p2 + 2 * tmp + q1 + 4) >> 3);
                df[-W * 2] = (unsigned char)((p2 + tmp + 2) >> 2);
                df[-W * 3] = (unsigned char)((2 * df[-W * 4] + 3 * p2 + tmp + 4) >> 3);
            } else {
                df[-W] = (unsigned char)((2 * p1 + p0 + q1 + 2) >> 2);
            }
            if (tf2 && abs(q2 - q0) < beta) {
                int tmp = p0 + q0 + q1;
                df[0] = (unsigned char)((p1 + 2 * tmp + q2 + 4) >> 3);
                df[W] = (unsigned char)((tmp + q2 + 2) >> 2);
                df[W * 2] = (unsigned char)((2 * df[W * 3] + 3 * q2 + tmp + 4) >> 3);
            } else {
                df[0] = (unsigned char)((2 * q1 + q0 + p1 + 2) >> 2);
            }
        }
    }
}

/* Vertical chroma edge (2 rows per call), bS 3/4. */
static void dbVerChr(unsigned char *df, int W, int bS, int alpha, int beta, int tc)
{
    for (int row = 0; row < 2; row++, df += W) {
        int p1 = df[-2], p0 = df[-1], q0 = df[0], q1 = df[1];
        if (abs(p0 - q0) >= alpha || abs(p1 - p0) >= beta || abs(q1 - q0) >= beta)
            continue;
        if (bS < 4) {
            int t = tc + 1;
            int delta = dbClipI(((((q0 - p0) << 2) + (p1 - q1) + 4) >> 3), -t, t);
            df[-1] = (unsigned char)dbClipI(p0 + delta, 0, 255);
            df[0] = (unsigned char)dbClipI(q0 - delta, 0, 255);
        } else {
            df[-1] = (unsigned char)((2 * p1 + p0 + q1 + 2) >> 2);
            df[0] = (unsigned char)((2 * q1 + q0 + p1 + 2) >> 2);
        }
    }
}

/* Horizontal chroma edge (8 columns), bS 3/4. */
static void dbHorChr(unsigned char *df, int W, int bS, int alpha, int beta, int tc)
{
    if (bS < 4) {
        int t = tc + 1;
        for (int i = 0; i < 8; i++, df++) {
            int p1 = df[-W * 2], p0 = df[-W], q0 = df[0], q1 = df[W];
            if (abs(p0 - q0) >= alpha || abs(p1 - p0) >= beta || abs(q1 - q0) >= beta)
                continue;
            int delta = dbClipI(((((q0 - p0) << 2) + (p1 - q1) + 4) >> 3), -t, t);
            df[-W] = (unsigned char)dbClipI(p0 + delta, 0, 255);
            df[0] = (unsigned char)dbClipI(q0 - delta, 0, 255);
        }
    } else {
        for (int i = 0; i < 8; i++, df++) {
            int p1 = df[-W * 2], p0 = df[-W], q0 = df[0], q1 = df[W];
            if (abs(p0 - q0) >= alpha || abs(p1 - p0) >= beta || abs(q1 - q0) >= beta)
                continue;
            df[-W] = (unsigned char)((2 * p1 + p0 + q1 + 2) >> 2);
            df[0] = (unsigned char)((2 * q1 + q0 + p1 + 2) >> 2);
        }
    }
}

/* Apply the SP bS rule filter to a fully reconstructed frame. All MBs are
 * SP with the same normal QP and zero filter offsets; frame borders are not
 * filtered. Traversal mirrors h264bsdFilterPicture/FilterLuma/FilterChroma. */
static void dbApplySp(TF *f, int qpY)
{
    int W = f->w, cw = f->w / 2;
    int qIdx = t_clamp(qpY, 0, 51);
    int alpha = dbAlpha[qIdx], beta = dbBeta[qIdx];
    int tcInner = dbTc0[qIdx][2]; /* bS=3 -> tc0[bS-1] */
    int qpC = spQpC[qIdx];
    int cAlpha = dbAlpha[qpC], cBeta = dbBeta[qpC], cTc = dbTc0[qpC][2];

    for (int mbRow = 0; mbRow < f->hmb; mbRow++) {
        for (int mbCol = 0; mbCol < f->wmb; mbCol++) {
            int mx = mbCol * 16, my = mbRow * 16;
            int cx = mbCol * 8, cy = mbRow * 8;

            /* ---- luma: four 4-row block rows ---- */
            unsigned char *yd = f->y + my * W + mx;
            for (int br = 0; br < 4; br++) {
                unsigned char *ptr = yd + br * 4 * W;
                /* vertical edges of this block row; the first segment is
                 * the MB outer-left edge (bS=4, present only with a left
                 * neighbour), the other three are inner 4x4 edges (bS=3). */
                if (mbCol > 0)
                    dbVerLum(ptr, W, 4, alpha, beta, tcInner);
                dbVerLum(ptr + 4, W, 3, alpha, beta, tcInner);
                dbVerLum(ptr + 8, W, 3, alpha, beta, tcInner);
                dbVerLum(ptr + 12, W, 3, alpha, beta, tcInner);
                /* horizontal edge at the top of this block row: the first
                 * is the MB outer-top edge (bS=4 with an above neighbour),
                 * the remaining three are inner edges (bS=3). */
                int bH = (br == 0) ? (mbRow > 0 ? 4 : 0) : 3;
                if (bH)
                    dbHorLum(ptr, W, bH, alpha, beta, tcInner);
            }
            /* ---- chroma Cb and Cr, two 4-row block halves ---- */
            for (int comp = 0; comp < 2; comp++) {
                unsigned char *base = (comp == 0 ? f->cb : f->cr)
                                      + cy * cw + cx;
                int cA = cAlpha, cB = cBeta, cT = cTc;
                /* top chroma half (rows 0..3) */
                if (mbCol > 0) {
                    dbVerChr(base, cw, 4, cA, cB, cT);
                    dbVerChr(base + 2 * cw, cw, 4, cA, cB, cT);
                }
                dbVerChr(base + 4, cw, 3, cA, cB, cT);
                dbVerChr(base + 2 * cw + 4, cw, 3, cA, cB, cT);
                if (mbRow > 0)
                    dbHorChr(base, cw, 4, cA, cB, cT);
                /* bottom chroma half (rows 4..7) */
                unsigned char *d1 = base + 4 * cw;
                if (mbCol > 0) {
                    dbVerChr(d1, cw, 4, cA, cB, cT);
                    dbVerChr(d1 + 2 * cw, cw, 4, cA, cB, cT);
                }
                dbVerChr(d1 + 4, cw, 3, cA, cB, cT);
                dbVerChr(d1 + 2 * cw + 4, cw, 3, cA, cB, cT);
                dbHorChr(d1, cw, 3, cA, cB, cT);
            }
        }
    }
}

/* =====================================================================
 * 11. Dev dump main: emit streams + independent-model YUV for JM check.
 * ===================================================================== */

#ifdef SP_DEV_MAIN
static void dev_write_file(const char *path, const unsigned char *d, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(3); }
    fwrite(d, 1, n, f);
    fclose(f);
}

static void dev_write_yuv(const TF *f, const char *path)
{
    size_t ys = (size_t)f->w * f->h;
    unsigned char *buf = (unsigned char *)malloc(ys * 3 / 2);
    memcpy(buf, f->y, ys);
    memcpy(buf + ys, f->cb, ys / 4);
    memcpy(buf + ys + ys / 4, f->cr, ys / 4);
    dev_write_file(path, buf, ys * 3 / 2);
    free(buf);
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : ".";
    char path[1024];
    PS ps; memset(&ps, 0, sizeof ps);
    ps.wmb = 1; ps.hmb = 1; ps.pocType = 2; ps.maxRefFrames = 3;
    ps.levelIdc = 11; ps.qpInit = 26; ps.qsInit = 26;
    ps.chromaQpOffset = 0; ps.deblockPresent = 1; ps.numRefL0Default = 1;

    TF *refB = tf_new(1, 1); tf_pattern(refB, 0);

    /* dev stream 1: flag=1 secondary-style, zero residual */
    {
        SB sb; sb_init(&sb);
        build_sps(&sb, &ps); build_pps(&sb, &ps);
        emit_idr_pcm(&sb, &ps, refB);
        Mb m; memset(&m, 0, sizeof m);
        m.kind = MB_P16; m.wireType = 0; m.cbp = 0;
        Slice sl; memset(&sl, 0, sizeof sl);
        sl.sliceType = 3; sl.firstMb = 0; sl.frameNum = 1; sl.nalRefIdc = 3;
        sl.qpDelta = 0; sl.qsDelta = -3; sl.spFlag = 1;
        sl.deblockIdc = 1; sl.mbs = &m; sl.nmb = 1;
        emit_slice(&sb, &ps, &sl);
        snprintf(path, sizeof path, "%s/dev_zero.264", dir);
        dev_write_file(path, sb.d, sb.n);
        TF *exp = tf_new(1, 1);
        SpK K; memset(&K, 0, sizeof K);
        spRenderMb(exp, refB, 0, 1, &m, 26, 23, 1, &K);
        snprintf(path, sizeof path, "%s/dev_zero.model.yuv", dir);
        dev_write_yuv(exp, path);
        printf("dev_zero stream=%zu model written\n", sb.n);
        free(sb.d); tf_free(exp);
    }

    /* dev stream 2: flag=0 primary with dense residual levels */
    {
        SB sb; sb_init(&sb);
        build_sps(&sb, &ps); build_pps(&sb, &ps);
        emit_idr_pcm(&sb, &ps, refB);
        Mb m; memset(&m, 0, sizeof m);
        m.kind = MB_P16; m.wireType = 0; m.cbp = 47;
        for (int b = 0; b < 16; b++)
            for (int k = 0; k < 16; k++) {
                int v = ((b * 7 + k * 13 + (k == 0 ? 3 : 0)) % 5) - 2;
                if (k >= 13) v = (k & 1) ? -1 : 1;
                m.yLev[b][k] = v;
            }
        for (int c = 0; c < 2; c++)
            for (int k = 0; k < 4; k++)
                m.cDc[c][k] = ((c * 3 + k * 5) % 5) - 2;
        for (int c = 0; c < 2; c++)
            for (int b2 = 0; b2 < 4; b2++)
                for (int k = 1; k < 16; k++)
                    m.cAc[c][b2][k] = ((c + b2 + k * 3) % 5) - 2;
        Slice sl; memset(&sl, 0, sizeof sl);
        sl.sliceType = 3; sl.firstMb = 0; sl.frameNum = 1; sl.nalRefIdc = 3;
        sl.qpDelta = 0; sl.qsDelta = -3; sl.spFlag = 0;
        sl.deblockIdc = 1; sl.mbs = &m; sl.nmb = 1;
        emit_slice(&sb, &ps, &sl);
        snprintf(path, sizeof path, "%s/dev_dense.264", dir);
        dev_write_file(path, sb.d, sb.n);
        TF *exp = tf_new(1, 1);
        SpK K; memset(&K, 0, sizeof K);
        spRenderMb(exp, refB, 0, 1, &m, 26, 23, 0, &K);
        snprintf(path, sizeof path, "%s/dev_dense.model.yuv", dir);
        dev_write_yuv(exp, path);
        printf("dev_dense stream=%zu model written\n", sb.n);
        free(sb.d); tf_free(exp);
    }

    tf_free(refB);
    return 0;
}
#endif

/* =====================================================================
 * 12. Test cases
 * ===================================================================== */

static int tf_equal(const TF *a, const TF *b)
{
    size_t ys = (size_t)a->w * a->h;
    if (a->w != b->w || a->h != b->h) return 0;
    if (memcmp(a->y, b->y, ys)) return 0;
    if (memcmp(a->cb, b->cb, ys / 4)) return 0;
    if (memcmp(a->cr, b->cr, ys / 4)) return 0;
    return 1;
}

static PS make_ps(int wmb, int hmb, int poc, int maxRef,
                  int qp, int qs, int deblock)
{
    PS p;
    memset(&p, 0, sizeof p);
    p.wmb = wmb; p.hmb = hmb; p.pocType = poc; p.maxRefFrames = maxRef;
    p.levelIdc = (wmb * hmb <= 4) ? 11 : 20;
    p.qpInit = qp; p.qsInit = qs; p.chromaQpOffset = 0;
    p.deblockPresent = deblock; p.numRefL0Default = 1;
    return p;
}

/* Deterministic small residual matrix used by several cases (validated
 * against h264bsd's own CAVLC decoder and JM). */
static void fill_demo_mb(Mb *m, int seed)
{
    memset(m, 0, sizeof *m);
    m->kind = MB_P16; m->wireType = 0; m->cbp = 47;
    for (int b = 0; b < 16; b++)
        for (int k = 0; k < 16; k++) {
            int v = ((b * 7 + k * 13 + seed * 5 + (k == 0 ? 3 : 0)) % 5) - 2;
            if (k >= 13) v = (k & 1) ? -1 : 1;
            m->yLev[b][k] = v;
        }
    for (int c = 0; c < 2; c++)
        for (int k = 0; k < 4; k++)
            m->cDc[c][k] = ((c * 3 + k * 5 + seed) % 5) - 2;
    for (int c = 0; c < 2; c++)
        for (int b = 0; b < 4; b++)
            for (int k = 1; k < 16; k++)
                m->cAc[c][b][k] = ((c + b + k * 3 + seed) % 5) - 2;
    mb_compute_tot(m);
}

static long long qsQuantCoef(long long coef, int qs, int r, int c, int extra)
{
    int rem = qs % 6, per = qs / 6, qb = 15 + per + extra;
    long long m = coef < 0 ? -coef : coef;
    long long q = spRnd(m * spQq[rem][r][c], qb);
    return coef < 0 ? -q : q;
}

/* Split an Annex-B buffer into NAL chunks (each including its start code). */
static int split_nals(const unsigned char *d, size_t len, NalChunk *out, int max)
{
    int n = 0;
    size_t i = 0, start = (size_t)-1;
    for (i = 0; i + 3 <= len; i++) {
        if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) {
            if (start != (size_t)-1 && n < max)
                out[n++] = (NalChunk){d + start, i - start};
            start = i; i += 2;
        }
    }
    if (start != (size_t)-1 && n < max)
        out[n++] = (NalChunk){d + start, len - start};
    return n;
}

static void drain_frames(storage_t *s, TFrameList *fl)
{
    u32 id, idr, err; u8 *p;
    while ((p = h264bsdNextOutputPicture(s, &id, &idr, &err)) != NULL) {
        u32 w = h264bsdPicWidth(s) * 16u;
        u32 h = h264bsdPicHeight(s) * 16u;
        fl_add(fl, p, (size_t)w * h * 3 / 2, id, idr, err);
    }
}

/* Feed one NAL chunk, re-feeding on the HDRS_RDY activation handshake
 * (consumed==0) exactly like the whole-buffer decode loop. Returns the
 * decoder status of the final call. */
static u32 feed_chunk(storage_t *s, const NalChunk *c, unsigned picId,
                      TFrameList *fl)
{
    u32 consumed = 0, r = H264BSD_RDY;
    for (int guard = 0; guard < 16; guard++) {
        consumed = 0;
        r = h264bsdDecode(s, (u8 *)c->p, (u32)c->n, picId + (unsigned)guard,
                          &consumed);
        drain_frames(s, fl);
        if (r == H264BSD_ERROR || r == H264BSD_PARAM_SET_ERROR ||
            r == H264BSD_MEMALLOC_ERROR)
            return r;
        if (consumed > 0)
            return r;
        /* consumed==0: HDRS_RDY / pending activation -> re-feed same NAL */
    }
    return r;
}

/* ---------- group syntax: slice_type 3/8 and header wiring ---------- */

static int case_syntax_sp_types(void)
{
    /* slice_type 3, primary-ish flag=1, Qs=26, zero residual P16 */
    {
        PS ps = make_ps(1, 1, 2, 3, 26, 26, 1);
        TF *ref = tf_new(1, 1); tf_pattern(ref, 2);
        Mb m; memset(&m, 0, sizeof m); m.kind = MB_P16; m.wireType = 0;
        TF *exp = tf_new(1, 1);
        spRenderMb(exp, ref, 0, 1, &m, 26, 26, 1, NULL);
        SB sb; sb_init(&sb);
        build_sps(&sb, &ps); build_pps(&sb, &ps);
        emit_idr_pcm(&sb, &ps, ref);
        Slice sl; memset(&sl, 0, sizeof sl);
        sl.sliceType = 3; sl.frameNum = 1; sl.nalRefIdc = 3;
        sl.qsDelta = 0; sl.spFlag = 1; sl.deblockIdc = 1;
        sl.mbs = &m; sl.nmb = 1; sl.picW = 1;
        emit_slice(&sb, &ps, &sl);
        TFrameList fl; memset(&fl, 0, sizeof fl);
        int fatal = decode_stream(sb.d, sb.n, 0, 0, &fl);
        TASK_CHECK(fatal == 0);
        TASK_CHECK(fl.n == 2);
        TASK_CHECK(tf_compare_bytes(exp, fl.f[1].yuv, fl.f[1].bytes, "sp3"));
        fl_free(&fl); free(sb.d); tf_free(exp); tf_free(ref);
    }
    /* slice_type 8 (SP+5), flag=0, Qs=23 with a real residual */
    {
        PS ps = make_ps(1, 1, 2, 3, 26, 26, 1);
        TF *ref = tf_new(1, 1); tf_pattern(ref, 3);
        Mb m; fill_demo_mb(&m, 1);
        TF *exp = tf_new(1, 1);
        spRenderMb(exp, ref, 0, 1, &m, 26, 23, 0, NULL);
        SB sb; sb_init(&sb);
        build_sps(&sb, &ps); build_pps(&sb, &ps);
        emit_idr_pcm(&sb, &ps, ref);
        Slice sl; memset(&sl, 0, sizeof sl);
        sl.sliceType = 8; sl.frameNum = 1; sl.nalRefIdc = 3;
        sl.qpDelta = 0; sl.qsDelta = -3; sl.spFlag = 0; sl.deblockIdc = 1;
        sl.mbs = &m; sl.nmb = 1; sl.picW = 1; sl.pic = &m; sl.picN = 1;
        emit_slice(&sb, &ps, &sl);
        TFrameList fl; memset(&fl, 0, sizeof fl);
        int fatal = decode_stream(sb.d, sb.n, 0, 0, &fl);
        TASK_CHECK(fatal == 0);
        TASK_CHECK(fl.n == 2);
        TASK_CHECK(tf_compare_bytes(exp, fl.f[1].yuv, fl.f[1].bytes, "sp8"));
        fl_free(&fl); free(sb.d); tf_free(exp); tf_free(ref);
    }
    return 0;
}

static int case_syntax_poc_type0(void)
{
    PS ps = make_ps(1, 1, 0, 3, 26, 26, 1);
    TF *ref = tf_new(1, 1); tf_pattern(ref, 5);
    Mb m; memset(&m, 0, sizeof m); m.kind = MB_P16; m.wireType = 0;
    TF *exp = tf_new(1, 1);
    spRenderMb(exp, ref, 0, 1, &m, 26, 26, 1, NULL);
    SB sb; sb_init(&sb);
    build_sps(&sb, &ps); build_pps(&sb, &ps);
    emit_idr_pcm(&sb, &ps, ref);   /* IDR poc_lsb is forced to 0 */
    Slice sl; memset(&sl, 0, sizeof sl);
    sl.sliceType = 3; sl.frameNum = 1; sl.pocLsb = 2; sl.nalRefIdc = 3;
    sl.qsDelta = 0; sl.spFlag = 1; sl.deblockIdc = 1;
    sl.mbs = &m; sl.nmb = 1; sl.picW = 1;
    emit_slice(&sb, &ps, &sl);
    TFrameList fl; memset(&fl, 0, sizeof fl);
    int fatal = decode_stream(sb.d, sb.n, 0, 0, &fl);
    TASK_CHECK(fatal == 0);
    TASK_CHECK(fl.n == 2);
    TASK_CHECK(tf_compare_bytes(exp, fl.f[1].yuv, fl.f[1].bytes, "poc0"));
    fl_free(&fl); free(sb.d); tf_free(exp); tf_free(ref);
    return 0;
}

static int case_syntax_unsupported(void)
{
    PS ps = make_ps(1, 1, 2, 3, 26, 26, 1);
    TF *ref = tf_new(1, 1); tf_pattern(ref, 0);

    /* 1) CABAC PPS (entropy_coding_mode_flag=1) must be rejected. */
    {
        SB sb; sb_init(&sb);
        build_sps(&sb, &ps);
        unsigned char pb[256]; TW w; w.b = pb; w.cap = sizeof pb; w.bit = 0;
        tw_ue(&w, 0); tw_ue(&w, 0); tw_bit(&w, 1);
        sb_nal_w(&sb, 0x68, &w);
        TFrameList fl; memset(&fl, 0, sizeof fl);
        TASK_CHECK(decode_stream(sb.d, sb.n, 0, 0, &fl) != 0);
        TASK_CHECK(fl.n == 0);
        fl_free(&fl); free(sb.d);
    }
    /* 2) SI slice_type 4, 3) B slice_type 1, 4) SP inside an IDR NAL,
     * 5) slice_qs_delta pushing Qs above 51. */
    for (int variant = 0; variant < 4; variant++) {
        SB sb; sb_init(&sb);
        build_sps(&sb, &ps); build_pps(&sb, &ps);
        emit_idr_pcm(&sb, &ps, ref);
        if (variant == 0 || variant == 1 || variant == 3) {
            Mb skip; memset(&skip, 0, sizeof skip); skip.kind = MB_SKIP;
            Slice sl; memset(&sl, 0, sizeof sl);
            sl.sliceType = (variant == 0) ? 4 : (variant == 1 ? 1 : 3);
            sl.frameNum = 1; sl.nalRefIdc = 3; sl.qpDelta = 0;
            sl.qsDelta = (variant == 3) ? 26 : 0; sl.spFlag = 1;
            sl.deblockIdc = 1; sl.mbs = &skip; sl.nmb = 1; sl.picW = 1;
            emit_slice(&sb, &ps, &sl);
        } else {
            /* SP slice type inside an IDR NAL header (0x65). */
            unsigned char pb[256]; TW w; w.b = pb; w.cap = sizeof pb; w.bit = 0;
            tw_ue(&w, 0); tw_ue(&w, 3); tw_rbsp_stop(&w);
            sb_nal(&sb, 0x65, w.b, (w.bit + 7) / 8);
        }
        TFrameList fl; memset(&fl, 0, sizeof fl);
        int fatal = decode_stream(sb.d, sb.n, 0, 0, &fl);
        TASK_CHECK(fatal != 0);
        TASK_CHECK(fl.n <= 1); /* only the preceding IDR may be output */
        fl_free(&fl); free(sb.d);
    }
    tf_free(ref);
    return 0;
}

/* ---------- group syntax: Qs range / chroma QP mapping ---------- */

static int case_syntax_qs_chroma_mapping(void)
{
    /* PPS chroma_qp_index_offset=+2; luma QP=26, luma Qs=28. The chroma
     * parameters map through the H.264 QpC table: QP_c=QpC[28]=28 and
     * Qs_c=QpC[30]=29 (non-identity), exercising the production mapping
     * in h264bsd_sp.c against the independent model. */
    PS ps = make_ps(1, 1, 2, 3, 26, 28, 1);
    ps.chromaQpOffset = 2;
    TF *ref = tf_new(1, 1); tf_pattern(ref, 4);
    Mb m; fill_demo_mb(&m, 13);
    TF *exp = tf_new(1, 1);
    tChromaOff = 2;
    spRenderMb(exp, ref, 0, 1, &m, 26, 28, 0, NULL);
    tChromaOff = 0;
    SB sb; sb_init(&sb);
    build_sps(&sb, &ps); build_pps(&sb, &ps);
    emit_idr_pcm(&sb, &ps, ref);
    Slice sl; memset(&sl, 0, sizeof sl);
    sl.sliceType = 3; sl.frameNum = 1; sl.nalRefIdc = 3;
    sl.qpDelta = 0; sl.qsDelta = 0; sl.spFlag = 0; sl.deblockIdc = 1;
    sl.mbs = &m; sl.nmb = 1; sl.picW = 1; sl.pic = &m; sl.picN = 1;
    emit_slice(&sb, &ps, &sl);
    TFrameList fl; memset(&fl, 0, sizeof fl);
    int fatal = decode_stream(sb.d, sb.n, 0, 0, &fl);
    TASK_CHECK(fatal == 0);
    TASK_CHECK(fl.n == 2);
    TASK_CHECK(tf_compare_bytes(exp, fl.f[1].yuv, fl.f[1].bytes, "qs-chroma-map"));
    fl_free(&fl); free(sb.d); tf_free(exp); tf_free(ref);
    return 0;
}

/* ---------- group switching: all partitions + residuals ---------- */

static int case_switch_partitions(void)
{
    PS ps = make_ps(2, 2, 2, 3, 26, 26, 1);   /* QP26 / Qs24 below */
    ps.qsInit = 26;
    TF *ref = tf_new(2, 2); tf_pattern(ref, 2);
    Mb pic[4];
    memset(pic, 0, sizeof pic);
    fill_demo_mb(&pic[0], 2);   /* P_L0_16x16 */
    pic[0].kind = MB_P16; pic[0].wireType = 0;
    fill_demo_mb(&pic[1], 3);   /* P_L0_L0_16x8 */
    pic[1].kind = MB_P16x8; pic[1].wireType = 1;
    fill_demo_mb(&pic[2], 4);   /* P_L0_L0_8x16 */
    pic[2].kind = MB_P8x16; pic[2].wireType = 2;
    fill_demo_mb(&pic[3], 5);   /* P_8x8 with every sub-partition */
    pic[3].kind = MB_P8x8; pic[3].wireType = 3;
    pic[3].subType[0] = 0;      /* 8x8 */
    pic[3].subType[1] = 1;      /* 8x4 */
    pic[3].subType[2] = 2;      /* 4x8 */
    pic[3].subType[3] = 3;      /* 4x4 */
    for (int i = 0; i < 4; i++) mb_compute_tot(&pic[i]);

    TF *exp = tf_new(2, 2);
    for (int a = 0; a < 4; a++)
        spRenderMb(exp, ref, a, 2, &pic[a], 26, 24, 0, NULL);

    SB sb; sb_init(&sb);
    build_sps(&sb, &ps); build_pps(&sb, &ps);
    emit_idr_pcm(&sb, &ps, ref);
    Slice sl; memset(&sl, 0, sizeof sl);
    sl.sliceType = 3; sl.frameNum = 1; sl.nalRefIdc = 3;
    sl.qpDelta = 0; sl.qsDelta = -2; sl.spFlag = 0; /* Qs=24, across /6 */
    sl.deblockIdc = 1;
    sl.mbs = pic; sl.nmb = 4; sl.pic = pic; sl.picN = 4; sl.picW = 2; sl.sliceId = 0;
    emit_slice(&sb, &ps, &sl);
    TFrameList fl; memset(&fl, 0, sizeof fl);
    int fatal = decode_stream(sb.d, sb.n, 0, 0, &fl);
    TASK_CHECK(fatal == 0);
    TASK_CHECK(fl.n == 2);
    TASK_CHECK(tf_compare_bytes(exp, fl.f[1].yuv, fl.f[1].bytes, "partitions"));
    fl_free(&fl); free(sb.d); tf_free(exp); tf_free(ref);
    return 0;
}

/* ---------- group switching: skip / intra16 / I_PCM in one SP slice ---------- */

static int case_switch_skip_intra_pcm(void)
{
    PS ps = make_ps(2, 2, 2, 3, 26, 26, 1);
    TF *ref = tf_new(2, 2); tf_pattern(ref, 0);
    TF *pcm = tf_new(2, 2); tf_pattern(pcm, 7);

    Mb pic[4];
    memset(pic, 0, sizeof pic);
    pic[0].kind = MB_SKIP;
    pic[1].kind = MB_PCM; pic[1].wireType = 30;
    pic[2].kind = MB_I16V; pic[2].wireType = 6; pic[2].cbp = 0; pic[2].qpDelta = 0;
    pic[3].kind = MB_SKIP;
    for (int i = 0; i < 4; i++) mb_compute_tot(&pic[i]);

    TF *exp = tf_new(2, 2);
    /* mb0 skip: SP synthesis of zero residual over the IDR reference */
    spRenderMb(exp, ref, 0, 2, &pic[0], 26, 26, 1, NULL);
    /* mb1 I_PCM: exact bytes from the dedicated PCM frame */
    {
        unsigned char d[384];
        tf_read_mb384(pcm, 1, d);
        tf_write_mb384(exp, 1, d);
    }
    /* mb3 skip at (col1,row1) references the IDR */
    spRenderMb(exp, ref, 3, 2, &pic[3], 26, 26, 1, NULL);
    /* mb2 I_16x16 vertical (luma mode 0, chroma vertical mode 2) with no
     * residual: copy the reconstructed top neighbour (mb0 bottom rows). */
    {
        int W = exp->w, cw = exp->w / 2;
        for (int y = 0; y < 16; y++)
            memcpy(exp->y + 16 * W + y * W, exp->y + 15 * W, 16);
        for (int y = 0; y < 8; y++) {
            memcpy(exp->cb + 8 * cw + y * cw, exp->cb + 7 * cw, 8);
            memcpy(exp->cr + 8 * cw + y * cw, exp->cr + 7 * cw, 8);
        }
    }

    SB sb; sb_init(&sb);
    build_sps(&sb, &ps); build_pps(&sb, &ps);
    emit_idr_pcm(&sb, &ps, ref);
    Slice sl; memset(&sl, 0, sizeof sl);
    sl.sliceType = 3; sl.frameNum = 1; sl.nalRefIdc = 3;
    sl.qsDelta = 0; sl.spFlag = 1; sl.deblockIdc = 1;
    sl.mbs = pic; sl.nmb = 4; sl.pic = pic; sl.picN = 4; sl.picW = 2;
    sl.pcmFrame = pcm; sl.sliceId = 0;
    emit_slice(&sb, &ps, &sl);
    TFrameList fl; memset(&fl, 0, sizeof fl);
    int fatal = decode_stream(sb.d, sb.n, 0, 0, &fl);
    TASK_CHECK(fatal == 0);
    TASK_CHECK(fl.n == 2);
    TASK_CHECK(tf_compare_bytes(exp, fl.f[1].yuv, fl.f[1].bytes, "skip-intra-pcm"));
    fl_free(&fl); free(sb.d); tf_free(exp); tf_free(ref); tf_free(pcm);
    return 0;
}

/* ---------- group switching: two slices, deblock on, per-slice SP state ---- */

static int case_switch_deblock_multislice(void)
{
    PS ps = make_ps(2, 2, 2, 3, 26, 26, 1);
    TF *ref = tf_new(2, 2); tf_pattern(ref, 1);
    Mb pic[4];
    memset(pic, 0, sizeof pic);
    fill_demo_mb(&pic[0], 6); pic[0].kind = MB_P16; pic[0].wireType = 0;
    pic[1].kind = MB_SKIP;
    fill_demo_mb(&pic[2], 8); pic[2].kind = MB_P16; pic[2].wireType = 0;
    pic[3].kind = MB_SKIP;
    for (int i = 0; i < 4; i++) mb_compute_tot(&pic[i]);
    static const int mbSlice[4] = {0, 0, 1, 1};

    TF *exp = tf_new(2, 2);
    spRenderMb(exp, ref, 0, 2, &pic[0], 26, 23, 1, NULL); /* slice0 flag=1 */
    spRenderMb(exp, ref, 1, 2, &pic[1], 26, 23, 1, NULL);
    spRenderMb(exp, ref, 2, 2, &pic[2], 26, 23, 0, NULL); /* slice1 flag=0 */
    spRenderMb(exp, ref, 3, 2, &pic[3], 26, 23, 0, NULL);
    dbApplySp(exp, 26);   /* deblock thresholds use normal QP */

    SB sb; sb_init(&sb);
    build_sps(&sb, &ps); build_pps(&sb, &ps);
    emit_idr_pcm(&sb, &ps, ref);
    Slice s0; memset(&s0, 0, sizeof s0);
    s0.sliceType = 3; s0.firstMb = 0; s0.frameNum = 1; s0.nalRefIdc = 3;
    s0.qsDelta = -3; s0.spFlag = 1; s0.deblockIdc = 0;
    s0.mbs = pic; s0.nmb = 2; s0.pic = pic; s0.picN = 4; s0.picW = 2;
    s0.mbSlice = mbSlice; s0.sliceId = 0;
    emit_slice(&sb, &ps, &s0);
    Slice s1; memset(&s1, 0, sizeof s1);
    s1.sliceType = 3; s1.firstMb = 2; s1.frameNum = 1; s1.nalRefIdc = 3;
    s1.qsDelta = -3; s1.spFlag = 0; s1.deblockIdc = 0;
    s1.mbs = pic + 2; s1.nmb = 2; s1.pic = pic; s1.picN = 4; s1.picW = 2;
    s1.mbSlice = mbSlice; s1.sliceId = 1;
    emit_slice(&sb, &ps, &s1);
    TFrameList fl; memset(&fl, 0, sizeof fl);
    int fatal = decode_stream(sb.d, sb.n, 0, 0, &fl);
    TASK_CHECK(fatal == 0);
    TASK_CHECK(fl.n == 2); /* IDR + completed SP picture */
    TASK_CHECK(tf_compare_bytes(exp, fl.f[1].yuv, fl.f[1].bytes, "deblock-multislice"));
    fl_free(&fl); free(sb.d); tf_free(exp); tf_free(ref);
    return 0;
}

/* ---------- group reference: primary/secondary convergence + DPB follow ---- */

/* Build the paired SP MB levels that converge on a shared Qs synthesis. */
static void build_convergence_pair(const TF *refB, const TF *refA,
                                   Mb *mB, Mb *mA, TF *expT)
{
    fill_demo_mb(mB, 11);
    SpK KB; memset(&KB, 0, sizeof KB);
    spRenderMb(expT, refB, 0, 1, mB, 26, 23, 0, &KB);

    memset(mA, 0, sizeof *mA);
    mA->kind = MB_P16; mA->wireType = 0; mA->cbp = 47;
    int sinv[16];
    for (int k = 0; k < 16; k++) sinv[spScan[k]] = k;

    /* Luma: solve secondary scan levels from shared raster K. */
    unsigned char pred[384];
    mcLumaMb(refA, 0, 1, 0, 0, pred);
    for (int b = 0; b < 16; b++) {
        long long F[4][4];
        int ox = tBXY[b][0], oy = tBXY[b][1];
        for (int r = 0; r < 4; r++)
            for (int c = 0; c < 4; c++)
                F[r][c] = pred[(oy + r) * 16 + (ox + c)];
        spFwd4(F);
        for (int r = 0; r < 4; r++)
            for (int c = 0; c < 4; c++) {
                long long qP = qsQuantCoef(F[r][c], 23, r, c, 0);
                long long lvl = KB.kY[b][r * 4 + c] - qP;
                mA->yLev[b][sinv[r * 4 + c]] = (int)lvl;
            }
    }
    mcChromaMb(refA, 0, 1, 0, 0, pred);
    for (int comp = 0; comp < 2; comp++) {
        const unsigned char *plane = pred + (comp == 0 ? 256 : 320);
        long long PB[8][8];
        for (int br = 0; br < 2; br++)
            for (int bc = 0; bc < 2; bc++) {
                long long blk[4][4];
                int y0 = br * 4, x0 = bc * 4;
                for (int r = 0; r < 4; r++)
                    for (int c = 0; c < 4; c++) blk[r][c] = plane[(y0 + r) * 8 + x0 + c];
                spFwd4(blk);
                for (int r = 0; r < 4; r++)
                    for (int c = 0; c < 4; c++) PB[y0 + r][x0 + c] = blk[r][c];
            }
        long long a = PB[0][0], b = PB[4][0], cc = PB[0][4], d = PB[4][4];
        long long mp[4] = { a + b + cc + d, a - b + cc - d,
                             a + b - cc - d, a - b - cc + d };
        for (int k = 0; k < 4; k++) {
            long long qP = qsQuantCoef(mp[k], 23, 0, 0, 1);
            mA->cDc[comp][k] = (int)(KB.kDc[comp][k] - qP);
        }
        for (int blk = 0; blk < 4; blk++) {
            int y0 = (blk >> 1) * 4, x0 = (blk & 1) * 4;
            for (int r = 0; r < 4; r++)
                for (int c = 0; c < 4; c++) {
                    if (r == 0 && c == 0) continue;
                    long long pb = PB[y0 + r][x0 + c];
                    long long qP = qsQuantCoef(pb, 23, r, c, 0);
                    long long lvl = KB.kAc[comp][blk][r * 4 + c] - qP;
                    mA->cAc[comp][blk][sinv[r * 4 + c]] = (int)lvl;
                }
        }
    }
    mb_compute_tot(mA);
}

static int case_reference_convergence_pair(void)
{
    PS ps = make_ps(1, 1, 2, 3, 26, 26, 1);
    TF *refB = tf_new(1, 1); tf_pattern(refB, 0);
    TF *refA = tf_new(1, 1); tf_pattern(refA, 1);
    TF *expT = tf_new(1, 1);
    Mb mB, mA;
    build_convergence_pair(refB, refA, &mB, &mA, expT);
    TF *expA = tf_new(1, 1);
    spRenderMb(expA, refA, 0, 1, &mA, 26, 23, 1, NULL);
    TASK_CHECK(tf_equal(expA, expT)); /* construction converges in model */

    Mb skip; memset(&skip, 0, sizeof skip); skip.kind = MB_SKIP;
    Mb wrongP; memset(&wrongP, 0, sizeof wrongP);
    wrongP.kind = MB_P16; wrongP.wireType = 0; wrongP.cbp = 0;

    /* Stream B: primary SP (flag=0) + following P-skip (references SP)
     * + a reorder P that explicitly selects the IDR (old reference). */
    SB sbB; sb_init(&sbB);
    build_sps(&sbB, &ps); build_pps(&sbB, &ps);
    emit_idr_pcm(&sbB, &ps, refB);
    Slice spB; memset(&spB, 0, sizeof spB);
    spB.sliceType = 3; spB.frameNum = 1; spB.nalRefIdc = 3;
    spB.qsDelta = -3; spB.spFlag = 0; spB.deblockIdc = 1;
    spB.mbs = &mB; spB.nmb = 1; spB.picW = 1; spB.pic = &mB; spB.picN = 1;
    emit_slice(&sbB, &ps, &spB);
    Slice pSkip; memset(&pSkip, 0, sizeof pSkip);
    pSkip.sliceType = 0; pSkip.frameNum = 2; pSkip.nalRefIdc = 3;
    pSkip.deblockIdc = 1; pSkip.mbs = &skip; pSkip.nmb = 1; pSkip.picW = 1;
    emit_slice(&sbB, &ps, &pSkip);
    Slice pWrong; memset(&pWrong, 0, sizeof pWrong);
    pWrong.sliceType = 0; pWrong.frameNum = 3; pWrong.nalRefIdc = 3;
    pWrong.deblockIdc = 1; pWrong.mbs = &wrongP; pWrong.nmb = 1; pWrong.picW = 1;
    pWrong.reorder = 1; pWrong.reorderIdc = 0; pWrong.reorderDiffMinus1 = 2;
    emit_slice(&sbB, &ps, &pWrong);
    TFrameList flB; memset(&flB, 0, sizeof flB);
    TASK_CHECK(decode_stream(sbB.d, sbB.n, 0, 0, &flB) == 0);
    TASK_CHECK(flB.n == 4);
    TASK_CHECK(tf_compare_bytes(expT, flB.f[1].yuv, flB.f[1].bytes, "B-SP"));
    TASK_CHECK(tf_compare_bytes(expT, flB.f[2].yuv, flB.f[2].bytes, "B-followP"));
    TASK_CHECK(tf_compare_bytes(refB, flB.f[3].yuv, flB.f[3].bytes, "B-wrongRefP"));
    /* the reorder P really used the old IDR and differs from the SP */
    TASK_CHECK(!tf_compare_bytes(expT, flB.f[3].yuv, flB.f[3].bytes, "wrong-diff"));

    /* Stream A: secondary SP (flag=1) over the different reference + P-skip */
    SB sbA; sb_init(&sbA);
    build_sps(&sbA, &ps); build_pps(&sbA, &ps);
    emit_idr_pcm(&sbA, &ps, refA);
    Slice spA; memset(&spA, 0, sizeof spA);
    spA.sliceType = 3; spA.frameNum = 1; spA.nalRefIdc = 3;
    spA.qsDelta = -3; spA.spFlag = 1; spA.deblockIdc = 1;
    spA.mbs = &mA; spA.nmb = 1; spA.picW = 1; spA.pic = &mA; spA.picN = 1;
    emit_slice(&sbA, &ps, &spA);
    Slice pSkipA; memset(&pSkipA, 0, sizeof pSkipA);
    pSkipA.sliceType = 0; pSkipA.frameNum = 2; pSkipA.nalRefIdc = 3;
    pSkipA.deblockIdc = 1; pSkipA.mbs = &skip; pSkipA.nmb = 1; pSkipA.picW = 1;
    emit_slice(&sbA, &ps, &pSkipA);
    TFrameList flA; memset(&flA, 0, sizeof flA);
    TASK_CHECK(decode_stream(sbA.d, sbA.n, 0, 0, &flA) == 0);
    TASK_CHECK(flA.n == 3);
    TASK_CHECK(tf_compare_bytes(expT, flA.f[1].yuv, flA.f[1].bytes, "A-SP"));
    TASK_CHECK(tf_compare_bytes(expT, flA.f[2].yuv, flA.f[2].bytes, "A-followP"));
    /* the two SP pictures are sample-identical despite different refs/flags */
    TASK_CHECK(flB.f[1].bytes == flA.f[1].bytes);
    TASK_CHECK(memcmp(flB.f[1].yuv, flA.f[1].yuv, flB.f[1].bytes) == 0);

    fl_free(&flB); fl_free(&flA);
    free(sbB.d); free(sbA.d);
    tf_free(expA); tf_free(expT); tf_free(refA); tf_free(refB);
    return 0;
}

/* ---------- group reference: multi-reference list reordering ---------- */

static int case_reference_multireorder(void)
{
    PS ps = make_ps(1, 1, 2, 3, 26, 26, 1);
    TF *r0 = tf_new(1, 1); tf_pattern(r0, 2);
    TF *r1 = tf_new(1, 1); tf_pattern(r1, 3);
    TF *r2 = tf_new(1, 1); tf_pattern(r2, 4);
    SB sb; sb_init(&sb);
    build_sps(&sb, &ps); build_pps(&sb, &ps);
    emit_idr_pcm(&sb, &ps, r0);
    emit_ref_pcm(&sb, &ps, r1, 1);
    emit_ref_pcm(&sb, &ps, r2, 2);
    Mb zm; memset(&zm, 0, sizeof zm); zm.kind = MB_P16; zm.wireType = 0;
    TF *expR1 = tf_new(1, 1);
    spRenderMb(expR1, r1, 0, 1, &zm, 26, 26, 1, NULL);
    TF *expR0 = tf_new(1, 1);
    spRenderMb(expR0, r0, 0, 1, &zm, 26, 26, 1, NULL);
    TF *expR2 = tf_new(1, 1);
    spRenderMb(expR2, r2, 0, 1, &zm, 26, 26, 1, NULL);
    Slice sl; memset(&sl, 0, sizeof sl);
    sl.sliceType = 3; sl.frameNum = 3; sl.nalRefIdc = 3;
    sl.qsDelta = 0; sl.spFlag = 1; sl.deblockIdc = 1;
    sl.mbs = &zm; sl.nmb = 1; sl.picW = 1;
    sl.reorder = 1; sl.reorderIdc = 0; sl.reorderDiffMinus1 = 1; /* 3-2=pic1 */
    emit_slice(&sb, &ps, &sl);
    TFrameList fl; memset(&fl, 0, sizeof fl);
    TASK_CHECK(decode_stream(sb.d, sb.n, 0, 0, &fl) == 0);
    TASK_CHECK(fl.n == 4);
    TASK_CHECK(tf_compare_bytes(expR1, fl.f[3].yuv, fl.f[3].bytes, "reorder-R1"));
    TASK_CHECK(!tf_compare_bytes(expR0, fl.f[3].yuv, fl.f[3].bytes, "not-R0"));
    TASK_CHECK(!tf_compare_bytes(expR2, fl.f[3].yuv, fl.f[3].bytes, "not-R2"));
    fl_free(&fl); free(sb.d);
    tf_free(expR1); tf_free(expR0); tf_free(expR2); tf_free(r0); tf_free(r1); tf_free(r2);
    return 0;
}

/* ---------- group reference: two decoder instances interleaved ---------- */

static int case_reference_interleave(void)
{
    PS ps = make_ps(1, 1, 2, 3, 26, 26, 1);
    TF *ra = tf_new(1, 1); tf_pattern(ra, 0);
    TF *rb = tf_new(1, 1); tf_pattern(rb, 1);

    Mb ma; memset(&ma, 0, sizeof ma); ma.kind = MB_P16; ma.wireType = 0;
    Mb mb; fill_demo_mb(&mb, 9);
    TF *ea = tf_new(1, 1); spRenderMb(ea, ra, 0, 1, &ma, 26, 23, 1, NULL);
    TF *eb = tf_new(1, 1); spRenderMb(eb, rb, 0, 1, &mb, 26, 24, 0, NULL);

    SB sa; sb_init(&sa); build_sps(&sa, &ps); build_pps(&sa, &ps);
    emit_idr_pcm(&sa, &ps, ra);
    Slice sla; memset(&sla, 0, sizeof sla);
    sla.sliceType = 3; sla.frameNum = 1; sla.nalRefIdc = 3;
    sla.qsDelta = -3; sla.spFlag = 1; sla.deblockIdc = 1;
    sla.mbs = &ma; sla.nmb = 1; sla.picW = 1;
    emit_slice(&sa, &ps, &sla);

    SB sb2; sb_init(&sb2); build_sps(&sb2, &ps); build_pps(&sb2, &ps);
    emit_idr_pcm(&sb2, &ps, rb);
    Slice slb; memset(&slb, 0, sizeof slb);
    slb.sliceType = 3; slb.frameNum = 1; slb.nalRefIdc = 3;
    slb.qsDelta = -2; slb.spFlag = 0; slb.deblockIdc = 1;
    slb.mbs = &mb; slb.nmb = 1; slb.picW = 1; slb.pic = &mb; slb.picN = 1;
    emit_slice(&sb2, &ps, &slb);

    NalChunk ca[8], cb[8];
    int na = split_nals(sa.d, sa.n, ca, 8);
    int nb = split_nals(sb2.d, sb2.n, cb, 8);
    TASK_CHECK(na == nb && na >= 3);

    storage_t sA, sB;
    memset(&sA, 0, sizeof sA); memset(&sB, 0, sizeof sB);
    TASK_CHECK(h264bsdInit(&sA, 1) == 0);
    TASK_CHECK(h264bsdInit(&sB, 1) == 0);
    TFrameList flA; memset(&flA, 0, sizeof flA);
    TFrameList flB; memset(&flB, 0, sizeof flB);
    for (int i = 0; i < na; i++) {
        u32 rA = feed_chunk(&sA, &ca[i], (unsigned)(i * 2), &flA);
        u32 rB = feed_chunk(&sB, &cb[i], (unsigned)(i * 2 + 1), &flB);
        TASK_CHECK(rA != H264BSD_ERROR && rA != H264BSD_PARAM_SET_ERROR &&
                   rA != H264BSD_MEMALLOC_ERROR);
        TASK_CHECK(rB != H264BSD_ERROR && rB != H264BSD_PARAM_SET_ERROR &&
                   rB != H264BSD_MEMALLOC_ERROR);
    }
    h264bsdFlushBuffer(&sA); h264bsdFlushBuffer(&sB);
    drain_frames(&sA, &flA); drain_frames(&sB, &flB);
    h264bsdShutdown(&sA); h264bsdShutdown(&sB);

    TASK_CHECK(flA.n == 2); TASK_CHECK(flB.n == 2);
    TASK_CHECK(tf_compare_bytes(ea, flA.f[1].yuv, flA.f[1].bytes, "interleave-A"));
    TASK_CHECK(tf_compare_bytes(eb, flB.f[1].yuv, flB.f[1].bytes, "interleave-B"));

    fl_free(&flA); fl_free(&flB);
    free(sa.d); free(sb2.d); tf_free(ea); tf_free(eb); tf_free(ra); tf_free(rb);
    return 0;
}

/* ---------- group reference: task fixture Baseline I/P compatibility ---- */

static int case_baseline_starter_compat(void)
{
    unsigned char data[8192];
    for (int mode = 0; mode < 2; mode++) {
        size_t len = starter_stream(data, sizeof data, mode);
        TASK_CHECK(len > 0 && len < sizeof data);
        TFrameList fl; memset(&fl, 0, sizeof fl);
        int fatal = decode_stream(data, len, 1, 1, &fl);
        TASK_CHECK(fatal == 0);
        TASK_CHECK(fl.n == 2);
        for (unsigned pic = 0; pic < fl.n; pic++) {
            TASK_CHECK(fl.f[pic].bytes == 384);
            for (size_t i = 0; i < 384; i++)
                TASK_CHECK(fl.f[pic].yuv[i] == starter_sample(i, mode));
        }
        fl_free(&fl);
    }
    return 0;
}

/* ---------- group switching: fractional (half-pel) motion ---------- */

static int case_switch_fractional_motion(void)
{
    PS ps = make_ps(3, 2, 2, 3, 26, 26, 1);   /* 48x32 */
    TF *ref = tf_new(3, 2); tf_pattern(ref, 2);
    Mb pic[6];
    memset(pic, 0, sizeof pic);
    pic[0].kind = MB_SKIP;
    fill_demo_mb(&pic[1], 12);
    pic[1].kind = MB_P16; pic[1].wireType = 0;
    pic[1].mv[0][0] = 2; pic[1].mv[0][1] = 0; /* horizontal half-pel */
    for (int a = 2; a < 6; a++) pic[a].kind = MB_SKIP;
    for (int i = 0; i < 6; i++) mb_compute_tot(&pic[i]);
    static const int mbSlice[6] = {0, 1, 1, 1, 1, 1};

    TF *exp = tf_new(3, 2);
    spRenderMb(exp, ref, 0, 3, &pic[0], 26, 26, 1, NULL);
    spRenderMb(exp, ref, 1, 3, &pic[1], 26, 24, 0, NULL); /* QP26/Qs24 */
    for (int a = 2; a < 6; a++)
        spRenderMb(exp, ref, a, 3, &pic[a], 26, 24, 0, NULL);

    SB sb; sb_init(&sb);
    build_sps(&sb, &ps); build_pps(&sb, &ps);
    emit_idr_pcm(&sb, &ps, ref);
    Slice s0; memset(&s0, 0, sizeof s0);
    s0.sliceType = 3; s0.firstMb = 0; s0.frameNum = 1; s0.nalRefIdc = 3;
    s0.qsDelta = 0; s0.spFlag = 1; s0.deblockIdc = 1;
    s0.mbs = pic; s0.nmb = 1; s0.pic = pic; s0.picN = 6; s0.picW = 3;
    s0.mbSlice = mbSlice; s0.sliceId = 0;
    emit_slice(&sb, &ps, &s0);
    Slice s1; memset(&s1, 0, sizeof s1);
    s1.sliceType = 3; s1.firstMb = 1; s1.frameNum = 1; s1.nalRefIdc = 3;
    s1.qsDelta = -2; s1.spFlag = 0; s1.deblockIdc = 1;
    s1.mbs = pic + 1; s1.nmb = 5; s1.pic = pic; s1.picN = 6; s1.picW = 3;
    s1.mbSlice = mbSlice; s1.sliceId = 1;
    emit_slice(&sb, &ps, &s1);
    TFrameList fl; memset(&fl, 0, sizeof fl);
    int fatal = decode_stream(sb.d, sb.n, 0, 0, &fl);
    TASK_CHECK(fatal == 0);
    TASK_CHECK(fl.n == 2);
    TASK_CHECK(tf_compare_bytes(exp, fl.f[1].yuv, fl.f[1].bytes, "fractional"));
    fl_free(&fl); free(sb.d); tf_free(exp); tf_free(ref);
    return 0;
}

/* =====================================================================
 * 13. Case table (driven by task_support/driver.c)
 * ===================================================================== */

const struct task_case task_cases[] = {
    { "syntax",     "sp_slice_types_3_and_8",     case_syntax_sp_types },
    { "syntax",     "sp_poc_type0",              case_syntax_poc_type0 },
    { "syntax",     "sp_unsupported_rejected",   case_syntax_unsupported },
    { "syntax",     "qs_chroma_qp_mapping",      case_syntax_qs_chroma_mapping },
    { "switching",  "all_partitions_residuals",  case_switch_partitions },
    { "switching",  "skip_intra_pcm_in_slice",    case_switch_skip_intra_pcm },
    { "switching",  "deblock_multislice_state",   case_switch_deblock_multislice },
    { "switching",  "fractional_motion_halfpel",  case_switch_fractional_motion },
    { "reference",  "primary_secondary_converge", case_reference_convergence_pair },
    { "reference",  "multi_ref_reorder",          case_reference_multireorder },
    { "reference",  "two_instances_interleaved",  case_reference_interleave },
    { "reference",  "baseline_starter_compat",    case_baseline_starter_compat },
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);

