/* Tests for the offline DSP encoder: independent wide-integer reference
 * model, exhaustive candidate verification on short inputs, and cross-checks
 * against the production decode_ngc_dsp. */
#include "task_support/check.h"
#include "task_support/corpus.h"
#include "src/coding/dsp_encoder.h"
#include "src/coding/coding.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

/* ---- independent wide-integer reference model ---- */

static int16_t ref_clamp16(int64_t v) {
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return (int16_t)v;
}

static int64_t ref_floor2048(int64_t v) {
    if (v >= 0) return v / 2048;
    return -((-v + 2047) / 2048);
}

static int16_t ref_step(int q, int scale, int a1, int a2, int h1, int h2) {
    int64_t t = (int64_t)q * ((int64_t)1 << scale) * 2048;
    t += (int64_t)a1 * h1 + (int64_t)a2 * h2 + 1024;
    return ref_clamp16(ref_floor2048(t));
}

typedef struct {
    uint64_t sse;
    int h1, h2;
    uint8_t nib[14];
    int16_t y[14];
} sim_cand_t;

static void sim_frame(const int16_t *x, int n, int a1, int a2, int s,
                      int h1, int h2, sim_cand_t *c) {
    int i, u;
    memset(c->nib, 0, sizeof(c->nib));
    c->sse = 0;
    for (i = 0; i < n; i++) {
        uint64_t be = UINT64_MAX;
        int bu = 0, by = 0;
        for (u = 0; u < 16; u++) {
            int q = u >= 8 ? u - 16 : u;
            int y = ref_step(q, s, a1, a2, h1, h2);
            int64_t d = (int64_t)y - x[i];
            uint64_t e = (uint64_t)(d * d);
            if (e < be) {
                be = e;
                bu = u;
                by = y;
            }
        }
        c->nib[i] = (uint8_t)bu;
        c->y[i] = (int16_t)by;
        c->sse += be;
        h2 = h1;
        h1 = by;
    }
    c->h1 = h1;
    c->h2 = h2;
}

/* full independent re-implementation of the frame selection rules */
static void sim_encode(const int16_t *x, uint32_t count, const int16_t *coefs,
                       uint8_t *body, int16_t *recon) {
    uint32_t frames = (count + 13) / 14, f;
    int h1 = 0, h2 = 0;
    for (f = 0; f < frames; f++) {
        uint32_t base = f * 14;
        uint32_t left = count - base;
        int n = left > 14 ? 14 : (int)left;
        sim_cand_t best, c;
        uint64_t best_sse = UINT64_MAX;
        int bp = 0, bs = 0, p, s, i;
        for (p = 0; p < 8; p++) {
            for (s = 0; s < 16; s++) {
                sim_frame(x + base, n, coefs[2 * p], coefs[2 * p + 1], s, h1, h2, &c);
                if (c.sse < best_sse) {
                    best = c;
                    best_sse = c.sse;
                    bp = p;
                    bs = s;
                }
            }
        }
        body[8 * f] = (uint8_t)((bp << 4) | bs);
        for (i = 0; i < 7; i++) {
            int hi = 2 * i < n ? best.nib[2 * i] : 0;
            int lo = 2 * i + 1 < n ? best.nib[2 * i + 1] : 0;
            body[8 * f + 1 + i] = (uint8_t)(hi << 4 | lo);
        }
        for (i = 0; i < n; i++)
            recon[base + i] = best.y[i];
        h1 = best.h1;
        h2 = best.h2;
    }
}

/* ---- production decoder bridge ---- */

typedef struct {
    STREAMFILE sf;
    const uint8_t *p;
    size_t n;
} mem_sf_t;

static size_t mem_read(STREAMFILE *sf, uint8_t *out, offv_t off, size_t n) {
    mem_sf_t *m = (mem_sf_t *)sf;
    if (off < 0 || (uint64_t)off >= m->n) return 0;
    if (n > m->n - (size_t)off) n = m->n - (size_t)off;
    memcpy(out, m->p + off, n);
    return n;
}

static void channel_from_header(VGMSTREAMCHANNEL *ch, mem_sf_t *m,
                                const uint8_t *bytes, size_t n) {
    int k;
    memset(ch, 0, sizeof(*ch));
    memset(m, 0, sizeof(*m));
    m->sf.read = mem_read;
    m->p = bytes;
    m->n = n;
    ch->streamfile = &m->sf;
    ch->offset = 0x60;
    for (k = 0; k < 16; k++)
        ch->adpcm_coef[k] = (int16_t)((bytes[0x1c + 2 * k] << 8) | bytes[0x1d + 2 * k]);
}

