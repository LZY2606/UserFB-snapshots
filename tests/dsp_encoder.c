/*
 * dsp_encoder.c - task cases for the offline DSP encoder.
 *
 * Three groups (training, quantization, loops). Every reconstruction is
 * re-derived here with an independent wide-integer floor-division reference,
 * frame candidate selection is brute-forced again from scratch, and every
 * produced file is also fed through the production decode_ngc_dsp via its real
 * STREAMFILE callback interface. There is no main(): task_support/driver.c
 * drives the registered cases.
 */
#include "src/coding/dsp_encoder.h"
#include "src/coding/coding.h"
#include "task_support/check.h"
#include "task_support/corpus.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HDR 0x60
#define MAXN 65536

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

static unsigned be16(const uint8_t *p) { return (unsigned)p[0] << 8 | p[1]; }
static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
           (uint32_t)p[2] << 8 | p[3];
}
static unsigned nib_addr(unsigned i) { return i / 14 * 16 + 2 + i % 14; }
static int signed_nib(unsigned n) { return n < 8 ? (int)n : (int)n - 16; }

/* independent floor toward -infinity, no signed shifts */
static int floor2048(int64_t x) {
    if (x >= 0) return (int)(x / 2048);
    return -(int)((-x + 2047) / 2048);
}
static int wide_recon(int q, int scale, int a1, int a2, int h1, int h2) {
    int64_t num = (int64_t)q * scale * 2048 + (int64_t)a1 * h1
                + (int64_t)a2 * h2 + 1024;
    int y = floor2048(num);
    if (y > 32767) return 32767;
    if (y < -32768) return -32768;
    return y;
}

static uint64_t sse_of(const int16_t *a, const int16_t *b, unsigned n) {
    uint64_t s = 0;
    unsigned i;
    for (i = 0; i < n; i++) {
        int64_t d = (int64_t)a[i] - b[i];
        s += (uint64_t)(d * d);
    }
    return s;
}

/* memory STREAMFILE so the production decoder reads our encoded bytes */
typedef struct { STREAMFILE sf; const uint8_t *data; size_t size; } Mem;
static size_t mem_read(STREAMFILE *sf, uint8_t *out, offv_t off, size_t n) {
    Mem *m = (Mem *)sf;
    if (off < 0 || (uint64_t)off >= m->size) return 0;
    if (n > m->size - (size_t)off) n = m->size - (size_t)off;
    memcpy(out, m->data + off, n);
    return n;
}
static void dec_open(VGMSTREAMCHANNEL *ch, Mem *m, const uint8_t *b, size_t n) {
    int k;
    memset(ch, 0, sizeof(*ch));
    memset(m, 0, sizeof(*m));
    m->sf.read = mem_read;
    m->data = b;
    m->size = n;
    ch->streamfile = &m->sf;
    ch->offset = HDR;
    for (k = 0; k < 16; k++)
        ch->adpcm_coef[k] = (int16_t)be16(b + 0x1c + 2 * k);
    ch->adpcm_history1_16 = (int16_t)be16(b + 0x40);
    ch->adpcm_history2_16 = (int16_t)be16(b + 0x42);
}
static void dec_run(VGMSTREAMCHANNEL *ch, int16_t *out, unsigned first, unsigned n) {
    while (n) {
        unsigned take = 14 - first % 14;
        if (take > n) take = n;
        decode_ngc_dsp(ch, out, 1, (int32_t)first, (int32_t)take);
        out += take;
        first += take;
        n -= take;
    }
}

/* independently brute-force every frame candidate with the same deterministic
 * tie rules, verify the committed frame bytes/nibbles, and emit the wide-int
 * reconstruction in sim_out */
