/* Independent QMF numerical reference.
 *
 * Definition (absolute sample time, no production code involved):
 *
 *   Analysis (per output index k, full-frame input x, N samples):
 *     y1[k] = sum_{t=0}^{63} h[t] * x[2k + t - 63]
 *     y2[k] = sum_{t=0}^{63} (-1)^(t+1) h[t] * x[2k + t - 63]
 *   where x[t] for t<0 is the stored full-band history (the last 63
 *   full-rate samples) and h[] is the 64-tap low-pass prototype.  This is
 *   decimation by 2 after convolution: output k sits at input time 2k.
 *   The high band uses the mirror filter (-1)^(t+1)*h[t].
 *
 *   Synthesis (per full-rate output index n, sub-band inputs x1/x2):
 *     y[n] = 2 * sum_{t=0}^{63} h[t] * (x1[k] + s(n)*x2[k]),
 *              k = (n-t)/2, only when (n-t) is even,
 *     with s(n) = -1 for even n and +1 for odd n.  The parity restriction
 *   is exactly zero insertion: only every other tap sees a sub-band sample.
 *   x1/x2 for k<0 come from the stored sub-band history.
 *
 * In the fixed-point build the stored history is already the halved
 * (SHR 1) full-band stream, exactly like production h0_mem, and the Q15
 * coefficient table below is used.  The Q15 table is the fixed-point table
 * from libspeex/sb_celp.c; numerically h0_q15[i] == round(h0_float[i]*65536),
 * i.e. it is Q15 of 2*h0_float.  Because of that factor the fixed synthesis
 * needs no extra "2" gain; the float build multiplies by 2 explicitly.
 * Fixed output goes through an independently defined arithmetic floor shift,
 * a +16384 biased round and a final [-32767,32767] clamp.
 */
#include "qmf_reference.h"

#ifdef FIXED_POINT

/* Source: libspeex/sb_celp.c, static const spx_word16_t h0[64] in the
 * FIXED_POINT branch.  Scale: Q15 of 2*h0_float, i.e. h0_float*65536. */
static const short h0_q15[QMF_REF_ORDER] = {
    2, -7, -7, 18, 15, -39, -25, 75,
    35, -130, -41, 212, 38, -327, -17, 483,
    -32, -689, 124, 956, -283, -1307, 543, 1780,
    -973, -2467, 1733, 3633, -3339, -6409, 9059, 30153,
    30153, 9059, -6409, -3339, 3633, 1733, -2467, -973,
    1780, 543, -1307, -283, 956, 124, -689, -32,
    483, -17, -327, 38, 212, -41, -130, 35,
    75, -25, -39, 15, 18, -7, -7, 2
};

/* Independently defined floor division by 2^shift, valid for negative
 * numerators without relying on implementation-defined shifts. */
long long qmf_ref_floor_shift(long long v, int shift)
{
    long long d = (long long)1 << shift;
    if (v >= 0)
        return v / d;
    return -(((-v) + d - 1) / d);
}

/* Explicit negative-shift wrapper: shift <= 0 means left shift. */
static long long ref_shift(long long v, int shift)
{
    if (shift >= 0)
        return qmf_ref_floor_shift(v, shift);
    return v * ((long long)1 << -shift);
}

/* Production's PSHR32(v,15) + SATURATE32(v,32767), restated independently:
 * add the 2^(shift-1) midpoint bias, floor-shift, then clamp symmetrically. */
short qmf_ref_round15(long long acc)
{
    long long r = ref_shift(acc + (long long)16384, 15);
    if (r > 32767)
        r = 32767;
    if (r < -32767)
        r = -32767;
    return (short)r;
}

#else /* floating point */

/* Source: libspeex/sb_celp.c, static const float h0[64] in the float
 * branch.  Scale: one, the prototype itself. */
