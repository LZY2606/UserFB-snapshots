/*
 * qmf_reference.c - Independent direct-convolution QMF reference.
 *
 * See qmf_reference.h for the definition and coefficient provenance.
 * This file never includes libspeex/filters.h and never calls the
 * production qmf_decomp()/qmf_synth(); the only production-format data it
 * uses are the copied coefficient constants below.
 */

#include "qmf_reference.h"

#include <stdlib.h>
#include <string.h>

/* ================================================================== */
/* Coefficient tables, copied verbatim (as values) from                */
/* libspeex/sb_celp.c, `static const spx_word16_t h0[64]`, Speex 1.2.1 */
/* (see UPSTREAM.json).  Source file and scale are documented in       */
/* QMF_TESTS.md.  Do not "optimize" these: the fixed integers are the  */
/* exact Q16 format constants the production fixed-point path uses.     */
/* ================================================================== */

const int32_t qmf_ref_h0_q16[QMF_REF_ORDER] = {
      2,  -7,  -7,  18,  15, -39, -25,  75,
     35, -130, -41, 212,  38, -327, -17, 483,
    -32, -689, 124, 956, -283, -1307, 543, 1780,
   -973, -2467, 1733, 3633, -3339, -6409, 9059, 30153,
   30153, 9059, -6409, -3339, 3633, 1733, -2467, -973,
    1780, 543, -1307, -283, 956, 124, -689, -32,
     483, -17, -327,  38, 212, -41, -130, 35,
      75, -25, -39,  15,  18,  -7,  -7,   2
};

const float qmf_ref_h0_float[QMF_REF_ORDER] = {
   3.596189e-05f, -0.0001123515f,
   -0.0001104587f, 0.0002790277f,
   0.0002298438f, -0.0005953563f,
   -0.0003823631f, 0.00113826f,
   0.0005308539f, -0.001986177f,
   -0.0006243724f, 0.003235877f,
   0.0005743159f, -0.004989147f,
   -0.0002584767f, 0.007367171f,
   -0.0004857935f, -0.01050689f,
   0.001894714f, 0.01459396f,
   -0.004313674f, -0.01994365f,
   0.00828756f, 0.02716055f,
   -0.01485397f, -0.03764973f,
   0.026447f, 0.05543245f,
   -0.05095487f, -0.09779096f,
   0.1382363f, 0.4600981f,
   0.4600981f, 0.1382363f,
   -0.09779096f, -0.05095487f,
   0.05543245f, 0.026447f,
   -0.03764973f, -0.01485397f,
   0.02716055f, 0.00828756f,
   -0.01994365f, -0.004313674f,
   0.01459396f, 0.001894714f,
   -0.01050689f, -0.0004857935f,
   0.007367171f, -0.0002584767f,
   -0.004989147f, 0.0005743159f,
   0.003235877f, -0.0006243724f,
   -0.001986177f, 0.0005308539f,
   0.00113826f, -0.0003823631f,
   -0.0005953563f, 0.0002298438f,
   0.0002790277f, -0.0001104587f,
   -0.0001123515f, 3.596189e-05f
};

/* ================================================================== */
/* Independent fixed-point primitives                                  */
/* ================================================================== */

int64_t qref_asr_floor(int64_t value, int shift)
{
    int64_t divisor;
    int64_t quotient;
    int64_t remainder;
    if (shift <= 0)
        return value << (-shift);
    divisor = (int64_t)1 << shift;
    quotient = value / divisor;          /* C truncates toward zero */
    remainder = value % divisor;
    if (remainder != 0 && value < 0)
        --quotient;                      /* floor, matching arithmetic >> */
    return quotient;
}

int32_t qref_half_input(int32_t x)
{
    return (int32_t)qref_asr_floor((int64_t)x, 1);
}

int64_t qref_round_shift15(int64_t raw_sum)
{
    /* PSHR32(v,15) == (v + (1<<15 >> 1)) >> 15 == (v + 16384) >> 15. */
    return qref_asr_floor(raw_sum + ((int64_t)1 << (15 - 1)), 15);
}

int16_t qref_saturate_qmf16(int64_t value)
{
    /* SATURATE(x,32767): upper bound +32767, lower bound -(32767). */
    if (value > 32767)
        return (int16_t)32767;
    if (value < -32767)
        return (int16_t)(-32767);
    return (int16_t)value;
}