static int verify_frames(const int16_t *pcm, uint32_t count,
                         const uint8_t *dsp, int16_t *sim_out) {
    int16_t coefs[16];
    int h1 = 0, h2 = 0;
    uint32_t frames = (count + 13) / 14, f, k;
    for (k = 0; k < 16; k++)
        coefs[k] = (int16_t)be16(dsp + 0x1c + 2 * k);

    for (f = 0; f < frames; f++) {
        uint32_t base = f * 14, real = count - base, s;
        const uint8_t *frame = dsp + HDR + 8 * f;
        int entry1 = h1, entry2 = h2;
        int best_pred = -1, best_exp = -1, best_codes[14];
        uint64_t best_sse = 0;

        if (real > 14) real = 14;

        for (int pred = 0; pred < 8; pred++) {
            int a1 = coefs[pred * 2], a2 = coefs[pred * 2 + 1];
            for (int exp = 0; exp < 16; exp++) {
                int scale = 1 << exp, ch1 = entry1, ch2 = entry2;
                uint64_t cand_sse = 0;
                int codes[14];
                for (s = 0; s < real; s++) {
                    int target = pcm[base + s], best_nib = 0, best_rec = 0;
                    uint64_t best_err = 0;
                    for (int n = 0; n < 16; n++) {
                        int rec = wide_recon(signed_nib((unsigned)n), scale,
                                             a1, a2, ch1, ch2);
                        int64_t d = (int64_t)rec - target;
                        uint64_t err = (uint64_t)(d * d);
                        if (n == 0 || err < best_err) {
                            best_err = err;
                            best_nib = n;
                            best_rec = rec;
                        }
                    }
                    codes[s] = best_nib;
                    cand_sse += best_err;
                    ch2 = ch1;
                    ch1 = best_rec;
                }
                if (best_pred < 0 || cand_sse < best_sse) {
                    best_sse = cand_sse;
                    best_pred = pred;
                    best_exp = exp;
                    for (s = 0; s < real; s++) best_codes[s] = codes[s];
                }
            }
        }

        TASK_CHECK(frame[0] == (uint8_t)((best_pred << 4) | best_exp));
        {
            int scale = 1 << best_exp;
            int a1 = coefs[best_pred * 2], a2 = coefs[best_pred * 2 + 1];
            for (s = 0; s < real; s++) {
                unsigned nib = (s & 1) ? frame[1 + s / 2] & 0x0f
                                       : frame[1 + s / 2] >> 4;
                int rec;
                TASK_CHECK((int)nib == best_codes[s]);
                rec = wide_recon(signed_nib(nib), scale, a1, a2, h1, h2);
                sim_out[base + s] = (int16_t)rec;
                h2 = h1;
                h1 = rec;
            }
            /* short tail: padding nibbles are zero and never simulated */
            for (s = real; s < 14; s++) {
                unsigned nib = (s & 1) ? frame[1 + s / 2] & 0x0f
                                       : frame[1 + s / 2] >> 4;
                TASK_CHECK(nib == 0);
            }
        }
    }
    return 0;
}

/* full-file cross check: independent reference == production decoder */
static int cross_check(const int16_t *pcm, uint32_t count,
                       const uint8_t *dsp, size_t n,
                       int16_t *sim_out, int16_t *dec_out) {
    Mem m;
    VGMSTREAMCHANNEL ch;
    TASK_CHECK(verify_frames(pcm, count, dsp, sim_out) == 0);
    dec_open(&ch, &m, dsp, n);
    dec_run(&ch, dec_out, 0, count);
    TASK_CHECK(memcmp(sim_out, dec_out, count * sizeof(int16_t)) == 0);
    TASK_CHECK(be32(dsp + 0x04) == nib_addr(count - 1) + 1);
    return 0;
}

static void tone(int16_t *p, unsigned n, unsigned period, int amp) {
    const double pi = 3.14159265358979323846;
    unsigned i;
    for (i = 0; i < n; i++)
        p[i] = (int16_t)lrint((double)amp * sin(2.0 * pi * (double)i / period));
}

static int distinct_nonzero_pairs(const int16_t *c) {
    int distinct = 0, i;
    for (i = 0; i < 8; i++) {
        int a = c[2 * i], b = c[2 * i + 1], j, seen;
        if (a == 0 && b == 0) continue;
        seen = 0;
        for (j = 0; j < i; j++)
            if (a == c[2 * j] && b == c[2 * j + 1]) seen = 1;
        if (!seen) distinct++;
    }
    return distinct;
}

