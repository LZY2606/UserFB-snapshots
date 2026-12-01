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

#include <lc3.h>
#include <lc3_multi.h>

#include "common.h"
#include "tables.h"
#include "bits.h"

#include "attdet.h"
#include "bwdet.h"
#include "ltpf.h"
#include "mdct.h"
#include "energy.h"
#include "sns.h"
#include "tns.h"
#include "spec.h"


/**
 * Per-stream analysis state
 *
 * The sample-based analysis (PCM conversion, attack raw energy, LTPF and
 * MDCT) is shared by the whole context.  Only the states that depend on the
 * frame byte budget are kept per stream: the attack detector history and the
 * spectral quantization bit budget feedback.
 */

struct lc3_multi_stream {
    lc3_attdet_analysis_t attdet;
    lc3_spec_analysis_t spec;
};

/**
 * Multi-stream encoder state and memory
 *
 * The `x` buffer follows the same layout as a plain encoder, with an extra
 * `ns` samples scratch appended after the MDCT delay. The scratch holds one
 * stream spectrum copy at a time, so the shared spectrum is never modified
 * by the SNS/TNS in-place processing of a stream.
 */

struct lc3_multi_encoder {
    bool ltpf_bypass;

    enum lc3_dt dt;
    enum lc3_srate sr, sr_pcm;

    unsigned nstreams;

    lc3_ltpf_analysis_t ltpf;

    struct lc3_multi_stream streams[LC3_MULTI_MAX_STREAMS];

    int xt_off, xs_off, xd_off, work_off;
    float x[1];
};


/**
 * Frame side data
 */

struct side_data {
    enum lc3_bandwidth bw;
    bool pitch_present;
    lc3_ltpf_data_t ltpf;
    lc3_sns_data_t sns;
    lc3_tns_data_t tns;
    lc3_spec_side_t spec;
};


/* ----------------------------------------------------------------------------
 *  Configuration
 * -------------------------------------------------------------------------- */

/**
 * Resolve a multi-stream encoder configuration
 * dt_us, sr_hz, sr_pcm_hz  Requested configuration
 * return  0 on success, -1 on bad parameters
 *
 * Only standard LC3 frame durations and sample rates are accepted.
 * High-Resolution mode is not extended to multi-stream encoding.
 */
static int resolve_config(int dt_us, int sr_hz, int sr_pcm_hz,
    enum lc3_dt *dt, enum lc3_srate *sr, enum lc3_srate *sr_pcm)
{
    if (sr_pcm_hz <= 0)
        sr_pcm_hz = sr_hz;

    *dt = LC3_PLUS && dt_us == 2500 ? LC3_DT_2M5 :
          LC3_PLUS && dt_us == 5000 ? LC3_DT_5M  :
                     dt_us == 7500 ? LC3_DT_7M5 :
                     dt_us == 10000 ? LC3_DT_10M : LC3_NUM_DT;

    *sr = sr_hz ==  8000 ? LC3_SRATE_8K  :
          sr_hz == 16000 ? LC3_SRATE_16K :
          sr_hz == 24000 ? LC3_SRATE_24K :
          sr_hz == 32000 ? LC3_SRATE_32K :
          sr_hz == 48000 ? LC3_SRATE_48K : LC3_NUM_SRATE;

    *sr_pcm = sr_pcm_hz ==  8000 ? LC3_SRATE_8K  :
              sr_pcm_hz == 16000 ? LC3_SRATE_16K :
              sr_pcm_hz == 24000 ? LC3_SRATE_24K :
              sr_pcm_hz == 32000 ? LC3_SRATE_32K :
              sr_pcm_hz == 48000 ? LC3_SRATE_48K : LC3_NUM_SRATE;

    if ((*dt != LC3_DT_7M5 && *dt != LC3_DT_10M) ||
            *sr >= LC3_NUM_SRATE || *sr_pcm >= LC3_NUM_SRATE ||
            *sr > *sr_pcm)
        return -1;

    return 0;
}

/**
 * Number of floats of the variable part of the encoder memory
 */
