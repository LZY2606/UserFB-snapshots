/*
 * repair_target.c - Task tests for the bounded G.722 repair stream.
 *
 * The reference advances known codewords through the ORIGINAL, unmodified
 * g722_decode() entry point in its ITU test mode.  In that mode the decoder
 * exposes the reconstructed low/high sub-band samples and updates both ADPCM
 * predictors without applying the receive QMF, which is exactly what is
 * needed here.  Gaps freeze the predictor by simply not feeding the decoder.
 * The receive QMF is then evaluated in the test by its natural-time
 * convolution over the sub-band samples that were actually delivered.  No
 * expectation is ever taken from the repair stream itself.
 */

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "g722_private.h"
#include "g722_common.h"
#include "g722_repair.h"

/* The public headers typedef the contexts as void; g722_private.h exposes
   the real structures so the test can enable ITU test mode and use the
   original decode algorithm for the reference. */
extern G722_ENC_CTX *g722_encoder_new(int rate, int options);
extern int g722_encoder_destroy(G722_ENC_CTX *s);
extern int g722_encode(G722_ENC_CTX *s, const int16_t amp[], int len,
                       uint8_t g722_data[]);
extern G722_DEC_CTX *g722_decoder_new(int rate, int options);
extern int g722_decoder_destroy(G722_DEC_CTX *s);
extern int g722_decode(G722_DEC_CTX *s, const uint8_t g722_data[], int len,
                       int16_t amp[]);

/* ------------------------------------------------------------------ */
/* Independent reference model                                         */
/* ------------------------------------------------------------------ */

typedef struct ref_state
{
    int rate;
    int options;
    int bits;
    int eight_k;
    G722_DEC_CTX *dec;
    int x[24];
} ref_state;

static void ref_init(ref_state *s, int rate, int options, int bits,
                     int eight_k);
static void ref_free(ref_state *s);
static void ref_advance(ref_state *s, int code, int *rlow, int *rhigh);
static void ref_qmf(ref_state *s, int rlow, int rhigh, int16_t out[2]);
static int ref_per_position(const ref_state *s);
static int ref_push(ref_state *s, int code, int16_t *out);
static int ref_gap(ref_state *s, int16_t *out);
static void ref_rebuild_predictor(ref_state *s, const uint8_t *known,
                                  const uint8_t *code, uint64_t head);

static void ref_init(ref_state *s, int rate, int options, int bits,
                     int eight_k)
{
    memset(s, 0, sizeof(*s));
    s->rate = rate;
    s->options = options;
    s->bits = bits;
    s->eight_k = eight_k;
    s->dec = g722_decoder_new(rate, options);
    /* ITU test mode makes the original decoder expose the reconstructed
       sub-band samples and skip the receive QMF. */
    if (s->dec != NULL)
        ((struct g722_decode_state *) s->dec)->itu_test_mode = TRUE;
}

static void ref_free(ref_state *s)
{
    if (s->dec != NULL)
        g722_decoder_destroy(s->dec);
    s->dec = NULL;
}

/* Advance the original decoder by one known codeword.  Returns the two
   reconstructed sub-band samples (the ITU test-mode decoder emits
   rlow<<1 and rhigh<<1). */
static void ref_advance(ref_state *s, int code, int *rlow, int *rhigh)
{
    uint8_t c = (uint8_t) code;
    int16_t amp[2];
    int n;

    n = g722_decode(s->dec, &c, 1, amp);
    /* ITU test mode always emits two samples per codeword. */
    if (n != 2)
    {
        *rlow = 0;
        *rhigh = 0;
        return;
    }
    *rlow = amp[0] >> 1;
    *rhigh = amp[1] >> 1;
}

/* Test-local receive QMF: explicit natural-time convolution. */
static int16_t ref_sat_i(int32_t v)
{
    if (v > INT16_MAX)
        return INT16_MAX;
    if (v < INT16_MIN)
        return INT16_MIN;
    return (int16_t) v;
}

static void ref_qmf(ref_state *s, int rlow, int rhigh, int16_t out[2])
{
    static const int qmf_coeffs[12] =
    {
           3,  -11,   12,   32, -210,  951, 3876, -805,  362, -156,   53,  -11,
    };

    int xout1;
    int xout2;
    int i;

    for (i = 0;  i < 22;  i++)
        s->x[i] = s->x[i + 2];
    s->x[22] = rlow + rhigh;
    s->x[23] = rlow - rhigh;

    xout1 = 0;
    xout2 = 0;
    for (i = 0;  i < 12;  i++)
    {
        xout2 += s->x[2*i]*qmf_coeffs[i];
        xout1 += s->x[2*i + 1]*qmf_coeffs[11 - i];
    }
    out[0] = ref_sat_i(xout1 >> 11);
    out[1] = ref_sat_i(xout2 >> 11);
}

