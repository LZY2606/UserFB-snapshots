/*
 * Task regression: per-slice L0 short-term reference list reordering
 * (ref_pic_list_modification(), H.264 clause 7.3.3.1 / 8.2.4.3.1,
 * modification_of_pic_nums_idc 0 and 1 only).
 *
 * Unlike the asset-based suites under test/native (which decode
 * ffmpeg/x264-generated streams), this file generates its own tiny
 * Baseline/CAVLC Annex-B streams in-memory with a minimal bit writer:
 * a handful of 16x16 (or 32x16) pictures whose short-term references are
 * solid color blocks written as I_PCM, so the pixel a P_Skip /
 * P_16x16 macroblock produces identifies EXACTLY which stored reference
 * picture the slice's (possibly reordered) RefPicList0[refIdx] resolved
 * to. The cases cover:
 *   - idc 0/1 picNumPred advancement against the active SPS MaxFrameNum,
 *     including frame_num wrap (16 -> 0) before and after the wrap;
 *   - the spec move-to-position + identity duplicate-removal process;
 *   - one picture split into two slices whose lists reorder to different
 *     color references while both slices code ref_idx 0;
 *   - P_Skip (implicit ref_idx 0) and explicit ref_idx_l0 both reading
 *     the new per-slice list;
 *   - a missing named reference being a hard decode error (never
 *     substituted by a same-index slot);
 *   - the deblocker comparing the true referenced Frame identity across
 *     a slice boundary (two ref_idx=0 blocks that name different
 *     pictures -> bS 1 -> observable cross-slice filtering), including
 *     the no-filter / slice-boundary-disabled differences;
 *   - the default (unmodified) list keeping the existing most-recent-first
 *     behavior, and idc 2 (long-term), adaptive MMCO marking and B
 *     slices still being reported kUnsupported;
 *   - the in-repo assets/multiref.264 multi-reference vector still
 *     decoding pixel-exact against assets/multiref_ref.yuv.
 *
 * Registered with task_support/check.h's task_cases/task_case_count and
 * driven by task_support/driver.c via `bash task_support/run.sh target`
 * (the driver supplies main(); this file intentionally has none). The
 * runner executes the binary with test/native as its working directory,
 * so the assets/ relative paths below resolve.
 */
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "task_support/check.h"
#include "StdAllocator.h"
#include "decoder/h264_decoder.h"

using namespace tinyh264;

namespace {

/* ------------------------------------------------------------------ */
/* Minimal MSB-first RBSP bit writer (enough for SPS/PPS/slice headers */
/* and the I_PCM / P_Skip / P_16x16 bodies this test emits).          */
/* ------------------------------------------------------------------ */
struct BitWriter {
  std::vector<uint8_t> out;
  uint8_t cur = 0;
  int bits = 0;  // bits already placed in cur (0..8)

