# Description
lossyWAV is a near-lossless audio processor which dynamically reduces the
bitdepth of the signal on a block-by-block basis. Bitdepth reduction adds noise
to the processed output. The added noise is adaptively shaped by default and can
alternatively be fixed noise shaped or white noise depending on command line
parameters.

When lossyWAV-processed output is compressed with supported lossless codecs, the
bitrate of the output file is significantly reduced compared to the lossless
original.

# Supported lossless codecs
 * FLAC
 * Wavpack
 * TAK
 * LPAC
 * MPEG-4 ALS
 * WMA Lossless

# Authors
Nick Currie: principal developer.

Special thanks go to:
* David Robinson for the publication of his lossyFLAC method, guidance, and the motivation to implement his method as lossyWAV.
* Horst Albrecht for ABX testing, valuable support in tuning the internal presets, constructive criticism and all the feedback.
* Sebastian Gesemann for the adaptive noise shaping method and the amount of help received in implementing it and also for the basis of the fixed noise shaping method.
* Tyge Lovset for the C++ translation initiative.
* Matteo Frigo and Steven G Johnson for libfftw3-3.dll contained in the FFTW distribution (v3.2.1 or v3.2.2).
* Mark G Beckett (Univ. of Edinburgh) for the Delphi unit that provides an interface to the relevant fftw routines in libfftw3-3.dll.
* Don Cross for the Complex-FFT algorithm originally used.

# Discussion
 * v1.4.0 discussion: http://www.hydrogenaud.io/forums/index.php?showtopic=107081

# Spectral error-budget mode (`--noise-mask`)

In addition to the upstream block-by-block bit reduction, lossyWAV now has an
offline spectral error-budget planner. Given a per-frequency error mask it
chooses one shared removed-bit count per codec block so that the spectrum of
the real output-vs-original PCM error stays under the mask for **every**
64-frame window of the whole file, including windows that straddle two codec
blocks. The result is still an ordinary `.lossy.wav`; with `--correction` the
ordinary `.lwcdf.wav` is written and `original == lossy + correction` sample
by sample. No new audio format is introduced.

## Command line

```
lossyWAV input.wav --noise-mask mask.txt [--noise-plan plan.csv] [--correction]
                  [--shaping off] [--silent] [--force] ...
```

* `--noise-mask <file>` enables the mode. The mask file contains exactly **33**
  whitespace-separated (spaces/tabs/newlines) finite non-negative decimal
  numbers, in order for DFT bins **k = 0..32** of the 64-point real DFT.
  Missing or extra tokens, `NaN`/`Inf`, negative values and unparseable tokens
  are fatal (non-zero exit) and no audio output is created or overwritten.
* `--noise-plan <path>` writes the final plan as UTF-8 CSV with the header
  `block,start,frames,bits` and one row per real codec block in order. It is
  only accepted together with `--noise-mask`.
* `--correction` produces the `.lwcdf.wav` exactly as in the normal mode.
* Noise shaping is the default adaptive ANS; `--shaping off` selects the
  unshaped rounding path. Other shaping modifiers are not accepted in mask mode.

## Frequency-bin units and the checked inequality

The mask units are **squared error in original integer PCM sample units**.
For every window start `s = 0, 32, 64, ...` with `s < N` (N = number of
frames per channel; samples past the end of the sound are treated as zero),
using the periodic-style Hann window exactly as

```
w[j] = 0.5 - 0.5*cos(2*pi*j/64),                 j = 0..63
E[k] = sum_{j=0..63} w[j] * error[s+j] * exp(-2*pi*i*k*j/64)
```

with `error[n] = candidateLossySample[n] - originalPcmSample[n]` (real integer
PCM values, not idealised rounding noise), the constraint for each bin is

```
|E[k]|^2 / 64^2 <= mask[k],      k = 0..32
```

There is **no factor of 2** for the non-DC bins. The numeric comparison allows
only the mandated margin `1e-9` absolute plus `1e-10` relative
(`measured <= mask + 1e-9 + 1e-10*mask`).

## Supported material and rejected options

Mask mode currently supports exactly the locatable/seekable subset used by the
task: **16-bit PCM WAV (format tag 1), 44.1 kHz, mono or stereo**, as a regular
file (not a pipe). The upstream sample-rate-dependent codec block grouping is
kept: at 44.1 kHz a full codec block is **512 frames**; the final short block
uses its real frame count. Other bit depths or sample rates, piped input
(`-`/stdin) and `--stdout` output are rejected before any output file is opened.

