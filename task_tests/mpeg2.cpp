// task_tests/mpeg2.cpp - MPEG-2 (H.262) acceptance suite for TinyMPGDecoder.
//
// Registered with task_support/driver.c via task_cases/task_case_count and
// the TASK_CHECK macro (see task_support/check.h); this file has no main().
//
// Three groups (the driver runs them in this order):
//   syntax - independently built tiny MPEG-2 streams (own MSB-first bit
//            writer, not the production encoder) carrying signed 12-bit
//            escapes, all four intra_dc_precision values, an asymmetric
//            custom quant matrix, both scans, the second intra VLC table,
//            mismatch-control coefficients and per-axis different f_codes
//            through real pixels; expectations are computed from the
//            explicit coefficient/motion plan with test-local reference
//            arithmetic (never by calling the production block decoder);
//            plus a two-adjacent-pictures extension-flag contrast that
//            catches inheritance of the previous picture's parameters.
//   pixels - every task_support/fixtures clip decoded through the public
//            TinyMPGDecoder entry and compared frame-by-frame, plane by
//            plane, against the independently decoded *-ref.yuv oracles
//            (per-sample abs diff <= 4, per-frame mean abs diff <= 0.3);
//            the 16x16 alternate clip's exact feature path is additionally
//            covered byte-for-byte by the syntax group's pure-DC and
//            hand-computed motion cases.
//   stream - full input, byte-at-a-time and alternating 1/3/7 chunk feeds,
//            reset()/end() back to an MPEG-1 asset, two independent
//            decoder instances, and rejection (before any frame is
//            published) of an unsupported field picture and of a truncated
//            picture_coding_extension.
#include "task_support/check.h"

#include <TinyMPGDecoder.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

using namespace tinympg;

namespace {

// ---------------------------------------------------------------------------
// Paths / file IO
// ---------------------------------------------------------------------------

std::string repoRoot() {
  if (FILE* f = std::fopen("task_support/fixtures/progressive.m2v", "rb")) {
    std::fclose(f);
    return ".";
  }
  if (const char* env = std::getenv("TASK_REPO_ROOT")) {
    std::string p = env;
    if (FILE* f = std::fopen((p + "/task_support/fixtures/progressive.m2v").c_str(), "rb")) {
      std::fclose(f);
      return p;
    }
  }
#if defined(__APPLE__)
  char exePath[4096];
  uint32_t size = sizeof(exePath);
  if (_NSGetExecutablePath(exePath, &size) == 0) {
    char resolved[4096];
    if (realpath(exePath, resolved) != nullptr) {
      std::string p = resolved;
      for (int up = 0; up < 4; ++up) {
        size_t slash = p.find_last_of('/');
        if (slash == std::string::npos) break;
        p.resize(slash);
        if (FILE* f = std::fopen((p + "/task_support/fixtures/progressive.m2v").c_str(), "rb")) {
          std::fclose(f);
          return p;
        }
      }
    }
  }
#endif
  return ".";
}

std::string repoPath(const char* rel) { return repoRoot() + "/" + rel; }

std::vector<uint8_t> readFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)),
                              std::istreambuf_iterator<char>());
}

// ---------------------------------------------------------------------------
// Independent MSB-first bit writer (test-only; deliberately separate from
// the production BitReader and the encoder's bit writer).
// ---------------------------------------------------------------------------

class BitWriter {
 public:
  void putBit(int b) {
    size_t byteIdx = bitPos_ >> 3;
    while (buf_.size() <= byteIdx) buf_.push_back(0);
    if (b) buf_[byteIdx] |= (uint8_t)(1 << (7 - (bitPos_ & 7)));
    ++bitPos_;
  }
  void putBits(uint32_t v, int n) {
    for (int i = n - 1; i >= 0; --i) putBit((v >> i) & 1u);
  }
  void putFlag(bool b) { putBit(b ? 1 : 0); }
  void putVlc(uint32_t code, int bits) { putBits(code, bits); }
  void align() {
    while (bitPos_ & 7) putBit(0);
  }
  const std::vector<uint8_t>& bytes() const { return buf_; }
  size_t bits() const { return bitPos_; }

 private:
  std::vector<uint8_t> buf_;
  size_t bitPos_ = 0;
};

void appendStartCode(std::vector<uint8_t>& out, uint8_t type, const std::vector<uint8_t>& payload) {
  out.push_back(0x00);
  out.push_back(0x00);
  out.push_back(0x01);
  out.push_back(type);
  out.insert(out.end(), payload.begin(), payload.end());
}

// Encode a signed DC differential the way the H.262/MPEG DC tables decode
// it (half-range folded convention), using the production table *codes*
// only as the wire representation - the target value comes from the plan.
void writeDcDifferential(BitWriter& bw, bool luma, int diff) {
  const uint16_t* codes = luma ? kDcLumCode : kDcChromaCode;
  const uint8_t* bits = luma ? kDcLumBits : kDcChromaBits;
  if (diff == 0) {
    bw.putVlc(codes[0], bits[0]);
    return;
  }
  int s;
  uint32_t raw;
  if (diff > 0) {
    s = 32 - __builtin_clz((unsigned)diff);
    raw = (uint32_t)diff;
  } else {
    int a = -diff;
    s = 32 - __builtin_clz((unsigned)a);
    raw = (uint32_t)((1u << s) - 1u - (uint32_t)a);
  }
  bw.putVlc(codes[s], bits[s]);
  bw.putBits(raw, s);
}

// Write a DC-only intra block (DC target in the precision-scaled predictor
// domain) followed by EOB for the selected AC table. Updates the running
// per-component DC predictor exactly as the decoder's chain does.
void writeDcOnlyBlock(BitWriter& bw, int blockIndex, int dcTarget, int dcPred[3],
                      bool mpeg2AcTable) {
  int comp = blockIndex < 4 ? 0 : blockIndex - 3;
  writeDcDifferential(bw, blockIndex < 4, dcTarget - dcPred[comp]);
  dcPred[comp] = dcTarget;
  if (mpeg2AcTable) {
    bw.putBits(0x6, 4);  // MPEG-2 second-table EOB: 0110
  } else {
    bw.putVlc(kAcCode[kAcEobIndex], kAcBits[kAcEobIndex]);  // MPEG-1 EOB: 10
  }
}

// ---------------------------------------------------------------------------
// Minimal 16x16 MPEG-2 stream unit builders used by the syntax/stream cases.
// ---------------------------------------------------------------------------

