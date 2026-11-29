/*
 * Independent floating-point reference model for the full-power, complex
 * SBR high-frequency generator.
 *
 * This header deliberately depends only on the C99 complex arithmetic.  It
 * does not include any FAAD2 header and never calls into libfaad.  The
 * contract test drives hf_generation() in production and compares its
 * observable state and coefficients against this model.
 *
 * Scope: noise-less full-power SBR only.  No low-power, fixed-point,
 * parametric-stereo or bitstream syntax modelling.
 */
#ifndef HF_MODEL_H
#define HF_MODEL_H

#include <complex.h>
#include <stddef.h>

#define HFM_MAX_SLOTS   40
#define HFM_MAX_BANDS   64
#define HFM_MAX_PATCHES  8
#define HFM_MAX_Q        4

/*
 * Explicit patch / noise-band plan.  The reference never derives this plan;
 * the test supplies exactly the same layout to production and to the model.
 */
typedef struct {
    int kx;
    int M;
    int N_Q;
    int offset;                 /* tHFAdj, in QMF slots */
    int num_slots;              /* numTimeSlotsRate (32)               */
    int no_patches;
    int patch_no_subbands[HFM_MAX_PATCHES];
    int patch_start_subband[HFM_MAX_PATCHES];
    int map_k_to_g[HFM_MAX_BANDS];
    int first;                  /* envelope time border, in frame slots */
    int last;
} hfm_config;

/*
 * Two-tap complex prediction coefficients for one source band, obtained by
 * solving the second-order covariance normal equations in double complex.
 */
typedef struct {
    double complex r01;
    double complex r02;
    double complex r12;
    double r11;
    double r22;
    double det;
    double complex a0;
    double complex a1;
    int zero_energy;            /* r11 == 0: alpha_0 forced to zero       */
    int singular;               /* det == 0: alpha_1 forced to zero       */
    int fallback;               /* coefficient power check rejected them  */
} hfm_pred;

/* Reference chirp / prediction history for one channel. */
typedef struct {
    hfm_config cfg;
    double bw[2][HFM_MAX_Q];
    double bw_prev[2][HFM_MAX_Q];
    int mode[2][HFM_MAX_Q];
    int mode_prev[2][HFM_MAX_Q];
    int frames;
} hfm_state;

/* Inverse-filter mode to bandwidth map, mirroring the specified contract. */
double hfm_map_new_bw(int mode, int mode_prev);

/* Initialise / clear all chirp history. */
void hfm_init(hfm_state *st, const hfm_config *cfg);

/*
 * Advance the chirp (bandwidth) history by one frame using the supplied
 * inverse-filter mode plan for each noise band [0, N_Q).  The reference keeps
 * its own previous bandwidth and previous mode values; it is never refreshed
 * from production state.
 */
void hfm_advance_chirp(hfm_state *st, int ch, const int *modes);

/*
 * Solve the second-order covariance normal equations for one low band.
 * Windows for each lag are accumulated directly (no leading/trailing
 * difference repair).
 */
void hfm_predict_band(const hfm_state *st, int band,
                      const double complex low[HFM_MAX_SLOTS][HFM_MAX_BANDS],
                      hfm_pred *out);

/*
 * Generate one frame: advance chirp history, then write every target complex
 * coefficient.  Only bands and time slots belonging to the patch plan inside
 * [first, last) are written; all other cells are left untouched so the caller
 * can verify sentinels.
 */
void hfm_frame(hfm_state *st, int ch,
               const double complex low[HFM_MAX_SLOTS][HFM_MAX_BANDS],
               double complex high[HFM_MAX_SLOTS][HFM_MAX_BANDS]);

#endif /* HF_MODEL_H */
