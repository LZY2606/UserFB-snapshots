/*
 * tests/lattice_model.h
 *
 * Independent numerical model of the libgsm decoder's short-term
 * synthesis chain:
 *
 *      LARc[0..7] -> LARpp -> interpolated LARp (four segments)
 *                 -> reflection coefficients rp[0..7]
 *                 -> 8th order lattice over wt[0..159]
 *                 -> de-emphasis / truncation over s[0..159]
 *
 * This header is self-contained (C99 + standard library only).  It is
 * force-included ahead of the production headers when the contract test
 * is built (-include tests/lattice_model.h).  It does not include or call
 * any production short-term filter, any GSM_* arithmetic macro, or any
 * gsm_* entry point to produce expectations.
 *
 * Integer rules used by the model (all intermediates are int64_t):
 *
 *   model_floor_div_pow2(x, n)
 *       mathematical floor(x / 2^n) for every sign of x, spelled out
 *       explicitly instead of relying on the implementation-defined
 *       right shift of negative values.  This is the rule behind every
 *       SASR(..., n) in the production code.
 *
 *   model_narrow16(x)
 *       two's-complement low 16 bits of x.  Used where the production
 *       code stores an int expression into a 16-bit word (and thereby
 *       wraps) before a later signed reinterpretation.
 *
 *   model_sat16(x)
 *       clamp to [-32768, 32767] (GSM_ADD / GSM_SUB saturation).
 *
 *   model_q15_raw(a, b)
 *       floor((a*b + 16384) / 2^15), the GSM_MULT_R argument.
 *
 *   model_q15_macro(a, b)
 *       the 16-bit result of the GSM_MULT_R macro used for LAR decoding
 *       and de-emphasis: the raw value stored into a 16-bit word, i.e.
 *       narrowed without saturation (MIN_WORD * MIN_WORD therefore gives
 *       -32768 here, not 32767).
 *
 *   model_q15_lattice(a, b)
 *       the hand-written 16-bit multiply in the synthesis lattice: the
 *       same narrow, except the explicit MIN_WORD * MIN_WORD guard in
 *       that loop yields MAX_WORD.
 *
 * The model owns per-instance state (two LAR histories, lattice memory,
 * de-emphasis memory).  That state is advanced only across frames by
 * model_stream_frame(); nothing here reads the state of the decoder
 * under test.
 */

#ifndef TESTS_LATTICE_MODEL_H
#define TESTS_LATTICE_MODEL_H

#include <stddef.h>
#include <stdint.h>

/* This header must stay free of production dependencies: files in this
 * directory never include inc/private.h or inc/gsm.h, call gsm_* routines
 * or use GSM_* macros to build expectations. */

#define MODEL_FRAME_SAMPLES   160
#define MODEL_LATTICE_ORDER     8
#define MODEL_LATTICE_SLOTS     9   /* v[0..8], as in the production filter */
#define MODEL_LAR_COUNT         8
#define MODEL_SEGMENTS          4
#define MODEL_FRAMES            8

/* ---------------------------------------------------------------- */
/* fixed-point primitives                                            */
/* ---------------------------------------------------------------- */

int32_t model_floor_div_pow2(int64_t x, int n);
int32_t model_narrow16(int64_t x);
int32_t model_sat16(int64_t x);
int32_t model_q15_raw(int32_t a, int32_t b);
int32_t model_q15_macro(int32_t a, int32_t b);
int32_t model_q15_lattice(int32_t a, int32_t b);

/* Unquantised LARc -> LARpp decode. */
void model_lar_decode(const int32_t LARc[MODEL_LAR_COUNT],
                      int32_t LARpp[MODEL_LAR_COUNT]);

/* Piecewise map LARp -> rp for one coefficient (thresholds 11059/20070). */
int32_t model_larp_to_rp(int32_t larp);

/* Full piecewise map for one vector. */
void model_rp_vector(const int32_t LARp[MODEL_LAR_COUNT],
                     int32_t rp[MODEL_LAR_COUNT]);

/* Segment interpolation of the two LAR histories.
 *   segment 0: samples   0..12   (indices 0..12)
 *   segment 1: samples  13..26   (indices 13..26)
 *   segment 2: samples  27..39   (indices 27..39)
 *   segment 3: samples  40..159  (indices 40..159)
 * `previous` is the LARpp of the preceding frame, `current` of this one. */
void model_coefficients(int segment,
                        const int32_t previous[MODEL_LAR_COUNT],
                        const int32_t current[MODEL_LAR_COUNT],
                        int32_t LARp[MODEL_LAR_COUNT]);

/* ------------------------------------------------------------------ */
/* lattice: explicit 2-D [time][stage] grid                           */
/*                                                                    */
/*   before stage s of sample t (coefficient index j = 7 - s):        */
/*     back[t][j]  is the old (previous sample) back value v[j]       */
/*     front[t][s] is the forward partial result sri at stage s       */
/*   after stage s:                                                   */
/*     front[t][s+1] = sat(front[t][s] - q15(rp[j], back[t][j]))      */
/*     new back value = sat(back[t][j] + q15(rp[j], front[t][s+1]))   */
/*                                                                    */
/* The model snapshots the whole old back vector before touching any  */
/* stage and commits the new back vector only after all eight stages. */
/* ------------------------------------------------------------------ */