  void putBit(int b) {
    cur = (uint8_t)((cur << 1) | (b & 1));
    if (++bits == 8) {
      out.push_back(cur);
      cur = 0;
      bits = 0;
    }
  }
  void putU(uint32_t v, int n) {
    for (int i = n - 1; i >= 0; --i) putBit((v >> i) & 1u);
  }
  void putFlag(bool f) { putBit(f ? 1 : 0); }
  void putUE(uint32_t v) {
    uint32_t code = v + 1;  // ue(v): codeNum v -> (v+1) with Exp-Golomb
    int len = 0;
    for (uint32_t t = code; t != 0; t >>= 1) ++len;
    putU(0, len - 1);
    putU(code, len);
  }
  void putSE(int32_t v) {
    uint32_t k = v > 0 ? (uint32_t)(2 * v - 1) : (uint32_t)(-2 * v);
    putUE(k);
  }
  void alignToByte() { while (bits != 0) putBit(0); }
  void putTrailingBits() { putBit(1); alignToByte(); }  // rbsp_trailing_bits
  void putRawBytes(const uint8_t* p, size_t n) {
    alignToByte();  // I_PCM starts only after byte alignment
    out.insert(out.end(), p, p + n);
  }
};

/*
 * Emulation-prevention encoding (clause 7.4.1): insert 0x03 after two
 * consecutive 0x00 bytes when the next byte is <= 0x03. Inverse of
 * NalReader::stripEmulationPrevention().
 */
std::vector<uint8_t> addEmulationPrevention(const std::vector<uint8_t>& rbsp) {
  std::vector<uint8_t> ep;
  int zeroRun = 0;
  for (uint8_t b : rbsp) {
    if (zeroRun >= 2 && b <= 3) {
      ep.push_back(0x03);
      zeroRun = 0;
    }
    ep.push_back(b);
    zeroRun = (b == 0) ? zeroRun + 1 : 0;
  }
  return ep;
}

/* Appends one Annex-B NAL unit: 4-byte start code + header + EP payload. */
void appendNal(std::vector<uint8_t>& stream, uint8_t refIdc, uint8_t type,
                const std::vector<uint8_t>& rbsp) {
  static const uint8_t kStartCode[4] = {0, 0, 0, 1};
  stream.insert(stream.end(), kStartCode, kStartCode + 4);
  stream.push_back((uint8_t)(((refIdc & 0x3) << 5) | (type & 0x1f)));
  std::vector<uint8_t> payload = addEmulationPrevention(rbsp);
  stream.insert(stream.end(), payload.begin(), payload.end());
}

/* ------------------------------------------------------------------ */
/* Stream component builders                                          */
/* ------------------------------------------------------------------ */

std::vector<uint8_t> buildSps(int mbW, int mbH, uint32_t log2FnMinus4 = 0,
                              uint32_t maxNumRefFrames = 3) {
  BitWriter w;
  w.putU(66, 8);  // profile_idc = Baseline (no High-profile extensions)
  w.putU(0, 8);   // constraint flags + reserved bits
  w.putU(30, 8);  // level_idc
  w.putUE(0);     // sps_seq_parameter_set_id
  w.putUE(log2FnMinus4);  // log2_max_frame_num_minus4 -> MaxFrameNum = 2^(+4)
  w.putUE(0);     // pic_order_cnt_type = 0
  w.putUE(0);     // log2_max_pic_order_cnt_lsb_minus4
  w.putUE(maxNumRefFrames);  // max_num_ref_frames
  w.putFlag(true);           // gaps_in_frame_num_value_allowed_flag
  w.putUE((uint32_t)(mbW - 1));   // pic_width_in_mbs_minus1
  w.putUE((uint32_t)(mbH - 1));   // pic_height_in_map_units_minus1
  w.putFlag(true);           // frame_mbs_only_flag (progressive 4:2:0)
  w.putFlag(true);           // direct_8x8_inference_flag
  w.putFlag(false);          // frame_cropping_flag
  w.putFlag(false);          // vui_parameters_present_flag
  w.putTrailingBits();
  return w.out;
}

std::vector<uint8_t> buildPps(uint32_t defaultL0ActiveMinus1 = 2,
                              bool deblockControlPresent = true) {
  BitWriter w;
  w.putUE(0);  // pic_parameter_set_id
  w.putUE(0);  // seq_parameter_set_id
  w.putFlag(false);  // entropy_coding_mode_flag = CAVLC
  w.putFlag(false);  // bottom_field_pic_order_in_frame_present_flag
  w.putUE(0);        // num_slice_groups_minus1 (no FMO)
  w.putUE(defaultL0ActiveMinus1);  // num_ref_idx_l0_default_active_minus1
  w.putUE(0);        // num_ref_idx_l1_default_active_minus1
  w.putFlag(false);  // weighted_pred_flag
  w.putU(0, 2);      // weighted_bipred_idc
  w.putSE(0);        // pic_init_qp_minus26 -> initial QP 26
  w.putSE(0);        // pic_init_qs_minus26
  w.putSE(0);        // chroma_qp_index_offset
  w.putFlag(deblockControlPresent);  // deblocking_filter_control_present_flag
  w.putFlag(false);  // constrained_intra_pred_flag
  w.putFlag(false);  // redundant_pic_cnt_present_flag
  w.putTrailingBits();
  return w.out;
}

struct ColorBlock {
  uint8_t y = 128;
  uint8_t u = 128;
  uint8_t v = 128;
};

/*
 * Builds one picture made entirely of I_PCM macroblocks with per-MB solid
 * colors (clause 7.3.5 I_PCM: mb_type 25, byte alignment, then raw
 * 16x16 Y + 8x8 Cb + 8x8 Cr samples). `idr` selects NAL type 5 + IDR
 * dec_ref_pic_marking; otherwise it is a non-IDR I slice (NAL type 1)
 * with the default sliding-window marking flag = 0 - still a legitimate
 * short-term reference picture when refIdc != 0. I_PCM MBs decode with
 * qpY forced to 0 in this decoder, so the deblocker's alpha table is 0
 * and these color references stay pixel-exact even with filtering on.
 */
std::vector<uint8_t> buildColorPictureRbsp(uint32_t frameNum, int mbW, int mbH,
                                           const std::vector<ColorBlock>& colors,
                                           bool idr, uint32_t log2FnMinus4,
                                           uint32_t deblockIdc) {
  BitWriter w;
  w.putUE(0);  // first_mb_in_slice
  w.putUE(2);  // slice_type = I (raw 2; %5 == kSliceI)
  w.putUE(0);  // pic_parameter_set_id
  uint32_t fnBits = log2FnMinus4 + 4;
  w.putU(frameNum, (int)fnBits);
  if (idr) w.putUE(0);  // idr_pic_id
  w.putU(0, (int)fnBits);  // pic_order_cnt_lsb (poc type 0, same bit width)
  // pps.redundant_pic_cnt_present_flag == 0 -> no redundant_pic_cnt
  // I slices have no num_ref_idx / ref_pic_list_modification syntax.
  if (idr) {
    w.putFlag(false);  // no_output_of_prior_pics_flag
    w.putFlag(false);  // long_term_reference_flag
  } else {
    w.putFlag(false);  // adaptive_ref_pic_marking_mode_flag = 0 (sliding window)
  }
  w.putSE(0);  // slice_qp_delta
  w.putUE(deblockIdc);  // disable_deblocking_filter_idc
  if (deblockIdc != 1) {
    w.putSE(0);  // slice_alpha_c0_offset_div2
    w.putSE(0);  // slice_beta_offset_div2
  }

  for (int my = 0; my < mbH; ++my) {
    for (int mx = 0; mx < mbW; ++mx) {
      const ColorBlock& c = colors[(size_t)my * mbW + mx];
      w.putUE(25);  // mb_type = I_PCM
      w.alignToByte();
      uint8_t plane[256];
      memset(plane, c.y, sizeof(plane));
      w.putRawBytes(plane, 256);
      uint8_t chroma[64];
      memset(chroma, c.u, sizeof(chroma));
      w.putRawBytes(chroma, 64);
      memset(chroma, c.v, sizeof(chroma));
      w.putRawBytes(chroma, 64);
    }
  }
  w.putTrailingBits();
  return w.out;
}

void appendColorPicture(std::vector<uint8_t>& stream, uint32_t frameNum,
                        int mbW, int mbH, const ColorBlock& color, bool idr,
                        uint8_t refIdc, uint32_t log2FnMinus4 = 0,
                        uint32_t deblockIdc = 1) {
  std::vector<ColorBlock> colors((size_t)mbW * mbH, color);
  std::vector<uint8_t> rbsp = buildColorPictureRbsp(
      frameNum, mbW, mbH, colors, idr, log2FnMinus4, deblockIdc);
  appendNal(stream, refIdc, idr ? (uint8_t)kNalSliceIdr : (uint8_t)kNalSliceNonIdr,
            rbsp);
}

/* One ref_pic_list_modification operation. idc 0/1: value is
 * abs_diff_pic_num_minus1; idc 2: value is long_term_pic_num. */
struct ModOp {
  uint32_t idc;
  uint32_t value;
};

struct PSliceSpec {
  uint32_t firstMb = 0;
  uint32_t frameNum = 0;
  uint32_t log2FnMinus4 = 0;
  uint32_t sliceTypeRaw = 0;  // 0=P, 1=B (for the unsupported-B case)
  bool overrideActive = false;
  uint32_t activeMinus1 = 2;
  bool modFlag = false;
  std::vector<ModOp> mods;
  uint8_t refIdc = 0;
  bool adaptiveMarking = false;  // emit adaptive MMCO flag + op 0 terminator
  uint32_t deblockIdc = 1;
};

/* Writes everything up to (but not including) slice_data(). The field
 * order mirrors parseSliceHeader() exactly. */
void writePSliceHeader(BitWriter& w, const PSliceSpec& s) {
  w.putUE(s.firstMb);
  w.putUE(s.sliceTypeRaw);
  w.putUE(0);  // pic_parameter_set_id
  uint32_t fnBits = s.log2FnMinus4 + 4;
  w.putU(s.frameNum, (int)fnBits);
  // Non-IDR slices only in this test (IDR uses the I_PCM builder).
  w.putU(0, (int)fnBits);  // pic_order_cnt_lsb
  // redundant_pic_cnt_present_flag == 0.

  uint32_t baseType = s.sliceTypeRaw % 5;
  if (baseType != kSliceI && baseType != kSliceSI) {
    w.putFlag(s.overrideActive);
    if (s.overrideActive) w.putUE(s.activeMinus1);

    w.putFlag(s.modFlag);  // ref_pic_list_modification_flag_l0
    if (s.modFlag) {
      for (const ModOp& op : s.mods) {
        w.putUE(op.idc);
        w.putUE(op.value);  // one ue payload for idc 0/1/2 in these streams
      }
      w.putUE(3);  // modification_of_pic_nums_idc = 3 (end)
    }
  }
  // pps.weighted_pred_flag == false -> no pred_weight_table.

  if (s.refIdc != 0) {
    // non-IDR dec_ref_pic_marking()
    w.putFlag(s.adaptiveMarking);  // adaptive_ref_pic_marking_mode_flag
    if (s.adaptiveMarking) w.putUE(0);  // MMCO op 0 = end of loop
  }

  w.putSE(0);  // slice_qp_delta (QP = 26 with the PPS defaults)
  w.putUE(s.deblockIdc);  // disable_deblocking_filter_idc
  if (s.deblockIdc != 1) {
    w.putSE(0);  // slice_alpha_c0_offset_div2
    w.putSE(0);  // slice_beta_offset_div2
  }
}

/* P slice whose slice_data is a single mb_skip_run covering `skipRun`
 * skipped macroblocks (all P_Skip -> implicit RefPicList0[0], zero MV
 * derivation at the picture/slice edges of these tiny frames). */
std::vector<uint8_t> buildSkipOnlyPSlice(const PSliceSpec& s,
                                         uint32_t skipRun) {
  BitWriter w;
  writePSliceHeader(w, s);
  w.putUE(skipRun);
  w.putTrailingBits();
  return w.out;
}

void appendPSlice(std::vector<uint8_t>& stream, const PSliceSpec& s,
                  const std::vector<uint8_t>& rbsp) {
  appendNal(stream, s.refIdc, kNalSliceNonIdr, rbsp);
}

/* Standard 16x16 prefix: SPS/PPS + IDR(fn0, y0) + two non-IDR I reference
 * pictures (fn1, y1 / fn2, y2), all nal_ref_idc=3. With the decoder's
 * sliding-window cap of 3 the DPB is [fn2=y2 (slot0, newest),
 * fn1=y1 (slot1), fn0=y0 (slot2)]. */
std::vector<uint8_t> buildTrioPrefix16(uint8_t y0, uint8_t y1, uint8_t y2,
                                       uint32_t defaultL0Minus1 = 2) {
  std::vector<uint8_t> s;
  appendNal(s, 3, kNalSps, buildSps(1, 1, 0, 3));
  appendNal(s, 3, kNalPps, buildPps(defaultL0Minus1, true));
  appendColorPicture(s, 0, 1, 1, ColorBlock{y0, 128, 128}, true, 3);
  appendColorPicture(s, 1, 1, 1, ColorBlock{y1, 128, 128}, false, 3);
  appendColorPicture(s, 2, 1, 1, ColorBlock{y2, 128, 128}, false, 3);
  return s;
}

/* 32x16 (two side-by-side MBs) version of the trio prefix; every
 * reference frame is a uniform color so per-MB MC origin does not matter. */
std::vector<uint8_t> buildTrioPrefix32x16(uint8_t y0, uint8_t y1, uint8_t y2,
                                         uint32_t defaultL0Minus1 = 2) {
  std::vector<uint8_t> s;
  appendNal(s, 3, kNalSps, buildSps(2, 1, 0, 3));
  appendNal(s, 3, kNalPps, buildPps(defaultL0Minus1, true));
  appendColorPicture(s, 0, 2, 1, ColorBlock{y0, 128, 128}, true, 3);
  appendColorPicture(s, 1, 2, 1, ColorBlock{y1, 128, 128}, false, 3);
  appendColorPicture(s, 2, 2, 1, ColorBlock{y2, 128, 128}, false, 3);
  return s;
}

/* Colors for the frame_num wrap stream (MaxFrameNum=16): spread Y values
 * per frame number so the three frames surviving the 3-slot sliding
 * window just before/after the wrap (fn 11..15 and fn 0) are unambiguous. */
uint8_t wrapColorForFn(uint32_t fn) {
  static const uint8_t kColors[16] = {
      16,  32,  48,  64,  80,  96,  112, 128,
      144, 160, 176, 192, 208, 216, 224, 232};
  return kColors[fn & 15u];
}

/* SPS/PPS + IDR fn0 + non-IDR I reference pictures fn1..upToFn. */
std::vector<uint8_t> buildWrapPrefix(uint32_t upToFn) {
  std::vector<uint8_t> s;
  appendNal(s, 3, kNalSps, buildSps(1, 1, 0, 3));
  appendNal(s, 3, kNalPps, buildPps(2, true));
  appendColorPicture(s, 0, 1, 1,
                     ColorBlock{wrapColorForFn(0), 128, 128}, true, 3);
  for (uint32_t fn = 1; fn <= upToFn; ++fn) {
    appendColorPicture(s, fn, 1, 1,
                       ColorBlock{wrapColorForFn(fn), 128, 128}, false, 3);
  }
  return s;
}

/* ------------------------------------------------------------------ */
/* Decoder driver + pixel helpers                                     */
/* ------------------------------------------------------------------ */

struct TestRun {
  AllocatorMemoryResource<StdAllocator<uint8_t>> mr;
  SoftwareDecoder dec;
  int okCount = 0;
  DecodeStatus terminal = DecodeStatus::kNeedMoreData;