static int ref_per_position(const ref_state *s)
{
    return s->eight_k  ?  1  :  2;
}

static int ref_push(ref_state *s, int code, int16_t *out)
{
    int rlow;
    int rhigh;

    ref_advance(s, code, &rlow, &rhigh);
    if (s->eight_k)
    {
        out[0] = (int16_t) (rlow << 1);
        return 1;
    }
    ref_qmf(s, rlow, rhigh, out);
    return 2;
}

static int ref_gap(ref_state *s, int16_t *out)
{
    if (s->eight_k)
    {
        out[0] = 0;
        return 1;
    }
    ref_qmf(s, 0, 0, out);
    return 2;
}

/* Recompute the predictor-only state from the current known history.  The
   receive QMF history (s->x) is played history and is deliberately kept. */
static void ref_rebuild_predictor(ref_state *s, const uint8_t *known,
                                  const uint8_t *code, uint64_t head)
{
    uint64_t i;
    int rlow;
    int rhigh;

    /* Start a fresh original decoder in ITU test mode; keep the QMF tail. */
    if (s->dec != NULL)
        g722_decoder_destroy(s->dec);
    s->dec = g722_decoder_new(s->rate, s->options);
    if (s->dec != NULL)
        ((struct g722_decode_state *) s->dec)->itu_test_mode = TRUE;
    for (i = 0;  i < head;  i++)
    {
        if (known[i])
            ref_advance(s, code[i], &rlow, &rhigh);
    }
}

/* ------------------------------------------------------------------ */
/* Test harness                                                        */
/* ------------------------------------------------------------------ */

#define TRIAL_CAP 6000
#define CALL_CAP 4096

typedef struct trial
{
    G722_REPAIR_CTX *repair;
    ref_state ref;
    uint8_t *known;
    uint8_t *code;
    uint64_t head;
    int16_t got[CALL_CAP * 2];
    int16_t expect[CALL_CAP * 2];
} trial;

static int trial_open(trial *t, int rate, int options, unsigned window)
{
    int bits = (rate == 48000)  ?  6  :  (rate == 56000)  ?  7  :  8;
    int eight = (options & G722_SAMPLE_RATE_8000)  ?  1  :  0;

    memset(t, 0, sizeof(*t));
    t->known = (uint8_t *) calloc(TRIAL_CAP, 1);
    t->code = (uint8_t *) calloc(TRIAL_CAP, 1);
    t->repair = g722_repair_new(rate, options, window);
    if (t->known == NULL  ||  t->code == NULL  ||  t->repair == NULL)
        return 0;
    ref_init(&t->ref, rate, options, bits, eight);
    t->head = 0;
    return 1;
}

static void trial_close(trial *t)
{
    g722_repair_destroy(t->repair);
    ref_free(&t->ref);
    free(t->known);
    free(t->code);
}

static int trial_push(trial *t, const uint8_t *codes, unsigned count)
{
    int got;
    int exp;
    unsigned i;
    int per;

    if (t->head + count > TRIAL_CAP)
        return 0;
    got = g722_repair_push(t->repair, codes, count, t->got);
    exp = 0;
    per = ref_per_position(&t->ref);
    for (i = 0;  i < count;  i++)
        exp += ref_push(&t->ref, codes[i], t->expect + exp);
    if (got != (int) count * per  ||  got != exp)
        return 0;
    if (memcmp(t->got, t->expect, (size_t) got * sizeof(int16_t)))
        return 0;
    for (i = 0;  i < count;  i++)
    {
        t->known[t->head + i] = 1;
        t->code[t->head + i] = codes[i];
    }
    t->head += count;
    return t->head == g722_repair_head(t->repair);
}

static int trial_gap(trial *t, unsigned count)
{
    int got;
    int exp;
    unsigned i;
    int per;

    if (t->head + count > TRIAL_CAP)
        return 0;
    got = g722_repair_gap(t->repair, count, t->got);
    exp = 0;
    per = ref_per_position(&t->ref);
    for (i = 0;  i < count;  i++)
        exp += ref_gap(&t->ref, t->expect + exp);
    if (got != (int) count * per  ||  got != exp)
        return 0;
    if (memcmp(t->got, t->expect, (size_t) got * sizeof(int16_t)))
        return 0;
    for (i = 0;  i < count;  i++)
    {
        t->known[t->head + i] = 0;
        t->code[t->head + i] = 0;
    }
    t->head += count;
    return t->head == g722_repair_head(t->repair);
}