int16_t qref_saturate_int16(int64_t value)
{
    if (value > 32767)
        return (int16_t)32767;
    if (value < -32768)
        return (int16_t)(-32768);
    return (int16_t)value;
}

double qref_float_tolerance(double ref_max_abs)
{
    if (ref_max_abs < 0.0)
        ref_max_abs = -ref_max_abs;
    return 2.0e-5 * (1.0 + ref_max_abs);
}

/* ================================================================== */
/* Small absolute-time sample history                                  */
/* ================================================================== */

typedef struct {
    qref_sample_t *s;
    size_t count;
    size_t cap;
} qref_hist;

static int qref_hist_append(qref_hist *h, const qref_sample_t *x, int n)
{
    if (n < 0)
        return -1;
    if (h->count + (size_t)n > h->cap) {
        size_t new_cap = h->cap ? h->cap : 4096;
        qref_sample_t *p;
        while (new_cap < h->count + (size_t)n)
            new_cap *= 2;
        p = (qref_sample_t *)realloc(h->s, new_cap * sizeof(qref_sample_t));
        if (!p)
            return -1;
        h->s = p;
        h->cap = new_cap;
    }
    memcpy(h->s + h->count, x, (size_t)n * sizeof(qref_sample_t));
    h->count += (size_t)n;
    return 0;
}

static qref_sample_t qref_hist_at(const qref_hist *h, long long abs_time)
{
    if (abs_time < 0 || (size_t)abs_time >= h->count)
        return (qref_sample_t)0;
    return h->s[(size_t)abs_time];
}

/* Zero-inserted half-rate stream: band sample K lives at full-rate time 2K,
 * odd full-rate positions are explicit zeros. */
static qref_sample_t qref_inserted_at(const qref_hist *bands, long long full_time)
{
    long long band_index;
    if (full_time < 0)
        return (qref_sample_t)0;
    if (full_time & 1LL)
        return (qref_sample_t)0;
    band_index = full_time / 2;
    return qref_hist_at(bands, band_index);
}

/* ================================================================== */
/* Analysis reference                                                  */
/* ================================================================== */

struct qref_analysis {
    qref_hist in;
    size_t last_start;   /* absolute time of the most recent block */
    int last_n;          /* length of the most recent block */
};

qref_analysis *qref_analysis_create(void)
{
    qref_analysis *a = (qref_analysis *)calloc(1, sizeof(*a));
    return a;
}

void qref_analysis_destroy(qref_analysis *a)
{
    if (!a)
        return;
    free(a->in.s);
    free(a);
}

void qref_analysis_reset(qref_analysis *a)
{
    if (!a)
        return;
    free(a->in.s);
    memset(a, 0, sizeof(*a));
}

void qref_analysis_process(qref_analysis *a,
                           const qref_sample_t *x, int n,
                           qref_sample_t *y_lo, qref_sample_t *y_hi)
{
    int k, m;
    size_t start;
    if (!a || !x || !y_lo || !y_hi || n <= 0 || (n & 3) != 0)
        return;
    start = a->in.count;
    if (qref_hist_append(&a->in, x, n) != 0)
        return;
    a->last_start = start;
    a->last_n = n;

    for (k = 0; k < n / 2; ++k) {
        long long dec_time = (long long)start + 2LL * k;
#ifdef FIXED_POINT
        int64_t raw_lo = 0;
        int64_t raw_hi = 0;
        for (m = 0; m < QMF_REF_ORDER; ++m) {
            long long t = dec_time - m;
            int32_t sample = (int32_t)qref_hist_at(&a->in, t);
            int32_t q = qref_half_input(sample);
            int32_t c = qmf_ref_h0_q16[m];
            /* Low-pass:   hL[m] = h0[m]                  (Q16 convolution) */
            raw_lo += (int64_t)c * (int64_t)q;
            /* Mirror HP:  hH[m] = (-1)^m * h0[m] */
            if (m & 1)
                raw_hi -= (int64_t)c * (int64_t)q;
            else
                raw_hi += (int64_t)c * (int64_t)q;
        }
        y_lo[k] = (qref_sample_t)qref_saturate_qmf16(qref_round_shift15(raw_lo));
        y_hi[k] = (qref_sample_t)qref_saturate_qmf16(qref_round_shift15(raw_hi));
#else
        double acc_lo = 0.0;
        double acc_hi = 0.0;
        for (m = 0; m < QMF_REF_ORDER; ++m) {
            long long t = dec_time - m;
            double sample = (double)qref_hist_at(&a->in, t);
            double c = (double)qmf_ref_h0_float[m];
            acc_lo += c * sample;
            if (m & 1)
                acc_hi -= c * sample;
            else
                acc_hi += c * sample;
        }
        y_lo[k] = (qref_sample_t)acc_lo;
        y_hi[k] = (qref_sample_t)acc_hi;
#endif
    }
}

