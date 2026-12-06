/* Offline predictor training for Nintendo DSP ADPCM.
 *
 * A second-order correlation (LPC) model is estimated on every non-silent
 * analysis window of the input, the per-window models are clustered into at
 * most 7 centers with a deterministic farthest-point k-means, and the centers
 * are quantized to Q11 under the hardware stability constraints. Pair 0 of
 * the resulting table is always (0,0).
 */
#include "dsp_encoder.h"

#include <math.h>
#include <string.h>

#define DSP_MAX_SAMPLES 65536

#define LPC_WINDOW 128
#define LPC_HOP 64
#define LPC_MAX_MODELS (DSP_MAX_SAMPLES / LPC_HOP + 1)
#define LPC_CENTERS 7
#define LPC_ITERATIONS 25

typedef struct { double a1, a2; } lpc_model_t;

/* small stable fallback set for silent or too-short input (never all zero) */
static const int16_t dsp_fallback_coefs[16] = {
    0,0, 1024,0, 0,512, 1536,-512, 0,0, 0,0, 0,0, 0,0
};

/* quantize a floating point model to Q11, projected into the stability
 * triangle -2048 < a2 < 2048, a1+a2 < 2048, a2-a1 < 2048 */
static void quantize_pair(double a1, double a2, int *out_a1, int *out_a2) {
    long q2 = lrint(a2 * 2048.0);
    long q1 = lrint(a1 * 2048.0);
    long lo, hi;
    if (q2 > 2047) q2 = 2047;
    if (q2 < -2047) q2 = -2047;
    lo = q2 - 2047; /* a2 - a1 <= 2047 */
    hi = 2047 - q2; /* a1 + a2 <= 2047 */
    if (q1 < lo) q1 = lo;
    if (q1 > hi) q1 = hi;
    *out_a1 = (int)q1;
    *out_a2 = (int)q2;
}

static double model_dist2(const lpc_model_t *a, const lpc_model_t *b) {
    double d1 = a->a1 - b->a1;
    double d2 = a->a2 - b->a2;
    return d1 * d1 + d2 * d2;
}

int dsp_train_predictors(const int16_t *pcm, uint32_t count, int16_t coefs[16]) {
    lpc_model_t models[LPC_MAX_MODELS];
    lpc_model_t centers[LPC_CENTERS];
    int assign[LPC_MAX_MODELS];
    int counts[LPC_CENTERS];
    int order[LPC_CENTERS];
    int m = 0, k, i, j, c, iter, n;
    uint32_t start;

    if (!pcm || !coefs || count < 1 || count > DSP_MAX_SAMPLES)
        return 0;

    /* second-order correlation model per non-silent window */
    for (start = 0; start + LPC_WINDOW <= count; start += LPC_HOP) {
        double s00 = 0, s11 = 0, s01 = 0, t0 = 0, t1 = 0, det, a1, a2;
        for (i = 2; i < LPC_WINDOW; i++) {
            double x0 = pcm[start + i];
            double x1 = pcm[start + i - 1];
            double x2 = pcm[start + i - 2];
            s00 += x1 * x1;
            s11 += x2 * x2;
            s01 += x1 * x2;
            t0 += x0 * x1;
            t1 += x0 * x2;
        }
        det = s00 * s11 - s01 * s01;
        if (det < 1.0) /* silent or degenerate window */
            continue;
        a1 = (t0 * s11 - t1 * s01) / det;
        a2 = (s00 * t1 - s01 * t0) / det;
        if (!isfinite(a1) || !isfinite(a2))
            continue;
        models[m].a1 = a1;
        models[m].a2 = a2;
        m++;
    }

    if (m == 0) { /* silence or input shorter than one analysis window */
        memcpy(coefs, dsp_fallback_coefs, sizeof(dsp_fallback_coefs));
        return 1;
    }

    k = m < LPC_CENTERS ? m : LPC_CENTERS;

    /* deterministic farthest-point initialization */
    {
        int first = 0;
        double best = -1.0;
        for (i = 0; i < m; i++) {
            double norm = models[i].a1 * models[i].a1 + models[i].a2 * models[i].a2;
            if (norm > best) {
                best = norm;
                first = i;
            }
        }
        centers[0] = models[first];
    }
    for (j = 1; j < k; j++) {
        int bi = 0;
        double bd = -1.0;
        for (i = 0; i < m; i++) {
            double dmin = 0;
            for (c = 0; c < j; c++) {
                double d = model_dist2(&models[i], &centers[c]);
                if (c == 0 || d < dmin)
                    dmin = d;
            }
            if (dmin > bd) {
                bd = dmin;
                bi = i;
            }
        }
        centers[j] = models[bi];
    }

    /* Lloyd iterations, ties resolve to the lowest center index */
    for (iter = 0; iter < LPC_ITERATIONS; iter++) {
        double s1[LPC_CENTERS] = {0};
        double s2[LPC_CENTERS] = {0};
        memset(counts, 0, sizeof(counts));
        for (i = 0; i < m; i++) {
            int bc = 0;
            double bd = 0;
            for (c = 0; c < k; c++) {
                double d = model_dist2(&models[i], &centers[c]);
                if (c == 0 || d < bd) {
                    bd = d;
                    bc = c;
                }
            }
            assign[i] = bc;
            s1[bc] += models[i].a1;
            s2[bc] += models[i].a2;
            counts[bc]++;
        }
        for (c = 0; c < k; c++) {
            if (counts[c]) {
                centers[c].a1 = s1[c] / counts[c];
                centers[c].a2 = s2[c] / counts[c];
            }
        }
    }

    /* order centers by descending cluster size, ties by (a1,a2) ascending */
    for (c = 0; c < k; c++)
        order[c] = c;
    for (i = 0; i < k; i++) {
        for (j = i + 1; j < k; j++) {
            const lpc_model_t *ci = &centers[order[i]];
            const lpc_model_t *cj = &centers[order[j]];
            int swap = 0;
            if (counts[order[j]] > counts[order[i]])
                swap = 1;
            else if (counts[order[j]] == counts[order[i]] &&
                     (cj->a1 < ci->a1 || (cj->a1 == ci->a1 && cj->a2 < ci->a2)))
                swap = 1;
            if (swap) {
                int t = order[i];
                order[i] = order[j];
                order[j] = t;
            }
        }
    }

    /* quantize, drop duplicates and (0,0) (reserved for pair 0) */
    memset(coefs, 0, 16 * sizeof(int16_t));
    n = 1;
    for (i = 0; i < k && n < 8; i++) {
        int q1, q2, dup = 0;
        quantize_pair(centers[order[i]].a1, centers[order[i]].a2, &q1, &q2);
        if (q1 == 0 && q2 == 0)
            continue;
        for (j = 1; j < n; j++) {
            if (coefs[2 * j] == q1 && coefs[2 * j + 1] == q2) {
                dup = 1;
                break;
            }
        }
        if (dup)
            continue;
        coefs[2 * n] = (int16_t)q1;
        coefs[2 * n + 1] = (int16_t)q2;
        n++;
    }
    if (n == 1) { /* everything quantized to zero: keep the table nonzero */
        coefs[2] = 1024;
        coefs[3] = 0;
    }
    return 1;
}
