# QMF Numerical Regression Contract

This document describes the independent QMF regression added under
`tests/` and `examples/`, how it is registered, and the boundaries of what
the public-path proof actually establishes.

## Files

| File | Role |
|---|---|
| `tests/qmf_reference.h` | Reference API and absolute-time history state. |
| `tests/qmf_reference.c` | Float/fixed reference kernels, independent rounding, coefficient tables (format constants, source and scale noted below). |
| `tests/qmf_contract.c` | Three contract groups (`analysis`, `synthesis`, `frames`) registered in `task_cases[]`/`task_case_count`. No `main`. |
| `examples/qmf_trace.c` | Public-API example writing a per-frame CSV trace. |
| `task_support/run.sh` | Builds and runs both configurations plus the example. `task_support/verify.sh` additionally rejects the three mutants. Its two temporary-file sites use explicit `.task-build/...` templates because bare `mktemp` on macOS targets a sandbox-denied directory. |

`tests/qmf_contract.c` includes `../task_support/check.h`. The build defines
`TASK_QMF_OBSERVE` for the target mode only; production code is byte-for-byte
unchanged with that macro off.

## Independence of the two filters

Analysis and synthesis are proven separately, and neither proof rests on the
other:

* **Analysis** is checked against the definition
  `y1[k] = sum_t h[t] x[2k+t-63]`,
  `y2[k] = sum_t (-1)^(t+1) h[t] x[2k+t-63]`, i.e. full 64-tap convolution,
  decimation by two, and the mirror high-pass. The reference stores the
  last 63 full-rate samples keyed by absolute time.
* **Synthesis** is checked against the definition
  `y[n] = 2 * sum_{t: (n-t) even} h[t] (x1[(n-t)/2] + s(n) x2[(n-t)/2])`
  with `s(n) = -1` for even `n`, `+1` for odd `n` (zero insertion), and
  sub-band history of 32 samples per band.

The reference never calls `qmf_decomp`/`qmf_synth`, never reproduces the
production symmetric-folding or four-output-unrolled loop, and a
round-trip analysis-then-synthesis is never used as evidence.

### Sample axes per layer

| Layer | Input axis | Analysis output axis | Synthesis input axis | Synthesis output axis |
|---|---|---|---|---|
| `qmf_decomp` | full rate, `N` | half rate, `k = 2k_input` | — | — |
| `qmf_synth` | — | — | half rate, 2 arrays of `N/2` | full rate |
| WB (`sb_decode`) | — | — | 160 low + 160 high | 320 |
| UWB inner WB | — | — | 160 + 160 | 320 |
| UWB outer (`sb_decode`) | — | — | 320 low + 320 high | 640 |

The `frames` group distinguishes the recursive layers by the production
`modeID` carried into the observation point (1 = WB, 2 = UWB). The UWB
outer layer's low band is the **inner layer's observed output**, advanced one
frame at a time with that layer's own arithmetic; the two layers are never
fused into a single ideal convolution.

## Coefficient tables

Format constants, read from `libspeex/sb_celp.c` and restated in
`tests/qmf_reference.c`:

* Float: `h0_float[64]`, scale 1.
* Fixed: `h0_q15[64]`, the fixed build's Q15 table; numerically
  `h0_q15[i] == round(h0_float[i] * 65536)`, i.e. Q15 of `2*h0_float`.
  Analysis uses it at Q15 against 16-bit data; the fixed synthesis therefore
  has **no extra 2× gain**. The float build's `2.f` factor is part of its
  normalisation only and is not transplanted to fixed.

## Fixed-point definition (independent of production macros)

`tests/qmf_reference.c` defines, without `PSHR32`/`SHR16`/`SHR32`/`SATURATE`:

* `qmf_ref_floor_shift(v, shift)`: floor division by `2^shift`, defined for
  negative numerators by magnitude division (`-(((-v)+d-1)/d)`).
* `qmf_ref_round15(v)`: add `16384`, floor-shift by 15, clamp to
  `[-32767, 32767]` (symmetric saturation, as the production `SATURATE32`).
* Input halving for analysis happens **before** convolution and is stored in
  the history, matching production's `h0_mem` scale.

