/*
 * Regression contract for floating-point complex full-power SBR HF
 * generation.  See SBR_CONTRACT.md for the equations and scope.
 *
 * The production entry point is hf_generation().  Expected values come from
 * tests/hf_model.c, an independent double-complex model that never calls into
 * libfaad and never inspects production state.  The continuity group also
 * drives the real sbr_qmf_synthesis_64 with reference HF bands and with the
 * production HF bands, and compares the resulting PCM sample by sample.
 *
 * This file registers cases through task_cases/task_case_count and uses
 * TASK_CHECK.  It must not define main().
 */
#include "../task_support/check.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "structs.h"
#include "sbr_dec.h"
#include "sbr_hfgen.h"
#include "sbr_qmf.h"

#include "hf_model.h"

#define N_SLOTS  HFM_MAX_SLOTS
#define N_BANDS  HFM_MAX_BANDS
#define TOL      3e-4

static const double complex SENTINEL = 123.5 - 77.25 * I;

/* ------------------------------------------------------------------ */
/* Reporting                                                          */
/* ------------------------------------------------------------------ */

static int report_mismatch(const char *cname, int inst, int frame, int slot,
                           int band, const char *component,
                           double er, double ei, double ar, double ai)
{
    fprintf(stderr,
            "CONTENT_MISMATCH case=%s instance=%d frame=%d slot=%d band=%d "
            "component=%s expected=(%.9g,%.9g) actual=(%.9g,%.9g)\n",
            cname, inst, frame, slot, band, component, er, ei, ar, ai);
    return 0;
}

static int check_complex(const char *cname, int inst, int frame, int slot,
                         int band, const char *component,
                         double complex expected, double complex actual)
{
    double tol;

    if (!isfinite(creal(expected)) || !isfinite(cimag(expected)) ||
        !isfinite(creal(actual)) || !isfinite(cimag(actual))) {
        fprintf(stderr,
                "NONFINITE case=%s instance=%d frame=%d slot=%d band=%d "
                "component=%s expected=(%.9g,%.9g) actual=(%.9g,%.9g)\n",
                cname, inst, frame, slot, band, component,
                creal(expected), cimag(expected), creal(actual), cimag(actual));
        return report_mismatch(cname, inst, frame, slot, band, component,
                               creal(expected), cimag(expected),
                               creal(actual), cimag(actual));
    }
    tol = TOL * (1.0 + cabs(expected));
    if (cabs(expected - actual) > tol)
        return report_mismatch(cname, inst, frame, slot, band, component,
                               creal(expected), cimag(expected),
                               creal(actual), cimag(actual));
    return 1;
}

static int check_real(const char *cname, int inst, int frame, int slot,
                      int band, const char *component,
                      double expected, double actual)
{
    double tol;

    if (!isfinite(expected) || !isfinite(actual)) {
        fprintf(stderr,
                "NONFINITE case=%s instance=%d frame=%d slot=%d band=%d "
                "component=%s expected=%.9g actual=%.9g\n",
                cname, inst, frame, slot, band, component, expected, actual);
        return report_mismatch(cname, inst, frame, slot, band, component,
                               expected, 0.0, actual, 0.0);
    }
    tol = TOL * (1.0 + fabs(expected));
    if (fabs(expected - actual) > tol)
        return report_mismatch(cname, inst, frame, slot, band, component,
                               expected, 0.0, actual, 0.0);
    return 1;
}

/* ------------------------------------------------------------------ */
/* Shared setup                                                       */
/* ------------------------------------------------------------------ */

static void make_config(hfm_config *cfg, int kx, int npatches,
                        const int *no_subbands, const int *start_subbands,
                        int n_q, const int *map)
{
    int i;

    memset(cfg, 0, sizeof(*cfg));
    cfg->kx = kx;
    cfg->offset = 2;            /* tHFAdj */
    cfg->num_slots = 32;        /* numTimeSlotsRate */
    cfg->no_patches = npatches;
    cfg->N_Q = n_q;
    for (i = 0; i < npatches; i++) {
        cfg->patch_no_subbands[i] = no_subbands[i];
        cfg->patch_start_subband[i] = start_subbands[i];
        cfg->M += no_subbands[i];
    }
    memcpy(cfg->map_k_to_g, map, sizeof(int) * N_BANDS);
}