static void decode_range(VGMSTREAMCHANNEL *ch, int16_t *out, uint32_t first, uint32_t n) {
    while (n) {
        uint32_t take = 14 - first % 14;
        if (take > n) take = n;
        decode_ngc_dsp(ch, out, 1, (int32_t)first, (int32_t)take);
        out += take;
        first += take;
        n -= take;
    }
}

static void decode_file(const uint8_t *bytes, size_t n, int16_t *out, uint32_t count) {
    mem_sf_t m;
    VGMSTREAMCHANNEL ch;
    channel_from_header(&ch, &m, bytes, n);
    decode_range(&ch, out, 0, count);
}

/* ---- header helpers ---- */

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] * 256u + p[1]); }
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static uint32_t t_addr(uint32_t i) { return i / 14 * 16 + 2 + i % 14; }

static int pair_ok(int a1, int a2) {
    return a2 > -2048 && a2 < 2048 && a1 + a2 < 2048 && a2 - a1 < 2048;
}

static const int16_t zero_coefs[16] = {0};

/* ============================================================ training == */

static int case_corpus_table(void) {
    int16_t pcm[DSP_CORPUS_SAMPLES], before[DSP_CORPUS_SAMPLES];
    int16_t c1[16], c2[16];
    uint8_t buf[4096], buf2[4096];
    size_t w = 0, w2 = 0;
    int distinct = 0, nonzero = 0, i, j;

    dsp_corpus(pcm);
    memcpy(before, pcm, sizeof(pcm));
    TASK_CHECK(dsp_train_predictors(pcm, DSP_CORPUS_SAMPLES, c1) == 1);
    TASK_CHECK(dsp_train_predictors(pcm, DSP_CORPUS_SAMPLES, c2) == 1);
    TASK_CHECK(!memcmp(c1, c2, sizeof(c1))); /* deterministic */
    TASK_CHECK(!memcmp(pcm, before, sizeof(pcm))); /* input untouched */
    TASK_CHECK(c1[0] == 0 && c1[1] == 0); /* pair 0 fixed */
    for (i = 0; i < 8; i++) {
        int a = c1[2 * i], b = c1[2 * i + 1];
        int seen;
        TASK_CHECK(pair_ok(a, b));
        if (a || b) nonzero++;
        seen = !(a || b);
        for (j = 0; j < i; j++)
            if (a == c1[2 * j] && b == c1[2 * j + 1]) seen = 1;
        if (!seen) distinct++;
    }
    TASK_CHECK(nonzero >= 3);
    TASK_CHECK(distinct >= 3); /* three timbres -> three predictor shapes */

    /* the encoder stores exactly the trained table in the header */
    TASK_CHECK(dsp_encode_mono(pcm, DSP_CORPUS_SAMPLES, 32000, NULL, -1, -1,
                               buf, sizeof(buf), &w) == 1);
    for (i = 0; i < 16; i++)
        TASK_CHECK((int16_t)rd16(buf + 0x1c + 2 * i) == c1[i]);

    /* feeding the trained table back gives byte-identical output */
    TASK_CHECK(dsp_encode_mono(pcm, DSP_CORPUS_SAMPLES, 32000, c1, -1, -1,
                               buf2, sizeof(buf2), &w2) == 1);
    TASK_CHECK(w == w2);
    TASK_CHECK(!memcmp(buf, buf2, w));
    return 0;
}

static void gen_timbres(int16_t *out, int n, const int *periods, int nseg) {
    const double pi = 3.14159265358979323846;
    int seg_len = n / nseg, i;
    for (i = 0; i < n; i++) {
        int seg = i / seg_len;
        if (seg >= nseg) seg = nseg - 1;
        out[i] = (int16_t)lrint(9000.0 * sin(2.0 * pi * (i % seg_len) / periods[seg]));
    }
}

