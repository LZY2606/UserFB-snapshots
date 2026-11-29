/* Copyright (c) 2024 The RNNoise authors. */
/*
   Redistribution and use in source and binary forms, with or without
   modification, are permitted provided that the following conditions
   are met:

   - Redistributions of source code must retain the above copyright
   notice, this list of conditions and the following disclaimer.

   - Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions and the following disclaimer in the
   documentation and/or other materials provided with the distribution.

   THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
   ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
   LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
   A PARTICULAR PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE FOUNDATION OR
   CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
   EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
   PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
   PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
   LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
   NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
   SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

#ifndef RNNOISE_ARRAY_H
#define RNNOISE_ARRAY_H 1

#include "rnnoise.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Turn a freshly created DenoiseState into a microphone-array processor.
 *
 * Only supported on instances created with rnnoise_create(NULL) (the
 * built-in model), before any frame has been processed. The frame size is
 * rnnoise_get_frame_size() (480 samples at 48 kHz) and channels must be
 * between 2 and 8.
 *
 * delays[c] is the fractional-sample delay of channel c relative to
 * channel 0; delays[0] must be 0 and every delay must be finite and in
 * [-120, 120]. alpha and loading must be finite and in [1e-4, 1];
 * postfilter must be 0 or 1. The parameters are copied, all spatial state
 * and FFT resources are prepared, and the call may be repeated as long as
 * no frame has been processed.
 *
 * Returns 0 on success, -1 on invalid arguments, -2 on allocation failure.
 * On failure the previous state is left untouched.
 */
RNNOISE_EXPORT int rnnoise_array_configure(DenoiseState *st, int channels, const float *delays,
                                           float alpha, float loading, int postfilter);

/**
 * Replace the steering direction.
 *
 * The new delays follow the same rules as in rnnoise_array_configure(). They
 * are copied and take effect starting with the next processed frame; the
 * accumulated covariance matrices are preserved and the beamformer weights
 * queried through rnnoise_array_get_bin() stay unchanged until then.
 *
 * Returns 0 on success, -1 on invalid arguments. Does not allocate.
 */
RNNOISE_EXPORT int rnnoise_array_set_delays(DenoiseState *st, const float *delays);

/**
 * Process one interleaved multi-channel frame.
 *
 * interleaved holds channels*rnnoise_get_frame_size() samples, channel
 * first (interleaved[c + channels*n]). Samples use the same PCM amplitude
 * units as rnnoise_process_frame(), must be finite and in [-32768, 32768],
 * and output must not alias interleaved. With learn_noise=1 the covariance
 * matrices are adapted before the frame weights are computed; with
 * learn_noise=0 they are frozen while analysis and rendering continue.
 *
 * Returns the VAD probability (same value as the mono processing path), or
 * -1 when the instance is not configured, a pointer is NULL or learn_noise
 * is neither 0 nor 1. On failure nothing is written and no state advances.
 * Does not allocate.
 */
RNNOISE_EXPORT float rnnoise_process_array_frame(DenoiseState *st, float *output,
                                                 const float *interleaved, int learn_noise);

/**
 * Inspect the spatial state of frequency bin bin (0..479).
 *
 * covariance_re/covariance_im receive the channels*channels Hermitian
 * covariance matrix in row-major order; weight_re/weight_im receive the
 * channels beamformer weights used by the most recently completed frame
 * (d/channels before the first frame). Returns 0 on success, -1 if the
 * instance is not configured, the bin is out of range or any output pointer
 * is NULL; in that case nothing is written. The query does not change the
 * audio state and does not allocate.
 */
RNNOISE_EXPORT int rnnoise_array_get_bin(DenoiseState *st, int bin,
                                         float *covariance_re, float *covariance_im,
                                         float *weight_re, float *weight_im);

#ifdef __cplusplus
}
#endif

#endif
