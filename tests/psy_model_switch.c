/*
 *  Tests for runtime switching between psychoacoustic models 3 and 4.
 *
 *  Registered with the task driver via task_cases/task_case_count (no main).
 */

#include <twolame.h>
#include "check.h"

#include <math.h>
#include <string.h>

#define SPF             TWOLAME_SAMPLES_PER_FRAME     /* 1152 */
#define MAX_FRAMES      12
#define OUT_CAP         (MAX_FRAMES * 1024)
#define SAMPLERATE      48000
#define BITRATE         192

#define TWO_PI          6.283185307179586

/* Deterministic test signal: a harmonically rich "music" segment followed
   by a lower, sparser "voice" segment. */
static short gen_sample(long idx, int ch)
{
    double t = (double) idx * (1.0 / (double) SAMPLERATE);
    double v;

    if (idx < 5L * SPF) {
        v = 14000.0 * sin(TWO_PI * 220.0 * t + 0.4 * ch)
            + 9000.0 * sin(TWO_PI * 1749.0 * t)
            + 6000.0 * sin(TWO_PI * 3311.0 * t + 0.7 * ch)
            + 3000.0 * sin(TWO_PI * 5027.0 * t);
    } else {
        v = 12000.0 * sin(TWO_PI * 131.0 * t + 0.3 * ch)
            + 7000.0 * sin(TWO_PI * 263.0 * t)
            + 4000.0 * sin(TWO_PI * 3911.0 * t + 0.9 * ch);
    }
    if (v > 32767.0)
        v = 32767.0;
    if (v < -32768.0)
        v = -32768.0;
    return (short) v;
}

/* Create an encoder with the common fixed settings (48kHz, CBR 192kbps).
   quickcount == 0 disables quick mode. switch_model != 0 enables psy model
   switching with that preferred model, otherwise fixed_model is used. */
static twolame_options *make_enc(int channels, int quickcount, int switch_model, int fixed_model)
{
    twolame_options *enc = twolame_init();

    if (!enc)
        return NULL;
    twolame_set_num_channels(enc, channels);
    twolame_set_in_samplerate(enc, SAMPLERATE);
    twolame_set_out_samplerate(enc, SAMPLERATE);
    twolame_set_bitrate(enc, BITRATE);
    twolame_set_mode(enc, channels == 1 ? TWOLAME_MONO : TWOLAME_STEREO);
    twolame_set_verbosity(enc, 0);
    if (switch_model)
        twolame_set_psymodel_switch(enc, switch_model);
    else
        twolame_set_psymodel(enc, fixed_model);
    if (quickcount) {
        twolame_set_quick_mode(enc, 1);
        twolame_set_quick_count(enc, quickcount);
    }
    if (twolame_init_params(enc) != 0) {
        twolame_close(&enc);
        return NULL;
    }
    return enc;
}

/* Encode the whole signal with a fixed psy model (the original fixed mode)
   to produce a reference stream. Returns the number of bytes or -1. */
static int encode_reference(int model, int channels, int quickcount, long nsamples,
                            unsigned char *out, int outcap)
{
    twolame_options *enc = make_enc(channels, quickcount, 0, model);
    long pos = 0;
    int used = 0;

    if (!enc)
        return -1;
    while (pos < nsamples) {
        short buf[2 * SPF];
        int n = (nsamples - pos > SPF) ? SPF : (int) (nsamples - pos);
        int i, r;

        for (i = 0; i < n; i++) {
            if (channels == 2) {
                buf[2 * i] = gen_sample(pos + i, 0);
                buf[2 * i + 1] = gen_sample(pos + i, 1);
            } else {
                buf[i] = gen_sample(pos + i, 0);
            }
        }
        if (channels == 2)
            r = twolame_encode_buffer_interleaved(enc, buf, n, out + used, outcap - used);
        else
            r = twolame_encode_buffer(enc, buf, NULL, n, out + used, outcap - used);
        if (r < 0) {
            twolame_close(&enc);
            return -1;
        }
        used += r;
        pos += n;
    }
    {
        int r = twolame_encode_flush(enc, out + used, outcap - used);
        if (r < 0) {
            twolame_close(&enc);
            return -1;
        }
        used += r;
    }
    twolame_close(&enc);
    return used;
}

