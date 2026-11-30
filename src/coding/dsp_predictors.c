/*
 * dsp_predictors.c - offline Nintendo DSP ADPCM predictor training.
 *
 * Learns up to seven second-order prediction pairs from the input sound:
 * non-silent analysis windows are modelled with order-2 autocorrelation
 * (Yule-Walker normal equations), locally different models are clustered
 * with deterministic agglomerative merging, and the surviving centres are
 * quantised to Q11. Pair 0 is always (0,0); the rest come out of the
 * material rather than a fixed replacement table.
 */
#include "dsp_encoder.h"

#include <math.h>
#include <string.h>

#define DSP_PAIRS           8
#define DSP_WINDOW_SAMPLES  256   /* analysis window length */
#define DSP_WINDOW_MIN      32    /* shorter tails cannot be modelled */
#define DSP_MAX_CENTERS     7     /* pair 0 plus at most seven learned ones */
#define DSP_MAX_WINDOWS     (65536 / DSP_WINDOW_MIN + 1)

typedef struct {
    double a1, a2;
    uint32_t weight;
    uint32_t order;
    int alive;
} dsp_center_t;

/* stable fallback pairs used for silence / material too short to analyse;
 * every pair stays strictly inside the DSP coefficient stability triangle */
static const int16_t dsp_fallback[DSP_PAIRS - 1][2] = {
    { 2047,     0}, { 1535,  -512}, {  512, -1535},
    { -512, -1535}, {-1535,  -512}, {-2047,     0},
    { 1024,  1023}
};

/* estimate one order-2 model over pcm[start..start+len); returns 0 when the
 * window is silent or the 2x2 normal equations degenerate */
static int dsp_window_model(const int16_t *pcm, uint32_t start, uint32_t len,
                            double *out_a1, double *out_a2) {
    double r0 = 0.0, r1 = 0.0, r2 = 0.0;
    double det, a1, a2;
    uint32_t t;

    for (t = start + 2; t < start + len; t++) {
        double x0 = (double)pcm[t];
        double x1 = (double)pcm[t - 1];
        double x2 = (double)pcm[t - 2];
        r0 += x1 * x1;
        r1 += x1 * x0;
        r2 += x2 * x0;
    }

    /* ignore silent windows: average energy below ~4 LSB RMS */
    if (!(r0 > 16.0 * (double)len))
        return 0;

    det = r0 * r0 - r1 * r1;
    if (!(det > 1e-12 * r0 * r0))
        return 0;

    /* normal equations: r0*a1 + r1*a2 = r1, r1*a1 + r0*a2 = r2 */
    a1 = r1 * (r0 - r2) / det;
    a2 = (r0 * r2 - r1 * r1) / det;
    if (!isfinite(a1) || !isfinite(a2))
        return 0;

    *out_a1 = a1;
    *out_a2 = a2;
    return 1;
}

/* pull the continuous model strictly inside the quantised stability
 * triangle so rounding cannot land on a forbidden boundary */
static void dsp_clamp_model(double *a1, double *a2) {
    const double margin = 1.5;
    double x1 = *a1, x2 = *a2;

    if (x2 > 2048.0 - margin) x2 = 2048.0 - margin;
    if (x2 < -2048.0 + margin) x2 = -2048.0 + margin;
    if (x1 > 2048.0 - margin - x2) x1 = 2048.0 - margin - x2;
    if (x1 < x2 - 2048.0 + margin) x1 = x2 - 2048.0 + margin;

    *a1 = x1;
    *a2 = x2;
}

static int dsp_pair_valid(int a1, int a2) {
    return a2 > -2048 && a2 < 2048 && (a1 + a2) < 2048 && (a2 - a1) < 2048;
}

/* quantise one centre to Q11, nudging inward if rounding grazes a border */
static void dsp_quantize_pair(double a1d, double a2d, int *a1q, int *a2q) {
    int a1 = (int)lrint(a1d);
    int a2 = (int)lrint(a2d);

    while (a2 <= -2048) a2++;
    while (a2 >= 2048) a2--;
    while (a1 + a2 >= 2048) a1--;
    while (a2 - a1 >= 2048) a1++;

    *a1q = a1;
    *a2q = a2;
}

