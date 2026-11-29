FFTConvolver
============

FFTConvolver is a C++ library for highly efficient convolution of
audio data (e.g. for usage in real-time convolution reverbs etc.).

- Partitioned convolution algorithm (using uniform block sizes)
- Optional support for non-uniform block sizes (TwoStageFFTConvolver)
- No external dependencies (FFT already included)
- Optional optimization for SSE (enabled by defining FFTCONVOLVER_USE_SSE)

FeedbackConvolver
-----------------

`FeedbackConvolver` (see `FeedbackConvolver.h`) adds a coupled, sample-accurate
feedback matrix to the partitioned convolver. Both the old `FFTConvolver` and
the new feedback path share the partitioned production kernel in
`ConvolverCore.h`; the public APIs and the numerical behaviour of
`FFTConvolver` / `TwoStageFFTConvolver` are unchanged.

The processor implements

    u_i[n] = x_i[n] + sum_j F_ij * y_j[n]
    y_i[n] = sum_k h_i[k] * u_i[n-k]        (u_i[n] = 0 for n < 0)

- **Matrix layout.** `ir` is channel-first: `channels * irLen` taps, channel
  `i` occupying `[i*irLen, (i+1)*irLen)`. The feedback matrix `F` is row-major:
  `channels * channels` values, `F_ij` at `feedback[i*channels + j]`. Both are
  copied by `init()`. `channels` is 1..8, `B` is a power of two in 8..256 and
  `irLen` is 1..65536.

- **Stability.** A configuration is accepted only if every row satisfies
  `sum_k |h_i[k]| * sum_j |F_ij| <= 0.95`. `setFeedback()` applies the same
  condition. Rejected `init()`/`setFeedback()` calls leave the previous
  configuration, PCM history and counters untouched; all coefficients must be
  finite.

- **Update timing.** `setFeedback()` may be called between two `process()`
  calls. The new matrix is used from the next frame's `u` onwards: already
  committed `u` values and the reverb tail are preserved, never recomputed.

- **Processing.** The first `min(B, irLen)` taps - including the coupled
  instantaneous term `h_i[0]` - are evaluated directly. The simultaneous
  per-frame system `(I - F diag(h[0])) u = x + F past` is solved exactly (small
  dense solve, no iterative approximation), and all channels are solved before
  any output is committed. Longer tails are processed by the shared AudioFFT
  partition kernel once every `B` solved frames per channel, so a full block is
  transformed per `B` frames rather than per host callback or sample.

- **Statistics and real time.** `stats().frames` counts processed output frames;
  `stats().tailBlocks` counts complete long-tail blocks committed to the
  partitioned kernel, i.e. `channels * floor(frames / B)` when `irLen > B` and
  0 otherwise. `process()`, `setFeedback()` and `reset()` allocate nothing and
  take no locks; `reset()` clears history and counters but keeps the last valid
  IR/F. Before a successful `init()` the provided outputs are zeroed for the channel
  count of the most recent `init()` attempt (if any) and nothing advances.