static int case_timbre_change(void) {
    int16_t a[2016], b[2016], s1[1024], s2[1024];
    int16_t ca[16], cb[16], c1[16], c2[16];
    int pa[3] = {32, 13, 5};
    int pb[3] = {40, 17, 7};
    int one = 32, five = 5, i;

    gen_timbres(a, 2016, pa, 3);
    gen_timbres(b, 2016, pb, 3);
    TASK_CHECK(dsp_train_predictors(a, 2016, ca) == 1);
    TASK_CHECK(dsp_train_predictors(b, 2016, cb) == 1);
    TASK_CHECK(memcmp(ca, cb, sizeof(ca)) != 0); /* table follows the input */

    gen_timbres(s1, 1024, &one, 1);
    gen_timbres(s2, 1024, &five, 1);
    TASK_CHECK(dsp_train_predictors(s1, 1024, c1) == 1);
    TASK_CHECK(dsp_train_predictors(s2, 1024, c2) == 1);
    TASK_CHECK(memcmp(c1, c2, sizeof(c1)) != 0);
    for (i = 0; i < 8; i++) {
        TASK_CHECK(pair_ok(c1[2 * i], c1[2 * i + 1]));
        TASK_CHECK(pair_ok(c2[2 * i], c2[2 * i + 1]));
    }
    return 0;
}

static int case_silence_short(void) {
    int16_t sil[300] = {0};
    int16_t tiny[5] = {1000, -1000, 500, -500, 0};
    int16_t c[16];
    uint8_t buf[96 + 8 * 22];
    size_t w = 0;
    int16_t dec[300];
    int i, any;

    /* silence: table must not be all zero, output must decode to zero */
    TASK_CHECK(dsp_train_predictors(sil, 300, c) == 1);
    any = 0;
    for (i = 0; i < 16; i++) {
        if (c[i]) any = 1;
        TASK_CHECK(pair_ok(c[2 * (i / 2)], c[2 * (i / 2) + 1]));
    }
    TASK_CHECK(any);
    TASK_CHECK(dsp_encode_mono(sil, 300, 8000, NULL, -1, -1,
                               buf, sizeof(buf), &w) == 1);
    decode_file(buf, w, dec, 300);
    for (i = 0; i < 300; i++)
        TASK_CHECK(dec[i] == 0);

    /* inputs shorter than the analysis window fall back to a stable table */
    TASK_CHECK(dsp_train_predictors(tiny, 1, c) == 1);
    any = 0;
    for (i = 0; i < 16; i++)
        if (c[i]) any = 1;
    TASK_CHECK(any);
    TASK_CHECK(dsp_train_predictors(tiny, 5, c) == 1);
    any = 0;
    for (i = 0; i < 16; i++) {
        if (c[i]) any = 1;
        TASK_CHECK(pair_ok(c[2 * (i / 2)], c[2 * (i / 2) + 1]));
    }
    TASK_CHECK(any);

    /* invalid arguments */
    TASK_CHECK(dsp_train_predictors(NULL, 10, c) == 0);
    TASK_CHECK(dsp_train_predictors(tiny, 0, c) == 0);
    TASK_CHECK(dsp_train_predictors(tiny, 65537, c) == 0);
    TASK_CHECK(dsp_train_predictors(tiny, 10, NULL) == 0);
    return 0;
}

/* ======================================================== quantization == */

static const int16_t test_coefs[16] = {
    0,0, 1024,-512, -300,800, 2000,-1000, -1000,100, 555,-777, 4094,-2047, 1500,-300
};

