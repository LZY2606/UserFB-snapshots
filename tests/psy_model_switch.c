/*
 *  Executable tests for on-demand switching between psychoacoustic
 *  models 3 and 4.
 *
 *  Registered through task_support/check.h; this file provides no main().
 *  Every case returns 0 on success and uses TASK_CHECK for assertions.
 *
 *  Reference streams are produced under identical fixed-CBR settings:
 *    - "always 3" and "always 4" streams driven through the same switching
 *      machinery (same analysis cadence, including quick mode), and
 *    - plain fixed-model encoders, which must match those references byte
 *      for byte when quick mode is off.
 *  A switching stream's frame N must equal frame N of the reference of the
 *  model that was active for frame N.
 */

#include <twolame.h>
#include <string.h>
#include <stdlib.h>

#include "check.h"

#define SAMPLES_PER_FRAME 1152
#define SAMPLE_RATE 48000
#define STEREO_BITRATE 192
#define MONO_BITRATE 96
#define STEREO_FRAME_BYTES 576   /* 144 * 192000 / 48000 */
#define MONO_FRAME_BYTES 288     /* 144 * 96000  / 48000 */
#define TOTAL_SAMPLES (7 * SAMPLES_PER_FRAME + 257)   /* 8321 -> 8 frames */
#define FRAME_COUNT 8

/* Switching plan exercising both models, including the zero-padded
   final flush frame (frame 7). */
static const int switch_plan[FRAME_COUNT] = { 3, 3, 4, 4, 3, 4, 4, 3 };

/* Plan whose change points land on quick-mode analysis frames only. */
static const int quick_plan[FRAME_COUNT] = { 3, 3, 3, 4, 4, 4, 3, 3 };

/* Same idea for quick count 4, whose analysis frames are 0 and 4: the plan
   is constant inside each cadence group so the per-frame requests produce
   exactly this effective selection. */
static const int quick4_plan[FRAME_COUNT] = { 3, 3, 3, 3, 4, 4, 4, 4 };

/* Sub-1152-sample fragments; frame boundaries therefore always fall in the
   middle of a fragment (or across several fragments that emit nothing). */
static const int frag_chunks[] = {
    300, 513, 339, 700, 257, 1000, 640,
    300, 513, 339, 700, 257, 1000, 640,
    300, 513, 10
};

/* Whole-frame feeds plus the 257-sample tail; the tail emits nothing on its
   own and is completed into a frame by twolame_encode_flush(). */
static const int frame_chunks[] = {
    SAMPLES_PER_FRAME, SAMPLES_PER_FRAME, SAMPLES_PER_FRAME,
    SAMPLES_PER_FRAME, SAMPLES_PER_FRAME, SAMPLES_PER_FRAME,
    SAMPLES_PER_FRAME, 257
};

struct stream {
    unsigned char data[16384];
    size_t len;
    int frames;
};

static short left_sample(int i)
{
    return (short) (((i * 443 + (i / SAMPLES_PER_FRAME) * 57) % 28000) - 14000);
}

static short right_sample(int i)
{
    if (i % 63 < (i / SAMPLES_PER_FRAME) * 7)
        return 15000;
    return (short) ((i * 911) % 18000 - 9000);
}

static void build_pcm(short *left, short *right, short *mix, int channels)
{
    int i;
    for (i = 0; i < TOTAL_SAMPLES; i++) {
        left[i] = left_sample(i);
        if (channels == 2) {
            right[i] = right_sample(i);
            mix[2 * i] = left[i];
            mix[2 * i + 1] = right[i];
        } else {
            mix[i] = left[i];
        }
    }
}

/* Create a fixed sample rate, fixed CBR mono/stereo encoder. */
static twolame_options *make_encoder(int channels, int model, int switching,
                                     int quick, int quickcount)
{
    twolame_options *enc = twolame_init();
    if (enc == NULL)
        return NULL;
    if (twolame_set_num_channels(enc, channels) != 0)
        goto fail;
    if (twolame_set_in_samplerate(enc, SAMPLE_RATE) != 0)
        goto fail;
    if (twolame_set_out_samplerate(enc, SAMPLE_RATE) != 0)
        goto fail;
    if (twolame_set_mode(enc, channels == 2 ? TWOLAME_STEREO : TWOLAME_MONO) != 0)
        goto fail;
    if (twolame_set_bitrate(enc, channels == 2 ? STEREO_BITRATE : MONO_BITRATE) != 0)
        goto fail;
    if (twolame_set_psymodel(enc, model) != 0)
        goto fail;
    if (switching && twolame_set_psy_model_switch(enc, TRUE) != 0)
        goto fail;
    if (quick && twolame_set_quick_mode(enc, TRUE) != 0)
        goto fail;
    if (quick && twolame_set_quick_count(enc, quickcount) != 0)
        goto fail;
    if (twolame_set_verbosity(enc, 0) != 0)
        goto fail;
    if (twolame_init_params(enc) != 0)
        goto fail;
    return enc;

fail:
    twolame_close(&enc);
    return NULL;
}