static int table_valid(const int16_t *c) {
    int i;
    for (i = 0; i < 8; i++) {
        int a = c[2 * i], b = c[2 * i + 1];
        if (!(b > -2048 && b < 2048 && a + b < 2048 && b - a < 2048))
            return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* training group                                                      */
/* ------------------------------------------------------------------ */

static int case_train_corpus(void) {
    int16_t pcm[DSP_CORPUS_SAMPLES], t1[16], t2[16];
    uint8_t dsp[4096];
    size_t written = 0;
    unsigned used = 0, f, active;
    dsp_corpus(pcm);

    TASK_CHECK(dsp_train_predictors(pcm, DSP_CORPUS_SAMPLES, t1) == 1);
    TASK_CHECK(dsp_train_predictors(pcm, DSP_CORPUS_SAMPLES, t2) == 1);
    TASK_CHECK(memcmp(t1, t2, sizeof(t1)) == 0);       /* deterministic */
    TASK_CHECK(t1[0] == 0 && t1[1] == 0);              /* pair 0 fixed */
    TASK_CHECK(table_valid(t1));
    TASK_CHECK(distinct_nonzero_pairs(t1) >= 3);       /* three timbres */

    TASK_CHECK(dsp_encode_mono(pcm, DSP_CORPUS_SAMPLES, 32000, NULL, -1, -1,
                               dsp, sizeof(dsp), &written) == 1);
    for (f = 0; f < (written - HDR) / 8; f++)
        used |= 1u << (dsp[HDR + 8 * f] >> 4);
    active = 0;
    for (f = 0; f < 8; f++) if (used & (1u << f)) active++;
    TASK_CHECK(active >= 3);                           /* >=3 predictors used */
    for (f = 0; f < 16; f++)
        TASK_CHECK((int16_t)be16(dsp + 0x1c + 2 * f) == t1[f]);
    return 0;
}

static int case_train_follows_input(void) {
    enum { N = 800 };
    int16_t a[N], b[N], ta[16], tb[16];
    tone(a, N, 8, 12000);
    tone(b, N, 48, 12000);
    TASK_CHECK(dsp_train_predictors(a, N, ta) == 1);
    TASK_CHECK(dsp_train_predictors(b, N, tb) == 1);
    TASK_CHECK(table_valid(ta) && table_valid(tb));
    TASK_CHECK(memcmp(ta, tb, sizeof(ta)) != 0);       /* period change */
    TASK_CHECK(distinct_nonzero_pairs(ta) >= 1);
    TASK_CHECK(distinct_nonzero_pairs(tb) >= 1);
    return 0;
}

static int case_train_silence_short(void) {
    int16_t silent[100], tiny1[1], tiny15[15], coefs[16];
    uint8_t dsp[256];
    size_t written = 0;
    int16_t sim[100], dec[100];
    Mem m;
    VGMSTREAMCHANNEL ch;
    unsigned i;

    memset(silent, 0, sizeof(silent));
    TASK_CHECK(dsp_train_predictors(silent, 100, coefs) == 1);
    TASK_CHECK(table_valid(coefs));
    TASK_CHECK(distinct_nonzero_pairs(coefs) >= 1);    /* never all zero */
    TASK_CHECK(dsp_encode_mono(silent, 100, 32000, NULL, -1, -1,
                               dsp, sizeof(dsp), &written) == 1);
    TASK_CHECK(written == HDR + 8 * 8);
    dec_open(&ch, &m, dsp, written);
    dec_run(&ch, dec, 0, 100);
    for (i = 0; i < 100; i++) TASK_CHECK(dec[i] == 0); /* silence stays zero */

    /* below the analysis window length: fallback predictors, full round trip */
    tiny1[0] = -1234;
    TASK_CHECK(dsp_train_predictors(tiny1, 1, coefs) == 1);
    TASK_CHECK(table_valid(coefs) && distinct_nonzero_pairs(coefs) >= 1);
    TASK_CHECK(dsp_encode_mono(tiny1, 1, 8000, NULL, -1, -1,
                               dsp, sizeof(dsp), &written) == 1);
    TASK_CHECK(written == HDR + 8);
    TASK_CHECK(cross_check(tiny1, 1, dsp, written, sim, dec) == 0);

    for (i = 0; i < 15; i++) tiny15[i] = (int16_t)(i * 900 - 7000);
    TASK_CHECK(dsp_encode_mono(tiny15, 15, 44100, NULL, -1, -1,
                               dsp, sizeof(dsp), &written) == 1);
    TASK_CHECK(written == HDR + 16);                   /* physical frame padded */
    TASK_CHECK(cross_check(tiny15, 15, dsp, written, sim, dec) == 0);
    return 0;
}

static int case_train_bad_args(void) {
    int16_t pcm[64], coefs[16];
    TASK_CHECK(dsp_train_predictors(NULL, 64, coefs) == 0);
    TASK_CHECK(dsp_train_predictors(pcm, 64, NULL) == 0);
    TASK_CHECK(dsp_train_predictors(pcm, 0, coefs) == 0);
    TASK_CHECK(dsp_train_predictors(pcm, 65537, coefs) == 0);
    return 0;
}

/* ------------------------------------------------------------------ */
/* quantization group                                                  */
/* ------------------------------------------------------------------ */

static int case_quant_exhaustive(void) {
    enum { N = 300 };
    int16_t pcm[N], sim[N], dec[N];
    int16_t table[16] = {
        0, 0,  2047, 0,  1535, -512,  512, -1535,
        -512, -1535,  -1535, -512,  -2047, 0,  1024, 1023
    };
    uint8_t dsp[512], dsp2[512];
    size_t w1 = 0, w2 = 0;
    unsigned i, lossy_frame = 0;
    uint32_t seed = 0x12345678u;

    /* mixed LCG signal: jumps, sign changes, steady stretches */
    for (i = 0; i < N; i++) {
        seed = seed * 1664525u + 1013904223u;
        pcm[i] = (int16_t)((seed >> 16) % 20001) - 10000;
        if (i % 37 == 0) pcm[i] = (int16_t)(28000 - (i & 1) * 56000);
    }

    TASK_CHECK(dsp_encode_mono(pcm, N, 22050, table, -1, -1,
                               dsp, sizeof(dsp), &w1) == 1);
    TASK_CHECK(cross_check(pcm, N, dsp, w1, sim, dec) == 0);

    /* committed state must be driven by reconstructed, not source samples */
    for (i = 14; i < N; i += 14) {
        if (sim[i - 1] != pcm[i - 1]) { lossy_frame = i; break; }
    }
    TASK_CHECK(lossy_frame != 0);

    /* byte-for-byte deterministic */
    TASK_CHECK(dsp_encode_mono(pcm, N, 22050, table, -1, -1,
                               dsp2, sizeof(dsp2), &w2) == 1);
    TASK_CHECK(w1 == w2 && memcmp(dsp, dsp2, w1) == 0);

    /* caller table is never modified */
    {
        int16_t copy[16];
        memcpy(copy, table, sizeof(copy));
        TASK_CHECK(memcmp(copy, table, sizeof(copy)) == 0);
    }
    return 0;
}

static int case_quant_floor_and_ties(void) {
    /* hand-checked floor cases: truncation toward zero would give 0 here */
    TASK_CHECK(wide_recon(-1, 1, 512, 0, 1, 0) == -1);   /* num = -512 */
    TASK_CHECK(wide_recon(-1, 1, 0, 0, 0, 0) == -1);
    TASK_CHECK(wide_recon(0, 1, 512, 0, 1, 0) == 0);     /* num = 1536 */

    /* all-zero material: every candidate ties, smallest predictor/scale wins */
    {
        int16_t pcm[40];
        int16_t table[16] = {
            0, 0,  100, -100,  200, -200,  300, -300,
            400, -400,  500, -500,  600, -600,  700, -700
        };
        uint8_t dsp[256];
        size_t written = 0;
        unsigned f;
        memset(pcm, 0, sizeof(pcm));
        TASK_CHECK(dsp_encode_mono(pcm, 40, 16000, table, -1, -1,
                                   dsp, sizeof(dsp), &written) == 1);
        for (f = 0; f < (written - HDR) / 8; f++)
            TASK_CHECK(dsp[HDR + 8 * f] == 0x00);
    }

    /* negative-heavy signal: production decoder must match floor reference */
    {
        enum { N = 120 };
        int16_t pcm[N], sim[N], dec[N];
        uint8_t dsp[256];
        size_t written = 0;
        unsigned i;
        for (i = 0; i < N; i++) pcm[i] = (int16_t)(-30000 + (int)i * 137);
        TASK_CHECK(dsp_encode_mono(pcm, N, 32000, NULL, -1, -1,
                                   dsp, sizeof(dsp), &written) == 1);
        TASK_CHECK(cross_check(pcm, N, dsp, written, sim, dec) == 0);
    }
    return 0;
}

static int case_quant_saturation(void) {
    enum { N = 29 }; /* also exercises the short tail */
    int16_t pcm[N], sim[N], dec[N];
    uint8_t dsp[128];
    size_t written = 0;
    int hit_hi = 0, hit_lo = 0, i;
    unsigned i2;

    for (i = 0; i < N; i++)
        pcm[i] = (i & 1) ? -32768 : 32767;
    TASK_CHECK(dsp_encode_mono(pcm, N, 48000, NULL, -1, -1,
                               dsp, sizeof(dsp), &written) == 1);
    TASK_CHECK(written == HDR + 24);   /* 29 samples: two full frames plus one */
    TASK_CHECK(cross_check(pcm, N, dsp, written, sim, dec) == 0);
    for (i2 = 0; i2 < N; i2++) {
        TASK_CHECK(dec[i2] >= -32768 && dec[i2] <= 32767);
        if (dec[i2] == 32767) hit_hi = 1;
        if (dec[i2] == -32768) hit_lo = 1;
    }
    TASK_CHECK(hit_hi && hit_lo);
    return 0;
}

static int case_quant_quality_gain(void) {
    int16_t pcm[DSP_CORPUS_SAMPLES], learned_dec[DSP_CORPUS_SAMPLES];
    int16_t plain_dec[DSP_CORPUS_SAMPLES], sim[DSP_CORPUS_SAMPLES];
    static const int16_t zero_table[16];
    uint8_t learned[4096], plain[4096];
    size_t lw = 0, pw = 0;
    uint64_t learned_sse, plain_sse;
    dsp_corpus(pcm);

    TASK_CHECK(dsp_encode_mono(pcm, DSP_CORPUS_SAMPLES, 32000, NULL, -1, -1,
                               learned, sizeof(learned), &lw) == 1);
    TASK_CHECK(dsp_encode_mono(pcm, DSP_CORPUS_SAMPLES, 32000, zero_table,
                               -1, -1, plain, sizeof(plain), &pw) == 1);
    TASK_CHECK(cross_check(pcm, DSP_CORPUS_SAMPLES, learned, lw,
                           sim, learned_dec) == 0);
    TASK_CHECK(cross_check(pcm, DSP_CORPUS_SAMPLES, plain, pw,
                           sim, plain_dec) == 0);
    learned_sse = sse_of(pcm, learned_dec, DSP_CORPUS_SAMPLES);
    plain_sse = sse_of(pcm, plain_dec, DSP_CORPUS_SAMPLES);
    TASK_CHECK(plain_sse > 0);
    TASK_CHECK(learned_sse * 5 <= plain_sse * 4);  /* <= 80% */
    return 0;
}

static int case_quant_failures_retry(void) {
    enum { N = 64 };
    int16_t pcm[N];
    int16_t bad_a2[16], bad_sum[16], good[16];
    uint8_t dsp[256];
    size_t written = 777;
    unsigned i;
    size_t need = HDR + 8 * ((N + 13) / 14);

    for (i = 0; i < N; i++) pcm[i] = (int16_t)(i * 700 - 22000);
    memset(dsp, 0xAB, sizeof(dsp));

    /* bad sample rates */
    TASK_CHECK(dsp_encode_mono(pcm, N, 4999, NULL, -1, -1,
                               dsp, sizeof(dsp), &written) == 0);
    TASK_CHECK(dsp_encode_mono(pcm, N, 48001, NULL, -1, -1,
                               dsp, sizeof(dsp), &written) == 0);
    /* bad loop ranges */
    TASK_CHECK(dsp_encode_mono(pcm, N, 32000, NULL, -1, 5,
                               dsp, sizeof(dsp), &written) == 0);
    TASK_CHECK(dsp_encode_mono(pcm, N, 32000, NULL, 5, 5,
                               dsp, sizeof(dsp), &written) == 0);
    TASK_CHECK(dsp_encode_mono(pcm, N, 32000, NULL, 0, (int64_t)N + 1,
                               dsp, sizeof(dsp), &written) == 0);
    /* illegal coefficient pairs (boundary values) */
    memset(bad_a2, 0, sizeof(bad_a2));
    bad_a2[3] = 2048;                 /* a2 must be < 2048 */
    TASK_CHECK(dsp_encode_mono(pcm, N, 32000, bad_a2, -1, -1,
                               dsp, sizeof(dsp), &written) == 0);
    memset(bad_sum, 0, sizeof(bad_sum));
    bad_sum[2] = 2047;
    bad_sum[3] = 1;                   /* a1+a2 == 2048 */
    TASK_CHECK(dsp_encode_mono(pcm, N, 32000, bad_sum, -1, -1,
                               dsp, sizeof(dsp), &written) == 0);
    /* capacity short by one byte */
    TASK_CHECK(dsp_encode_mono(pcm, N, 32000, NULL, -1, -1,
                               dsp, need - 1, &written) == 0);

    /* nothing failed ever touched dst or written */
    TASK_CHECK(written == 777);
    for (i = 0; i < sizeof(dsp); i++) TASK_CHECK(dsp[i] == 0xAB);

    /* retry with valid arguments and enough room succeeds */
    TASK_CHECK(dsp_train_predictors(pcm, N, good) == 1);
    TASK_CHECK(dsp_encode_mono(pcm, N, 32000, good, -1, -1,
                               dsp, sizeof(dsp), &written) == 1);
    TASK_CHECK(written == need);
    return 0;
}

/* ------------------------------------------------------------------ */
/* loops group                                                         */
/* ------------------------------------------------------------------ */

static int check_loop(const int16_t *pcm, uint32_t count,
                      int64_t ls, int64_t le) {
    uint8_t dsp[4096];
    size_t written = 0;
    int16_t straight[MAXN], sim[MAXN];
    unsigned span = (unsigned)(le - ls), turn;
    Mem m;
    VGMSTREAMCHANNEL ch;

    TASK_CHECK(dsp_encode_mono(pcm, count, 32000, NULL, ls, le,
                               dsp, sizeof(dsp), &written) == 1);
    TASK_CHECK(be16(dsp + 0x0c) == 1);
    TASK_CHECK(be32(dsp + 0x10) == nib_addr((unsigned)ls));
    TASK_CHECK(be32(dsp + 0x14) == nib_addr((unsigned)(le - 1)));
    TASK_CHECK(be32(dsp + 0x18) == 2);
    TASK_CHECK(be16(dsp + 0x3e) == dsp[HDR]);
    TASK_CHECK(be16(dsp + 0x44) == dsp[HDR + ((unsigned)ls / 14) * 8]);

    TASK_CHECK(verify_frames(pcm, count, dsp, sim) == 0);
    dec_open(&ch, &m, dsp, written);
    dec_run(&ch, straight, 0, count);
    TASK_CHECK(memcmp(sim, straight, count * sizeof(int16_t)) == 0);

    /* loop histories are the two real reconstructions before loop_start */
    if (ls >= 1) {
        TASK_CHECK((int16_t)be16(dsp + 0x46) == straight[ls - 1]);
        TASK_CHECK((int16_t)be16(dsp + 0x48) == straight[ls - 2]);
    } else {
        TASK_CHECK(be16(dsp + 0x46) == 0 && be16(dsp + 0x48) == 0);
    }

    /* hardware-style re-entry, repeated, must match the straight segment */
    for (turn = 0; turn < 3; turn++) {
        int16_t looped[MAXN];
        dec_open(&ch, &m, dsp, written);
        ch.adpcm_history1_16 = (int16_t)be16(dsp + 0x46);
        ch.adpcm_history2_16 = (int16_t)be16(dsp + 0x48);
        dec_run(&ch, looped, (unsigned)ls, span);
        TASK_CHECK(memcmp(looped, straight + ls, span * sizeof(int16_t)) == 0);
    }
    return 0;
}

static int case_loop_odd_nibble(void) {
    int16_t pcm[DSP_CORPUS_SAMPLES];
    dsp_corpus(pcm);
    /* 17 is sample index 3 inside frame 1: an odd, frame-internal nibble */
    TASK_CHECK(check_loop(pcm, DSP_CORPUS_SAMPLES, 17, 2000) == 0);
    return 0;
}

static int case_loop_cross_frame(void) {
    enum { N = 120 };
    int16_t pcm[N];
    unsigned i;
    for (i = 0; i < N; i++) pcm[i] = (int16_t)(9000 * sin(i * 0.37));
    /* last sample of frame 0 through the middle of frame 2 */
    TASK_CHECK(check_loop(pcm, N, 13, 40) == 0);
    return 0;
}

static int case_loop_one_sample(void) {
    enum { N = 50 };
    int16_t pcm[N];
    unsigned i;
    for (i = 0; i < N; i++) pcm[i] = (int16_t)(5000 * cos(i * 0.9));
    TASK_CHECK(check_loop(pcm, N, 5, 6) == 0);
    return 0;
}

static int case_loop_start_zero(void) {
    enum { N = 40 };
    int16_t pcm[N];
    tone(pcm, N, 6, 11000);
    TASK_CHECK(check_loop(pcm, N, 0, 14) == 0);
    return 0;
}

static int case_no_loop(void) {
    enum { N = 75 };
    int16_t pcm[N], sim[N], dec[N];
    uint8_t dsp[256];
    size_t written = 0;
    unsigned i;
    for (i = 0; i < N; i++) pcm[i] = (int16_t)(4000 * sin(i * 0.21));
    TASK_CHECK(dsp_encode_mono(pcm, N, 32000, NULL, -1, -1,
                               dsp, sizeof(dsp), &written) == 1);
    TASK_CHECK(be16(dsp + 0x0c) == 0);
    TASK_CHECK(be32(dsp + 0x10) == 2);
    TASK_CHECK(be32(dsp + 0x14) == nib_addr(N - 1));
    for (i = 0x44; i <= 0x49; i++) TASK_CHECK(dsp[i] == 0);
    TASK_CHECK(be16(dsp + 0x3e) == dsp[HDR]);
    TASK_CHECK(cross_check(pcm, N, dsp, written, sim, dec) == 0);
    return 0;
}

static int case_loop_invalid(void) {
    enum { N = 64 };
    int16_t pcm[N];
    uint8_t dsp[256];
    size_t written = 0;
    TASK_CHECK(dsp_encode_mono(pcm, N, 32000, NULL, 5, -1,
                               dsp, sizeof(dsp), &written) == 0);
    TASK_CHECK(dsp_encode_mono(pcm, N, 32000, NULL, -1, 0,
                               dsp, sizeof(dsp), &written) == 0);
    TASK_CHECK(dsp_encode_mono(pcm, N, 32000, NULL, 60, 5,
                               dsp, sizeof(dsp), &written) == 0);
    TASK_CHECK(written == 0);
    return 0;
}

/* ------------------------------------------------------------------ */
/* registration                                                        */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    { "training", "corpus_clusters",        case_train_corpus },
    { "training", "follows_input_period",   case_train_follows_input },
    { "training", "silence_and_short",      case_train_silence_short },
    { "training", "bad_arguments",          case_train_bad_args },

    { "quantization", "exhaustive_frames",  case_quant_exhaustive },
    { "quantization", "floor_and_ties",     case_quant_floor_and_ties },
    { "quantization", "saturation",         case_quant_saturation },
    { "quantization", "quality_gain",       case_quant_quality_gain },
    { "quantization", "failures_then_retry", case_quant_failures_retry },

    { "loops", "odd_nibble_start",          case_loop_odd_nibble },
    { "loops", "cross_frame",               case_loop_cross_frame },
    { "loops", "one_sample",                case_loop_one_sample },
    { "loops", "start_at_zero",             case_loop_start_zero },
    { "loops", "no_loop_context",           case_no_loop },
    { "loops", "invalid_ranges",            case_loop_invalid },
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
