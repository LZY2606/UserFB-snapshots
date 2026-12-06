/*
 * qmf_reference.h - Independent numerical reference for the Speex QMF bank.
 *
 * This header is part of the task test harness (tests/qmf_contract.c and the
 * read-only observation hooks in libspeex/sb_celp.c under TASK_QMF_OBSERVE).
 * It deliberately does NOT include any production QMF implementation and the
 * reference implementation in qmf_reference.c never calls qmf_decomp() or
 * qmf_synth().  The reference is built from the textbook definition of the
 * two-channel QMF bank:
 *
 *   - a complete 64-tap low-pass convolution with the format coefficient
 *     table h0[],
 *   - the mirror high-pass hM[m] = (-1)^m * h0[m]   (analysis) /
 *     gH[m] = 2 * (-1)^(m+1) * h0[m]               (synthesis, float scale),
 *   - decimation by 2 on the even absolute sample grid,
 *   - zero insertion of the half-rate bands before synthesis convolution.
 *
 * History is addressed by ABSOLUTE sample time, so a single long block and any
 * non-uniform sequence of multiples-of-four chunks must produce identical
 * samples and identical carried state.
 *
 * Coefficient provenance / scale (see QMF_TESTS.md):
 *   The 64 coefficients are a format constant copied verbatim (as values)
 *   from libspeex/sb_celp.c, file-scope `static const spx_word16_t h0[64]`
 *   (Speex 1.2.1, see UPSTREAM.json):
 *     - FIXED_POINT branch: integer table, scale 2^16 (each entry is
 *       round(h0_float * 65536); e.g. center taps 30153 == 0.4600981*65536).
 *       The production QMF path accumulates 16x16 products in 32-bit and
 *       reduces with PSHR32(...,15) (bias 2^14, arithmetic shift).
 *     - FLOATING_POINT branch: the decimal float literals below, compiled as
 *       float in production; the reference keeps the same float values and
 *       accumulates in double.  The float synthesis path applies the explicit
 *       output gain 2.0f after the folded accumulation; that gain is part of
 *       the definition and is expressed directly in the double reference.
 *   The fixed-point synthesis normalization is NOT the float gain moved to
 *   integers: it is the Q16 coefficient table reduced by the biased >>15,
 *   which yields the same scale (h0_q16 / 2^15 == 2*h0_float).
 *
 * The test build defines exactly one of FIXED_POINT / FLOATING_POINT.
 */
#ifndef QMF_REFERENCE_H
#define QMF_REFERENCE_H

#include <stddef.h>
#include <stdint.h>

#define QMF_REF_ORDER 64   /* QMF_ORDER in libspeex/sb_celp.c */
#define QMF_REF_HALF 32    /* M/2 */

#if defined(FIXED_POINT)
/* The reference's own sample representation: an int16-domain value held in a
 * wide integer.  All intermediate sums are int64. */
typedef int32_t qref_sample_t;
#define QREF_CONFIG_NAME "fixed"
#elif defined(FLOATING_POINT)
/* Double accumulation of float-domain samples. */
typedef double qref_sample_t;
#define QREF_CONFIG_NAME "float"
#else
#error "qmf_reference.h requires FIXED_POINT or FLOATING_POINT"
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Coefficient tables (format constants, copied from sb_celp.c h0)    */
/* ------------------------------------------------------------------ */

/* Integer table used by the FIXED_POINT production build (scale 2^16). */
extern const int32_t qmf_ref_h0_q16[QMF_REF_ORDER];

/* Float-literal table used by the FLOATING_POINT production build.
 * Stored as float so promotion to double reproduces the exact coefficient
 * values the production float path uses. */
extern const float qmf_ref_h0_float[QMF_REF_ORDER];

/* ------------------------------------------------------------------ */
/* Independent fixed-point primitives.                                 */
/* These re-define negative right shift, bias rounding and 16-bit
 * saturation with wide integers; they never use the production macros
 * from libspeex/fixed_generic.h.                                      */
/* ------------------------------------------------------------------ */

/* Arithmetic floor division by 2^shift for a signed wide integer.
 * Unlike a C right shift of a negative value, the result is defined:
 * e.g. qref_asr_floor(-1,1) == -1 and qref_asr_floor(-3,1) == -2. */
int64_t qref_asr_floor(int64_t value, int shift);

/* Analysis input pre-halving: production stores SHR16(xx[i],1) before the
 * convolution, i.e. the signed 16-bit sample arithmetically shifted right
 * one (floor(x/2)). */
int32_t qref_half_input(int32_t x);

/* Biased rounding shift matching PSHR32(v,15): add 2^(15-1)=16384 then
 * arithmetic >>15, using the independent floor shift above.  Returns the
 * pre-saturation integer result. */
int64_t qref_round_shift15(int64_t raw_sum);

/* 16-bit saturation as performed by the QMF outputs:
 * EXTRACT16(SATURATE(shifted, 32767)) clamps to [-32767, +32767] (the
 * production SATURATE macro uses -(a) for the negative bound, so -32768 is
 * not a possible QMF output). */
int16_t qref_saturate_qmf16(int64_t value);

/* Conventional symmetric int16 saturation to [-32768, +32767], used by the
 * dedicated primitive edge cases. */
int16_t qref_saturate_int16(int64_t value);

/* Float comparison tolerance mandated for the floating configuration:
 * 2e-5 * (1 + max(|reference|)). */
double qref_float_tolerance(double ref_max_abs);

/* ------------------------------------------------------------------ */
/* Independent analysis reference (qmf_decomp definition)             */
/* ------------------------------------------------------------------ */

