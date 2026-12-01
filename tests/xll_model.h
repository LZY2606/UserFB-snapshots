/*
 * Independent integer reference model for DTS-HD XLL reconstruction.
 *
 * The model starts from declared original-channel integer PCM samples,
 * predictor parameters, pairwise decorrelation coefficients and the
 * original-order mapping.  It first splits MSB/LSB parts per channel, then
 * works backwards into the coding domain and finally to the transmitted
 * residuals.  No production norm/mul/clip/reflection/prediction/reorder
 * routine is used to generate expectations; only the format's fixed constant
 * tables (reflection coefficient table, channel index width table) are read.
 *
 * Every rounding is expressed as an explicit quotient and remainder, using
 * floor((a + 2^(b-1)) / 2^b) for negative values as well, and the rounding
 * sites of prediction and decorrelation are never merged.
 */

#ifndef TESTS_XLL_MODEL_H
#define TESTS_XLL_MODEL_H

#include <stdint.h>

#include "libdcadec/xll_tables.h"

#define XMD_MAX_CH          8
#define XMD_MAX_ORDER       16
#define XMD_MAX_SAMPLES     64
#define XMD_MAX_SEGS        4

/* Saturation range applied to the adaptive prediction term. */
#define XMD_CLIP23_MIN      (-8388608)
#define XMD_CLIP23_MAX      (8388607)

struct xmd_predictor {
    int adapt_order;                    /* 0 selects the fixed predictor */
    int fixed_order;                    /* 0..3, used when adapt_order == 0 */
    int refl_index[XMD_MAX_ORDER];      /* transmitted signed 8-bit indices */
};

struct xmd_lsb_cfg {
    int nscalablelsbs;                  /* 0..15 */
    int bit_width_adjust;               /* 0..15 */
};

struct xmd_frame_cfg {
    int nchannels;
    int nsamples;
    int pcm_bits;                       /* declared PCM width: 16 or 24 */
    int storage_bits;                   /* storage width: 16 or 24 */
    int fixed_lsb_width;                /* frame-level fixed LSB width, 0 = off */

    int decor_enabled;
    int orig_order[XMD_MAX_CH];         /* coding slot i -> original position */
    int decor_coeff[XMD_MAX_CH / 2];    /* Q3 pairwise coefficients */

    struct xmd_predictor pred[XMD_MAX_CH];      /* coding slot order */
    struct xmd_lsb_cfg  lsb[XMD_MAX_CH];        /* assembly slot order */

    int pcm[XMD_MAX_CH][XMD_MAX_SAMPLES];       /* original-channel samples */
};

struct xmd_frame_model {
    int shift[XMD_MAX_CH];                      /* final assembly shift */
    int msb_orig[XMD_MAX_CH][XMD_MAX_SAMPLES];  /* original domain MSB */
    int lsb[XMD_MAX_CH][XMD_MAX_SAMPLES];       /* LSB values, assembly slots */
    int msb_coding[XMD_MAX_CH][XMD_MAX_SAMPLES];/* coding domain, pre-prediction */
    int resid[XMD_MAX_CH][XMD_MAX_SAMPLES];     /* transmitted MSB residuals */
    int direct_coeff[XMD_MAX_CH][XMD_MAX_ORDER];/* expanded direct-form vector */
    int norm_before_clip[XMD_MAX_CH][XMD_MAX_SAMPLES]; /* pre-clip prediction */
};

/* Explicit integer arithmetic: quotient and remainder, floor division. */
int64_t xmd_floor_div_pow2(int64_t a, int bits);
int xmd_round_shift(int64_t a, int bits);            /* floor((a+2^(b-1))/2^b) */
int xmd_mul_q16(int a, int b);                       /* rounded Q16 product */
int xmd_mul_q3(int a, int b);                        /* rounded Q3 product */
int xmd_clip23(int v);

