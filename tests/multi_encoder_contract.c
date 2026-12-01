/******************************************************************************
 *
 *  Copyright 2022 Google LLC
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at:
 *
 *  http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 *
 ******************************************************************************/

/**
 * Multi-stream encoder contract tests.
 *
 * Every real comparison goes through TASK_CHECK. The tests compare the
 * multi-stream encoder against plain encoders running the exact same PCM,
 * per-stream frame budgets and LTPF disable timing, and check the shared
 * analysis call counters of the instrumented test build.
 */

#include <lc3.h>
#include <lc3_multi.h>

#include "task_support/check.h"
#include "task_support/counters.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_STREAMS LC3_MULTI_MAX_STREAMS
#define MAX_NBYTES  400

/* ----------------------------------------------------------------------------
 *  Signal generation
 * -------------------------------------------------------------------------- */

/* Sample in signed 24 bits scale, with transients and silent spans */
static int32_t signal_value(int t, int frame)
{
    if (frame % 11 == 5)
        return 0;

    int32_t v = (int32_t)(3000000.0 * sin(t * 0.031) +
                          1500000.0 * sin(t * 0.117 + 0.7));

    if (frame % 7 == 3 && (t % 480) > 430)
        v = (t & 1) ? 7600000 : -7400000;

    return v;
}

static void fill_pcm(void *buffer, enum lc3_pcm_format fmt,
    int stride, int ns, int frame)
{
    memset(buffer, 0, (size_t)ns * stride * 4);

    for (int i = 0; i < ns; i++) {
        int32_t v = signal_value(frame * ns + i, frame);

        switch (fmt) {
        case LC3_PCM_FORMAT_S16:
            ((int16_t *)buffer)[i * stride] = (int16_t)(v >> 8);
            break;
        case LC3_PCM_FORMAT_S24:
            ((int32_t *)buffer)[i * stride] = v;
            break;
        case LC3_PCM_FORMAT_S24_3LE: {
            uint8_t *p = (uint8_t *)buffer + 3 * i * stride;
            p[0] = (uint8_t)(v >>  0);
            p[1] = (uint8_t)(v >>  8);
            p[2] = (uint8_t)(v >> 16);
            break;
        }
        case LC3_PCM_FORMAT_FLOAT:
            ((float *)buffer)[i * stride] = (float)v / 8388608.0f;
            break;
        default:
            break;
        }
    }
}

/* ----------------------------------------------------------------------------
 *  Budget schedules
 * -------------------------------------------------------------------------- */

/* 10ms 48kHz: attack is enabled from 100 bytes, budget crosses the
 * threshold and jumps between low and high on every frame. */
static int budget_cross(int stream, int frame)
{
    static const int v[3][4] = {
        {  60, 120,  60, 400 },
        { 120,  60, 150,  60 },
        { 400,  60, 120,  60 },
    };

    return v[stream % 3][frame % 4];
}

/* 7.5ms 48kHz: attack is enabled in [75..149], 400 is the budget ceiling. */
static int budget_75ms(int stream, int frame)
{
    static const int v[3][3] = {
        {  60, 100, 400 },
        { 100, 400,  60 },
        { 400,  60, 100 },
    };

    return v[stream % 3][frame % 3];
}

static int budget_fixed(int stream, int frame)
{
    (void)frame;
    return 40 + 30 * (stream % 4);
}

/* ----------------------------------------------------------------------------
 *  Playout
 * -------------------------------------------------------------------------- */

struct runner {
    int dt_us, sr_hz, sr_pcm_hz;

    enum lc3_dt dt;
    enum lc3_srate sr, sr_pcm;

    unsigned nstreams;
    int ns_pcm, ns_out;

    lc3_encoder_t ref[MAX_STREAMS];
    lc3_decoder_t dec[MAX_STREAMS];
    void *enc_mem[MAX_STREAMS];
    void *dec_mem[MAX_STREAMS];

    lc3_multi_encoder_t ctx;
    void *multi_mem;

    unsigned char expected[MAX_STREAMS][MAX_NBYTES];
    unsigned char actual[MAX_STREAMS][MAX_NBYTES];
    double energy[MAX_STREAMS];

    void *pcm;
    int pcm_size;

    int ltpf_disabled;
};

