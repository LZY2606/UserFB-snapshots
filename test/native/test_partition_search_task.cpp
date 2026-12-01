/*
 * Desktop-only task test for the optional partition-motion encoding
 * (SoftwareEncoder/TinyH264Encoder::setPartitionSearch, see
 * src/encoder/h264_partition_search.h and docs/partition-search.md).
 *
 * Registered with task_support/driver.c (which supplies main() and the
 * task_cases/task_case_count contract from task_support/check.h) in three
 * groups:
 *
 *   search      - small non-flat pictures with top/bottom, left/right and
 *                 four-quadrant different motion; an independently written
 *                 predictor + Exp-Golomb-cost + candidate-order oracle
 *                 enumerates the exact rulebook and is compared against the
 *                 REAL bytes the public encode entry produces (parsed out of
 *                 the P-slice NAL), covering second-partition-depends-on-
 *                 first, lost sub-shape state restore, negative displacement
 *                 and the edge-replication border.
 *   syntax      - Exp-Golomb bit lengths, the on-wire mb_type/sub_mb_type/
 *                 mvd ordering and codes, the decoder's saved <=16-partition
 *                 list, and byte-identity of the off path vs the default.
 *   reference   - independently hand-constructed legal 5-partition
 *                 (one 8x4 split + three 8x8) and 16-partition P streams
 *                 checked pixel-by-pixel against an independent motion/
 *                 residual expectation through the upgraded decoder; then
 *                 public-entry partition streams decoded by the same decoder
 *                 and compared plane-by-plane with the encoder's own
 *                 deblocked reconstruction over >=3 generations, covering
 *                 chroma, non-zero residual, P_Skip and Intra fallback mix
 *                 and mode toggling; fixed QP and rate control both run, and
 *                 the off path is byte-compared under both QP modes.
 *
 * This file has no main(): task_support/driver.c provides it.
 */
#include "task_support/check.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <array>
#include <string>
#include <vector>

#include "TinyH264Decoder.h"
#include "TinyH264Encoder.h"
#include "decoder/h264_bitreader.h"
#include "decoder/h264_nal.h"
#include "encoder/h264_nal_writer.h"

using namespace tinyh264;

namespace {

// ============================================================================
// Independent Exp-Golomb bit accounting (the test re-derives the rule rather
// than calling the production helpers, so a shared formula mistake can't
// make the oracle agree with the implementation).
// ============================================================================

int testUeBits(uint32_t codeNum) {
  int z = 0;
  for (uint32_t t = codeNum + 1; t > 1; t >>= 1) ++z;
  return 2 * z + 1;
}
int32_t testSeCode(int32_t v) { return v > 0 ? (int32_t)(2 * v - 1) : (int32_t)(-2 * v); }
int testSeBits(int32_t v) { return testUeBits((uint32_t)testSeCode(v)); }

// ============================================================================
// Tiny independent MSB-first bit packer (used for the hand-built reference
// streams; the R16 residual is appended with the production BitWriter/CAVLC
// primitives because hand-writing CAVLC levels would itself be a codec).
// ============================================================================

struct MiniBW {
  std::vector<uint8_t> d;
  size_t bitPos = 0;
  void putBit(int b) {
    size_t byte = bitPos >> 3;
    if (byte >= d.size()) d.resize(byte + 1, 0);
    if (b) d[byte] |= (uint8_t)((b & 1) << (7 - (bitPos & 7)));
    ++bitPos;
  }
  void u(uint32_t v, int n) {
    for (int i = n - 1; i >= 0; --i) putBit((v >> i) & 1u);
  }
  void flag(bool b) { putBit(b ? 1 : 0); }
  void ue(uint32_t v) {
    uint32_t c = v + 1;
    int z = 0;
    while (c > 1) { c >>= 1; ++z; }
    for (int i = 0; i < z; ++i) putBit(0);
    u(v + 1, z + 1);
  }
  void se(int32_t v) { ue((uint32_t)testSeCode(v)); }
  void trailing() {
    putBit(1);
    while (bitPos & 7) putBit(0);
  }
  size_t bytes() const { return (bitPos + 7) / 8; }
  const uint8_t* data() const { return d.data(); }
};

int clampIdx(int v, int n) { return v < 0 ? 0 : (v >= n ? n - 1 : v); }
uint8_t clamp255(int v) { return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v)); }

int clampedRefSample(const uint8_t* plane, int stride, int w, int h, int x,
                      int y) {
  x = clampIdx(x, w);
  y = clampIdx(y, h);
  return plane[(size_t)y * stride + x];
}

// ============================================================================
// Parsing the partition header out of a real encoded P-slice NAL (the bits
// the search/syntax groups check). Only the slice header + first macroblock
// partition syntax is walked; the CBP/residual tail is left unread (the
// partition header precedes it).
// ============================================================================

struct ParsedSlice {
  bool ok = false;
  bool isSkipRun = false;
  uint32_t skipRun = 0;
  uint32_t mbType = 99;
  uint32_t sub[4] = {99, 99, 99, 99};
  std::vector<std::pair<int32_t, int32_t>> mvd;
  bool intraInPSlice = false;
};

ParsedSlice parseFirstP(const uint8_t* data, size_t size) {
  ParsedSlice ps;
  std::vector<uint8_t> scratch(H264_MAX_NAL_SIZE);
  NalReader nr(scratch.data(), scratch.size());
  nr.reset(data, size);
  NalUnit nal;
  if (!nr.next(&nal)) return ps;
  if (nal.type != kNalSliceNonIdr) return ps;

  BitReader br(nal.rbsp, nal.rbspSize);
  // Fixed P slice header this encoder writes (see writeSliceHeaderP):
  // first_mb_in_slice, slice_type, pps_id, frame_num(u8),
  // num_ref_idx_active_override_flag, ref_pic_list_modification_flag_l0,
  // adaptive_ref_pic_marking_mode_flag, slice_qp_delta. PPS0 has
  // deblocking_filter_control_present_flag == 0, so no deblock fields.
  br.ue();
  br.ue();
  br.ue();
  br.u(8);
  br.flag();
  br.flag();
  br.flag();
  br.se();
  if (br.error()) return ps;

  uint32_t skipRun = br.ue();
  ps.skipRun = skipRun;
  if (br.error()) return ps;
  if (skipRun > 0) {
    ps.isSkipRun = true;
    ps.ok = true;
    return ps;
  }

  uint32_t mt = br.ue();
  ps.mbType = mt;
  if (br.error()) return ps;
  if (mt >= 5) {  // Intra macroblock inside a P slice
    ps.intraInPSlice = true;
    ps.ok = true;
    return ps;
  }
  if (mt == kP8x8 || mt == kP8x8ref0) {
    for (int q = 0; q < 4; q++) ps.sub[q] = br.ue();
  }
  int nParts = 0;
  if (mt == kPL0_16x16) nParts = 1;
  else if (mt == kPL0_L0_16x8 || mt == kPL0_L0_8x16) nParts = 2;
  else if (mt == kP8x8 || mt == kP8x8ref0) {
    for (int q = 0; q < 4; q++) {
      switch (ps.sub[q]) {
        case kSub8x8: nParts += 1; break;
        case kSub8x4:
        case kSub4x8: nParts += 2; break;
        case kSub4x4: nParts += 4; break;
        default: return ps;
      }
    }
  }
  for (int i = 0; i < nParts; i++) {
    int32_t x = br.se();
    int32_t y = br.se();
    ps.mvd.emplace_back(x, y);
  }
  ps.ok = !br.error();
  return ps;
}

static void countFramesCb(TinyH264Decoder<>&, void* userData) {
  ++*static_cast<int*>(userData);
}

// ============================================================================
// Independent decision oracle for one 16x16 macroblock at picture origin
// (the search scenarios are single-MB 16x16 frames; the cross-MB chain
// case supplies a committed left-MB grid). It re-implements the neighbor
// predictor (clause 8.4.1.3, including the 16x8/8x16 directional
// shortcuts and the zero-match edge rule), the candidate cost
// SAD + L*se-bits and the exact tie ladder, plus the sequential P_8x8
// greedy shape state machine - written from the task's rulebook, not from
// the production functions.
// ============================================================================

struct OraSpec {
  int bx, by, pw, ph, dirSide;
  int subType;
  int quadrant;
};

struct OraChoice {
  int bx = 0, by = 0, pw = 4, ph = 4, dirSide = -1;
  int subType = -1, quadrant = -1;
  int dx = 0, dy = 0;
  int mv[2] = {0, 0};
  int pred[2] = {0, 0};
  int mvd[2] = {0, 0};
  int sad = 0, bits = 0, cost = 0;
};

struct OraPlan {
  int mbType = 0;
  int sub[4] = {-1, -1, -1, -1};
  int n = 0;
  OraChoice c[16];
  int totalSad = 0, mvdBits = 0, shapeBits = 0, totalCost = 0;
};

struct OraState {
  int mbX = 0, mbY = 0;
  int grid[4][4][2] = {};  // committed current-MB MVs, indexed [gy][gx]
  bool hasLeft = false;
  int leftGrid[4][4][2] = {};  // committed left MB (32x16 cross-MB case)
  const uint8_t* srcY = nullptr;
  int srcStride = 16;
  const uint8_t* refY = nullptr;
  int refStride = 16, refW = 16, refH = 16;
  int range = 4, L = 1;
};

struct OraNeighbor {
  bool avail = false;
  int mv[2] = {0, 0};
};

OraNeighbor oraNeighbor(const OraState& s, int bx, int by) {
  OraNeighbor n;
  if (by >= 4) return n;
  if (bx >= 4 && by >= 0) return n;
  if (bx >= 0 && by >= 0) {
    n.avail = true;
    n.mv[0] = s.grid[by][bx][0];
    n.mv[1] = s.grid[by][bx][1];
    return n;
  }
  // Cross-MB positions. The search frames here are one 16x16 MB (or a
  // 32x16 picture whose second MB only has a left neighbor): any top /
  // top-right / below neighbor is outside the picture and unavailable.
  if (by < 0) return n;
  if (bx < 0 && s.hasLeft && s.mbY == 0) {
    n.avail = true;
    n.mv[0] = s.leftGrid[by][3][0];
    n.mv[1] = s.leftGrid[by][3][1];
  }
  return n;
}

void oraPredict(const OraState& s, int bx, int by, int pw, int ph,
               int dirSide, int out[2]) {
  OraNeighbor a = oraNeighbor(s, bx - 1, by);
  OraNeighbor b = oraNeighbor(s, bx, by - 1);
  OraNeighbor c = oraNeighbor(s, bx + pw, by - 1);
  if (!c.avail) c = oraNeighbor(s, bx - 1, by - 1);

  if (dirSide >= 0) {
    const OraNeighbor& side = dirSide == 0 ? a : (dirSide == 1 ? b : c);
    if (side.avail) {
      out[0] = side.mv[0];
      out[1] = side.mv[1];
      return;
    }
  }
  int matches = (a.avail ? 1 : 0) + (b.avail ? 1 : 0) + (c.avail ? 1 : 0);
  if (matches == 1) {
    const OraNeighbor& only = a.avail ? a : (b.avail ? b : c);
    out[0] = only.mv[0];
    out[1] = only.mv[1];
    return;
  }
  if (matches == 0 && !b.avail && !c.avail && a.avail) {
    out[0] = a.mv[0];
    out[1] = a.mv[1];
    return;
  }
  int ax = a.avail ? a.mv[0] : 0;
  int ay = a.avail ? a.mv[1] : 0;
  int bx_ = b.avail ? b.mv[0] : 0;
  int by_ = b.avail ? b.mv[1] : 0;
  int cx = c.avail ? c.mv[0] : 0;
  int cy = c.avail ? c.mv[1] : 0;
  auto med3 = [](int x, int y, int z) {
    return x + y + z - (x < y ? (x < z ? x : z) : (y < z ? y : z)) -
           (x > y ? (x > z ? x : z) : (y > z ? y : z));
  };
  out[0] = med3(ax, bx_, cx);
  out[1] = med3(ay, by_, cy);
}