struct PicPlan {
  int tr = 0;
  int type = 1;            // 1=I, 2=P, 3=B
  int fCode[2][2] = {{15, 15}, {15, 15}};
  int dcPrec = 0;
  int qScaleType = 0;
  int intraVlc = 0;
  bool altScan = false;
  int qcode = 4;           // slice/initial quantizer_scale_code
};

BitWriter buildSequenceHeader16(bool loadCustomIntra, const uint8_t* intraRaster64) {
  BitWriter bw;
  bw.putBits(16, 12);  // horizontal_size
  bw.putBits(16, 12);  // vertical_size
  bw.putBits(1, 4);    // aspect_ratio_code (1:1)
  bw.putBits(3, 4);    // frame_rate_code (25 fps)
  bw.putBits(0x3FFFF, 18);  // bit_rate_value
  bw.putBit(1);        // marker
  bw.putBits(0, 10);   // vbv_buffer_size
  bw.putBit(0);        // constrained_parameters_flag
  bw.putFlag(loadCustomIntra);
  if (loadCustomIntra) {
    // Matrix is transmitted in scan order; our test matrix is raster order.
    for (int i = 0; i < 64; ++i) bw.putBits(intraRaster64[kZigzag[i]], 8);
  }
  bw.putFlag(false);  // load_non_intra_quantizer_matrix (default flat)
  bw.align();
  return bw;
}

BitWriter buildSequenceExtension() {
  BitWriter bw;
  bw.putBits(1, 4);    // extension_start_code_identifier = sequence_extension
  bw.putBits(0x48, 8); // profile_and_level_indication: Main profile / Main level
  bw.putBit(1);        // progressive_sequence = 1
  bw.putBits(1, 2);    // chroma_format = 4:2:0
  bw.putBits(0, 2);    // horizontal_size_extension
  bw.putBits(0, 2);    // vertical_size_extension
  bw.putBits(0, 12);   // bit_rate_extension
  bw.putBit(1);        // marker
  bw.putBits(0, 11);   // vbv_buffer_size_extension
  bw.putBit(0);        // low_delay
  bw.putBits(0, 2);    // frame_rate_extension_n
  bw.putBits(0, 5);    // frame_rate_extension_d
  bw.align();
  return bw;
}

BitWriter buildPictureHeader(const PicPlan& p) {
  BitWriter bw;
  bw.putBits((uint32_t)p.tr, 10);
  bw.putBits((uint32_t)p.type, 3);
  bw.putBits(0xFFFF, 16);  // vbv_delay
  if (p.type == 2 || p.type == 3) {
    bw.putBit(0);          // full_pel_forward_vector (legacy; MPEG-2 ignores)
    bw.putBits(7, 3);      // forward_f_code (legacy 3-bit value)
  }
  if (p.type == 3) {
    bw.putBit(0);          // full_pel_backward_vector
    bw.putBits(7, 3);      // backward_f_code
  }
  bw.align();
  return bw;
}

BitWriter buildPictureExtension(const PicPlan& p, int pictureStructure = 3,
                               bool progressiveFrame = true) {
  BitWriter bw;
  bw.putBits(8, 4);  // extension_start_code_identifier = picture_coding_extension
  bw.putBits((uint32_t)p.fCode[0][0], 4);
  bw.putBits((uint32_t)p.fCode[0][1], 4);
  bw.putBits((uint32_t)p.fCode[1][0], 4);
  bw.putBits((uint32_t)p.fCode[1][1], 4);
  bw.putBits((uint32_t)p.dcPrec, 2);
  bw.putBits((uint32_t)pictureStructure, 2);
  bw.putBit(0);                 // top_field_first
  bw.putBit(1);                 // frame_pred_frame_dct = 1 (our scope)
  bw.putBit(0);                 // concealment_motion_vectors = 0
  bw.putBit((uint32_t)p.qScaleType);
  bw.putBit((uint32_t)p.intraVlc);
  bw.putFlag(p.altScan);
  bw.putBit(0);                 // repeat_first_field = 0
  bw.putBit(1);                 // chroma_420_type = 1
  bw.putFlag(progressiveFrame); // progressive_frame
  if (pictureStructure == 3 && progressiveFrame) bw.putBit(0);  // composite_display_flag = 0
  bw.align();
  return bw;
}

/// Assemble a complete 16x16 I-stream whose single slice contains one MB
/// made of six DC-only blocks with the requested per-plane DC targets
/// (targets are the predictor-domain dc values; pixel value = dc/2^dcPrec
/// for a DC-only block).
std::vector<uint8_t> buildDcOnlyIStream(const PicPlan& p, int yDc, int cbDc, int crDc,
                                       bool customMatrix, const uint8_t* intraRaster) {
  std::vector<uint8_t> stream;
  appendStartCode(stream, 0xB3, buildSequenceHeader16(customMatrix, intraRaster).bytes());
  appendStartCode(stream, 0xB5, buildSequenceExtension().bytes());
  appendStartCode(stream, 0x00, buildPictureHeader(p).bytes());
  appendStartCode(stream, 0xB5, buildPictureExtension(p).bytes());

  BitWriter slice;
  slice.putBits((uint32_t)p.qcode, 5);  // quantizer_scale_code
  slice.putBit(0);                      // extra_bit_slice = 0
  slice.putVlc(kMbAddrIncCode[0], kMbAddrIncBits[0]);  // macroblock_address_increment = 1
  slice.putBit(1);                      // I macroblock_type '1' (intra, no quant)
  int dcPred[3] = {128 << p.dcPrec, 128 << p.dcPrec, 128 << p.dcPrec};
  writeDcOnlyBlock(slice, 0, yDc, dcPred, p.intraVlc == 1);
  writeDcOnlyBlock(slice, 1, yDc, dcPred, p.intraVlc == 1);
  writeDcOnlyBlock(slice, 2, yDc, dcPred, p.intraVlc == 1);
  writeDcOnlyBlock(slice, 3, yDc, dcPred, p.intraVlc == 1);
  writeDcOnlyBlock(slice, 4, cbDc, dcPred, p.intraVlc == 1);
  writeDcOnlyBlock(slice, 5, crDc, dcPred, p.intraVlc == 1);
  slice.putBits(0, 8);  // end-of-slice guard (all-zero mb_addr_increment code)
  slice.align();
  appendStartCode(stream, 0x01, slice.bytes());  // slice for macroblock row 0
  appendStartCode(stream, 0xB7, std::vector<uint8_t>());  // sequence_end_code
  return stream;
}

