# Independent CNG numerical contract

This document describes the independent fixed-point model in
`tests/cng_reference.c` / `tests/cng_reference.h`, the contract cases in
`tests/cng_contract.c`, and the mutation detector in
`tests/check_cng_variants.sh`.

The protected object is the in-repo Annex B fixed-point path:
`computeComfortNoiseExcitationVector()` and the gain / seed state machine in
`decodeSIDframe()`, both reached through `bcg729Decoder()`.  The production
algorithm and the public interface are unchanged.

## What the model is, and what it is not

The model is an independent re-implementation of the CNG arithmetic, written
from the published recipe and the semantics of the ITU reference code.  It
maintains its own

* 154-sample past excitation,
* 16-bit random seed,
* received and smoothed SID gains,
* previous-frame-active flag,

and advances them itself from one CNG frame to the next.  It never calls
`cng.c`, `utils.c` (`pseudoRandom`), `decodeAdaptativeCodeVector.c`
(`computeAdaptativeCodebookVector`), `g729FixedPointMath.h`, or any operation
macro from the library.  The only production artefacts it reads are bare
format tables — `b30` and `SIDGainCodebook` — copied verbatim as `static const`
arrays in `cng_reference.c` (the contract tests `cng_ref_sid_gain()`).

### Deliberate boundaries

* **Speech is not proved here.**  For active frames the timeline cases call the
  real `bcg729Encoder` / `bcg729Decoder`; the resulting excitation history is
  the seed material for a CNG segment, not a modelled quantity.
* **SID LSP decoding is not proved here.**  The SID payload's LSP fields go
  through production `decodeSIDframe`; only the *gain* is derived
  independently (`SIDGainCodebook[idx]`, the same table the production path
  indexes with `(bitStream[1] >> 1) & 0x1F`).
* **History handoff is one-shot per segment, from another instance.**  The
  timeline cases build an explicit event list (speech frames, SID, untransmitted,
  erasure, speech, SID) and replay it in a dedicated *reference* decoder.  At the
  first CNG frame after speech (and again after speech resumes) the model reads
  the reference decoder's 154-sample excitation **once**, before that CNG frame
  is applied; the seed is set to `11111` and both gains to 0.  From then on the
  model advances every CNG frame in the segment itself, owns the seed and the
  gain smoothing, and never re-reads production excitation or gain state.  The
  decoder under test (`dut`) is driven by the same events and compared field by
  field after every CNG frame.  Because every replay instance is fed the same
  precomputed payloads, an interleaved run of several instances reproduces each
  solo run frame for frame.

## Formulas the model pins

Integer widths matter; the model makes every step explicit.

### Random generator (spec 4.4.4 eq 96)

```
seed[n] = (13849 + 31821 * seed[n-1]) mod 2^16          (uint16 wrap)
```

`cng_ref_pseudo_random()` is the only source of randomness.

### Per-subframe seed consumption order

For each of the two 40-sample subframes:

1. `w0 = next()`; fractional delay `t = (w0 & 3) - 1`, remapped `2 -> 0`
   (so `t ∈ {-1,0,1}`); integer delay `k = ((w0 >> 2) & 0x3F) + 40 ∈ [40,103]`.
2. Impulses 0,1 from `r = w0 >> 8`: `pos0 = (r&7)*5`, `s0 = (r>>3)&1`,
   `pos1 = (r>>4 & 7)*5 + 1`, `s1 = (r>>7)&1`.
3. `w1 = next()`: `pos2 = (w1&7)*5+2`, `s2 = (w1>>3)&1`,
   `pos3 = ((w1>>4)&1) + 3 + ((w1>>5)&7)*5`, `s3 = (w1>>8)&1`.
4. `w2 = next()`: adaptive gain `Ga = (w2 & 0x1FFF) << 1` (Q15, < 0.5).
5. Gaussian term: 40 samples, each the sum of 12 consecutive `next()` words
   cast to signed 16-bit, accumulated in 32 bits, then `>> 7`.

### Adaptive codebook vector (spec 4.1.3 fractional interpolation)

