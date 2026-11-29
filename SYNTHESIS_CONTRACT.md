# Short-term synthesis contract

Independent numerical evidence for the short-term synthesis chain of the
libgsm decoder:

```
LARc[0..7] -> LARpp -> LARp (four interpolated segments)
           -> rp[0..7] -> 8th-order lattice -> de-emphasis -> PCM
```

The goal is diagnostic, not corrective: the production algorithm, the
public API and the existing tests are unchanged.  When the integer
implementation is tuned, this contract says exactly which instance,
frame, sample, lattice stage or state is the first to diverge.

## Scope

* Ordinary 33-byte GSM frames (the `gsm_implode` / `gsm_decode` integer
  path with `-DSASR -DWAV49`).
* The integer short-term synthesis path only.  `WAV49` half-frame packing
  is present in the build but never selected at run time, `FAST`,
  `USE_FLOAT_MUL` and `LTP_CUT` are not exercised and not modified.

Out of scope: the encoder, the analysis filter, RPE and long-term
synthesis as *reference* sources.

## Files

| file | role |
| --- | --- |
| `tests/lattice_model.h` | model API and integer rules |
| `tests/lattice_model.c` | self-contained reference implementation |
| `tests/lattice_contract.c` | `task_cases` / `task_case_count` for the driver |
| `tests/hooks.h` | test-only read-only `lattice_observe()` snapshot |
| `SYNTHESIS_CONTRACT.md` | this document |

`tests/lattice_model.c` includes no production header and calls no
`gsm_*` routine or `GSM_*` macro. `tests/hooks.h` is inert unless
`LATTICE_CONTRACT_OBSERVE` is defined, which only the contract
translation unit does; ordinary builds gain no callback, no extra state
and no new symbol.

## Fixed-point rules used by the model

All intermediates are `int64_t`.  The model spells out the arithmetic
that the production code expresses with implementation-defined right
shifts, signed/unsigned truncation and macros.

