/*
 * xll_model.h - Independent integer reference model for DTS-HD XLL
 * reconstruction chain.
 *
 * This model is deliberately written from the declared quantities
 * (original-order PCM samples, predictor parameters, pairwise decorrelation
 * coefficients and the original-order permutation).  It never calls the
 * production norm/mul/clip/reflection-conversion/prediction/channel-reorder
 * functions.  The only format data it reads is the fixed reflection
 * coefficient table (libdcadec/xll_tables.h).
 *
 * Rounding is always expressed with an explicit quotient/remainder and the
 * negative-friendly rule
 *
 *     round_q(a, b) = floor((a + 2^(b-1)) / 2^b)
 *
 * Prediction rounding (Q16) and decorrelation rounding (Q3) are applied as
 * separate stages and are never merged.
 */
#ifndef XLL_MODEL_H
#define XLL_MODEL_H

#include <stdint.h>

#define XLLM_MAX_CH        8
#define XLLM_MAX_ORDER    16
#define XLLM_MAX_SAMPLES 128

/* Explicit floor(a / 2^b) using quotient and remainder (b >= 0). */
int32_t xllm_floor_div_pow2(int64_t a, int b);

/* round to nearest with halves towards +infinity: floor((a + 2^(b-1))/2^b). */
int32_t xllm_round_pow2(int64_t a, int b);

/* Q3 rounded multiply used by pairwise decorrelation (production mul3 rule). */
int32_t xllm_mul3(int32_t a, int32_t b);

/* Q16 rounded multiply / normalization used by adaptive prediction. */
int32_t xllm_mul16(int32_t a, int32_t b);
int32_t xllm_norm16(int64_t a);

/* Saturate to the 23-bit signed prediction range [-2^23, 2^23-1]. */
int32_t xllm_clip23(int32_t a);

/*
 * Interpret an adaptive reflection coefficient *transmission index* exactly
 * like the bitstream parser does after signed-linear-8 decoding:
 *   k == -128 is illegal (callers must reject it before calling);
 *   k < 0  -> -refl_coeff_table[-k]
 *   k >= 0 ->  refl_coeff_table[k]
 * Returns the Q16-ish integer reflection value used by the filter.
 */
int xllm_refl_value(int transmission_index);

/*
 * Convert a full vector of reflection values rc[0..order-1] into direct-form
 * predictor coefficients coeff[0..order-1] by updating a complete coefficient
 * vector at every stage (separate old/new arrays, no in-place paired loop).
 * The integer rounding at each stage is xllm_mul16.
 */
void xllm_reflection_to_coeffs(const int *rc, int order, int *coeff);

/*
 * Decode-direction adaptive inverse prediction on one coding channel.
 * c[] is the unpacked transport buffer: the first `order` entries are the
 * raw starting samples, later entries are transmitted residuals.  q[] is the
 * direct coefficient vector.  Output z[] is the reconstructed sample plane.
 */
void xllm_adaptive_decode(const int *c, int nsamples, int order,
                          const int *q, int *z);

/*
 * Construction-direction adaptive prediction: given the desired
 * post-prediction plane z[] (already reconstructed history), produce the
 * transport residuals c[] that make xllm_adaptive_decode reproduce z[].
 * The Q16 rounding and the 23-bit clip happen here, exactly as in the
 * decode filter, as a distinct prediction-stage rounding.
 */
void xllm_adaptive_encode(const int *z, int nsamples, int order,
                          const int *q, int *c);

/* Fixed prediction: order p is p successive forward cumulative-sum passes
 * (decode) / p backward difference passes (construction).  Pure integer
 * addition, no rounding. */
void xllm_fixed_decode(const int *c, int nsamples, int order, int *z);
void xllm_fixed_encode(const int *z, int nsamples, int order, int *c);

/*
 * Effective MSB shift for one original plane, implementing the format
 * precedence: common fixed_lsb_width wins; otherwise scalable L width L and
 * authoring adjust A combine as L+A-1 when both are nonzero, else L+A.
 */
int xllm_lsb_shift(int nscalablelsbs, int bit_width_adjust,
                   int fixed_lsb_width);

