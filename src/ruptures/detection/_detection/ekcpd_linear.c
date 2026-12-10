#include <stdlib.h>
#include <math.h>

#include "ekcpd_linear.h"

/*
 * Numerically stable linear-kernel (== L2 within-segment centered sum of
 * squares) change-point dynamic programs.
 *
 * The linear kernel segment cost equals the summed squared deviation from
 * the segment mean. The generic kernel implementation builds it from kernel
 * block sums, which cancels two quantities of magnitude ~ n*|x|^2 against
 * each other; with projected coordinates of several million metres and
 * millimetre noise (or with a segment sitting at a relocated site hundreds
 * of kilometres away) every meaningful digit is lost.
 *
 * Here each candidate start s keeps a persistent Welford state
 * (running mean and M2) for the segment [s, t); when endpoint t advances,
 * the new sample x_{t-1} is appended to every active state. Welford's
 * update only forms x - mean (a small residual relative to the level), so
 * the costs stay accurate for arbitrary global offsets, scale changes and
 * large between-site jumps. The dynamic-programming structure, min_size
 * constraints, tie breaking and PELT pruning mirror the generic kernel
 * code, and the path-matrix layouts are identical.
 */

static inline int imin_int(int a, int b) { return a > b ? b : a; }
static inline int imax_int(int a, int b) { return a > b ? a : b; }

/* Append the new sample at index t-1 to the persistent Welford states of
 * all starts s in [s_lo, t-1]. After the call Cbuf[s] holds the stable
 * cost C(s, t) = sum_d M2[s, d].
 *
 * mu / m2 have shape (n_samples+1) * n_dims, row major [s, d].
 * inv_len[L] = 1/L for L = 1..n_samples. */
static void linear_update_states(const double *__restrict signal, int n_dims,
                                 int t, int s_lo,
                                 double *__restrict mu,
                                 double *__restrict m2,
                                 const double *__restrict inv_len,
                                 double *__restrict Cbuf) {
    const int p = t - 1; /* index of the newly appended sample */

    if (n_dims == 1) {
        const double xnew = signal[p];
        /* New singleton segment [t-1, t). */
        mu[t - 1] = xnew;
        m2[t - 1] = 0.0;
        Cbuf[t - 1] = 0.0;
        for (int s = t - 2; s >= s_lo; s--) {
            const int L = t - s;
            const double invL = inv_len[L];
            const double ms = mu[s];
            const double delta = xnew - ms;
            const double new_mean = ms + delta * invL;
            mu[s] = new_mean;
            /* Welford M2 update: M2 += delta^2 * (L-1)/L. */
            const double d2 = delta * delta;
            const double new_m2 = m2[s] + d2 * (1.0 - invL);
            m2[s] = new_m2;
            Cbuf[s] = new_m2;
        }
        return;
    }

    const double *xnew = signal + (size_t)p * n_dims;
    /* New singleton segment [t-1, t). */
    double *mu_new = mu + (size_t)(t - 1) * n_dims;
    double *m2_new = m2 + (size_t)(t - 1) * n_dims;
    for (int j = 0; j < n_dims; j++) {
        mu_new[j] = xnew[j];
        m2_new[j] = 0.0;
    }
    Cbuf[t - 1] = 0.0;

    for (int s = t - 2; s >= s_lo; s--) {
        const int L = t - s;
        const double invL = inv_len[L];
        double *xs_mu = mu + (size_t)s * n_dims;
        double *xs_m2 = m2 + (size_t)s * n_dims;
        double cost = 0.0;
        for (int j = 0; j < n_dims; j++) {
            const double x = xnew[j];
            const double ms = xs_mu[j];
            const double delta = x - ms;
            const double new_mean = ms + delta * invL;
            xs_mu[j] = new_mean;
            const double d2 = delta * delta;
            const double new_m2 = xs_m2[j] + d2 * (1.0 - invL);
            xs_m2[j] = new_m2;
            cost += new_m2;
        }
        Cbuf[s] = cost;
    }
}