  explicit TestRun(const std::vector<uint8_t>& stream) : dec(mr) {
    H264LOG.begin(LogLevel::kError);  // surface any decoder error reason
    dec.setInput(stream.data(), stream.size());
  }

  /* Drives next() until a terminal status (error/unsupported) or the
   * input is exhausted. Returns the terminal status. */
  DecodeStatus pump(int maxCalls = 4096) {
    for (int i = 0; i < maxCalls; ++i) {
      DecodeStatus st = dec.next();
      if (st == DecodeStatus::kOk) ++okCount;
      if (st == DecodeStatus::kError ||
          st == DecodeStatus::kUnsupported ||
          st == DecodeStatus::kAllocationError) {
        terminal = st;
        return st;
      }
      if (dec.inputExhausted()) {
        terminal = st;
        return st;
      }
    }
    terminal = DecodeStatus::kError;
    return terminal;
  }
};

int countMbY(const Frame& f, int mbX, int mbY, uint8_t expected) {
  int bad = 0;
  int x0 = mbX * 16, y0 = mbY * 16;
  for (int y = 0; y < 16; ++y) {
    const uint8_t* row = f.yRow(y0 + y);
    for (int x = 0; x < 16; ++x) {
      if (row[x0 + x] != expected) ++bad;
    }
  }
  return bad;
}

int countRectY(const Frame& f, int x0, int y0, int w, int h,
               uint8_t expected) {
  int bad = 0;
  for (int y = 0; y < h; ++y) {
    const uint8_t* row = f.yRow(y0 + y);
    for (int x = 0; x < w; ++x) {
      if (row[x0 + x] != expected) ++bad;
    }
  }
  return bad;
}

uint8_t pixelY(const Frame& f, int x, int y) { return f.yRow(y)[x]; }

std::vector<uint8_t> readFile(const char* path) {
  FILE* fp = std::fopen(path, "rb");
  if (!fp) {
    std::printf("readFile: cannot open %s\n", path);
    return {};
  }
  std::fseek(fp, 0, SEEK_END);
  long sz = std::ftell(fp);
  std::fseek(fp, 0, SEEK_SET);
  std::vector<uint8_t> buf((size_t)sz);
  size_t n = std::fread(buf.data(), 1, buf.size(), fp);
  buf.resize(n);
  std::fclose(fp);
  return buf;
}

/* Pixel-exact comparison of one QCIF (176x144, 38016-byte I420) frame
 * against the packed reference YUV used by test_decode_multiref. */
int compareQcifFrame(const Frame& f, const uint8_t* ref) {
  const uint8_t* refY = ref;
  const uint8_t* refU = refY + 176 * 144;
  const uint8_t* refV = refU + 88 * 72;
  int mismatch = 0;
  for (int y = 0; y < 144; ++y)
    for (int x = 0; x < 176; ++x)
      if (f.y()[y * f.strideY + x] != refY[y * 176 + x]) ++mismatch;
  for (int y = 0; y < 72; ++y)
    for (int x = 0; x < 88; ++x) {
      if (f.u()[y * f.strideC + x] != refU[y * 88 + x]) ++mismatch;
      if (f.v()[y * f.strideC + x] != refV[y * 88 + x]) ++mismatch;
    }
  return mismatch;
}

/* Builds the 32x16 two-slice cross-slice-filter picture stream. The two
 * slices reorder to two close-but-distinct solid color refs (yA/yB,
 * difference 10 so the QP-26 deblock threshold actually engages) and
 * each P-skips ref_idx 0. `deblockIdc` is written into BOTH slice
 * headers (0 = filter normally, 1 = disable entirely, 2 = disable only at
 * slice boundaries). */
std::vector<uint8_t> buildCrossSliceFilterStream(uint32_t deblockIdc) {
  const uint8_t y0 = 200;  // IDR fn0 (default list slot 2 after prefix)
  const uint8_t yA = 100;  // fn1 -> slice 0's reordered list[0]
  const uint8_t yB = 110;  // fn2 -> slice 1's reordered list[0]
  std::vector<uint8_t> s = buildTrioPrefix32x16(y0, yA, yB, 2);

  PSliceSpec slice0;
  slice0.firstMb = 0;
  slice0.frameNum = 3;
  slice0.modFlag = true;
  slice0.mods = {{0, 1}};  // pred 3 - (1+1) = 1 -> fn1 (yA)
  slice0.deblockIdc = deblockIdc;
  slice0.refIdc = 0;
  appendPSlice(s, slice0, buildSkipOnlyPSlice(slice0, 1));

  PSliceSpec slice1;
  slice1.firstMb = 1;
  slice1.frameNum = 3;  // same picture -> same frame_num
  slice1.modFlag = true;
  slice1.mods = {{0, 0}};  // pred 3 - (0+1) = 2 -> fn2 (yB)
  slice1.deblockIdc = deblockIdc;
  slice1.refIdc = 0;
  appendPSlice(s, slice1, buildSkipOnlyPSlice(slice1, 1));
  return s;
}

}  // namespace