static const double h0_f[QMF_REF_ORDER] = {
    3.596189e-05, -0.0001123515, -0.0001104587, 0.0002790277,
    0.0002298438, -0.0005953563, -0.0003823631, 0.00113826,
    0.0005308539, -0.001986177, -0.0006243724, 0.003235877,
    0.0005743159, -0.004989147, -0.0002584767, 0.007367171,
    -0.0004857935, -0.01050689, 0.001894714, 0.01459396,
    -0.004313674, -0.01994365, 0.00828756, 0.02716055,
    -0.01485397, -0.03764973, 0.026447, 0.05543245,
    -0.05095487, -0.09779096, 0.1382363, 0.4600981,
    0.4600981, 0.1382363, -0.09779096, -0.05095487,
    0.05543245, 0.026447, -0.03764973, -0.01485397,
    0.02716055, 0.00828756, -0.01994365, -0.004313674,
    0.01459396, 0.001894714, -0.01050689, -0.0004857935,
    0.007367171, -0.0002584767, -0.004989147, 0.0005743159,
    0.003235877, -0.0006243724, -0.001986177, 0.0005308539,
    0.00113826, -0.0003823631, -0.0005953563, 0.0002298438,
    0.0002790277, -0.0001104587, -0.0001123515, 3.596189e-05
};

#endif

/* ---------------------------------------------------------------- analysis */

#ifdef FIXED_POINT
static short ref_halve(short v)
{
    /* Production SHR16(v,1): arithmetic shift, floor for negatives. */
    return (short)(v >> 1);
}
#endif

void qmf_ref_analysis_reset(qmf_ref_analysis_state *st)
{
    const qmf_ref_word zero = 0;
    int i;
    for (i = 0; i < QMF_REF_HISTORY; i++)
#ifdef FIXED_POINT
        st->a[i] = (short)zero;
#else
        st->a[i] = zero;
#endif
}

void qmf_ref_analysis_set_mem(qmf_ref_analysis_state *st, const qmf_ref_word *mem)
{
    int i;
    for (i = 0; i < QMF_REF_HISTORY; i++)
        st->a[i] = mem[i];
}

void qmf_ref_analysis_get_mem(const qmf_ref_analysis_state *st, qmf_ref_word *mem)
{
    int i;
    for (i = 0; i < QMF_REF_HISTORY; i++)
        mem[i] = st->a[i];
}

#ifdef FIXED_POINT

static short ref_analysis_sample(const qmf_ref_analysis_state *st,
                                 const short *x, int N, int idx)
{
    if (idx >= 0)
        return ref_halve(x[idx]); /* halving happens before convolution */
    idx = -idx - 1;
    (void)N;
    return st->a[idx];
}

long long qmf_ref_analysis_bound(void)
{
    long long sum = 0;
    int t;
    for (t = 0; t < QMF_REF_ORDER; t++)
        sum += (long long)(h0_q15[t] < 0 ? -h0_q15[t] : h0_q15[t]);
    return sum; /* multiplied by the maximum |halved sample| in the tests */
}

double qmf_ref_analysis_raw(const qmf_ref_analysis_state *st,
                            const qmf_ref_word *x, int N, int k, int high)
{
    long long acc = 0;
    int t;
    for (t = 0; t < QMF_REF_ORDER; t++) {
        short v = ref_analysis_sample(st, x, N, 2 * k + t - 63);
        long long p = (long long)h0_q15[t] * v;
        if (high && (t & 1) == 0)
            p = -p;
        acc += p;
    }
    return (double)acc;
}

void qmf_ref_analysis_run(qmf_ref_analysis_state *st, const qmf_ref_word *x,
                          int N, qmf_ref_word *y1, qmf_ref_word *y2)
{
    int k, t;
    for (k = 0; k < N / 2; k++) {
        long long lo = 0, hi = 0;
        for (t = 0; t < QMF_REF_ORDER; t++) {
            short v = ref_analysis_sample(st, x, N, 2 * k + t - 63);
            long long p = (long long)h0_q15[t] * v;
            lo += p;
            if (t & 1)
                hi += p;
            else
                hi -= p;
        }
        y1[k] = qmf_ref_round15(lo);
        y2[k] = qmf_ref_round15(hi);
    }
    for (t = 0; t < QMF_REF_HISTORY; t++)
        st->a[t] = ref_halve(x[N - 1 - t]);
}