static int buffer_count(enum lc3_dt dt, enum lc3_srate sr_pcm)
{
    int ns = lc3_ns(dt, sr_pcm);
    int nt = lc3_nt(sr_pcm);
    int nd = lc3_nd(dt, sr_pcm);

    return (nt + ns) / 2 + ns + nd + ns;
}


/* ----------------------------------------------------------------------------
 *  PCM input
 * -------------------------------------------------------------------------- */

/**
 * Input PCM Samples from signed 16 bits
 */
static void load_s16(struct lc3_multi_encoder *encoder,
    const void *_pcm, int stride)
{
    const int16_t *pcm = _pcm;

    enum lc3_dt dt = encoder->dt;
    enum lc3_srate sr = encoder->sr_pcm;

    int16_t *xt = (int16_t *)encoder->x + encoder->xt_off;
    float *xs = encoder->x + encoder->xs_off;
    int ns = lc3_ns(dt, sr);

    for (int i = 0; i < ns; i++, pcm += stride)
        xt[i] = *pcm, xs[i] = *pcm;
}

/**
 * Input PCM Samples from signed 24 bits
 */
static void load_s24(struct lc3_multi_encoder *encoder,
    const void *_pcm, int stride)
{
    const int32_t *pcm = _pcm;

    enum lc3_dt dt = encoder->dt;
    enum lc3_srate sr = encoder->sr_pcm;

    int16_t *xt = (int16_t *)encoder->x + encoder->xt_off;
    float *xs = encoder->x + encoder->xs_off;
    int ns = lc3_ns(dt, sr);

    for (int i = 0; i < ns; i++, pcm += stride) {
        xt[i] = *pcm >> 8;
        xs[i] = lc3_ldexpf(*pcm, -8);
    }
}

/**
 * Input PCM Samples from signed 24 bits packed
 */
static void load_s24_3le(struct lc3_multi_encoder *encoder,
    const void *_pcm, int stride)
{
    const uint8_t *pcm = _pcm;

    enum lc3_dt dt = encoder->dt;
    enum lc3_srate sr = encoder->sr_pcm;

    int16_t *xt = (int16_t *)encoder->x + encoder->xt_off;
    float *xs = encoder->x + encoder->xs_off;
    int ns = lc3_ns(dt, sr);

    for (int i = 0; i < ns; i++, pcm += 3*stride) {
        int32_t in = ((uint32_t)pcm[0] <<  8) |
                     ((uint32_t)pcm[1] << 16) |
                     ((uint32_t)pcm[2] << 24)  ;

        xt[i] = in >> 16;
        xs[i] = lc3_ldexpf(in, -16);
    }
}

/**
 * Input PCM Samples from float 32 bits
 */
static void load_float(struct lc3_multi_encoder *encoder,
    const void *_pcm, int stride)
{
    const float *pcm = _pcm;

    enum lc3_dt dt = encoder->dt;
    enum lc3_srate sr = encoder->sr_pcm;

    int16_t *xt = (int16_t *)encoder->x + encoder->xt_off;
    float *xs = encoder->x + encoder->xs_off;
    int ns = lc3_ns(dt, sr);

    for (int i = 0; i < ns; i++, pcm += stride) {
        xs[i] = lc3_ldexpf(*pcm, 15);
        xt[i] = LC3_SAT16((int32_t)xs[i]);
    }
}


/* ----------------------------------------------------------------------------
 *  Encoding
 * -------------------------------------------------------------------------- */

/**
 * Encode one stream from a prepared spectrum
 * dt, sr          Duration and samplerate of the coded stream
 * side            The frame data, with its shaped spectrum
 * nbytes          Target size of the frame
 * xf              Shaped spectral coefficients
 * buffer          Output buffer of `nbytes` size
 */