/* Generic streaming driver: feeds PCM in the given fragments (interleaved or
   not), queues plan[next_frame] before each fragment while switching, and
   finishes with twolame_encode_flush(). A NULL plan means no model requests
   (plain fixed-model encoder). */
static int drive_encoder(twolame_options *enc, int channels, int interleaved,
                         const short *left, const short *right, const short *mix,
                         const int *chunks, size_t nchunks,
                         const int *plan, struct stream *out)
{
    int pos = 0;
    int flen = twolame_get_framelength(enc);
    size_t ci;

    out->len = 0;
    out->frames = 0;

    for (ci = 0; ci < nchunks; ci++) {
        int c = chunks[ci];
        int n;

        if (pos + c > TOTAL_SAMPLES)
            c = TOTAL_SAMPLES - pos;
        if (c <= 0)
            continue;

        if (plan != NULL && twolame_get_psy_model_switch(enc)) {
            if (twolame_set_next_psy_model(enc, plan[out->frames]) != 0)
                return -1;
        }

        if (interleaved) {
            n = twolame_encode_buffer_interleaved(enc, mix + pos * channels, c,
                                                  out->data + out->len,
                                                  (int) sizeof(out->data) - (int) out->len);
        } else if (channels == 2) {
            n = twolame_encode_buffer(enc, left + pos, right + pos, c,
                                      out->data + out->len,
                                      (int) sizeof(out->data) - (int) out->len);
        } else {
            n = twolame_encode_buffer(enc, left + pos, NULL, c,
                                      out->data + out->len,
                                      (int) sizeof(out->data) - (int) out->len);
        }
        if (n < 0)
            return -2;
        if (n > 0) {
            if (n != flen)
                return -3;
            out->len += (size_t) n;
            out->frames++;
        }
        pos += c;
    }

    if (pos != TOTAL_SAMPLES)
        return -4;

    if (plan != NULL && twolame_get_psy_model_switch(enc)) {
        if (twolame_set_next_psy_model(enc, plan[out->frames]) != 0)
            return -5;
    }
    int n = twolame_encode_flush(enc, out->data + out->len,
                                 (int) sizeof(out->data) - (int) out->len);
    if (n < 0)
        return -6;
    if (n > 0) {
        if (n != flen)
            return -7;
        out->len += (size_t) n;
        out->frames++;
    }
    return 0;
}

static int frame_matches(const struct stream *got, const struct stream *ref,
                         int frame, int flen)
{
    return got->len >= (size_t) ((frame + 1) * flen)
           && ref->len >= (size_t) ((frame + 1) * flen)
           && memcmp(got->data + frame * flen, ref->data + frame * flen, flen) == 0;
}

static int frame_headers_valid(const struct stream *s, int flen)
{
    int f;
    for (f = 0; f < s->frames; f++) {
        const unsigned char *p = s->data + f * flen;
        if (p[0] != 0xff || (p[1] & 0xe0) != 0xe0)
            return 0;
    }
    return 1;
}

/* Every actual frame of the switching stream must equal the same-numbered
   frame of the reference belonging to the model active for that frame. */
static int check_plan_against_refs(const struct stream *got, const int *plan,
                                   const struct stream *ref3, const struct stream *ref4,
                                   int flen)
{
    int f;
    if (got->frames != FRAME_COUNT)
        return 0;
    for (f = 0; f < FRAME_COUNT; f++) {
        const struct stream *ref = (plan[f] == 3) ? ref3 : ref4;
        if (!frame_matches(got, ref, f, flen))
            return 0;
    }
    return 1;
}

static int constant_plan(int model, int *plan)
{
    int f;
    for (f = 0; f < FRAME_COUNT; f++)
        plan[f] = model;
    return 0;
}

/*****************************************************************************
 * model_switch group
 *****************************************************************************/

/* Full analysis (quick mode off), stereo, frame-aligned feeding: the
   switching stream matches the always-3 / always-4 references frame by
   frame, and those references are byte-identical to the plain fixed-model
   encoders. */