/* Apply a patch known to be accepted, and bring the reference up to date. */
static int trial_patch_ok(trial *t, uint64_t first, const uint8_t *codes,
                          unsigned count)
{
    uint64_t before = g722_repair_head(t->repair);
    int rc = g722_repair_patch(t->repair, first, codes, count);
    unsigned i;

    if (rc != 0)
        return 0;
    if (g722_repair_head(t->repair) != before  ||  before != t->head)
        return 0;
    for (i = 0;  i < count;  i++)
    {
        t->known[first + i] = 1;
        t->code[first + i] = codes[i];
    }
    ref_rebuild_predictor(&t->ref, t->known, t->code, t->head);
    return 1;
}

/* A rejected patch must leave everything untouched. */
static int trial_patch_reject(trial *t, uint64_t first, const uint8_t *codes,
                              unsigned count)
{
    uint64_t before = g722_repair_head(t->repair);
    int rc = g722_repair_patch(t->repair, first, codes, count);

    return rc == -1  &&  g722_repair_head(t->repair) == before;
}

/* Encode a signal with the original encoder. */
static int encode_signal(int rate, int options, int16_t *amp, int samples,
                         uint8_t *codes)
{
    G722_ENC_CTX *enc = g722_encoder_new(rate, options);
    int n;

    if (enc == NULL)
        return -1;
    n = g722_encode(enc, amp, samples, codes);
    g722_encoder_destroy(enc);
    return n;
}

static void make_signal(int16_t *amp, int samples)
{
    int i;

    for (i = 0;  i < samples;  i++)
    {
        /* Positive and negative excursions, with bursts and quiet parts. */
        double v = 9000.0*sin(i*0.037) + 6000.0*cos(i*0.21)
                 + 3000.0*sin(i*0.53);
        if ((i / 97) % 5 == 3)
            v *= 0.05;
        amp[i] = (int16_t) v;
    }
}

/* ------------------------------------------------------------------ */
/* Predictor group                                                     */
/* ------------------------------------------------------------------ */

static int predictor_push_matches_decoder(void)
{
    static const int rates[3] = {48000, 56000, 64000};
    static const int opts[2] = {0, G722_SAMPLE_RATE_8000};
    static const int chunks[] = {1, 7, 13, 31, 2, 64, 5, 127};
    int16_t amp[1600];
    uint8_t codes[1700];
    int16_t whole[3400];
    int16_t split[3400];
    int r;
    int o;

    make_signal(amp, 1600);
    for (r = 0;  r < 3;  r++)
    {
        for (o = 0;  o < 2;  o++)
        {
            G722_DEC_CTX *dec;
            G722_REPAIR_CTX *rep;
            int count;
            int total;
            int pos;
            int outpos;
            int chunk;
            uint64_t before;

            count = encode_signal(rates[r], opts[o], amp, 1600, codes);
            TASK_CHECK(count > 0);
            dec = g722_decoder_new(rates[r], opts[o]);
            TASK_CHECK(dec != NULL);
            total = g722_decode(dec, codes, count, whole);
            TASK_CHECK(total == (opts[o]  ?  count  :  count * 2));

            rep = g722_repair_new(rates[r], opts[o], 4096);
            TASK_CHECK(rep != NULL);
            TASK_CHECK(g722_repair_head(rep) == 0);

            outpos = 0;
            pos = 0;
            chunk = 0;
            while (pos < count)
            {
                int n = chunks[chunk % (int) (sizeof(chunks)/sizeof(chunks[0]))];
                int got;

                if (n > count - pos)
                    n = count - pos;
                got = g722_repair_push(rep, codes + pos, (unsigned) n, split + outpos);
                TASK_CHECK(got == (opts[o]  ?  n  :  n * 2));
                outpos += got;
                pos += n;
                chunk++;
            }
            TASK_CHECK(outpos == total);
            TASK_CHECK(memcmp(whole, split, (size_t) total * sizeof(int16_t)) == 0);
            TASK_CHECK(g722_repair_head(rep) == (uint64_t) count);

            /* A verbatim repeat and a mismatching codeword on known ground. */
            before = g722_repair_head(rep);
            TASK_CHECK(g722_repair_patch(rep, (uint64_t) count - 2,
                                         codes + count - 2, 2) == 0);
            TASK_CHECK(g722_repair_head(rep) == before);
            {
                uint8_t bad = (uint8_t) (codes[count - 2] ^ (1u << (r == 0 ? 4 : 2)));
                TASK_CHECK(g722_repair_patch(rep, (uint64_t) count - 2, &bad, 1) == -1);
                TASK_CHECK(g722_repair_head(rep) == before);
            }
            g722_repair_destroy(rep);
            g722_decoder_destroy(dec);
        }
    }
    return 0;
}