#else /* float */

static double ref_analysis_sample(const qmf_ref_analysis_state *st,
                                  const float *x, int N, int idx)
{
    (void)N;
    if (idx >= 0)
        return (double)x[idx];
    idx = -idx - 1;
    return st->a[idx];
}

long long qmf_ref_analysis_bound(void)
{
    return 0; /* no 32-bit accumulation in the float path */
}

double qmf_ref_analysis_raw(const qmf_ref_analysis_state *st,
                            const qmf_ref_word *x, int N, int k, int high)
{
    double acc = 0.0;
    int t;
    for (t = 0; t < QMF_REF_ORDER; t++) {
        double v = ref_analysis_sample(st, x, N, 2 * k + t - 63);
        double p = h0_f[t] * v;
        if (high && (t & 1) == 0)
            p = -p;
        acc += p;
    }
    return acc;
}

void qmf_ref_analysis_run(qmf_ref_analysis_state *st, const qmf_ref_word *x,
                          int N, qmf_ref_word *y1, qmf_ref_word *y2)
{
    int k, t;
    for (k = 0; k < N / 2; k++) {
        double lo = 0.0, hi = 0.0;
        for (t = 0; t < QMF_REF_ORDER; t++) {
            double v = ref_analysis_sample(st, x, N, 2 * k + t - 63);
            double p = h0_f[t] * v;
            lo += p;
            if (t & 1)
                hi += p;
            else
                hi -= p;
        }
        y1[k] = (float)lo;
        y2[k] = (float)hi;
    }
    for (t = 0; t < QMF_REF_HISTORY; t++)
        st->a[t] = (double)x[N - 1 - t];
}

#endif

/* --------------------------------------------------------------- synthesis */

void qmf_ref_synthesis_reset(qmf_ref_synthesis_state *st)
{
    int i;
    for (i = 0; i < QMF_REF_HALF_ORDER; i++) {
#ifdef FIXED_POINT
        st->l[i] = 0;
        st->u[i] = 0;
#else
        st->l[i] = 0.0;
        st->u[i] = 0.0;
#endif
    }
}

void qmf_ref_synthesis_set_mem(qmf_ref_synthesis_state *st,
                               const qmf_ref_word *mem1,
                               const qmf_ref_word *mem2)
{
    int i;
    for (i = 0; i < QMF_REF_HALF_ORDER; i++) {
        st->l[i] = mem1[2 * i + 1];
        st->u[i] = mem2[2 * i + 1];
    }
}

void qmf_ref_synthesis_get_mem(const qmf_ref_synthesis_state *st,
                               qmf_ref_word *mem1, qmf_ref_word *mem2)
{
    int i;
    for (i = 0; i < QMF_REF_HALF_ORDER; i++) {
        mem1[2 * i + 1] = st->l[i];
        mem2[2 * i + 1] = st->u[i];
    }
}

#ifdef FIXED_POINT

static short ref_synth_low(const qmf_ref_synthesis_state *st, const short *x, int N2, int k)
{
    if (k >= 0)
        return x[k];
    k = -k - 1;
    (void)N2;
    return st->l[k];
}

static short ref_synth_high(const qmf_ref_synthesis_state *st, const short *x, int N2, int k)
{
    if (k >= 0)
        return x[k];
    k = -k - 1;
    (void)N2;
    return st->u[k];
}

long long qmf_ref_synthesis_even_bound(void)
{
    long long sum = 0;
    int t;
    for (t = 0; t < QMF_REF_ORDER; t++)
        sum += (long long)(h0_q15[t] < 0 ? -h0_q15[t] : h0_q15[t]);
    return sum;
}