Fixed results are compared point-for-point exactly. Float uses `double`
accumulation in the reference and tolerance `2e-5 * (1 + max|reference|)`.

### 32-bit accumulator bounds

* Analysis: `sum |h_q15| = 129902`; halved inputs are at most `8192`, so
  every partial accumulator is `<= 1,064,157,184 < 2^31`.
* Synthesis: `sum |h_q15| * (|x1|max + |x2|max) = 129902 * 16384 =
  2,128,314,368 < 2,147,483,647`.
* The contract tests assert these two bounds before running and use only
  signals that satisfy them.

### Rounding edge cases

Positive and negative odd accregates, the exact midpoint (`16384` and
`-16384`), the negative midpoint rule, and both saturation rails are checked
explicitly (`fixed-rounding`, `fixed-saturation`). Analysis rounding edges and
synthesis rounding edges each have their own case.

## Signals and blocks

Each filter gets single impulse (all four input phases), alternating signs,
asymmetric two-tone, deterministic random, and an active-head/silent-tail
block. Block lengths are multiples of 4 and at least 64 (`64`, `96`, `160`,
`640`), satisfying the production `N`, `M` constraints.

At least 24 blocks are exercised. Two instances with different histories run
interleaved for both analysis and synthesis, each retaining its own reference
state.

Synthesis is fed low-only, high-only, two different sequences, and the
special low==high cancellation case, so the trivial cancellation is not the
only evidence. For real memory, the next call's history slot (`mem[2*i+1]`)
and the surrounding guard ring are checked; the untouched even slots must
survive. Zero tails are fed until the finite filter output settles.

## Frames group and observation boundary

The `frames` group drives WB and UWB through `speex_encode_int` /
`speex_decode_int`, at least 16 frames each, inserting single loss,
consecutive losses and a recovery frame. It also feeds a legal NB bitstream
to a WB/UWB decoder: the leading zero wideband bit selects the null submode
and the decoder still runs its QMF synthesis. That path runs in a fresh
observation session with a throw-away decoder and zero history.

Under `TASK_QMF_OBSERVE` only, `sb_celp.c` calls four read-only hooks
immediately around each `qmf_synth` (normal decode, loss decode, null-mode
decode). They copy the pre-call two sub-band arrays and the post-call output
and do not mutate codec state or timing. The expectation is produced by the
same independent synthesis reference, advanced from its own retained history
and from the observed pre-call inputs; production intermediates are never
read back to refresh an expectation, no second decode is run to masquerade as
an observation, and lossy PCM is never treated as the original input.

Encoder/decoder lookahead is checked by the recursive relation, not by
shifting PCM:

* NB: encoder 40, decoder 40.
* WB: encoder `2*40 + (64-1) = 143`, decoder `2*40 = 80`.
* UWB: encoder `2*143 + (64-1) = 349`, decoder `2*80 = 160`.

On a mismatch the tests print

```
CONTENT_MISMATCH config=<float|fixed> group=<g> case=<name> layer=<layer>
                 frame=<n> first=<i> expected=<v> actual=<v>
```

and return `TASK_CHECK(0)`; the driver exits 4.

## Limits of the public-chain proof

* The frames observation proves that the two sub-band arrays actually handed
  to the real recursive `qmf_synth` produce the expected reconstructed
  frame. It does not claim the encoder's high-band analysis or the CELP
  quantisation are numerically exact — those are covered separately by the
  direct analysis group and by the shared `speex_encode_int`/`decode_int`
  round-trip.
* The frame-group expectation for the UWB outer layer relies on the inner
  layer's observed output, per frame, so each layer's rounding and saturation
  are included; a single ideal float convolution is deliberately not used.
* Bit-exactness is asserted only in the fixed build. The float build is
  checked to the stated tolerance, so a float-only path cannot be certified
  sample-exact by this contract.

## Example

`examples/qmf_trace.c` writes a caller-supplied CSV path, one row per frame
(`frame,samples,position,energy`), at least three data rows, with the
cumulative compensated coordinate derived from the reported decoder
lookahead. Each invocation uses a fresh output path.