/*
 * Declared scenario.
 *
 * Prediction/pairing arrays are indexed by CODING (stream) slot i, i.e. the
 * order in which the channel headers and residuals appear in the frame and
 * the order in which pairwise decorrelation runs (pairs (0,1),(2,3),...).
 *
 * orig_order[i] is the ORIGINAL-plane index that coding slot i's MSB plane
 * is moved to after decorrelation (production pointer permutation).  It must
 * be a permutation of [0,nch).
 *
 * The LSB arrays are indexed by ORIGINAL plane ch: after the MSB pointer
 * permutation the assembly step consumes nscalablelsbs[ch],
 * bit_width_adjust[ch] and lsb slot ch.  lsb_pat[ch][n] is the raw L-bit
 * LSB value carried for original channel ch (0 <= value < 2^lsb_l[ch]).
 *
 * pcm[ch][n] is the declared final integer PCM in original channel order and
 * must lie in the declared pcm_bits range.
 */
struct xllm_spec {
    int nch;
    int nsamples;       /* frame samples per channel (segments * seg_samples) */
    int nseg;
    int seg_samples;
    int pcm_bits;       /* 16 or 24 */

    int decor_enabled;
    int orig_order[XLLM_MAX_CH];
    int decor_coeff[XLLM_MAX_CH / 2]; /* decoded signed pair coefficients */

    int adapt_order[XLLM_MAX_CH];                 /* coding slot */
    int refl_idx[XLLM_MAX_CH][XLLM_MAX_ORDER];    /* signed-linear-8 index */
    int fixed_order[XLLM_MAX_CH];                 /* coding slot */

    int fixed_lsb_width;                          /* common W, 0 = disabled */
    int lsb_l[XLLM_MAX_CH];                       /* L per original plane */
    int lsb_adj[XLLM_MAX_CH];                    /* A per original plane */
    int lsb_pat[XLLM_MAX_CH][XLLM_MAX_SAMPLES];   /* raw LSB patterns */

    int pcm[XLLM_MAX_CH][XLLM_MAX_SAMPLES];       /* declared target PCM */
};

/* Fully derived independent reference for one scenario. */
struct xllm_frame {
    const struct xllm_spec *spec;

    int rc[XLLM_MAX_CH][XLLM_MAX_ORDER];   /* table-converted reflection rc */
    int coeff[XLLM_MAX_CH][XLLM_MAX_ORDER];/* independent direct q vectors */
    int shift[XLLM_MAX_CH];                /* effective assembly shift S */

    int msb_orig[XLLM_MAX_CH][XLLM_MAX_SAMPLES]; /* M at original plane */
    int w_coding[XLLM_MAX_CH][XLLM_MAX_SAMPLES];/* post-decor coding slots */
    int z_coding[XLLM_MAX_CH][XLLM_MAX_SAMPLES];/* post-prediction slots */
    int resid[XLLM_MAX_CH][XLLM_MAX_SAMPLES];    /* transport residuals */
    int lsb[XLLM_MAX_CH][XLLM_MAX_SAMPLES];     /* raw LSB values used */
    int rebuilt_pcm[XLLM_MAX_CH][XLLM_MAX_SAMPLES]; /* model re-assembly */

    int max_abs_resid[XLLM_MAX_CH]; /* for choosing entropy widths */
};

/*
 * Build the independent reference.  Performs, in order:
 *   1. inverse MSB/LSB assembly on the declared PCM (exact integer split);
 *   2. inverse orig_order permutation (original plane -> coding slot);
 *   3. inverse pairwise decorrelation with its own Q3 rounding;
 *   4. inverse adaptive/fixed prediction with its own Q16 rounding/clamp.
 * Returns 0 on success, negative on an inconsistent declaration.
 */
int xllm_build(const struct xllm_spec *spec, struct xllm_frame *out);

/* Zigzag encoding size helpers (signed linear code over `bits' bits). */
unsigned xllm_zigzag_encode(int v);
int xllm_zigzag_decode(unsigned v);

/* Smallest signed-linear field width that can carry |v| with zigzag. */
int xllm_linear_width_for(int max_abs);

#endif /* XLL_MODEL_H */