int oraSad(const OraState& s, const OraSpec& sp, int dx, int dy) {
  int px = s.mbX * 16 + sp.bx * 4;
  int py = s.mbY * 16 + sp.by * 4;
  int w = sp.pw * 4, h = sp.ph * 4;
  int sad = 0;
  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      int sx = px + x, sy = py + y;
      int rv = clampedRefSample(s.refY, s.refStride, s.refW, s.refH,
                               sx + dx, sy + dy);
      int sv = s.srcY[sy * s.srcStride + sx];
      sad += abs(sv - rv);
    }
  }
  return sad;
}

bool oraChoiceBetter(const OraChoice& c, const OraChoice& best) {
  if (c.cost != best.cost) return c.cost < best.cost;
  if (c.sad != best.sad) return c.sad < best.sad;
  int dc = abs(c.dx) + abs(c.dy);
  int db = abs(best.dx) + abs(best.dy);
  if (dc != db) return dc < db;
  if (c.mv[1] != best.mv[1]) return c.mv[1] < best.mv[1];
  return c.mv[0] < best.mv[0];
}

OraChoice oraChoose(OraState& s, const OraSpec& sp) {
  int pred[2];
  oraPredict(s, sp.bx, sp.by, sp.pw, sp.ph, sp.dirSide, pred);
  bool have = false;
  OraChoice best;
  for (int dy = -s.range; dy <= s.range; dy++) {
    for (int dx = -s.range; dx <= s.range; dx++) {
      OraChoice c;
      c.bx = sp.bx; c.by = sp.by; c.pw = sp.pw; c.ph = sp.ph;
      c.dirSide = sp.dirSide; c.subType = sp.subType; c.quadrant = sp.quadrant;
      c.dx = dx; c.dy = dy;
      c.mv[0] = dx * 4; c.mv[1] = dy * 4;
      c.pred[0] = pred[0]; c.pred[1] = pred[1];
      c.mvd[0] = c.mv[0] - pred[0];
      c.mvd[1] = c.mv[1] - pred[1];
      c.sad = oraSad(s, sp, dx, dy);
      c.bits = testSeBits(c.mvd[0]) + testSeBits(c.mvd[1]);
      c.cost = c.sad + s.L * c.bits;
      if (!have || oraChoiceBetter(c, best)) { best = c; have = true; }
    }
  }
  for (int gy = sp.by; gy < sp.by + sp.ph; gy++)
    for (int gx = sp.bx; gx < sp.bx + sp.pw; gx++) {
      s.grid[gy][gx][0] = best.mv[0];
      s.grid[gy][gx][1] = best.mv[1];
    }
  return best;
}

int oraQuadrantSpecs(int qx, int qy, int sub, OraSpec specs[4]) {
  switch (sub) {
    case kSub8x8:
      specs[0] = {qx, qy, 2, 2, -1, sub, -1};
      return 1;
    case kSub8x4:
      specs[0] = {qx, qy, 2, 1, -1, sub, -1};
      specs[1] = {qx, qy + 1, 2, 1, -1, sub, -1};
      return 2;
    case kSub4x8:
      specs[0] = {qx, qy, 1, 2, -1, sub, -1};
      specs[1] = {qx + 1, qy, 1, 2, -1, sub, -1};
      return 2;
    case kSub4x4:
    default:
      specs[0] = {qx, qy, 1, 1, -1, sub, -1};
      specs[1] = {qx + 1, qy, 1, 1, -1, sub, -1};
      specs[2] = {qx, qy + 1, 1, 1, -1, sub, -1};
      specs[3] = {qx + 1, qy + 1, 1, 1, -1, sub, -1};
      return 4;
  }
}

OraPlan oraEvalSimple(OraState& s, int mt, const OraSpec* specs, int n) {
  memset(s.grid, 0, sizeof(s.grid));
  OraPlan p;
  p.mbType = mt;
  p.shapeBits = testUeBits((uint32_t)mt);
  for (int i = 0; i < n; i++) p.c[p.n++] = oraChoose(s, specs[i]);
  int sumCost = 0;
  for (int i = 0; i < p.n; i++) {
    p.totalSad += p.c[i].sad;
    p.mvdBits += p.c[i].bits;
    sumCost += p.c[i].cost;
  }
  p.totalCost = sumCost + s.L * p.shapeBits;
  return p;
}

OraPlan oraEvalP8x8(OraState& s) {
  memset(s.grid, 0, sizeof(s.grid));
  OraPlan p;
  p.mbType = kP8x8;
  p.shapeBits = testUeBits((uint32_t)kP8x8);
  static const int qx[4] = {0, 2, 0, 2};
  static const int qy[4] = {0, 0, 2, 2};
  for (int q = 0; q < 4; q++) {
    int qBase[4][4][2];
    memcpy(qBase, s.grid, sizeof(qBase));
    bool have = false;
    int bestSub = kSub4x4, bestRegionCost = 0, bestN = 0;
    OraChoice bestParts[4];
    for (int sub = kSub8x8; sub <= kSub4x4; sub++) {
      memcpy(s.grid, qBase, sizeof(s.grid));
      OraSpec specs[4];
      int n = oraQuadrantSpecs(qx[q], qy[q], sub, specs);
      for (int i = 0; i < n; i++) specs[i].quadrant = q;
      OraChoice parts[4];
      int regionCost = 0;
      for (int i = 0; i < n; i++) {
        parts[i] = oraChoose(s, specs[i]);
        regionCost += parts[i].cost;
      }
      regionCost += s.L * testUeBits((uint32_t)sub);
      if (!have || regionCost < bestRegionCost ||
          (regionCost == bestRegionCost && sub < bestSub)) {
        have = true; bestSub = sub; bestRegionCost = regionCost; bestN = n;
        for (int i = 0; i < n; i++) bestParts[i] = parts[i];
      }
    }
    memcpy(s.grid, qBase, sizeof(s.grid));
    for (int i = 0; i < bestN; i++) {
      const OraChoice& pc = bestParts[i];
      for (int gy = pc.by; gy < pc.by + pc.ph; gy++)
        for (int gx = pc.bx; gx < pc.bx + pc.pw; gx++) {
          s.grid[gy][gx][0] = pc.mv[0];
          s.grid[gy][gx][1] = pc.mv[1];
        }
    }
    p.sub[q] = bestSub;
    p.shapeBits += testUeBits((uint32_t)bestSub);
    for (int i = 0; i < bestN; i++) {
      p.c[p.n++] = bestParts[i];
      p.totalSad += bestParts[i].sad;
      p.mvdBits += bestParts[i].bits;
    }
  }
  int sumCost = 0;
  for (int i = 0; i < p.n; i++) sumCost += p.c[i].cost;
  p.totalCost = sumCost + s.L * p.shapeBits;
  return p;
}

OraPlan oraDecide(OraState& s) {
  const OraSpec s16[1] = {{0, 0, 4, 4, -1, -1, -1}};
  const OraSpec s16x8[2] = {
      {0, 0, 4, 2, 1, -1, -1},
      {0, 2, 4, 2, 0, -1, -1},
  };
  const OraSpec s8x16[2] = {
      {0, 0, 2, 4, 0, -1, -1},
      {2, 0, 2, 4, 2, -1, -1},
  };
  OraPlan plans[4];
  plans[0] = oraEvalSimple(s, kPL0_16x16, s16, 1);
  plans[1] = oraEvalSimple(s, kPL0_L0_16x8, s16x8, 2);
  plans[2] = oraEvalSimple(s, kPL0_L0_8x16, s8x16, 2);
  plans[3] = oraEvalP8x8(s);
  int best = 0;
  for (int i = 1; i < 4; i++) {
    if (plans[i].totalCost < plans[best].totalCost ||
        (plans[i].totalCost == plans[best].totalCost &&
         plans[i].mbType < plans[best].mbType))
      best = i;
  }
  return plans[best];
}

bool parsedMatchesOracle(const ParsedSlice& ps, const OraPlan& o,
                         std::string& diag) {
  if (!ps.ok || ps.isSkipRun || ps.intraInPSlice) {
    diag = "parsed slice not a partition MB (ok=" + std::to_string(ps.ok) +
           " skip=" + std::to_string(ps.isSkipRun) +
           " intra=" + std::to_string(ps.intraInPSlice) + ")";
    return false;
  }
  if ((int)ps.mbType != o.mbType) {
    diag = "mbType wire=" + std::to_string(ps.mbType) +
           " oracle=" + std::to_string(o.mbType);
    return false;
  }
  if (o.mbType == kP8x8) {
    for (int q = 0; q < 4; q++)
      if ((int)ps.sub[q] != o.sub[q]) {
        diag = "sub[" + std::to_string(q) + "] wire=" +
               std::to_string(ps.sub[q]) + " oracle=" +
               std::to_string(o.sub[q]);
        return false;
      }
  }
  if (ps.mvd.size() != (size_t)o.n) {
    diag = "mvd count wire=" + std::to_string(ps.mvd.size()) +
           " oracle=" + std::to_string(o.n);
    return false;
  }
  for (int i = 0; i < o.n; i++) {
    if (ps.mvd[i].first != o.c[i].mvd[0] ||
        ps.mvd[i].second != o.c[i].mvd[1]) {
      diag = "part " + std::to_string(i) + " mvd wire=(" +
             std::to_string(ps.mvd[i].first) + "," +
             std::to_string(ps.mvd[i].second) + ") oracle=(" +
             std::to_string(o.c[i].mvd[0]) + "," +
             std::to_string(o.c[i].mvd[1]) + ") mv=(" +
             std::to_string(o.c[i].mv[0]) + "," +
             std::to_string(o.c[i].mv[1]) + ") pred=(" +
             std::to_string(o.c[i].pred[0]) + "," +
             std::to_string(o.c[i].pred[1]) + ")";
      return false;
    }
  }
  return true;
}

// ============================================================================
// 16x16 search-scenario harness: builds a non-flat pattern and a motion
// layout (per-4x4-cell integer displacements), encodes I+P through the
// PUBLIC entry with partition search on, parses the real P bytes and runs
// the independent oracle against the encoder's actual IDR reconstruction.
// ============================================================================

struct MotionLayout {
  int dx[4][4];
  int dy[4][4];
};

MotionLayout uniformLayout(int mx, int my) {
  MotionLayout m;
  for (int gy = 0; gy < 4; gy++)
    for (int gx = 0; gx < 4; gx++) {
      m.dx[gy][gx] = mx;
      m.dy[gy][gx] = my;
    }
  return m;
}

MotionLayout halfVerticalLayout() {
  MotionLayout m = uniformLayout(0, 0);
  for (int gy = 0; gy < 2; gy++)
    for (int gx = 0; gx < 4; gx++) {
      m.dx[gy][gx] = 2; m.dy[gy][gx] = 0;     // top 16x8: +2 x
      m.dx[gy + 2][gx] = -2; m.dy[gy + 2][gx] = 0;  // bottom: -2 x
    }
  return m;
}

MotionLayout halfHorizontalLayout() {
  MotionLayout m = uniformLayout(0, 0);
  for (int gy = 0; gy < 4; gy++)
    for (int gx = 0; gx < 2; gx++) {
      m.dx[gy][gx] = 0; m.dy[gy][gx] = 2;        // left 8x16: +2 y
      m.dx[gy][gx + 2] = 0; m.dy[gy][gx + 2] = -2; // right: -2 y
    }
  return m;
}

MotionLayout fourQuadrantLayout() {
  MotionLayout m = uniformLayout(0, 0);
  for (int gy = 0; gy < 2; gy++)
    for (int gx = 0; gx < 2; gx++) {
      m.dx[gy][gx] = 2;  m.dy[gy][gx] = 2;    // TL
      m.dx[gy][gx + 2] = -2; m.dy[gy][gx + 2] = 2;   // TR
      m.dx[gy + 2][gx] = 2;  m.dy[gy + 2][gx] = -2; // BL
      m.dx[gy + 2][gx + 2] = -2; m.dy[gy + 2][gx + 2] = -2; // BR
    }
  return m;
}