static void encode_stream(enum lc3_dt dt, enum lc3_srate sr,
    const struct side_data *side, int nbytes, float *xf, void *buffer)
{
    float *xx = xf;
    enum lc3_bandwidth bw = side->bw;

    lc3_bits_t bits;

    lc3_setup_bits(&bits, LC3_BITS_MODE_WRITE, buffer, nbytes);

    lc3_bwdet_put_bw(&bits, sr, bw);

    lc3_spec_put_side(&bits, dt, sr, &side->spec);

    lc3_tns_put_data(&bits, &side->tns);

    lc3_put_bit(&bits, side->pitch_present);

    lc3_sns_put_data(&bits, &side->sns);

    if (side->pitch_present)
        lc3_ltpf_put_data(&bits, &side->ltpf);

    lc3_spec_encode(&bits, dt, sr, bw, nbytes, &side->spec, xx);

    lc3_flush_bits(&bits);
}

#ifdef LC3_MULTI_TESTING
/**
 * Count of shared attack energy computations, for the test build
 */
unsigned lc3_multi_test_attdet_energy_calls;
#endif


/* ----------------------------------------------------------------------------
 *  Interface
 * -------------------------------------------------------------------------- */

/**
 * Return size needed for a multi-stream encoder
 */
LC3_EXPORT unsigned lc3_multi_encoder_size(
    int dt_us, int sr_hz, int sr_pcm_hz, unsigned nstreams)
{
    enum lc3_dt dt;
    enum lc3_srate sr, sr_pcm;

    if (nstreams < 1 || nstreams > LC3_MULTI_MAX_STREAMS ||
            resolve_config(dt_us, sr_hz, sr_pcm_hz, &dt, &sr, &sr_pcm) < 0)
        return 0;

    return sizeof(struct lc3_multi_encoder) +
        (buffer_count(dt, sr_pcm) - 1) * sizeof(float);
}

/**
 * Setup a multi-stream encoder
 */
LC3_EXPORT lc3_multi_encoder_t lc3_multi_setup_encoder(
    int dt_us, int sr_hz, int sr_pcm_hz, unsigned nstreams, void *mem)
{
    unsigned size = lc3_multi_encoder_size(dt_us, sr_hz, sr_pcm_hz, nstreams);

    if (!size || !mem)
        return NULL;

    enum lc3_dt dt;
    enum lc3_srate sr, sr_pcm;

    /* Configuration was validated by the size query. */
    resolve_config(dt_us, sr_hz, sr_pcm_hz, &dt, &sr, &sr_pcm);

    struct lc3_multi_encoder *encoder = mem;
    int ns = lc3_ns(dt, sr_pcm);
    int nt = lc3_nt(sr_pcm);

    memset(mem, 0, size);

    *encoder = (struct lc3_multi_encoder){
        .dt = dt, .sr = sr,
        .sr_pcm = sr_pcm,
        .nstreams = nstreams,

        .xt_off = nt,
        .xs_off = (nt + ns) / 2,
        .xd_off = (nt + ns) / 2 + ns,
        .work_off = (nt + ns) / 2 + ns + lc3_nd(dt, sr_pcm),
    };

    return encoder;
}

/**
 * Disable LTPF analysis for every stream
 */
LC3_EXPORT void lc3_multi_encoder_disable_ltpf(lc3_multi_encoder_t ctx)
{
    if (ctx)
        ctx->ltpf_bypass = true;
}

/**
 * Encode a frame for every stream
 */
