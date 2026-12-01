# Partition motion search (P_16x16 / P_16x8 / P_8x16 / P_8x8)

This document describes the optional **partition motion coding** added to
TinyH264's software encoder and the matching decoder support. The feature
is off by default; while off the encoder is the original single-16x16-
region P path and every produced byte is unchanged (the `Fast`/`Exhaustive`
`setMotionSearchAlgorithm()` choice only selects the search used by that
off path).

## Enabling it

```cpp
#include <TinyH264Encoder.h>
using namespace tinyh264;

TinyH264Encoder<> encoder;
encoder.setSize(64, 64);
encoder.setQp(24);                 // fixed QP, or setTargetBitrate(...) for RC
encoder.setMotionSearchRange(6);   // +/- integer-pel window (default 8)
if (!encoder.setPartitionSearch(true)) {
  // The ESP32-P4 hardware backend rejects true (returns false): it has no
  // partition decision of its own. Call encoder.setUseHardware(false)
  // first to route through this software path.
}
```

`SoftwareEncoder::setPartitionSearch(bool)` is virtual, defaults to
`false`, and always returns `true` on the software pipeline.
`TinyH264Encoder::setPartitionSearch(bool)` forwards to the concrete backend.
`HwEncoderP4::setPartitionSearch(true)` logs a warning and returns `false`
without enabling anything; `setPartitionSearch(false)` is accepted.

Toggling the switch **between frames does not reset the reference picture,
frame numbering or rate-control state** - the next P frame simply uses the
chosen path against the same most-recently-reconstructed reference. The
RGB888/RGB666/RGB565/YUYV entry points convert to the same internal 8-bit
YUV 4:2:0 planes, so the feature works through all of them.

A runnable host example is
[`examples/PartitionSearchExample/partition_search_example.cpp`](../examples/PartitionSearchExample/partition_search_example.cpp)
(build command in its header comment). The end-to-end checks live in
[`test/native/test_partition_search_task.cpp`](../test/native/test_partition_search_task.cpp)
(`bash task_support/run.sh target`).

## Scope

Only the existing single-reference, integer-pel-only, 8-bit YUV 4:2:0,
CAVLC Baseline P coding is extended:

- top-level macroblock shapes `P_16x16` (mb_type 0), `P_16x8` (1),
  `P_8x16` (2) and `P_8x8` (3);
- inside every `P_8x8` macroblock, each of the four 8x8 quadrants
  independently chooses `P_8x8` (sub_mb_type 0), `P_8x4` (1), `P_4x8` (2)
  or `P_4x4` (3);
- search displacements are integer pixels inside the
  `setMotionSearchRange()` positive/negative window; the MV is still
  emitted in quarter-luma units with the low two bits zero. No sub-pel
  search, no extra reference frames and no B frames are added; the existing
  width/height and NAL-size limits apply unchanged.

The decoder (`src/decoder/h264_macroblock_inter.h`) already parsed the
partition syntax; its scratch partition array was enlarged from 4 to
`kMaxMbPartitions` (16) and every legal partition is now saved in
`MacroblockInfo::partitions[]` (per macroblock, wire order) in addition to
the expanded per-4x4 MV/refIdx grid every neighbor/deblock/CAVLC consumer
reads. Illegal `sub_mb_type > 3` or over-16 lists are decode errors.

## The exhaustive decision rule

The implementation is in
[`src/encoder/h264_partition_search.h`](../src/encoder/h264_partition_search.h)
(inline orchestration/commit) and
[`src/encoder/h264_partition_search.cpp`](../src/encoder/h264_partition_search.cpp)
(the out-of-line rule engine). The test's `search` group re-derives the
same rule independently and checks the real bytes.

### 1. Candidate cost

For every partition region and every integer displacement `(dx, dy)` in
`[-range, range]` relative to **that partition's own position in the
current picture** (a partition at 4x4-grid `(bx, by)` has pixel origin
`(mbX*16 + bx*4, mbY*16 + by*4)`), the reference fetch uses the same
edge-replicated (`clampedSample`) border extension as motion compensation,
so negative displacements and border partitions are handled exactly like
the reconstruction.

The candidate MV is `(dx*4, dy*4)` quarter units. Its predictor is the
H.264 clause-8.4.1.3 neighbor prediction for that exact partition
rectangle and side (the same shared `predictMvGeneral()` the decoder uses,
including the Table 8-9 directional shortcuts: 16x8 top uses the B side,
16x8 bottom the A side; 8x16 left uses A, 8x16 right uses C; P_8x8
sub-partitions use the general predictor). The actual MVD is
`mvd = mv - predictor`.

The decision cost is

```
cost = raw_luma_SAD(region, displacement) + L * syntax_bits
L    = 1 + floor(current_picture_QP / 6)
```

where `current_picture_QP` is the QP the rate controller/fixed-QP policy
selected for **this picture** (one QP per picture; the encoder never does
per-MB QP adaptation). `syntax_bits` counts only:

- the `ue(v)` length of `mb_type`;
- the `ue(v)` lengths of the four `sub_mb_type` codes (P_8x8 only);
- the signed Exp-Golomb `se(v)` lengths of every `mvd_l0` x/y pair.

CBP, `mb_qp_delta`, coefficient bits, the skip run and all other syntax are
deliberately excluded from this mode decision (they are decided later by
the real residual/CAVLC path). With one active reference, `ref_idx_l0`
carries no bits.

For a fixed partition with a fixed predictor, the winner is the minimum
cost; ties are broken in this exact order:

1. lower raw SAD;
2. smaller `|dx| + |dy|` (displacement magnitude);
3. smaller `mvY`;
4. smaller `mvX`.

The explicit ladder (rather than enumeration order) makes the result
independent of candidate traversal order.