size_t qref_analysis_count(const qref_analysis *a)
{
    return a ? a->in.count : 0;
}

void qref_analysis_mem(const qref_analysis *a, qref_sample_t mem[QMF_REF_ORDER])
{
    int i;
    for (i = 0; i < QMF_REF_ORDER; ++i)
        mem[i] = (qref_sample_t)0;
    if (!a || a->last_n <= 0)
        return;
    /* Production: mem[i] = SHR16(xx[N-i-1],1), i = 0..M-2. */
    for (i = 0; i < QMF_REF_ORDER - 1; ++i) {
        long long t = (long long)a->last_start + a->last_n - 1 - i;
        qref_sample_t v = qref_hist_at(&a->in, t);
#ifdef FIXED_POINT
        mem[i] = (qref_sample_t)qref_half_input((int32_t)v);
#else
        mem[i] = v; /* SHR16 is identity in the float arch macros */
#endif
    }
}

/* ================================================================== */
/* Synthesis reference                                                 */
/* ================================================================== */

struct qref_synthesis {
    qref_hist low;
    qref_hist high;
    size_t last_band_start;
    int last_nb;
};

qref_synthesis *qref_synthesis_create(void)
{
    return (qref_synthesis *)calloc(1, sizeof(qref_synthesis));
}

void qref_synthesis_destroy(qref_synthesis *s)
{
    if (!s)
        return;
    free(s->low.s);
    free(s->high.s);
    free(s);
}

void qref_synthesis_reset(qref_synthesis *s)
{
    if (!s)
        return;
    free(s->low.s);
    free(s->high.s);
    memset(s, 0, sizeof(*s));
}

void qref_synthesis_process(qref_synthesis *s,
                            const qref_sample_t *x1,
                            const qref_sample_t *x2, int n,
                            qref_sample_t *y)
{
    int j, m;
    int nb;
    size_t band_start;
    if (!s || !x1 || !x2 || !y || n <= 0 || (n & 3) != 0)
        return;
    nb = n / 2;
    band_start = s->low.count;
    if (qref_hist_append(&s->low, x1, nb) != 0)
        return;
    if (qref_hist_append(&s->high, x2, nb) != 0)
        return;
    s->last_band_start = band_start;
    s->last_nb = nb;

    for (j = 0; j < n; ++j) {
        long long out_time = 2LL * (long long)band_start + j;
#ifdef FIXED_POINT
        int64_t raw = 0;
        for (m = 0; m < QMF_REF_ORDER; ++m) {
            long long t = out_time - m;
            int32_t u1 = (int32_t)qref_inserted_at(&s->low, t);
            int32_t u2 = (int32_t)qref_inserted_at(&s->high, t);
            int32_t c = qmf_ref_h0_q16[m];
            /* Low synthesis path: Q16 h0 convolution of inserted low band. */
            raw += (int64_t)c * (int64_t)u1;
            /* High synthesis mirror: G_H scale convention gives
             * coefficient (-1)^(m+1) * h0_q16 under the same >>15. */
            if (m & 1)
                raw += (int64_t)c * (int64_t)u2;   /* (-1)^(even) = +1 */
            else
                raw -= (int64_t)c * (int64_t)u2;   /* (-1)^(odd)  = -1 */
        }
        y[j] = (qref_sample_t)qref_saturate_qmf16(qref_round_shift15(raw));
#else
        double acc = 0.0;
        for (m = 0; m < QMF_REF_ORDER; ++m) {
            long long t = out_time - m;
            double u1 = (double)qref_inserted_at(&s->low, t);
            double u2 = (double)qref_inserted_at(&s->high, t);
            /* Float definition includes the explicit 2.0 output gain. */
            double g_low = 2.0 * (double)qmf_ref_h0_float[m];
            double g_high = (m & 1) ? g_low : -g_low;
            acc += g_low * u1 + g_high * u2;
        }
        y[j] = (qref_sample_t)acc;
#endif
    }
}