double qmf_ref_synthesis_raw(const qmf_ref_synthesis_state *st,
                             const qmf_ref_word *x1, const qmf_ref_word *x2,
                             int N, int n)
{
    long long acc = 0;
    int t, N2 = N / 2;
    int s = (n & 1) ? 1 : -1;
    for (t = 0; t < QMF_REF_ORDER; t++) {
        int m = n - t;
        if (m & 1)
            continue;
        m >>= 1;
        acc += (long long)h0_q15[t] *
               ((long long)ref_synth_low(st, x1, N2, m) +
                (long long)s * ref_synth_high(st, x2, N2, m));
    }
    return (double)acc;
}

void qmf_ref_synthesis_run(qmf_ref_synthesis_state *st, const qmf_ref_word *x1,
                           const qmf_ref_word *x2, int N, qmf_ref_word *y)
{
    int n, t, N2 = N / 2;
    for (n = 0; n < N; n++) {
        long long acc = 0;
        int s = (n & 1) ? 1 : -1;
        for (t = 0; t < QMF_REF_ORDER; t++) {
            int m = n - t;
            if (m & 1)
                continue;
            m >>= 1;
            acc += (long long)h0_q15[t] *
                   ((long long)ref_synth_low(st, x1, N2, m) +
                    (long long)s * ref_synth_high(st, x2, N2, m));
        }
        y[n] = qmf_ref_round15(acc); /* no explicit gain: table is Q15 of 2*h */
    }
    for (t = 0; t < QMF_REF_HALF_ORDER; t++) {
        st->l[t] = x1[N2 - 1 - t];
        st->u[t] = x2[N2 - 1 - t];
    }
}

#else /* float */

static double ref_synth_low(const qmf_ref_synthesis_state *st, const float *x, int N2, int k)
{
    (void)N2;
    if (k >= 0)
        return (double)x[k];
    k = -k - 1;
    return st->l[k];
}

static double ref_synth_high(const qmf_ref_synthesis_state *st, const float *x, int N2, int k)
{
    (void)N2;
    if (k >= 0)
        return (double)x[k];
    k = -k - 1;
    return st->u[k];
}

long long qmf_ref_synthesis_even_bound(void)
{
    return 0;
}

double qmf_ref_synthesis_raw(const qmf_ref_synthesis_state *st,
                             const qmf_ref_word *x1, const qmf_ref_word *x2,
                             int N, int n)
{
    double acc = 0.0;
    int t, N2 = N / 2;
    int s = (n & 1) ? 1 : -1;
    for (t = 0; t < QMF_REF_ORDER; t++) {
        int m = n - t;
        if (m & 1)
            continue;
        m >>= 1;
        acc += h0_f[t] *
               (ref_synth_low(st, x1, N2, m) + (double)s * ref_synth_high(st, x2, N2, m));
    }
    return acc;
}

void qmf_ref_synthesis_run(qmf_ref_synthesis_state *st, const qmf_ref_word *x1,
                           const qmf_ref_word *x2, int N, qmf_ref_word *y)
{
    int n, t, N2 = N / 2;
    for (n = 0; n < N; n++) {
        double acc = 0.0;
        int s = (n & 1) ? 1 : -1;
        for (t = 0; t < QMF_REF_ORDER; t++) {
            int m = n - t;
            if (m & 1)
                continue;
            m >>= 1;
            acc += h0_f[t] *
                   (ref_synth_low(st, x1, N2, m) + (double)s * ref_synth_high(st, x2, N2, m));
        }
        y[n] = (float)(2.0 * acc); /* explicit float-only gain */
    }
    for (t = 0; t < QMF_REF_HALF_ORDER; t++) {
        st->l[t] = (double)x1[N2 - 1 - t];
        st->u[t] = (double)x2[N2 - 1 - t];
    }
}

#endif
