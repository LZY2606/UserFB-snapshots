/* Independent QMF numerical reference for the Speex regression tests.
 *
 * This header deliberately exposes only an absolute-time convolution model:
 * analysis keeps the last QMF_REF_ORDER-1 full-band samples, synthesis keeps
 * the last QMF_REF_HALF_ORDER samples of each sub-band.  No production QMF
 * routine is called and no symmetric-folding / four-output-unrolled loop is
 * reproduced here.
 *
 * The coefficient tables in qmf_reference.c come from
 * libspeex/sb_celp.c (h0, QMF_ORDER == 64).  The floating-point table is the
 * exact source table.  The fixed-point table is the Q15 table used by the
 * fixed-point build; it is the Q15 representation of 2 * h0_float, i.e.
 * h0_fixed[i] == round(h0_float[i] * 65536).  Analysis works at Q15 against a
 * 16-bit signal; fixed-point synthesis uses the same Q15 table and therefore
 * has no explicit factor-of-two gain (the float build's explicit 2.f gain is
 * a property of the float normalisation, not of the integer path).
 */
#ifndef QMF_REFERENCE_H
#define QMF_REFERENCE_H

#include <stddef.h>

#define QMF_REF_ORDER      64
#define QMF_REF_HALF_ORDER 32
#define QMF_REF_HISTORY    (QMF_REF_ORDER - 1)

#ifdef FIXED_POINT
typedef short qmf_ref_word;
#else
typedef float qmf_ref_word;
#endif

/* Analysis history: a[k] is the full-band sample at absolute time t-(k+1).
 * In the fixed build the stored values are the already-halved (SHR 1)
 * samples, exactly the scale production keeps in h0_mem. */
typedef struct {
#ifdef FIXED_POINT
    short a[QMF_REF_HISTORY];
#else
    double a[QMF_REF_HISTORY];
#endif
} qmf_ref_analysis_state;

/* Synthesis history: l[k]/u[k] are the low/high sub-band samples at
 * absolute sub-band time t-(k+1).  Production keeps these in the odd
 * entries of its 64-entry g0_mem/g1_mem arrays. */
typedef struct {
#ifdef FIXED_POINT
    short l[QMF_REF_HALF_ORDER];
    short u[QMF_REF_HALF_ORDER];
#else
    double l[QMF_REF_HALF_ORDER];
    double u[QMF_REF_HALF_ORDER];
#endif
} qmf_ref_synthesis_state;

/* Analysis: y1 = low band, y2 = mirrored high band, N input samples,
 * N/2 outputs.  N must be a multiple of 4 and >= QMF_REF_ORDER. */
void qmf_ref_analysis_reset(qmf_ref_analysis_state *st);
void qmf_ref_analysis_set_mem(qmf_ref_analysis_state *st, const qmf_ref_word *mem);
void qmf_ref_analysis_get_mem(const qmf_ref_analysis_state *st, qmf_ref_word *mem);
void qmf_ref_analysis_run(qmf_ref_analysis_state *st, const qmf_ref_word *x,
                          int N, qmf_ref_word *y1, qmf_ref_word *y2);

/* Synthesis: x1 = low band, x2 = high band, N/2 samples each; y has N
 * samples.  N is a multiple of 4 and >= QMF_REF_ORDER. */
void qmf_ref_synthesis_reset(qmf_ref_synthesis_state *st);
void qmf_ref_synthesis_set_mem(qmf_ref_synthesis_state *st,
                               const qmf_ref_word *mem1,
                               const qmf_ref_word *mem2);
void qmf_ref_synthesis_get_mem(const qmf_ref_synthesis_state *st,
                               qmf_ref_word *mem1, qmf_ref_word *mem2);
void qmf_ref_synthesis_run(qmf_ref_synthesis_state *st, const qmf_ref_word *x1,
                           const qmf_ref_word *x2, int N, qmf_ref_word *y);

/* Raw (unrounded, unsaturated) reference accumulators, used by the
 * fixed-point rounding-edge cases.  `high' selects the mirrored high band. */
double qmf_ref_analysis_raw(const qmf_ref_analysis_state *st,
                            const qmf_ref_word *x, int N, int k, int high);
double qmf_ref_synthesis_raw(const qmf_ref_synthesis_state *st,
                             const qmf_ref_word *x1, const qmf_ref_word *x2,
                             int N, int n);

/* 32-bit accumulator bounds proved by construction in the fixed-point tests. */
long long qmf_ref_analysis_bound(void);
long long qmf_ref_synthesis_even_bound(void);

#ifdef FIXED_POINT
/* Independently defined fixed-point primitives, exposed so the contract
 * tests can hit negative floor shifts, midpoint biasing, odd operands and
 * the final [-32767,32767] clamp explicitly.  These are the same routines
 * used by the reference kernels. */
long long qmf_ref_floor_shift(long long v, int shift);
short qmf_ref_round15(long long acc);
#endif

/* Read-only observation points.  libspeex/sb_celp.c only calls these under
 * -DTASK_QMF_OBSERVE; the bodies live in tests/qmf_contract.c.  `state' is
 * the SBDecState pointer, `layer' is the recursive SB layer (1 = wideband,
 * 2 = ultra-wideband), `N' is the full-frame sample count.  x1/x2 are the
 * two sub-band inputs seen immediately before qmf_synth; y is the output
 * immediately after it. */
void qmf_ref_observe_decode_pre(void *state, int layer, int N, const void *x1, const void *x2);
void qmf_ref_observe_decode_post(void *state, int layer, int N, const void *y);

/* Observation bookkeeping used by the frames contract group. */
void qmf_ref_observe_reset(void);
void qmf_ref_observe_frame(int frame_index);

#endif /* QMF_REFERENCE_H */