static int case_switch_full_analysis_stereo(void)
{
    short left[TOTAL_SAMPLES], right[TOTAL_SAMPLES], mix[2 * TOTAL_SAMPLES];
    int plan3[FRAME_COUNT], plan4[FRAME_COUNT];
    struct stream sw, ref3, ref4, plain3, plain4;
    twolame_options *e_sw, *e_r3, *e_r4, *e_p3, *e_p4;
    int f;

    build_pcm(left, right, mix, 2);
    constant_plan(3, plan3);
    constant_plan(4, plan4);

    e_sw = make_encoder(2, 3, 1, 0, 10);
    e_r3 = make_encoder(2, 3, 1, 0, 10);
    e_r4 = make_encoder(2, 4, 1, 0, 10);
    e_p3 = make_encoder(2, 3, 0, 0, 10);
    e_p4 = make_encoder(2, 4, 0, 0, 10);
    TASK_CHECK(e_sw && e_r3 && e_r4 && e_p3 && e_p4);

    TASK_CHECK(drive_encoder(e_sw, 2, 0, left, right, mix,
                             frame_chunks, sizeof(frame_chunks) / sizeof(int),
                             switch_plan, &sw) == 0);
    TASK_CHECK(drive_encoder(e_r3, 2, 0, left, right, mix,
                             frame_chunks, sizeof(frame_chunks) / sizeof(int),
                             plan3, &ref3) == 0);
    TASK_CHECK(drive_encoder(e_r4, 2, 0, left, right, mix,
                             frame_chunks, sizeof(frame_chunks) / sizeof(int),
                             plan4, &ref4) == 0);
    TASK_CHECK(drive_encoder(e_p3, 2, 0, left, right, mix,
                             frame_chunks, sizeof(frame_chunks) / sizeof(int),
                             NULL, &plain3) == 0);
    TASK_CHECK(drive_encoder(e_p4, 2, 0, left, right, mix,
                             frame_chunks, sizeof(frame_chunks) / sizeof(int),
                             NULL, &plain4) == 0);

    TASK_CHECK(sw.frames == FRAME_COUNT && sw.len == FRAME_COUNT * STEREO_FRAME_BYTES);
    TASK_CHECK(ref3.frames == FRAME_COUNT && ref4.frames == FRAME_COUNT);
    TASK_CHECK(plain3.frames == FRAME_COUNT && plain4.frames == FRAME_COUNT);
    TASK_CHECK(frame_headers_valid(&sw, STEREO_FRAME_BYTES));

    TASK_CHECK(check_plan_against_refs(&sw, switch_plan, &ref3, &ref4, STEREO_FRAME_BYTES));

    /* With quick mode off the switcher's constant streams are the original
       fixed-model streams, byte for byte at every frame number. */
    for (f = 0; f < FRAME_COUNT; f++) {
        TASK_CHECK(frame_matches(&ref3, &plain3, f, STEREO_FRAME_BYTES));
        TASK_CHECK(frame_matches(&ref4, &plain4, f, STEREO_FRAME_BYTES));
    }
    /* The two models really are different analyses. */
    TASK_CHECK(memcmp(ref3.data, ref4.data, ref3.len) != 0);

    twolame_close(&e_sw);
    twolame_close(&e_r3);
    twolame_close(&e_r4);
    twolame_close(&e_p3);
    twolame_close(&e_p4);
    return 0;
}

/* Request precedence: illegal model numbers never overwrite a pending legal
   request, and two legal requests on the same pending frame take the last
   one. The resulting stream still follows switch_plan exactly. */