// The distinctive asymmetric intra matrix used by the syntax AC case:
// default-like everywhere except the two raster positions the escape
// coefficients land on (raster 8 = row1 col0, raster 16 = row2 col0).
static const uint8_t kAsymIntraMatrix[64] = {
    8, 16, 19, 22, 26, 27, 29, 34,
    20, 16, 22, 24, 27, 29, 34, 37,
    24, 22, 26, 27, 29, 34, 34, 38,
    22, 22, 26, 27, 29, 34, 37, 40,
    22, 26, 27, 29, 32, 35, 40, 48,
    26, 27, 29, 32, 35, 40, 48, 58,
    26, 27, 29, 34, 38, 46, 56, 69,
    27, 29, 35, 38, 46, 56, 69, 83,
};

/// Build the rich syntax I-stream: pic flags select dcPrec=0, linear
/// qscale (qcode 4 -> mapped qscale 8), the SECOND intra VLC table and the
/// ALTERNATE scan; the custom asymmetric matrix is in the sequence header.
/// Block 0 carries two MPEG-2 12-bit escape coefficients:
///   escape A: run raw 0 -> scan i=1 -> alt raster j=8,  level +17
///             dequant (intra >>4): (17*8*M[8]=20) >> 4 = 170
///   escape B: run raw 0 -> scan i=2 -> alt raster j=16, level -200
///             dequant: -(200*8*M[16]=24) >> 4 = -1500
/// All other blocks are DC-only at predictor base 128 (coef DC = 1024).
/// Mismatch makes coef[63] odd (the planned block sum before the flip is
/// even), so the reference coefficient block gets coef[63] = 1.
std::vector<uint8_t> buildRichEscapeStream(const PicPlan& p) {
  std::vector<uint8_t> stream;
  appendStartCode(stream, 0xB3, buildSequenceHeader16(true, kAsymIntraMatrix).bytes());
  appendStartCode(stream, 0xB5, buildSequenceExtension().bytes());
  appendStartCode(stream, 0x00, buildPictureHeader(p).bytes());
  appendStartCode(stream, 0xB5, buildPictureExtension(p).bytes());

  BitWriter slice;
  slice.putBits((uint32_t)p.qcode, 5);
  slice.putBit(0);
  slice.putVlc(kMbAddrIncCode[0], kMbAddrIncBits[0]);
  slice.putBit(1);  // I macroblock type: intra, no quant

  int dcPred[3] = {128 << p.dcPrec, 128 << p.dcPrec, 128 << p.dcPrec};

  // --- block 0 (Y0): DC size 0 (dc stays at base) then two escapes + EOB
  writeDcDifferential(slice, true, 0);  // diff 0, lum DC size 0 code
  dcPred[0] = 128 << p.dcPrec;
  // Escape A: MPEG-2 escape code 000001 (6 bits), 6-bit run = 0, level +17.
  slice.putBits(0x1, 6);
  slice.putBits(0, 6);
  slice.putBits(17, 12);
  // Escape B: run 0, level -200 as signed 12-bit (0x838 = -200).
  slice.putBits(0x1, 6);
  slice.putBits(0, 6);
  slice.putBits((uint32_t)(-200) & 0xFFF, 12);
  slice.putBits(0x6, 4);  // MPEG-2 EOB (second table)

  // --- blocks 1..5: DC-only, same base predictors, MPEG-2 EOB
  for (int b = 1; b < 6; ++b) {
    writeDcOnlyBlock(slice, b, 128 << p.dcPrec, dcPred, true);
  }

  slice.putBits(0, 8);  // end of slice guard
  slice.align();
  appendStartCode(stream, 0x01, slice.bytes());
  appendStartCode(stream, 0xB7, std::vector<uint8_t>());
  return stream;
}

// Encode one motion vector component for the test's planned MV using the
// same motion_code/motion_residual wire arithmetic the decoder implements
// (the plan value is chosen first; this only writes its representation).
void writeMotionComponent(BitWriter& bw, int mv, int fCode) {
  if (mv == 0) {
    bw.putVlc(kMotionCode[0], kMotionCodeBits[0]);  // '1': no motion_code
    return;
  }
  int magnitude = std::abs(mv);
  bool negative = mv < 0;
  int shift = fCode - 1;
  int c, residual;
  if (shift == 0) {
    c = magnitude;  // VLC row index = coarse magnitude 1..16
    residual = 0;
  } else {
    c = ((magnitude - 1) >> shift) + 1;
    residual = (magnitude - 1) & ((1 << shift) - 1);
  }
  bw.putVlc(kMotionCode[c], kMotionCodeBits[c]);
  bw.putFlag(negative);
  if (shift > 0) bw.putBits((uint32_t)residual, shift);
}

