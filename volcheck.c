/*
 * volcheck: replays a few synthetic price tapes through the windowed
 * dispersion indicators and prints what comes out.
 *
 *   make volcheck && ./volcheck
 */

#include "indicators.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>

static unsigned long long rng_state = 88172645463325252ULL;
static double urand(void) {
    rng_state ^= rng_state << 13; rng_state ^= rng_state >> 7; rng_state ^= rng_state << 17;
    return (double)(rng_state >> 11) * (1.0 / 9007199254740992.0);
}
static double nrand(void) {
    double u = urand(), v = urand();
    if (u < 1e-300) u = 1e-300;
    return sqrt(-2.0 * log(u)) * cos(6.283185307179586 * v);
}
static double tick(double x, double t) { return floor(x / t + 0.5) * t; }

/* Slow reference: recompute each window from scratch. */
static double exact_var(const double *x, int n) {
    double m = 0, s = 0, c = 0; int j;
    for (j = 0; j < n; ++j) m += x[j];
    m /= n;
    for (j = 0; j < n; ++j) { double d = x[j] - m; s += d * d; c += d; }
    return (s - c * c / n) / n;
}

static double cpu_ms(void) { return 1000.0 * (double)clock() / CLOCKS_PER_SEC; }

static void run1(const char *name, const double *in, int n, const double *opt, double **out) {
    const ti_indicator_info *info = ti_find_indicator(name);
    const double *inputs[1] = {in};
    int r = info->indicator(n, inputs, opt, out);
    if (r != TI_OKAY) { printf("%s failed: %d\n", name, r); exit(1); }
}

static void report_tape(const char *label, const double *x, int n, int period) {
    double opt[1] = {period};
    int m = n - period + 1, i;
    double *var = malloc(sizeof(double) * n), *sd = malloc(sizeof(double) * n);
    double *o1[1] = {var}, *o2[1] = {sd};
    run1("var", x, n, opt, o1);
    run1("stddev", x, n, opt, o2);
    double worst = 0; int bad = 0, flat = 0, flat_nz = 0, neg = 0, nan = 0; double flat_max = 0;
    for (i = 0; i < m; ++i) {
        const double *w = x + i;
        double ref = exact_var(w, period);
        int j, isflat = 1;
        for (j = 1; j < period; ++j) if (w[j] != w[0]) { isflat = 0; break; }
        if (var[i] < 0) ++neg;
        if (sd[i] != sd[i]) ++nan;
        if (isflat) {
            ++flat;
            if (sd[i] != 0.0) { ++flat_nz; if (fabs(sd[i]) > flat_max) flat_max = fabs(sd[i]); }
            continue;
        }
        double rel = fabs(var[i] - ref) / ref;
        if (rel > worst) worst = rel;
        if (rel > 1e-6) ++bad;
    }
    printf("%-22s n=%-7d period=%-4d windows=%-7d var off by >1e-6: %-7d worst rel err %.3g\n", label, n, period, m, bad, worst);
    printf("%-22s negative var: %d  NaN stddev: %d  flat windows: %d (stddev != 0 in %d, max %.3g)\n", "", neg, nan, flat, flat_nz, flat_max);
    free(var); free(sd);
}

int main(void) {
    int n, i;
    double *x, *y;

    /* 1. Quiet high-priced contract: 2,000,000.00 +- a few cents per bar. */
    n = 200000;
    x = malloc(sizeof(double) * n); y = malloc(sizeof(double) * n);
    x[0] = 2000000.0;
    for (i = 1; i < n; ++i) x[i] = tick(x[i-1] + 0.03 * nrand(), 0.01);
    report_tape("high-price quiet", x, n, 20);
    for (i = 0; i < n; ++i) y[i] = x[i] - 1990000.0;
    report_tape("same tape - 1.99e6", y, n, 20);

    /* 2. Volatile session followed by a trading halt, repeated. */
    {
        int seg = 0; x[0] = 31250.0;
        for (i = 1; i < n; ++i) {
            int pos = i % 2300;
            if (pos == 0) ++seg;
            if (pos < 2000) x[i] = tick(x[i-1] * (1.0 + 0.004 * nrand()), 0.25);
            else x[i] = x[i-1];
        }
        report_tape("volatile then halted", x, n, 20);
    }

    /* 3. Timing on the quiet tape. */
    x[0] = 2000000.0;
    for (i = 1; i < n; ++i) x[i] = tick(x[i-1] + 0.03 * nrand(), 0.01);
    {
        const char *names[] = {"var", "stddev", "stderr", "bbands", "vidya"};
        double *o[3]; int k;
        for (k = 0; k < 3; ++k) o[k] = malloc(sizeof(double) * n);
        for (k = 0; k < 5; ++k) {
            double opt[3];
            int p;
            for (p = 20; p <= 200; p *= 10) {
                if (!strcmp(names[k], "bbands")) { opt[0] = p; opt[1] = 2; }
                else if (!strcmp(names[k], "vidya")) { opt[0] = p / 4; opt[1] = p; opt[2] = 0.2; }
                else opt[0] = p;
                double t0 = cpu_ms();
                run1(names[k], x, n, opt, o);
                printf("cpu %-7s period %-4d %8.2f ms\n", names[k], p, cpu_ms() - t0);
            }
        }
    }
    return 0;
}