static int case_bruteforce_short(void) {
    static const int16_t x[20] = {
        0, 32767, -32768, 12345, -23456, 1, -1, 30000, -30000, 100,
        -100, 32767, -32768, 0, 5, -7, 22222, -11111, 999, -32768
    };
    uint8_t buf[96 + 16], body[16];
    size_t w = 0;
    int16_t recon[20], dec[20];
    uint64_t sse_dec = 0, sse_recon = 0;
    int h1 = 0, h2 = 0, i, uu;
    uint32_t f;

    TASK_CHECK(dsp_encode_mono(x, 20, 44100, test_coefs, -1, -1,
                               buf, sizeof(buf), &w) == 1);
    TASK_CHECK(w == 96 + 16);

    /* independent simulation reproduces the file body bit for bit */
    sim_encode(x, 20, test_coefs, body, recon);
    TASK_CHECK(!memcmp(body, buf + 96, 16));

    /* the production decoder agrees with the reference recurrence */
    decode_file(buf, w, dec, 20);
    TASK_CHECK(!memcmp(dec, recon, sizeof(recon)));

    /* true SSE matches between decoder and reference model */
    for (i = 0; i < 20; i++) {
        int64_t d1 = (int64_t)dec[i] - x[i];
        int64_t d2 = (int64_t)recon[i] - x[i];
        sse_dec += (uint64_t)(d1 * d1);
        sse_recon += (uint64_t)(d2 * d2);
    }
    TASK_CHECK(sse_dec == sse_recon);
    TASK_CHECK(sse_dec > 0);

    /* per frame: chosen (predictor, scale) is the SSE minimum from the
     * committed entry history, ties to smaller predictor then scale */
    for (f = 0; f < 2; f++) {
        uint32_t base = f * 14;
        int n = (int)(20 - base) > 14 ? 14 : (int)(20 - base);
        int ap = buf[96 + 8 * f] >> 4, as = buf[96 + 8 * f] & 15;
        uint64_t best_sse = UINT64_MAX;
        int bp = -1, bs = -1, p, s;
        sim_cand_t c;
        for (p = 0; p < 8; p++) {
            for (s = 0; s < 16; s++) {
                sim_frame(x + base, n, test_coefs[2 * p], test_coefs[2 * p + 1],
                          s, h1, h2, &c);
                if (c.sse < best_sse) {
                    best_sse = c.sse;
                    bp = p;
                    bs = s;
                }
            }
        }
        TASK_CHECK(bp == ap);
        TASK_CHECK(bs == as);

        /* per sample: chosen nibble minimizes saturated error, ties to the
         * smaller unsigned nibble value */
        {
            int a1 = test_coefs[2 * ap], a2 = test_coefs[2 * ap + 1];
            int ch1 = h1, ch2 = h2;
            for (i = 0; i < n; i++) {
                int byte = buf[96 + 8 * f + 1 + i / 2];
                int un = i & 1 ? byte & 15 : byte >> 4;
                int q = un >= 8 ? un - 16 : un;
                int y = ref_step(q, as, a1, a2, ch1, ch2);
                int64_t d = (int64_t)y - x[base + i];
                uint64_t e = (uint64_t)(d * d);
                TASK_CHECK(y == recon[base + i]);
                for (uu = 0; uu < 16; uu++) {
                    int q2 = uu >= 8 ? uu - 16 : uu;
                    int y2 = ref_step(q2, as, a1, a2, ch1, ch2);
                    int64_t d2 = (int64_t)y2 - x[base + i];
                    uint64_t e2 = (uint64_t)(d2 * d2);
                    TASK_CHECK(e <= e2);
                    if (e2 == e)
                        TASK_CHECK(un <= uu);
                }
                ch2 = ch1;
                ch1 = y;
            }
        }

        /* advance committed history from the reconstructed samples */
        h1 = recon[base + n - 1];
        h2 = base + n >= 2 ? recon[base + n - 2] : 0;
    }
    return 0;
}

static int case_negative_rounding_saturation(void) {
    int16_t neg1[14], hi[14], lo[14];
    uint8_t buf[96 + 8], body[8];
    size_t w = 0;
    int16_t dec[14], recon[14];
    int i;

    for (i = 0; i < 14; i++) {
        neg1[i] = -1;
        hi[i] = 32767;
        lo[i] = -32768;
    }

    /* reference floor identities (toward negative infinity) */
    TASK_CHECK(ref_floor2048(-1) == -1);
    TASK_CHECK(ref_floor2048(-2048) == -1);
    TASK_CHECK(ref_floor2048(-2049) == -2);
    TASK_CHECK(ref_floor2048(-4096) == -2);
    TASK_CHECK(ref_floor2048(2047) == 0);
    TASK_CHECK(ref_floor2048(2048) == 1);

    /* -1 must round down to -1 (floor), not truncate to 0 */
    TASK_CHECK(dsp_encode_mono(neg1, 14, 8000, zero_coefs, -1, -1,
                               buf, sizeof(buf), &w) == 1);
    decode_file(buf, w, dec, 14);
    for (i = 0; i < 14; i++)
        TASK_CHECK(dec[i] == -1);

    /* full-scale input saturates exactly at the int16 bounds */
    TASK_CHECK(dsp_encode_mono(hi, 14, 8000, zero_coefs, -1, -1,
                               buf, sizeof(buf), &w) == 1);
    decode_file(buf, w, dec, 14);
    for (i = 0; i < 14; i++)
        TASK_CHECK(dec[i] == 32767);
    /* saturation ties resolve to the smallest unsigned nibble: the
     * independent simulation must reproduce the frame byte for byte */
    sim_encode(hi, 14, zero_coefs, body, recon);
    TASK_CHECK(!memcmp(body, buf + 96, 8));
    TASK_CHECK(!memcmp(dec, recon, sizeof(recon)));

    TASK_CHECK(dsp_encode_mono(lo, 14, 8000, zero_coefs, -1, -1,
                               buf, sizeof(buf), &w) == 1);
    decode_file(buf, w, dec, 14);
    for (i = 0; i < 14; i++)
        TASK_CHECK(dec[i] == -32768);
    sim_encode(lo, 14, zero_coefs, body, recon);
    TASK_CHECK(!memcmp(body, buf + 96, 8));
    TASK_CHECK(!memcmp(dec, recon, sizeof(recon)));
    return 0;
}