/* A switched-mode encoder being fed chunk by chunk. */
struct stream {
    twolame_options *enc;
    int channels;
    int interleaved;
    long pos;                   /* samples per channel fed so far */
    int used;                   /* bytes produced so far */
    unsigned char *out;
    int outcap;
};

static void stream_init(struct stream *s, twolame_options *enc, int channels, int interleaved,
                        unsigned char *out, int outcap)
{
    s->enc = enc;
    s->channels = channels;
    s->interleaved = interleaved;
    s->pos = 0;
    s->used = 0;
    s->out = out;
    s->outcap = outcap;
}

/* Feed n samples per channel (n may be smaller than one frame). Returns 0 on success. */
static int stream_feed(struct stream *s, int n)
{
    short ibuf[2 * SPF];
    short lbuf[SPF], rbuf[SPF];

    while (n > 0) {
        int m = n > SPF ? SPF : n;
        int i, r;

        for (i = 0; i < m; i++) {
            short a = gen_sample(s->pos + i, 0);
            short b = s->channels == 2 ? gen_sample(s->pos + i, 1) : 0;

            if (s->interleaved) {
                if (s->channels == 2) {
                    ibuf[2 * i] = a;
                    ibuf[2 * i + 1] = b;
                } else {
                    ibuf[i] = a;
                }
            } else {
                lbuf[i] = a;
                rbuf[i] = b;
            }
        }
        if (s->interleaved)
            r = twolame_encode_buffer_interleaved(s->enc, ibuf, m, s->out + s->used,
                                                  s->outcap - s->used);
        else
            r = twolame_encode_buffer(s->enc, lbuf, rbuf, m, s->out + s->used,
                                      s->outcap - s->used);
        if (r < 0)
            return -1;
        s->used += r;
        s->pos += m;
        n -= m;
    }
    return 0;
}

static int stream_flush(struct stream *s)
{
    int r = twolame_encode_flush(s->enc, s->out + s->used, s->outcap - s->used);

    if (r < 0)
        return -1;
    s->used += r;
    return 0;
}

/* Check every frame of the switched stream against the same-numbered frame
   of the reference stream for the model expected to be active there. */
static int frames_match(const unsigned char *got, const unsigned char *ref3,
                        const unsigned char *ref4, const int *expect, int nframes, int framelen)
{
    int f;

    for (f = 0; f < nframes; f++) {
        const unsigned char *ref = (expect[f] == 4 ? ref4 : ref3) + f * framelen;

        if (memcmp(got + f * framelen, ref, framelen) != 0)
            return 0;
    }
    return 1;
}


/*
 * Quick mode off, stereo, interleaved integer input fed in slices smaller
 * than 1152 samples. Switch requests are issued while a frame is partially
 * filled; each switch must take effect on the frame that completes next.
 */
static int case_interleaved_switch_frames(void)
{
    static const int expect[9] = { 3, 3, 4, 4, 4, 3, 3, 3, 3 };
    const long nsamples = 8L * SPF + 200;       /* last frame comes from flush */
    unsigned char got[OUT_CAP], ref3[OUT_CAP], ref4[OUT_CAP];
    struct stream s;
    twolame_options *enc;
    int nref3, nref4, framelen;

    nref3 = encode_reference(3, 2, 0, nsamples, ref3, sizeof(ref3));
    nref4 = encode_reference(4, 2, 0, nsamples, ref4, sizeof(ref4));
    TASK_CHECK(nref3 > 0 && nref4 > 0);
    TASK_CHECK(nref3 == nref4);
    TASK_CHECK(memcmp(ref3, ref4, nref3) != 0); /* models really differ */

    enc = make_enc(2, 0, 3, 0);
    TASK_CHECK(enc != NULL);
    TASK_CHECK(twolame_get_psymodel_switch(enc) == 3);
    framelen = twolame_get_framelength(enc);
    TASK_CHECK(framelen > 0);
    TASK_CHECK(nref3 == 9 * framelen);

    stream_init(&s, enc, 2, 1, got, sizeof(got));
    /* frames 0 and 1 use the preferred model 3 */
    TASK_CHECK(stream_feed(&s, 1000) == 0);
    TASK_CHECK(stream_feed(&s, 700) == 0);
    TASK_CHECK(stream_feed(&s, 604) == 0);      /* frames 0,1 done, buffer empty */
    TASK_CHECK(s.pos == 2 * SPF);
    TASK_CHECK(stream_feed(&s, 300) == 0);      /* frame 2 partially filled */
    TASK_CHECK(twolame_request_psymodel(enc, 4) == 0);
    TASK_CHECK(stream_feed(&s, 852) == 0);      /* frame 2 done: switches to 4 */
    TASK_CHECK(stream_feed(&s, 1152) == 0);     /* frame 3 */
    TASK_CHECK(stream_feed(&s, 400) == 0);      /* frame 4 partially filled */
    TASK_CHECK(stream_feed(&s, 752) == 0);      /* frame 4 done */
    TASK_CHECK(stream_feed(&s, 100) == 0);      /* frame 5 partially filled */
    TASK_CHECK(twolame_request_psymodel(enc, 3) == 0);
    TASK_CHECK(stream_feed(&s, (int) (nsamples - s.pos)) == 0); /* frames 5,6,7 */
    TASK_CHECK(stream_flush(&s) == 0);          /* frame 8 from zero padding */
    TASK_CHECK(s.used == 9 * framelen);
    TASK_CHECK(frames_match(got, ref3, ref4, expect, 9, framelen));
    TASK_CHECK(memcmp(got, ref3, s.used) != 0); /* not just one fixed model */
    TASK_CHECK(memcmp(got, ref4, s.used) != 0);
    twolame_close(&enc);
    return 0;
}