// TL 8x8 split into two 8x4 halves with distinct motion; other quadrants
// uniform -> the encoder's P_8x8 greedy choice should select sub_mb_type 1
// (P_8x4) for quadrant 0 and 8x8 elsewhere: a five-part plan.
MotionLayout tl8x4Layout() {
  MotionLayout m = fourQuadrantLayout();
  for (int gx = 0; gx < 2; gx++) {
    m.dx[0][gx] = 3; m.dy[0][gx] = 1;    // TL top 8x4 (grid row 0)
    m.dx[1][gx] = -1; m.dy[1][gx] = 3;   // TL bottom 8x4 (grid row 1)
  }
  return m;
}

// TL quadrant split into four 4x4 cells with four distinct motions.
MotionLayout tl4x4Layout() {
  MotionLayout m = fourQuadrantLayout();
  m.dx[0][0] = 2;  m.dy[0][0] = 2;    // TL cell
  m.dx[0][1] = -2; m.dy[0][1] = 1;    // TR cell of the TL quadrant
  m.dx[1][0] = 1;  m.dy[1][0] = -2;   // BL cell
  m.dx[1][1] = -3; m.dy[1][1] = -1;   // BR cell (negative, near edge)
  return m;
}

void makePattern16(std::vector<uint8_t>& y, std::vector<uint8_t>& u,
                   std::vector<uint8_t>& v) {
  y.resize(16 * 16);
  u.assign(8 * 8, 128);
  v.assign(8 * 8, 128);
  for (int yy = 0; yy < 16; yy++) {
    for (int xx = 0; xx < 16; xx++) {
      int q = (xx / 8) + 2 * (yy / 8);
      int base = 42 + q * 42;  // four distinct non-flat quadrant levels
      int fine = ((xx * 7 + yy * 11 + (xx ^ yy) * 3) & 31) - 15;
      y[yy * 16 + xx] = clamp255(base + fine);
    }
  }
  for (int cy = 0; cy < 8; cy++)
    for (int cx = 0; cx < 8; cx++) {
      u[cy * 8 + cx] = clamp255(128 + ((cx * 13 + cy * 7) & 31) - 16);
      v[cy * 8 + cx] = clamp255(128 + ((cx * 5 + cy * 17) & 31) - 16);
    }
}

void buildShifted16(const std::vector<uint8_t>& pat,
                    const MotionLayout& ml, std::vector<uint8_t>& out) {
  out.resize(16 * 16);
  for (int yy = 0; yy < 16; yy++) {
    for (int xx = 0; xx < 16; xx++) {
      int gx = xx / 4, gy = yy / 4;
      int mx = ml.dx[gy][gx], my = ml.dy[gy][gx];
      int sx = clampIdx(xx + mx, 16);
      int sy = clampIdx(yy + my, 16);
      out[yy * 16 + xx] = pat[sy * 16 + sx];
    }
  }
}

struct Scenario16Result {
  bool encoded = false;
  ParsedSlice ps;
  OraPlan ora;
  std::string diag;
  bool decoded = false;
  int decodedFrames = 0;
  int decoderParts = -1;
  int lastQp = -1;
};

Scenario16Result runScenario16(const MotionLayout& ml, int qp, int range) {
  Scenario16Result r;
  std::vector<uint8_t> patY, patU, patV, src1;
  makePattern16(patY, patU, patV);
  buildShifted16(patY, ml, src1);

  TinyH264Encoder<> enc;
  enc.setSize(16, 16);
  enc.setQp(qp);
  enc.setMotionSearchRange(range);
  if (!enc.setPartitionSearch(true)) {
    r.diag = "SoftwareEncoder setPartitionSearch(true) returned false";
    return r;
  }
  std::vector<uint8_t> buf(1 << 18);
  size_t n0 = enc.encodeFrame(patY.data(), patU.data(), patV.data(),
                              buf.data(), buf.size());
  if (n0 == 0) { r.diag = "I-frame encode failed"; return r; }
  std::vector<uint8_t> refRec(16 * 16);
  memcpy(refRec.data(), enc.y(), refRec.size());
  size_t n1 = enc.encodeFrame(src1.data(), patU.data(), patV.data(),
                              buf.data() + n0, buf.size() - n0);
  r.lastQp = enc.lastQp();
  if (n1 == 0) { r.diag = "P-frame encode failed"; return r; }
  r.encoded = true;

  r.ps = parseFirstP(buf.data() + n0, n1);

  std::vector<uint8_t> comb;
  comb.insert(comb.end(), buf.begin(), buf.begin() + (long)(n0 + n1));
  TinyH264Decoder<> dec;
  dec.setCallback(countFramesCb, &r.decodedFrames);
  dec.write(comb.data(), comb.size());
  r.decoded = !dec.hasError() && r.decodedFrames == 2;
  if (r.decoded)
    r.decoderParts = dec.mbInfoTable().at(0, 0).numPartitions;

  OraState s;
  s.srcY = src1.data(); s.srcStride = 16;
  s.refY = refRec.data(); s.refStride = 16; s.refW = 16; s.refH = 16;
  s.range = range;
  s.L = 1 + qp / 6;
  r.ora = oraDecide(s);

  if (!parsedMatchesOracle(r.ps, r.ora, r.diag)) return r;
  if (r.decoderParts != r.ora.n) {
    r.diag = "decoder saved partition count " +
             std::to_string(r.decoderParts) + " != oracle " +
             std::to_string(r.ora.n);
  }
  return r;
}

// ============================================================================
// Full-plane YUV comparison against tight snapshots.
// ============================================================================

int countPlaneMismatch(const uint8_t* got, int gotStride, const uint8_t* exp,
                       int w, int h) {
  int mism = 0;
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++)
      if (got[(size_t)y * gotStride + x] != exp[(size_t)y * w + x]) ++mism;
  return mism;
}

void appendNal(std::vector<uint8_t>& out, const uint8_t* rbsp, size_t len,
               uint8_t refIdc, uint8_t type) {
  size_t before = out.size();
  out.resize(before + len + 16);
  size_t n = writeNalUnit(out.data() + before, out.size() - before, refIdc,
                          type, rbsp, len);
  out.resize(before + n);
}

}  // namespace

// ============================================================================
// SEARCH group cases
// ============================================================================

static int case_search_setter_contract() {
  // Public facade on the native (software) build.
  TinyH264Encoder<> enc;
  TASK_CHECK(enc.partitionSearch() == false);  // default off -> old stream
  TASK_CHECK(enc.setPartitionSearch(true) == true);
  TASK_CHECK(enc.partitionSearch() == true);
  TASK_CHECK(enc.setPartitionSearch(false) == true);
  TASK_CHECK(enc.partitionSearch() == false);
  // hardwareAvailable() is a compile-time answer: false on this host build
  // (the HwEncoderP4 rejection override lives under the ESP32-P4 guard).
  TASK_CHECK(TinyH264Encoder<>::hardwareAvailable() == false);

  // The non-templated SoftwareEncoder the facade wraps must expose the same
  // bool contract and accept true (software mode returns true).
  AllocatorMemoryResource<StdAllocator<uint8_t>> memRes;
  SoftwareEncoder sw(memRes);
  TASK_CHECK(sw.partitionSearch() == false);
  TASK_CHECK(sw.setPartitionSearch(true) == true);
  TASK_CHECK(sw.partitionSearch() == true);
  TASK_CHECK(sw.setPartitionSearch(false) == true);
  return 0;
}

static int case_search_16x16_negative_edge() {
  // Uniform -2 px horizontal motion from the left border: exercises a
  // negative displacement and edge replication (candidate dx=-2 reads
  // reference column 0 for the first two source columns).
  Scenario16Result r = runScenario16(uniformLayout(-2, 0), /*qp=*/4,
                                    /*range=*/6);
  TASK_CHECK(r.encoded);
  TASK_CHECK(r.decoded);
  TASK_CHECK(r.ps.ok);
  TASK_CHECK(r.ps.mbType == kPL0_16x16);
  TASK_CHECK(r.ora.mbType == kPL0_16x16);
  TASK_CHECK(r.ora.n == 1);
  TASK_CHECK(r.ora.c[0].dx == -2);
  TASK_CHECK(r.ora.c[0].mvd[0] == -8);  // lone MB at picture edge: pred 0
  TASK_CHECK(r.decoderParts == 1);
  TASK_CHECK(r.diag.empty());
  if (!r.diag.empty()) printf("  [diag] %s\n", r.diag.c_str());
  return 0;
}

static int case_search_16x8_top_bottom_dependency() {
  Scenario16Result r = runScenario16(halfVerticalLayout(), 4, 6);
  TASK_CHECK(r.encoded);
  TASK_CHECK(r.decoded);
  TASK_CHECK(r.ps.ok);
  TASK_CHECK(r.ps.mbType == kPL0_L0_16x8);  // intended shape actually wins
  TASK_CHECK(r.ora.mbType == kPL0_L0_16x8);
  TASK_CHECK(r.ora.n == 2);
  // Top partition is selected first with the edge predictor (0,0); the
  // bottom partition's predictor is the top's committed MV via the local
  // B neighbor (directional side=0 A-shortcut misses at the left edge,
  // then exactly-one-match B gives the top MV).
  TASK_CHECK(r.ora.c[0].by == 0 && r.ora.c[0].ph == 2);
  TASK_CHECK(r.ora.c[1].by == 2 && r.ora.c[1].ph == 2);
  TASK_CHECK(r.ora.c[0].mv[0] == 8);       // top moves +2 px
  TASK_CHECK(r.ora.c[1].mv[0] == -8);      // bottom moves -2 px
  TASK_CHECK(r.ora.c[1].pred[0] == 8);     // depends on first partition
  TASK_CHECK(r.ora.c[1].mvd[0] == -16);    // -8 - 8
  TASK_CHECK(r.ps.mvd.size() == 2);
  TASK_CHECK(r.ps.mvd[1].first == -16);    // real wire carries the chained MVD
  TASK_CHECK(r.decoderParts == 2);
  TASK_CHECK(r.diag.empty());
  if (!r.diag.empty()) printf("  [diag] %s\n", r.diag.c_str());
  return 0;
}

static int case_search_8x16_left_right_dependency() {
  Scenario16Result r = runScenario16(halfHorizontalLayout(), 4, 6);
  TASK_CHECK(r.encoded);
  TASK_CHECK(r.decoded);
  TASK_CHECK(r.ps.ok);
  TASK_CHECK(r.ps.mbType == kPL0_L0_8x16);
  TASK_CHECK(r.ora.mbType == kPL0_L0_8x16);
  TASK_CHECK(r.ora.n == 2);
  TASK_CHECK(r.ora.c[0].bx == 0 && r.ora.c[0].pw == 2);  // left first
  TASK_CHECK(r.ora.c[1].bx == 2 && r.ora.c[1].pw == 2);  // right second
  TASK_CHECK(r.ora.c[0].mv[1] == 8);    // left moves +2 y
  TASK_CHECK(r.ora.c[1].mv[1] == -8);   // right moves -2 y
  // Right partition's A neighbor is the left partition's committed MV.
  TASK_CHECK(r.ora.c[1].pred[1] == 8);
  TASK_CHECK(r.ora.c[1].mvd[1] == -16);
  TASK_CHECK(r.ps.mvd.size() == 2);
  TASK_CHECK(r.ps.mvd[1].second == -16);
  TASK_CHECK(r.decoderParts == 2);
  TASK_CHECK(r.diag.empty());
  if (!r.diag.empty()) printf("  [diag] %s\n", r.diag.c_str());
  return 0;
}