| rule | definition |
| --- | --- |
| `model_floor_div_pow2(x, n)` | mathematical `floor(x / 2^n)` for all signs; the rule behind every `SASR(x, n)` |
| `model_narrow16(x)` | low 16 bits of `x` as a signed value (two's-complement wrap) |
| `model_sat16(x)` | clamp to `[-32768, 32767]` (`GSM_ADD` / `GSM_SUB`) |
| `model_q15_raw(a, b)` | `floor((a*b + 16384) / 2^15)` (the `GSM_MULT_R` argument) |
| `model_q15_macro(a, b)` | `model_narrow16(model_q15_raw(a, b))`; what the `GSM_MULT_R` macro yields when its `int` result is stored into a 16-bit word (used by LAR decode and de-emphasis) |
| `model_q15_lattice(a, b)` | same, except `MIN_WORD * MIN_WORD = MAX_WORD`, matching the explicit guard inside the hand-written synthesis lattice |

Two distinct Q15 results exist in production: the macro narrows (never
saturates), while the lattice narrows but special-cases
`MIN_WORD * MIN_WORD`.  The model keeps the two apart.

### LAR decode

For `i = 0..7`:

```
t = sat16(LARc[i] + K_MIC[i])
t = narrow16(t << 10)
t = sat16(t - K_B2[i])            K_B2 = {0,0,4096,-5120,188,-3584,-682,-2288}
t = q15_macro(K_INVA[i], t)       K_INVA = {13107,13107,13107,13107,19223,17476,31454,29708}
LARpp[i] = sat16(t + t)
```

`K_MIC = {-32,-32,-16,-16,-8,-8,-4,-4}`.

### Segment map `0..12 / 13..26 / 27..39 / 40..159`

The four blocks are applied to samples `[0,13)`, `[13,27)`, `[27,40)`,
`[40,160)`.  For each coefficient, with `P = LARpp(previous)` and
`C = LARpp(current)`:

| block | `LARp` |
| --- | --- |
| `0..12` | `sat16(sat16(floor(P/4) + floor(C/4)) + floor(P/2))` |
| `13..26` | `sat16(floor(P/2) + floor(C/2))` |
| `27..39` | `sat16(sat16(floor(P/4) + floor(C/4)) + floor(C/2))` |
| `40..159` | `C` |

The shifts are applied to each source *before* the addition.  For
negative odd inputs this differs from adding first and shifting the sum;
the `segment_maps` case asserts both the correct values and that a
merged-add reference disagrees.

### Reflection coefficients `LARp -> rp`

```
m = (p == MIN_WORD) ? MAX_WORD : |p|
mapped = m < 11059  ? narrow16(m << 1)
       : m < 20070  ? m + 11059
       :              sat16(floor(m/4) + 26112)
rp = (p < 0) ? -mapped : mapped
```

## Lattice model

The lattice is an explicit `[time][stage]` grid, not the production
in-place loop:

* `back[t][j]` snapshots the whole old back vector `v[j]` before any stage
  is touched.
* `front[t][s]` records the forward partial result `sri`.
* for stage `s = 0..7`, coefficient index `j = 7 - s` (the production order
  `7,6,...,0`), with the old back value `u = back[t][j]`:

```
fwd_q15  = q15_lattice(rp[j], u)
sri_next = sat16(sri - fwd_q15)
back_q15 = q15_lattice(rp[j], sri_next)
new_v[j+1] = sat16(u + back_q15)
sri = sri_next
```

After the loop, `sr[t] = sri` and `v[0] = sri`; the new `v[j+1]` values
are committed only after all eight stages.  The model stores the
unsaturated product, the Q15 result and the saturated value for both the
forward (subtract) and backward (add) branches at every stage.

Because the old back vector is snapshotted first, the model cannot
reproduce the production aliasing where `v[i]` is overwritten while
`v[i]` and `v[i+1]` are still read; the `lattice_time` mutation is
rejected precisely because it moves `v[i+1]` into the old-memory read.

## De-emphasis

```
for each sample:
    filtered = q15_macro(msr, 28180)
    msr      = sat16(sr + filtered)
    out      = narrow16(sat16(msr + msr) & 0xFFF8)
```

`msr` is model-owned and carried across frames.

## Frame source and comparison protocol

Frames are not produced by encoding audio.  A fixed legal field plan of
eight frames supplies `LARc[8]` and, per subframe, `Nc`, `bc`, `Mc`,
`xmaxc`, `xmc[13]`.  The plan is packed with `gsm_implode` into an
ordinary 33-byte frame and decoded with `gsm_decode`.

The eight frames are arranged so the short-term chain sees:

* a silent prefix (`LARc 0` all zero, frame 0),
* alternating high/low LARc excursions (frames 1, 2, 4),
* a mid-range transition (frame 3),
* a weak-excitation tail (frames 6 and 7: low `xmaxc`, `xmc` near 3/4).

To obtain the short-term excitation `wt[160]`, RPE decoding and long-term
synthesis run on separately initialised helper contexts, persisting across
all eight frames exactly as they would inside `gsm_decode`.  These helpers
are *not* the reference: `wt` is their only contribution, and the model
recomputes coefficients, lattice and de-emphasis from its own state.

Two instances run per scenario:

* instance 0 starts from zero history;
* instance 1 starts from a non-zero history (seed `LARpp`, `v[0..8]`,
  `msr`), injected once through `model_state_seed()` and, for the
  production decoder, written once into the corresponding `gsm_state`
  fields as an initial condition.

The frames are consumed frame-major, instance-minor.  After every frame
the contract compares, against the model:

* all 160 PCM samples,
* all nine lattice memory values `v[0..8]`,
* both LAR histories (the slot read as previous and the slot just
  decoded as current),
* the de-emphasis memory `msr`.

The direct short-term entry `Gsm_Short_Term_Synthesis_Filter` is then run
on a fresh zero-history context with the same `wt`, and its pre-de-emphasis
frame, nine `v` and decoded `LARpp` are reconciled with a one-frame model
run from the same zero history.  This ties the public `gsm_decode` path to
the direct entry without either one supplying expectations to the other.

## Coverage

Registered cases: 8 (coefficients 2, lattice 3, stream 3).

| group | case | checks |
| --- | --- | ---: |
| coefficients | `lar_decode` | 41 |
| coefficients | `segment_maps` | 112 |
| lattice | `grid_a` | 81 |
| lattice | `saturation` | 92 |
| lattice | `stage_order` | 6 |
| stream | `zero_history` | 9 |
| stream | `nonzero_history` | 9 |
| stream | `boundaries` | 995 |
| **total** | | **1345** |

Per stream instance, over eight frames, the comparisons are:

| quantity | per frame | per instance | both instances |
| --- | ---: | ---: | ---: |
| PCM samples | 160 | 1280 | 2560 |
| lattice `v[0..8]` | 9 | 72 | 144 |
| LAR history values | 16 | 128 | 256 |
| `msr` | 1 | 8 | 16 |

(LAR history = 8 previous + 8 current per frame.)  The direct-entry
reconciliation (160 pre-de-emphasis samples, 9 `v`, 8 `LARpp` per frame)
runs in the same loop against the same reference, before the model's own
next frame is built.  The per-instance totals above are asserted by
`TASK_CHECK` so no frame can be skipped silently.

The dedicated cases additionally cover:

* negative-odd shift-then-add vs add-then-shift in all three interpolating
  segments;
* the three-segment reflection-coefficient map, including thresholds
  `11059`/`20070`, `MIN_WORD`, and the saturating `+ 26112` branch;
* per-stage multiply/Q15/saturation at 32767 / MIN_WORD extremes, and a
  saturated stage followed by continued recursion;
* the exact 13 / 27 / 40 sample cuts, by impulse response and by the
  segment coefficient vectors;
* the production stage order `j = 7..0` (`stage_order`).

## Failure reporting

Each `TASK_CHECK` in `tests/lattice_contract.c` is a direct statement
inside the case function, so `task_support/driver.c` reports the
`CASE`/`GROUP` lines and exits non-zero on the first failing case.  The
contract additionally prints one machine-readable line for the first
content difference:

```
CONTENT_MISMATCH <kind> instance=<i> frame=<f> sample=<s> stage=<st> \
                 state=<name> expected=<e> actual=<a>
```

`stage` is the lattice stage index, or the coefficient index for LAR
states, or `-1` where not applicable.  This is emitted for content
failures; a setup failure (allocation, implode/decode error) is reported
without the content marker.

## Running

```
bash task_support/run.sh target
bash task_support/mutants.sh
```

`run.sh target` rebuilds the production archive, force-includes
`tests/lattice_model.h`, links `tests/lattice_model.c` and
`tests/lattice_contract.c` against the real `.task-build/libgsm.a`, runs
the baseline, and runs the contract; it requires the three `GROUP` lines
and `TARGET_COMPLETE`.

`mutants.sh` recompiles three temporary copies of the source tree:

| mutant | change |
| --- | --- |
| `lar_previous` | block `0..12` uses the current LARpp instead of the previous |
| `lattice_time` | the subtract branch reads `v[i+1]` instead of `v[i]` |
| `deemphasis` | each frame resets the de-emphasis memory to 0 |

All three are content-level defects, so all three must print
`CONTENT_MISMATCH`, reach `TASK_CHECK(0)`, and exit with status 4; a
compile failure or crash is not an acceptable rejection.