static void runner_free(struct runner *r)
{
    for (unsigned i = 0; i < r->nstreams; i++) {
        free(r->enc_mem[i]);
        free(r->dec_mem[i]);
    }

    free(r->multi_mem);
    free(r->pcm);

    memset(r, 0, sizeof(*r));
}

/* Common setup: plain reference encoders/decoders and multi-stream context */
static int runner_init(struct runner *r, int dt_us, int sr_hz, int sr_pcm_hz,
    unsigned nstreams, enum lc3_pcm_format fmt, int stride)
{
    memset(r, 0, sizeof(*r));

    r->dt_us = dt_us;
    r->sr_hz = sr_hz;
    r->sr_pcm_hz = sr_pcm_hz;
    r->nstreams = nstreams;

    if (lc3_frame_samples(dt_us, sr_hz) < 0 ||
            lc3_frame_samples(dt_us, sr_pcm_hz ? sr_pcm_hz : sr_hz) < 0)
        return 1;

    unsigned multi_size =
        lc3_multi_encoder_size(dt_us, sr_hz, sr_pcm_hz, nstreams);

    TASK_CHECK(multi_size > 0);

    r->ns_out = lc3_frame_samples(dt_us, sr_hz);
    r->ns_pcm = lc3_frame_samples(dt_us, sr_pcm_hz ? sr_pcm_hz : sr_hz);

    r->pcm_size = r->ns_pcm * stride * 4;
    r->pcm = calloc(1, r->pcm_size);
    TASK_CHECK(r->pcm != NULL);

    for (unsigned i = 0; i < nstreams; i++) {
        /* A plain encoder size follows the PCM input rate when upsampling */
        unsigned esz = lc3_encoder_size(dt_us, sr_pcm_hz ? sr_pcm_hz : sr_hz);
        unsigned dsz = lc3_decoder_size(dt_us, sr_hz);

        TASK_CHECK(esz > 0 && dsz > 0);

        r->enc_mem[i] = calloc(1, esz);
        r->dec_mem[i] = calloc(1, dsz);
        TASK_CHECK(r->enc_mem[i] != NULL && r->dec_mem[i] != NULL);

        r->ref[i] = lc3_setup_encoder(dt_us, sr_hz, sr_pcm_hz, r->enc_mem[i]);
        r->dec[i] = lc3_setup_decoder(dt_us, sr_hz, 0, r->dec_mem[i]);
        TASK_CHECK(r->ref[i] != NULL && r->dec[i] != NULL);
    }

    r->multi_mem = calloc(1, multi_size);
    TASK_CHECK(r->multi_mem != NULL);

    r->ctx = lc3_multi_setup_encoder(
        dt_us, sr_hz, sr_pcm_hz, nstreams, r->multi_mem);
    TASK_CHECK(r->ctx != NULL);

    /* Resolve internal enumerations for the shared-analysis oracle */
    r->dt = dt_us == 7500 ? LC3_DT_7M5 : LC3_DT_10M;
    r->sr = sr_hz ==  8000 ? LC3_SRATE_8K  :
            sr_hz == 16000 ? LC3_SRATE_16K :
            sr_hz == 24000 ? LC3_SRATE_24K :
            sr_hz == 32000 ? LC3_SRATE_32K : LC3_SRATE_48K;
    r->sr_pcm = (sr_pcm_hz <= 0 ? sr_hz : sr_pcm_hz) ==  8000 ? LC3_SRATE_8K  :
                (sr_pcm_hz <= 0 ? sr_hz : sr_pcm_hz) == 16000 ? LC3_SRATE_16K :
                (sr_pcm_hz <= 0 ? sr_hz : sr_pcm_hz) == 24000 ? LC3_SRATE_24K :
                (sr_pcm_hz <= 0 ? sr_hz : sr_pcm_hz) == 32000 ? LC3_SRATE_32K
                                                              : LC3_SRATE_48K;

    (void)fmt;
    return 0;
}

/* Run one frame for both the multi-stream context and its references, then
 * compare every stream byte for byte and decode them. */