/*
 * Several requests made while the same frame is being filled: the last
 * valid one wins. Invalid requests are rejected and must not override the
 * pending selection. Quick mode off, stereo, non-interleaved integer input.
 */
static int case_pending_request_rules(void)
{
    static const int expect[6] = { 3, 3, 4, 4, 4, 3 };
    const long nsamples = 6L * SPF;
    unsigned char got[OUT_CAP], ref3[OUT_CAP], ref4[OUT_CAP];
    struct stream s;
    twolame_options *enc, *plain;
    int nref3, nref4, framelen, r;

    nref3 = encode_reference(3, 2, 0, nsamples, ref3, sizeof(ref3));
    nref4 = encode_reference(4, 2, 0, nsamples, ref4, sizeof(ref4));
    TASK_CHECK(nref3 > 0 && nref4 > 0);

    enc = make_enc(2, 0, 3, 0);
    TASK_CHECK(enc != NULL);
    framelen = twolame_get_framelength(enc);
    stream_init(&s, enc, 2, 0, got, sizeof(got));

    TASK_CHECK(stream_feed(&s, SPF) == 0);      /* frame 0: model 3 */
    TASK_CHECK(stream_feed(&s, 600) == 0);      /* frame 1 partially filled */
    TASK_CHECK(twolame_request_psymodel(enc, 4) == 0);
    TASK_CHECK(twolame_request_psymodel(enc, 3) == 0);  /* last one wins */
    TASK_CHECK(stream_feed(&s, SPF - 600) == 0);        /* frame 1: model 3 */
    TASK_CHECK(stream_feed(&s, 100) == 0);      /* frame 2 partially filled */
    TASK_CHECK(twolame_request_psymodel(enc, 4) == 0);
    TASK_CHECK(twolame_request_psymodel(enc, 7) != 0);  /* invalid: ignored */
    TASK_CHECK(twolame_request_psymodel(enc, -1) != 0); /* invalid: ignored */
    TASK_CHECK(twolame_request_psymodel(enc, 0) != 0);  /* invalid: ignored */
    TASK_CHECK(stream_feed(&s, SPF - 100) == 0);        /* frame 2: model 4 */
    TASK_CHECK(twolame_get_psymodel(enc) == 4);         /* switch took effect */
    TASK_CHECK(stream_feed(&s, 2 * SPF) == 0);  /* frames 3,4: model 4 */
    TASK_CHECK(stream_feed(&s, 500) == 0);      /* frame 5 partially filled */
    TASK_CHECK(twolame_request_psymodel(enc, 3) == 0);
    TASK_CHECK(stream_feed(&s, SPF - 500) == 0);        /* frame 5: model 3 */
    TASK_CHECK(s.pos == nsamples);
    r = twolame_encode_flush(enc, got + s.used, (int) sizeof(got) - s.used);
    TASK_CHECK(r == 0);                         /* nothing left to flush */
    TASK_CHECK(s.used == 6 * framelen);
    TASK_CHECK(frames_match(got, ref3, ref4, expect, 6, framelen));
    twolame_close(&enc);

    /* Requests are rejected when switching mode is not enabled */
    plain = make_enc(2, 0, 0, 3);
    TASK_CHECK(plain != NULL);
    TASK_CHECK(twolame_get_psymodel_switch(plain) == 0);
    TASK_CHECK(twolame_request_psymodel(plain, 4) != 0);
    twolame_close(&plain);
    return 0;
}