LC3_EXPORT int lc3_multi_encode(lc3_multi_encoder_t ctx,
    enum lc3_pcm_format fmt, const void *pcm, int stride,
    const struct lc3_multi_output *outputs)
{
    static void (* const load[])(struct lc3_multi_encoder *,
        const void *, int) = {
        [LC3_PCM_FORMAT_S16    ] = load_s16,
        [LC3_PCM_FORMAT_S24    ] = load_s24,
        [LC3_PCM_FORMAT_S24_3LE] = load_s24_3le,
        [LC3_PCM_FORMAT_FLOAT  ] = load_float,
    };

    /* --- Check parameters, without touching any state --- */

    if (!ctx || !pcm || !outputs || stride <= 0 ||
            (unsigned)fmt >= sizeof(load) / sizeof(*load))
        return -1;

    enum lc3_dt dt = ctx->dt;
    enum lc3_srate sr = ctx->sr;

    int nbytes_min = lc3_min_frame_bytes(dt, sr);
    int nbytes_max = lc3_max_frame_bytes(dt, sr);

    for (unsigned i = 0; i < ctx->nstreams; i++) {
        int nbytes = outputs[i].nbytes;

        if (!outputs[i].data ||
                nbytes < nbytes_min || nbytes > nbytes_max ||
                outputs[i].capacity < (size_t)nbytes)
            return -1;
    }

    /* --- Shared temporal and spectral analysis --- */

    enum lc3_srate sr_pcm = ctx->sr_pcm;

    int ns = lc3_ns(dt, sr_pcm);
    int nt = lc3_nt(sr_pcm);

    int16_t *xt = (int16_t *)ctx->x + ctx->xt_off;
    float *xs = ctx->x + ctx->xs_off;
    float *xd = ctx->x + ctx->xd_off;
    float *xf = xs;
    float *work = ctx->x + ctx->work_off;

    load[fmt](ctx, pcm, stride);

    /* Attack energy blocks only depend on the PCM samples, compute them
     * once when at least one stream enables attack detection. */

    int32_t att_e[LC3_ATTDET_MAX_BLOCKS];
    bool att_any = false;

    for (unsigned i = 0; i < ctx->nstreams && !att_any; i++)
        att_any = lc3_attdet_enabled(dt, sr_pcm, outputs[i].nbytes);

    if (att_any) {
        lc3_attdet_energy(dt, sr_pcm, xt, att_e);
#ifdef LC3_MULTI_TESTING
        lc3_multi_test_attdet_energy_calls++;
#endif
    }

    /* Each stream advances its own attack history, only when detection is
     * enabled for its own budget. */

    bool att[LC3_MULTI_MAX_STREAMS];

    for (unsigned i = 0; i < ctx->nstreams; i++)
        att[i] = lc3_attdet_enabled(dt, sr_pcm, outputs[i].nbytes) &&
                 lc3_attdet_detect(dt, att_e, &ctx->streams[i].attdet);

    /* LTPF analysis is independent of the frame budget, run it once. Its
     * state is frozen once disabled, as in a plain encoder. */

    bool pitch_present = false;
    lc3_ltpf_data_t ltpf = { 0 };

    if (!ctx->ltpf_bypass)
        pitch_present = lc3_ltpf_analyse(dt, sr_pcm,
            &ctx->ltpf, xt, &ltpf);

    memmove(xt - nt, xt + (ns-nt), nt * sizeof(*xt));

    /* --- Spectral --- */

    float e[LC3_MAX_BANDS];

    lc3_mdct_forward(dt, sr_pcm, sr, xs, xd, xf);

    bool nn_flag = lc3_energy_compute(dt, sr, xf, e);
    if (nn_flag || ctx->ltpf_bypass)
        lc3_ltpf_disable(&ltpf);

    enum lc3_bandwidth bw = lc3_bwdet_run(dt, sr, e);

    /* --- Per-stream spectral shaping and coding --- */

    for (unsigned i = 0; i < ctx->nstreams; i++) {
        struct side_data side;

        int nbytes = outputs[i].nbytes;

        side.bw = bw;
        side.pitch_present = pitch_present;
        side.ltpf = ltpf;

        /* SNS and TNS modify the spectrum in place, work on a private copy
         * so the shared spectrum and the next streams stay untouched. */

        memcpy(work, xf, ns * sizeof(*work));

        lc3_sns_analyze(dt, sr, nbytes, e, att[i],
            &side.sns, work, work);

        lc3_tns_analyze(dt, side.bw, nn_flag, nbytes, &side.tns, work);

        lc3_spec_analyze(dt, sr,
            nbytes, side.pitch_present, &side.tns,
            &ctx->streams[i].spec, work, &side.spec);

        encode_stream(dt, sr, &side, nbytes, work, outputs[i].data);
    }

    return 0;
}