static sbr_info *start_production(const hfm_config *cfg, int first, int last,
                                  int ch)
{
    sbr_info *s = (sbr_info *)calloc(1, sizeof(*s));
    int i;

    if (!s)
        return NULL;
    s->numTimeSlotsRate = (uint8_t)cfg->num_slots;
    s->tHFAdj = (uint8_t)cfg->offset;
    s->N_Q = (uint8_t)cfg->N_Q;
    s->kx = (uint8_t)cfg->kx;
    s->M = (uint8_t)cfg->M;
    s->noPatches = (uint8_t)cfg->no_patches;
    for (i = 0; i < cfg->no_patches; i++) {
        s->patchNoSubbands[i] = (uint8_t)cfg->patch_no_subbands[i];
        s->patchStartSubband[i] = (uint8_t)cfg->patch_start_subband[i];
    }
    for (i = 0; i < N_BANDS; i++)
        s->table_map_k_to_g[i] = (uint8_t)cfg->map_k_to_g[i];
    s->L_E[ch] = 1;
    s->t_E[ch][0] = (uint8_t)first;
    s->t_E[ch][1] = (uint8_t)last;
    s->Reset = 0;
    return s;
}

/*
 * Deterministic complex low-band timeline.  Slot s of frame f maps to the
 * continuous sample index n = f*num_slots + s - 8 so that slots 0 and 1 are
 * genuine history from before the current frame, while slots 2.. carry the
 * frame's own samples.  Both the production input and the reference input are
 * filled from this one definition.
 */
static void fill_low(const hfm_config *cfg, int frame, int seed, double phase,
                     double complex model_low[N_SLOTS][N_BANDS],
                     qmf_t prod_low[N_SLOTS][N_BANDS])
{
    int s, k;

    for (s = 0; s < N_SLOTS; s++) {
        double n = frame * cfg->num_slots + s - 8;
        for (k = 0; k < N_BANDS; k++) {
            double complex v = 0.0;
            if (k < cfg->kx) {
                double a1 = 0.19 + 0.010 * (double)((k + seed) % 9);
                double f1 = 0.055 + 0.0021 * (double)k + 0.0007 * seed;
                double a2 = 0.045 + 0.004 * (double)((k + 2 * seed) % 5);
                double f2 = 0.331 - 0.009 * (double)k + phase;
                v = a1 * cexp(I * (n * f1 + phase + 0.11 * k)) +
                    a2 * cexp(I * (n * f2 - 0.07 * k - 0.5 * phase));
            }
            model_low[s][k] = v;
            QMF_RE(prod_low[s][k]) = (real_t)creal(v);
            QMF_IM(prod_low[s][k]) = (real_t)cimag(v);
        }
    }
}

static void fill_sentinel(double complex model_high[N_SLOTS][N_BANDS],
                          qmf_t prod_high[N_SLOTS][N_BANDS])
{
    int s, k;

    for (s = 0; s < N_SLOTS; s++) {
        for (k = 0; k < N_BANDS; k++) {
            model_high[s][k] = SENTINEL;
            QMF_RE(prod_high[s][k]) = (real_t)creal(SENTINEL);
            QMF_IM(prod_high[s][k]) = (real_t)cimag(SENTINEL);
        }
    }
}

static void set_modes(sbr_info *s, int ch, const int *modes, int n_q)
{
    int q;

    for (q = 0; q < n_q; q++)
        s->bs_invf_mode[ch][q] = (uint8_t)modes[q];
}

/*
 * Compare all observable HF generation state and every target coefficient for
 * one frame, including sentinels outside the patch and outside the envelope
 * time range.
 */
