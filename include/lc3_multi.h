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
 * Low Complexity Communication Codec (LC3) - Multi-stream encoder
 *
 * Encodes the same mono PCM frame, at the same frame duration and sample
 * rate, to several receivers using different frame byte budgets. The PCM
 * conversion and the forward MDCT (and, when enabled, the LTPF analysis)
 * are performed once per frame and shared by all streams, while each stream
 * keeps its own bitrate adaptation state (attack detector history and
 * spectral quantization budget).
 *
 * Every stream is bit-exact with a plain `lc3_encode()` encoder running on
 * the same PCM, with the same per-frame `nbytes`, from initialization, and
 * with LTPF disabled at the same time.
 *
 * Only the standard LC3 configurations are supported: 7.5ms and 10ms frame
 * durations, sample rates 8, 16, 24, 32 and 48 KHz, and an optional PCM
 * input rate greater or equal to the coded sample rate. High-Resolution
 * mode is not supported.
 */

#ifndef __LC3_MULTI_H
#define __LC3_MULTI_H

#include <lc3.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif


/**
 * Handle
 */

typedef struct lc3_multi_encoder *lc3_multi_encoder_t;


/**
 * Output frame description
 *
 * data         Output buffer, of `capacity` bytes at least
 * nbytes       Size in bytes of the frame to produce (20 to 400)
 * capacity     Size in bytes of the `data` buffer
 */

struct lc3_multi_output {
    void *data;
    int nbytes;
    size_t capacity;
};


/**
 * Maximum number of streams supported by a multi-stream encoder
 */
#define LC3_MULTI_MAX_STREAMS  8


#ifdef LC3_MULTI_TESTING
/**
 * Test build: number of shared attack raw-energy computations performed.
 * It only depends on the samples and is computed at most once per frame.
 */
extern unsigned lc3_multi_test_attdet_energy_calls;
#endif


/**
 * Return size needed for a multi-stream encoder
 * dt_us           Frame duration in us, 7500 or 10000
 * sr_hz           Coded sample rate in Hz, 8000 to 48000
 * sr_pcm_hz       Input PCM sample rate, 0 fallbacks to `sr_hz`
 * nstreams        Number of output streams, 1 to 8
 * return          Size of the encoder in bytes, 0 on bad parameters
 *
 * The memory space must be aligned to a pointer type, as for a plain
 * encoder. The size only depends on the configuration and stream count.
 */
LC3_EXPORT unsigned lc3_multi_encoder_size(
    int dt_us, int sr_hz, int sr_pcm_hz, unsigned nstreams);

/**
 * Setup a multi-stream encoder
 * dt_us           Frame duration in us, 7500 or 10000
 * sr_hz           Coded sample rate in Hz, 8000 to 48000
 * sr_pcm_hz       Input PCM sample rate, 0 fallbacks to `sr_hz`
 * nstreams        Number of output streams, 1 to 8
 * mem             Encoder memory space, aligned to pointer type
 * return          Encoder handle, NULL on bad parameters
 *
 * All streams start with a fresh history, equivalent to plain encoders
 * created with `lc3_setup_encoder()` at the same time.
 */
LC3_EXPORT lc3_multi_encoder_t lc3_multi_setup_encoder(
    int dt_us, int sr_hz, int sr_pcm_hz, unsigned nstreams, void *mem);

/**
 * Disable LTPF analysis for every stream
 * ctx             Handle of the multi-stream encoder, may be NULL
 *
 * Has the same meaning as calling `lc3_encoder_disable_ltpf()` on every
 * stream at the same time. The setting is kept for the encoder lifetime,
 * and the function can be called several times.
 */
LC3_EXPORT void lc3_multi_encoder_disable_ltpf(
    lc3_multi_encoder_t ctx);

/**
 * Encode a frame for every stream
 * ctx             Handle of the multi-stream encoder
 * fmt             PCM input format
 * pcm, stride     Input PCM samples, and count between two consecutives
 * outputs         Array of `nstreams` output descriptions
 * return          0: On success  -1: Wrong parameters
 *
 * On success, each output buffer receives exactly its `nbytes` bytes.
 * The caller provides non-overlapping buffers with enough capacity.
 *
 * On failure (-1), nothing is consumed: no PCM sample is read, no encoder
 * state is advanced and no output byte is written. The exact same call can
 * therefore be retried after fixing the parameters.
 */
LC3_EXPORT int lc3_multi_encode(lc3_multi_encoder_t ctx,
    enum lc3_pcm_format fmt, const void *pcm, int stride,
    const struct lc3_multi_output *outputs);


#ifdef __cplusplus
}
#endif

#endif /* __LC3_MULTI_H */