/* ================================================================== */
/* ordering group                                                      */
/* ================================================================== */

/* idc=0 with abs_diff=2 walks picNumPred 3 -> 0 and moves the OLDEST
 * stored short reference (IDR fn0, color 16, default list index 2) to
 * list position 0; P_Skip must copy that color, not the newest (200). */
static int case_ordering_idc0_oldest_to_front() {
  std::vector<uint8_t> s = buildTrioPrefix16(16, 72, 200, 2);
  PSliceSpec t;
  t.frameNum = 3;
  t.modFlag = true;
  t.mods = {{0, 2}};  // 3 - (2+1) = 0 -> fn0 color 16
  t.deblockIdc = 1;
  appendPSlice(s, t, buildSkipOnlyPSlice(t, 1));

  TestRun run(s);
  DecodeStatus st = run.pump();
  TASK_CHECK(st == DecodeStatus::kNeedMoreData);  // drained after final kOk
  TASK_CHECK(run.okCount == 4);                   // IDR + 2 refs + target
  const Frame& f = run.dec.frame();
  TASK_CHECK(countMbY(f, 0, 0, 16) == 0);
  std::printf("ordering idc0 oldest: target Y all 16 (got %d at (0,0))\n",
              (int)pixelY(f, 0, 0));
  return 0;
}

/* idc=0 with abs_diff=1 walks 3 -> 1 and moves the MIDDLE reference
 * (fn1, color 72, default index 1) to the front. */
static int case_ordering_idc0_middle_to_front() {
  std::vector<uint8_t> s = buildTrioPrefix16(16, 72, 200, 2);
  PSliceSpec t;
  t.frameNum = 3;
  t.modFlag = true;
  t.mods = {{0, 1}};  // 3 - (1+1) = 1 -> fn1 color 72
  t.deblockIdc = 1;
  appendPSlice(s, t, buildSkipOnlyPSlice(t, 1));

  TestRun run(s);
  DecodeStatus st = run.pump();
  TASK_CHECK(st == DecodeStatus::kNeedMoreData);
  TASK_CHECK(run.okCount == 4);
  const Frame& f = run.dec.frame();
  TASK_CHECK(countMbY(f, 0, 0, 72) == 0);
  TASK_CHECK(pixelY(f, 8, 8) == 72);
  return 0;
}

/* frame_num wrap with MaxFrameNum=16, exercised before the wrap (current
 * fn=14 naming fn12), across the wrap (current fn=0, idc0 naming fn13 via
 * 0-3 mod 16 = 13), and after it (current fn=1, idc1 adding 13 -> fn14). */