size_t qref_synthesis_band_count(const qref_synthesis *s)
{
    return s ? s->low.count : 0;
}

void qref_synthesis_mem(const qref_synthesis *s,
                        qref_sample_t mem1[QMF_REF_ORDER],
                        qref_sample_t mem2[QMF_REF_ORDER])
{
    int i;
    for (i = 0; i < QMF_REF_ORDER; ++i) {
        mem1[i] = (qref_sample_t)0;
        mem2[i] = (qref_sample_t)0;
    }
    if (!s || s->last_nb < QMF_REF_HALF)
        return;
    /* Production stores the last M2 reversed current-band samples in the
     * odd slots: mem[2*i+1] = x[nb-1-i], i = 0..31. */
    for (i = 0; i < QMF_REF_HALF; ++i) {
        long long k = (long long)s->last_band_start + s->last_nb - 1 - i;
        mem1[2 * i + 1] = qref_hist_at(&s->low, k);
        mem2[2 * i + 1] = qref_hist_at(&s->high, k);
    }
}

/* ================================================================== */
/* Read-only observation store                                         */
/* ================================================================== */

static qmf_obs_record *qmf_obs_store;
static size_t qmf_obs_count_used;
static size_t qmf_obs_cap;
static qmf_obs_record *qmf_obs_pending;

static qref_sample_t *qmf_obs_copy_words(const void *src, int count)
{
    qref_sample_t *dst;
    int i;
    if (count <= 0)
        return NULL;
    dst = (qref_sample_t *)malloc((size_t)count * sizeof(qref_sample_t));
    if (!dst)
        return NULL;
#ifdef FIXED_POINT
    {
        const int16_t *words = (const int16_t *)src;
        for (i = 0; i < count; ++i)
            dst[i] = (qref_sample_t)words[i];
    }
#else
    {
        const float *words = (const float *)src;
        for (i = 0; i < count; ++i)
            dst[i] = (qref_sample_t)words[i];
    }
#endif
    return dst;
}

void qmf_obs_reset(void)
{
    size_t i;
    for (i = 0; i < qmf_obs_count_used; ++i) {
        free((void *)qmf_obs_store[i].x1);
        free((void *)qmf_obs_store[i].x2);
        free((void *)qmf_obs_store[i].y);
    }
    free(qmf_obs_store);
    qmf_obs_store = NULL;
    qmf_obs_count_used = 0;
    qmf_obs_cap = 0;
    qmf_obs_pending = NULL;
}

size_t qmf_obs_count(void)
{
    return qmf_obs_count_used;
}

const qmf_obs_record *qmf_obs_get(size_t index)
{
    if (index >= qmf_obs_count_used)
        return NULL;
    return &qmf_obs_store[index];
}

void qmf_observe_synth_begin(const void *inst, int layer, int site,
                             int n, int m,
                             const void *x1, const void *x2)
{
    qmf_obs_record *r;
    if (qmf_obs_count_used == qmf_obs_cap) {
        size_t new_cap = qmf_obs_cap ? qmf_obs_cap * 2 : 64;
        qmf_obs_record *p = (qmf_obs_record *)realloc(
            qmf_obs_store, new_cap * sizeof(qmf_obs_record));
        if (!p)
            return;
        qmf_obs_store = p;
        qmf_obs_cap = new_cap;
    }
    r = &qmf_obs_store[qmf_obs_count_used];
    memset(r, 0, sizeof(*r));
    r->inst = inst;
    r->layer = layer;
    r->site = site;
    r->n = n;
    r->m = m;
    r->n2 = n / 2;
    r->seq = (int)qmf_obs_count_used;
    r->x1 = qmf_obs_copy_words(x1, n / 2);
    r->x2 = qmf_obs_copy_words(x2, n / 2);
    r->y = NULL;
    qmf_obs_pending = r;
}

void qmf_observe_synth_end(const void *inst, int layer, int site,
                           int n, int m, const void *y)
{
    qmf_obs_record *r = qmf_obs_pending;
    (void)inst; (void)layer; (void)site; (void)n; (void)m;
    if (!r)
        return;
    r->y = qmf_obs_copy_words(y, r->n);
    qmf_obs_pending = NULL;
    ++qmf_obs_count_used;
}