static int runner_frame(struct runner *r, enum lc3_pcm_format fmt, int stride,
    const int *nbytes, int frame, int disable_now, int check_shared)
{
    struct lc3_multi_output outputs[MAX_STREAMS];
    unsigned char sentinel = 0xA5;

    fill_pcm(r->pcm, fmt, stride, r->ns_pcm, frame);

    if (disable_now) {
        for (unsigned i = 0; i < r->nstreams; i++)
            lc3_encoder_disable_ltpf(r->ref[i]);

        lc3_multi_encoder_disable_ltpf(r->ctx);
        /* Idempotent */
        lc3_multi_encoder_disable_ltpf(r->ctx);
        r->ltpf_disabled = 1;
    }

    memset(r->expected, sentinel, sizeof(r->expected));
    memset(r->actual, sentinel, sizeof(r->actual));

    /* Reference: plain encoders, same PCM and per-stream budgets */
    for (unsigned i = 0; i < r->nstreams; i++) {
        TASK_CHECK(lc3_encode(r->ref[i], fmt, r->pcm, stride,
            nbytes[i], r->expected[i]) == 0);
    }

    for (unsigned i = 0; i < r->nstreams; i++)
        outputs[i] = (struct lc3_multi_output){
            .data = r->actual[i], .nbytes = nbytes[i], .capacity = MAX_NBYTES };

    /* Multi-stream encoder: exactly one shared analysis per frame */
    task_reset_counts();
    lc3_multi_test_attdet_energy_calls = 0;

    TASK_CHECK(lc3_multi_encode(r->ctx, fmt, r->pcm, stride, outputs) == 0);

    /* PCM conversion and MDCT are performed once for all streams. */
    TASK_CHECK(task_mdct_calls == 1);
    /* LTPF analysis is performed once while enabled, never once disabled. */
    TASK_CHECK(task_ltpf_calls == (r->ltpf_disabled ? 0u : 1u));

    if (check_shared) {
        int pcm_hz = r->sr_pcm_hz ? r->sr_pcm_hz : r->sr_hz;
        bool any_att = false;

        for (unsigned i = 0; i < r->nstreams; i++) {
            /* Same enabling rule as the encoder: attack detection needs a
             * PCM rate of at least 32kHz, and a budget in range. */
            int nb = nbytes[i];
            bool enabled = pcm_hz >= 32000 &&
                ((r->dt == LC3_DT_10M && nb >= 100) ||
                 (r->dt == LC3_DT_7M5 && nb >= 75 && nb <= 149));
            any_att = any_att || enabled;
        }

        /* Raw energy blocks are computed at most once for the whole frame,
         * once when at least one stream enables attack detection. */
        TASK_CHECK(lc3_multi_test_attdet_energy_calls <= 1u);
        TASK_CHECK(lc3_multi_test_attdet_energy_calls == (any_att ? 1u : 0u));
    }

    for (unsigned i = 0; i < r->nstreams; i++) {
        TASK_CHECK(memcmp(r->expected[i], r->actual[i],
            (size_t)nbytes[i]) == 0);

        float out[LC3_MAX_FRAME_SAMPLES];
        int ret = lc3_decode(r->dec[i], r->actual[i], nbytes[i],
            LC3_PCM_FORMAT_FLOAT, out, 1);
        TASK_CHECK(ret == 0);

        for (int k = 0; k < r->ns_out; k++)
            r->energy[i] += (double)out[k] * out[k];
    }

    return 0;
}

/* ----------------------------------------------------------------------------
 *  Generic scenario
 * -------------------------------------------------------------------------- */

struct scenario {
    int dt_us, sr_hz, sr_pcm_hz;
    unsigned nstreams;
    int nframes;
    int stride;
    int disable_frame;      /* -1: never */
    int (*budget)(int, int);
    int check_shared;
};

static int run_scenario_with_fmt(const struct scenario *sc,
    enum lc3_pcm_format fmt)
{
    struct runner r;
    int nbytes[MAX_STREAMS];

    if (runner_init(&r, sc->dt_us, sc->sr_hz, sc->sr_pcm_hz,
            sc->nstreams, fmt, sc->stride))
        return 1;

    for (int f = 0; f < sc->nframes; f++) {
        for (unsigned i = 0; i < sc->nstreams; i++)
            nbytes[i] = sc->budget((int)i, f);

        int disable = sc->disable_frame >= 0 && f == sc->disable_frame;

        if (runner_frame(&r, fmt, sc->stride, nbytes, f, disable,
                sc->check_shared))
            return 1;
    }

    /* Silence frames contribute nothing: require real audio overall. */
    for (unsigned i = 0; i < sc->nstreams; i++)
        TASK_CHECK(r.energy[i] > 1e-3);