/*
 * Mono, non-interleaved integer input fed in odd slices smaller than one
 * frame. The chunked switched stream must match the one-shot fixed-model
 * reference streams frame by frame. Quick mode off.
 */
static int case_chunked_noninterleaved_mono(void)
{
    static const int expect[8] = { 4, 3, 3, 4, 4, 4, 4, 4 };
    const long nsamples = 7L * SPF + 511;       /* last frame comes from flush */
    unsigned char got[OUT_CAP], ref3[OUT_CAP], ref4[OUT_CAP];
    struct stream s;
    twolame_options *enc;
    int nref3, nref4, framelen;

    nref3 = encode_reference(3, 1, 0, nsamples, ref3, sizeof(ref3));
    nref4 = encode_reference(4, 1, 0, nsamples, ref4, sizeof(ref4));
    TASK_CHECK(nref3 > 0 && nref4 > 0);
    TASK_CHECK(nref3 == nref4);
    TASK_CHECK(memcmp(ref3, ref4, nref3) != 0);

    enc = make_enc(1, 0, 4, 0);
    TASK_CHECK(enc != NULL);
    TASK_CHECK(twolame_get_psymodel_switch(enc) == 4);
    framelen = twolame_get_framelength(enc);
    TASK_CHECK(nref3 == 8 * framelen);

    stream_init(&s, enc, 1, 0, got, sizeof(got));
    TASK_CHECK(stream_feed(&s, SPF - 1) == 0);  /* frame 0 one sample short */
    TASK_CHECK(stream_feed(&s, 1) == 0);        /* frame 0: model 4 */
    TASK_CHECK(stream_feed(&s, 640) == 0);      /* frame 1 partially filled */
    TASK_CHECK(twolame_request_psymodel(enc, 3) == 0);
    TASK_CHECK(stream_feed(&s, SPF - 640) == 0);        /* frame 1: model 3 */
    TASK_CHECK(stream_feed(&s, SPF) == 0);      /* frame 2: model 3 */
    TASK_CHECK(stream_feed(&s, 200) == 0);      /* frame 3 partially filled */
    TASK_CHECK(twolame_request_psymodel(enc, 4) == 0);
    TASK_CHECK(stream_feed(&s, (int) (nsamples - s.pos)) == 0); /* frames 3-6 */
    TASK_CHECK(stream_flush(&s) == 0);          /* frame 7 from zero padding */
    TASK_CHECK(s.used == 8 * framelen);
    TASK_CHECK(frames_match(got, ref3, ref4, expect, 8, framelen));
    twolame_close(&enc);
    return 0;
}


/*
 * Quick mode on (quickcount 4): both models follow the analysis cadence of
 * the same absolute frame numbers and reuse their own caches in between.
 * A switch requested while a non-analysis frame is pending only takes
 * effect on the next analysed frame; the zero-padded tail frame from flush
 * follows the same rule. Stereo, interleaved integer input.
 */
