# Channel-linked RNNoise (`rnnoise_linked.h`)

This document describes the optional multichannel, channel-linked noise
suppression API added to RNNoise.  The original single-channel
`rnnoise.h` / `rnnoise_process_frame()` API, model weights and sound are
unchanged; the new API is built from the same shared analysis, pitch,
feature, RNN and synthesis engine in `src/denoise.c` and `src/pitch.c`.

## Why a linked API

Multichannel tracks are sometimes stored as L/R and sometimes converted
to mid/side before the effect chain.  Running one independent mono
RNNoise instance per channel makes unrelated pitch and neural-gain
decisions for every channel, and mixing the PCM down to mono first
destroys anti-phase (side) content.

`RnnoiseLinkedState` keeps one full per-channel workspace — high-pass
biquad state, analysis-window memory, the original full-rate pitch
history and the WOLA overlap-add tail — but makes every shared decision
once from cross-channel averages of the same second-order statistics the
mono algorithm uses:

```
Ex   = mean_c Ex_c     # band energy of the analysis spectra
Ep   = mean_c Ep_c     # band energy of the pitch-period spectra
Cxp  = mean_c Cxp_c    # unnormalized real band cross-correlation
Corr = Cxp / sqrt(0.001 + Ex*Ep)
```

The pitch path is linked end to end:

1. Every channel completes its original downsampling.
2. The mean of the per-channel autocorrelations drives one set of LPC
   whitening coefficients; the same coefficients whiten every channel.
3. The original coarse search, fine search, doubling removal and
   previous-period/gain continuation rules run on inner products,
   correlations and energies averaged across channels at identical time
   indices; no per-channel normalization happens before candidate ranking.
4. There is exactly one period and one shared period/gain history; each
   channel builds its own period spectrum `P_c` from its own high-pass
   history at that common period.
5. The aggregated 42 features feed one shared cepstral history, the
   silence gate and a single RNN (never one network per channel).
6. Pitch enhancement coefficients are computed once from the aggregated
   statistics and the shared 22 gains; the same interpolated coefficients
   are applied to every channel's `X_c + r*P_c`.  The enhanced band
   energies are averaged across channels to form one common energy
   correction, and the shared neural mask is applied before each channel
   is synthesized with its own WOLA tail.

No downmix or beamforming occurs: every input channel gets a
corresponding output channel, and anti-phase content is preserved.

This construction is equivariant under fixed real orthogonal channel
basis changes `Q` (polarity flips, permutations, 45-degree mid/side,
non-trivial 6-channel rotations, ...):

```
denoise(Q * x) == Q * denoise(x)
```

up to floating-point evaluation order, whenever both the original track
and the whole `Q`-transformed track stay inside the accepted input range.

## API

```c
#include "rnnoise_linked.h"

RnnoiseLinkedState *rnnoise_linked_create(int channels); /* 1..8, NULL on error */
void                 rnnoise_linked_destroy(RnnoiseLinkedState *st); /* NULL ok */
int                  rnnoise_linked_reset(RnnoiseLinkedState *st);    /* 0 / -1 */
int                  rnnoise_linked_process(RnnoiseLinkedState *st,
                                           float *out, const float *in,
                                           float *vad);              /* 0 / -1 */
```

* Every `rnnoise_linked_process()` call processes exactly **480 frames at
  48 kHz** (10 ms).  For `C` channels the buffers contain `C*480`
  interleaved `float` samples, frame-major:
  `in[frame*C + channel]`, `out[frame*C + channel]`.
* Sample amplitudes use the same scale as `rnnoise_process_frame()`
  (16-bit-PCM scale); every input sample must be finite and within
  `[-32768, 32768]`.
* On success the function returns `0` and writes one shared VAD
  probability in `[0, 1]`.  On any NULL state/pointer, non-finite sample
  or out-of-range sample it returns `-1` **before any state advances**;
  `out`, `*vad` and all internal histories are left untouched, so the
  next valid call continues exactly as if the bad call never happened.
* `in == out` is supported (input is staged before output is written).
  No other aliasing between `in` and `out` is supported.
* `rnnoise_linked_reset()` clears all per-channel and shared histories
  and observation counters, restoring a fresh instance with the same
  channel count.
* `create()` performs all heap allocation and prepares every workspace;
  `process()` and `reset()` never allocate or free heap memory, so the
  real-time path has no allocation latency.
* Different instances own independent model (RNN) and channel histories;
  the only shared state is the read-only FFT/window/DCT tables and the
  const model weights.

### Minimal example