/// Build the two-picture motion syntax stream: picture 0 is a 16x16 I
/// reference with four distinct pure-DC luma quadrants (Y 100/150/200/240,
/// Cb=Cr=128); picture 1 is a P frame with one forward macroblock using
/// per-axis f_codes (horizontal 2, vertical 3) and planned half-pel-unit
/// vectors mvX=+8, mvY=+12 (both even -> integer-pel copy), no residual.
std::vector<uint8_t> buildMotionStream(PicPlan& iPlan, PicPlan& pPlan) {
  std::vector<uint8_t> stream;
  appendStartCode(stream, 0xB3, buildSequenceHeader16(false, nullptr).bytes());
  appendStartCode(stream, 0xB5, buildSequenceExtension().bytes());

  // Picture 0: patterned intra reference (plain MPEG-1-style AC table).
  iPlan.tr = 0; iPlan.type = 1; iPlan.dcPrec = 0; iPlan.qScaleType = 0;
  iPlan.intraVlc = 0; iPlan.altScan = false; iPlan.qcode = 4;
  appendStartCode(stream, 0x00, buildPictureHeader(iPlan).bytes());
  appendStartCode(stream, 0xB5, buildPictureExtension(iPlan).bytes());
  {
    BitWriter slice;
    slice.putBits((uint32_t)iPlan.qcode, 5);
    slice.putBit(0);
    slice.putVlc(kMbAddrIncCode[0], kMbAddrIncBits[0]);
    slice.putBit(1);  // intra MB type '1'
    int dcPred[3] = {128, 128, 128};
    writeDcOnlyBlock(slice, 0, 100, dcPred, false);  // TL Y
    writeDcOnlyBlock(slice, 1, 150, dcPred, false);  // TR Y
    writeDcOnlyBlock(slice, 2, 200, dcPred, false);  // BL Y
    writeDcOnlyBlock(slice, 3, 240, dcPred, false);  // BR Y
    writeDcOnlyBlock(slice, 4, 128, dcPred, false);  // Cb
    writeDcOnlyBlock(slice, 5, 128, dcPred, false);  // Cr
    slice.putBits(0, 8);
    slice.align();
    appendStartCode(stream, 0x01, slice.bytes());
  }

  // Picture 1: P frame, one MB, explicit forward MV with independent
  // per-axis f_codes and no coded residual (motion copy is the whole MB).
  pPlan.tr = 1; pPlan.type = 2; pPlan.dcPrec = 0; pPlan.qScaleType = 0;
  pPlan.intraVlc = 0; pPlan.altScan = false; pPlan.qcode = 4;
  pPlan.fCode[0][0] = 2;  // forward horizontal f_code
  pPlan.fCode[0][1] = 3;  // forward vertical f_code
  appendStartCode(stream, 0x00, buildPictureHeader(pPlan).bytes());
  appendStartCode(stream, 0xB5, buildPictureExtension(pPlan).bytes());
  {
    BitWriter slice;
    slice.putBits((uint32_t)pPlan.qcode, 5);
    slice.putBit(0);
    slice.putVlc(kMbAddrIncCode[0], kMbAddrIncBits[0]);
    // P macroblock type row 2 (Table B.2): code 001 = explicit forward MV,
    // no quant change, no zero-MV, no coded_block_pattern.
    slice.putVlc(kMbTypePCode[2], kMbTypePBits[2]);
    writeMotionComponent(slice, 8, pPlan.fCode[0][0]);   // mvX = +8 half-pel units
    writeMotionComponent(slice, 12, pPlan.fCode[0][1]);  // mvY = +12
    slice.putBits(0, 8);  // end of slice guard
    slice.align();
    appendStartCode(stream, 0x01, slice.bytes());
  }
  appendStartCode(stream, 0xB7, std::vector<uint8_t>());
  return stream;
}

// ---------------------------------------------------------------------------
// Decoder driving / frame collection
// ---------------------------------------------------------------------------

struct FrameSink {
  std::vector<std::vector<uint8_t>> frames;
  int width = 0;
  int height = 0;
  bool packFailed = false;
};

void sinkCallback(TinyMPGDecoder<>& dec, void* userData) {
  FrameSink* sink = static_cast<FrameSink*>(userData);
  sink->width = dec.width();
  sink->height = dec.height();
  size_t fb = (size_t)dec.width() * dec.height() +
              2 * (size_t)(dec.width() / 2) * (dec.height() / 2);
  std::vector<uint8_t> packed(fb);
  if (dec.toYUV420(packed.data(), packed.size()) != fb) {
    sink->packFailed = true;
    return;
  }
  sink->frames.push_back(std::move(packed));
}

/// mode: 0 = one full write(isLastChunk=true); 1 = byte-at-a-time;
/// 2 = alternating 1/3/7-byte chunks.
TinyMPGDecoder<>::Status feedStream(TinyMPGDecoder<>& dec, const std::vector<uint8_t>& data,
                                    int mode) {
  if (mode == 0) return dec.write(data.data(), data.size(), true);
  static const int kSizes[3] = {1, 3, 7};
  size_t off = 0;
  int pat = 0;
  TinyMPGDecoder<>::Status st = TinyMPGDecoder<>::Status::kNeedMoreData;
  while (off < data.size()) {
    size_t n = (mode == 1) ? 1u : (size_t)kSizes[pat++ % 3];
    n = std::min(n, data.size() - off);
    bool last = (off + n == data.size());
    st = dec.write(data.data() + off, n, last);
    if (dec.hasError()) return st;
    off += n;
  }
  return st;
}

struct Diff {
  int maxAbs;
  double mean;
};

Diff measureDiff(const uint8_t* got, const uint8_t* want, size_t n) {
  int mx = 0;
  long long sum = 0;
  for (size_t i = 0; i < n; ++i) {
    int d = std::abs((int)got[i] - (int)want[i]);
    mx = std::max(mx, d);
    sum += d;
  }
  return {mx, (double)sum / (double)n};
}

// Independent reference 8x8 IDCT (double precision textbook formula) used
// only to turn the explicit coefficient plan into expected pixels in the
// syntax AC cases; it never touches the production decoder.
void refIdct8(const int32_t in[64], int32_t out[64]) {
  const double pi = 3.14159265358979323846;
  double tmp[8][8];
  for (int v = 0; v < 8; ++v) {
    for (int x = 0; x < 8; ++x) {
      double s = 0.0;
      for (int u = 0; u < 8; ++u) {
        double c = (u == 0) ? 1.0 / std::sqrt(2.0) : 1.0;
        s += c * (double)in[v * 8 + u] * std::cos((2 * x + 1) * u * pi / 16.0);
      }
      tmp[x][v] = s;
    }
  }
  for (int x = 0; x < 8; ++x) {
    for (int y = 0; y < 8; ++y) {
      double s = 0.0;
      for (int v = 0; v < 8; ++v) {
        double c = (v == 0) ? 1.0 / std::sqrt(2.0) : 1.0;
        s += c * tmp[x][v] * std::cos((2 * y + 1) * v * pi / 16.0);
      }
      out[y * 8 + x] = (int32_t)std::lround(s * 0.25);
    }
  }
}

uint8_t clampByte(int v) { return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v)); }