static int case_request_precedence_and_rejection(void)
{
    short left[TOTAL_SAMPLES], right[TOTAL_SAMPLES], mix[2 * TOTAL_SAMPLES];
    int plan3[FRAME_COUNT], plan4[FRAME_COUNT];
    struct stream got, ref3, ref4;
    twolame_options *enc, *e_r3, *e_r4;
    int f, pos, rc;

    build_pcm(left, right, mix, 2);
    constant_plan(3, plan3);
    constant_plan(4, plan4);

    enc = make_encoder(2, 3, 1, 0, 10);
    e_r3 = make_encoder(2, 3, 1, 0, 10);
    e_r4 = make_encoder(2, 4, 1, 0, 10);
    TASK_CHECK(enc && e_r3 && e_r4);
    TASK_CHECK(drive_encoder(e_r3, 2, 0, left, right, mix,
                             frame_chunks, sizeof(frame_chunks) / sizeof(int),
                             plan3, &ref3) == 0);
    TASK_CHECK(drive_encoder(e_r4, 2, 0, left, right, mix,
                             frame_chunks, sizeof(frame_chunks) / sizeof(int),
                             plan4, &ref4) == 0);

    got.len = 0;
    got.frames = 0;

    /* Frame 0: illegal requests first, then two legal ones; last legal (3)
       must win. */
    TASK_CHECK(twolame_set_next_psy_model(enc, 5) != 0);
    TASK_CHECK(twolame_set_next_psy_model(enc, 2) != 0);
    TASK_CHECK(twolame_set_next_psy_model(enc, -1) != 0);
    TASK_CHECK(twolame_set_next_psy_model(enc, 4) == 0);
    TASK_CHECK(twolame_set_next_psy_model(enc, 3) == 0);

    pos = 0;
    for (f = 0; f < FRAME_COUNT - 1; f++) {
        rc = twolame_encode_buffer(enc, left + pos, right + pos, SAMPLES_PER_FRAME,
                                   got.data + got.len,
                                   (int) sizeof(got.data) - (int) got.len);
        TASK_CHECK(rc == STEREO_FRAME_BYTES);
        got.len += (size_t) rc;
        got.frames++;
        pos += SAMPLES_PER_FRAME;

        TASK_CHECK(twolame_get_active_psy_model(enc) == switch_plan[f]);
        if (f == 1) {
            /* Two legal requests for the same pending frame: last wins. */
            TASK_CHECK(twolame_set_next_psy_model(enc, 3) == 0);
            TASK_CHECK(twolame_set_next_psy_model(enc, 4) == 0);
        } else if (f == 2) {
            /* A legal request for frame 3 followed by an illegal one: the
               illegal request must not replace the queued legal one. */
            TASK_CHECK(twolame_set_next_psy_model(enc, switch_plan[f + 1]) == 0);
            TASK_CHECK(twolame_set_next_psy_model(enc, 99) != 0);
        } else {
            TASK_CHECK(twolame_set_next_psy_model(enc, switch_plan[f + 1]) == 0);
        }
    }

    /* Flush frame: the request queued for frame 7 above must survive an
       illegal request made on the same pending frame. Feed the 257-sample
       tail first (it emits nothing on its own), then flush. */
    TASK_CHECK(twolame_set_next_psy_model(enc, 2) != 0);
    rc = twolame_encode_buffer(enc, left + pos, right + pos, TOTAL_SAMPLES - pos,
                               got.data + got.len,
                               (int) sizeof(got.data) - (int) got.len);
    TASK_CHECK(rc == 0);
    rc = twolame_encode_flush(enc, got.data + got.len,
                              (int) sizeof(got.data) - (int) got.len);
    TASK_CHECK(rc == STEREO_FRAME_BYTES);
    got.len += (size_t) rc;
    got.frames++;
    TASK_CHECK(twolame_get_active_psy_model(enc) == switch_plan[7]);

    TASK_CHECK(got.frames == FRAME_COUNT);
    TASK_CHECK(check_plan_against_refs(&got, switch_plan, &ref3, &ref4, STEREO_FRAME_BYTES));

    twolame_close(&enc);
    twolame_close(&e_r3);
    twolame_close(&e_r4);
    return 0;
}

/* Quick mode: analyses at frames 0, 3, 6; other frames reuse the active
   model's own cached SMR. Both models share the cadence, and a request made
   on a non-analysis frame waits until the next analysis. The first frame
   already carries a real prediction for the preferred model. */
static int case_quick_mode_cadence_and_caches(void)
{
    short left[TOTAL_SAMPLES], right[TOTAL_SAMPLES], mix[2 * TOTAL_SAMPLES];
    int plan3[FRAME_COUNT], plan4[FRAME_COUNT];
    struct stream got, ref3, ref4;
    twolame_options *enc, *e_r3, *e_r4;
    int f, pos, rc;

    build_pcm(left, right, mix, 2);
    constant_plan(3, plan3);
    constant_plan(4, plan4);

    enc = make_encoder(2, 3, 1, 1, 3);
    e_r3 = make_encoder(2, 3, 1, 1, 3);
    e_r4 = make_encoder(2, 4, 1, 1, 3);
    TASK_CHECK(enc && e_r3 && e_r4);

    TASK_CHECK(drive_encoder(e_r3, 2, 0, left, right, mix,
                             frame_chunks, sizeof(frame_chunks) / sizeof(int),
                             plan3, &ref3) == 0);
    TASK_CHECK(drive_encoder(e_r4, 2, 0, left, right, mix,
                             frame_chunks, sizeof(frame_chunks) / sizeof(int),
                             plan4, &ref4) == 0);

    got.len = 0;
    got.frames = 0;
    pos = 0;

    /* Frame 0 is analysed: preferred model 3 must already be live. */
    TASK_CHECK(twolame_set_next_psy_model(enc, 3) == 0);
    for (f = 0; f < FRAME_COUNT - 1; f++) {
        if (f == 2) {
            /* Next frame (3) is an analysis frame: switch to model 4. */
            TASK_CHECK(twolame_set_next_psy_model(enc, 4) == 0);
        }
        if (f == 4) {
            /* Frame 4 is a non-analysis frame: the request for model 3 must
               stay pending until the frame 6 analysis. */
            TASK_CHECK(twolame_set_next_psy_model(enc, 3) == 0);
        }
        rc = twolame_encode_buffer(enc, left + pos, right + pos, SAMPLES_PER_FRAME,
                                   got.data + got.len,
                                   (int) sizeof(got.data) - (int) got.len);
        TASK_CHECK(rc == STEREO_FRAME_BYTES);
        got.len += (size_t) rc;
        got.frames++;
        pos += SAMPLES_PER_FRAME;

        if (f < 3)
            TASK_CHECK(twolame_get_active_psy_model(enc) == 3);
        else if (f < 6)
            TASK_CHECK(twolame_get_active_psy_model(enc) == 4);
        else
            TASK_CHECK(twolame_get_active_psy_model(enc) == 3);
    }

    /* Frame 7 is the zero-padded flush frame; 7 % 3 != 0, so it reuses the
       cached SMR of the active model. Feed the 257-sample tail first. */
    rc = twolame_encode_buffer(enc, left + pos, right + pos, TOTAL_SAMPLES - pos,
                               got.data + got.len,
                               (int) sizeof(got.data) - (int) got.len);
    TASK_CHECK(rc == 0);
    rc = twolame_encode_flush(enc, got.data + got.len,
                              (int) sizeof(got.data) - (int) got.len);
    TASK_CHECK(rc == STEREO_FRAME_BYTES);
    got.len += (size_t) rc;
    got.frames++;
    TASK_CHECK(twolame_get_active_psy_model(enc) == 3);

    TASK_CHECK(got.frames == FRAME_COUNT);
    TASK_CHECK(check_plan_against_refs(&got, quick_plan, &ref3, &ref4, STEREO_FRAME_BYTES));
    TASK_CHECK(frame_headers_valid(&got, STEREO_FRAME_BYTES));

    twolame_close(&enc);
    twolame_close(&e_r3);
    twolame_close(&e_r4);
    return 0;
}