static int case_quick_mode_cadence_and_tail(void)
{
    /* frames 3 and 7 are analysed (psycount 4 and 8); frame 10 is the
       non-analysis tail frame produced by flush */
    static const int expect[11] = { 3, 3, 3, 4, 4, 4, 4, 3, 3, 3, 3 };
    const long nsamples = 10L * SPF + 300;
    unsigned char got[OUT_CAP], ref3[OUT_CAP], ref4[OUT_CAP];
    struct stream s;
    twolame_options *enc;
    int nref3, nref4, framelen;

    nref3 = encode_reference(3, 2, 4, nsamples, ref3, sizeof(ref3));
    nref4 = encode_reference(4, 2, 4, nsamples, ref4, sizeof(ref4));
    TASK_CHECK(nref3 > 0 && nref4 > 0);
    TASK_CHECK(nref3 == nref4);
    TASK_CHECK(memcmp(ref3, ref4, nref3) != 0);

    enc = make_enc(2, 4, 3, 0);
    TASK_CHECK(enc != NULL);
    framelen = twolame_get_framelength(enc);
    TASK_CHECK(nref3 == 11 * framelen);

    stream_init(&s, enc, 2, 1, got, sizeof(got));
    TASK_CHECK(stream_feed(&s, SPF) == 0);      /* frame 0: non-analysis, model 3 */
    TASK_CHECK(stream_feed(&s, 400) == 0);      /* frame 1 partially filled */
    TASK_CHECK(twolame_request_psymodel(enc, 4) == 0);
    TASK_CHECK(stream_feed(&s, SPF - 400) == 0);        /* frame 1: not analysed, still 3 */
    TASK_CHECK(stream_feed(&s, SPF) == 0);      /* frame 2: not analysed, still 3 */
    TASK_CHECK(stream_feed(&s, SPF) == 0);      /* frame 3: analysed, switches to 4 */
    TASK_CHECK(twolame_get_psymodel(enc) == 4);
    TASK_CHECK(stream_feed(&s, 500) == 0);      /* frame 4 partially filled */
    TASK_CHECK(twolame_request_psymodel(enc, 3) == 0);
    TASK_CHECK(stream_feed(&s, SPF - 500) == 0);        /* frame 4: model 4 cache */
    TASK_CHECK(stream_feed(&s, 2 * SPF) == 0);  /* frames 5,6: model 4 cache */
    TASK_CHECK(stream_feed(&s, SPF) == 0);      /* frame 7: analysed, switches to 3 */
    TASK_CHECK(twolame_get_psymodel(enc) == 3);
    TASK_CHECK(stream_feed(&s, 900) == 0);      /* frame 8 partially filled */
    TASK_CHECK(twolame_request_psymodel(enc, 4) == 0);
    TASK_CHECK(twolame_request_psymodel(enc, 9) != 0);  /* invalid: 4 stays pending */
    TASK_CHECK(stream_feed(&s, SPF - 900) == 0);        /* frame 8: model 3 cache */
    TASK_CHECK(stream_feed(&s, SPF) == 0);      /* frame 9: model 3 cache */
    TASK_CHECK(stream_feed(&s, 300) == 0);      /* tail partially filled */
    TASK_CHECK(stream_flush(&s) == 0);          /* frame 10: non-analysis tail */
    TASK_CHECK(s.used == 11 * framelen);
    /* the pending request never took effect: no further analysed frame */
    TASK_CHECK(twolame_get_psymodel(enc) == 3);
    TASK_CHECK(frames_match(got, ref3, ref4, expect, 11, framelen));
    twolame_close(&enc);
    return 0;
}


/*
 * Quick mode off: cross-check the switching mode against the original
 * fixed mode. With no requests the stream must be byte-identical to the
 * original fixed-model stream; with requests every frame must match the
 * same-numbered frame of the corresponding original fixed-model stream.
 * Both public integer input paths must produce the same stream.
 */