// Independent integer motion copy for the byte-exact motion syntax plan
// (all planned vectors are even in half-pel units -> direct clamped copy,
// exactly the frac=0 path of the production compensator).
void refMotionCopy420(const std::vector<uint8_t>& refI420, int w, int h,
                     std::vector<uint8_t>& out, int mvX, int mvY) {
  int cw = w / 2, ch = h / 2;
  size_t ySize = (size_t)w * h, cSize = (size_t)cw * ch;
  const uint8_t* yp = refI420.data();
  const uint8_t* up = refI420.data() + ySize;
  const uint8_t* vp = refI420.data() + ySize + cSize;
  out.assign(ySize + 2 * cSize, 128);
  uint8_t* oy = out.data();
  uint8_t* ou = out.data() + ySize;
  uint8_t* ov = out.data() + ySize + cSize;
  auto sample = [](const uint8_t* p, int stride, int pw, int ph, int x, int y) -> uint8_t {
    x = std::max(0, std::min(pw - 1, x));
    y = std::max(0, std::min(ph - 1, y));
    return p[(size_t)y * stride + x];
  };
  int baseX = mvX >> 1, baseY = mvY >> 1;
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x)
      oy[(size_t)y * w + x] = sample(yp, w, w, h, baseX + x, baseY + y);
  int cmvX = mvX / 2, cmvY = mvY / 2;  // C truncation, same rule as production
  int cbaseX = cmvX >> 1, cbaseY = cmvY >> 1;
  for (int y = 0; y < ch; ++y) {
    for (int x = 0; x < cw; ++x) {
      ou[(size_t)y * cw + x] = sample(up, cw, cw, ch, cbaseX + x, cbaseY + y);
      ov[(size_t)y * cw + x] = sample(vp, cw, cw, ch, cbaseX + x, cbaseY + y);
    }
  }
}

// Expected I420 for the rich escape plan (pic1 of the contrast stream / the
// standalone rich syntax stream) computed from the explicit coefficient
// plan with test-local dequant/mismatch/IDCT. All blocks are DC=128 except
// block 0's TL 8x8 luma quadrant, which carries the two escape coefficients.
std::vector<uint8_t> expectedRichFrame(int qscale) {
  int32_t coef[64] = {0};
  coef[0] = 1024;  // DC predictor base 128 * (1 << (3-0))
  // Escape A -> alt scan i=1 -> raster 8, level +17, M[8]=20.
  coef[8] = (int32_t)(((int64_t)17 * qscale * kAsymIntraMatrix[8]) >> 4);
  // Escape B -> alt scan i=2 -> raster 16, level -200, M[16]=24.
  coef[16] = -(int32_t)(((int64_t)200 * qscale * kAsymIntraMatrix[16]) >> 4);
  // H.262 mismatch: flip low bit of natural coef[63] so the block sum is odd.
  int parity = 0;
  for (int k = 0; k < 64; ++k) parity ^= (coef[k] & 1);
  if (parity == 0) coef[63] ^= 1;

  int32_t pixels[64];
  refIdct8(coef, pixels);

  std::vector<uint8_t> frame(16 * 16 + 2 * 8 * 8, 128);
  uint8_t* y = frame.data();
  for (int yy = 0; yy < 8; ++yy)
    for (int xx = 0; xx < 8; ++xx)
      y[(size_t)yy * 16 + xx] = clampByte(pixels[yy * 8 + xx]);
  return frame;
}

// ---------------------------------------------------------------------------
// Group: syntax
// ---------------------------------------------------------------------------

int case_syntax_dc_precision() {
  // One stream per intra_dc_precision p; choose Y dc target yPix*2^p so the
  // DC-only IDCT output is exactly yPix (and U=V=128). Every decoded byte
  // is compared against the constant expected I420 - byte exact.
  const int yPix[4] = {100, 110, 120, 128};
  for (int p = 0; p < 4; ++p) {
    PicPlan plan;
    plan.dcPrec = p;
    plan.qcode = 4;
    int yDc = yPix[p] * (1 << p);
    int cDc = 128 * (1 << p);
    std::vector<uint8_t> stream = buildDcOnlyIStream(plan, yDc, cDc, cDc, false, nullptr);

    TinyMPGDecoder<> dec;
    FrameSink sink;
    dec.setCallback(sinkCallback, &sink);
    TinyMPGDecoder<>::Status st = dec.write(stream.data(), stream.size(), true);
    TASK_CHECK(!dec.hasError());
    TASK_CHECK(st == TinyMPGDecoder<>::Status::kFrameReady ||
               st == TinyMPGDecoder<>::Status::kNeedMoreData);
    TASK_CHECK(!sink.packFailed);
    TASK_CHECK(sink.frames.size() == 1);
    TASK_CHECK(sink.width == 16 && sink.height == 16);
    const std::vector<uint8_t>& got = sink.frames[0];
    TASK_CHECK(got.size() == 384);
    for (int i = 0; i < 256; ++i) TASK_CHECK(got[i] == yPix[p]);
    for (int i = 256; i < 384; ++i) TASK_CHECK(got[i] == 128);
  }
  return 0;
}

int case_syntax_motion_fcodes() {
  PicPlan iPlan, pPlan;
  std::vector<uint8_t> stream = buildMotionStream(iPlan, pPlan);

  TinyMPGDecoder<> dec;
  FrameSink sink;
  dec.setCallback(sinkCallback, &sink);
  dec.write(stream.data(), stream.size(), true);
  TASK_CHECK(!dec.hasError());
  TASK_CHECK(!sink.packFailed);
  TASK_CHECK(sink.frames.size() == 2);  // display order: I reference, then P
  TASK_CHECK(sink.width == 16 && sink.height == 16);

  // Expected I reference: four pure-DC luma quadrants, chroma 128.
  std::vector<uint8_t> refI(384, 128);
  for (int y = 0; y < 16; ++y) {
    for (int x = 0; x < 16; ++x) {
      int q = (y >= 8 ? 2 : 0) + (x >= 8 ? 1 : 0);
      static const int qVal[4] = {100, 150, 200, 240};  // TL,TR,BL,BR
      refI[(size_t)y * 16 + x] = (uint8_t)qVal[q];
    }
  }
  TASK_CHECK(sink.frames[0].size() == refI.size());
  TASK_CHECK(std::memcmp(sink.frames[0].data(), refI.data(), refI.size()) == 0);

  // Hand-computed motion prediction from the planned MV (mvX=+8, mvY=+12,
  // per-axis f_codes 2/3 only widen the coded residual; the reconstructed
  // vectors are exactly the plan). Byte-exact for the frac=0 copy path.
  std::vector<uint8_t> refP;
  refMotionCopy420(refI, 16, 16, refP, 8, 12);
  TASK_CHECK(sink.frames[1].size() == refP.size());
  int mismatches = 0;
  for (size_t i = 0; i < refP.size(); ++i)
    if (sink.frames[1][i] != refP[i]) ++mismatches;
  TASK_CHECK(mismatches == 0);
  return 0;
}