/* Mono path: independent histories and per-frame selection work with a
   single channel and the mono frame length. */
static int case_switch_mono_full_analysis(void)
{
    short left[TOTAL_SAMPLES], right[1], mix[TOTAL_SAMPLES];
    int plan3[FRAME_COUNT], plan4[FRAME_COUNT];
    struct stream sw, ref3, ref4, plain3;
    twolame_options *e_sw, *e_r3, *e_r4, *e_p3;

    build_pcm(left, right, mix, 1);
    constant_plan(3, plan3);
    constant_plan(4, plan4);

    e_sw = make_encoder(1, 4, 1, 0, 10);   /* preferred model 4 this time */
    e_r3 = make_encoder(1, 3, 1, 0, 10);
    e_r4 = make_encoder(1, 4, 1, 0, 10);
    e_p3 = make_encoder(1, 3, 0, 0, 10);
    TASK_CHECK(e_sw && e_r3 && e_r4 && e_p3);

    TASK_CHECK(drive_encoder(e_sw, 1, 1, left, right, mix,
                             frame_chunks, sizeof(frame_chunks) / sizeof(int),
                             switch_plan, &sw) == 0);
    TASK_CHECK(drive_encoder(e_r3, 1, 1, left, right, mix,
                             frame_chunks, sizeof(frame_chunks) / sizeof(int),
                             plan3, &ref3) == 0);
    TASK_CHECK(drive_encoder(e_r4, 1, 1, left, right, mix,
                             frame_chunks, sizeof(frame_chunks) / sizeof(int),
                             plan4, &ref4) == 0);
    TASK_CHECK(drive_encoder(e_p3, 1, 1, left, right, mix,
                             frame_chunks, sizeof(frame_chunks) / sizeof(int),
                             NULL, &plain3) == 0);

    TASK_CHECK(sw.frames == FRAME_COUNT && sw.len == FRAME_COUNT * MONO_FRAME_BYTES);
    TASK_CHECK(check_plan_against_refs(&sw, switch_plan, &ref3, &ref4, MONO_FRAME_BYTES));
    TASK_CHECK(frame_matches(&ref3, &plain3, 0, MONO_FRAME_BYTES));
    TASK_CHECK(frame_matches(&ref3, &plain3, FRAME_COUNT - 1, MONO_FRAME_BYTES));
    TASK_CHECK(frame_headers_valid(&sw, MONO_FRAME_BYTES));

    twolame_close(&e_sw);
    twolame_close(&e_r3);
    twolame_close(&e_r4);
    twolame_close(&e_p3);
    return 0;
}

/*****************************************************************************
 * streaming group
 *****************************************************************************/

/* Stereo non-interleaved input delivered entirely in sub-1152 fragments, so
   1152-sample frame boundaries always fall inside a fragment or across
   several empty-return calls. Output must be independent of fragmentation. */