int dsp_train_predictors(const int16_t *pcm, uint32_t count, int16_t coefs[16]) {
    dsp_center_t centers[DSP_MAX_WINDOWS];
    uint32_t n = 0, i, j;

    if (!pcm || !coefs || count == 0 || count > 65536)
        return 0;

    memset(centers, 0, sizeof(centers));

    /* one autocorrelation model per non-silent, non-overlapping window */
    for (i = 0; i < count; i += DSP_WINDOW_SAMPLES) {
        uint32_t len = count - i;
        double a1, a2;
        if (len > DSP_WINDOW_SAMPLES) len = DSP_WINDOW_SAMPLES;
        if (len < DSP_WINDOW_MIN) continue;
        if (!dsp_window_model(pcm, i, len, &a1, &a2)) continue;
        dsp_clamp_model(&a1, &a2);
        centers[n].a1 = a1;
        centers[n].a2 = a2;
        centers[n].weight = 1;
        centers[n].order = n;
        centers[n].alive = 1;
        n++;
    }

    /* deterministic agglomerative clustering: repeatedly merge the closest
     * pair of centres (weighted mean), ties keep the smallest indices */
    while (1) {
        uint32_t alive_count = 0, bi = 0, bj = 0;
        double best_dist = 0.0;
        int have = 0;

        for (i = 0; i < n; i++) {
            if (!centers[i].alive) continue;
            alive_count++;
            for (j = i + 1; j < n; j++) {
                double da, db, dist;
                if (!centers[j].alive) continue;
                da = centers[i].a1 - centers[j].a1;
                db = centers[i].a2 - centers[j].a2;
                dist = da * da + db * db;
                if (!have || dist < best_dist) {
                    have = 1;
                    best_dist = dist;
                    bi = i;
                    bj = j;
                }
            }
        }

        if (alive_count <= DSP_MAX_CENTERS || !have)
            break;

        {
            uint32_t w = centers[bi].weight + centers[bj].weight;
            centers[bi].a1 = (centers[bi].a1 * (double)centers[bi].weight
                            + centers[bj].a1 * (double)centers[bj].weight) / (double)w;
            centers[bi].a2 = (centers[bi].a2 * (double)centers[bi].weight
                            + centers[bj].a2 * (double)centers[bj].weight) / (double)w;
            centers[bi].weight = w;
            centers[bj].alive = 0;
        }
    }

    /* surviving centres, heaviest first, first-seen order breaks ties */
    {
        uint32_t order[DSP_MAX_WINDOWS];
        uint32_t alive = 0, k;
        for (i = 0; i < n; i++)
            if (centers[i].alive) order[alive++] = i;
        for (i = 0; i < alive; i++) {
            for (j = i + 1; j < alive; j++) {
                if (centers[order[j]].weight > centers[order[i]].weight ||
                    (centers[order[j]].weight == centers[order[i]].weight &&
                     centers[order[j]].order < centers[order[i]].order)) {
                    uint32_t tmp = order[i];
                    order[i] = order[j];
                    order[j] = tmp;
                }
            }
        }

        memset(coefs, 0, 16 * sizeof(int16_t)); /* pair 0 fixed at (0,0) */

        {
            int16_t pairs[DSP_PAIRS][2];
            int used = 1; /* slot 0 is the zero pair */
            int f;

            pairs[0][0] = 0;
            pairs[0][1] = 0;

            for (k = 0; k < alive && used < DSP_PAIRS; k++) {
                int a1, a2, dup = 0, s;
                dsp_clamp_model(&centers[order[k]].a1, &centers[order[k]].a2);
                dsp_quantize_pair(centers[order[k]].a1, centers[order[k]].a2, &a1, &a2);
                if (!dsp_pair_valid(a1, a2))
                    continue;
                for (s = 0; s < used; s++) {
                    if (pairs[s][0] == a1 && pairs[s][1] == a2) {
                        dup = 1;
                        break;
                    }
                }
                if (dup || (a1 == 0 && a2 == 0))
                    continue;
                pairs[used][0] = (int16_t)a1;
                pairs[used][1] = (int16_t)a2;
                used++;
            }

            /* silence / very short material: fill with stable fallbacks so
             * the table is never entirely zero */
            for (f = 0; f < (int)(sizeof(dsp_fallback) / sizeof(dsp_fallback[0])) && used < DSP_PAIRS; f++) {
                int a1 = dsp_fallback[f][0], a2 = dsp_fallback[f][1], dup = 0, s;
                for (s = 0; s < used; s++) {
                    if (pairs[s][0] == a1 && pairs[s][1] == a2) {
                        dup = 1;
                        break;
                    }
                }
                if (dup) continue;
                pairs[used][0] = (int16_t)a1;
                pairs[used][1] = (int16_t)a2;
                used++;
            }

            for (f = 0; f < DSP_PAIRS; f++) {
                coefs[f * 2 + 0] = pairs[f][0];
                coefs[f * 2 + 1] = pairs[f][1];
            }
        }
    }

    return 1;
}