static int case_original_fixed_mode_crosscheck(void)
{
    static const int expect[7] = { 3, 3, 4, 4, 3, 3, 3 };
    const long nsamples = 6L * SPF + 128;
    unsigned char ref3[OUT_CAP], ref4[OUT_CAP];
    unsigned char stay3[OUT_CAP], stay4[OUT_CAP];
    unsigned char swi[OUT_CAP], swp[OUT_CAP];
    struct stream s;
    twolame_options *enc;
    int nref3, nref4, nstay3, nstay4, framelen;

    /* References from the original fixed mode (no switching API involved) */
    nref3 = encode_reference(3, 2, 0, nsamples, ref3, sizeof(ref3));
    nref4 = encode_reference(4, 2, 0, nsamples, ref4, sizeof(ref4));
    TASK_CHECK(nref3 > 0 && nref4 > 0);
    TASK_CHECK(nref3 == nref4);

    /* Switching enabled but never requested: identical to fixed model 3 */
    enc = make_enc(2, 0, 3, 0);
    TASK_CHECK(enc != NULL);
    framelen = twolame_get_framelength(enc);
    stream_init(&s, enc, 2, 1, stay3, sizeof(stay3));
    TASK_CHECK(stream_feed(&s, (int) nsamples) == 0);
    TASK_CHECK(stream_flush(&s) == 0);
    nstay3 = s.used;
    twolame_close(&enc);
    TASK_CHECK(nstay3 == nref3);
    TASK_CHECK(memcmp(stay3, ref3, nref3) == 0);

    /* Same, starting from model 4 */
    enc = make_enc(2, 0, 4, 0);
    TASK_CHECK(enc != NULL);
    stream_init(&s, enc, 2, 1, stay4, sizeof(stay4));
    TASK_CHECK(stream_feed(&s, (int) nsamples) == 0);
    TASK_CHECK(stream_flush(&s) == 0);
    nstay4 = s.used;
    twolame_close(&enc);
    TASK_CHECK(nstay4 == nref4);
    TASK_CHECK(memcmp(stay4, ref4, nref4) == 0);

    /* Switching stream via the interleaved input path */
    enc = make_enc(2, 0, 3, 0);
    TASK_CHECK(enc != NULL);
    stream_init(&s, enc, 2, 1, swi, sizeof(swi));
    TASK_CHECK(stream_feed(&s, 2 * SPF) == 0);  /* frames 0,1: model 3 */
    TASK_CHECK(stream_feed(&s, 250) == 0);      /* frame 2 partially filled */
    TASK_CHECK(twolame_request_psymodel(enc, 4) == 0);
    TASK_CHECK(stream_feed(&s, 2 * SPF - 250) == 0);    /* frames 2,3: model 4 */
    TASK_CHECK(stream_feed(&s, 77) == 0);       /* frame 4 partially filled */
    TASK_CHECK(twolame_request_psymodel(enc, 3) == 0);
    TASK_CHECK(stream_feed(&s, (int) (nsamples - s.pos)) == 0); /* frames 4,5 */
    TASK_CHECK(stream_flush(&s) == 0);          /* frame 6 from zero padding */
    TASK_CHECK(s.used == 7 * framelen);
    TASK_CHECK(frames_match(swi, ref3, ref4, expect, 7, framelen));
    twolame_close(&enc);

    /* Same schedule via the non-interleaved input path: identical bytes */
    enc = make_enc(2, 0, 3, 0);
    TASK_CHECK(enc != NULL);
    stream_init(&s, enc, 2, 0, swp, sizeof(swp));
    TASK_CHECK(stream_feed(&s, 2 * SPF) == 0);
    TASK_CHECK(stream_feed(&s, 250) == 0);
    TASK_CHECK(twolame_request_psymodel(enc, 4) == 0);
    TASK_CHECK(stream_feed(&s, 2 * SPF - 250) == 0);
    TASK_CHECK(stream_feed(&s, 77) == 0);
    TASK_CHECK(twolame_request_psymodel(enc, 3) == 0);
    TASK_CHECK(stream_feed(&s, (int) (nsamples - s.pos)) == 0);
    TASK_CHECK(stream_flush(&s) == 0);
    TASK_CHECK(s.used == 7 * framelen);
    TASK_CHECK(memcmp(swi, swp, s.used) == 0);
    twolame_close(&enc);
    return 0;
}


/*
 * Switching mode is optional and restricted to fixed samplerate, fixed CBR,
 * mono/stereo encoding with models 3 and 4. Invalid configurations and
 * invalid requests are rejected without disturbing the encoder.
 */