static int case_search_p8x8_four_quadrants() {
  Scenario16Result r = runScenario16(fourQuadrantLayout(), 4, 6);
  TASK_CHECK(r.encoded);
  TASK_CHECK(r.decoded);
  TASK_CHECK(r.ps.ok);
  TASK_CHECK(r.ps.mbType == kP8x8);
  TASK_CHECK(r.ora.mbType == kP8x8);
  // Constant motion inside each 8x8 quadrant -> every quadrant greedily
  // keeps the one-partition P_8x8 sub-shape (smallest sub code on ties).
  for (int q = 0; q < 4; q++) {
    TASK_CHECK(r.ps.sub[q] == kSub8x8);
    TASK_CHECK(r.ora.sub[q] == kSub8x8);
  }
  TASK_CHECK(r.ora.n == 4);
  // Wire order TL,TR,BL,BR with the four distinct displacements.
  TASK_CHECK(r.ora.c[0].mv[0] == 8 && r.ora.c[0].mv[1] == 8);
  TASK_CHECK(r.ora.c[1].mv[0] == -8 && r.ora.c[1].mv[1] == 8);
  TASK_CHECK(r.ora.c[2].mv[0] == 8 && r.ora.c[2].mv[1] == -8);
  TASK_CHECK(r.ora.c[3].mv[0] == -8 && r.ora.c[3].mv[1] == -8);
  TASK_CHECK(r.ps.mvd.size() == 4);
  TASK_CHECK(r.decoderParts == 4);
  TASK_CHECK(r.diag.empty());
  if (!r.diag.empty()) printf("  [diag] %s\n", r.diag.c_str());
  return 0;
}

static int case_search_subshape_greedy_restore() {
  // TL quadrant split into two 8x4 halves with different motion: the
  // greedy quadrant choice must select P_8x4 for q0 while the discarded
  // P_8x8/P_4x8/P_4x4 trials' MVs are rolled back (the oracle models the
  // same restore and the byte comparison proves no leakage).
  Scenario16Result r5 = runScenario16(tl8x4Layout(), 4, 6);
  TASK_CHECK(r5.encoded);
  TASK_CHECK(r5.decoded);
  TASK_CHECK(r5.ps.mbType == kP8x8);
  TASK_CHECK(r5.ps.sub[0] == kSub8x4);
  TASK_CHECK(r5.ora.sub[0] == kSub8x4);
  TASK_CHECK(r5.ps.sub[1] == kSub8x8);
  TASK_CHECK(r5.ps.sub[2] == kSub8x8);
  TASK_CHECK(r5.ps.sub[3] == kSub8x8);
  TASK_CHECK(r5.ora.n == 5);  // 2 (8x4) + 1 + 1 + 1
  TASK_CHECK(r5.ps.mvd.size() == 5);
  TASK_CHECK(r5.decoderParts == 5);
  TASK_CHECK(r5.diag.empty());
  if (!r5.diag.empty()) printf("  [diag 5] %s\n", r5.diag.c_str());

  // TL quadrant split to four 4x4 cells: a 7-part plan and a stronger
  // state-restore exercise (four nested trial shapes per quadrant).
  Scenario16Result r16 = runScenario16(tl4x4Layout(), 2, 6);
  TASK_CHECK(r16.encoded);
  TASK_CHECK(r16.decoded);
  TASK_CHECK(r16.ps.mbType == kP8x8);
  TASK_CHECK(r16.ps.sub[0] == kSub4x4);
  TASK_CHECK(r16.ora.sub[0] == kSub4x4);
  TASK_CHECK(r16.ora.n == 7);  // 4 + 1 + 1 + 1
  TASK_CHECK(r16.ps.mvd.size() == 7);
  TASK_CHECK(r16.decoderParts == 7);
  TASK_CHECK(r16.diag.empty());
  if (!r16.diag.empty()) printf("  [diag 7] %s\n", r16.diag.c_str());
  return 0;
}

static int case_search_cost_formula_and_windows() {
  // Sweep QP (changes L = 1 + floor(QP/6)) and search range (candidate
  // window); the independent oracle uses the same L/window and must match
  // the real stream every time, including ranges narrower than the craft's
  // displacements (the search then picks the window-edge best).
  MotionLayout l3 = fourQuadrantLayout();
  MotionLayout l4 = tl8x4Layout();
  MotionLayout l5 = tl4x4Layout();
  const MotionLayout* layouts[3] = {&l3, &l4, &l5};
  const int qps[4] = {0, 6, 26, 40};
  const int ranges[3] = {1, 4, 8};
  int runs = 0;
  for (int li = 0; li < 3; li++) {
    for (int qi = 0; qi < 4; qi++) {
      for (int ri = 0; ri < 3; ri++) {
        Scenario16Result r = runScenario16(*layouts[li], qps[qi], ranges[ri]);
        TASK_CHECK(r.encoded);
        TASK_CHECK(r.decoded);
        TASK_CHECK(r.ps.ok);
        TASK_CHECK(r.lastQp == qps[qi]);
        TASK_CHECK(r.diag.empty());
        if (!r.diag.empty())
          printf("  [diag] layout=%d qp=%d range=%d: %s\n", li, qps[qi],
                 ranges[ri], r.diag.c_str());
        ++runs;
      }
    }
  }
  TASK_CHECK(runs == 36);
  return 0;
}

// ============================================================================
// SYNTAX group cases
// ============================================================================

static int case_syntax_exp_golomb_lengths() {
  // Hand-computed Exp-Golomb lengths for the exact code sets the decision
  // costs count (mb_type/sub_mb_type codes 0..4 and signed mvd values).
  TASK_CHECK(testUeBits(0) == 1);
  TASK_CHECK(testUeBits(1) == 3);
  TASK_CHECK(testUeBits(2) == 3);
  TASK_CHECK(testUeBits(3) == 5);
  TASK_CHECK(testUeBits(4) == 5);
  TASK_CHECK(testSeBits(0) == 1);
  TASK_CHECK(testSeBits(1) == 3);
  TASK_CHECK(testSeBits(-1) == 3);
  TASK_CHECK(testSeBits(2) == 5);
  TASK_CHECK(testSeBits(-2) == 5);
  TASK_CHECK(testSeBits(8) == 9);
  TASK_CHECK(testSeBits(-8) == 9);
  TASK_CHECK(testSeBits(-16) == 11);
  // The production cost primitives must agree with the independent table.
  TASK_CHECK(partitionUeBits(0) == 1);
  TASK_CHECK(partitionUeBits(3) == 5);
  TASK_CHECK(partitionSeBits(0) == 1);
  TASK_CHECK(partitionSeBits(-16) == 11);
  TASK_CHECK(1 + 40 / 6 == 7);  // L at QP 40
  TASK_CHECK(1 + 26 / 6 == 5);  // L at QP 26
  return 0;
}

static int case_syntax_wire_codes_and_decoder_list() {
  // The five-part encoder stream from the TL-8x4 craft: walk the raw NAL
  // ourselves and check the exact code sequence/order, then cross-check the
  // decoder's saved partition list topology.
  Scenario16Result r = runScenario16(tl8x4Layout(), 24, 6);
  TASK_CHECK(r.encoded);
  TASK_CHECK(r.ps.ok);
  TASK_CHECK(r.ps.mbType == kP8x8);
  TASK_CHECK(r.ps.sub[0] == kSub8x4);
  TASK_CHECK(r.ps.sub[1] == kSub8x8);
  TASK_CHECK(r.ps.sub[2] == kSub8x8);
  TASK_CHECK(r.ps.sub[3] == kSub8x8);
  TASK_CHECK(r.ps.mvd.size() == 5);
  // Every on-wire mvd must equal the independently enumerated oracle's
  // MVD in syntax order (the craft's actual motions are layout-derived,
  // not hand-assumed constants at this QP).
  std::string diag;
  TASK_CHECK(parsedMatchesOracle(r.ps, r.ora, diag));
  if (!diag.empty()) printf("  [diag] %s\n", diag.c_str());
  // The five wire partitions follow syntax order with the greedy P_8x8
  // topology (q0 = 8x4 -> two parts, q1..q3 = 8x8 -> one each).
  TASK_CHECK(r.ora.n == 5);
  TASK_CHECK(r.decoded && r.decoderParts == 5);

  // The decoder's saved list records geometry + final MV in wire order.
  // (Re-encode the identical deterministic scenario and inspect via the
  // public decoder facade; the plan is deterministic, so its MVs match r.)
  std::vector<uint8_t> patY, patU, patV, src1;
  makePattern16(patY, patU, patV);
  buildShifted16(patY, tl8x4Layout(), src1);
  TinyH264Encoder<> enc;
  enc.setSize(16, 16); enc.setQp(24); enc.setMotionSearchRange(6);
  enc.setPartitionSearch(true);
  std::vector<uint8_t> buf(1 << 18);
  size_t n0 = enc.encodeFrame(patY.data(), patU.data(), patV.data(),
                              buf.data(), buf.size());
  size_t n1 = enc.encodeFrame(src1.data(), patU.data(), patV.data(),
                              buf.data() + n0, buf.size() - n0);
  TinyH264Decoder<> dec;
  int frames = 0;
  dec.setCallback(countFramesCb, &frames);
  dec.write(buf.data(), n0 + n1);
  TASK_CHECK(!dec.hasError() && frames == 2);
  const MacroblockInfo& mb = dec.mbInfoTable().at(0, 0);
  TASK_CHECK(mb.numPartitions == 5);
  TASK_CHECK(mb.partitions[0].pw == 2 && mb.partitions[0].ph == 1);
  TASK_CHECK(mb.partitions[1].by == 1 && mb.partitions[1].ph == 1);
  TASK_CHECK(mb.partitions[2].bx == 2 && mb.partitions[2].by == 0);
  TASK_CHECK(mb.partitions[3].bx == 0 && mb.partitions[3].by == 2);
  TASK_CHECK(mb.partitions[4].bx == 2 && mb.partitions[4].by == 2);
  for (int i = 0; i < 5; i++) {
    TASK_CHECK(mb.partitions[i].mv[0] == r.ora.c[i].mv[0]);
    TASK_CHECK(mb.partitions[i].mv[1] == r.ora.c[i].mv[1]);
  }
  return 0;
}

static int case_syntax_off_path_byte_identical_fixed_qp() {
  // The switch defaults off and explicitly false must produce byte-identical
  // streams on the same deterministic sequence (fixed QP).
  const int W = 32, H = 16, FR = W * H * 3 / 2;
  std::vector<uint8_t> seq;
  for (int f = 0; f < 4; f++) {
    std::vector<uint8_t> frame(FR);
    for (int i = 0; i < FR; i++)
      frame[i] = (uint8_t)((i * 31 + f * 17 + (i >> 3)) & 0xFF);
    seq.insert(seq.end(), frame.begin(), frame.end());
  }
  auto encodeAll = [&](bool explicitFalse, std::vector<uint8_t>& out) -> bool {
    TinyH264Encoder<> enc;
    enc.setSize(W, H);
    enc.setQp(22);
    enc.setMotionSearchRange(5);
    if (explicitFalse && !enc.setPartitionSearch(false)) return false;
    out.clear();
    std::vector<uint8_t> buf(1 << 18);
    for (int f = 0; f < 4; f++) {
      const uint8_t* fr = seq.data() + (size_t)f * FR;
      size_t n = enc.encodeFrame(fr, fr + W * H,
                                 fr + W * H + (W / 2) * (H / 2),
                                 buf.data() + out.size(),
                                 buf.size() - out.size());
      if (n == 0) return false;
      out.resize(out.size() + n);
    }
    return true;
  };
  std::vector<uint8_t> a, b;
  TASK_CHECK(encodeAll(false, a));
  TASK_CHECK(encodeAll(true, b));
  TASK_CHECK(a.size() == b.size() && a.size() > 0);
  TASK_CHECK(memcmp(a.data(), b.data(), a.size()) == 0);
  return 0;
}

// ============================================================================
// REFERENCE group: hand-constructed 5/16-partition streams
// ============================================================================