With `t ∈ {0,1,2}` (mapped from the fractional delay above; `+1` reads from
`k+1` with `t=2`, `0`/`-1` read from `k` with `t=0`/`1`):

```
v(n) = Σ_{i=0..9} u(n-k-i)*b30(t+3i) + u(n-k+1+i)*b30(3-t+3i)
v(n) = SATURATE( PSHR( acc, 15 ), 32767 )       // acc in Q15
```

The vector is written **in place** into the excitation buffer, so a delay of
40 can read samples produced by the current subframe.  That aliasing is part
of the behaviour, not an artefact.

### Gaussian scaling

```
Gg = MULT16_32_Q15( 25905, g729InvSqrt_Q0Q31(Eg) )   // 25905 = 1/2*sqrt(40) in Q1.13
Gg = MULT16_32_Q15( targetGain, Gg )                 // targetGain in Q3, Gg in Q17
g' = sign * SATURATE( PSHR( MULT16_32_Q15(|g|, Gg), 2 ), 32767 )
```

`g729InvSqrt_Q0Q31` is rebuilt from the cubic polynomial for `sqrt(x)` in Q7
(`C0=3634, C1=21173, C2=-12627, C3=4204`, `k = (19 - clz(x)) >> 1`) followed by
a `<<24` and divide — the model's `ref_sqrt_q0q7` / `ref_inv_sqrt_q0q31`.

### Four fixed impulses and the quadratic gain

The fixed codebook is four unit-height impulses.  Over the excitation
`e = v*Ga + gaussian` (saturated to 16 bits), with `s_i ∈ {±1}`:

```
Ea = Σ e[n]^2
Ei = Σ_i s_i * e[pos_i]
K  = targetGain * ((40 * targetGain) >> 3)            // Q3, 32-bit wrap
delta = Ei^2 + ((K - 8*Ea) >> 1)                      // 64-bit; 8*Ea truncated to 32 bits
```

**Negative-discriminant fallback.**  When `delta < 0` the adaptive
contribution is discarded (`e[n] = gaussian[n]`), and `Ei` is *re-accumulated*
on top of the value carried from the adaptive+gaussian pass — the production
code does **not** reset `Ei` to zero.  Then

```
delta = Ei^2 + MULT16_32_P15(24576, K)                // 24576 = 3/4 in Q15
```

This starting point is exactly what an ideal float energy formula would get
wrong, so it is pinned separately (see `excitation` cases).

**Even scaling of the discriminant.**

```
scale = 0
while delta >= 2^31: delta >>= 1; scale++
if scale odd:       delta >>= 1; scale++              // force even
root = g729Sqrt_Q0Q7(delta)                           // Q(7 - scale/2)
Ei   = SVSHR32(Ei, scale/2 - 7)                        // signed shift, may be left
x1 = root - Ei
x2 = -(root + Ei)
Gf = (|x2| < |x1|) ? x2 : x1                           // smaller magnitude
Gf = VSHR32(Gf, 2 + 7 - scale/2)                       // signed root rescaling, /4
e[pos_i] += s_i ? Gf : -Gf                             // store truncated to 16 bits
```

The "even scaling" and the signed `SVSHR32` / `VSHR32` on `Ei` and `Gf` are
the integer-order details the contract protects.  The model does not use a
float energy expression as the expectation.

### Gain smoothing and seed reset

```
first SID after active speech:  smoothed = received
otherwise:                      smoothed = (smoothed - smoothed/8) + (received/8)   (truncating >>3)
```

`bcg729Decoder` re-seeds `CNGpseudoRandomSeed = 11111` (and sets
`previousFrameIsActiveFlag = 1`) on every active frame.  A SID frame sets the
flag to 0.  An untransmitted frame (NULL, length 0, `SIDFrameFlag=1`) and an
erasure while inactive (`NULL`, `frameErasureFlag=1`) reuse the last received
gain and continue the same seed; an erasure while active is routed by
production to the speech path and is not a CNG frame.

After every decoded frame the decoder shifts the excitation history left by 80
samples; the model's `cng_ref_shift_history()` mirrors that `memmove`.

## Hand-worked four-impulse example

