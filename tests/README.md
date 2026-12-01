# GMC / sprite-warp contract tests

`tests/gmc_contract.c` is a C-only regression contract for Xvid's MPEG-4
global-motion (sprite warp) path.  It links against the normal static library
built by `task_support/CMakeLists.txt`; nothing in the production algorithm is
changed and no debug API is exported.

## What is checked

The file registers three named groups (`task_cases` / `task_case_count`):

* **geometry** — a full-frame comparison of `generate_GMCparameters` +
  `generate_GMCimage` against an independent integer-coordinate model, sample
  by sample, on all three planes.  Cases cover a zero-point (identity), a
  single-point translation with an odd luma offset, a two-point rotation, and a
  three-point non-square scaling/shear.  Frame sizes are deliberately not
  powers of two, and the chosen warps exercise negative reference coordinates,
  past-end coordinates and the row tail.
* **state** — the per-macroblock average motion vector is accumulated from the
  model's own sample lattice, converted to half/quarter-pel units, `fcode`
  clamped, and compared against the `amv` written by `generate_GMCimage`.
* **stream** — a hand-built I/S/P bitstream decoded through the public
  `xvid_decore` entry point.  The VOL/VOP syntax is generated from real start
  codes; sprite trajectories are read back by the decoder, never hand-filled
  into internal state.  The S frame mixes a coded global (`mcsel`) macroblock,
  a local-motion macroblock whose prediction depends on the preceding global
  block's motion state, and not-coded global macroblocks.  The following P
  frame re-references the S output.

## Independent model

Expected values are computed by the model in this file only.  It never calls
the production coordinate generation, prediction or average-MV routines, and
it does not cache library output as an answer.  It encodes the observable
contract:

* the sprite difference trajectory is converted to 16.16 reference
  coordinates per macroblock and step;
* signed division rounds the magnitude with half the divisor (`RDIV`) and
  `RSHIFT` is a sign-aware round-to-nearest shift;
* the sample phase is the `rho = 3 - accuracy` coordinate quantisation;
* chroma uses the 4:2:0 half-luma-pel anchor (derived from the local gradient)
  rather than copying the luma translation — an odd one-point offset moves
  chroma by a full pel, not zero;
* bilinear weights are `(16 - f, f)` horizontally and `(16 - g, g)`
  vertically over the 4/16 lattice, with the rounder
  `128 - (rounding << 2*rho)` applied before the final `>> 8`;
* reference pixels are clamped on the visible plane, independent of the
  library's padding.  The production side gets a legally edged reference
  (visible content plus replicated borders).

## Stream observation

The stream cases obtain the reference for the S sprite from the I frame the
decoder reconstructed (used only as an input plane), and read macroblock
motion state through the `DECODER` structure.  This is read-only observation
in the test build; production code and the public API are untouched.

## Running

```
bash task_support/run.sh baseline   # encodes and decodes a small I/S sequence
bash task_support/run.sh target     # builds this file and runs it with the baseline
```

## Degradation checks

Two isolated-copy mutations were run against the same suite; both compile and
fail on a concrete value difference (no crash, no build error):

1. **Single-point chroma odd shift** — replacing
   `(duv[0].x>>1)|(duv[0].x&1)` with a plain arithmetic `>>1` in
   `generate_GMCparameters`.  First difference: for `duv = (5,-3)`, accuracy 3,
   the production chroma base becomes `Uco=16, Vco=-16` instead of the model's
   `Uco=24, Vco=-8` (negative halves then differ too).  Caught by
   `geometry/single_point_odd_chroma` at the first chroma sample; the helper
   `m_div2rnd` reproduces the codec's round-half-away-from-zero form.
2. **Missing motion-state write-back** — deleting the
   `pMB->mvs[0..3] = pMB->amv` assignment in `decoder_mbgmc`.  The `amv` is
   still correct but `mvs[1..3]` retain their pre-decode value.  Caught by
   `stream/mixed_svop` in the macroblock-state check (line asserting the four
   sub-block vectors equal the model vector); the following local
   macroblock's prediction would also diverge.

The existing baseline does not see either defect: it only asserts that a
sequence encodes/decodes with a non-zero S-frame count and folds pixels into a
hash, so a one-pel chroma bias or a dropped write-back still produces a
decodable frame with a stable self-consistent hash.