The mask mode keeps the default adaptive noise shaping (or `--shaping off`) and
the default protection settings. These usages are explicitly rejected:
`--scale`, `--feedback` (and its sub-options), `--maxclips`, `--midside`,
`--linkchannels`, `--check`, `--merge`, and non-default shaping modifiers
(`fixed`, `altfilter`, `cubic`, `nowarp`, shaping `scale`/`taps`/`extra`).
All older invocations without `--noise-mask` keep the original behaviour and
produce the same PCM as before (verified byte-for-byte on the fixed regression
material).

## Candidate generation and protection rules

For each block the existing input analysis is run unchanged (all configured
FFT analyses, spreading and the adaptive filter coefficient generation). The
block upper bound `u` is the **minimum `calc_bits_to_remove` over all real
channels**; every channel of the block uses the same candidate bit count
`b in 0..u`.

For each non-zero candidate the block's normal analysis-generated filter
coefficients are used and the per-pass filter initialisation state is reset,
so every candidate starts from the same point. The candidate is rendered
through the existing adaptive (or shaping-off) processing, including rounding
to even, clipping/limiting and the default protection judgements (rounding
clips, rounding-energy, noise-energy and shaping-clip thresholds). The achieved
error is taken from the **real rendered candidate PCM minus the original PCM**.

* `b = 0` is the exact-input candidate (the 0-bit store path preserves the
  original samples).
* If the single candidate pass at `b` would set the upstream retry condition
  (the normal `Remove_Bits()` loop would decrement the bit count and retry),
  that candidate is marked **unavailable**. It is never silently replaced by
  another bit count.
* Candidate trials are isolated: they do not change the analysis results, the
  generated coefficients, the block audio, the cross-block history or the
  cumulative statistics seen by later candidates.

Windows fully inside a block constrain that block's candidates. Each internal
codec-block boundary has exactly one 64-frame window straddling it (its start
is 32 frames before the boundary); that window is checked **as one window**
built from the previous block's last 32 error samples and the next block's
first 32 error samples of the two selected candidates — the two half-windows
are never measured separately or summed as energies.

## Global optimisation

A per-block greedy choice cannot see the boundary coupling, so the plan is
solved as a chain dynamic program over blocks:

* unary constraints: all windows owned by one block must pass for every
  channel;
* pairwise constraints: the single straddling window at each boundary must
  pass for every channel;
* domain: the available candidates `0..u` (protection-clean only);
* objective: maximise `sum(blockRealFrames * removedBits)`;
* tie break: among equal-score plans choose the lexicographically largest bit
  sequence when compared from block 0.

The planner evaluates the whole plan before writing audio. The selected plan
is then rendered once through the original WAV / correction / statistics
pipeline (the mask CLI re-executes the ordinary program with an internal
apply-plan CSV), so the written `.lossy.wav`/`.lwcdf.wav` and the reported
statistics contain only the final plan; rejected candidates are never
accumulated into the output statistics.

## Temporary files and cleanup

* During planning a temporary header-only probe WAV is created under
  `$TMPDIR` (or `/tmp`) via `mkstemp` and removed as soon as the planning
  sweep finishes.
* An internal apply-plan CSV (the same `block,start,frames,bits` layout) is
  created next to the probe temp files and passed to the re-executed apply
  pass; the apply process loads it and deletes it.
* The user-specified `--noise-plan` CSV is a persistent output and is not
  deleted.
* The regression harness (`task_support/noise_plan_cases.cpp`) creates one
  unique working directory per case under `$TMPDIR` and removes it (including
  CLI logs and generated WAV/CSV artifacts) when the case ends.

## Regression

```
bash task_support/run.sh target
```

builds the project with the native FFT, compiles
`task_support/driver.c` + `task_support/noise_plan_cases.cpp` against the unit
objects and runs the `spectral`, `optimum` and `pipeline` case groups, then
runs the original bit-depth-reduction baseline (`task_support/baseline.sh`).
The new cases generate non-stationary C++ audio and masks, verify every window
of real CLI products with an independent direct 64-point DFT, exhaustively
enumerate all candidate combinations for materials of at most four blocks
(including a deterministic local-greedy-loses boundary counterexample and the
lexicographic tie rule), cover unavailable-candidate exclusion, zero budget,
mono/stereo, short tails and invalid arguments, and check CLI WAV/correction/
CSV outputs plus sample-exact reconstruction.