static int case_config_restrictions(void)
{
    twolame_options *enc;
    unsigned char out[OUT_CAP];
    short pcm[2 * SPF];
    int i;

    for (i = 0; i < 2 * SPF; i++)
        pcm[i] = gen_sample(i, i & 1);

    /* set/get semantics on a fresh encoder */
    enc = twolame_init();
    TASK_CHECK(enc != NULL);
    TASK_CHECK(twolame_get_psymodel_switch(enc) == 0);  /* disabled by default */
    TASK_CHECK(twolame_set_psymodel_switch(enc, 3) == 0);
    TASK_CHECK(twolame_get_psymodel_switch(enc) == 3);
    TASK_CHECK(twolame_get_psymodel(enc) == 3);         /* preferred model */
    TASK_CHECK(twolame_set_psymodel_switch(enc, 4) == 0);
    TASK_CHECK(twolame_get_psymodel_switch(enc) == 4);
    TASK_CHECK(twolame_set_psymodel_switch(enc, 2) != 0);       /* only 3/4 */
    TASK_CHECK(twolame_set_psymodel_switch(enc, 1) != 0);
    TASK_CHECK(twolame_get_psymodel_switch(enc) == 4);  /* unchanged */
    TASK_CHECK(twolame_set_psymodel_switch(enc, 0) == 0);       /* disable */
    TASK_CHECK(twolame_get_psymodel_switch(enc) == 0);
    TASK_CHECK(twolame_request_psymodel(enc, 3) != 0);  /* not enabled */
    twolame_close(&enc);

    /* VBR is rejected when switching is enabled */
    enc = twolame_init();
    TASK_CHECK(enc != NULL);
    twolame_set_num_channels(enc, 2);
    twolame_set_in_samplerate(enc, SAMPLERATE);
    twolame_set_bitrate(enc, BITRATE);
    twolame_set_mode(enc, TWOLAME_STEREO);
    twolame_set_verbosity(enc, 0);
    twolame_set_VBR(enc, 1);
    TASK_CHECK(twolame_set_psymodel_switch(enc, 3) == 0);
    TASK_CHECK(twolame_init_params(enc) != 0);
    twolame_close(&enc);

    /* joint stereo is rejected when switching is enabled */
    enc = twolame_init();
    TASK_CHECK(enc != NULL);
    twolame_set_num_channels(enc, 2);
    twolame_set_in_samplerate(enc, SAMPLERATE);
    twolame_set_bitrate(enc, BITRATE);
    twolame_set_mode(enc, TWOLAME_JOINT_STEREO);
    twolame_set_verbosity(enc, 0);
    TASK_CHECK(twolame_set_psymodel_switch(enc, 4) == 0);
    TASK_CHECK(twolame_init_params(enc) != 0);
    twolame_close(&enc);

    /* freeformat is rejected when switching is enabled */
    enc = twolame_init();
    TASK_CHECK(enc != NULL);
    twolame_set_num_channels(enc, 2);
    twolame_set_in_samplerate(enc, SAMPLERATE);
    twolame_set_bitrate(enc, BITRATE);
    twolame_set_mode(enc, TWOLAME_STEREO);
    twolame_set_freeformat(enc, 1);
    twolame_set_verbosity(enc, 0);
    TASK_CHECK(twolame_set_psymodel_switch(enc, 3) == 0);
    TASK_CHECK(twolame_init_params(enc) != 0);
    twolame_close(&enc);

    /* mono and stereo fixed CBR are accepted and still encode fine */
    enc = make_enc(1, 0, 3, 0);
    TASK_CHECK(enc != NULL);
    TASK_CHECK(twolame_encode_buffer_interleaved(enc, pcm, SPF, out, sizeof(out)) ==
               twolame_get_framelength(enc));
    twolame_close(&enc);

    enc = make_enc(2, 0, 4, 0);
    TASK_CHECK(enc != NULL);
    TASK_CHECK(twolame_encode_buffer_interleaved(enc, pcm, SPF, out, sizeof(out)) ==
               twolame_get_framelength(enc));
    twolame_close(&enc);

    /* the original fixed mode keeps working untouched */
    enc = make_enc(2, 0, 0, 3);
    TASK_CHECK(enc != NULL);
    TASK_CHECK(twolame_encode_buffer_interleaved(enc, pcm, SPF, out, sizeof(out)) ==
               twolame_get_framelength(enc));
    twolame_close(&enc);
    return 0;
}


const struct task_case task_cases[] = {
    { "model_switch", "interleaved_switch_frames", case_interleaved_switch_frames },
    { "model_switch", "pending_request_rules", case_pending_request_rules },
    { "streaming", "chunked_noninterleaved_mono", case_chunked_noninterleaved_mono },
    { "streaming", "quick_mode_cadence_and_tail", case_quick_mode_cadence_and_tail },
    { "compatibility", "original_fixed_mode_crosscheck", case_original_fixed_mode_crosscheck },
    { "compatibility", "config_restrictions", case_config_restrictions },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