static int case_streaming_split_non_interleaved(void)
{
    short left[TOTAL_SAMPLES], right[TOTAL_SAMPLES], mix[2 * TOTAL_SAMPLES];
    int plan3[FRAME_COUNT], plan4[FRAME_COUNT];
    struct stream sw, ref3, ref4;
    twolame_options *e_sw, *e_r3, *e_r4;
    size_t i;

    for (i = 0; i < sizeof(frag_chunks) / sizeof(frag_chunks[0]); i++)
        TASK_CHECK(frag_chunks[i] < SAMPLES_PER_FRAME);

    build_pcm(left, right, mix, 2);
    constant_plan(3, plan3);
    constant_plan(4, plan4);

    e_sw = make_encoder(2, 3, 1, 0, 10);
    e_r3 = make_encoder(2, 3, 1, 0, 10);
    e_r4 = make_encoder(2, 4, 1, 0, 10);
    TASK_CHECK(e_sw && e_r3 && e_r4);

    TASK_CHECK(drive_encoder(e_sw, 2, 0, left, right, mix,
                             frag_chunks, sizeof(frag_chunks) / sizeof(frag_chunks[0]),
                             switch_plan, &sw) == 0);
    TASK_CHECK(drive_encoder(e_r3, 2, 0, left, right, mix,
                             frag_chunks, sizeof(frag_chunks) / sizeof(frag_chunks[0]),
                             plan3, &ref3) == 0);
    TASK_CHECK(drive_encoder(e_r4, 2, 0, left, right, mix,
                             frag_chunks, sizeof(frag_chunks) / sizeof(frag_chunks[0]),
                             plan4, &ref4) == 0);

    TASK_CHECK(sw.frames == FRAME_COUNT && sw.len == FRAME_COUNT * STEREO_FRAME_BYTES);
    TASK_CHECK(check_plan_against_refs(&sw, switch_plan, &ref3, &ref4, STEREO_FRAME_BYTES));
    TASK_CHECK(frame_headers_valid(&sw, STEREO_FRAME_BYTES));

    twolame_close(&e_sw);
    twolame_close(&e_r3);
    twolame_close(&e_r4);
    return 0;
}

/* Stereo interleaved input in sub-1152 fragments with quick mode on: covers
   non-analysis frames and the zero-padded tail frame under fragmentation. */
static int case_streaming_split_interleaved_quick(void)
{
    short left[TOTAL_SAMPLES], right[TOTAL_SAMPLES], mix[2 * TOTAL_SAMPLES];
    int plan3[FRAME_COUNT], plan4[FRAME_COUNT];
    struct stream sw, ref3, ref4;
    twolame_options *e_sw, *e_r3, *e_r4;

    build_pcm(left, right, mix, 2);
    constant_plan(3, plan3);
    constant_plan(4, plan4);

    e_sw = make_encoder(2, 3, 1, 1, 3);
    e_r3 = make_encoder(2, 3, 1, 1, 3);
    e_r4 = make_encoder(2, 4, 1, 1, 3);
    TASK_CHECK(e_sw && e_r3 && e_r4);

    TASK_CHECK(drive_encoder(e_sw, 2, 1, left, right, mix,
                             frag_chunks, sizeof(frag_chunks) / sizeof(frag_chunks[0]),
                             quick_plan, &sw) == 0);
    TASK_CHECK(drive_encoder(e_r3, 2, 1, left, right, mix,
                             frag_chunks, sizeof(frag_chunks) / sizeof(frag_chunks[0]),
                             plan3, &ref3) == 0);
    TASK_CHECK(drive_encoder(e_r4, 2, 1, left, right, mix,
                             frag_chunks, sizeof(frag_chunks) / sizeof(frag_chunks[0]),
                             plan4, &ref4) == 0);

    TASK_CHECK(sw.frames == FRAME_COUNT && sw.len == FRAME_COUNT * STEREO_FRAME_BYTES);
    TASK_CHECK(check_plan_against_refs(&sw, quick_plan, &ref3, &ref4, STEREO_FRAME_BYTES));
    TASK_CHECK(frame_headers_valid(&sw, STEREO_FRAME_BYTES));

    twolame_close(&e_sw);
    twolame_close(&e_r3);
    twolame_close(&e_r4);
    return 0;
}

/* Mono interleaved fragments, ending in a 10-sample fragment that only the
   flush can complete: the tail frame follows the same switching rules. */
