/* Copyright (c) 2026 The RNNoise task contributors */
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

#ifndef RNNOISE_LINKED_H
#define RNNOISE_LINKED_H

/*
 * rnnoise_linked.h - channel-linked RNNoise denoising for 1..8 channels.
 *
 * Why this exists
 * ----------------
 * A multichannel track is sometimes stored as L/R and sometimes converted to
 * mid/side before it reaches the effect chain.  Running one independent
 * mono RNNoise instance per channel makes unrelated pitch and neural-gain
 * decisions for every channel, and mixing the PCM down to mono first
 * destroys anti-phase (side) content.
 *
 * RnnoiseLinkedState keeps one full RNNoise analysis/synthesis workspace
 * per channel (high-pass memory, analysis window, original pitch history
 * and WOLA overlap-add tail) but makes every shared decision once, from
 * cross-channel averages of the same second-order statistics the mono
 * algorithm uses:
 *
 *   Ex  = mean_c Ex_c      (band energy of the analysis spectra)
 *   Ep  = mean_c Ep_c      (band energy of the pitch-period spectra)
 *   Cxp = mean_c Cxp_c     (unnormalized real band cross-correlation)
 *   Corr = Cxp / sqrt(0.001 + Ex*Ep)
 *
 * The pitch search (common LPC whitening coefficients derived from the
 * mean of the per-channel autocorrelations, coarse/fine search, doubling
 * removal and the single shared period/period-history state) averages all
 * inner products, correlations and energies across channels at identical
 * time indices before candidate ranking.  The aggregated features feed a
 * single cepstral history, the silence gate and a single RNN.  Pitch
 * enhancement coefficients and the post-enhancement energy normalization
 * are computed once from the aggregated statistics and the shared neural
 * gains and applied with the same interpolated coefficients to every
 * channel; the shared neural mask is then applied and each channel is
 * synthesized with its own WOLA tail.  No beamforming or downmix happens:
 * every input channel gets a corresponding output channel.
 *
 * This makes the processing equivariant under fixed real orthogonal
 * channel-basis changes Q (polarity flips, permutations, 45-degree
 * mid/side, ...): denoise(Q*x) == Q*denoise(x) whenever both the original
 * track and the Q-transformed whole track stay inside the accepted input
 * range.
 *
 * Usage
 * -----
 *   #include "rnnoise_linked.h"
 *
 *   RnnoiseLinkedState *st = rnnoise_linked_create(2);
 *   // Each call processes exactly 480 frames at 48 kHz.  For C channels
 *   // the buffers hold C*480 interleaved float samples, frame-major:
 *   //   in[frame*C + channel] / out[frame*C + channel].
 *   // Sample amplitudes use the same scale as rnnoise_process_frame():
 *   // the accepted range is [-32768, 32768] (16-bit-PCM scale).
 *   float in[2*480], out[2*480], vad;
 *   int rc = rnnoise_linked_process(st, out, in, &vad);
 *   if (rc != 0) { // invalid arguments/range; state and buffers untouched
 *   }
 *
 *   // Reuse the instance for another stream with the same channel count:
 *   rnnoise_linked_reset(st);
 *
 *   rnnoise_linked_destroy(st);   // NULL is accepted
 *
 * Real-time contract: create() performs all heap allocation and prepares
 * every per-channel workspace; process() and reset() never allocate or
 * free heap memory.  in == out is supported; no other aliasing between
 * in and out is supported.
 */

#if defined(WIN32)
#  if defined(RNNOISE_BUILD) && defined(DLL_EXPORT)
#    define RNNOISE_LINKED_EXPORT __declspec(dllexport)
#  else
#    define RNNOISE_LINKED_EXPORT
#  endif
#elif defined(__GNUC__) && defined(RNNOISE_BUILD)
#  define RNNOISE_LINKED_EXPORT __attribute__ ((visibility ("default")))
#else
#  define RNNOISE_LINKED_EXPORT
#endif

#ifdef __cplusplus
extern "C" {
#endif

/** Opaque linked multichannel denoiser state. */
typedef struct RnnoiseLinkedState RnnoiseLinkedState;

/**
 * Create a linked denoiser for @p channels interleaved channels.
 *
 * @param channels number of channels, must be in [1, 8].
 * @return new state, or NULL if @p channels is out of range or allocation
 *         fails.  The returned state must be released with
 *         rnnoise_linked_destroy().
 */
RNNOISE_LINKED_EXPORT RnnoiseLinkedState *rnnoise_linked_create(int channels);

/**
 * Destroy a linked state.  Accepts NULL (no-op).
 */
RNNOISE_LINKED_EXPORT void rnnoise_linked_destroy(RnnoiseLinkedState *st);

/**
 * Reset @p st to the state of a freshly created instance with the same
 * channel count (all per-channel histories, shared pitch/cepstral/RNN
 * state and observation counters cleared).  No heap allocation.
 *
 * @return 0 on success, -1 if @p st is NULL.
 */
RNNOISE_LINKED_EXPORT int rnnoise_linked_reset(RnnoiseLinkedState *st);

/**
 * Process one 480-frame block (10 ms at 48 kHz) of interleaved float PCM.
 *
 * @param st   linked state (must be non-NULL)
 * @param out  C*480 interleaved output floats (may alias @p in exactly)
 * @param in   C*480 interleaved input floats, frame-major
 * @param vad  receives the single shared VAD probability in [0, 1]
 *
 * Every input sample must be finite and within [-32768, 32768].  All
 * pointer/range/finiteness checks happen before any state advances: on
 * failure this returns -1 and leaves @p out, @p vad and the internal state
 * (hence all later output) unchanged.
 *
 * @return 0 on success, -1 for a NULL state/pointer or invalid input.
 */
RNNOISE_LINKED_EXPORT int rnnoise_linked_process(RnnoiseLinkedState *st,
                                                 float *out,
                                                 const float *in,
                                                 float *vad);

#ifdef __cplusplus
}
#endif

#endif /* RNNOISE_LINKED_H */