static int predictor_patch_restores(void)
{
    static const int rates[3] = {48000, 56000, 64000};
    static const int opts[2] = {0, G722_SAMPLE_RATE_8000};
    int16_t amp[900];
    uint8_t codes[900];
    int r;
    int o;

    make_signal(amp, 900);
    for (r = 0;  r < 3;  r++)
    {
        for (o = 0;  o < 2;  o++)
        {
            trial t;
            int count;
            const unsigned a1 = 73;
            const unsigned gapn = 17;
            const unsigned a2 = 41;

            count = encode_signal(rates[r], opts[o], amp, 900, codes);
            TASK_CHECK(count >= (int) (a1 + gapn + a2 + 50));
            TASK_CHECK(trial_open(&t, rates[r], opts[o], 64));
            TASK_CHECK(trial_push(&t, codes, a1));
            TASK_CHECK(trial_gap(&t, gapn));
            TASK_CHECK(trial_push(&t, codes + a1 + gapn, a2));
            /* Late codewords for the hole. */
            TASK_CHECK(trial_patch_ok(&t, a1, codes + a1, gapn));
            /* The next normal push must continue from the repaired
               predictor while using the audio history that was played. */
            TASK_CHECK(trial_push(&t, codes + a1 + gapn + a2, 50));
            trial_close(&t);
        }
    }
    return 0;
}