struct HandExpect {
  int W = 64, H = 64;
  std::vector<uint8_t> expY, expU, expV;
  int expectParts = 0;
  struct Pt { int bx, by, pw, ph; int mv[2]; };
  std::vector<Pt> parts;
};

// Builds the 64x64 structured IDR prefix with the public (off-mode) encoder
// and snapshots its deblocked reconstruction, which the hand-built P
// frames reference exactly (the decoder's own IDR decode is checked equal
// to this snapshot first).
static bool buildIdrPrefix64(std::vector<uint8_t>& idrStream,
                            std::vector<uint8_t>& refY,
                            std::vector<uint8_t>& refU,
                            std::vector<uint8_t>& refV) {
  const int W = 64, H = 64;
  std::vector<uint8_t> y(W * H), u((W / 2) * (H / 2)), v((W / 2) * (H / 2));
  for (int yy = 0; yy < H; yy++)
    for (int xx = 0; xx < W; xx++) {
      int q = (xx / 16) + 4 * (yy / 16);  // 16 MBs, 4x4 grid
      int base = 30 + (q * 37) % 190;
      int fine = ((xx * 5 + yy * 13 + ((xx ^ yy) * 7)) & 47) - 23;
      y[yy * W + xx] = clamp255(base + fine);
    }
  for (int cy = 0; cy < H / 2; cy++)
    for (int cx = 0; cx < W / 2; cx++) {
      u[cy * (W / 2) + cx] = clamp255(128 + ((cx * 11 + cy * 19) & 47) - 23);
      v[cy * (W / 2) + cx] = clamp255(128 + ((cx * 7 + cy * 23) & 47) - 23);
    }
  TinyH264Encoder<> enc;
  enc.setSize(W, H);
  enc.setQp(26);
  std::vector<uint8_t> buf(1 << 18);
  size_t n = enc.encodeFrame(y.data(), u.data(), v.data(), buf.data(),
                             buf.size());
  if (n == 0) return false;
  idrStream.assign(buf.begin(), buf.begin() + n);
  refY.assign(enc.y(), enc.y() + W * H);
  refU.assign(enc.u(), enc.u() + (W / 2) * (H / 2));
  refV.assign(enc.v(), enc.v() + (W / 2) * (H / 2));
  return true;
}

// Writes a PPS with id=1 and deblocking_filter_control_present_flag=1 so
// the hand-built P slice can disable deblocking (idc=1), making the decoded
// pixels exactly the independently computed MC (+residual) expectation.
static void appendPps1Nal(std::vector<uint8_t>& out) {
  MiniBW pps;
  pps.ue(1);          // pic_parameter_set_id = 1
  pps.ue(0);          // seq_parameter_set_id = 0 (encoder's SPS)
  pps.flag(0);        // entropy_coding_mode_flag = CAVLC
  pps.flag(0);        // bottom_field_pic_order_in_frame_present_flag
  pps.ue(0);          // num_slice_groups_minus1
  pps.ue(0);          // num_ref_idx_l0_default_active_minus1
  pps.ue(0);          // num_ref_idx_l1_default_active_minus1
  pps.flag(0);        // weighted_pred_flag
  pps.u(0, 2);        // weighted_bipred_idc
  pps.se(0);          // pic_init_qp_minus26 (QP 26)
  pps.se(0);          // pic_init_qs_minus26
  pps.se(0);          // chroma_qp_index_offset
  pps.flag(1);        // deblocking_filter_control_present_flag
  pps.flag(0);        // constrained_intra_pred_flag
  pps.flag(0);        // redundant_pic_cnt_present_flag
  pps.trailing();
  appendNal(out, pps.data(), pps.bytes(), /*refIdc=*/3, kNalPps);
}

// Applies one partition's integer-pel edge-replicated copy to the expected
// frame planes. `mvQ` is the luma MV in quarter units; callers pass
// multiples of 8 so luma lands on an even integer pixel and chroma on an
// integer chroma sample (exact copy, no interpolation).
static void expectedCopyRegion(HandExpect& e, const std::vector<uint8_t>& refY,
                               const std::vector<uint8_t>& refU,
                               const std::vector<uint8_t>& refV, int bx, int by,
                               int pw, int ph, int mvQx, int mvQy) {
  const int W = e.W, H = e.H;
  int px = bx * 4, py = by * 4, w = pw * 4, h = ph * 4;
  int dx = mvQx / 4, dy = mvQy / 4;
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++) {
      int sx = clampIdx(px + x + dx, W);
      int sy = clampIdx(py + y + dy, H);
      e.expY[(py + y) * W + (px + x)] = refY[sy * W + sx];
    }
  int cpx = bx * 2, cpy = by * 2, cw = pw * 2, ch = ph * 2;
  int cdx = mvQx / 8, cdy = mvQy / 8;
  for (int y = 0; y < ch; y++)
    for (int x = 0; x < cw; x++) {
      int sx = clampIdx(cpx + x + cdx, W / 2);
      int sy = clampIdx(cpy + y + cdy, H / 2);
      e.expU[(cpy + y) * (W / 2) + (cpx + x)] = refU[sy * (W / 2) + sx];
      e.expV[(cpy + y) * (W / 2) + (cpx + x)] = refV[sy * (W / 2) + sx];
    }
}

// Fills the expected frame: MB(0,0) from the fixture's partition list,
// every other MB as P_Skip with MV (0,0) (the edge/neighbor zero rules
// make all 15 skip MBs infer zero).
static void finalizeExpectedFrame(HandExpect& e,
                                  const std::vector<uint8_t>& refY,
                                  const std::vector<uint8_t>& refU,
                                  const std::vector<uint8_t>& refV) {
  e.expY.assign(e.W * e.H, 0);
  e.expU.assign((e.W / 2) * (e.H / 2), 128);
  e.expV.assign((e.W / 2) * (e.H / 2), 128);
  // All non-special MBs copy the reference at the same position (skip MV 0).
  for (int yy = 0; yy < e.H; yy++)
    for (int xx = 0; xx < e.W; xx++)
      e.expY[yy * e.W + xx] = refY[yy * e.W + xx];
  for (int cy = 0; cy < e.H / 2; cy++)
    for (int cx = 0; cx < e.W / 2; cx++) {
      e.expU[cy * (e.W / 2) + cx] = refU[cy * (e.W / 2) + cx];
      e.expV[cy * (e.W / 2) + cx] = refV[cy * (e.W / 2) + cx];
    }
  // Overlay the special MB(0,0) partitions with their chosen MVs.
  for (const auto& p : e.parts)
    expectedCopyRegion(e, refY, refU, refV, p.bx, p.by, p.pw, p.ph, p.mv[0],
                       p.mv[1]);
}

// Computes mvd for a fixed chosen-MV wire plan using the test's own
// predictor/grid simulation (same rule as the oracle), and writes the
// partition header into `bw` (any writer with ue()/se(): MiniBW or the
// production BitWriter).
struct FixedPart {
  int bx, by, pw, ph, dirSide, subType, quadrant;
  int mv[2];
};

template <class Writer>
void writeFixedPartitionHeader(Writer& bw, int mbType,
                               const std::array<int, 4>& subs,
                               const std::vector<FixedPart>& parts) {
  bw.ue((uint32_t)mbType);
  if (mbType == kP8x8)
    for (int q = 0; q < 4; q++) bw.ue((uint32_t)subs[q]);
  // Simulate the decoder predictor chain on the MB(0,0) grid.
  OraState st;  // mbX=mbY=0, no cross neighbors (picture origin)
  for (const auto& p : parts) {
    int pred[2];
    oraPredict(st, p.bx, p.by, p.pw, p.ph, p.dirSide, pred);
    int mvdx = p.mv[0] - pred[0];
    int mvdy = p.mv[1] - pred[1];
    bw.se(mvdx);
    bw.se(mvdy);
    for (int gy = p.by; gy < p.by + p.ph; gy++)
      for (int gx = p.bx; gx < p.bx + p.pw; gx++) {
        st.grid[gy][gx][0] = p.mv[0];
        st.grid[gy][gx][1] = p.mv[1];
      }
  }
}

// Builds the hand 5-partition P stream: P_8x8 with quadrant 0 = P_8x4
// (two 8x4 parts) and quadrants 1..3 = P_8x8 -> 5 motion partitions,
// zero residual, mixed zero-MVD and motion including a negative/edge MV.
static bool buildHandFiveStream(const std::vector<uint8_t>& idr,
                                 const std::vector<uint8_t>& refY,
                                 const std::vector<uint8_t>& refU,
                                 const std::vector<uint8_t>& refV,
                                 std::vector<uint8_t>& stream,
                                 HandExpect& expect) {
  (void)refU; (void)refV;
  stream = idr;
  appendPps1Nal(stream);

  std::array<int, 4> subs = {kSub8x4, kSub8x8, kSub8x8, kSub8x8};
  std::vector<FixedPart> parts = {
      // q0 top 8x4: MV (0,0) and predictor (0,0) -> zero MVD / zero motion
      {0, 0, 2, 1, -1, kSub8x4, 0, {0, 0}},
      // q0 bottom 8x4: +2 px right (edge-safe, MV multiple of 8)
      {0, 1, 2, 1, -1, kSub8x4, 0, {8, 0}},
      // q1 TR 8x8: MV (0,0); predictor from q0 top A cell is (0,0)
      {2, 0, 2, 2, -1, kSub8x8, 1, {0, 0}},
      // q2 BL 8x8: -2 px left from x=0 -> edge replication, negative MV
      {0, 2, 2, 2, -1, kSub8x8, 2, {-8, 0}},
      // q3 BR 8x8: +2 px down; predictor median of q2/q1/q0-bottom = 0
      {2, 2, 2, 2, -1, kSub8x8, 3, {0, 8}},
  };

  MiniBW sl;
  sl.ue(0);          // first_mb_in_slice
  sl.ue(5);          // slice_type = P
  sl.ue(1);          // pps_id = 1 (our deblock-disabled PPS)
  sl.u(1, 8);        // frame_num = 1
  sl.flag(0);        // num_ref_idx_active_override_flag
  sl.flag(0);        // ref_pic_list_modification_flag_l0
  sl.flag(0);        // adaptive_ref_pic_marking_mode_flag
  sl.se(0);          // slice_qp_delta (QP 26 == PPS init)
  sl.ue(1);          // disable_deblocking_filter_idc = 1 (no offsets follow)
  sl.ue(0);          // mb_skip_run before MB(0,0)
  writeFixedPartitionHeader(sl, kP8x8, subs, parts);
  // cbp = 0 (all zero residual): code lookup via the shared Inter table.
  uint32_t cbpCode0 = 0;
  for (uint32_t i = 0; i < 48; i++)
    if (kCbpInter[i] == 0) { cbpCode0 = i; break; }
  sl.ue(cbpCode0);
  sl.ue(15);         // mb_skip_run for MB(1,0)..MB(3,3) (15 skip MBs)
  sl.trailing();
  appendNal(stream, sl.data(), sl.bytes(), 3, kNalSliceNonIdr);

  expect.expectParts = 5;
  for (const auto& p : parts) {
    HandExpect::Pt pt;
    pt.bx = p.bx; pt.by = p.by; pt.pw = p.pw; pt.ph = p.ph;
    pt.mv[0] = p.mv[0]; pt.mv[1] = p.mv[1];
    expect.parts.push_back(pt);
  }
  finalizeExpectedFrame(expect, refY, refU, refV);
  return true;
}