static int case_ordering_frame_num_wrap() {
  // (a) before wrap: prefix holds fn0..fn13 (DPB tail fn11/12/13);
  //     target fn=14, idc0 val=1 -> pred 14-2 = 12 -> color 208.
  {
    std::vector<uint8_t> s = buildWrapPrefix(13);
    PSliceSpec t;
    t.frameNum = 14;
    t.modFlag = true;
    t.mods = {{0, 1}};
    t.deblockIdc = 1;
    appendPSlice(s, t, buildSkipOnlyPSlice(t, 1));
    TestRun run(s);
    TASK_CHECK(run.pump() == DecodeStatus::kNeedMoreData);
    TASK_CHECK(countMbY(run.dec.frame(), 0, 0, wrapColorForFn(12)) == 0);
    std::printf("wrap pre: fn14 reorder -> fn12 color %u OK\n",
                (unsigned)wrapColorForFn(12));
  }
  // (b) across wrap: prefix through fn15 (DPB [fn15=232, fn14=224,
  //     fn13=216]); target fn=0, idc0 val=2 -> 0-3 mod16 = 13 -> 216.
  {
    std::vector<uint8_t> s = buildWrapPrefix(15);
    PSliceSpec t;
    t.frameNum = 0;
    t.log2FnMinus4 = 0;
    t.modFlag = true;
    t.mods = {{0, 2}};
    t.deblockIdc = 1;
    appendPSlice(s, t, buildSkipOnlyPSlice(t, 1));
    TestRun run(s);
    TASK_CHECK(run.pump() == DecodeStatus::kNeedMoreData);
    TASK_CHECK(countMbY(run.dec.frame(), 0, 0, wrapColorForFn(13)) == 0);
    std::printf("wrap across: fn0 idc0 -> PicNum13 color %u OK\n",
                (unsigned)wrapColorForFn(13));
  }
  // (c) after wrap: same DPB; target fn=1, idc1 val=12 -> 1+(12+1)=14
  //     -> fn14 color 224 (exercises the idc=1 addition modulo MaxFrameNum).
  {
    std::vector<uint8_t> s = buildWrapPrefix(15);
    PSliceSpec t;
    t.frameNum = 1;
    t.modFlag = true;
    t.mods = {{1, 12}};
    t.deblockIdc = 1;
    appendPSlice(s, t, buildSkipOnlyPSlice(t, 1));
    TestRun run(s);
    TASK_CHECK(run.pump() == DecodeStatus::kNeedMoreData);
    TASK_CHECK(countMbY(run.dec.frame(), 0, 0, wrapColorForFn(14)) == 0);
    std::printf("wrap post: fn1 idc1 -> PicNum14 color %u OK\n",
                (unsigned)wrapColorForFn(14));
  }
  return 0;
}

/* One 32x16 picture split into two slices (one MB each); each slice's
 * reorder puts a DIFFERENT color reference at list[0], and both P_Skip
 * macroblocks use implicit ref_idx 0. With deblock disabled per MB the
 * decoded frame must be exactly [y1 | y2] - proving the lists are
 * per-slice and resolved by image identity, not shared index state. */
static int case_ordering_two_slices_different_lists() {
  std::vector<uint8_t> s = buildTrioPrefix32x16(30, 110, 200, 2);

  PSliceSpec s0;
  s0.firstMb = 0;
  s0.frameNum = 3;
  s0.modFlag = true;
  s0.mods = {{0, 1}};  // -> fn1 color 110
  s0.deblockIdc = 1;
  appendPSlice(s, s0, buildSkipOnlyPSlice(s0, 1));

  PSliceSpec s1;
  s1.firstMb = 1;
  s1.frameNum = 3;
  s1.modFlag = true;
  s1.mods = {{0, 0}};  // -> fn2 color 200
  s1.deblockIdc = 1;
  appendPSlice(s, s1, buildSkipOnlyPSlice(s1, 1));

  TestRun run(s);
  DecodeStatus st = run.pump();
  TASK_CHECK(st == DecodeStatus::kNeedMoreData);
  // IDR + 2 reference pictures return kOk; slice 0 returns kNeedMoreData
  // (picture incomplete); the final slice completes the two-slice picture
  // and returns kOk too.
  TASK_CHECK(run.okCount == 4);
  const Frame& f = run.dec.frame();
  TASK_CHECK(countMbY(f, 0, 0, 110) == 0);  // slice 0's MB
  TASK_CHECK(countMbY(f, 1, 0, 200) == 0);  // slice 1's MB
  std::printf("two slices: MB0=110 (got %d), MB1=200 (got %d)\n",
              (int)pixelY(f, 8, 8), (int)pixelY(f, 24, 8));
  return 0;
}

/* Two modification ops in one slice: op0 places fn1 (110) at position 0
 * (list becomes [fn1, fn2, fn0]); op1 advances picNumPred 1 -> 0 (idc0
 * val=0) and moves fn0 (16) to position 1, shifting fn2 to position 2
 * (final list [fn1, fn0, fn2]). Two explicit P_16x16 MBs code ref_idx
 * 0 and 1 respectively, so MB0 must be 110 and MB1 must be 16. */
static int case_ordering_multiple_ops_sequence() {
  std::vector<uint8_t> s = buildTrioPrefix32x16(16, 110, 200, 2);

  BitWriter w;
  PSliceSpec h;
  h.firstMb = 0;
  h.frameNum = 3;
  h.modFlag = true;
  h.mods = {{0, 1}, {0, 0}};  // op0 -> pred1 (fn1); op1 -> pred0 (fn0)
  h.deblockIdc = 1;
  writePSliceHeader(w, h);

  // Iteration 1: mb_skip_run = 0, then coded MB0 = P_L0_16x16 ref_idx 0.
  w.putUE(0);  // mb_skip_run
  w.putUE(0);  // mb_type = P_L0_16x16
  w.putUE(0);  // ref_idx_l0 = 0 (te(v), numActiveRefs=3 -> ue)
  w.putSE(0);  // mvd_l0 x
  w.putSE(0);  // mvd_l0 y
  w.putUE(0);  // coded_block_pattern = 0 (no residual/qp delta)
  // Iteration 2: mb_skip_run = 0, coded MB1 = P_L0_16x16 ref_idx 1.
  w.putUE(0);  // mb_skip_run
  w.putUE(0);  // mb_type = P_L0_16x16
  w.putUE(1);  // ref_idx_l0 = 1 -> reordered list[1] = fn0 color 16
  w.putSE(0);
  w.putSE(0);
  w.putUE(0);  // cbp = 0
  w.putTrailingBits();
  appendPSlice(s, h, w.out);

  TestRun run(s);
  DecodeStatus st = run.pump();
  TASK_CHECK(st == DecodeStatus::kNeedMoreData);
  TASK_CHECK(run.okCount == 4);
  const Frame& f = run.dec.frame();
  TASK_CHECK(countMbY(f, 0, 0, 110) == 0);  // ref_idx 0 -> op0's fn1
  TASK_CHECK(countMbY(f, 1, 0, 16) == 0);   // ref_idx 1 -> op1's fn0
  std::printf("multi-op: MB0=110 (got %d), MB1=16 (got %d)\n",
              (int)pixelY(f, 8, 8), (int)pixelY(f, 24, 8));
  return 0;
}