static int case_history_cross_frame(void) {
    static const int16_t coefs[16] = {0,0, 2000,-1000};
    int16_t x[28];
    uint8_t buf[96 + 16], body[16];
    size_t w = 0;
    int16_t recon[28], dec[28];
    int i, p, s;
    sim_cand_t c;
    uint64_t best_sse = UINT64_MAX;
    int bp = -1, bs = -1;

    for (i = 0; i < 28; i++)
        x[i] = 10000;

    TASK_CHECK(dsp_encode_mono(x, 28, 16000, coefs, -1, -1,
                               buf, sizeof(buf), &w) == 1);
    TASK_CHECK(w == 96 + 16);
    sim_encode(x, 28, coefs, body, recon);
    TASK_CHECK(!memcmp(body, buf + 96, 16));
    decode_file(buf, w, dec, 28);
    TASK_CHECK(!memcmp(dec, recon, sizeof(recon)));

    /* frame 2 must be chosen from frame 1's committed history: re-running
     * frame 2 with a zeroed history must give a different frame header */
    TASK_CHECK(recon[13] != 0); /* history actually left frame 1 */
    for (p = 0; p < 8; p++) {
        for (s = 0; s < 16; s++) {
            sim_frame(x + 14, 14, coefs[2 * p], coefs[2 * p + 1], s, 0, 0, &c);
            if (c.sse < best_sse) {
                best_sse = c.sse;
                bp = p;
                bs = s;
            }
        }
    }
    TASK_CHECK((uint8_t)((bp << 4) | bs) != buf[96 + 8]);

    /* split decoding through the production decoder matches one-shot */
    {
        mem_sf_t m;
        VGMSTREAMCHANNEL ch;
        int16_t split[28];
        channel_from_header(&ch, &m, buf, w);
        decode_range(&ch, split, 0, 14);
        decode_range(&ch, split + 14, 14, 14);
        TASK_CHECK(!memcmp(split, dec, sizeof(dec)));
    }
    return 0;
}

static int case_short_tail(void) {
    static const uint32_t counts[4] = {1, 13, 15, 27};
    int16_t x[27];
    int t, i;
    for (i = 0; i < 27; i++)
        x[i] = (int16_t)(i * 977 - 3000);

    for (t = 0; t < 4; t++) {
        uint32_t count = counts[t];
        uint32_t frames = (count + 13) / 14;
        uint8_t buf[96 + 8 * 2], body[8 * 2];
        size_t w = 0;
        int16_t recon[27], dec[27];

        TASK_CHECK(dsp_encode_mono(x, count, 22050, test_coefs, -1, -1,
                                   buf, sizeof(buf), &w) == 1);
        TASK_CHECK(w == 96 + 8 * frames);
        TASK_CHECK(rd32(buf + 0x00) == count);
        TASK_CHECK(rd32(buf + 0x04) == t_addr(count - 1) + 1);

        /* physical padding nibbles of the last frame are zero */
        if (count % 14) {
            uint32_t pad;
            for (pad = count % 14; pad < 14; pad++) {
                int byte = buf[96 + 8 * (frames - 1) + 1 + pad / 2];
                int nib = pad & 1 ? byte & 15 : byte >> 4;
                TASK_CHECK(nib == 0);
            }
        }

        sim_encode(x, count, test_coefs, body, recon);
        TASK_CHECK(!memcmp(body, buf + 96, 8 * frames));
        decode_file(buf, w, dec, count);
        TASK_CHECK(!memcmp(dec, recon, (size_t)count * sizeof(int16_t)));
    }
    return 0;
}