    runner_free(&r);
    return 0;
}

static int run_scenario(const struct scenario *sc)
{
    static const enum lc3_pcm_format fmts[] = {
        LC3_PCM_FORMAT_S16, LC3_PCM_FORMAT_S24,
        LC3_PCM_FORMAT_S24_3LE, LC3_PCM_FORMAT_FLOAT,
    };

    for (size_t k = 0; k < sizeof(fmts) / sizeof(*fmts); k++)
        if (run_scenario_with_fmt(sc, fmts[k]))
            return 1;

    return 0;
}

/* ----------------------------------------------------------------------------
 *  bitstreams
 * -------------------------------------------------------------------------- */

/* Three streams, 32 continuous frames, budgets crossing the attack
 * enabling threshold, with transients and silence. */
static int case_continuous_32_frames(void)
{
    const struct scenario sc = {
        .dt_us = 10000, .sr_hz = 48000, .sr_pcm_hz = 0,
        .nstreams = 3, .nframes = 32, .stride = 1,
        .disable_frame = -1, .budget = budget_cross, .check_shared = 1,
    };

    /* Run with S16 only to keep the reference comparison long and dense */
    return run_scenario_with_fmt(&sc, LC3_PCM_FORMAT_S16);
}

/* All four PCM representations and several strides, 7.5ms budget ceiling. */
static int case_formats_strides_75ms(void)
{
    static const int strides[] = { 1, 2, 3 };

    for (size_t k = 0; k < sizeof(strides) / sizeof(*strides); k++) {
        const struct scenario sc = {
            .dt_us = 7500, .sr_hz = 48000, .sr_pcm_hz = 0,
            .nstreams = 3, .nframes = 12, .stride = strides[k],
            .disable_frame = -1, .budget = budget_75ms, .check_shared = 1,
        };

        if (run_scenario(&sc))
            return 1;
    }

    return 0;
}

/* ----------------------------------------------------------------------------
 *  history
 * -------------------------------------------------------------------------- */

/* Same sample rate and a 16kHz stream fed with 48kHz PCM, with LTPF
 * disabled mid-run, keeping per-stream histories consistent. */
static int case_rates_and_ltpf_disable(void)
{
    const struct scenario same = {
        .dt_us = 10000, .sr_hz = 48000, .sr_pcm_hz = 0,
        .nstreams = 3, .nframes = 24, .stride = 1,
        .disable_frame = 9, .budget = budget_cross, .check_shared = 1,
    };

    if (run_scenario_with_fmt(&same, LC3_PCM_FORMAT_S24))
        return 1;

    const struct scenario resampled = {
        .dt_us = 10000, .sr_hz = 16000, .sr_pcm_hz = 48000,
        .nstreams = 3, .nframes = 24, .stride = 2,
        .disable_frame = 11, .budget = budget_fixed, .check_shared = 1,
    };

    if (run_scenario_with_fmt(&resampled, LC3_PCM_FORMAT_S16))
        return 1;

    /* Another legal upsampled PCM combination, 7.5ms. */
    const struct scenario resampled_75 = {
        .dt_us = 7500, .sr_hz = 24000, .sr_pcm_hz = 32000,
        .nstreams = 3, .nframes = 16, .stride = 1,
        .disable_frame = -1, .budget = budget_fixed, .check_shared = 1,
    };

    return run_scenario_with_fmt(&resampled_75, LC3_PCM_FORMAT_S24_3LE);
}

/* Two independent contexts, encoded interleaved, with LTPF disabled at
 * different times. */
static int case_dual_context_interleaved(void)
{
    struct runner a, b;
    int nbytes_a[3], nbytes_b[2];
    const int nframes = 16;

    if (runner_init(&a, 10000, 48000, 0, 3, LC3_PCM_FORMAT_FLOAT, 1))
        return 1;

    if (runner_init(&b, 7500, 32000, 0, 2, LC3_PCM_FORMAT_FLOAT, 1)) {
        runner_free(&a);
        return 1;
    }

    for (int f = 0; f < nframes; f++) {
        for (int i = 0; i < 3; i++)
            nbytes_a[i] = budget_cross(i, f);
        for (int i = 0; i < 2; i++)
            nbytes_b[i] = 60 + 45 * ((i + f) % 4);

        int disable_a = f == 5;
        int disable_b = f == 9;

        if (runner_frame(&a, LC3_PCM_FORMAT_FLOAT, 1,
                nbytes_a, f, disable_a, 1) ||
            runner_frame(&b, LC3_PCM_FORMAT_FLOAT, 1,
                nbytes_b, f, disable_b, 1)) {
            runner_free(&a);
            runner_free(&b);
            return 1;
        }
    }

    for (int i = 0; i < 3; i++)
        TASK_CHECK(a.energy[i] > 1e-3);
    for (int i = 0; i < 2; i++)
        TASK_CHECK(b.energy[i] > 1e-3);

    runner_free(&a);
    runner_free(&b);
    return 0;
}

