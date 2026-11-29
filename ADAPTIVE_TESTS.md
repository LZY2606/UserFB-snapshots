# Adaptive contract for libfreeaptx

`tests/adaptive_contract.c` is a standalone C regression for the adaptive
stages of the aptX / aptX HD codec: the quantized-codeword history, the dither
perturbation, and the inverse quantization plus prediction filter. It is built
by `task_support/build.sh` together with `task_support/main.c`, defines
`task_group()` for the three groups `dither`, `predictor` and `stream`, and uses
`TASK_CHECK` to report the actual comparison. It never defines `main()`.

Successful completion of a group prints `DONE <group> checks=<n>` (with a
non-zero count) and the driver then prints `PROCESS_COMPLETE`. A failed
comparison calls `task_check(0, ...)` which prints `CONTENT_MISMATCH` and exits
with status 42.

## Model independence

The expectations are produced by a reference model written inside the test
file. It does not share code with the production adaptive stages:

* The only symbols it consumes from the library are the numeric format tables
  (`all_tables` and `quantization_factors`). Those are format constants.
* It never calls `rshift32`, `rshift64`, `clip_intp2`, `aptx_generate_dither`,
  `aptx_invert_quantization`, `aptx_prediction_filtering`,
  `aptx_process_subband`, `aptx_reconstructed_differences_update`, or any
  packing helper to obtain an expected value. Production helpers appear only as
  the *sink* whose state is compared field by field.
  (`aptx_process_subband` in the predictor group is the object under test; the
  expected values next to it come from `ref_invert_quantize` and
  `ref_predict`.)
* The reference state is advanced from inputs only (quantized samples, dither
  values, and the bytes actually on the wire). It is never copied out of a
  production structure.
* The reconstructed-difference ring is kept in ordinary order
  (`history[beat % 24]`) and the reference writes out the per-tap read/write
  order explicitly, so the library's rotated `rd1`/`rd2` layout is not reused.

### Arithmetic vocabulary

The reference spells out the operations the codec performs instead of
re-using production macros:

* **floor division by 2^n**, computed as an integer quotient plus a
  non-negative remainder (C `/` truncates toward zero, so the quotient is
  corrected by one when the remainder is non-zero and the dividend is
  negative);
* **plain floor right shift** where the codec uses one (`m >> 7`, `m >> 22`,
  `... >> 19`);
* **rounded shift** (the `rshiftN` behaviour) rebuilt from the floor quotient
  and remainder and the two's-complement low bits of the operand: add a half
  when the dropped remainder reaches one half, and subtract one when the
  remainder is exactly one half and the low bit (bit n of the operand) is
  zero;
* explicit **two's-complement truncation to 32 bits** and **24-bit saturation**,
  applied as separate stages after each shift. `rshift64_clip24` truncates to
  32 bits and then saturates; the reference mirrors that truncation-then-clip
  order rather than clipping the 64-bit value.

## Coverage

### dither

* A long independent prior-codeword sequence (both formats) is folded into the
  32-bit `codeword_history`, and the resulting `dither_parity` and the four
  subband perturbations are compared at every beat.
* The sequence deliberately produces positive, negative and zero fields.
* A seed with the history top bits set forces a 32-bit wrap; the wrapped
  history, parity and perturbations are compared.
* An eight-beat (and repeated three times) sync check verifies the forced
  parity cadence (a `1` exactly every eighth codeword) and that `sync_idx`
  wraps modulo 8.
* Left and right channels start from different codewords and keep independent
  histories and perturbations.
* An explicit packing/unpacking **field plan** is used: the reference packs an
  independently built legal code and production unpacks the same bytes; every
  subband field must agree. The highest subband keeps only its even part in the
  bytes — its low bit is the parity feedback and is recovered from the
  quantized parity, not read from the stream. Repacking the unpacked code
  reproduces the bytes.

### predictor

* An independent reconstructed-difference history in ordinary order is run
  through each format and each of the four subbands.
* Per beat the test compares: the inverse-quantized reconstructed difference,
  `factor_select`, the quantization factor that is handed to the *next* beat,
  both pole weights, every zero weight, the reconstructed sample, the predicted
  difference and the predicted sample.
* The current beat uses the old quantization factor and the updated factor is
  left for the next beat, matching the production order.
* Input patterns include positive/negative alternation, exact zeros, a steady
  small signal followed by a sudden jump, values at the quantization limits,
  and a long full-range sequence that runs past 24 beats so the ring and the
  weight history wrap.
* Each rounding and 24-bit saturation is compared as its own stage, so a
  compensating error in two places cannot hide.

### stream

* Sustained stereo 24-bit audio is passed through the public `aptx_encode` and
  `aptx_decode` for both aptX and aptX HD, one four-sample group at a time.
* The reference model for each channel is driven **only** by the literal bytes
  the encoder produced (parsed with the explicit field plan). Nothing is
  re-encoded to obtain an expectation.
* After every codeword the decoder *and* the encoder adaptive states are
  compared with the model: codeword history, dither parity, dither, quantized
  sample, reconstructed difference, `factor_select`, quantization factor,
  predicted difference, predicted sample, reconstructed sample, pole weights
  and every zero weight.
* Encoder and decoder adaptive state are also compared directly with each
  other, in every subband: the decoder reconstructs exactly the differences the
  encoder fed into its own prediction filter, so the two states must be equal.
* Public behaviour: `aptx_encode` consumes whole groups and reports exactly one
  codeword per group; `aptx_encode_finish` writes the 23 trailing groups
  (90 samples rounded to 92) and resets the remainder; `aptx_decode` consumes
  all produced codewords and writes the de-latenced count
  (`(groups * 4 - 90) * 6` bytes); a drained decoder consumes and writes
  nothing more; a short finish buffer returns 0, writes a partial amount, and a
  later call continues until the same total; `aptx_reset` makes a context
  reusable and reproduces the initial codewords.
* Two encoder instances are interleaved and each keeps its own history; their
  histories must not cross-contaminate.
* The decoded PCM is lossy and is not required to equal the input; the QMF is
  not modelled separately.

## What is checked where, and the first difference

The test reports the first diverging field as
`<group> first difference: <role> <field> beat=<n> subband=<k> actual=... expected=...`.
For the two supplied mutation patches the first differences are:

| mutation                              | first group to fail | first differing field                                   |
|---------------------------------------|---------------------|---------------------------------------------------------|
| `history.patch` (history shifted 3)   | `dither`            | `codeword history`, beat 2                              |
| `lag.patch` (dot product uses `-i-1`) | `predictor`         | `predicted difference`, beat 2, subband 0               |

The `stream` group independently reaches the same two first differences
(`decoder codeword history` and `decoder predicted difference`, both at beat 2),
so a mutation is reported at the state that first diverges rather than only at
a final hash.

## Running

```
bash task_support/build.sh          # builds .task-build/target
.task-build/target dither           # DONE dither checks=...
.task-build/target predictor
.task-build/target stream
bash task_support/target.sh         # groups + the two mutation trees + baseline
```

`target.sh` copies the tree into a temporary directory, applies each mutation
patch, rebuilds, and requires the resulting binary to exit 42 with a
`CONTENT_MISMATCH` line for each copy; a build failure or crash does not count
as a detection. The fixed run files and the old baseline are left untouched.
