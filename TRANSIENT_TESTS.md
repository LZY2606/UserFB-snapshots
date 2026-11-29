# Transient regression: sample clock, fixed-point truncation, observation
# boundary and first-difference localisation

This document describes the C regression added for VisualOn AAC's transient
handling.  It is a test-only change: no bitstream or quantiser behaviour was
altered.  In a normal build the observation hooks expand to nothing, so the
encoder output is byte-for-byte unchanged and no extra state is allocated.

Files:

| file | role |
| --- | --- |
| `tests/transient_model.h` | independent model API, constants, observation record types |
| `tests/transient_model.c` | the model, and the recorder consuming the production hooks |
| `tests/transient_contract.c` | the `task_cases[]` contract (groups `detector`, `threshold`, `encoded`) |
| `aacenc/inc/task_transient_observe.h` | no-op / hook macros used by production sources |

## 1. Sample clock

Everything is expressed on one continuous PCM axis.  A frame is
`FRAME_LEN_LONG = 1024` samples per channel; a sub-window is
`FRAME_LEN_SHORT = 128` samples, so a long frame contains eight sub-windows.
The detector consumes the *interleaved* buffer with a channel stride of
`nChannels`, exactly as the encoder does:

* channel 0 starts at `timeSignal + ChannelIndex[0]`;
* channel 1 starts one sample later, and every access advances by `nChannels`.

The energy of sub-window `w` is therefore taken over samples
`[w*128, (w+1)*128)` of that channel's de-interleaved stream.  Attack indices
are in `0..7` and refer to the sub-window that triggered in the frame just
computed; because the detector reports one frame late, frame `n`'s state
search looks at the energies stored by frame `n-1`.

Stereo synchronisation happens once per frame, after both channels have
advanced.  It writes the *common* window type to both channels and copies the
winning channel's grouping onto the loser; the test reads both channels'
pre-sync history and both channels' post-sync grouping.

## 2. Fixed-point truncation

The model re-derives the arithmetic instead of calling `basic_op` /
`oper_32b`.  The rules below are exact and are asserted directly
(`test_detector_primitives`) and indirectly (every per-band comparison is an
exact integer equality):

* **`norm_l`** — negatives are bitwise-complemented first, `0` normalises to
  `31`, otherwise the result is the count of left shifts until the value
  reaches `0x40000000`.  (So `-1` and `MIN_32` both normalise to a high count,
  which is why the detector's `<< shift` never overflows on real frames.)
* **`L_mpy_ls(value, q15)`** — `(((uint16)value * q15) >> 15) +
  ((int16)(value >> 16) * q15) << 1`, with the upper product truncated to 32
  bits before adding, using 64-bit intermediates.
* **`fixmul(a, b)`** — `((int64)a * b) >> 32`, then `<< 1` with wrapping
  32-bit semantics.
* **sub-window energy** — each sample's square is shifted right by
  `ENERGY_SHIFT = 7` *before* accumulation, so negative rounding never
  appears; the accumulated value is stored as a 32-bit integer.
* **attack test** — `(fixmul(windowNrgF << shift, ratio) >> shift) >
  accWindowNrg`, with each operand individually normalised, matching the
  separate `norm_l` calls in the encoder.
* **pre-echo control** — `scaling = (mdctScale - mdctScalenm1) << 1`.  When
  positive the ceiling is `history >> (scaling-1)`; when non-positive the
  ceiling is `history << 1` and the clamp is applied as `limit << -scaling`.
  The floor is always `L_mpy_ls(raw, minRemainingFactor)`.  The value that is
  *saved* into the history is the raw incoming threshold, never the clamped
  one, and the history is per channel.

All test data keeps sample magnitudes within the signed 16-bit range and
energies below 2^31, so the model only performs the shifts that the encoder
would perform on valid input; no out-of-contract overflow or illegal shift is
exercised.

## 3. Observation boundary

Under `TASK_TRANSIENT_TEST` (defined only by `task_support/build.sh target`)
production code calls into the recorder at these points:

* `psyMain()` — `task_obs_frame_begin()` at entry advances the frame index;
  `task_obs_context(ch, ws)` is set before each detector call (with `ws = -1`)
  and again before each channel's psychoacoustic pass (with the block type
  after synchronisation).