/* ----------------------------------------------------------------------------
 *  atomic
 * -------------------------------------------------------------------------- */

/* A rejected frame group must not read PCM, advance any state, or write any
 * output; the exact same call can then be retried successfully. */
static int case_failed_retry(void)
{
    struct runner r;
    const int nframes = 10;
    int nbytes[3];

    if (runner_init(&r, 10000, 48000, 0, 3, LC3_PCM_FORMAT_S16, 1))
        return 1;

    for (int f = 0; f < nframes; f++) {
        struct lc3_multi_output outputs[3];

        for (int i = 0; i < 3; i++)
            nbytes[i] = budget_cross(i, f);

        fill_pcm(r.pcm, LC3_PCM_FORMAT_S16, 1, r.ns_pcm, f);

        /* A few rejected batch shapes, all at a frame where attack would
         * otherwise run for some streams. */
        if (f == 4) {
            unsigned char before[3][MAX_NBYTES];

            for (int i = 0; i < 3; i++)
                memset(r.actual[i], 0xA5, sizeof(r.actual[i]));
            memcpy(before, r.actual, sizeof(before));

            static const int bad_nbytes[3] = { 60, 19, 120 };  /* 19 too small */
            for (int i = 0; i < 3; i++)
                outputs[i] = (struct lc3_multi_output){
                    r.actual[i], bad_nbytes[i], MAX_NBYTES };

            task_reset_counts();
            lc3_multi_test_attdet_energy_calls = 0;
            TASK_CHECK(lc3_multi_encode(r.ctx, LC3_PCM_FORMAT_S16,
                r.pcm, 1, outputs) == -1);
            TASK_CHECK(task_mdct_calls == 0u && task_ltpf_calls == 0u &&
                       lc3_multi_test_attdet_energy_calls == 0u);
            TASK_CHECK(memcmp(before, r.actual, sizeof(before)) == 0);

            /* Insufficient capacity on one stream */
            for (int i = 0; i < 3; i++)
                outputs[i] = (struct lc3_multi_output){
                    r.actual[i], nbytes[i], MAX_NBYTES };
            outputs[1].capacity = 0;
            outputs[1].nbytes = nbytes[1];

            task_reset_counts();
            TASK_CHECK(lc3_multi_encode(r.ctx, LC3_PCM_FORMAT_S16,
                r.pcm, 1, outputs) == -1);
            TASK_CHECK(task_mdct_calls == 0u && task_ltpf_calls == 0u);
            TASK_CHECK(memcmp(before, r.actual, sizeof(before)) == 0);

            /* Bad stride, bad format, NULL pointers */
            TASK_CHECK(lc3_multi_encode(r.ctx, LC3_PCM_FORMAT_S16,
                r.pcm, 0, outputs) == -1);
            TASK_CHECK(lc3_multi_encode(r.ctx, (enum lc3_pcm_format)99,
                r.pcm, 1, outputs) == -1);
            TASK_CHECK(lc3_multi_encode(r.ctx, LC3_PCM_FORMAT_S16,
                NULL, 1, outputs) == -1);
            TASK_CHECK(lc3_multi_encode(r.ctx, LC3_PCM_FORMAT_S16,
                r.pcm, 1, NULL) == -1);
            TASK_CHECK(lc3_multi_encode(NULL, LC3_PCM_FORMAT_S16,
                r.pcm, 1, outputs) == -1);
            TASK_CHECK(memcmp(before, r.actual, sizeof(before)) == 0);

            /* Frame counter too large */
            for (int i = 0; i < 3; i++)
                outputs[i] = (struct lc3_multi_output){
                    r.actual[i], MAX_NBYTES + 1, MAX_NBYTES + 1 };
            TASK_CHECK(lc3_multi_encode(r.ctx, LC3_PCM_FORMAT_S16,
                r.pcm, 1, outputs) == -1);
        }

        /* Retry the valid frame, exactly like an uninterrupted run */
        if (runner_frame(&r, LC3_PCM_FORMAT_S16, 1, nbytes, f, 0, 1)) {
            runner_free(&r);
            return 1;
        }
    }

    for (int i = 0; i < 3; i++)
        TASK_CHECK(r.energy[i] > 1e-3);

    runner_free(&r);
    return 0;
}