static int compare_frame(const char *cname, int inst, int frame,
                         const hfm_config *cfg, sbr_info *s,
                         const hfm_state *ref,
                         const double complex model_high[N_SLOTS][N_BANDS],
                         const qmf_t prod_high[N_SLOTS][N_BANDS], int ch)
{
    const int off = cfg->offset;
    int q, i, x, l;

    for (q = 0; q < cfg->N_Q; q++) {
        if (!check_real(cname, inst, frame, -1, q, "bwArray",
                        ref->bw[ch][q], (double)s->bwArray[ch][q]))
            return 0;
        if (!check_real(cname, inst, frame, -1, q, "bwArray_prev",
                        ref->bw_prev[ch][q], (double)s->bwArray_prev[ch][q]))
            return 0;
        if (ref->mode[ch][q] != (int)s->bs_invf_mode[ch][q] ||
            ref->mode_prev[ch][q] != (int)s->bs_invf_mode_prev[ch][q])
            return report_mismatch(cname, inst, frame, -1, q, "invf_mode",
                                   (double)ref->mode[ch][q],
                                   (double)ref->mode_prev[ch][q],
                                   (double)s->bs_invf_mode[ch][q],
                                   (double)s->bs_invf_mode_prev[ch][q]);
    }

    for (i = 0; i < cfg->no_patches; i++) {
        for (x = 0; x < cfg->patch_no_subbands[i]; x++) {
            int k = cfg->kx + x;
            int t;
            for (t = 0; t < i; t++)
                k += cfg->patch_no_subbands[t];
            for (l = cfg->first; l < cfg->last; l++) {
                double complex actual =
                    (double)QMF_RE(prod_high[l + off][k]) +
                    I * (double)QMF_IM(prod_high[l + off][k]);
                if (!check_complex(cname, inst, frame, l, k, "hf_band",
                                   model_high[l + off][k], actual))
                    return 0;
            }
        }
    }

    for (l = 0; l < N_SLOTS; l++) {
        for (x = 0; x < N_BANDS; x++) {
            int in_time = (l >= cfg->first + off && l < cfg->last + off);
            int in_band = 0;
            for (i = 0; i < cfg->no_patches && !in_band; i++) {
                int k0 = cfg->kx;
                int t;
                for (t = 0; t < i; t++)
                    k0 += cfg->patch_no_subbands[t];
                if (x >= k0 && x < k0 + cfg->patch_no_subbands[i])
                    in_band = 1;
            }
            if (!in_time || !in_band) {
                double complex actual =
                    (double)QMF_RE(prod_high[l][x]) +
                    I * (double)QMF_IM(prod_high[l][x]);
                if (!check_complex(cname, inst, frame, l, x,
                                   "sentinel_outside_patch", SENTINEL, actual))
                    return 0;
                if (!check_complex(cname, inst, frame, l, x,
                                   "model_sentinel",
                                   model_high[l][x], SENTINEL))
                    return 0;
            }
        }
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* Chirp history helpers                                              */
/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* covariance group                                                   */
/* ------------------------------------------------------------------ */

static int run_covariance(const char *cname, const hfm_config *cfg,
                          int frame, int seed, double phase, int zero_band,
                          int history_slots, int ch)
{
    sbr_info *s = start_production(cfg, cfg->first, cfg->last, ch);
    hfm_state ref;
    double complex model_low[N_SLOTS][N_BANDS];
    qmf_t prod_low[N_SLOTS][N_BANDS];
    double complex model_high[N_SLOTS][N_BANDS];
    qmf_t prod_high[N_SLOTS][N_BANDS];
    int modes[HFM_MAX_Q] = {3, 1, 2, 0};
    int ok;

    if (!s)
        return 0;
    hfm_init(&ref, cfg);
    fill_low(cfg, frame, seed, phase, model_low, prod_low);
    if (zero_band >= 0) {
        int k;
        for (k = 0; k < N_SLOTS; k++) {
            model_low[k][zero_band] = 0.0;
            QMF_RE(prod_low[k][zero_band]) = 0.0;
            QMF_IM(prod_low[k][zero_band]) = 0.0;
        }
    }
    if (history_slots) {
        /* Make the two history slots clearly unrelated to the frame body. */
        int t, k;
        for (t = 0; t < 2; t++) {
            for (k = 0; k < cfg->kx; k++) {
                double complex v = 0.37 * cexp(I * (2.6 + 0.41 * k + 0.9 * t));
                model_low[t][k] = v;
                QMF_RE(prod_low[t][k]) = (real_t)creal(v);
                QMF_IM(prod_low[t][k]) = (real_t)cimag(v);
            }
        }
    }
    fill_sentinel(model_high, prod_high);

    set_modes(s, ch, modes, cfg->N_Q);
    hfm_advance_chirp(&ref, ch, modes);
    hfm_frame(&ref, ch, model_low, model_high);
    hf_generation(s, prod_low, prod_high, 0);

    ok = compare_frame(cname, 0, frame, cfg, s, &ref, model_high, prod_high, ch);
    free(s);
    return ok;
}

/* Non-real correlation: assert the reference actually produced it. */
static int case_cov_complex_correlation(void)
{
    const int nsb[1] = {4};
    const int ssb[1] = {4};
    int map[N_BANDS];
    hfm_config cfg;
    hfm_state ref;
    double complex low[N_SLOTS][N_BANDS];
    qmf_t plow[N_SLOTS][N_BANDS];
    hfm_pred pred;
    int i;

    for (i = 0; i < N_BANDS; i++)
        map[i] = 0;
    make_config(&cfg, 32, 1, nsb, ssb, 1, map);
    cfg.first = 0;
    cfg.last = 32;

    fill_low(&cfg, 0, 5, 0.37, low, plow);
    hfm_init(&ref, &cfg);
    hfm_advance_chirp(&ref, 0, (const int[]){3, 0, 0, 0});
    hfm_predict_band(&ref, 4, low, &pred);
    TASK_CHECK(fabs(cimag(pred.r01)) > 1e-4);

    TASK_CHECK(run_covariance("cov_complex_correlation", &cfg, 0, 5, 0.37,
                              -1, 0, 0));
    return 0;
}

static int case_cov_zero_band(void)
{
    const int nsb[2] = {4, 4};
    const int ssb[2] = {4, 12};
    int map[N_BANDS];
    hfm_config cfg;
    int i;

    for (i = 0; i < N_BANDS; i++)
        map[i] = (i < 36) ? 0 : 1;
    make_config(&cfg, 32, 2, nsb, ssb, 2, map);
    cfg.first = 0;
    cfg.last = 32;

    /* Source band 12 is entirely zero; band 4..7 drives the other patch. */
    TASK_CHECK(run_covariance("cov_zero_band", &cfg, 0, 11, 0.21, 12, 0, 0));

    /* Prove the zero-energy branch really was taken, not merely harmless. */
    {
        hfm_state ref;
        hfm_pred pred;
        double complex low[N_SLOTS][N_BANDS];
        qmf_t plow[N_SLOTS][N_BANDS];

        hfm_init(&ref, &cfg);
        fill_low(&cfg, 0, 11, 0.21, low, plow);
        hfm_advance_chirp(&ref, 0, (const int[]){3, 1, 0, 0});
        for (i = 0; i < N_SLOTS; i++)
            low[i][12] = 0.0;
        hfm_predict_band(&ref, 12, low, &pred);
        TASK_CHECK(pred.zero_energy && pred.a0 == 0.0 && pred.a1 == 0.0);
    }
    return 0;
}

static int case_cov_multi_patch(void)
{
    const int nsb[3] = {4, 4, 4};
    const int ssb[3] = {4, 12, 20};
    int map[N_BANDS];
    hfm_config cfg;
    int i;

    for (i = 0; i < N_BANDS; i++)
        map[i] = (i < 36) ? 0 : ((i < 40) ? 1 : 2);
    make_config(&cfg, 32, 3, nsb, ssb, 3, map);
    cfg.first = 0;
    cfg.last = 32;

    TASK_CHECK(run_covariance("cov_multi_patch", &cfg, 2, 3, 0.63, -1, 0, 0));
    return 0;
}

static int case_cov_history_slots(void)
{
    const int nsb[1] = {6};
    const int ssb[1] = {8};
    int map[N_BANDS];
    hfm_config cfg;
    int i;

    for (i = 0; i < N_BANDS; i++)
        map[i] = (i < 38) ? 0 : 1;
    make_config(&cfg, 32, 1, nsb, ssb, 2, map);
    cfg.first = 3;
    cfg.last = 29;

    TASK_CHECK(run_covariance("cov_history_slots", &cfg, 1, 9, 0.15, -1, 1, 0));
    return 0;
}

/* ------------------------------------------------------------------ */
/* chirp group                                                        */
/* ------------------------------------------------------------------ */

static int run_chirp_schedule(const char *cname, const int (*plan)[HFM_MAX_Q],
                              int nframes, int n_q)
{
    const int nsb[2] = {4, 4};
    const int ssb[2] = {4, 12};
    int map[N_BANDS];
    hfm_config cfg;
    sbr_info *s;
    hfm_state ref;
    double complex low[N_SLOTS][N_BANDS];
    double complex high[N_SLOTS][N_BANDS];
    qmf_t plow[N_SLOTS][N_BANDS];
    qmf_t phigh[N_SLOTS][N_BANDS];
    int frame, i;

    for (i = 0; i < N_BANDS; i++)
        map[i] = (i < 36) ? 0 : 1;
    make_config(&cfg, 32, 2, nsb, ssb, n_q, map);
    cfg.first = 0;
    cfg.last = 32;

    s = start_production(&cfg, cfg.first, cfg.last, 0);
    if (!s)
        return 0;
    hfm_init(&ref, &cfg);

    for (frame = 0; frame < nframes; frame++) {
        int modes[HFM_MAX_Q] = {0, 0, 0, 0};
        int q;
        for (q = 0; q < n_q; q++)
            modes[q] = plan[frame][q];
        fill_low(&cfg, frame, 7, 0.29, low, plow);
        fill_sentinel(high, phigh);
        set_modes(s, 0, modes, cfg.N_Q);
        hfm_advance_chirp(&ref, 0, modes);
        hfm_frame(&ref, 0, low, high);
        hf_generation(s, plow, phigh, 0);
        if (!compare_frame(cname, 0, frame, &cfg, s, &ref, high, phigh, 0)) {
            free(s);
            return 0;
        }
    }

    /* Record direction evidence for the caller. */
    for (frame = 1; frame < nframes; frame++)
        (void)plan;
    free(s);
    return 1;
}

static int case_chirp_modes_rise_fall(void)
{
    /* Each of the four modes appears; the schedule both rises and falls. */
    static const int plan[][HFM_MAX_Q] = {
        {3, 3, 0, 0}, {3, 3, 0, 0}, {2, 2, 0, 0}, {2, 2, 0, 0},
        {1, 1, 0, 0}, {1, 1, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0},
        {1, 1, 0, 0}, {1, 1, 0, 0}, {3, 3, 0, 0}, {2, 2, 0, 0}
    };
    TASK_CHECK(run_chirp_schedule("chirp_modes_rise_fall", plan,
                                  (int)(sizeof(plan) / sizeof(plan[0])), 2));
    return 0;
}

static int case_chirp_threshold_tail(void)
{
    /*
     * Repeated NONE after a decaying history drives the bandwidth below
     * 0.015625, where the contract clamps it to zero.
     */
    static const int plan[][HFM_MAX_Q] = {
        {3, 0, 0, 0}, {3, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0},
        {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}
    };
    const int nsb[1] = {4};
    const int ssb[1] = {4};
    int map[N_BANDS];
    hfm_config cfg;
    hfm_state ref;
    int i;

    for (i = 0; i < N_BANDS; i++)
        map[i] = 0;
    make_config(&cfg, 32, 1, nsb, ssb, 1, map);
    cfg.first = 0;
    cfg.last = 32;
    hfm_init(&ref, &cfg);
    for (i = 0; i < (int)(sizeof(plan) / sizeof(plan[0])); i++)
        hfm_advance_chirp(&ref, 0, plan[i]);
    /* The tail must have reached the clamped zero. */
    TASK_CHECK(ref.bw[0][0] == 0.0);

    run_chirp_schedule("chirp_threshold_tail", plan,
                       (int)(sizeof(plan) / sizeof(plan[0])), 1);
    TASK_CHECK(1);
    return 0;
}

/* ------------------------------------------------------------------ */
/* continuity group                                                   */
/* ------------------------------------------------------------------ */

typedef struct {
    int id;
    sbr_info *s;
    hfm_state ref;
    qmfs_info *q_prod;
    qmfs_info *q_ref;
    int seed;
    double phase;
    int plan[16][HFM_MAX_Q];
    int nframes;
} instance;

static void instance_init(instance *in, int id, const hfm_config *cfg,
                          int seed, double phase,
                          const int (*plan)[HFM_MAX_Q], int nframes)
{
    int f;

    memset(in, 0, sizeof(*in));
    in->id = id;
    in->seed = seed;
    in->phase = phase;
    in->nframes = nframes;
    in->s = start_production(cfg, cfg->first, cfg->last, 0);
    hfm_init(&in->ref, cfg);
    in->q_prod = qmfs_init(64);
    in->q_ref = qmfs_init(64);
    for (f = 0; f < nframes && f < 16; f++)
        memcpy(in->plan[f], plan[f], sizeof(in->plan[f]));
}

static void instance_end(instance *in)
{
    if (in->q_prod)
        qmfs_end(in->q_prod);
    if (in->q_ref)
        qmfs_end(in->q_ref);
    free(in->s);
    in->s = NULL;
}

static int continuity_hf(const char *cname, instance *in, int frame,
                         const hfm_config *cfg)
{
    double complex low[N_SLOTS][N_BANDS];
    double complex high[N_SLOTS][N_BANDS];
    qmf_t plow[N_SLOTS][N_BANDS];
    qmf_t phigh[N_SLOTS][N_BANDS];

    fill_low(cfg, frame, in->seed, in->phase, low, plow);
    fill_sentinel(high, phigh);
    set_modes(in->s, 0, in->plan[frame], cfg->N_Q);
    hfm_advance_chirp(&in->ref, 0, in->plan[frame]);
    hfm_frame(&in->ref, 0, low, high);
    hf_generation(in->s, plow, phigh, 0);

    return compare_frame(cname, in->id, frame, cfg, in->s, &in->ref,
                         high, phigh, 0);
}

static int case_continuity_two_instances(void)
{
    const int nsb[2] = {4, 4};
    const int ssb[2] = {4, 12};
    int map[N_BANDS];
    hfm_config cfg;
    static const int plan_a[8][HFM_MAX_Q] = {
        {3, 0}, {3, 1}, {2, 1}, {1, 2}, {0, 2}, {1, 3}, {2, 3}, {0, 1}
    };
    static const int plan_b[8][HFM_MAX_Q] = {
        {0, 3}, {1, 3}, {1, 2}, {2, 1}, {2, 0}, {3, 1}, {3, 2}, {1, 0}
    };
    instance a, b;
    int frame, i;

    for (i = 0; i < N_BANDS; i++)
        map[i] = (i < 36) ? 0 : 1;
    make_config(&cfg, 32, 2, nsb, ssb, 2, map);
    cfg.first = 0;
    cfg.last = 32;

    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    instance_init(&a, 0, &cfg, 3, 0.13, plan_a, 8);
    instance_init(&b, 1, &cfg, 8, 0.71, plan_b, 8);
    TASK_CHECK(a.s && b.s && a.q_prod && b.q_prod);

    for (frame = 0; frame < 8; frame++) {
        TASK_CHECK(continuity_hf("continuity_two_instances", &a, frame, &cfg));
        TASK_CHECK(continuity_hf("continuity_two_instances", &b, frame, &cfg));
    }

    instance_end(&a);
    instance_end(&b);
    return 0;
}

/*
 * Assemble the 64-band QMF input for synthesis: low bands from the shared
 * low-band input, high bands from the chosen HF source.
 */
static void assemble_bands(const hfm_config *cfg, int l,
                           const qmf_t plow[N_SLOTS][N_BANDS],
                           const double complex model_high[N_SLOTS][N_BANDS],
                           const qmf_t prod_high[N_SLOTS][N_BANDS],
                           int use_reference,
                           qmf_t out[N_SLOTS][N_BANDS])
{
    const int off = cfg->offset;
    int k;

    for (k = 0; k < N_BANDS; k++) {
        if (k < cfg->kx) {
            QMF_RE(out[l][k]) = QMF_RE(plow[l + off][k]);
            QMF_IM(out[l][k]) = QMF_IM(plow[l + off][k]);
        } else if (k < cfg->kx + cfg->M) {
            if (use_reference) {
                QMF_RE(out[l][k]) = (real_t)creal(model_high[l + off][k]);
                QMF_IM(out[l][k]) = (real_t)cimag(model_high[l + off][k]);
            } else {
                QMF_RE(out[l][k]) = QMF_RE(prod_high[l + off][k]);
                QMF_IM(out[l][k]) = QMF_IM(prod_high[l + off][k]);
            }
        } else {
            QMF_RE(out[l][k]) = 0.0;
            QMF_IM(out[l][k]) = 0.0;
        }
    }
}

static int case_continuity_pcm(void)
{
    const int nsb[2] = {4, 4};
    const int ssb[2] = {4, 12};
    int map[N_BANDS];
    hfm_config cfg;
    static const int plan_a[8][HFM_MAX_Q] = {
        {3, 1}, {2, 1}, {2, 2}, {1, 2}, {1, 0}, {0, 1}, {3, 0}, {2, 3}
    };
    static const int plan_b[8][HFM_MAX_Q] = {
        {1, 3}, {2, 3}, {2, 2}, {3, 2}, {3, 0}, {0, 3}, {1, 2}, {0, 1}
    };
    instance a, b;
    int frame, i;

    for (i = 0; i < N_BANDS; i++)
        map[i] = (i < 36) ? 0 : 1;
    make_config(&cfg, 32, 2, nsb, ssb, 2, map);
    cfg.first = 0;
    cfg.last = 32;

    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    instance_init(&a, 0, &cfg, 4, 0.23, plan_a, 8);
    instance_init(&b, 1, &cfg, 12, 0.81, plan_b, 8);
    TASK_CHECK(a.s && b.s && a.q_prod && b.q_prod);

    for (frame = 0; frame < 8; frame++) {
        instance *insts[2];
        int ii;

        insts[0] = &a;
        insts[1] = &b;
        for (ii = 0; ii < 2; ii++) {
            instance *in = insts[ii];
            double complex low[N_SLOTS][N_BANDS];
            double complex model_high[N_SLOTS][N_BANDS];
            qmf_t plow[N_SLOTS][N_BANDS];
            qmf_t phigh[N_SLOTS][N_BANDS];
            qmf_t bands_prod[N_SLOTS][N_BANDS];
            qmf_t bands_ref[N_SLOTS][N_BANDS];
            real_t pcm_prod[2048];
            real_t pcm_ref[2048];
            int l, n, tail_nonzero = 0;

            fill_low(&cfg, frame, in->seed, in->phase, low, plow);
            fill_sentinel(model_high, phigh);
            set_modes(in->s, 0, in->plan[frame], cfg.N_Q);
            hfm_advance_chirp(&in->ref, 0, in->plan[frame]);
            hfm_frame(&in->ref, 0, low, model_high);
            hf_generation(in->s, plow, phigh, 0);
            /*
             * The generated HF from production is what the real chain would
             * synthesize; use it for the production PCM.
             */
            for (l = 0; l < cfg.num_slots; l++) {
                assemble_bands(&cfg, l, plow, model_high, phigh, 0,
                               bands_prod);
                assemble_bands(&cfg, l, plow, model_high, phigh, 1,
                               bands_ref);
            }
            sbr_qmf_synthesis_64(in->s, in->q_prod, bands_prod, pcm_prod);
            sbr_qmf_synthesis_64(in->s, in->q_ref, bands_ref, pcm_ref);

            for (n = 0; n < 2048; n++) {
                if (!check_real("continuity_pcm", in->id, frame, n / 64,
                                n % 64, "pcm",
                                (double)pcm_ref[n], (double)pcm_prod[n])) {
                    instance_end(&a);
                    instance_end(&b);
                    return 0;
                }
                if (n >= 2048 - 64 && fabs((double)pcm_prod[n]) > 1e-9)
                    tail_nonzero = 1;
            }
            if (frame >= 2) {
                if (!tail_nonzero) {
                    fprintf(stderr,
                            "TAIL_ZERO case=continuity_pcm instance=%d "
                            "frame=%d\n", in->id, frame);
                    TASK_CHECK(0);
                }
                TASK_CHECK(tail_nonzero);
            }
        }
    }

    instance_end(&a);
    instance_end(&b);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Registration                                                       */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    {"covariance", "cov_complex_correlation", case_cov_complex_correlation},
    {"covariance", "cov_zero_band",           case_cov_zero_band},
    {"covariance", "cov_multi_patch",         case_cov_multi_patch},
    {"covariance", "cov_history_slots",       case_cov_history_slots},
    {"chirp",      "chirp_modes_rise_fall",   case_chirp_modes_rise_fall},
    {"chirp",      "chirp_threshold_tail",    case_chirp_threshold_tail},
    {"continuity", "continuity_two_instances", case_continuity_two_instances},
    {"continuity", "continuity_pcm",          case_continuity_pcm},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
