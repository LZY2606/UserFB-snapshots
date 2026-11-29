# GMC contract regression: notes

`tests/gmc_contract.c` is a self-contained C regression for the MPEG-4 global
motion (sprite) path.  It contains three named cases per group, registered with
`task_cases` / `task_case_count` and asserted with `TASK_CHECK`; the file has no
`main` — `task_support/driver.c` provides it.

It builds with only a C compiler, CMake and system libraries.  All material is
synthesised in C; no video is downloaded.

```
bash task_support/run.sh baseline   # real encode/decode of a small I/S sequence
bash task_support/run.sh target     # builds this file and runs it + the baseline
```

(The `target` branch of `run.sh` uses `mktemp`; in the sandbox used to develop
these tests that call was denied by the OS sandbox, so the target binary was
built and its `driver` output verified with the same compile line and the same
`GROUP ... COMPLETE` / `TARGET_COMPLETE` grep assertions.)

## What the independent model computes

The model in this file is deliberately separate from the library.  It never
calls `generate_GMCparameters`, `generate_GMCimage`, the predictor or the
average-MV helper, and it never treats cached library output as expected data.
It rebuilds every quantity from the raw warp points:

* Signed rounding division (the gradient step) and signed rounding right shift
  (the average MV) are spelled out explicitly.
* The sprite differential trajectory (`duv`) is converted to 16.16 fixed-point
  steps using `log2bin(width-1)` / `log2bin(height-1)`; two points imply the
  rotation (`dU/dy = -dV/dx`, `dV/dy = dU/dx`); three points add the vertical
  gradient and a non-square `beta/alpha` rescale.
* The luma sample coordinate is `Uo + dU*X + dV*Y` at the MB origin; chroma
  uses the same warp at half resolution, with its own origin
  (`(duv0-1)<<(17+acc)|(1<<17)`, then averaged with the gradients by `>>2`).
  This is the fraction that makes chroma *not* a plain copy of the luma shift,
  and the hand-checked case documents it.
* Bilinear sampling uses the contract's 4-bit weights `(16-f, f)`, horizontal
  then vertical passes, and the rounding term `128 - rounding*2^(2*rho)` before
  the final `>>8`.
* Reference samples are taken from the *visible* plane with the model doing its
  own clamping, so the model does not depend on the library's padded edges.
  (The library input is still prepared with legal edges: the synthetic pattern
  is written across the full edge-padded allocation.)
* The average MV accumulates per-macroblock sample coordinates in the unit that
  matches the accuracy, subtracts the MB-centre bias `(256*x+120)<<(5+acc)`,
  shifts down, and applies the `fcode` clip.

## Coverage

* Trajectories: zero, one, two and three points.  The two-point cases use a
  non-zero rotation vector and the three-point cases use a third vector that
  actually changes scale/shear, so the output differs from the simpler warp.
* Widths/heights are not powers of two (40x26 for the plane tests, 48x32 for the
  streams) and the stream chroma plane is MB-aligned so every chroma sample the
  warper can reach is real data.
* Positive and negative differentials, all four accuracies, both rounding modes,
  quarter-pel average MVs, and `fcode` clipping are all exercised.
* Three planes are compared sample by sample; samples outside the visible frame
  and the last row/column of the last MB are explicitly excluded / guarded.

## State and stream layers

The `state` cases check the fcode-clipped average MV written into each MB and
that a local MB's median predictor is exactly the neighbouring global MB's
written-back motion state (built independently in the model).

The `stream` cases build legal I/S/P bitstreams by hand (VOL with GMC sprite
enabled, S-VOP with a real sprite trajectory, `mcsel` global MB, a local-motion
MB, and not-coded global MBs) and decode them through the public `xvid_decore`.
The sprite trajectory is parsed back out of the actual VOP syntax
(`bs_get_spritetrajectory`) and fed to the model.  The test-only observation
point reads the decoder handle to snapshot the pre-prediction reference plane
and the macroblock arrays; it adds no public API and changes no algorithm.  The
following P frame is all not-coded, so it must reproduce the updated reference
(the S reconstruction) byte for byte.

## Degenerate variants (isolated copies)

Both variants compile cleanly and fail on a concrete content difference, not a
crash or build error.

1. One-point chroma odd shift replaced by a plain arithmetic right shift
   (`gmc.c`, the `Uco`/`Vco` lines).  First difference:

   ```
   geo chroma mismatch (pts=1 acc=0 rnd=0) mb(0,0) px(0,0): U=6/4 V=103/102
   ```

   The affected case is `geometry warp_model_pixels` (the model-only pixel
   comparison), which then trips `geo_check_case` and exits 4.

2. `decoder_mbgmc` no longer writes the new `amv` back into the four `mvs[]`.
   First difference:

   ```
   stream S mvs[0] mb(0,0): model=(2,1) dec=(0,0)
   ```

   The affected case is `stream sprite_is_p` (and `sprite_state_predict`),
   which exits 4.

### Why the existing baseline does not see these

`task_support/baseline.c` only encodes/decodes a short I/S/P sequence and hashes
the output.  The encoder chooses its own warp points (usually a near-translation
with tiny differentials), so the one-point chroma rounding never lands on an odd
phase in the decoded content, and it does not inspect macroblock motion state at
all.  A one-LSB chroma difference or a missing `mvs[]` write-back therefore
leaves the baseline hash — and the baseline's "did it decode" check — unchanged.
These tests bind the actual pixel planes and the per-MB motion state to an
independent model, which is what exposes both faults.