struct model_lattice {
    int32_t v[MODEL_LATTICE_SLOTS];                     /* live memory */
    int32_t back[MODEL_FRAME_SAMPLES][MODEL_LATTICE_SLOTS];
    int32_t front[MODEL_FRAME_SAMPLES][MODEL_LATTICE_SLOTS];

    /* per-stage trace, indexed by physical stage s = 0..7 (j = 7 - s) */
    int64_t fwd_product[MODEL_FRAME_SAMPLES][MODEL_LATTICE_ORDER];
    int32_t fwd_q15[MODEL_FRAME_SAMPLES][MODEL_LATTICE_ORDER];
    int32_t fwd_sat[MODEL_FRAME_SAMPLES][MODEL_LATTICE_ORDER];
    int64_t back_product[MODEL_FRAME_SAMPLES][MODEL_LATTICE_ORDER];
    int32_t back_q15[MODEL_FRAME_SAMPLES][MODEL_LATTICE_ORDER];
    int32_t back_sat[MODEL_FRAME_SAMPLES][MODEL_LATTICE_ORDER];
};

/* Zero the lattice, its memory and its trace cells. */
void model_lattice_zero(struct model_lattice *l);

/* Seed the live lattice memory with a prior frame's v[0..8]. */
void model_lattice_seed(struct model_lattice *l,
                        const int32_t v[MODEL_LATTICE_SLOTS]);

/* Clear per-frame trace cells while keeping the live memory. */
void model_lattice_reset_trace(struct model_lattice *l);

/* Run `count` samples starting at sample `start` with one rp vector.
 * `wt` and `sr` are indexed by absolute sample number.  The live memory
 * l->v advances from sample to sample; the back/front grid records the
 * old back vector and the per-stage forward values. */
void model_lattice_run(struct model_lattice *l, int start, int count,
                       const int32_t rp[MODEL_LATTICE_ORDER],
                       const int32_t wt[MODEL_FRAME_SAMPLES],
                       int32_t sr[MODEL_FRAME_SAMPLES]);

/* Convenience: one full 160-sample frame with a constant rp vector. */
void model_lattice_frame(struct model_lattice *l,
                         const int32_t rp[MODEL_LATTICE_ORDER],
                         const int32_t wt[MODEL_FRAME_SAMPLES],
                         int32_t sr[MODEL_FRAME_SAMPLES]);

/* One de-emphasis/truncation frame; *msr is read and updated. */
void model_deemphasis(int32_t *msr,
                      const int32_t sr[MODEL_FRAME_SAMPLES],
                      int32_t out[MODEL_FRAME_SAMPLES]);

/* ------------------------------------------------------------------ */
/* full short-term chain state                                        */
/* ------------------------------------------------------------------ */

struct model_state {
    int32_t LARpp[MODEL_LAR_COUNT];   /* history carried into next frame */
    struct model_lattice lattice;
    int32_t msr;

    /* read-only observation of the most recent frame (model-internal) */
    int32_t last_prev[MODEL_LAR_COUNT];
    int32_t last_LARpp[MODEL_LAR_COUNT];
    int32_t last_rp[MODEL_SEGMENTS][MODEL_LAR_COUNT];
    int32_t last_pre[MODEL_FRAME_SAMPLES];   /* before de-emphasis */
    int32_t last_out[MODEL_FRAME_SAMPLES];   /* after de-emphasis  */
    int32_t last_v[MODEL_LATTICE_SLOTS];
    int32_t last_msr;
};

/* Zero-initialise a model instance (zero histories/lattice/msr). */
void model_state_init(struct model_state *st);

/* Start a stream with explicit non-zero history: LARpp history, v[0..8]
 * and msr.  This is the only place a test pre-loads model state. */
void model_state_seed(struct model_state *st,
                      const int32_t LARpp[MODEL_LAR_COUNT],
                      const int32_t v[MODEL_LATTICE_SLOTS],
                      int32_t msr);

/* Advance the model by exactly one frame.  `LARc` and `wt` are the only
 * external inputs; `out` receives the 160 reconstructed PCM samples.
 * The model updates its LAR history, lattice memory and msr itself. */
void model_stream_frame(struct model_state *st,
                        const int32_t LARc[MODEL_LAR_COUNT],
                        const int32_t wt[MODEL_FRAME_SAMPLES],
                        int32_t out[MODEL_FRAME_SAMPLES]);

/* Core frame driver.  Runs the full chain with caller-supplied histories,
 * lattice memory and msr.  Passing NULL for LARpp_prev / LARpp_cur uses
 * the model's own carried LARpp and the freshly decoded LARc.  The result
 * is written to st->last_* and, when non-NULL, to v_out / msr_out /
 * rp_trace.  The model's carried LARpp still becomes `current`. */
void model_chain_frame(struct model_state *st,
                       const int32_t LARc[MODEL_LAR_COUNT],
                       const int32_t LARpp_prev[MODEL_LAR_COUNT],
                       const int32_t LARpp_cur[MODEL_LAR_COUNT],
                       const int32_t v_in[MODEL_LATTICE_SLOTS],
                       int32_t msr_in,
                       const int32_t wt[MODEL_FRAME_SAMPLES],
                       int32_t out[MODEL_FRAME_SAMPLES],
                       int32_t v_out[MODEL_LATTICE_SLOTS],
                       int32_t *msr_out,
                       int32_t rp_trace[MODEL_SEGMENTS][MODEL_LAR_COUNT]);

#endif /* TESTS_LATTICE_MODEL_H */