### 2. Shape evaluation order and state

The four big shapes are all evaluated **from the same pristine state before
the macroblock** - only macroblocks already encoded in raster order (and
their committed per-4x4 MVs) are visible as cross-MB neighbors; no
partition of the current macroblock exists yet for any shape trial.

Within a shape, partitions are selected sequentially in H.264 syntax
order, and only already-selected preceding partitions contribute to later
predictors:

- `P_16x8`: top 16x8 (`(0,0,4,2)`) then bottom (`(0,2,4,2)`);
- `P_8x16`: left (`(0,0,2,4)`) then right (`(2,0,2,4)`);
- `P_8x8`: quadrants TL `(0,0)`, TR `(2,0)`, BL `(0,2)`, BR `(2,2)`;
  inside each quadrant the sub-partitions follow syntax order
  (8x8: one; 8x4: top then bottom; 4x8: left then right; 4x4: TL, TR, BL,
  BR).

For `P_8x8`, each quadrant **greedily chooses its sub-shape**: each of the
four sub-shape trials starts from the state left by the previously
*selected* quadrants (a per-quadrant snapshot), runs that sub-shape's
sequential partition search, and scores the whole quadrant as

```
quadrant_cost = sum(partition costs) + L * ue_bits(sub_mb_type)
```

The sub-shape with the lowest quadrant cost wins; on an equal cost the
smaller `sub_mb_type` code wins (`8x8=0 < 8x4=1 < 4x8=2 < 4x4=3`).
Eliminated trial MVs are rolled back before the next trial and never reach
the next quadrant. Likewise every big-shape trial restores the current
macroblock's metadata to its pre-MB snapshot; the winning plan is committed
once, so trial MVs cannot leak into the next macroblock or adjacent
neighbor lookups.

A big shape's total comparison metric is

```
shape_cost = sum(all selected partition costs) + L * shape_code_bits
shape_code_bits = ue_bits(mb_type)
                + (P_8x8 ? sum over 4 quadrants ue_bits(sub_mb_type) : 0)
```

and the four shapes are compared by `shape_cost`; a tie prefers the smaller
`mb_type` code (`0 < 1 < 2 < 3`). The MVDs used in these sums are the real
sequential-prediction MVDs of the selected partitions - the search never
independent-searches partitions and then re-derives MVDs with the old
16x16 predictor.

### 3. Skip and Intra fallback after the decision

The existing `P_Skip` rule is preserved but applied to the whole selected
plan: a macroblock is skipped only when **every** winning partition's MV
equals the clause-8.4.1.1 inferred skip MV (`skipMv()`, including its
special zero-MV edge/neighbor rule) **and** motion-compensating the whole
macroblock at that inferred MV quantizes to an all-zero residual at the
picture QP. Checking only the first partition is not sufficient. A taken
skip reuses the computed zero-residual reconstruction and contributes to
the `mb_skip_run` exactly as before.

Otherwise the existing P-slice Intra fallback runs: a real
`chooseIntra16x16Mode()` trial gives the Intra_16x16 SAD, and it is
compared against the **winning partition plan's total raw SAD** with the
same `kInterFavorMargin = 128` heuristic as the off path
(`intraSad + 128 < plan.totalSad`). When Intra wins, the unchanged
I_16x16/I_4x4 P-slice encoders (mb_type offset 5) write the macroblock.
The Intra trial overwrites the luma prediction plane; the partition commit
re-runs the winning region motion compensation before transforming the
residual, so the clobbered plane is always restored before the final write.

### 4. One macroblock, one residual/CAVLC context

The selected partitions are motion-compensated into `ctx.frame` as tiled
regions (luma and both chroma planes) with the same interpolation code the
decoder uses. The residual is then computed exactly once for the whole
16x16 macroblock: all 16 luma 4x4 blocks go through subtract/DCT/quantize
and the shared CAVLC `nC` neighbor context (including within-macroblock
`nnz`), and chroma through the shared Inter chroma path. There is no
per-partition macroblock reset of `nC` or QP; `mb_qp_delta` follows the
same gate as the old path. The per-4x4 MV/refIdx grid is filled from the
plan (so MV prediction, CAVLC neighbor state and the deblocking boundary
strengths all see the true topology), and the saved partition list records
the wire topology for inspection and for the decoder's own use.

After the slice is written, the picture goes through the same shared
deblocking filter and the deblocked reconstruction is copied to the single
reference picture. Rate control is updated once with the actually written
picture size; candidate enumeration performs no writes and no feedback.

## Verification

- `test/native/test_partition_search_task.cpp` (run via
  `bash task_support/run.sh target`) registers three groups:
  - **search** - independent oracle over predictors/Exp-Golomb costs/
    candidate order compared with parsed real output for top/bottom,
    left/right and four-quadrant motion, including second-partition
    prediction dependence, lost sub-shape state restore, negative
    displacement and edge replication, plus a QP/range sweep;
  - **syntax** - EG lengths, exact wire code/order, the decoder's saved
    5- and up-to-16-partition lists, and byte identity of the off path;
  - **reference** - hand-built legal 5-partition (one 8x4 region plus
    three 8x8) and 16-partition streams checked pixel-exact against an
    independent expectation (zero MVD/zero residual and motion/non-zero
    residual), plus public-entry streams decoded by the same decoder and
    matched plane-by-plane to the encoder's deblocked reconstruction over
    8 frames with chroma, non-zero residual, skip and Intra-fallback mix
    and mode toggling; fixed QP and rate control both run, and the off
    path is byte-compared under both.
- The original I/P round-trip baseline
  (`test/native/test_encode_pframe.cpp`, the `run.sh baseline` step) is
  unchanged in output (10-frame QCIF sequence, 14698 bytes, PSNR
  43.15 dB at QP 26).