int case_syntax_escape_scan_matrix() {
  PicPlan rich;
  rich.tr = 0; rich.type = 1; rich.dcPrec = 0; rich.qScaleType = 0;  // linear, qcode4 -> q=8
  rich.intraVlc = 1; rich.altScan = true; rich.qcode = 4;
  std::vector<uint8_t> stream = buildRichEscapeStream(rich);

  TinyMPGDecoder<> dec;
  FrameSink sink;
  dec.setCallback(sinkCallback, &sink);
  dec.write(stream.data(), stream.size(), true);
  TASK_CHECK(!dec.hasError());
  TASK_CHECK(sink.frames.size() == 1);
  TASK_CHECK(sink.width == 16 && sink.height == 16);

  std::vector<uint8_t> expected = expectedRichFrame(/*qscale=*/8);
  Diff d = measureDiff(sink.frames[0].data(), expected.data(), expected.size());
  // Independent double IDCT vs the production float IDCT can round by one;
  // a wrong scan/table/shift/mismatch would be tens/hundreds of levels off.
  TASK_CHECK(d.maxAbs <= 2);
  TASK_CHECK(d.mean <= 0.2);
  return 0;
}

int case_syntax_two_pic_contrast() {
  // Picture 0: plain flags + DC-only constant frame (with the custom matrix
  // loaded but unused by DC). Picture 1: rich flags (nonlinear qscale=5,
  // second VLC table, alternate scan, two escapes). Both are adjacent I
  // pictures in one stream; the decoder must parse each extension fresh.
  PicPlan plain;
  plain.tr = 0; plain.type = 1; plain.dcPrec = 0; plain.qScaleType = 0;
  plain.intraVlc = 0; plain.altScan = false; plain.qcode = 4;
  std::vector<uint8_t> p0 = buildDcOnlyIStream(plain, 100, 128, 128, true, kAsymIntraMatrix);
  // p0 ends with the 4-byte sequence_end start code 00 00 01 B7; strip it
  // and append picture1's header/extension/slice before a fresh seq end.
  TASK_CHECK(p0.size() >= 4);
  TASK_CHECK(p0[p0.size() - 4] == 0x00 && p0[p0.size() - 3] == 0x00 &&
             p0[p0.size() - 2] == 0x01 && p0[p0.size() - 1] == 0xB7);
  std::vector<uint8_t> body(p0.begin(), p0.end() - 4);

  PicPlan rich;
  rich.tr = 1; rich.type = 1; rich.dcPrec = 0; rich.qScaleType = 1;
  rich.intraVlc = 1; rich.altScan = true; rich.qcode = 5;
  appendStartCode(body, 0x00, buildPictureHeader(rich).bytes());
  appendStartCode(body, 0xB5, buildPictureExtension(rich).bytes());
  {
    BitWriter slice;
    slice.putBits((uint32_t)rich.qcode, 5);
    slice.putBit(0);
    slice.putVlc(kMbAddrIncCode[0], kMbAddrIncBits[0]);
    slice.putBit(1);
    writeDcDifferential(slice, true, 0);  // block0 DC stays at base 128
    slice.putBits(0x1, 6);  // escape code
    slice.putBits(0, 6);    // run raw 0 -> scan i=1
    slice.putBits(17, 12);  // +17 -> alt raster 8
    slice.putBits(0x1, 6);
    slice.putBits(0, 6);    // run raw 0 -> scan i=2
    slice.putBits((uint32_t)(-200) & 0xFFF, 12);  // -200 -> alt raster 16
    slice.putBits(0x6, 4);  // MPEG-2 EOB (second table)
    int dcPred[3] = {128, 128, 128};
    for (int b = 1; b < 6; ++b) writeDcOnlyBlock(slice, b, 128, dcPred, true);
    slice.putBits(0, 8);  // end of slice guard
    slice.align();
    appendStartCode(body, 0x01, slice.bytes());
  }
  appendStartCode(body, 0xB7, std::vector<uint8_t>());

  TinyMPGDecoder<> dec;
  FrameSink sink;
  dec.setCallback(sinkCallback, &sink);
  dec.write(body.data(), body.size(), true);
  TASK_CHECK(!dec.hasError());
  TASK_CHECK(sink.frames.size() == 2);
  TASK_CHECK(sink.width == 16 && sink.height == 16);

  // Frame 0 must be the plain DC constant Y=100 / chroma 128 byte-exact.
  const std::vector<uint8_t>& f0 = sink.frames[0];
  TASK_CHECK(f0.size() == 384);
  for (int i = 0; i < 256; ++i) TASK_CHECK(f0[i] == 100);
  for (int i = 256; i < 384; ++i) TASK_CHECK(f0[i] == 128);

  // Frame 1 uses the rich flags: qscale nonlinear code5 -> 5.
  std::vector<uint8_t> expected1 = expectedRichFrame(5);
  Diff d1 = measureDiff(sink.frames[1].data(), expected1.data(), expected1.size());
  TASK_CHECK(d1.maxAbs <= 2);
  TASK_CHECK(d1.mean <= 0.2);
  return 0;
}

// ---------------------------------------------------------------------------
// Group: pixels (external fixtures vs independent -ref.yuv oracles)
// ---------------------------------------------------------------------------

static int fixturePixelsCase(const char* streamRel, const char* refRel, int frames, int w, int h) {
  std::vector<uint8_t> stream = readFile(repoPath(streamRel));
  std::vector<uint8_t> ref = readFile(repoPath(refRel));
  TASK_CHECK(!stream.empty());
  TASK_CHECK(!ref.empty());

  TinyMPGDecoder<> dec;
  FrameSink sink;
  dec.setCallback(sinkCallback, &sink);
  dec.write(stream.data(), stream.size(), true);
  TASK_CHECK(!dec.hasError());
  TASK_CHECK(!sink.packFailed);
  TASK_CHECK(sink.frames.size() == (size_t)frames);
  TASK_CHECK(sink.width == w && sink.height == h);

  size_t fb = (size_t)w * h + 2 * (size_t)(w / 2) * (h / 2);
  TASK_CHECK(ref.size() == fb * (size_t)frames);
  for (int f = 0; f < frames; ++f) {
    TASK_CHECK(sink.frames[f].size() == fb);
    Diff d = measureDiff(sink.frames[f].data(), ref.data() + (size_t)f * fb, fb);
    TASK_CHECK(d.maxAbs <= 4);
    TASK_CHECK(d.mean <= 0.3);
  }
  return 0;
}

int case_pixels_progressive() {
  return fixturePixelsCase("task_support/fixtures/progressive.m2v",
                           "task_support/fixtures/progressive-ref.yuv", 10, 64, 48);
}