/* ================================================================== */
/* references group                                                    */
/* ================================================================== */

/* Explicit ref_idx_l0 must index the REORDERED list: the same prefix as
 * the ordering cases, one slice with MB0 P_Skip (ref 0 -> fn0/16 after
 * the reorder) and MB1 a coded P_16x16 with ref_idx=1. The reordered
 * list is [fn0(16), fn2(200), fn1(72)], so ref_idx 1 fetches color 200
 * - the DEFAULT list's index 1 would have been fn1/72. */
static int case_references_explicit_refidx_uses_reordered_list() {
  std::vector<uint8_t> s = buildTrioPrefix32x16(16, 72, 200, 2);

  BitWriter w;
  PSliceSpec h;
  h.firstMb = 0;
  h.frameNum = 3;
  h.modFlag = true;
  h.mods = {{0, 2}};  // pred 3-3=0 -> move fn0(16) to position 0
  h.deblockIdc = 1;
  writePSliceHeader(w, h);

  w.putUE(1);  // mb_skip_run = 1 -> MB0 is P_Skip (uses list[0] = fn0/16)
  // MB1: coded P_L0_16x16 with explicit ref_idx = 1.
  w.putUE(0);  // mb_type
  w.putUE(1);  // ref_idx_l0 = 1 -> reordered list[1] = fn2/200
  w.putSE(0);  // mvd x
  w.putSE(0);  // mvd y
  w.putUE(0);  // cbp = 0
  w.putTrailingBits();
  appendPSlice(s, h, w.out);

  TestRun run(s);
  DecodeStatus st = run.pump();
  TASK_CHECK(st == DecodeStatus::kNeedMoreData);
  TASK_CHECK(run.okCount == 4);
  const Frame& f = run.dec.frame();
  TASK_CHECK(countMbY(f, 0, 0, 16) == 0);   // P_Skip -> reordered [0]
  TASK_CHECK(countMbY(f, 1, 0, 200) == 0);   // explicit ref_idx 1 -> [1]
  std::printf("explicit refidx: skip MB0=16 (got %d), ref1 MB1=200 (got %d)\n",
              (int)pixelY(f, 8, 8), (int)pixelY(f, 24, 8));
  return 0;
}

/* A modification naming a PicNum with no stored reference is a hard
 * error: the stream jumps frame_num to 5 while the DPB only holds
 * fn0/fn1, and the op resolves picNumPred=4. The decoder must return
 * kError rather than picking refFrames_[0] or any same-index substitute. */
static int case_references_missing_picnum_is_error() {
  std::vector<uint8_t> s;
  appendNal(s, 3, kNalSps, buildSps(1, 1, 0, 3));
  appendNal(s, 3, kNalPps, buildPps(0, true));  // default active = 1
  appendColorPicture(s, 0, 1, 1, ColorBlock{16, 128, 128}, true, 3);
  appendColorPicture(s, 1, 1, 1, ColorBlock{72, 128, 128}, false, 3);

  PSliceSpec t;
  t.frameNum = 5;
  t.modFlag = true;
  t.mods = {{0, 0}};  // pred 5-(0+1) = 4 -> no frame_num 4 in the DPB
  t.deblockIdc = 1;
  appendPSlice(s, t, buildSkipOnlyPSlice(t, 1));

  TestRun run(s);
  DecodeStatus st = run.pump();
  std::printf("missing picNum: terminal status=%d okCount=%d\n", (int)st,
              run.okCount);
  TASK_CHECK(st == DecodeStatus::kError);
  TASK_CHECK(run.okCount == 2);  // IDR + fn1 reference only
  return 0;
}

/* Same picture, two slices: slice 0 is a valid reordered P_Skip; slice 1
 * names a PicNum that does not exist. The error must surface while
 * decoding slice 1 (kError) - slice 0's valid list/index state must not
 * be reused to substitute a picture for slice 1. */
static int case_references_missing_in_second_slice_is_error() {
  std::vector<uint8_t> s = buildTrioPrefix32x16(30, 110, 200, 2);

  PSliceSpec s0;
  s0.firstMb = 0;
  s0.frameNum = 3;
  s0.modFlag = true;
  s0.mods = {{0, 1}};  // valid -> fn1
  s0.deblockIdc = 1;
  appendPSlice(s, s0, buildSkipOnlyPSlice(s0, 1));

  PSliceSpec s1;
  s1.firstMb = 1;
  s1.frameNum = 3;
  s1.modFlag = true;
  s1.mods = {{1, 5}};  // pred 3+(5+1) = 9 -> no frame_num 9
  s1.deblockIdc = 1;
  appendPSlice(s, s1, buildSkipOnlyPSlice(s1, 1));

  TestRun run(s);
  DecodeStatus st = run.pump();
  std::printf("missing in second slice: terminal status=%d okCount=%d\n",
              (int)st, run.okCount);
  TASK_CHECK(st == DecodeStatus::kError);
  TASK_CHECK(run.okCount == 3);  // prefix pictures; slice 0 was incomplete
  return 0;
}

/* White-box check of boundaryStrength()'s identity comparison: two Inter
 * blocks with identical refIdx=0/MV=0 but DISTINCT Frame identities must
 * yield bS=1 (different references); same identity yields bS=0; the
 * encoder-style unset-pointer fallback keeps the refIdx comparison. */