* `BlockSwitching()` — one detector snapshot at the very end, after the block
  type and grouping have been finalised.
* `SyncBlockSwitching()` — one snapshot of both channels after the common
  window and grouping have been resolved.
* `PreEchoControl()` — one record *before* (thresholds and history) and one
  *after* (thresholds and history) each call, for both long and short blocks.
  `minRemainingFactor` is captured from the active `PSY_CONFIGURATION`.
* `psy_main.c` history clears — stage `2` is captured immediately after the
  START_WINDOW clear (history is `MAX_32`, `mdctScalenm1` is `0`); stage `3`
  is captured immediately *before* the STOP_WINDOW clear, so a stage-3 record
  must show an unchanged history.

These hooks only copy state into the test recorder.  They never branch on,
clamp, mutate or otherwise influence encoder state, and because the recorder
lives only in the test binary, a normal build has neither the hooks nor the
storage.

## 4. What the contract checks

`detector`
* integer primitives (`norm_l`, `fixmul`, `L_mpy_ls`) spot checks;
* attacks in sub-windows `0..7` are detected at the injected position and the
  suggested grouping for that position is reproduced;
* below 16 kHz every frame is forced short (and the model agrees);
* both sides of the mono and stereo attack-ratio thresholds;
* frame-by-frame model/observation equality of IIR state, energies,
  accumulator, max energy, attack flags, indices and grouping, plus
  post-sync common window and winning grouping.  The stereo pair is scripted
  so the two channels' attack positions differ, and the winner is checked
  against `max_window_nrg` rather than against "windows are equal".

`threshold`
* every production `PreEchoControl` call is replayed band by band: the
  controlled threshold and the saved raw history must match exactly;
* the scale direction is seen rising, flat and falling;
* a short-window run produces eight calls per channel and the per-window
  scale rule (`mdctScalenm1` only on the first window);
* direct checks of the "two times the saved raw threshold" ceiling, the
  minimum-remaining floor, and the START/STOP clear timing.

`encoded`
* the actual `SetInputData` / `GetOutputData` path is driven and the produced
  ADTS frames are parsed independently for ID, common-window flag, ICS block
  type and (short) grouping mask; these must equal the model's common window
  and winning grouping on every frame;
* per-band threshold evidence: the model reproduces production thresholds and
  saved history on the real encode path, with at least one band actually
  changing each run;
* full-frame input versus an irregular even-byte split of the same PCM must
  produce identical bytes.  (The split stays inside each 4096-byte frame, so
  it exercises the buffer rebuild without feeding a partial sample across a
  frame boundary, which the unchanged public API does not support.)
* two encoder instances driven alternately must each match their solo output.

## 5. First-difference localisation

`task_support/driver.c` prints `CASE <group> <name> checks=<n>` for each case
and `FAIL <file>:<line> <expression>` on the first failing check (the case
aborts at that point).  To localise a regression:

1. run `bash task_support/run.sh target`; the first `FAIL` line names the
   exact assertion and line;
2. every per-field comparison is phrased as an exact integer equality, so the
   failing expression identifies whether the mismatch is IIR history, a
   sub-window energy, accumulator, attack flag/index, grouping, a threshold
   band or the saved history;
3. `run.sh target` then rebuilds three deliberately broken encoders
   (`iir`: drops the cross-frame IIR history; `grouping`: inverts the stereo
   common-window winner; `threshold`: saves the decayed threshold as history)
   and requires each to reach the test binary and fail on a `FAIL tests/...`
   content assertion with exit status 4.  A build failure or crash does not
   satisfy the harness.

## 6. Building and running

```
bash task_support/run.sh baseline   # fixed non-zero PCM, 12 frames, prints a hash
bash task_support/run.sh target     # model + contract + mutation rejection
```

No audio tools are installed and no external material is downloaded; all PCM
is generated by the C tests with the standard library only.