static int predictor_late_after_reject(void)
{
    trial t;
    uint8_t good[32];
    uint8_t mixed[32];
    uint8_t conflict[32];
    unsigned i;

    TASK_CHECK(trial_open(&t, 64000, 0, 32));
    for (i = 0;  i < 32;  i++)
    {
        good[i] = (uint8_t) (0x10 + i);
        mixed[i] = (uint8_t) (0x30 + i);
        conflict[i] = (uint8_t) (0x50 + i);
    }
    TASK_CHECK(trial_push(&t, good, 10));
    TASK_CHECK(trial_gap(&t, 4));
    TASK_CHECK(trial_push(&t, mixed, 10));
    /* Fill part of the hole, then attempt a conflicting full hole. */
    TASK_CHECK(trial_patch_ok(&t, 10, good + 10, 4));
    memcpy(conflict, good + 10, 4);
    conflict[2] = (uint8_t) (conflict[2] ^ 0x01);
    TASK_CHECK(trial_patch_reject(&t, 10, conflict, 4));
    /* The rejected transaction must not have polluted the predictor. */
    TASK_CHECK(trial_push(&t, conflict + 4, 6));
    /* A later, consistent patch still works. */
    TASK_CHECK(trial_patch_ok(&t, 12, good + 12, 2));
    TASK_CHECK(trial_push(&t, mixed + 6, 8));
    trial_close(&t);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Audible history group                                               */
/* ------------------------------------------------------------------ */

static int audible_qmf_tail_patch(void)
{
    /* A late codeword must combine a repaired predictor with the receive
       QMF tail of the audio that was actually played.  This case isolates
       both halves instead of only looking at head or total energy. */
    trial t;
    int16_t amp[600];
    uint8_t codes[600];
    int count;
    uint8_t gapcodes[3];
    unsigned i;

    make_signal(amp, 600);
    count = encode_signal(64000, 0, amp, 600, codes);
    TASK_CHECK(count > 100);
    TASK_CHECK(trial_open(&t, 64000, 0, 64));

    TASK_CHECK(trial_push(&t, codes, 40));
    /* A three-position hole; the receive QMF still carries a non-zero tail
       from the played audio. */
    TASK_CHECK(trial_gap(&t, 3));
    for (i = 0;  i < 3;  i++)
        gapcodes[i] = codes[40 + i];
    TASK_CHECK(trial_patch_ok(&t, 40, gapcodes, 3));
    /* The next push uses the repaired predictor and the old filter history. */
    TASK_CHECK(trial_push(&t, codes + 43, 12));

    {
        ref_state model;
        int rl;
        int rh;
        int j;
        int16_t got[2];
        int16_t zero[2];

        /* Model A - exactly what the stream must do: 40 played known
           positions establish both the predictor and the QMF history; the
           gap feeds zeros through that same history with frozen predictors;
           the patch then advances the predictor through the three recovered
           codewords without touching the QMF; position 43 is delivered. */
        ref_init(&model, 64000, 0, 8, 0);
        for (j = 0;  j < 40;  j++)
        {
            ref_advance(&model, codes[j], &rl, &rh);
            ref_qmf(&model, rl, rh, zero);
        }
        for (j = 0;  j < 3;  j++)
            ref_qmf(&model, 0, 0, zero);
        for (j = 0;  j < 3;  j++)
            ref_advance(&model, codes[40 + j], &rl, &rh);
        ref_advance(&model, codes[43], &rl, &rh);
        ref_qmf(&model, rl, rh, got);
        TASK_CHECK(got[0] == t.expect[0]);

        /* Model B - also feed the recovered codewords into the receive QMF,
           i.e. rewind the filter history.  The sample differs, proving the
           old filter history is genuinely retained. */
        ref_init(&model, 64000, 0, 8, 0);
        for (j = 0;  j < 43;  j++)
        {
            ref_advance(&model, codes[j], &rl, &rh);
            ref_qmf(&model, rl, rh, zero);
        }
        ref_advance(&model, codes[43], &rl, &rh);
        ref_qmf(&model, rl, rh, got);
        TASK_CHECK(got[0] != t.expect[0]);

        /* Model C - keep the old filter history but never repair the
           predictor (the hole stays frozen).  Also differs, proving the
           predictor repair is genuinely used. */
        ref_init(&model, 64000, 0, 8, 0);
        for (j = 0;  j < 40;  j++)
        {
            ref_advance(&model, codes[j], &rl, &rh);
            ref_qmf(&model, rl, rh, zero);
        }
        for (j = 0;  j < 3;  j++)
            ref_qmf(&model, 0, 0, zero);
        ref_advance(&model, codes[43], &rl, &rh);
        ref_qmf(&model, rl, rh, got);
        TASK_CHECK(got[0] != t.expect[0]);
        ref_free(&model);
    }
    trial_close(&t);
    return 0;
}

static int audible_gap_semantics(void)
{
    trial t;
    int16_t amp[400];
    uint8_t codes[400];
    int count;
    unsigned i;

    make_signal(amp, 400);

    /* 8k: gap output is exactly zero and the predictor freezes. */
    count = encode_signal(64000, G722_SAMPLE_RATE_8000, amp, 400, codes);
    TASK_CHECK(count > 40);
    TASK_CHECK(trial_open(&t, 64000, G722_SAMPLE_RATE_8000, 24));
    TASK_CHECK(trial_push(&t, codes, 20));
    TASK_CHECK(trial_gap(&t, 10));
    for (i = 20;  i < 30;  i++)
        TASK_CHECK(t.known[i] == 0);
    TASK_CHECK(trial_push(&t, codes + 30, 10));
    trial_close(&t);

    /* 16k: zeros through the same receive QMF, tail decays to zero. */
    count = encode_signal(48000, 0, amp, 400, codes);
    TASK_CHECK(count > 60);
    TASK_CHECK(trial_open(&t, 48000, 0, 24));
    TASK_CHECK(trial_push(&t, codes, 30));
    {
        int16_t last_played = t.expect[59];
        int16_t out[64];
        int16_t exp[64];
        int got;
        int e;
        int i2;

        got = g722_repair_gap(t.repair, 32, out);
        TASK_CHECK(got == 64);
        e = 0;
        for (i2 = 0;  i2 < 32;  i2++)
            e += ref_gap(&t.ref, exp + e);
        TASK_CHECK(e == 64);
        TASK_CHECK(memcmp(out, exp, sizeof(exp)) == 0);
        /* The gap is not a replay of the last played sound. */
        TASK_CHECK(out[0] != last_played);
        /* Pure zero sub-bands: after the 24-tap tail the output is zero. */
        for (i2 = 24 * 2;  i2 < 64;  i2++)
            TASK_CHECK(out[i2] == 0);
        for (i2 = 0;  i2 < 32;  i2++)
        {
            t.known[t.head + i2] = 0;
            t.code[t.head + i2] = 0;
        }
        t.head += 32;
        TASK_CHECK(g722_repair_head(t.repair) == t.head);
    }
    TASK_CHECK(trial_push(&t, codes + 62, 8));
    trial_close(&t);
    return 0;
}

static int audible_patch_silent(void)
{
    trial t;
    int16_t amp[400];
    uint8_t codes[400];
    int count;
    int16_t untouched[64];
    unsigned i;

    make_signal(amp, 400);
    count = encode_signal(56000, 0, amp, 400, codes);
    TASK_CHECK(count > 50);
    TASK_CHECK(trial_open(&t, 56000, 0, 16));
    TASK_CHECK(trial_push(&t, codes, 20));
    TASK_CHECK(trial_gap(&t, 6));
    TASK_CHECK(trial_push(&t, codes + 26, 10));

    /* Patching never produces output and never moves the head. */
    for (i = 0;  i < (int) sizeof(untouched) / (int) sizeof(untouched[0]);  i++)
        untouched[i] = (int16_t) 0x5a5a;
    TASK_CHECK(trial_patch_ok(&t, 20, codes + 20, 6));
    TASK_CHECK(g722_repair_head(t.repair) == t.head);
    for (i = 0;  i < (int) sizeof(untouched) / (int) sizeof(untouched[0]);  i++)
        TASK_CHECK(untouched[i] == (int16_t) 0x5a5a);
    TASK_CHECK(trial_push(&t, codes + 36, 5));
    trial_close(&t);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Window group                                                        */
/* ------------------------------------------------------------------ */

static int window_new_validation(void)
{
    static const int good_rates[3] = {48000, 56000, 64000};
    static const unsigned good_windows[2] = {1, 4096};
    struct {
        int rate;
        int options;
        unsigned window;
    } bad[] = {
        {0, 0, 16}, {8000, 0, 16}, {16000, 0, 16}, {44100, 0, 16},
        {96000, 0, 16}, {48000, G722_PACKED, 16},
        {56000, G722_PACKED, 16}, {64000, G722_PACKED, 16},
        {64000, 0x8000, 16}, {64000, 0x0004, 16}, {64000, 0x0003, 16},
        {64000, 0, 0}, {64000, 0, 4097}, {64000, 0, 100000}
    };
    unsigned i;
    unsigned j;
    unsigned k;

    for (i = 0;  i < sizeof(bad)/sizeof(bad[0]);  i++)
    {
        G722_REPAIR_CTX *c = g722_repair_new(bad[i].rate, bad[i].options,
                                             bad[i].window);
        TASK_CHECK(c == NULL);
        g722_repair_destroy(c);
    }
    for (i = 0;  i < 3;  i++)
    {
        for (j = 0;  j < 2;  j++)
        {
            for (k = 0;  k < 2;  k++)
            {
                G722_REPAIR_CTX *c = g722_repair_new(good_rates[i], j * G722_SAMPLE_RATE_8000,
                                                     good_windows[k]);
                TASK_CHECK(c != NULL);
                TASK_CHECK(g722_repair_head(c) == 0);
                g722_repair_destroy(c);
            }
        }
    }
    g722_repair_destroy(NULL);
    return 0;
}

static int window_ranges_and_conflicts(void)
{
    trial t;
    uint8_t codes[80];
    uint8_t clash[3];
    unsigned i;
    uint64_t head;

    for (i = 0;  i < sizeof(codes);  i++)
        codes[i] = (uint8_t) (i * 3 + 1);
    TASK_CHECK(trial_open(&t, 64000, 0, 8));
    /* head 0: the only empty range inside [0,0] is first=0. */
    TASK_CHECK(g722_repair_patch(t.repair, 0, NULL, 0) == 0);
    TASK_CHECK(g722_repair_patch(t.repair, 1, NULL, 0) == -1);
    TASK_CHECK(trial_push(&t, codes, 12));
    TASK_CHECK(trial_gap(&t, 6));
    TASK_CHECK(trial_push(&t, codes + 18, 6));
    head = g722_repair_head(t.repair);
    TASK_CHECK(head == 24);

    /* Outside the window. */
    TASK_CHECK(g722_repair_patch(t.repair, head - 9, codes, 1) == -1);
    /* At or beyond the head. */
    TASK_CHECK(g722_repair_patch(t.repair, head, codes, 1) == -1);
    TASK_CHECK(g722_repair_patch(t.repair, head - 1, codes, 2) == -1);
    /* Ends taken as a closed range for the empty patch. */
    TASK_CHECK(g722_repair_patch(t.repair, head - 8, NULL, 0) == 0);
    TASK_CHECK(g722_repair_patch(t.repair, head, NULL, 0) == 0);
    TASK_CHECK(g722_repair_patch(t.repair, head + 1, NULL, 0) == -1);
    TASK_CHECK(g722_repair_head(t.repair) == head);

    /* head=24, window=8: repair range is [16,24).  Positions 16,17 are the
       tail of the hole; 18..23 are known. */
    /* A transaction that spans the remaining hole and known positions but
       carries a different codeword on a known position is rejected in full. */
    clash[0] = codes[16];                      /* unknown */
    clash[1] = codes[17];                      /* unknown */
    clash[2] = (uint8_t) (codes[18] ^ 0x01);   /* known, conflicts */
    TASK_CHECK(trial_patch_reject(&t, 16, clash, 3));
    /* The same transaction with the known codeword repeated verbatim is
       accepted, and fills the two remaining hole positions. */
    clash[2] = codes[18];
    TASK_CHECK(trial_patch_ok(&t, 16, clash, 3));
    TASK_CHECK(trial_push(&t, codes + 24, 8));
    trial_close(&t);
    return 0;
}

static int window_out_of_order_and_rolling(void)
{
    trial t;
    int16_t amp[700];
    uint8_t codes[700];
    int count;
    uint8_t hole_a[6];
    uint8_t hole_b[8];
    unsigned i;

    make_signal(amp, 700);
    count = encode_signal(64000, 0, amp, 700, codes);
    TASK_CHECK(count > 140);
    TASK_CHECK(trial_open(&t, 64000, 0, 64));

    /* Layout: 40 known, 6 hole A, 20 known, 8 hole B, 10 known. */
    TASK_CHECK(trial_push(&t, codes, 40));
    TASK_CHECK(trial_gap(&t, 6));
    TASK_CHECK(trial_push(&t, codes + 46, 20));
    TASK_CHECK(trial_gap(&t, 8));
    TASK_CHECK(trial_push(&t, codes + 74, 10));

    /* Patch the later hole first, then the earlier one. */
    for (i = 0;  i < 8;  i++)
        hole_b[i] = codes[66 + i];
    for (i = 0;  i < 6;  i++)
        hole_a[i] = codes[40 + i];
    TASK_CHECK(trial_patch_ok(&t, 66, hole_b, 8));
    TASK_CHECK(trial_patch_ok(&t, 40, hole_a, 6));
    TASK_CHECK(trial_push(&t, codes + 84, 20));

    /* Roll the whole window: the checkpoint must have absorbed both
       repairs, and the result must still agree with a full replay. */
    TASK_CHECK(trial_push(&t, codes + 104, 60));
    TASK_CHECK(trial_push(&t, codes + 164, 20));
    /* Positions before the window can no longer be patched. */
    TASK_CHECK(trial_patch_reject(&t, 0, codes, 1));
    TASK_CHECK(trial_push(&t, codes + 184, 40));
    trial_close(&t);
    return 0;
}

static int window_overlapping_holes(void)
{
    trial t;
    int16_t amp[500];
    uint8_t codes[500];
    int count;
    uint8_t part[4];
    uint8_t whole[10];
    unsigned i;

    make_signal(amp, 500);
    count = encode_signal(48000, 0, amp, 500, codes);
    TASK_CHECK(count > 70);
    TASK_CHECK(trial_open(&t, 48000, 0, 20));
    TASK_CHECK(trial_push(&t, codes, 30));
    TASK_CHECK(trial_gap(&t, 10));
    TASK_CHECK(trial_push(&t, codes + 40, 10));

    /* Hole within a hole: repair the middle first, then patch the whole
       hole (overlapping positions repeat identical codewords). */
    for (i = 0;  i < 4;  i++)
        part[i] = codes[33 + i];
    for (i = 0;  i < 10;  i++)
        whole[i] = codes[30 + i];
    TASK_CHECK(trial_patch_ok(&t, 33, part, 4));
    TASK_CHECK(trial_patch_ok(&t, 30, whole, 10));
    /* Two intersecting patches: overlap must agree. */
    TASK_CHECK(trial_patch_ok(&t, 31, whole + 1, 4));
    TASK_CHECK(trial_push(&t, codes + 50, 12));
    trial_close(&t);
    return 0;
}

static int window_limits_and_short_reads(void)
{
    trial t;
    uint8_t codes[CALL_CAP + 2];
    int got;
    uint64_t head;
    unsigned i;

    for (i = 0;  i < sizeof(codes);  i++)
        codes[i] = (uint8_t) (i & 0x3f);

    /* 4097 positions are too many for one call; rejected before any state
       or output is touched. */
    TASK_CHECK(trial_open(&t, 48000, 0, 32));
    head = g722_repair_head(t.repair);
    got = g722_repair_push(t.repair, codes, CALL_CAP + 1, t.got);
    TASK_CHECK(got == -1);
    TASK_CHECK(g722_repair_head(t.repair) == head);
    got = g722_repair_gap(t.repair, CALL_CAP + 1, t.got);
    TASK_CHECK(got == -1);
    TASK_CHECK(g722_repair_head(t.repair) == head);
    /* A patch range always starts before the head, so a whole-call patch
       cannot even address 4097 positions; it is rejected for its range. */
    TASK_CHECK(g722_repair_patch(t.repair, 0, codes, CALL_CAP + 1) == -1);
    TASK_CHECK(g722_repair_head(t.repair) == head);

    /* Zero count with NULL pointers is a no-op. */
    TASK_CHECK(g722_repair_push(t.repair, NULL, 0, NULL) == 0);
    TASK_CHECK(g722_repair_gap(t.repair, 0, NULL) == 0);
    TASK_CHECK(g722_repair_head(t.repair) == 0);
    /* Non-zero count with missing pointers is rejected. */
    TASK_CHECK(g722_repair_push(t.repair, NULL, 1, t.got) == -1);
    TASK_CHECK(g722_repair_push(t.repair, codes, 1, NULL) == -1);
    TASK_CHECK(g722_repair_patch(t.repair, 0, NULL, 4) == -1);
    TASK_CHECK(g722_repair_head(t.repair) == 0);

    /* Bits above the configured rate width are invalid. */
    {
        uint8_t bad = 0x40;
        uint8_t good = 0x3f;
        int16_t out[2];

        TASK_CHECK(g722_repair_push(t.repair, &bad, 1, out) == -1);
        TASK_CHECK(g722_repair_head(t.repair) == 0);
        TASK_CHECK(g722_repair_push(t.repair, &good, 1, out) == 2);
        TASK_CHECK(g722_repair_head(t.repair) == 1);
        TASK_CHECK(g722_repair_patch(t.repair, 0, &bad, 1) == -1);
        TASK_CHECK(g722_repair_head(t.repair) == 1);
    }
    trial_close(&t);

    /* 7-bit and 8-bit widths. */
    TASK_CHECK(trial_open(&t, 56000, 0, 8));
    {
        uint8_t bad = 0x80;
        int16_t out[2];
        TASK_CHECK(g722_repair_push(t.repair, &bad, 1, out) == -1);
    }
    trial_close(&t);
    TASK_CHECK(trial_open(&t, 64000, 0, 8));
    {
        uint8_t all = 0xff;
        int16_t out[2];
        TASK_CHECK(g722_repair_push(t.repair, &all, 1, out) == 2);
    }
    trial_close(&t);

    /* Short reads produce exactly the same stream as one large call. */
    {
        static const int widths[3] = {48000, 56000, 64000};
        static const int opts2[2] = {0, G722_SAMPLE_RATE_8000};
        int r;
        int o;

        for (r = 0;  r < 3;  r++)
        {
            for (o = 0;  o < 2;  o++)
            {
                int16_t amp[300];
                uint8_t enc[300];
                int count;
                int pos;
                int whole_n;
                int split_n;

                make_signal(amp, 300);
                count = encode_signal(widths[r], opts2[o], amp, 300, enc);
                TASK_CHECK(count > 100);
                TASK_CHECK(trial_open(&t, widths[r], opts2[o], 64));
                TASK_CHECK(trial_push(&t, enc, (unsigned) count));
                whole_n = (int) t.head;
                /* Re-run the same codes through a fresh stream in pieces. */
                trial_close(&t);
                TASK_CHECK(trial_open(&t, widths[r], opts2[o], 64));
                pos = 0;
                while (pos < count)
                {
                    int n = (pos % 5) + 1;
                    if (n > count - pos)
                        n = count - pos;
                    TASK_CHECK(trial_push(&t, enc + pos, (unsigned) n));
                    pos += n;
                }
                split_n = (int) t.head;
                TASK_CHECK(split_n == whole_n  &&  split_n == count);
                trial_close(&t);
            }
        }
    }
    return 0;
}

static int window_dual_instances(void)
{
    trial a;
    trial b;
    int16_t amp1[400];
    int16_t amp2[400];
    uint8_t c1[400];
    uint8_t c2[400];
    int n1;
    int n2;

    make_signal(amp1, 400);
    for (int i = 0;  i < 400;  i++)
        amp2[i] = (int16_t) -amp1[i];
    n1 = encode_signal(64000, 0, amp1, 400, c1);
    n2 = encode_signal(48000, G722_SAMPLE_RATE_8000, amp2, 400, c2);
    TASK_CHECK(n1 > 100  &&  n2 > 100);
    TASK_CHECK(trial_open(&a, 64000, 0, 32));
    TASK_CHECK(trial_open(&b, 48000, G722_SAMPLE_RATE_8000, 32));

    /* Interleave the two streams. */
    TASK_CHECK(trial_push(&a, c1, 30));
    TASK_CHECK(trial_push(&b, c2, 25));
    TASK_CHECK(trial_gap(&a, 5));
    TASK_CHECK(trial_gap(&b, 7));
    TASK_CHECK(trial_push(&a, c1 + 35, 20));
    TASK_CHECK(trial_push(&b, c2 + 32, 20));
    TASK_CHECK(trial_patch_ok(&a, 30, c1 + 30, 5));
    TASK_CHECK(trial_patch_ok(&b, 25, c2 + 25, 7));
    TASK_CHECK(trial_push(&a, c1 + 55, 25));
    TASK_CHECK(trial_push(&b, c2 + 52, 25));
    TASK_CHECK(g722_repair_head(a.repair) == 80);
    TASK_CHECK(g722_repair_head(b.repair) == 77);
    trial_close(&a);
    trial_close(&b);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Registration                                                        */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    {"predictor", "push_matches_decoder", predictor_push_matches_decoder},
    {"predictor", "patch_restores", predictor_patch_restores},
    {"predictor", "late_after_reject", predictor_late_after_reject},
    {"audible_history", "qmf_tail_patch", audible_qmf_tail_patch},
    {"audible_history", "gap_semantics", audible_gap_semantics},
    {"audible_history", "patch_silent", audible_patch_silent},
    {"window", "new_validation", window_new_validation},
    {"window", "ranges_and_conflicts", window_ranges_and_conflicts},
    {"window", "out_of_order_and_rolling", window_out_of_order_and_rolling},
    {"window", "overlapping_holes", window_overlapping_holes},
    {"window", "limits_and_short_reads", window_limits_and_short_reads},
    {"window", "dual_instances", window_dual_instances}
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