/* One-stream and eight-stream boundaries, plus invalid configurations. */
static int case_edge_streams(void)
{
    /* 1 stream */
    const struct scenario one = {
        .dt_us = 10000, .sr_hz = 48000, .sr_pcm_hz = 0,
        .nstreams = 1, .nframes = 12, .stride = 1,
        .disable_frame = -1, .budget = budget_cross, .check_shared = 1,
    };
    if (run_scenario_with_fmt(&one, LC3_PCM_FORMAT_S24_3LE))
        return 1;

    /* 8 streams. Several budgets cross the 10ms attack threshold, so the
     * shared raw energy is computed exactly once per frame, yet every stream
     * must still be bit-exact (no analysis can be skipped to cheat the
     * counters, and no stream copies another stream's bitstream). */
    const struct scenario eight = {
        .dt_us = 10000, .sr_hz = 48000, .sr_pcm_hz = 0,
        .nstreams = 8, .nframes = 8, .stride = 2,
        .disable_frame = 3, .budget = budget_fixed, .check_shared = 1,
    };
    if (run_scenario_with_fmt(&eight, LC3_PCM_FORMAT_FLOAT))
        return 1;

    /* Configuration validation */
    TASK_CHECK(lc3_multi_encoder_size(10000, 48000,  0, 3) > 0);
    TASK_CHECK(lc3_multi_encoder_size( 7500, 48000, 48000, 8) > 0);
    TASK_CHECK(lc3_multi_encoder_size( 7500, 16000, 48000, 1) > 0);

    TASK_CHECK(lc3_multi_encoder_size(10000, 48000, 0, 0) == 0);
    TASK_CHECK(lc3_multi_encoder_size(10000, 48000, 0, 9) == 0);
    TASK_CHECK(lc3_multi_encoder_size( 5000, 48000, 0, 3) == 0);
    TASK_CHECK(lc3_multi_encoder_size( 2500, 48000, 0, 3) == 0);
    TASK_CHECK(lc3_multi_encoder_size(10000, 96000, 0, 3) == 0);
    TASK_CHECK(lc3_multi_encoder_size(10000, 44100, 0, 3) == 0);
    TASK_CHECK(lc3_multi_encoder_size(10000, 48000, 16000, 3) == 0);
    TASK_CHECK(lc3_multi_encoder_size(10000,  8000, 48000, 3) > 0);

    void *mem = calloc(1, lc3_multi_encoder_size(10000, 48000, 0, 3));
    TASK_CHECK(mem != NULL);

    TASK_CHECK(lc3_multi_setup_encoder(10000, 48000, 0, 3, NULL) == NULL);
    TASK_CHECK(lc3_multi_setup_encoder(5000, 48000, 0, 3, mem) == NULL);
    TASK_CHECK(lc3_multi_setup_encoder(10000, 96000, 0, 3, mem) == NULL);
    TASK_CHECK(lc3_multi_setup_encoder(10000, 48000, 0, 0, mem) == NULL);
    TASK_CHECK(lc3_multi_setup_encoder(10000, 48000, 0, 3, mem) != NULL);

    /* NULL handle disable is a no-op */
    lc3_multi_encoder_disable_ltpf(NULL);

    free(mem);
    return 0;
}

/* ----------------------------------------------------------------------------
 *  Registration
 * -------------------------------------------------------------------------- */

const struct task_case task_cases[] = {
    { "bitstreams", "continuous_32_frames", case_continuous_32_frames },
    { "bitstreams", "formats_strides_75ms", case_formats_strides_75ms },
    { "history",    "rates_and_ltpf_disable", case_rates_and_ltpf_disable },
    { "history",    "dual_context_interleaved", case_dual_context_interleaved },
    { "atomic",     "failed_retry", case_failed_retry },
    { "atomic",     "edge_streams", case_edge_streams },
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