static int case_failure_retry(void) {
    int16_t x[32];
    int16_t bad_a2[16] = {0};
    int16_t bad_sum[16] = {0};
    int16_t bad_diff[16] = {0};
    uint8_t buf[512];
    size_t w = 12345;
    int i;

    for (i = 0; i < 32; i++)
        x[i] = (int16_t)(i * 100 - 1600);
    bad_a2[3] = 2048;                 /* a2 out of range */
    bad_sum[2] = 2047; bad_sum[3] = 1;   /* a1+a2 == 2048 */
    bad_diff[2] = -2048; bad_diff[3] = 1; /* a2-a1 == 2049 */

    memset(buf, 0xAA, sizeof(buf));
    TASK_CHECK(dsp_encode_mono(NULL, 32, 8000, NULL, -1, -1, buf, sizeof(buf), &w) == 0);
    TASK_CHECK(dsp_encode_mono(x, 0, 8000, NULL, -1, -1, buf, sizeof(buf), &w) == 0);
    TASK_CHECK(dsp_encode_mono(x, 65537, 8000, NULL, -1, -1, buf, sizeof(buf), &w) == 0);
    TASK_CHECK(dsp_encode_mono(x, 32, 4999, NULL, -1, -1, buf, sizeof(buf), &w) == 0);
    TASK_CHECK(dsp_encode_mono(x, 32, 48001, NULL, -1, -1, buf, sizeof(buf), &w) == 0);
    TASK_CHECK(dsp_encode_mono(x, 32, 8000, NULL, -1, 5, buf, sizeof(buf), &w) == 0);
    TASK_CHECK(dsp_encode_mono(x, 32, 8000, NULL, 5, -1, buf, sizeof(buf), &w) == 0);
    TASK_CHECK(dsp_encode_mono(x, 32, 8000, NULL, 5, 5, buf, sizeof(buf), &w) == 0);
    TASK_CHECK(dsp_encode_mono(x, 32, 8000, NULL, 30, 5, buf, sizeof(buf), &w) == 0);
    TASK_CHECK(dsp_encode_mono(x, 32, 8000, NULL, 5, 33, buf, sizeof(buf), &w) == 0);
    TASK_CHECK(dsp_encode_mono(x, 32, 8000, bad_a2, -1, -1, buf, sizeof(buf), &w) == 0);
    TASK_CHECK(dsp_encode_mono(x, 32, 8000, bad_sum, -1, -1, buf, sizeof(buf), &w) == 0);
    TASK_CHECK(dsp_encode_mono(x, 32, 8000, bad_diff, -1, -1, buf, sizeof(buf), &w) == 0);
    TASK_CHECK(dsp_encode_mono(x, 32, 8000, NULL, -1, -1, buf, 119, &w) == 0);
    TASK_CHECK(dsp_encode_mono(x, 32, 8000, NULL, -1, -1, NULL, sizeof(buf), &w) == 0);
    TASK_CHECK(dsp_encode_mono(x, 32, 8000, NULL, -1, -1, buf, sizeof(buf), NULL) == 0);

    /* failed calls leave dst and *written untouched */
    TASK_CHECK(w == 12345);
    for (i = 0; i < (int)sizeof(buf); i++)
        TASK_CHECK(buf[i] == 0xAA);

    /* retrying after the failures works, with and without a loop */
    TASK_CHECK(dsp_encode_mono(x, 32, 8000, NULL, -1, -1, buf, sizeof(buf), &w) == 1);
    TASK_CHECK(w == 96 + 8 * 3);
    TASK_CHECK(dsp_encode_mono(x, 32, 8000, NULL, 3, 30, buf, sizeof(buf), &w) == 1);
    TASK_CHECK(rd16(buf + 0x0c) == 1);
    return 0;
}

/* ============================================================== loops == */