typedef struct qref_analysis qref_analysis;

qref_analysis *qref_analysis_create(void);
void qref_analysis_destroy(qref_analysis *a);
void qref_analysis_reset(qref_analysis *a);

/* Feed one contiguous full-rate block of n samples (n a multiple of 4,
 * M=64 filter length).  The block starts at the absolute sample time
 * qref_analysis_count(a); repeated calls append, so a chunked sequence and
 * one long call describe the same absolute timeline.
 *
 * x     : n input samples in qref_sample_t representation
 *         (fixed: int16 PCM values; float: float-domain values as double)
 * y_lo  : n/2 reference low-band (decimated) outputs
 * y_hi  : n/2 reference mirror-high-band outputs
 *
 * In the fixed configuration the returned values are already rounded and
 * QMF-saturated int16 values stored in int32; in the float configuration
 * they are double results of the direct convolution. */
void qref_analysis_process(qref_analysis *a,
                           const qref_sample_t *x, int n,
                           qref_sample_t *y_lo, qref_sample_t *y_hi);

size_t qref_analysis_count(const qref_analysis *a);

/* Fill mem[0..63] with the production qmf_decomp memory layout implied by
 * the samples accepted so far: mem[i] = halved sample at absolute time
 * count-1-i for i = 0..QMF_REF_ORDER-2 (mem[63] is unused by production
 * and is reported as 0).  In the float configuration the "halving" is the
 * identity (SHR16 is a no-op in the float arch macros). */
void qref_analysis_mem(const qref_analysis *a, qref_sample_t mem[QMF_REF_ORDER]);

/* ------------------------------------------------------------------ */
/* Independent synthesis reference (qmf_synth definition)              */
/* ------------------------------------------------------------------ */

typedef struct qref_synthesis qref_synthesis;

qref_synthesis *qref_synthesis_create(void);
void qref_synthesis_destroy(qref_synthesis *s);
void qref_synthesis_reset(qref_synthesis *s);

/* Feed one block of two half-rate bands, each of n/2 samples (n is the
 * full-rate output length and must be a multiple of 4).  x1 is the low
 * band and x2 the high band; the two streams keep independent absolute
 * histories inside this context.  y receives n full-rate reconstructed
 * samples.  The low and high paths are the direct zero-inserted 64-tap
 * convolutions with G_L[m]=2*h0[m] and G_H[m]=2*(-1)^(m+1)*h0[m] in the
 * float scale; the fixed pipeline uses the Q16 table with biased >>15 and
 * QMF saturation at the end (each layer call applies its own rounding and
 * saturation exactly once). */
void qref_synthesis_process(qref_synthesis *s,
                            const qref_sample_t *x1,
                            const qref_sample_t *x2, int n,
                            qref_sample_t *y);

size_t qref_synthesis_band_count(const qref_synthesis *s);

/* Report the production qmf_synth mem1/mem2 odd-slot state after the last
 * block: mem[2*i+1] = last-but-i low/high band sample of the most recent
 * block for i = 0..31 (valid when the last block had at least 32 band
 * samples, as every production interface block does).  Even slots are not
 * part of the QMF state and are reported as 0. */
void qref_synthesis_mem(const qref_synthesis *s,
                        qref_sample_t mem1[QMF_REF_ORDER],
                        qref_sample_t mem2[QMF_REF_ORDER]);

/* ------------------------------------------------------------------ */
/* Read-only observation store used by the TASK_QMF_OBSERVE hooks in
 * libspeex/sb_celp.c.  The hooks copy the pre-call band samples and the
 * post-call output; they never modify codec state.                  */
/* ------------------------------------------------------------------ */

#define QMF_OBS_LAYER_QMF16 1  /* 16 kHz-axis QMF: WB outer, or UWB inner */
#define QMF_OBS_LAYER_QMF32 2  /* 32 kHz-axis QMF: UWB outer               */

#define QMF_OBS_SITE_LOST   0  /* sb_decode_lost() PLC path      */
#define QMF_OBS_SITE_NULL   1  /* null / NB-only high band path  */
#define QMF_OBS_SITE_NORMAL 2  /* regular decoded frame          */

typedef struct qmf_obs_record {
    const void *inst;       /* decoder SBDecState pointer (instance id) */
    int layer;              /* QMF_OBS_LAYER_* (recursion axis) */
    int site;               /* QMF_OBS_SITE_* (which call path) */
    int n;                  /* full-frame QMF length N (320 or 640) */
    int m;                  /* QMF order M (64) */
    int n2;                 /* band length N/2 */
    int seq;                /* global chronological sequence number */
    const qref_sample_t *x1; /* owned copy of pre-call low band  [n2] */
    const qref_sample_t *x2; /* owned copy of pre-call high band [n2] */
    const qref_sample_t *y;  /* owned copy of post-call output   [n] */
} qmf_obs_record;

void qmf_obs_reset(void);
size_t qmf_obs_count(void);
const qmf_obs_record *qmf_obs_get(size_t index);

/* Hook entry points called from sb_celp.c under #ifdef TASK_QMF_OBSERVE.
 * The pointers reference production spx_word16_t arrays (int16 in the
 * fixed build, float in the float build); the store converts them into
 * qref_sample_t copies. */
void qmf_observe_synth_begin(const void *inst, int layer, int site,
                             int n, int m,
                             const void *x1, const void *x2);
void qmf_observe_synth_end(const void *inst, int layer, int site,
                           int n, int m, const void *y);

#ifdef __cplusplus
}
#endif

#endif /* QMF_REFERENCE_H */