static int case_streaming_mono_tail_frame(void)
{
    short left[TOTAL_SAMPLES], right[1], mix[TOTAL_SAMPLES];
    int plan3[FRAME_COUNT], plan4[FRAME_COUNT];
    struct stream sw, ref3, ref4;
    twolame_options *e_sw, *e_r3, *e_r4;

    build_pcm(left, right, mix, 1);
    constant_plan(3, plan3);
    constant_plan(4, plan4);

    e_sw = make_encoder(1, 3, 1, 1, 4);
    e_r3 = make_encoder(1, 3, 1, 1, 4);
    e_r4 = make_encoder(1, 4, 1, 1, 4);
    TASK_CHECK(e_sw && e_r3 && e_r4);

    TASK_CHECK(drive_encoder(e_sw, 1, 1, left, right, mix,
                             frag_chunks, sizeof(frag_chunks) / sizeof(frag_chunks[0]),
                             quick4_plan, &sw) == 0);
    TASK_CHECK(drive_encoder(e_r3, 1, 1, left, right, mix,
                             frag_chunks, sizeof(frag_chunks) / sizeof(frag_chunks[0]),
                             plan3, &ref3) == 0);
    TASK_CHECK(drive_encoder(e_r4, 1, 1, left, right, mix,
                             frag_chunks, sizeof(frag_chunks) / sizeof(frag_chunks[0]),
                             plan4, &ref4) == 0);

    TASK_CHECK(sw.frames == FRAME_COUNT && sw.len == FRAME_COUNT * MONO_FRAME_BYTES);
    TASK_CHECK(check_plan_against_refs(&sw, quick4_plan, &ref3, &ref4, MONO_FRAME_BYTES));
    /* The flush frame (7 % 4 != 0, a non-analysis frame) reuses the cached
       SMR of model 4, which became active at the frame 4 analysis. */
    TASK_CHECK(frame_matches(&sw, &ref4, FRAME_COUNT - 1, MONO_FRAME_BYTES));

    twolame_close(&e_sw);
    twolame_close(&e_r3);
    twolame_close(&e_r4);
    return 0;
}

/* The identical PCM and switching plan must produce byte-identical MP2
   whether fed through the non-interleaved or the interleaved integer API,
   regardless of the sub-1152 fragmentation. */
static int case_streaming_interleaved_equals_split(void)
{
    short left[TOTAL_SAMPLES], right[TOTAL_SAMPLES], mix[2 * TOTAL_SAMPLES];
    struct stream non_inter, inter;
    twolame_options *e_split, *e_inter;

    build_pcm(left, right, mix, 2);

    e_split = make_encoder(2, 3, 1, 0, 10);
    e_inter = make_encoder(2, 3, 1, 0, 10);
    TASK_CHECK(e_split && e_inter);

    TASK_CHECK(drive_encoder(e_split, 2, 0, left, right, mix,
                             frag_chunks, sizeof(frag_chunks) / sizeof(frag_chunks[0]),
                             switch_plan, &non_inter) == 0);
    TASK_CHECK(drive_encoder(e_inter, 2, 1, left, right, mix,
                             frag_chunks, sizeof(frag_chunks) / sizeof(frag_chunks[0]),
                             switch_plan, &inter) == 0);

    TASK_CHECK(non_inter.frames == FRAME_COUNT && inter.frames == FRAME_COUNT);
    TASK_CHECK(non_inter.len == inter.len);
    TASK_CHECK(memcmp(non_inter.data, inter.data, non_inter.len) == 0);

    twolame_close(&e_split);
    twolame_close(&e_inter);
    return 0;
}

/*****************************************************************************
 * compatibility group
 *****************************************************************************/

/* With switching disabled the public API behaves exactly as before, and the
 * fixed-model streams are unchanged relative to the switcher's constant
 * streams in full-analysis mode. */
static int case_fixed_mode_unchanged(void)
{
    short left[TOTAL_SAMPLES], right[TOTAL_SAMPLES], mix[2 * TOTAL_SAMPLES];
    int plan3[FRAME_COUNT], plan4[FRAME_COUNT];
    struct stream plain3, plain4, ref3, ref4;
    twolame_options *e_p3, *e_p4, *e_r3, *e_r4;
    int f;

    build_pcm(left, right, mix, 2);
    constant_plan(3, plan3);
    constant_plan(4, plan4);

    e_p3 = make_encoder(2, 3, 0, 0, 10);
    e_p4 = make_encoder(2, 4, 0, 0, 10);
    e_r3 = make_encoder(2, 3, 1, 0, 10);
    e_r4 = make_encoder(2, 4, 1, 0, 10);
    TASK_CHECK(e_p3 && e_p4 && e_r3 && e_r4);

    TASK_CHECK(twolame_get_psy_model_switch(e_p3) == 0);
    TASK_CHECK(twolame_get_active_psy_model(e_p3) == 3);
    TASK_CHECK(twolame_set_next_psy_model(e_p3, 4) != 0);

    TASK_CHECK(drive_encoder(e_p3, 2, 1, left, right, mix,
                             frag_chunks, sizeof(frag_chunks) / sizeof(frag_chunks[0]),
                             NULL, &plain3) == 0);
    TASK_CHECK(drive_encoder(e_p4, 2, 1, left, right, mix,
                             frag_chunks, sizeof(frag_chunks) / sizeof(frag_chunks[0]),
                             NULL, &plain4) == 0);
    TASK_CHECK(drive_encoder(e_r3, 2, 1, left, right, mix,
                             frag_chunks, sizeof(frag_chunks) / sizeof(frag_chunks[0]),
                             plan3, &ref3) == 0);
    TASK_CHECK(drive_encoder(e_r4, 2, 1, left, right, mix,
                             frag_chunks, sizeof(frag_chunks) / sizeof(frag_chunks[0]),
                             plan4, &ref4) == 0);

    TASK_CHECK(plain3.frames == FRAME_COUNT && plain4.frames == FRAME_COUNT);
    for (f = 0; f < FRAME_COUNT; f++) {
        TASK_CHECK(frame_matches(&plain3, &ref3, f, STEREO_FRAME_BYTES));
        TASK_CHECK(frame_matches(&plain4, &ref4, f, STEREO_FRAME_BYTES));
    }
    TASK_CHECK(memcmp(plain3.data, plain4.data, plain3.len) != 0);

    twolame_close(&e_p3);
    twolame_close(&e_p4);
    twolame_close(&e_r3);
    twolame_close(&e_r4);
    return 0;
}