static int case_odd_nibble_loop_start(void) {
    int16_t pcm[DSP_CORPUS_SAMPLES];
    uint8_t buf[4096], body[8 * 145];
    size_t w = 0;
    int16_t dec[DSP_CORPUS_SAMPLES], recon[DSP_CORPUS_SAMPLES];
    int16_t hdr_coefs[16];
    int16_t replay[DSP_CORPUS_SAMPLES - 17];
    int i, turn;

    dsp_corpus(pcm);
    TASK_CHECK(dsp_encode_mono(pcm, DSP_CORPUS_SAMPLES, 32000, NULL, 17, 2000,
                               buf, sizeof(buf), &w) == 1);
    TASK_CHECK(w == 96 + 8 * 145);

    /* loop start 17 -> nibble address 21, odd and mid-frame */
    TASK_CHECK(rd32(buf + 0x10) == t_addr(17));
    TASK_CHECK(rd32(buf + 0x10) % 2 == 1);
    TASK_CHECK(rd32(buf + 0x14) == t_addr(1999));
    TASK_CHECK(rd16(buf + 0x0c) == 1);
    TASK_CHECK(rd16(buf + 0x44) == buf[96 + (17 / 14) * 8]);

    decode_file(buf, w, dec, DSP_CORPUS_SAMPLES);

    /* loop history is the true reconstruction just before the loop start */
    TASK_CHECK((int16_t)rd16(buf + 0x46) == dec[16]);
    TASK_CHECK((int16_t)rd16(buf + 0x48) == dec[15]);

    /* the file body matches the independent reference model */
    for (i = 0; i < 16; i++)
        hdr_coefs[i] = (int16_t)rd16(buf + 0x1c + 2 * i);
    sim_encode(pcm, DSP_CORPUS_SAMPLES, hdr_coefs, body, recon);
    TASK_CHECK(!memcmp(body, buf + 96, 8 * 145));
    TASK_CHECK(!memcmp(dec, recon, sizeof(recon)));

    /* resuming the original decoder at the loop start with the header
     * context replays the first-pass samples, over and over */
    for (turn = 0; turn < 3; turn++) {
        mem_sf_t m;
        VGMSTREAMCHANNEL ch;
        channel_from_header(&ch, &m, buf, w);
        ch.adpcm_history1_16 = (int16_t)rd16(buf + 0x46);
        ch.adpcm_history2_16 = (int16_t)rd16(buf + 0x48);
        decode_range(&ch, replay, 17, DSP_CORPUS_SAMPLES - 17);
        TASK_CHECK(!memcmp(replay, dec + 17, sizeof(replay)));
    }
    return 0;
}

static int case_cross_frame_loop(void) {
    int16_t x[100];
    uint8_t buf[96 + 8 * 8];
    size_t w = 0;
    int16_t dec[100], replay[57];
    int i, turn;

    for (i = 0; i < 100; i++)
        x[i] = (int16_t)lrint(8000.0 * sin(i * 0.7) + 4000.0 * sin(i * 0.13));

    /* start inside frame 0, end inside frame 4: the loop spans frames */
    TASK_CHECK(dsp_encode_mono(x, 100, 32000, test_coefs, 3, 60,
                               buf, sizeof(buf), &w) == 1);
    TASK_CHECK(rd32(buf + 0x10) == t_addr(3));
    TASK_CHECK(rd32(buf + 0x14) == t_addr(59));
    TASK_CHECK(rd16(buf + 0x44) == buf[96]); /* loop start sits in frame 0 */

    decode_file(buf, w, dec, 100);
    TASK_CHECK((int16_t)rd16(buf + 0x46) == dec[2]);
    TASK_CHECK((int16_t)rd16(buf + 0x48) == dec[1]);

    for (turn = 0; turn < 2; turn++) {
        mem_sf_t m;
        VGMSTREAMCHANNEL ch;
        channel_from_header(&ch, &m, buf, w);
        ch.adpcm_history1_16 = (int16_t)rd16(buf + 0x46);
        ch.adpcm_history2_16 = (int16_t)rd16(buf + 0x48);
        decode_range(&ch, replay, 3, 57);
        TASK_CHECK(!memcmp(replay, dec + 3, sizeof(replay)));
    }
    return 0;
}

