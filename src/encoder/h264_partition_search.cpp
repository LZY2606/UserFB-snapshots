/*
 * Production translation unit for the optional exhaustive partition-motion
 * search (see h264_partition_search.h and docs/partition-search.md).
 *
 * The per-MB rule engine lives here as an out-of-line function so the new
 * production source under src/ is explicitly part of the build (the
 * task_support/run.sh native builds compile every dot-cpp file found
 * under src/; the CMake TinyH264 static target compiles this file too).
 * All codec primitives it calls (MV neighbor prediction, the 4x4 grid MV
 * fill, SAD and edge replication) are the shared inline implementations
 * the decoder uses as well, so the decision's MVDs are exactly what a
 * conformant decoder derives.
 */
#include "h264_partition_search.h"

#include <cstdlib>

namespace tinyh264 {

namespace {

/// One partition to select a motion vector for, in the exact H.264 syntax
/// order of its shape.
struct PartSpec {
  int bx, by, pw, ph;
  int dirSide;
  int subMbType;  // -1 unless this spec is a P_8x8 sub-partition
  int quadrant;   // -1 unless P_8x8
};

/// Candidate comparison: the task's fixed tie-break ladder. The primary
/// key is the RD-style decision cost (raw SAD + L * syntax bits); equal
/// costs then prefer lower raw SAD, then smaller |dx|+|dy| displacement,
/// then smaller mvY, then smaller mvX (quarter-pel MV order matches the
/// integer dy/dx order).
bool choiceBetter(const PartitionChoice& c, const PartitionChoice& best) {
  if (c.partCost != best.partCost) return c.partCost < best.partCost;
  if (c.sad != best.sad) return c.sad < best.sad;
  int dispC = std::abs(c.dx) + std::abs(c.dy);
  int dispB = std::abs(best.dx) + std::abs(best.dy);
  if (dispC != dispB) return dispC < dispB;
  if (c.mv[1] != best.mv[1]) return c.mv[1] < best.mv[1];
  return c.mv[0] < best.mv[0];
}

/**
 * Enumerates every integer displacement in [-range, +range] for one
 * partition under the predictor state already committed in the current
 * MacroblockInfo's 4x4 MV grid, picks the winner by the cost/tie rules,
 * records the full choice, and commits its MV into the grid so later
 * partitions (and later sub-partitions of the same trial) predict from it.
 * Returns the chosen partition's cost (SAD + L*mvdBits).
 */
int choosePart(MbEncodeContext& ctx, const Frame& ref, const PartSpec& spec,
               int range, int L, PartitionChoice& out) {
  int16_t pred[2];
  predictMvGeneral(ctx, spec.bx, spec.by, spec.pw, spec.ph,
                   /*curRefIdx=*/0, spec.dirSide, pred);

  bool have = false;
  PartitionChoice best;
  for (int dy = -range; dy <= range; dy++) {
    for (int dx = -range; dx <= range; dx++) {
      int sad = sadRegionAt(ctx, ref, spec.bx, spec.by, spec.pw, spec.ph,
                            dx, dy);
      int16_t mvX = (int16_t)(dx * 4);
      int16_t mvY = (int16_t)(dy * 4);
      int16_t mvdX = (int16_t)(mvX - pred[0]);
      int16_t mvdY = (int16_t)(mvY - pred[1]);
      int mvdBits = partitionSeBits(mvdX) + partitionSeBits(mvdY);
      PartitionChoice cand;
      cand.bx = spec.bx;
      cand.by = spec.by;
      cand.pw = spec.pw;
      cand.ph = spec.ph;
      cand.dirSide = spec.dirSide;
      cand.subMbType = spec.subMbType;
      cand.quadrant = spec.quadrant;
      cand.dx = dx;
      cand.dy = dy;
      cand.mv[0] = mvX;
      cand.mv[1] = mvY;
      cand.pred[0] = pred[0];
      cand.pred[1] = pred[1];
      cand.mvd[0] = mvdX;
      cand.mvd[1] = mvdY;
      cand.sad = sad;
      cand.mvdBits = mvdBits;
      cand.partCost = sad + L * mvdBits;
      if (!have || choiceBetter(cand, best)) {
        best = cand;
        have = true;
      }
    }
  }
  out = best;

  MacroblockInfo& cur = ctx.mbInfo->at(ctx.mbX, ctx.mbY);
  fillPartitionMv(cur, spec.bx, spec.by, spec.pw, spec.ph, best.mv[0],
                   best.mv[1], 0);
  return best.partCost;
}

/// Builds the syntax-ordered sub-partition specs for one P_8x8 quadrant's
/// sub_mb_type (same rectangle/order as the decoder's layout switch).
int quadrantSpecs(int qx, int qy, int subType, PartSpec specs[4]) {
  const int dir = -1;  // P_8x8 sub-partitions use the general predictor
  switch (subType) {
    case kSub8x8:
      specs[0] = {qx, qy, 2, 2, dir, subType, -1};
      return 1;
    case kSub8x4:
      specs[0] = {qx, qy, 2, 1, dir, subType, -1};
      specs[1] = {qx, qy + 1, 2, 1, dir, subType, -1};
      return 2;
    case kSub4x8:
      specs[0] = {qx, qy, 1, 2, dir, subType, -1};
      specs[1] = {qx + 1, qy, 1, 2, dir, subType, -1};
      return 2;
    case kSub4x4:
    default:
      specs[0] = {qx, qy, 1, 1, dir, subType, -1};
      specs[1] = {qx + 1, qy, 1, 1, dir, subType, -1};
      specs[2] = {qx, qy + 1, 1, 1, dir, subType, -1};
      specs[3] = {qx + 1, qy + 1, 1, 1, dir, subType, -1};
      return 4;
  }
}

/// Evaluates a non-P_8x8 big shape (P_16x16 / P_16x8 / P_8x16) from the
/// shared pristine `base` state.
PartitionPlan evalSimpleShape(MbEncodeContext& ctx, const Frame& ref,
                             int range, int L,
                             const MacroblockInfo& base, int mbType,
                             const PartSpec* specs, int numSpecs) {
  MacroblockInfo& cur = ctx.mbInfo->at(ctx.mbX, ctx.mbY);
  cur = base;  // every big shape starts from the same pre-MB state

  PartitionPlan plan;
  plan.mbType = mbType;
  plan.shapeBits = partitionUeBits((uint32_t)mbType);
  for (int i = 0; i < numSpecs; i++) {
    PartitionChoice choice;
    choosePart(ctx, ref, specs[i], range, L, choice);
    plan.parts[plan.numParts++] = choice;
    plan.totalSad += choice.sad;
    plan.mvdBits += choice.mvdBits;
  }
  int partitionCostSum = 0;
  for (int i = 0; i < plan.numParts; i++)
    partitionCostSum += plan.parts[i].partCost;
  plan.totalCost = partitionCostSum + L * plan.shapeBits;
  return plan;
}

/// Evaluates P_8x8: quadrants TL,TR,BL,BR in that order; each quadrant
/// greedily picks its sub-shape by the same cost rule, and every sub-shape
/// trial starts from the state left by the previously SELECTED quadrants
/// (the per-quadrant qBase snapshot). Eliminated sub-shape MVs are rolled
/// back before the next trial and never reach later quadrants.
PartitionPlan evalP8x8Shape(MbEncodeContext& ctx, const Frame& ref, int range,
                            int L, const MacroblockInfo& base) {
  MacroblockInfo& cur = ctx.mbInfo->at(ctx.mbX, ctx.mbY);
  cur = base;

  PartitionPlan plan;
  plan.mbType = kP8x8;
  plan.shapeBits = partitionUeBits((uint32_t)kP8x8);

  static const int quadX[4] = {0, 2, 0, 2};
  static const int quadY[4] = {0, 0, 2, 2};

  for (int q = 0; q < 4; q++) {
    int qx = quadX[q], qy = quadY[q];
    MacroblockInfo qBase = cur;  // committed state of earlier quadrants

    bool haveRegion = false;
    int bestSub = kSub4x4;
    int bestRegionCost = 0;
    PartitionChoice bestParts[4];
    int bestNumParts = 0;

    for (int sub = kSub8x8; sub <= kSub4x4; sub++) {
      cur = qBase;  // every trial of this quadrant starts at the same state
      PartSpec specs[4];
      int n = quadrantSpecs(qx, qy, sub, specs);
      for (int i = 0; i < n; i++) {
        specs[i].quadrant = q;
      }
      PartitionChoice trialParts[4];
      int regionPartitionCost = 0;
      for (int i = 0; i < n; i++) {
        PartitionChoice choice;
        choosePart(ctx, ref, specs[i], range, L, choice);
        trialParts[i] = choice;
        regionPartitionCost += choice.partCost;
      }
      int regionCost =
          regionPartitionCost + L * partitionUeBits((uint32_t)sub);

      // Sub-shape tie: equal total region cost prefers the smaller
      // sub_mb_type code (kSub8x8=0 < kSub8x4=1 < kSub4x8=2 < kSub4x4=3).
      if (!haveRegion || regionCost < bestRegionCost ||
          (regionCost == bestRegionCost && sub < bestSub)) {
        haveRegion = true;
        bestSub = sub;
        bestRegionCost = regionCost;
        bestNumParts = n;
        for (int i = 0; i < n; i++) bestParts[i] = trialParts[i];
      }
    }

    // Commit the winning sub-shape's MVs into the grid (re-applying the
    // recorded choices rather than re-searching) so the next quadrant's
    // predictor sees exactly the selected state.
    cur = qBase;
    for (int i = 0; i < bestNumParts; i++) {
      const PartitionChoice& p = bestParts[i];
      fillPartitionMv(cur, p.bx, p.by, p.pw, p.ph, p.mv[0], p.mv[1], 0);
    }

    plan.subType[q] = bestSub;
    plan.shapeBits += partitionUeBits((uint32_t)bestSub);
    for (int i = 0; i < bestNumParts; i++) {
      plan.parts[plan.numParts++] = bestParts[i];
      plan.totalSad += bestParts[i].sad;
      plan.mvdBits += bestParts[i].mvdBits;
    }
  }

  int partitionCostSum = 0;
  for (int i = 0; i < plan.numParts; i++)
    partitionCostSum += plan.parts[i].partCost;
  plan.totalCost = partitionCostSum + L * plan.shapeBits;
  return plan;
}

}  // namespace

PartitionPlan decidePartitionPlan(MbEncodeContext& ctx, const Frame& ref,
                                  int range, int pictureQp) {
  if (range < 1) range = 1;  // same clamp as the public search-range setter
  const int L = 1 + pictureQp / 6;

  MacroblockInfo& cur = ctx.mbInfo->at(ctx.mbX, ctx.mbY);
  const MacroblockInfo base = cur;  // pristine pre-MB state for every shape

  const PartSpec p16x16[1] = {{0, 0, 4, 4, -1, -1, -1}};
  const PartSpec p16x8[2] = {
      {0, 0, 4, 2, /*dirSide=*/1, -1, -1},   // top first (B side shortcut)
      {0, 2, 4, 2, /*dirSide=*/0, -1, -1},   // bottom second (A side)
  };
  const PartSpec p8x16[2] = {
      {0, 0, 2, 4, /*dirSide=*/0, -1, -1},   // left first (A side)
      {2, 0, 2, 4, /*dirSide=*/2, -1, -1},   // right second (C side)
  };

  // Evaluate the four big shapes one at a time, keeping only the best plan
  // (each PartitionPlan carries up to 16 choices; holding all four at once
  // would unnecessarily grow the call stack on embedded targets). Every
  // evaluator resets the live MB entry to `base` itself, so each shape
  // starts from the same pristine pre-MB state.
  PartitionPlan best = evalSimpleShape(ctx, ref, range, L, base,
                                       kPL0_16x16, p16x16, 1);
  PartitionPlan cand =
      evalSimpleShape(ctx, ref, range, L, base, kPL0_L0_16x8, p16x8, 2);
  if (cand.totalCost < best.totalCost ||
      (cand.totalCost == best.totalCost && cand.mbType < best.mbType))
    best = cand;
  cand = evalSimpleShape(ctx, ref, range, L, base, kPL0_L0_8x16, p8x16, 2);
  if (cand.totalCost < best.totalCost ||
      (cand.totalCost == best.totalCost && cand.mbType < best.mbType))
    best = cand;
  cand = evalP8x8Shape(ctx, ref, range, L, base);
  if (cand.totalCost < best.totalCost ||
      (cand.totalCost == best.totalCost && cand.mbType < best.mbType))
    best = cand;

  // Restore the table entry to the pre-MB snapshot: the caller commits the
  // winning plan explicitly via computePartitionedInterResidual(), and no
  // trial MV may leak into the next macroblock's neighbor lookups.
  cur = base;
  return best;
}

}  // namespace tinyh264