Take `word0` with its low byte `0x00` (the fractional and integer delay fields
are zero here, so the impulse fields start at `r = 0x00`), and a second word
`word1 = 0x1B6D`.

First two impulses (from `word0 >> 8`):

| step | value | position | sign |
|------|-------|----------|------|
| `pos0 = (0x00 & 7)*5` | 0 | 0 | |
| `s0  = (0x00 >> 3) & 1` | 0 | | 0 |
| `pos1 = ((0x00 >> 4) & 7)*5 + 1` | 1 | 1 | |
| `s1  = (0x00 >> 7) & 1` | 0 | | 0 |

Last two impulses (from `word1 = 0x1B6D`):

| step | expression | value |
|------|------------|-------|
| `pos2` | `(0x6D & 7)*5 + 2 = 5*5 + 2` | 27 |
| `s2` | `(0x6D >> 3) & 1`, with `r` now `0x36D` -> low bit of `0x36D & 1` | 1 |
| `pos3` | `((0x1B6 >> 4) & 1) + 3 = 0 + 3`, then `r = 0x0DB`, `+= (0x0DB & 7)*5 = 3*5` | 18 |
| `s3` | `(0x0DB >> 3) & 1 = 0x1B & 1` | 1 |

So the four impulses are `(pos, sign) = (0,0), (1,0), (27,1), (18,1)`, which is
exactly what `excitation impulse_layout` asserts.  A zero word gives
`(0,1,2,3)` with all-positive signs, also asserted.

## How to read a failure

Every content comparison goes through `report_content()`.  The first mismatch
prints one line to stderr:

```
CONTENT_MISMATCH instance=<case> frame=<n> subframe=<s> field=<name> \
expected=<model value> actual=<production value>
```

and the enclosing `TASK_CHECK` prints `FAIL tests/cng_contract.c:<line> ...`,
followed by the process exit status 4 (driver: a case returned non-zero).
Fields are:

* `excitation` / `exc` — one generated sample, `subframe` 0 or 1 (or the flat
  sample index/40).
* `seed` — the CNG pseudo-random seed after the frame.
* `receivedSIDGain`, `smoothedSIDGain` — the gain state (field strings as
  printed: `receivedSIDGain` in the timeline group, `smoothedSIDGain`).
* `excitation_history` — sample `subframe` (0..3) of the retained 154-sample
  past excitation, compared after every CNG frame.
* `activeFlag` — `previousFrameIsActiveFlag`.

Read `expected` as the independent model's value and `actual` as what the
in-repo code produced.  Because the model is the oracle, a failure is a real
behavioural divergence, not a tolerance issue.

### Coverage that makes the comparisons meaningful

`excitation branch_coverage` sweeps a deterministic grid and prints:

```
CNG_REFERENCE_COVERAGE frames=... pos=... neg=... rootLow=... rootHigh=...
                     fracNeg1=... fracZero=... fracPos1=... feedback=...
```

It asserts each counter is non-zero, proving the point-by-point comparisons
actually reached both discriminant signs, both root choices, all three
fractional phases, and subframe-2 feedback into subframe-1 output.  On the
current sources this is roughly `pos≈658 neg≈782 rootLow≈696 rootHigh≈744
feedback≈460` out of 1440 subframes.

## Mutation detector

`tests/check_cng_variants.sh` builds the normal sources (must pass with
`TARGET_COMPLETE`), then two isolated copies of `tests/cng_reference.c`:

1. **large_root** — the quadratic root of larger magnitude is chosen.
2. **subframe_seed** — `e->seed` is reset to `11111` at the start of subframe 2.

Each variant must compile and then fail with a well-formed `CONTENT_MISMATCH`
naming `instance=`, `frame=`, `subframe=`, `field=`, `expected=`, `actual=`.
A build error, crash, empty log or missing file is reported as a failure of the
detector, not a detection.  The script finishes with `CNG_VARIANTS_OK`.

## Running

```
bash task_support/run.sh target && bash tests/check_cng_variants.sh
```

The first command builds the two new C files, runs the three groups
(`excitation`, `timeline`, `isolation`) and then the original
speech/CNG-startup baseline (`task_support/baseline.c`) against the same
library.