static int case_references_deblock_identity_whitebox() {
  AllocatorMemoryResource<StdAllocator<uint8_t>> mr;
  Frame fA(mr), fB(mr);

  MacroblockInfo p, q;
  p.type = kMbInter;
  q.type = kMbInter;
  for (int i = 0; i < 16; ++i) {
    p.refIdx[i] = 0;
    q.refIdx[i] = 0;
    p.mv[i][0] = p.mv[i][1] = 0;
    q.mv[i][0] = q.mv[i][1] = 0;
  }

  // Both blocks claim ref_idx 0 but actually reference different Frames
  // (the two-slice reorder situation) -> bS 1 even though refIdx equal.
  p.refPic[3] = &fA;  // edge uses pBlk = kInvBlk4x4[g][3] etc.; any block
  q.refPic[0] = &fB;
  TASK_CHECK(boundaryStrength(p, 3, q, 0, true) == 1);

  // Same true identity -> no reference difference, zero MV -> bS 0.
  q.refPic[0] = &fA;
  TASK_CHECK(boundaryStrength(p, 3, q, 0, true) == 0);

  // Identity pointers unset (encoder path / default list): fall back to
  // refIdx comparison - equal indices -> 0, different -> 1.
  p.refPic[3] = nullptr;
  q.refPic[0] = nullptr;
  TASK_CHECK(boundaryStrength(p, 3, q, 0, true) == 0);
  q.refIdx[0] = 1;
  TASK_CHECK(boundaryStrength(p, 3, q, 0, true) == 1);

  // One side has identity, the other doesn't -> safe refIdx fallback.
  q.refIdx[0] = 0;
  p.refPic[3] = &fA;
  TASK_CHECK(boundaryStrength(p, 3, q, 0, true) == 0);
  return 0;
}

/* End-to-end cross-slice deblocking difference. Two slices of one 32x16
 * picture each P-skip ref_idx 0 but reorder to two close colors
 * (100 vs 110). With filtering enabled (idc=0) the MB boundary sees
 * different true references -> bS=1 -> the QP-26 filter smooths the edge
 * columns; with idc=1 (filter disabled) or idc=2 (skip slice boundaries)
 * the frame is pixel-exact [100 | 110]. The enabled run must show the
 * boundary actually modified - a refIdx-only comparison (both 0) would
 * force bS=0 and leave the edge untouched. */
static int case_references_cross_slice_filter_diff() {
  // idc=1: deblocking fully disabled -> exact source colors everywhere.
  {
    std::vector<uint8_t> s = buildCrossSliceFilterStream(1);
    TestRun run(s);
    TASK_CHECK(run.pump() == DecodeStatus::kNeedMoreData);
    const Frame& f = run.dec.frame();
    TASK_CHECK(countMbY(f, 0, 0, 100) == 0);
    TASK_CHECK(countMbY(f, 1, 0, 110) == 0);
  }
  // idc=2: filter internal edges but skip the cross-slice MB boundary
  // -> still exact colors (all inter blocks here have bS 0 internally).
  {
    std::vector<uint8_t> s = buildCrossSliceFilterStream(2);
    TestRun run(s);
    TASK_CHECK(run.pump() == DecodeStatus::kNeedMoreData);
    const Frame& f = run.dec.frame();
    TASK_CHECK(countMbY(f, 0, 0, 100) == 0);
    TASK_CHECK(countMbY(f, 1, 0, 110) == 0);
  }
  // idc=0: normal filtering; the identity-mismatch boundary gets bS=1
  // and the edge samples are smoothed. Interior columns far from the
  // boundary stay exactly the source colors; the boundary columns move.
  {
    std::vector<uint8_t> s = buildCrossSliceFilterStream(0);
    TestRun run(s);
    DecodeStatus st = run.pump();
    TASK_CHECK(st == DecodeStatus::kNeedMoreData);
    const Frame& f = run.dec.frame();
    // Columns x=0..13 inside MB0 and x=18..31 inside MB1 are outside
    // the filter's reach for a bS<4 edge (only p0/p1 and q0/q1 move).
    TASK_CHECK(countRectY(f, 0, 0, 14, 16, 100) == 0);
    TASK_CHECK(countRectY(f, 18, 0, 14, 16, 110) == 0);
    bool boundaryChanged = false;
    for (int y = 0; y < 16; y += 3) {
      int p0 = pixelY(f, 15, y);  // last luma column of slice 0's MB
      int q0 = pixelY(f, 16, y);  // first luma column of slice 1's MB
      std::printf("filter-on edge row %d: x14=%d x15=%d (src100) "
                  "x16=%d (src110) x17=%d\n",
                  y, (int)pixelY(f, 14, y), p0, q0, (int)pixelY(f, 17, y));
      if (p0 != 100 || q0 != 110) boundaryChanged = true;
      // Deterministic bS=1 filter result at QP 26 with the two solid
      // colors 100/110: tc0=1 plus the ap/aq +1 extensions gives tc=3,
      // delta=clip(-3,3,(4*10 + (100-110) + 4)>>3 = 4) = 3, so p0->103
      // and q0->107; the p1/q1 taps move by the tc0-clipped delta to
      // 101/109. Every row is identical because the sources are solid.
      TASK_CHECK(p0 == 103);
      TASK_CHECK(q0 == 107);
      TASK_CHECK(pixelY(f, 14, y) == 101);
      TASK_CHECK(pixelY(f, 17, y) == 109);
    }
    TASK_CHECK(boundaryChanged);
  }
  return 0;
}

/* ================================================================== */
/* compatibility group                                                 */
/* ================================================================== */

/* No modification flag: the slice uses the default list straight from
 * refFrames_ (most-recent-first), so P_Skip ref 0 copies the newest
 * reference fn2/color 200 - the pre-feature behavior must be unchanged. */
static int case_compatibility_default_list_most_recent_first() {
  std::vector<uint8_t> s = buildTrioPrefix16(16, 72, 200, 2);
  PSliceSpec t;
  t.frameNum = 3;
  t.modFlag = false;  // no ref_pic_list_modification()
  t.deblockIdc = 1;
  appendPSlice(s, t, buildSkipOnlyPSlice(t, 1));

  TestRun run(s);
  DecodeStatus st = run.pump();
  TASK_CHECK(st == DecodeStatus::kNeedMoreData);
  TASK_CHECK(run.okCount == 4);
  const Frame& f = run.dec.frame();
  TASK_CHECK(countMbY(f, 0, 0, 200) == 0);
  std::printf("default list: P-skip took newest fn2 color 200 (got %d)\n",
              (int)pixelY(f, 0, 0));
  return 0;
}

/* modification idc=2 (long-term reference) is parsed but must still be
 * reported kUnsupported, exactly as before this change. */