/* ------------------------------------------------------------------------ */
/* Exact dynamic program for a fixed number of change points.                */
/* M_path has shape (n_samples+1) * (n_bkps+1), row-major [t, k].          */
/* ------------------------------------------------------------------------ */
void ekcpd_linear_compute(double *signal, int n_samples, int n_dims,
                           int n_bkps, int min_size, int *M_path) {
    const int stride = n_bkps + 1;
    const size_t f_count = (size_t)(n_samples + 1) * (size_t)stride;
    const size_t state_count = (size_t)(n_samples + 1) * (size_t)n_dims;

    double *F = (double *)malloc(f_count * sizeof(double));
    double *Cbuf = (double *)malloc((size_t)(n_samples + 1) * sizeof(double));
    double *mu = (double *)calloc(state_count, sizeof(double));
    double *m2 = (double *)calloc(state_count, sizeof(double));
    double *inv_len = (double *)malloc((size_t)(n_samples + 2) * sizeof(double));
    if (F == NULL || Cbuf == NULL || mu == NULL || m2 == NULL || inv_len == NULL) {
        free(F); free(Cbuf); free(mu); free(m2); free(inv_len);
        return;
    }
    for (int L = 1; L <= n_samples + 1; L++) {
        inv_len[L] = 1.0 / (double)L;
    }

    for (int t = 0; t <= n_samples; t++) {
        double *Ft = F + (size_t)t * stride;
        int *Pt = M_path + (size_t)t * stride;
        for (int k = 0; k <= n_bkps; k++) {
            Ft[k] = (k == 0) ? 0.0 : INFINITY;
            Pt[k] = 0;
        }
    }
    F[0] = 0.0;

    for (int t = 1; t <= n_samples; t++) {
        double *Ft = F + (size_t)t * stride;

        /* Update stable segment costs C(s, t) for all starts. */
        linear_update_states(signal, n_dims, t, 0, mu, m2, inv_len, Cbuf);
        Ft[0] = Cbuf[0];

        /* Ascending s with strict improvement reproduces the reference
         * tie breaking (the smallest admissible predecessor wins ties). */
        for (int s = min_size; s <= t - min_size; s++) {
            const double c_cost = Cbuf[s];
            const double *Fs = F + (size_t)s * stride;
            const int k_max = imin_int(n_bkps, s / min_size);
            for (int k = 1; k <= k_max; k++) {
                const double c_sum = Fs[k - 1] + c_cost;
                if (c_sum < Ft[k]) {
                    Ft[k] = c_sum;
                    M_path[(size_t)t * stride + k] = s;
                }
            }
        }
    }

    free(F);
    free(Cbuf);
    free(mu);
    free(m2);
    free(inv_len);
}

/* ------------------------------------------------------------------------ */
/* Penalized PELT dynamic program with safe candidate pruning.              */
/* M_path has length n_samples+1; M_path[t] is the predecessor of t.        */
/* ------------------------------------------------------------------------ */
void ekcpd_linear_pelt_compute(double *signal, int n_samples, int n_dims,
                               double beta, int min_size, int *M_path) {
    const size_t state_count = (size_t)(n_samples + 1) * (size_t)n_dims;

    double *F = (double *)calloc((size_t)(n_samples + 1), sizeof(double));
    double *Prune = (double *)malloc((size_t)(n_samples + 1) * sizeof(double));
    double *Cbuf = (double *)malloc((size_t)(n_samples + 1) * sizeof(double));
    double *mu = (double *)calloc(state_count, sizeof(double));
    double *m2 = (double *)calloc(state_count, sizeof(double));
    double *inv_len = (double *)malloc((size_t)(n_samples + 2) * sizeof(double));
    if (F == NULL || Prune == NULL || Cbuf == NULL || mu == NULL || m2 == NULL || inv_len == NULL) {
        free(F); free(Prune); free(Cbuf); free(mu); free(m2); free(inv_len);
        return;
    }
    for (int L = 1; L <= n_samples + 1; L++) {
        inv_len[L] = 1.0 / (double)L;
    }
    for (int t = 0; t <= n_samples; t++) {
        M_path[t] = 0;
        Prune[t] = 0.0;
        Cbuf[t] = 0.0;
    }
    F[0] = 0.0;

    int s_min = 0;

    /* For t < 2*min_size no split can respect the minimum segment length:
     * the only admissible partition of [0, t) is one segment. The persistent
     * states are still advanced so that later candidates are ready. */
    const int prefix_end = imin_int(2 * min_size - 1, n_samples);
    for (int t = 1; t <= prefix_end; t++) {
        linear_update_states(signal, n_dims, t, 0, mu, m2, inv_len, Cbuf);
        F[t] = Cbuf[0] + beta;
        M_path[t] = 0;
    }

    for (int t = 2 * min_size; t <= n_samples; t++) {
        /* Advance stable Welford states over the active candidate range;
         * Cbuf[s] then holds C(s, t). */
        linear_update_states(signal, n_dims, t, s_min, mu, m2, inv_len, Cbuf);

        /* First candidate is the current lower bound (0 on the first
         * iterations, otherwise a valid start >= min_size). */
        double cand = F[s_min] + Cbuf[s_min];
        Prune[s_min] = cand;
        double best = cand + beta;
        int best_s = s_min;

        const int s_start = imax_int(s_min + 1, min_size);
        const int s_end = t - min_size;
        for (int s = s_start; s <= s_end; s++) {
            cand = F[s] + Cbuf[s];
            Prune[s] = cand;
            const double penalized = cand + beta;
            if (penalized < best) {
                best = penalized;
                best_s = s;
            }
        }
        F[t] = best;
        M_path[t] = best_s;

        /* PELT pruning: a candidate s with F[s] + C(s, t) >= F[t] cannot
         * be the optimal predecessor of any later endpoint (the linear
         * kernel cost is the monotone L2 cost, and the threshold keeps the
         * same penalty margin as the generic implementation). Walk the
         * active lower bound upward, skipping invalid starts 1..min_size-1
         * after candidate 0 is removed. */
        int new_min = s_min;
        while (new_min <= s_end) {
            if (Prune[new_min] < F[t]) {
                break;
            }
            if (new_min == 0) {
                new_min = min_size;
            } else {
                new_min++;
            }
        }
        s_min = new_min;
    }

    free(F);
    free(Prune);
    free(Cbuf);
    free(mu);
    free(m2);
    free(inv_len);
}