```c
RnnoiseLinkedState *st = rnnoise_linked_create(2);
float in[2 * 480], out[2 * 480], vad;
for (int frame = 0; frame < nframes; frame++) {
    fill_interleaved_stereo(in, frame);
    if (rnnoise_linked_process(st, out, in, &vad) != 0) {
        /* invalid sample/range: buffers and state unchanged */
    }
    consume_interleaved_stereo(out, vad);
}
rnnoise_linked_reset(st);          /* reuse for another stream */
rnnoise_linked_destroy(st);
```

## Building and testing

The task harness builds the static library with CMake and compiles the
registered C test suite (no `main()` in the test file;
`task_support/driver.c` supplies it):

```sh
bash task_support/run.sh baseline   # original mono path + L/R vs mid/side demo
bash task_support/run.sh target     # builds lib, runs tests/linked_denoise.c,
                                    # then the baseline binary
```

The target gate prints one `GROUP <basis|pitch|stream|legacy> ...
COMPLETE` line per group and a final `TARGET_COMPLETE cases=N` line.

The test can also be built directly against the CMake static library:

```sh
cc -std=c99 -O2 -I. -Iinclude -Isrc \
   tests/linked_denoise.c task_support/driver.c \
   .task-build/libtaskrnnoise.a -lm -o /tmp/linked_tests
/tmp/linked_tests
```

The four registered groups contain real assertions:

* **basis** — an independent double-precision 960-point DFT with the
  upstream band weighting checks the aggregated `Ex/Ep/Cxp/Exp`, the
  common enhancement coefficients and the common normalization;
  orthogonal-basis equivariance is checked for identity, polarity flip,
  permutation, legal 45-degree mid/side and a deterministic 6x6
  nontrivial orthogonal matrix using the sample tolerance
  `0.05 + 5e-4*|expected|` and the statistic tolerance
  `2e-5 + 2e-4*|expected|`; full-scale samples that overflow under a
  45-degree basis change are rejected with sentinel outputs untouched and
  valid continuation verified.
* **pitch** — exact anti-phase preservation through the public API with
  the naive average-PCM route shown to lose the side content; a silent
  channel plus an independent autocorrelation/LPC oracle checks the common
  whitening (the two-channel mean-ac coefficients are bit-identical to the
  one-channel run); distinct voices verify the shared norm differs from
  per-channel corrections; alternating energy dominance verifies the one
  common period follows the loud voice and switches blocks.
* **stream** — active/sufficient-silence/re-onset lifecycle with RNN
  freeze/resume semantics, in-place (`in == out`) processing,
  interleaved instances of different channel counts, invalid-call
  continuation, reset-equals-fresh-create, and exact per-frame transform
  (`C` analysis + `C` pitch-spectrum + `C` inverse transforms) and
  shared-RNN call counts.
* **legacy** — linked C=1 output is bit-identical to
  `rnnoise_process_frame()` on the same mono PCM (and the VAD matches);
  identical content replicated to C=2/C=4 channels makes every channel
  match the old mono output; the upstream baseline scenario and the
  shipped model weight layers are re-checked.

## Read-only observation hook

For test/debug builds, `src/linked_obs.h` (internal header, not part of
the installed public API) exposes `rnnoise_linked_observations(st)`, a
read-only block with lifetime counters (frames, the three transform
types, RNN calls, silence frames), the last aggregated and per-channel
band statistics, the common autocorrelation/LPC coefficients, the common
period/pitch gain, the 42 features, the 22 gains and the interpolated
enhancement/normalization/mask tables.  It does not change the public
`rnnoise_linked.h` ABI or the processing behaviour.

## Files

* `include/rnnoise_linked.h` — public linked API and usage contract.
* `src/rnnoise_linked.c` — state lifecycle, validation, interleaving and
  the real-time no-allocation process entry.
* `src/rnnoise_engine.h` — shared `RnChannel`/`RnShared` workspace types
  and the common frame engine declaration.
* `src/denoise.c` — the shared analysis/features/common pitch
  enhancement/synthesis engine used by both the legacy mono API and the
  linked API (the legacy `DenoiseState` now embeds one `RnChannel` and
  one `RnShared`).
* `src/pitch.c` / `src/pitch.h` — the original decimation/LPC stages plus
  the cross-channel-averaged linked pitch search and doubling removal,
  sharing the upstream ranking/correlation kernels.
* `src/linked_obs.h` — optional read-only instrumentation.
* `tests/linked_denoise.c` — the registered `basis/pitch/stream/legacy`
  assertions (no `main`).