static int case_compatibility_longterm_mod_unsupported() {
  std::vector<uint8_t> s;
  appendNal(s, 3, kNalSps, buildSps(1, 1, 0, 3));
  appendNal(s, 3, kNalPps, buildPps(2, true));
  appendColorPicture(s, 0, 1, 1, ColorBlock{16, 128, 128}, true, 3);

  PSliceSpec t;
  t.frameNum = 1;
  t.modFlag = true;
  t.mods = {{2, 0}};  // idc 2 -> long_term_pic_num 0, then idc 3 terminator
  t.deblockIdc = 1;
  appendPSlice(s, t, buildSkipOnlyPSlice(t, 0));

  TestRun run(s);
  DecodeStatus st = run.pump();
  std::printf("long-term mod: terminal status=%d (want %d kUnsupported)\n",
              (int)st, (int)DecodeStatus::kUnsupported);
  TASK_CHECK(st == DecodeStatus::kUnsupported);
  return 0;
}

/* adaptive_ref_pic_marking_mode_flag=1 with an MMCO end op must still be
 * reported kUnsupported (adaptive DPB marking is out of scope). */
static int case_compatibility_adaptive_marking_unsupported() {
  std::vector<uint8_t> s;
  appendNal(s, 3, kNalSps, buildSps(1, 1, 0, 3));
  appendNal(s, 3, kNalPps, buildPps(2, true));
  appendColorPicture(s, 0, 1, 1, ColorBlock{16, 128, 128}, true, 3);

  PSliceSpec t;
  t.frameNum = 1;
  t.refIdc = 3;
  t.adaptiveMarking = true;  // flag=1 + MMCO op 0 (end)
  t.deblockIdc = 1;
  appendPSlice(s, t, buildSkipOnlyPSlice(t, 0));

  TestRun run(s);
  DecodeStatus st = run.pump();
  std::printf("adaptive marking: terminal status=%d (want %d)\n", (int)st,
              (int)DecodeStatus::kUnsupported);
  TASK_CHECK(st == DecodeStatus::kUnsupported);
  return 0;
}

/* A B slice (slice_type raw=1) must still be rejected kUnsupported even
 * though the header parses far enough to reach the slice-type check. */
static int case_compatibility_bslice_unsupported() {
  std::vector<uint8_t> s;
  appendNal(s, 3, kNalSps, buildSps(1, 1, 0, 3));
  appendNal(s, 3, kNalPps, buildPps(2, true));
  appendColorPicture(s, 0, 1, 1, ColorBlock{16, 128, 128}, true, 3);

  PSliceSpec t;
  t.frameNum = 1;
  t.sliceTypeRaw = 1;  // B
  t.modFlag = false;
  t.refIdc = 0;
  t.deblockIdc = 0;  // writes idc=0 + alpha/beta, exercising full header
  appendPSlice(s, t, buildSkipOnlyPSlice(t, 0));

  TestRun run(s);
  DecodeStatus st = run.pump();
  std::printf("B slice: terminal status=%d (want %d)\n", (int)st,
              (int)DecodeStatus::kUnsupported);
  TASK_CHECK(st == DecodeStatus::kUnsupported);
  return 0;
}

/* The repository's existing genuine multi-reference vector
 * (assets/multiref.264, 40 QCIF frames encoded with ref=3, default list)
 * must keep decoding pixel-exact against assets/multiref_ref.yuv - the
 * default-list path and the identity-aware deblock change must not regress
 * it. (The heavier ctest version is test_decode_multiref, run by
 * task_support/production-baseline.sh alongside this target.) */
static int case_compatibility_multiref_asset_pixel_exact() {
  std::vector<uint8_t> stream = readFile("assets/multiref.264");
  std::vector<uint8_t> ref = readFile("assets/multiref_ref.yuv");
  TASK_CHECK(!stream.empty());
  TASK_CHECK(!ref.empty());

  AllocatorMemoryResource<StdAllocator<uint8_t>> mr;
  SoftwareDecoder dec(mr);
  H264LOG.begin(LogLevel::kError);
  dec.setInput(stream.data(), stream.size());

  const int kFrames = 40;
  int frameIdx = 0;
  int totalMismatch = 0;
  int nalBudget = 400;
  while (frameIdx < kFrames && nalBudget-- > 0) {
    DecodeStatus st = dec.next();
    if (st == DecodeStatus::kError || st == DecodeStatus::kUnsupported ||
        st == DecodeStatus::kAllocationError) {
      std::printf("multiref: decode status %d at frame %d\n", (int)st,
                  frameIdx);
      TASK_CHECK(false);
    }
    if (st == DecodeStatus::kOk) {
      const uint8_t* refFrame =
          ref.data() + (size_t)frameIdx * (176 * 144 + 2 * 88 * 72);
      int mism = compareQcifFrame(dec.frame(), refFrame);
      if (mism != 0) {
        std::printf("multiref frame %d mismatch pixels=%d\n", frameIdx, mism);
      }
      totalMismatch += mism;
      ++frameIdx;
    }
  }
  std::printf("multiref asset: decoded %d/%d frames, total mismatches=%d\n",
              frameIdx, kFrames, totalMismatch);
  TASK_CHECK(frameIdx == kFrames);
  TASK_CHECK(totalMismatch == 0);
  return 0;
}

/* ------------------------------------------------------------------ */
/* Registration (task_support/check.h driver format; no main here)     */
/* ------------------------------------------------------------------ */
const struct task_case task_cases[] = {
    {"ordering", "idc0_oldest_to_front", case_ordering_idc0_oldest_to_front},
    {"ordering", "idc0_middle_to_front", case_ordering_idc0_middle_to_front},
    {"ordering", "frame_num_wrap_before_and_after",
     case_ordering_frame_num_wrap},
    {"ordering", "two_slices_different_lists",
     case_ordering_two_slices_different_lists},
    {"ordering", "multiple_mod_ops_sequence",
     case_ordering_multiple_ops_sequence},

    {"references", "explicit_refidx_uses_reordered_list",
     case_references_explicit_refidx_uses_reordered_list},
    {"references", "missing_picnum_is_error",
     case_references_missing_picnum_is_error},
    {"references", "missing_in_second_slice_is_error",
     case_references_missing_in_second_slice_is_error},
    {"references", "deblock_identity_whitebox",
     case_references_deblock_identity_whitebox},
    {"references", "cross_slice_filter_diff",
     case_references_cross_slice_filter_diff},

    {"compatibility", "default_list_most_recent_first",
     case_compatibility_default_list_most_recent_first},
    {"compatibility", "longterm_mod_still_unsupported",
     case_compatibility_longterm_mod_unsupported},
    {"compatibility", "adaptive_marking_still_unsupported",
     case_compatibility_adaptive_marking_unsupported},
    {"compatibility", "bslice_still_unsupported",
     case_compatibility_bslice_unsupported},
    {"compatibility", "multiref_asset_pixel_exact",
     case_compatibility_multiref_asset_pixel_exact},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