static int case_one_sample_loop(void) {
    int16_t x[60];
    uint8_t buf[96 + 8 * 5];
    size_t w = 0;
    int16_t dec[60], one[1];
    int i;

    for (i = 0; i < 60; i++)
        x[i] = (int16_t)lrint(6000.0 * sin(i * 0.31));

    /* [10,11): a single repeated sample */
    TASK_CHECK(dsp_encode_mono(x, 60, 32000, test_coefs, 10, 11,
                               buf, sizeof(buf), &w) == 1);
    TASK_CHECK(rd32(buf + 0x10) == t_addr(10));
    TASK_CHECK(rd32(buf + 0x14) == t_addr(10));
    decode_file(buf, w, dec, 60);
    TASK_CHECK((int16_t)rd16(buf + 0x46) == dec[9]);
    TASK_CHECK((int16_t)rd16(buf + 0x48) == dec[8]);
    for (i = 0; i < 3; i++) {
        mem_sf_t m;
        VGMSTREAMCHANNEL ch;
        channel_from_header(&ch, &m, buf, w);
        ch.adpcm_history1_16 = (int16_t)rd16(buf + 0x46);
        ch.adpcm_history2_16 = (int16_t)rd16(buf + 0x48);
        decode_range(&ch, one, 10, 1);
        TASK_CHECK(one[0] == dec[10]);
    }

    /* [0,1): loop start at the very first sample uses zero history */
    TASK_CHECK(dsp_encode_mono(x, 60, 32000, test_coefs, 0, 1,
                               buf, sizeof(buf), &w) == 1);
    TASK_CHECK(rd32(buf + 0x10) == 2);
    TASK_CHECK(rd32(buf + 0x14) == 2);
    TASK_CHECK(rd16(buf + 0x44) == buf[96]);
    TASK_CHECK(rd16(buf + 0x46) == 0);
    TASK_CHECK(rd16(buf + 0x48) == 0);
    {
        mem_sf_t m;
        VGMSTREAMCHANNEL ch;
        channel_from_header(&ch, &m, buf, w);
        ch.adpcm_history1_16 = (int16_t)rd16(buf + 0x46);
        ch.adpcm_history2_16 = (int16_t)rd16(buf + 0x48);
        decode_range(&ch, one, 0, 1);
        TASK_CHECK(one[0] == dec[0]);
    }
    return 0;
}

static int case_no_loop_fields(void) {
    int16_t x[50];
    uint8_t buf[96 + 8 * 4], body[8 * 4];
    size_t w = 0;
    int16_t recon[50], dec[50];
    int i;

    for (i = 0; i < 50; i++)
        x[i] = (int16_t)(i * 131 - 2500);

    TASK_CHECK(dsp_encode_mono(x, 50, 24000, test_coefs, -1, -1,
                               buf, sizeof(buf), &w) == 1);
    TASK_CHECK(rd16(buf + 0x0c) == 0); /* loop_flag */
    TASK_CHECK(rd16(buf + 0x0e) == 0); /* format */
    TASK_CHECK(rd32(buf + 0x10) == 2); /* loop start address */
    TASK_CHECK(rd32(buf + 0x14) == t_addr(49)); /* last real sample */
    TASK_CHECK(rd32(buf + 0x18) == 2); /* initial address */
    TASK_CHECK(rd16(buf + 0x3c) == 0); /* gain */
    TASK_CHECK(rd16(buf + 0x3e) == buf[96]); /* initial ps */
    TASK_CHECK(rd16(buf + 0x40) == 0);
    TASK_CHECK(rd16(buf + 0x42) == 0);
    for (i = 0x44; i < 0x60; i++) /* loop context + reserved all zero */
        TASK_CHECK(buf[i] == 0);

    sim_encode(x, 50, test_coefs, body, recon);
    TASK_CHECK(!memcmp(body, buf + 96, 8 * 4));
    decode_file(buf, w, dec, 50);
    TASK_CHECK(!memcmp(dec, recon, sizeof(recon)));
    return 0;
}

const struct task_case task_cases[] = {
    {"training", "corpus_table", case_corpus_table},
    {"training", "timbre_change", case_timbre_change},
    {"training", "silence_short", case_silence_short},
    {"quantization", "bruteforce_short", case_bruteforce_short},
    {"quantization", "negative_rounding_saturation", case_negative_rounding_saturation},
    {"quantization", "history_cross_frame", case_history_cross_frame},
    {"quantization", "short_tail", case_short_tail},
    {"quantization", "failure_retry", case_failure_retry},
    {"loops", "odd_nibble_loop_start", case_odd_nibble_loop_start},
    {"loops", "cross_frame_loop", case_cross_frame_loop},
    {"loops", "one_sample_loop", case_one_sample_loop},
    {"loops", "no_loop_fields", case_no_loop_fields},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