int case_pixels_intra_default() {
  return fixturePixelsCase("task_support/fixtures/intra-default.m2v",
                           "task_support/fixtures/intra-default-ref.yuv", 4, 64, 48);
}

int case_pixels_alternate() {
  return fixturePixelsCase("task_support/fixtures/alternate.m2v",
                           "task_support/fixtures/alternate-ref.yuv", 1, 16, 16);
}

// ---------------------------------------------------------------------------
// Group: stream / delivery / lifecycle / rejection
// ---------------------------------------------------------------------------

int checkProgressiveAgainstRef(const FrameSink& sink) {
  std::vector<uint8_t> ref = readFile(repoPath("task_support/fixtures/progressive-ref.yuv"));
  TASK_CHECK(!ref.empty());
  const int w = 64, h = 48, frames = 10;
  size_t fb = (size_t)w * h + 2 * (size_t)(w / 2) * (h / 2);
  TASK_CHECK(sink.frames.size() == (size_t)frames);
  TASK_CHECK(sink.width == w && sink.height == h);
  TASK_CHECK(ref.size() == fb * frames);
  for (int f = 0; f < frames; ++f) {
    TASK_CHECK(sink.frames[f].size() == fb);
    Diff d = measureDiff(sink.frames[f].data(), ref.data() + (size_t)f * fb, fb);
    TASK_CHECK(d.maxAbs <= 4);
    TASK_CHECK(d.mean <= 0.3);
  }
  return 0;
}

int case_stream_full_input() {
  std::vector<uint8_t> stream = readFile(repoPath("task_support/fixtures/progressive.m2v"));
  TASK_CHECK(!stream.empty());
  TinyMPGDecoder<> dec;
  FrameSink sink;
  dec.setCallback(sinkCallback, &sink);
  TinyMPGDecoder<>::Status st = feedStream(dec, stream, 0);
  TASK_CHECK(!dec.hasError());
  TASK_CHECK(st == TinyMPGDecoder<>::Status::kFrameReady ||
             st == TinyMPGDecoder<>::Status::kNeedMoreData);
  return checkProgressiveAgainstRef(sink);
}

int case_stream_byte_chunks() {
  std::vector<uint8_t> stream = readFile(repoPath("task_support/fixtures/progressive.m2v"));
  TASK_CHECK(!stream.empty());
  TinyMPGDecoder<> dec;
  FrameSink sink;
  dec.setCallback(sinkCallback, &sink);
  feedStream(dec, stream, 1);
  TASK_CHECK(!dec.hasError());
  return checkProgressiveAgainstRef(sink);
}

int case_stream_pattern_chunks() {
  std::vector<uint8_t> stream = readFile(repoPath("task_support/fixtures/progressive.m2v"));
  TASK_CHECK(!stream.empty());
  TinyMPGDecoder<> dec;
  FrameSink sink;
  dec.setCallback(sinkCallback, &sink);
  feedStream(dec, stream, 2);
  TASK_CHECK(!dec.hasError());
  return checkProgressiveAgainstRef(sink);
}

int case_stream_reset_to_mpeg1() {
  // Decode an MPEG-2 clip first, reset the decoder completely, then decode
  // the existing MPEG-1 I-frame baseline asset: no MPEG-2 scan/precision/
  // quant/fcode residue may survive.
  std::vector<uint8_t> m2v = readFile(repoPath("task_support/fixtures/alternate.m2v"));
  TASK_CHECK(!m2v.empty());
  TinyMPGDecoder<> dec;
  FrameSink m2Sink;
  dec.setCallback(sinkCallback, &m2Sink);
  dec.write(m2v.data(), m2v.size(), true);
  TASK_CHECK(!dec.hasError());
  TASK_CHECK(m2Sink.frames.size() == 1);

  dec.end();  // public reset-to-fresh-state entry

  std::vector<uint8_t> m1v = readFile(repoPath("test/native/assets/small.m1v"));
  std::vector<uint8_t> ref = readFile(repoPath("test/native/assets/small_ref.yuv"));
  TASK_CHECK(!m1v.empty());
  TASK_CHECK(!ref.empty());
  FrameSink m1Sink;
  dec.setCallback(sinkCallback, &m1Sink);
  dec.write(m1v.data(), m1v.size(), true);
  TASK_CHECK(!dec.hasError());
  TASK_CHECK(!m1Sink.packFailed);
  TASK_CHECK(m1Sink.frames.size() == 10);
  TASK_CHECK(m1Sink.width == 176 && m1Sink.height == 144);
  size_t fb = (size_t)176 * 144 * 3 / 2;
  TASK_CHECK(ref.size() == fb * 10);
  for (int f = 0; f < 10; ++f) {
    Diff d = measureDiff(m1Sink.frames[f].data(), ref.data() + (size_t)f * fb, fb);
    TASK_CHECK(d.maxAbs <= 4);
    TASK_CHECK(d.mean <= 0.3);
  }
  return 0;
}

int case_stream_two_instances() {
  std::vector<uint8_t> prog = readFile(repoPath("task_support/fixtures/progressive.m2v"));
  TASK_CHECK(!prog.empty());

  TinyMPGDecoder<> a;
  FrameSink sa;
  a.setCallback(sinkCallback, &sa);
  feedStream(a, prog, 1);  // byte-at-a-time
  TASK_CHECK(!a.hasError());

  TinyMPGDecoder<> b;
  FrameSink sb;
  b.setCallback(sinkCallback, &sb);
  feedStream(b, prog, 2);  // 1/3/7 pattern
  TASK_CHECK(!b.hasError());

  TASK_CHECK(checkProgressiveAgainstRef(sa) == 0);
  TASK_CHECK(checkProgressiveAgainstRef(sb) == 0);
  // Independent instances must produce identical display-order frames.
  TASK_CHECK(sa.frames.size() == sb.frames.size());
  for (size_t f = 0; f < sa.frames.size(); ++f)
    TASK_CHECK(sa.frames[f] == sb.frames[f]);
  return 0;
}

