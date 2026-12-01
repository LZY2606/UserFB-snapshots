#pragma once
#include <stdint.h>
#include <stdlib.h>  // abs()
#include "h264_bitwriter.h"
#include "h264_macroblock_encode_inter.h"  // MbEncodeContext, predictMvGeneral,
                                      // fillPartitionMv, computeInterResidual,
                                      // writeInterResidualTail, quantizeChromaInter,
                                      // skipMv, intra fallback encoders, ...
#include "../common/h264_frame.h"
#include "../common/h264_mb_info.h"
#include "../common/h264_motion.h"
#include "../common/h264_tables.h"

/*
 * Header-only orchestration for the optional exhaustive partition-motion
 * search (SoftwareEncoder::setPartitionSearch(true); see
 * docs/partition-search.md for the rulebook and
 * examples/PartitionSearchExample/partition_search_example.cpp for a
 * runnable call example).
 *
 * Scope (same as the rest of this P pipeline): single reference picture,
 * integer-pel displacement only (MVs are still emitted in quarter-pel
 * units with the low two bits zero), 8-bit YUV 4:2:0, CAVLC, the existing
 * size/search-range limits, no sub-pel search, no multiple references and
 * no B pictures. When the switch is off the encoder never calls any of
 * this and the original P_16x16/P_Skip path in h264_encoder.h is
 * byte-identical (the Fast/Exhaustive algorithm choice only governs that
 * off path).
 *
 * The decision engine itself (decidePartitionPlan()) is an out-of-line
 * production function defined in h264_partition_search.cpp so the new
 * production translation unit under src/ is part of every build that
 * compiles the src tree's dot-cpp files (task_support/run.sh globs them)
 * and of the CMake TinyH264 static target; everything that only touches
 * the already-inline codec helpers stays inline here, matching this
 * codebase's header-only style.
 */