/* Guard rails: switching is an opt-in pre-init mode restricted to fixed CBR
   mono/stereo with psy model 3 or 4, and pending requests need an active
   switcher. */
static int case_switch_api_guardrails(void)
{
    twolame_options *enc;

    /* Enabling after init_params is rejected. */
    enc = make_encoder(2, 3, 0, 0, 10);
    TASK_CHECK(enc != NULL);
    TASK_CHECK(twolame_set_psy_model_switch(enc, TRUE) != 0);
    TASK_CHECK(twolame_get_psy_model_switch(enc) == 0);
    twolame_close(&enc);

    /* Switching requires psy model 3 or 4. */
    enc = make_encoder(2, 2, 1, 0, 10);
    TASK_CHECK(enc == NULL);

    /* Switching requires fixed CBR (VBR rejected). */
    enc = twolame_init();
    TASK_CHECK(enc != NULL);
    TASK_CHECK(twolame_set_num_channels(enc, 2) == 0);
    TASK_CHECK(twolame_set_in_samplerate(enc, SAMPLE_RATE) == 0);
    TASK_CHECK(twolame_set_out_samplerate(enc, SAMPLE_RATE) == 0);
    TASK_CHECK(twolame_set_mode(enc, TWOLAME_STEREO) == 0);
    TASK_CHECK(twolame_set_bitrate(enc, STEREO_BITRATE) == 0);
    TASK_CHECK(twolame_set_psymodel(enc, 3) == 0);
    TASK_CHECK(twolame_set_VBR(enc, TRUE) == 0);
    TASK_CHECK(twolame_set_psy_model_switch(enc, TRUE) == 0);
    TASK_CHECK(twolame_set_verbosity(enc, 0) == 0);
    TASK_CHECK(twolame_init_params(enc) != 0);
    twolame_close(&enc);

    /* Requests before init_params have no switcher state and are rejected
       without changing the configured fixed model. */
    enc = twolame_init();
    TASK_CHECK(enc != NULL);
    TASK_CHECK(twolame_set_psymodel(enc, 4) == 0);
    TASK_CHECK(twolame_set_psy_model_switch(enc, TRUE) == 0);
    TASK_CHECK(twolame_set_next_psy_model(enc, 3) != 0);
    TASK_CHECK(twolame_get_psymodel(enc) == 4);
    TASK_CHECK(twolame_get_psy_model_switch(enc) == 1);
    twolame_close(&enc);

    /* Disabled switcher reports the fixed model as active. */
    enc = make_encoder(1, 4, 0, 0, 10);
    TASK_CHECK(enc != NULL);
    TASK_CHECK(twolame_get_active_psy_model(enc) == 4);
    twolame_close(&enc);

    return 0;
}

const struct task_case task_cases[] = {
    { "model_switch", "full_analysis_stereo_frame_match", case_switch_full_analysis_stereo },
    { "model_switch", "request_precedence_and_rejection", case_request_precedence_and_rejection },
    { "model_switch", "quick_mode_cadence_and_caches", case_quick_mode_cadence_and_caches },
    { "model_switch", "mono_full_analysis_frame_match", case_switch_mono_full_analysis },
    { "streaming", "split_fragments_non_interleaved", case_streaming_split_non_interleaved },
    { "streaming", "split_fragments_interleaved_quick", case_streaming_split_interleaved_quick },
    { "streaming", "mono_split_fragments_tail_frame", case_streaming_mono_tail_frame },
    { "streaming", "interleaved_matches_non_interleaved", case_streaming_interleaved_equals_split },
    { "compatibility", "fixed_mode_streams_unchanged", case_fixed_mode_unchanged },
    { "compatibility", "switch_api_guardrails", case_switch_api_guardrails },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