int case_stream_reject_field_picture() {
  // A valid DC-only I picture followed by a picture_coding_extension that
  // declares picture_structure=1 (top field): the decoder must report
  // kUnsupported while processing the extension, before the field picture's
  // slice is decoded and before anything is published.
  PicPlan ok;
  ok.tr = 0; ok.type = 1; ok.dcPrec = 0; ok.qcode = 4;
  std::vector<uint8_t> stream = buildDcOnlyIStream(ok, 128, 128, 128, false, nullptr);
  TASK_CHECK(!stream.empty());
  // Drop the trailing sequence_end unit from buildDcOnlyIStream.
  TASK_CHECK(stream.size() >= 4);
  TASK_CHECK(stream[stream.size() - 1] == 0xB7);
  stream.resize(stream.size() - 4);

  PicPlan field;
  field.tr = 1; field.type = 1; field.fCode[0][0] = field.fCode[0][1] = 15;
  field.fCode[1][0] = field.fCode[1][1] = 15;
  appendStartCode(stream, 0x00, buildPictureHeader(field).bytes());
  appendStartCode(stream, 0xB5, buildPictureExtension(field, /*pictureStructure=*/1,
                                                      /*progressiveFrame=*/false).bytes());
  // No slice for the field picture at all: rejection must happen at the ext.

  TinyMPGDecoder<> dec;
  FrameSink sink;
  dec.setCallback(sinkCallback, &sink);
  TinyMPGDecoder<>::Status st = dec.write(stream.data(), stream.size(), true);
  TASK_CHECK(dec.hasError());
  TASK_CHECK(st == TinyMPGDecoder<>::Status::kUnsupported);
  TASK_CHECK(sink.frames.empty());  // nothing published before rejection
  return 0;
}

int case_stream_reject_truncated_extension() {
  // Sequence + sequence extension + picture header, then a
  // picture_coding_extension unit cut off after a few bytes: the parser must
  // surface kError (never skip the extension and fall back to MPEG-1).
  std::vector<uint8_t> stream;
  PicPlan p;
  p.tr = 0; p.type = 1;
  appendStartCode(stream, 0xB3, buildSequenceHeader16(false, nullptr).bytes());
  appendStartCode(stream, 0xB5, buildSequenceExtension().bytes());
  appendStartCode(stream, 0x00, buildPictureHeader(p).bytes());
  std::vector<uint8_t> truncatedPayload = {0x8F, 0xFF, 0xF3};  // eid=8 + partial fields
  appendStartCode(stream, 0xB5, truncatedPayload);

  TinyMPGDecoder<> dec;
  FrameSink sink;
  dec.setCallback(sinkCallback, &sink);
  TinyMPGDecoder<>::Status st = dec.write(stream.data(), stream.size(), true);
  TASK_CHECK(dec.hasError());
  TASK_CHECK(st == TinyMPGDecoder<>::Status::kError);
  TASK_CHECK(sink.frames.empty());
  return 0;
}

// Build a well-framed 16x16 I stream whose single block0 uses an MPEG-2
// escape carrying an illegal 12-bit level (`levelValue` is written as the
// 12-bit two's-complement field; 0 and -2048 are both forbidden).
std::vector<uint8_t> buildIllegalEscapeStream(int levelValue12) {
  PicPlan p;
  p.tr = 0; p.type = 1; p.dcPrec = 0; p.qScaleType = 0; p.intraVlc = 0;
  p.altScan = false; p.qcode = 4;
  std::vector<uint8_t> stream;
  appendStartCode(stream, 0xB3, buildSequenceHeader16(false, nullptr).bytes());
  appendStartCode(stream, 0xB5, buildSequenceExtension().bytes());
  appendStartCode(stream, 0x00, buildPictureHeader(p).bytes());
  appendStartCode(stream, 0xB5, buildPictureExtension(p).bytes());
  BitWriter slice;
  slice.putBits((uint32_t)p.qcode, 5);
  slice.putBit(0);
  slice.putVlc(kMbAddrIncCode[0], kMbAddrIncBits[0]);
  slice.putBit(1);  // I macroblock type
  writeDcDifferential(slice, true, 0);  // DC size 0
  slice.putBits(0x1, 6);                 // MPEG-2 escape code
  slice.putBits(0, 6);                   // run raw 0
  slice.putBits((uint32_t)levelValue12 & 0xFFF, 12);
  slice.align();
  appendStartCode(stream, 0x01, slice.bytes());
  appendStartCode(stream, 0xB7, std::vector<uint8_t>());
  return stream;
}

int case_stream_reject_illegal_escape_level() {
  const int illegalLevels[2] = {0, -2048};  // H.262: both illegal
  for (int lvl : illegalLevels) {
    std::vector<uint8_t> stream = buildIllegalEscapeStream(lvl);
    TinyMPGDecoder<> dec;
    FrameSink sink;
    dec.setCallback(sinkCallback, &sink);
    TinyMPGDecoder<>::Status st = dec.write(stream.data(), stream.size(), true);
    TASK_CHECK(dec.hasError());
    TASK_CHECK(st == TinyMPGDecoder<>::Status::kError);
    TASK_CHECK(sink.frames.empty());
  }
  return 0;
}

}  // namespace

// ---------------------------------------------------------------------------
// Registration consumed by task_support/driver.c.
// ---------------------------------------------------------------------------

const struct task_case task_cases[] = {
    {"syntax", "dc_precision_0_1_2_3_byte_exact", case_syntax_dc_precision},
    {"syntax", "per_axis_fcode_hand_computed_motion", case_syntax_motion_fcodes},
    {"syntax", "escape12_alt_scan_asymmetric_matrix_mismatch", case_syntax_escape_scan_matrix},
    {"syntax", "adjacent_pictures_extension_contrast", case_syntax_two_pic_contrast},

    {"pixels", "progressive_64x48_10_frames", case_pixels_progressive},
    {"pixels", "intra_default_64x48_4_frames", case_pixels_intra_default},
    {"pixels", "alternate_16x16_escape_scan", case_pixels_alternate},

    {"stream", "full_input_progressive", case_stream_full_input},
    {"stream", "byte_at_a_time_progressive", case_stream_byte_chunks},
    {"stream", "alternating_1_3_7_chunks", case_stream_pattern_chunks},
    {"stream", "reset_then_mpeg1_small_baseline", case_stream_reset_to_mpeg1},
    {"stream", "two_independent_instances", case_stream_two_instances},
    {"stream", "unsupported_field_picture_rejected_pre_publish",
     case_stream_reject_field_picture},
    {"stream", "truncated_picture_extension_rejected", case_stream_reject_truncated_extension},
    {"stream", "illegal_mpeg2_escape_level_rejected", case_stream_reject_illegal_escape_level},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