namespace tinyh264 {

/**
 * Bit length of an Exp-Golomb coded syntax value `codeNum` (the same
 * parameter BitWriter::ue() takes - i.e. the H.264 codeNum/syntax value,
 * NOT the internally shifted integer): ue(v) emits
 * 2*floor(log2(v+1))+1 bits. Used by the partition decision's exact
 * syntax-bit cost; the task's independent tests re-derive the same
 * formula themselves.
 */
inline int partitionUeBits(uint32_t codeNum) {
  int leadingZeroBits = 0;
  for (uint32_t t = codeNum + 1; t > 1; t >>= 1) leadingZeroBits++;
  return 2 * leadingZeroBits + 1;
}

/// The se(v) -> ue(codeNum) mapping (clause 9.1.1), matching BitWriter::se().
inline int32_t partitionSeCodeNum(int32_t v) {
  return v > 0 ? (int32_t)(2 * v - 1) : (int32_t)(-2 * v);
}

/// Bit length of a signed Exp-Golomb se(v) element (mvd_l0 component).
inline int partitionSeBits(int32_t v) {
  return partitionUeBits((uint32_t)partitionSeCodeNum(v));
}

/**
 * Raw luma SAD of one arbitrary partition rectangle (bx,by,pw,ph in
 * 4x4-grid units, i.e. pixel size pw*4 x ph*4 with top-left at the
 * macroblock origin plus the grid offset) between the current source and
 * `ref` at integer displacement (dx,dy) relative to the partition's OWN
 * position. Candidate reads outside the reference use the same edge
 * replication as motionCompLuma()/clampedSample() (clause 8.4.2.2.1), so
 * search cost and the eventual reconstruction agree - including negative
 * displacements and partitions touching the picture border.
 */
inline int sadRegionAt(const MbEncodeContext& ctx, const Frame& ref, int bx,
                       int by, int pw, int ph, int dx, int dy) {
  int px = ctx.mbX * 16 + bx * 4;
  int py = ctx.mbY * 16 + by * 4;
  int w = pw * 4, h = ph * 4;
  int rx = px + dx, ry = py + dy;
  int sad = 0;
  if (rx >= 0 && ry >= 0 && rx + w <= ref.width && ry + h <= ref.height) {
    for (int y = 0; y < h; y++) {
      const uint8_t* src =
          ctx.srcY + (size_t)(py + y) * ctx.srcStrideY + px;
      const uint8_t* refRow = ref.y() + (size_t)(ry + y) * ref.strideY + rx;
      for (int x = 0; x < w; x++)
        sad += abs((int)src[x] - (int)refRow[x]);
    }
    return sad;
  }
  for (int y = 0; y < h; y++) {
    const uint8_t* src = ctx.srcY + (size_t)(py + y) * ctx.srcStrideY + px;
    for (int x = 0; x < w; x++) {
      int rv = clampedSample(ref.y(), ref.strideY, ref.width, ref.height,
                             px + x + dx, py + y + dy);
      sad += abs((int)src[x] - rv);
    }
  }
  return sad;
}

/**
 * Motion-compensates one arbitrary partition rectangle (luma + both chroma
 * planes) into ctx.frame - the encoder-side twin of the decoder's
 * motionCompensatePartition() in h264_macroblock_inter.h, same pixel
 * origin/size conversion and the same h264_motion.h interpolation, so a
 * chosen integer-pel MV reconstructs bit-identically to decoding the
 * written stream.
 */
inline void motionCompensateRegionEncoder(MbEncodeContext& ctx,
                                         const Frame& ref, int bx, int by,
                                         int pw, int ph, int16_t mvX,
                                         int16_t mvY) {
  int px = ctx.mbX * 16 + bx * 4;
  int py = ctx.mbY * 16 + by * 4;
  int w = pw * 4, h = ph * 4;
  motionCompLuma(ctx.frame->yRow(py) + px, ctx.frame->strideY, ref, px, py,
                 w, h, mvX, mvY);
  int cpx = ctx.mbX * 8 + bx * 2;
  int cpy = ctx.mbY * 8 + by * 2;
  int cw = pw * 2, ch = ph * 2;
  motionCompChroma(ctx.frame->uRow(cpy) + cpx, ctx.frame->strideC, ref.u(),
                   ref.strideC, ref.width / 2, ref.height / 2, cpx, cpy, cw,
                   ch, mvX, mvY);
  motionCompChroma(ctx.frame->vRow(cpy) + cpx, ctx.frame->strideC, ref.v(),
                   ref.strideC, ref.width / 2, ref.height / 2, cpx, cpy, cw,
                   ch, mvX, mvY);
}

/**
 * One selected motion partition inside a decided PartitionPlan: its grid
 * rectangle and predictor side (same values the decoder's Part list uses),
 * the winning integer displacement and quarter-pel MV, the actual
 * neighbor-rule predictor/MVD, and the per-part decision numbers.
 */
struct PartitionChoice {
  int bx = 0, by = 0;   ///< 4x4-grid top-left within the MB
  int pw = 4, ph = 4;   ///< grid size
  int dirSide = -1;     ///< predictMvGeneral() directionalSide (-1/0/1/2)
  int subMbType = -1;   ///< sub_mb_type code for a P_8x8 quadrant part, else -1
  int quadrant = -1;    ///< P_8x8 quadrant 0..3, else -1
  int dx = 0, dy = 0;   ///< winning integer-pel displacement relative to this region
  int16_t mv[2] = {0, 0};      ///< dx*4, dy*4 (quarter-pel units)
  int16_t pred[2] = {0, 0};    ///< predictor the fixed neighbor rule produced
  int16_t mvd[2] = {0, 0};     ///< mv - pred (what gets se()-written)
  int sad = 0;                 ///< raw luma SAD of this partition at the winning MV
  int mvdBits = 0;             ///< se-bit lengths of mvd[0]+mvd[1]
  int partCost = 0;            ///< sad + L*mvdBits (L = 1 + floor(QP/6))
};

/**
 * The exhaustive decision for one macroblock under setPartitionSearch(true).
 * `mbType` is one of kPL0_16x16(0), kPL0_L0_16x8(1),
 * kPL0_L0_8x16(2), kP8x8(3); for mbType==kP8x8, subType[q] holds the
 * greedily-selected sub_mb_type of quadrant q (kSub8x8..kSub4x4) and
 * `parts[]` is the wire/syntax-ordered flattening (up to 16 entries).
 * totalCost is the shape comparison metric: sum of every partition's
 * (SAD + L*mvd bits) plus L times the mb_type/sub_mb_type Exp-Golomb bits.
 */
struct PartitionPlan {
  int mbType = kPL0_16x16;
  int subType[4] = {-1, -1, -1, -1};
  int numParts = 0;
  PartitionChoice parts[kMaxMbPartitions];
  int totalSad = 0;    ///< sum of partition raw SADs (used for the Intra fallback compare)
  int mvdBits = 0;     ///< sum of all mvd_l0 se bit lengths
  int shapeBits = 0;   ///< mb_type ue bits + (P_8x8) four sub_mb_type ue bits
  int totalCost = 0;   ///< totalSad-like weighted cost incl. shape code bits
};

/**
 * Runs the task's exhaustive partition decision for the macroblock
 * currently identified by ctx.mbX/ctx.mbY against `ref`, over the
 * +/-`range` integer-pel window, with L = 1 + floor(pictureQp/6).
 *
 * The four big shapes are each evaluated from the SAME pristine
 * pre-macroblock neighbor state (only already-encoded neighboring
 * macroblocks are visible); inside P_8x8 each quadrant greedily picks its
 * sub-shape from the state of previously selected quadrants, and every
 * sub-shape trial starts from that same pre-quadrant state. Trial MVs are
 * written into the current MacroblockInfo's 4x4 grid only while a shape is
 * being evaluated and the entry is restored to its pre-MB snapshot before
 * returning, so eliminated candidates can never leak into the winning
 * plan, the next shape or the next macroblock. The returned plan carries
 * every chosen MV/MVD explicitly; the caller commits it.
 */
PartitionPlan decidePartitionPlan(MbEncodeContext& ctx, const Frame& ref,
                                  int range, int pictureQp);

/**
 * Commits a decided plan into `mb` (freshly reset by the caller): the
 * kMbInter type, the expanded per-4x4 MV/refIdx grid every neighbor lookup
 * and the deblock filter read, and the saved wire-order partition list.
 */
inline void fillPartitionPlanState(MacroblockInfo& mb,
                                   const PartitionPlan& plan) {
  mb.type = kMbInter;
  mb.numPartitions = (uint8_t)plan.numParts;
  for (int i = 0; i < plan.numParts; i++) {
    const PartitionChoice& p = plan.parts[i];
    fillPartitionMv(mb, p.bx, p.by, p.pw, p.ph, p.mv[0], p.mv[1], 0);
    MbPartitionInfo saved;
    saved.mv[0] = p.mv[0];
    saved.mv[1] = p.mv[1];
    saved.bx = (uint8_t)p.bx;
    saved.by = (uint8_t)p.by;
    saved.pw = (uint8_t)p.pw;
    saved.ph = (uint8_t)p.ph;
    saved.mbType = (uint8_t)plan.mbType;
    saved.subMbType = (uint8_t)(p.subMbType < 0 ? 0xFF : p.subMbType);
    saved.quadrant = (uint8_t)(p.quadrant < 0 ? 0xFF : p.quadrant);
    saved.refIdx = 0;
    mb.partitions[i] = saved;
  }
}

/**
 * Motion-compensates the winning partition plan into ctx.frame and computes
 * the whole-macroblock residual exactly once (all 16 luma 4x4 blocks + the
 * two chroma planes share one CAVLC nC/QP context - partitions are never
 * treated as independent macroblocks). Fills `mb` (type/MV grid/saved list
 * and cbpLuma/cbpChroma) and the caller-provided coefficient storage;
 * returns true iff the entire residual quantizes to zero.
 *
 * The prediction plane written here is the final one: callers that ran an
 * Intra trial (which overwrites ctx.frame's luma plane via
 * chooseIntra16x16Mode()) must call this after that trial so the partition
 * prediction is restored before the residual is transformed/written.
 */
inline bool computePartitionedInterResidual(
    MbEncodeContext& ctx, const Frame& ref, const PartitionPlan& plan,
    int targetQp, MacroblockInfo& mb, int32_t lumaBlocks[16][16],
    int32_t chromaBlocks[2][4][16], int32_t chromaDcGrid[2][4]) {
  mb = MacroblockInfo();
  fillPartitionPlanState(mb, plan);

  for (int i = 0; i < plan.numParts; i++) {
    const PartitionChoice& p = plan.parts[i];
    motionCompensateRegionEncoder(ctx, ref, p.bx, p.by, p.pw, p.ph,
                                 p.mv[0], p.mv[1]);
  }

  int px0 = ctx.mbX * 16, py0 = ctx.mbY * 16;
  int cbpLuma = 0;
  for (int blk = 0; blk < 16; blk++) {
    int bx = kBlk4x4X[blk], by = kBlk4x4Y[blk];
    int px = px0 + bx * 4, py = py0 + by * 4;
    subtractBlock4x4(ctx.srcY + (size_t)py * ctx.srcStrideY + px,
                     ctx.srcStrideY, ctx.frame->yRow(py) + px,
                     ctx.frame->strideY, lumaBlocks[blk]);
    forwardDct4x4(lumaBlocks[blk]);
    if (quantizeBlock4x4(lumaBlocks[blk], targetQp, false))
      cbpLuma |= (1 << (blk / 4));
  }
  mb.cbpLuma = (uint8_t)cbpLuma;

  quantizeChromaInter(ctx, mb, targetQp, chromaBlocks, chromaDcGrid);

  return mb.cbpLuma == 0 && mb.cbpChroma == 0;
}

/**
 * Writes the partition header in exact H.264 syntax order (clause 7.3.5):
 * mb_type, then for P_8x8 the four sub_mb_type codes, then all mvd_l0
 * pairs in the decoder's partition/syntax order (the same order
 * decidePartitionPlan flattened `parts[]` in). Single reference means no
 * ref_idx_l0 bits (numActiveRefs == 1, matching decodeRefIdx()). The CBP/
 * QP/residual tail is written separately by writeInterResidualTail().
 */
inline void writePartitionSyntaxHeader(BitWriter& bw,
                                       const PartitionPlan& plan) {
  bw.ue((uint32_t)plan.mbType);
  if (plan.mbType == kP8x8) {
    for (int q = 0; q < 4; q++) bw.ue((uint32_t)plan.subType[q]);
  }
  for (int i = 0; i < plan.numParts; i++) {
    bw.se(plan.parts[i].mvd[0]);
    bw.se(plan.parts[i].mvd[1]);
  }
}

/**
 * Encodes one P macroblock in partition-search mode, including the
 * unchanged P_Skip rule and the unchanged Intra-in-P-slice fallback.
 * `pendingSkipRun` is the caller's running mb_skip_run count (owned by
 * the slice loop, flushed here via bw.ue() immediately before the first
 * non-skip syntax of this MB - same convention as the old 16x16 loop).
 * Returns the running QP after this macroblock.
 *
 * Skip is taken ONLY when every partition of the winning plan carries the
 * clause-8.4.1.1 inferred skip MV AND that whole-MB skip compensation has a
 * zero quantized residual (the check is over the whole macroblock, never
 * just the first partition). The Intra fallback compares the Intra_16x16
 * trial's real SAD against the winning partition plan's TOTAL raw SAD with
 * the same kInterFavorMargin heuristic as the old path.
 */
inline int encodePartitionedMacroblock(BitWriter& bw, MbEncodeContext& ctx,
                                        const Frame& ref, int qpPrev,
                                        int targetQp, int range,
                                        int& pendingSkipRun) {
  int16_t skipMvVal[2];
  skipMv(ctx, skipMvVal);

  PartitionPlan plan = decidePartitionPlan(ctx, ref, range, targetQp);

  /*
   * P_Skip: the skip syntax is a single whole-MB 16x16 inferred MV with no
   * residual. It is legal here only if every selected partition's MV is
   * exactly that inferred MV (the partitioned prediction then tiles to the
   * same whole-MB compensation) and the residual at that MV quantizes to
   * zero for the picture QP. computeInterResidual() leaves the correct
   * zero-residual reconstruction in ctx.frame and a reusable trialMb.
   */
  bool allPartitionsAreSkipMv = plan.numParts > 0;
  for (int i = 0; i < plan.numParts; i++) {
    if (plan.parts[i].mv[0] != skipMvVal[0] ||
        plan.parts[i].mv[1] != skipMvVal[1]) {
      allPartitionsAreSkipMv = false;
      break;
    }
  }
  if (allPartitionsAreSkipMv) {
    MacroblockInfo trialMb;
    int32_t trialLumaBlocks[16][16];
    int32_t trialChromaBlocks[2][4][16];
    int32_t trialChromaDcGrid[2][4];
    bool zeroResidual = computeInterResidual(
        ctx, ref, skipMvVal[0], skipMvVal[1], targetQp, trialMb,
        trialLumaBlocks, trialChromaBlocks, trialChromaDcGrid);
    if (zeroResidual) {
      MacroblockInfo& mb = ctx.mbInfo->at(ctx.mbX, ctx.mbY);
      mb = trialMb;
      mb.type = kMbPSkip;
      mb.qpY = (int8_t)qpPrev;
      mb.numPartitions = 1;
      mb.partitions[0] = MbPartitionInfo();
      mb.partitions[0].mbType = 0xFF;
      mb.partitions[0].bx = 0;
      mb.partitions[0].by = 0;
      mb.partitions[0].pw = 4;
      mb.partitions[0].ph = 4;
      mb.partitions[0].refIdx = 0;
      mb.partitions[0].mv[0] = skipMvVal[0];
      mb.partitions[0].mv[1] = skipMvVal[1];
      pendingSkipRun++;
      return qpPrev;
    }
  }

  /*
   * Intra-in-P-slice fallback (unchanged heuristic): the real
   * chooseIntra16x16Mode() trial overwrites ctx.frame's luma plane with its
   * own prediction (chroma untouched); the partition/inter commit below
   * re-runs the winning partition motion compensation before any residual
   * is transformed, restoring that clobbered plane.
   */
  bool leftAvail = ctx.mbInfo->leftAvailable(ctx.mbX, ctx.mbY, ctx.sliceId);
  bool topAvail = ctx.mbInfo->topAvailable(ctx.mbX, ctx.mbY, ctx.sliceId);
  bool topLeftAvail =
      ctx.mbInfo->topLeftAvailable(ctx.mbX, ctx.mbY, ctx.sliceId);
  chooseIntra16x16Mode(ctx, leftAvail, topAvail, topLeftAvail);
  int intraSad = sadLuma16x16(ctx);

  bw.ue((uint32_t)pendingSkipRun);
  pendingSkipRun = 0;

  if (shouldUseIntraInPSlice(intraSad, plan.totalSad)) {
    if (shouldUseIntra4x4(ctx, intraSad)) {
      return encodeMacroblockIntra4x4(bw, ctx, qpPrev, targetQp,
                                      /*mbTypeOffset=*/5);
    }
    return encodeMacroblockIntra16x16(bw, ctx, qpPrev, targetQp,
                                       /*mbTypeOffset=*/5);
  }

  MacroblockInfo computedMb;
  int32_t lumaBlocks[16][16];
  int32_t chromaBlocks[2][4][16];
  int32_t chromaDcGrid[2][4];
  computePartitionedInterResidual(ctx, ref, plan, targetQp, computedMb,
                                 lumaBlocks, chromaBlocks, chromaDcGrid);

  MacroblockInfo& mb = ctx.mbInfo->at(ctx.mbX, ctx.mbY);
  mb = computedMb;
  writePartitionSyntaxHeader(bw, plan);
  return writeInterResidualTail(bw, ctx, mb, lumaBlocks, chromaBlocks,
                                chromaDcGrid, qpPrev, targetQp);
}

}  // namespace tinyh264