// Builds the hand 16-partition P stream: all four quadrants P_4x4 (16
// 4x4 partitions), mixed MVs incl. negative/edge, and a real non-zero
// luma residual in block 0 (CAVLC level 7 at scan position 0) so the
// decoder's full sub-partition + residual routing is exercised.
static bool buildHandSixteenStream(const std::vector<uint8_t>& idr,
                                   const std::vector<uint8_t>& refY,
                                   const std::vector<uint8_t>& refU,
                                   const std::vector<uint8_t>& refV,
                                   std::vector<uint8_t>& stream,
                                   HandExpect& expect) {
  stream = idr;
  appendPps1Nal(stream);

  std::array<int, 4> subs = {kSub4x4, kSub4x4, kSub4x4, kSub4x4};
  // Wire/syntax order: per quadrant TL,TR,BL,BR 4x4 cells; MVs are quarter
  // units multiples of 8 (exact integer-pel luma + integer chroma copies).
  const int mvTable[16][2] = {
      {0, 0},     // q0 TL (0,0) zero MVD chain start
      {8, 0},     // q0 TR +2x
      {-8, 0},    // q0 BL -2x (left edge for the x=0 column cells)
      {0, 8},     // q0 BR +2y
      {-8, 0},    // q1 TL (grid 2,0) negative
      {0, -8},    // q1 TR up
      {8, 8},     // q1 BL
      {-8, -8},   // q1 BR negative/negative
      {0, 8},     // q2 TL (grid 0,2) down
      {8, 0},     // q2 TR
      {-16, 0},   // q2 BL: -4 px at x=0 -> strong edge replication
      {0, -8},    // q2 BR up
      {8, 0},     // q3 TL (grid 2,2)
      {0, 8},     // q3 TR down
      {-8, 8},    // q3 BL
      {8, -8},    // q3 BR
  };
  std::vector<FixedPart> parts;
  static const int qx[4] = {0, 2, 0, 2};
  static const int qy[4] = {0, 0, 2, 2};
  int mi = 0;
  for (int q = 0; q < 4; q++) {
    int coords[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
    for (int k = 0; k < 4; k++) {
      parts.push_back({qx[q] + coords[k][0], qy[q] + coords[k][1], 1, 1, -1,
                       kSub4x4, q, {mvTable[mi][0], mvTable[mi][1]}});
      ++mi;
    }
  }

  std::vector<uint8_t> rbsp(65536, 0);
  BitWriter bw(rbsp.data(), rbsp.size());
  bw.ue(0);          // first_mb_in_slice
  bw.ue(5);          // slice_type P
  bw.ue(1);          // pps_id 1
  bw.u(1, 8);        // frame_num 1
  bw.flag(0);
  bw.flag(0);
  bw.flag(0);
  bw.se(0);          // slice_qp_delta
  bw.ue(1);          // deblock idc = 1
  bw.ue(0);          // mb_skip_run
  writeFixedPartitionHeader(bw, kP8x8, subs, parts);

  // cbpLuma = 1 (only luma quadrant 0 / blocks 0..3 coded), cbpChroma = 0.
  uint32_t wantCbp = 0x01;
  uint32_t cbpCode = 0;
  bool foundCbp = false;
  for (uint32_t i = 0; i < 48; i++)
    if (kCbpInter[i] == wantCbp) { cbpCode = i; foundCbp = true; break; }
  if (!foundCbp || bw.error()) return false;
  bw.ue(cbpCode);
  bw.se(0);  // mb_qp_delta (QP stays 26)

  // CAVLC residual for blocks 0..3 (quadrant 0). Block 0 carries a single
  // level 7 at scan position 0; the other three are all-zero. nC is the
  // same neighbor prediction the decoder computes from its nnz grid at
  // the picture origin (cross-MB neighbors unavailable).
  uint8_t nnz[16] = {0};
  auto fixtureNc = [&](int blk) {
    int bx = kBlk4x4X[blk], by = kBlk4x4Y[blk];
    auto nnzAt = [&](int gx, int gy) -> int {
      if (gx < 0 || gy < 0 || gx > 3 || gy > 3) return -1;
      return nnz[kInvBlk4x4[gy][gx]];
    };
    return predictNc(nnzAt(bx - 1, by), nnzAt(bx, by - 1));
  };
  for (int blk = 0; blk < 4; blk++) {
    int32_t scan[16] = {0};
    if (blk == 0) scan[0] = 7;
    encodeResidualBlockCavlc(bw, fixtureNc(blk), 16, scan);
    uint32_t total = 0;
    for (int k = 0; k < 16; k++) if (scan[k] != 0) ++total;
    nnz[blk] = (uint8_t)total;
  }
  if (bw.error()) return false;

  bw.ue(15);         // mb_skip_run for the remaining 15 MBs
  bw.rbspTrailingBits();
  if (bw.error()) return false;
  appendNal(stream, rbsp.data(), bw.bytesWritten(), 3, kNalSliceNonIdr);

  expect.expectParts = 16;
  for (const auto& p : parts) {
    HandExpect::Pt pt;
    pt.bx = p.bx; pt.by = p.by; pt.pw = p.pw; pt.ph = p.ph;
    pt.mv[0] = p.mv[0]; pt.mv[1] = p.mv[1];
    expect.parts.push_back(pt);
  }
  finalizeExpectedFrame(expect, refY, refU, refV);

  // Add the exact residual reconstruction the decoder will apply to block 0
  // (scan level 7 -> natural raster via kZigZag4x4, dequant QP26, IDCT,
  // add+clip at the block's origin (0,0)).
  int32_t residual[16] = {0};
  residual[kZigZag4x4[0]] = 7;
  dequant4x4(residual, 26, false);
  idct4x4(residual);
  addResidual4x4(expect.expY.data(), /*stride=*/64, residual);
  return true;
}

// Decodes a hand-built two-picture stream and checks every plane against
// the independent expectation plus the saved partition list.
static int checkHandStream(const std::vector<uint8_t>& stream,
                           const HandExpect& e, const char* label) {
  TinyH264Decoder<> dec;
  int frames = 0;
  dec.setCallback(countFramesCb, &frames);
  dec.write(stream.data(), stream.size());
  TASK_CHECK(!dec.hasError());
  TASK_CHECK(frames == 2);
  int mY = countPlaneMismatch(dec.y(), dec.strideY(), e.expY.data(), e.W, e.H);
  int mU = countPlaneMismatch(dec.u(), dec.strideUV(), e.expU.data(),
                              e.W / 2, e.H / 2);
  int mV = countPlaneMismatch(dec.v(), dec.strideUV(), e.expV.data(),
                              e.W / 2, e.H / 2);
  printf("  hand %s: mismatches Y=%d U=%d V=%d partitions=%d\n", label, mY, mU,
         mV, e.expectParts);
  TASK_CHECK(mY == 0);
  TASK_CHECK(mU == 0);
  TASK_CHECK(mV == 0);
  const MacroblockInfo& mb = dec.mbInfoTable().at(0, 0);
  TASK_CHECK(mb.numPartitions == e.expectParts);
  TASK_CHECK((int)e.parts.size() == e.expectParts);
  for (int i = 0; i < e.expectParts; i++) {
    const MbPartitionInfo& saved = mb.partitions[i];
    TASK_CHECK(saved.bx == e.parts[i].bx);
    TASK_CHECK(saved.by == e.parts[i].by);
    TASK_CHECK(saved.pw == e.parts[i].pw);
    TASK_CHECK(saved.ph == e.parts[i].ph);
    TASK_CHECK(saved.mv[0] == e.parts[i].mv[0]);
    TASK_CHECK(saved.mv[1] == e.parts[i].mv[1]);
  }
  return 0;
}

static int case_reference_handbuilt_five() {
  std::vector<uint8_t> idr, refY, refU, refV, stream;
  HandExpect expect;
  TASK_CHECK(buildIdrPrefix64(idr, refY, refU, refV));

  // The IDR prefix alone must decode back to the encoder's deblocked
  // reconstruction (the reference pixels the hand P frames compensate).
  {
    TinyH264Decoder<> d;
    int frames = 0;
    d.setCallback(countFramesCb, &frames);
    d.write(idr.data(), idr.size());
    TASK_CHECK(!d.hasError() && frames == 1);
    TASK_CHECK(countPlaneMismatch(d.y(), d.strideY(), refY.data(), 64, 64) == 0);
    TASK_CHECK(countPlaneMismatch(d.u(), d.strideUV(), refU.data(), 32, 32) == 0);
    TASK_CHECK(countPlaneMismatch(d.v(), d.strideUV(), refV.data(), 32, 32) == 0);
  }

  TASK_CHECK(buildHandFiveStream(idr, refY, refU, refV, stream, expect));
  TASK_CHECK(expect.expectParts == 5);  // one 8x4 region (2 parts) + three 8x8
  return checkHandStream(stream, expect, "five-partition");
}

static int case_reference_handbuilt_sixteen() {
  std::vector<uint8_t> idr, refY, refU, refV, stream;
  HandExpect expect;
  TASK_CHECK(buildIdrPrefix64(idr, refY, refU, refV));
  TASK_CHECK(buildHandSixteenStream(idr, refY, refU, refV, stream, expect));
  TASK_CHECK(expect.expectParts == 16);  // four P_4x4 quadrants
  return checkHandStream(stream, expect, "sixteen-partition");
}

// ============================================================================
// Public-entry end-to-end sequence harness: deterministic synthetic motion
// sequences, encode through TinyH264Encoder with partition search on (or
// toggled), snapshot the encoder's deblocked reconstruction per frame, then
// decode the whole concatenated stream with the same upgraded decoder and
// require plane-by-plane equality plus the expected feature mix.
// ============================================================================

struct FrameSnap {
  std::vector<uint8_t> y, u, v;
};

struct RtStats {
  int frames = 0;
  int mismY = 0, mismU = 0, mismV = 0;
  int partMb = 0, skipMb = 0, intraMb = 0;
  int nnzLumaP = 0, nnzChroma = 0;
  std::vector<int> partPerFrame, skipPerFrame, intraPerFrame;
  const std::vector<FrameSnap>* snaps = nullptr;
};

static void rtCallback(TinyH264Decoder<>& d, void* userData) {
  RtStats* st = static_cast<RtStats*>(userData);
  int idx = st->frames++;
  if (st->snaps && idx < (int)st->snaps->size()) {
    const FrameSnap& s = (*st->snaps)[idx];
    st->mismY += countPlaneMismatch(d.y(), d.strideY(), s.y.data(), d.width(),
                                   d.height());
    st->mismU += countPlaneMismatch(d.u(), d.strideUV(), s.u.data(),
                                   d.width() / 2, d.height() / 2);
    st->mismV += countPlaneMismatch(d.v(), d.strideUV(), s.v.data(),
                                   d.width() / 2, d.height() / 2);
  }
  const MbInfoTable& ti = d.mbInfoTable();
  int mbW = d.width() / 16, mbH = d.height() / 16;
  int pCnt = 0, sCnt = 0, iCnt = 0, nnzC = 0;
  for (int my = 0; my < mbH; my++) {
    for (int mx = 0; mx < mbW; mx++) {
      const MacroblockInfo& mb = ti.at(mx, my);
      bool isPartitionShape = false;
      for (int i = 0; i < mb.numPartitions; i++) {
        uint8_t mt = mb.partitions[i].mbType;
        if (mt == kPL0_L0_16x8 || mt == kPL0_L0_8x16 || mt == kP8x8)
          isPartitionShape = true;
      }
      if (isPartitionShape) { ++pCnt; ++st->partMb; }
      if (mb.type == kMbPSkip) { ++sCnt; ++st->skipMb; }
      if (mb.isIntra()) { ++iCnt; ++st->intraMb; }
      for (int b = 0; b < 16; b++)
        if (mb.nnz[b] && idx >= 1) ++st->nnzLumaP;
      for (int b = 16; b < 24; b++)
        if (mb.nnz[b]) ++nnzC;
    }
  }
  st->nnzChroma += nnzC;
  st->partPerFrame.push_back(pCnt);
  st->skipPerFrame.push_back(sCnt);
  st->intraPerFrame.push_back(iCnt);
}

struct SeqSpec {
  int W = 64, H = 64;
  int frames = 8;
  int qp = 20;
  bool fixedQp = true;
  int targetBps = 400000;
  bool partition = true;
  bool callPartitionSetter = true;
  bool toggle = false;  // frames 1..2 off, 3..5 on, 6..7 off
  int intraFrame = 3;   // -1 disables the flat Intra-fallback MB
  int intraMx = 2, intraMy = 2;
};

struct SeqResult {
  bool ok = true;
  std::string err;
  std::vector<FrameSnap> snaps;
  std::vector<uint8_t> stream;
  std::vector<int> qps;
  RtStats stats;
};

// Quadrant-within-MB motion table: the four 8x8 blocks of every MB get
// distinct direction pairs (magnitude 2 or 4 px, inside the range-6 window);
// MB(0,0) is forced static so its P_Skip path is deterministically taken.
static void motionAt8(int bx8, int by8, int frame, int& mx, int& my) {
  int qx = bx8 & 1, qy = by8 & 1;
  int mbx = bx8 >> 1, mby = by8 >> 1;
  static const int qmx[4] = {2, -2, 2, -2};
  static const int qmy[4] = {2, 2, -2, -2};
  int q = qy * 2 + qx;
  int mag = ((mbx * 3 + mby * 5 + frame) % 3 == 0) ? 4 : 2;
  mx = qmx[q] * (mag / 2);
  my = qmy[q] * (mag / 2);
  if (mbx == 0 && mby == 0) { mx = 0; my = 0; }
}

static void makePattern64(int W, int H, std::vector<uint8_t>& y,
                          std::vector<uint8_t>& u, std::vector<uint8_t>& v) {
  y.assign(W * H, 0);
  u.assign((W / 2) * (H / 2), 128);
  v.assign((W / 2) * (H / 2), 128);
  for (int yy = 0; yy < H; yy++)
    for (int xx = 0; xx < W; xx++) {
      int q = (xx / 16) + (W / 16) * (yy / 16);
      int base = 30 + (q * 37) % 190;
      int fine = ((xx * 5 + yy * 13 + ((xx ^ yy) * 7)) & 47) - 23;
      y[yy * W + xx] = clamp255(base + fine);
    }
  for (int cy = 0; cy < H / 2; cy++)
    for (int cx = 0; cx < W / 2; cx++) {
      u[cy * (W / 2) + cx] = clamp255(128 + ((cx * 11 + cy * 19) & 47) - 23);
      v[cy * (W / 2) + cx] = clamp255(128 + ((cx * 7 + cy * 23) & 47) - 23);
    }
}

// A genuine flat scene-cut frame (same craft as the project's proven
// assets/flat_frame0_ref.yuv: constant Y=126, neutral chroma). Every MB's
// Intra_16x16 prediction matches almost exactly while inter SAD against
// the structured previous picture is huge, so the P-slice Intra fallback
// fires across the whole frame - exercised here through the partition
// driver's "winner total SAD vs Intra trial" comparison.
static void makeFlatCutFrame(int W, int H, std::vector<uint8_t>& y,
                             std::vector<uint8_t>& u,
                             std::vector<uint8_t>& v) {
  y.assign((size_t)W * H, 126);
  u.assign((size_t)(W / 2) * (H / 2), 128);
  v.assign((size_t)(W / 2) * (H / 2), 128);
}

// Builds frame `i` from the previous raw source via the motion field, plus a
// strong rotating checkerboard detail MB (guarantees real P residual) and
// the optional flat Intra-fallback override MB.
static void genSeqFrame(const std::vector<uint8_t>& py,
                        const std::vector<uint8_t>& pu,
                        const std::vector<uint8_t>& pv, const SeqSpec& sp,
                        int frame, std::vector<uint8_t>& y,
                        std::vector<uint8_t>& u, std::vector<uint8_t>& v) {
  int W = sp.W, H = sp.H;
  y.resize(W * H);
  u.resize((W / 2) * (H / 2));
  v.resize((W / 2) * (H / 2));
  for (int yy = 0; yy < H; yy++) {
    for (int xx = 0; xx < W; xx++) {
      int mx, my;
      motionAt8(xx / 8, yy / 8, frame, mx, my);
      int sx = clampIdx(xx + mx, W);
      int sy = clampIdx(yy + my, H);
      y[yy * W + xx] = py[sy * W + sx];
    }
  }
  for (int cy = 0; cy < H / 2; cy++) {
    for (int cx = 0; cx < W / 2; cx++) {
      int lx = cx * 2, ly = cy * 2;
      int mx, my;
      motionAt8(lx / 8, ly / 8, frame, mx, my);
      int sx = clampIdx(cx + mx / 2, W / 2);
      int sy = clampIdx(cy + my / 2, H / 2);
      u[cy * (W / 2) + cx] = pu[sy * (W / 2) + sx];
      v[cy * (W / 2) + cx] = pv[sy * (W / 2) + sx];
    }
  }
  // Rotating high-contrast detail MB (never MB(0,0)): new content that the
  // reference does not contain, so the P residual (luma and chroma) is
  // genuinely non-zero.
  int mbW = W / 16, mbH = H / 16;
  int detailMb = (frame * 3) % (mbW * mbH);
  if (detailMb == 0) detailMb = 1;
  int dmx = detailMb % mbW, dmy = detailMb / mbW;
  for (int yy = dmy * 16; yy < dmy * 16 + 16 && yy < H; yy++)
    for (int xx = dmx * 16; xx < dmx * 16 + 16 && xx < W; xx++)
      y[yy * W + xx] = ((xx + yy + frame) & 1) ? 232 : 22;
  for (int cy = dmy * 8; cy < dmy * 8 + 8 && cy < H / 2; cy++)
    for (int cx = dmx * 8; cx < dmx * 8 + 8 && cx < W / 2; cx++) {
      u[cy * (W / 2) + cx] = ((cx + cy + frame) & 1) ? 205 : 45;
      v[cy * (W / 2) + cx] = ((cx + cy) & 1) ? 215 : 55;
    }
  // Flat unique-color region to force the P-slice Intra fallback.
  if (frame == sp.intraFrame) {
    for (int yy = sp.intraMy * 16; yy < sp.intraMy * 16 + 16; yy++)
      for (int xx = sp.intraMx * 16; xx < sp.intraMx * 16 + 16; xx++)
        y[yy * W + xx] = 250;
    for (int cy = sp.intraMy * 8; cy < sp.intraMy * 8 + 8; cy++)
      for (int cx = sp.intraMx * 8; cx < sp.intraMx * 8 + 8; cx++) {
        u[cy * (W / 2) + cx] = 60;
        v[cy * (W / 2) + cx] = 240;
      }
  }
}

static SeqResult runSequence(const SeqSpec& sp) {
  SeqResult res;
  TinyH264Encoder<> enc;
  enc.setSize(sp.W, sp.H);
  enc.setMotionSearchRange(6);
  if (sp.fixedQp) enc.setQp(sp.qp);
  else enc.setTargetBitrate(sp.targetBps, 30.0);

  std::vector<uint8_t> prevY, prevU, prevV;
  for (int i = 0; i < sp.frames; i++) {
    std::vector<uint8_t> y, u, v;
    if (i == 0) {
      makePattern64(sp.W, sp.H, y, u, v);
    } else if (sp.intraFrame >= 0 && i == sp.intraFrame) {
      makeFlatCutFrame(sp.W, sp.H, y, u, v);
    } else {
      // Build the next source by moving the ENCODER'S OWN previous
      // deblocked reconstruction (the exact bytes the next P frame uses as
      // its reference): the static MB(0,0) then matches the reference
      // bit-for-bit and deterministically takes the P_Skip path, while the
      // motion field still exercises every partition shape.
      const FrameSnap& base = res.snaps[i - 1];
      genSeqFrame(base.y, base.u, base.v, sp, i, y, u, v);
    }

    if (sp.toggle) enc.setPartitionSearch(i >= 3 && i <= 5);
    else if (sp.callPartitionSetter) enc.setPartitionSearch(sp.partition);

    std::vector<uint8_t> out(1 << 18);
    size_t n = enc.encodeFrame(y.data(), u.data(), v.data(), out.data(),
                              out.size());
    if (n == 0) { res.ok = false; res.err = "encode returned 0 at frame " +
                                         std::to_string(i); return res; }
    res.stream.insert(res.stream.end(), out.begin(), out.begin() + n);

    FrameSnap snap;
    snap.y.assign(enc.y(), enc.y() + (size_t)sp.W * sp.H);
    snap.u.assign(enc.u(), enc.u() + (size_t)(sp.W / 2) * (sp.H / 2));
    snap.v.assign(enc.v(), enc.v() + (size_t)(sp.W / 2) * (sp.H / 2));
    res.snaps.push_back(std::move(snap));
    res.qps.push_back(enc.lastQp());
  }

  res.stats.snaps = &res.snaps;
  TinyH264Decoder<> dec;
  dec.setCallback(rtCallback, &res.stats);
  dec.write(res.stream.data(), res.stream.size());
  if (dec.hasError()) { res.ok = false; res.err = "decoder reported error"; }
  return res;
}

static int case_reference_roundtrip_fixed_qp() {
  SeqSpec sp;
  sp.frames = 8; sp.qp = 20; sp.fixedQp = true; sp.partition = true;
  sp.intraFrame = 7;  // last frame is the flat scene-cut Intra-fallback frame
  SeqResult r = runSequence(sp);
  printf("  fixed-qp roundtrip: ok=%d frames=%d mism=(%d,%d,%d) "
         "partMb=%d skipMb=%d intraMb=%d nnzLumaP=%d nnzChroma=%d qps=",
         (int)r.ok, r.stats.frames, r.stats.mismY, r.stats.mismU,
         r.stats.mismV, r.stats.partMb, r.stats.skipMb, r.stats.intraMb,
         r.stats.nnzLumaP, r.stats.nnzChroma);
  for (int q : r.qps) printf("%d ", q);
  printf("\n  per-frame part=");
  for (int p : r.stats.partPerFrame) printf("%d ", p);
  printf(" skip=");
  for (int s : r.stats.skipPerFrame) printf("%d ", s);
  printf(" intra=");
  for (int ii : r.stats.intraPerFrame) printf("%d ", ii);
  printf("\n");
  TASK_CHECK(r.ok);
  TASK_CHECK(r.err.empty());
  TASK_CHECK(r.stats.frames == 8);  // at least three consecutive generations
  TASK_CHECK(r.stats.mismY == 0);    // decoder planes == encoder deblocked recon
  TASK_CHECK(r.stats.mismU == 0);
  TASK_CHECK(r.stats.mismV == 0);
  for (int i = 1; i <= 6; i++) TASK_CHECK(r.stats.partPerFrame[i] > 0);
  for (int i = 1; i <= 6; i++) TASK_CHECK(r.stats.skipPerFrame[i] >= 1);
  // The final flat scene-cut frame takes the P-slice Intra fallback for most
  // of its 16 macroblocks (the partition decision still ran and supplied the
  // winning total SAD the fallback comparison uses).
  TASK_CHECK(r.stats.intraPerFrame[7] >= 8);
  TASK_CHECK(r.stats.nnzLumaP > 0);          // non-zero P residual
  TASK_CHECK(r.stats.nnzChroma > 0);          // chroma residual coded
  return 0;
}

static int case_reference_roundtrip_ratecontrol() {
  SeqSpec sp;
  sp.frames = 8; sp.fixedQp = false; sp.targetBps = 500000;
  sp.partition = true; sp.intraFrame = -1;
  SeqResult r = runSequence(sp);
  printf("  ratecontrol roundtrip: ok=%d frames=%d mism=(%d,%d,%d) "
         "partMb=%d skipMb=%d nnzLumaP=%d qps=",
         (int)r.ok, r.stats.frames, r.stats.mismY, r.stats.mismU,
         r.stats.mismV, r.stats.partMb, r.stats.skipMb, r.stats.nnzLumaP);
  for (int q : r.qps) printf("%d ", q);
  printf("\n");
  TASK_CHECK(r.ok);
  TASK_CHECK(r.stats.frames == 8);
  TASK_CHECK(r.stats.mismY == 0 && r.stats.mismU == 0 && r.stats.mismV == 0);
  for (int q : r.qps) TASK_CHECK(q >= 0 && q <= 51);
  for (int i = 1; i < 8; i++) TASK_CHECK(r.stats.partPerFrame[i] > 0);
  for (int i = 1; i < 8; i++) TASK_CHECK(r.stats.skipPerFrame[i] >= 1);
  TASK_CHECK(r.stats.nnzLumaP > 0);
  return 0;
}

static int case_reference_mode_toggle() {
  SeqSpec sp;
  sp.frames = 7; sp.qp = 20; sp.fixedQp = true;
  sp.toggle = true; sp.intraFrame = -1;
  SeqResult r = runSequence(sp);
  printf("  toggle roundtrip: ok=%d mism=(%d,%d,%d) partPerFrame=", (int)r.ok,
         r.stats.mismY, r.stats.mismU, r.stats.mismV);
  for (int p : r.stats.partPerFrame) printf("%d ", p);
  printf("skipPerFrame=");
  for (int s : r.stats.skipPerFrame) printf("%d ", s);
  printf("\n");
  TASK_CHECK(r.ok);
  TASK_CHECK(r.stats.frames == 7);
  TASK_CHECK(r.stats.mismY == 0 && r.stats.mismU == 0 && r.stats.mismV == 0);
  // Frame 0 is the IDR (no P partitions); frames 1-2 run the OFF path,
  // frames 3-5 the partition path, frame 6 back off - all against the same
  // reference chain (exact plane equality proves no reference reset).
  TASK_CHECK(r.stats.partPerFrame.size() == 7);
  TASK_CHECK(r.stats.partPerFrame[1] == 0);
  TASK_CHECK(r.stats.partPerFrame[2] == 0);
  TASK_CHECK(r.stats.partPerFrame[3] > 0);
  TASK_CHECK(r.stats.partPerFrame[4] > 0);
  TASK_CHECK(r.stats.partPerFrame[5] > 0);
  TASK_CHECK(r.stats.partPerFrame[6] == 0);
  for (int i = 1; i < 7; i++) TASK_CHECK(r.stats.skipPerFrame[i] >= 1);
  return 0;
}

static int case_reference_color_entries() {
  const int W = 64, H = 64;
  // --- RGB888 entry: two frames, second a four-quadrant motion shift ----
  std::vector<uint8_t> rgb0((size_t)W * H * 3), rgb1((size_t)W * H * 3);
  for (int yy = 0; yy < H; yy++)
    for (int xx = 0; xx < W; xx++) {
      int q = (xx / 16) + 4 * (yy / 16);
      uint8_t r = (uint8_t)(40 + (q * 53) % 180 + ((xx * 3) & 15));
      uint8_t g = (uint8_t)(60 + ((q * 91) % 160) + ((yy * 5) & 15));
      uint8_t b = (uint8_t)(80 + ((q * 29) % 150) + (((xx + yy) * 7) & 15));
      size_t i = ((size_t)yy * W + xx) * 3;
      rgb0[i] = r; rgb0[i + 1] = g; rgb0[i + 2] = b;
    }
  for (int yy = 0; yy < H; yy++)
    for (int xx = 0; xx < W; xx++) {
      int mx, my;
      motionAt8(xx / 8, yy / 8, 1, mx, my);
      int sx = clampIdx(xx + mx, W), sy = clampIdx(yy + my, H);
      size_t dst = ((size_t)yy * W + xx) * 3;
      size_t src = ((size_t)sy * W + sx) * 3;
      rgb1[dst] = rgb0[src]; rgb1[dst + 1] = rgb0[src + 1]; rgb1[dst + 2] = rgb0[src + 2];
    }
  {
    TinyH264Encoder<> enc;
    enc.setSize(W, H); enc.setQp(22); enc.setMotionSearchRange(6);
    TASK_CHECK(enc.setPartitionSearch(true) == true);
    std::vector<uint8_t> buf(1 << 18);
    size_t n0 = enc.encodeFrameRgb888(rgb0.data(), buf.data(), buf.size());
    TASK_CHECK(n0 > 0);
    FrameSnap s0;
    s0.y.assign(enc.y(), enc.y() + W * H);
    s0.u.assign(enc.u(), enc.u() + (W / 2) * (H / 2));
    s0.v.assign(enc.v(), enc.v() + (W / 2) * (H / 2));
    size_t n1 = enc.encodeFrameRgb888(rgb1.data(), buf.data() + n0,
                                     buf.size() - n0);
    TASK_CHECK(n1 > 0);
    FrameSnap s1;
    s1.y.assign(enc.y(), enc.y() + W * H);
    s1.u.assign(enc.u(), enc.u() + (W / 2) * (H / 2));
    s1.v.assign(enc.v(), enc.v() + (W / 2) * (H / 2));
    std::vector<FrameSnap> snaps = {std::move(s0), std::move(s1)};
    RtStats st; st.snaps = &snaps;
    TinyH264Decoder<> dec;
    dec.setCallback(rtCallback, &st);
    dec.write(buf.data(), n0 + n1);
    TASK_CHECK(!dec.hasError());
    TASK_CHECK(st.frames == 2);
    TASK_CHECK(st.mismY == 0 && st.mismU == 0 && st.mismV == 0);
    TASK_CHECK(st.partPerFrame.size() == 2 && st.partPerFrame[1] > 0);
    printf("  RGB888 entry OK (partMb frame2=%d)\n", st.partPerFrame[1]);
  }

  // --- YUYV entry: pack planar YUV patterns into YUYV and shift ---------
  std::vector<uint8_t> y0, u0, v0, y1, u1, v1;
  makePattern64(W, H, y0, u0, v0);
  SeqSpec yuyvSpec;
  yuyvSpec.intraFrame = -1;
  genSeqFrame(y0, u0, v0, yuyvSpec, 1, y1, u1, v1);
  std::vector<uint8_t> yuyv0((size_t)W * H * 2), yuyv1((size_t)W * H * 2);
  auto packYuyv = [&](const std::vector<uint8_t>& y,
                     const std::vector<uint8_t>& u,
                     const std::vector<uint8_t>& v,
                     std::vector<uint8_t>& out) {
    for (int yy = 0; yy < H; yy++)
      for (int cx = 0; cx < W / 2; cx++) {
        int x0 = cx * 2;
        size_t p = (size_t)yy * W * 2 + (size_t)x0 * 2;
        out[p + 0] = y[yy * W + x0];
        out[p + 1] = u[yy * (W / 2) + cx];
        out[p + 2] = y[yy * W + x0 + 1];
        out[p + 3] = v[yy * (W / 2) + cx];
      }
  };
  packYuyv(y0, u0, v0, yuyv0);
  packYuyv(y1, u1, v1, yuyv1);
  {
    TinyH264Encoder<> enc;
    enc.setSize(W, H); enc.setQp(22); enc.setMotionSearchRange(6);
    TASK_CHECK(enc.setPartitionSearch(true) == true);
    std::vector<uint8_t> buf(1 << 18);
    size_t n0 = enc.encodeFrameYuv422(yuyv0.data(), buf.data(), buf.size());
    TASK_CHECK(n0 > 0);
    FrameSnap s0;
    s0.y.assign(enc.y(), enc.y() + W * H);
    s0.u.assign(enc.u(), enc.u() + (W / 2) * (H / 2));
    s0.v.assign(enc.v(), enc.v() + (W / 2) * (H / 2));
    size_t n1 = enc.encodeFrameYuv422(yuyv1.data(), buf.data() + n0,
                                     buf.size() - n0);
    TASK_CHECK(n1 > 0);
    FrameSnap s1;
    s1.y.assign(enc.y(), enc.y() + W * H);
    s1.u.assign(enc.u(), enc.u() + (W / 2) * (H / 2));
    s1.v.assign(enc.v(), enc.v() + (W / 2) * (H / 2));
    std::vector<FrameSnap> snaps = {std::move(s0), std::move(s1)};
    RtStats st; st.snaps = &snaps;
    TinyH264Decoder<> dec;
    dec.setCallback(rtCallback, &st);
    dec.write(buf.data(), n0 + n1);
    TASK_CHECK(!dec.hasError());
    TASK_CHECK(st.frames == 2);
    TASK_CHECK(st.mismY == 0 && st.mismU == 0 && st.mismV == 0);
    TASK_CHECK(st.partPerFrame.size() == 2 && st.partPerFrame[1] > 0);
    printf("  YUYV entry OK (partMb frame2=%d)\n", st.partPerFrame[1]);
  }
  return 0;
}

static int case_reference_off_byte_compare_modes() {
  // Default encoder (setPartitionSearch never called) vs an encoder with
  // setPartitionSearch(false) explicitly: byte-identical under fixed QP and
  // under rate control (the off path is the unchanged original pipeline).
  {
    SeqSpec def;
    def.frames = 5; def.fixedQp = true; def.qp = 22;
    def.partition = false; def.callPartitionSetter = false;
    SeqResult a = runSequence(def);
    SeqSpec ex = def;
    ex.callPartitionSetter = true;
    SeqResult b = runSequence(ex);
    TASK_CHECK(a.ok && b.ok);
    TASK_CHECK(a.stream.size() == b.stream.size() && a.stream.size() > 0);
    TASK_CHECK(memcmp(a.stream.data(), b.stream.data(), a.stream.size()) == 0);
    TASK_CHECK(a.qps == b.qps);
    printf("  off byte-compare fixed-QP: %zu bytes identical\n",
           a.stream.size());
  }
  {
    SeqSpec def;
    def.frames = 6; def.fixedQp = false; def.targetBps = 400000;
    def.partition = false; def.callPartitionSetter = false;
    SeqResult a = runSequence(def);
    SeqSpec ex = def;
    ex.callPartitionSetter = true;
    SeqResult b = runSequence(ex);
    TASK_CHECK(a.ok && b.ok);
    TASK_CHECK(a.stream.size() == b.stream.size());
    TASK_CHECK(memcmp(a.stream.data(), b.stream.data(), a.stream.size()) == 0);
    TASK_CHECK(a.qps == b.qps);
    printf("  off byte-compare rate-control: %zu bytes identical, qps=",
           a.stream.size());
    for (int q : a.qps) printf("%d ", q);
    printf("\n");
  }
  return 0;
}

// ============================================================================
// task_support/driver.c registration (no main() in this file).
// ============================================================================

const struct task_case task_cases[] = {
    {"search", "setter_contract", case_search_setter_contract},
    {"search", "16x16_negative_edge", case_search_16x16_negative_edge},
    {"search", "16x8_top_bottom_dependency",
     case_search_16x8_top_bottom_dependency},
    {"search", "8x16_left_right_dependency",
     case_search_8x16_left_right_dependency},
    {"search", "p8x8_four_quadrants", case_search_p8x8_four_quadrants},
    {"search", "subshape_greedy_restore", case_search_subshape_greedy_restore},
    {"search", "cost_formula_and_windows", case_search_cost_formula_and_windows},

    {"syntax", "exp_golomb_lengths", case_syntax_exp_golomb_lengths},
    {"syntax", "wire_codes_and_decoder_list",
     case_syntax_wire_codes_and_decoder_list},
    {"syntax", "off_path_byte_identical_fixed_qp",
     case_syntax_off_path_byte_identical_fixed_qp},

    {"reference", "handbuilt_five_partition", case_reference_handbuilt_five},
    {"reference", "handbuilt_sixteen_partition",
     case_reference_handbuilt_sixteen},
    {"reference", "roundtrip_fixed_qp", case_reference_roundtrip_fixed_qp},
    {"reference", "roundtrip_ratecontrol", case_reference_roundtrip_ratecontrol},
    {"reference", "mode_toggle", case_reference_mode_toggle},
    {"reference", "color_rgb_yuyv_entries", case_reference_color_entries},
    {"reference", "off_byte_compare_qp_modes",
     case_reference_off_byte_compare_modes},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);