/* Reflection indices -> quantized reflection coefficients -> full direct
 * coefficient vector, rebuilt from the whole vector at every stage (no
 * in-place pairwise update). */
int xmd_reflection_coeff(int index);
void xmd_refl_to_direct(const int *refl_index, int order, int coeff[XMD_MAX_ORDER]);

/* Adaptive predictor: the decode direction mirrors the production filter,
 * the encode direction produces the transmitted residual.  The Q16 rounding
 * and the 23-bit clipping stay separate steps. */
int xmd_adapt_predict_step(const int *history, int order, const int *coeff,
                           int *normed_out);
void xmd_adapt_decode(const int *resid, int n, int order, const int *coeff,
                      int *out, int *norm_trace);
void xmd_adapt_encode(const int *target, int n, int order, const int *coeff,
                      int *resid);

/* Fixed predictor: order cumulative prefix-sum passes and their inverse. */
void xmd_fixed_decode(const int *resid, int n, int fixed_order, int *out);
void xmd_fixed_encode(const int *target, int n, int fixed_order, int *resid);

/* Pairwise decorrelation.  Rounded Q3 products keep their own rounding site. */
void xmd_decor_decode(int planes[XMD_MAX_CH][XMD_MAX_SAMPLES], int nchannels,
                      int nsamples, const int *coeff);
void xmd_decor_encode(int planes[XMD_MAX_CH][XMD_MAX_SAMPLES], int nchannels,
                      int nsamples, const int *coeff);

/* MSB/LSB split and assembly, including fixed_lsb_width priority and the
 * shift + adjust rules.  Returns 0 on success, -1 on constraint violation. */
int xmd_lsb_shift(int fixed_lsb_width, int nscalablelsbs, int bit_width_adjust);
int xmd_split_channel(const int *pcm, int n, int shift, int nscalablelsbs,
                      int bit_width_adjust, int *msb, int *lsb);
void xmd_assemble_channel(int *msb, const int *lsb, int n, int shift,
                          int nscalablelsbs, int bit_width_adjust);

/* Full backwards construction: PCM -> MSB/LSB -> coding domain -> residuals.
 * Validates permutations, declared bit ranges and low-bit constraints. */
int xmd_model_build(const struct xmd_frame_cfg *cfg, struct xmd_frame_model *m);

/* Independent forward reconstruction used for self-consistency checks. */
int xmd_model_reconstruct(const struct xmd_frame_cfg *cfg,
                          const struct xmd_frame_model *m,
                          int pcm_out[XMD_MAX_CH][XMD_MAX_SAMPLES]);

/* Zigzag mapping shared with the bit writer. */
unsigned xmd_zigzag(int v);
int xmd_linear_signed_width(int v);

/* Contextual failure reporter: returns 1 when got == want, 0 otherwise. */
struct xmd_ctx {
    const char *instance;
    int frame;
    int seg;
    int ch;
    int sample;
};
int xmd_expect(long long got, long long want, const char *what,
               const struct xmd_ctx *ctx);

/* ------------------------------------------------------------------ */
/* Bitstream fixture: builds a real single-channel-set, 48 kHz,       */
/* single-band XLL frame with closed headers, NAVI, lengths and CRCs. */
/* ------------------------------------------------------------------ */

struct xmd_seg_coding {
    int common;                         /* seg_common flag */
    int reuse;                          /* reuse-previous-segment flag (seg > 0) */
    int rice[XMD_MAX_CH];               /* per-slot Rice flag; only [0] if common */
    int pa[XMD_MAX_CH];                 /* part A: Rice k or linear width */
    int pb[XMD_MAX_CH];                 /* part B: Rice k or linear width */
};

int xmd_build_frame(const struct xmd_frame_cfg *cfg,
                    const struct xmd_frame_model *m,
                    const struct xmd_seg_coding *segs, int nsegs,
                    int nsegsamples_log2,
                    uint8_t *out, int out_capacity);

#endif
