/*
 * MPEG-2 (H.262) production implementation: extension parsing, the second
 * intra VLC table, the alternate scan, the non-linear quantizer scale
 * table, and the H.262 block reconstruction (DC precision scaling, MPEG-2
 * dequant shifts, 12-bit escape, whole-block mismatch control). The
 * Frame-dependent slice/macroblock orchestration is the inline template
 * code in decoder/mpg_mpeg2.h; this translation unit holds the non-template
 * core so the task build's `find src -name '*.cpp'` glob compiles it into
 * every test/demo binary.
 *
 * Rule values were cross-checked against FFmpeg release/8.1's
 * libavcodec/mpeg12dec.c, mpeg12.c, mpeg12data.c and mpegvideodata.c (the
 * same reference the project's MPEG-1 tables were calibrated against) and
 * against the ffmpeg-decoded task fixtures' per-block coefficient dumps.
 */
#include "decoder/mpg_mpeg2.h"

#include <string.h>

namespace tinympg {

namespace {

/// Second intra DCT coefficient VLC table (intra_vlc_format == 1),
/// ff_mpeg2_vlc_table in libavcodec/mpeg12data.c. Index layout is identical
/// to the Table B.14 kAcCode/kAcBits table: 111 (run,level) rows sharing
/// kAcRun/kAcLevel, then escape at index 111 (code 000001, 6 bits) and
/// EOB at index 112 (code 0110, 4 bits - unlike MPEG-1's `10`).
static const uint16_t kMpeg2AcCode[113] = {
    0x02, 0x06, 0x07, 0x1c, 0x1d, 0x05, 0x04, 0x7b,
    0x7c, 0x23, 0x22, 0xfa, 0xfb, 0xfe, 0xff, 0x1f,
    0x1e, 0x1d, 0x1c, 0x1b, 0x1a, 0x19, 0x18, 0x17,
    0x16, 0x15, 0x14, 0x13, 0x12, 0x11, 0x10, 0x18,
    0x17, 0x16, 0x15, 0x14, 0x13, 0x12, 0x11, 0x10,
    0x02, 0x06, 0x79, 0x27, 0x20, 0x16, 0x15, 0x1f,
    0x1e, 0x1d, 0x1c, 0x1b, 0x1a, 0x19, 0x13, 0x12,
    0x11, 0x10, 0x05, 0x07, 0xfc, 0x0c, 0x14, 0x07,
    0x26, 0x1c, 0x13, 0x06, 0xfd, 0x12, 0x07, 0x04,
    0x12, 0x06, 0x1e, 0x14, 0x04, 0x15, 0x05, 0x11,
    0x78, 0x11, 0x7a, 0x10, 0x21, 0x1a, 0x25, 0x19,
    0x24, 0x18, 0x05, 0x17, 0x07, 0x16, 0x0d, 0x15,
    0x1f, 0x1a, 0x19, 0x17, 0x16, 0x1f, 0x1e, 0x1d,
    0x1c, 0x1b, 0x1f, 0x1e, 0x1d, 0x1c, 0x1b,
    0x01,  // escape (index 111): 000001
    0x06,  // EOB (index 112): 0110
};

static const uint8_t kMpeg2AcBits[113] = {
    2,  3,  4,  5,  5,  6,  6,  7,
    7,  8,  8,  8,  8,  8,  8,  14,
    14, 14, 14, 14, 14, 14, 14, 14,
    14, 14, 14, 14, 14, 14, 14, 15,
    15, 15, 15, 15, 15, 15, 15, 15,
    3,  5,  7,  8,  8,  13, 13, 15,
    15, 15, 15, 15, 15, 15, 16, 16,
    16, 16, 5,  7,  8,  10, 13, 5,
    8,  12, 13, 6,  8,  12, 6,  9,
    13, 7,  12, 16, 7,  12, 7,  12,
    7,  13, 7,  13, 8,  16, 8,  16,
    8,  16, 9,  16, 9,  16, 10, 16,
    12, 12, 12, 12, 12, 13, 13, 13,
    13, 13, 16, 16, 16, 16, 16,
    6,   // escape
    4,   // EOB
};

/// MPEG-2 alternate (vertical) scan order, ff_alternate_vertical_scan:
/// kMpeg2AlternateScan[i] is the raster position of the i-th scan coefficient.
static const uint8_t kMpeg2AlternateScan[64] = {
    0,  8, 16, 24,  1,  9,  2, 10,
    17, 25, 32, 40, 48, 56, 57, 49,
    41, 33, 26, 18,  3, 11,  4, 12,
    19, 27, 34, 42, 50, 58, 35, 43,
    51, 59, 20, 28,  5, 13,  6, 14,
    21, 29, 36, 44, 52, 60, 37, 45,
    53, 61, 22, 30,  7, 15, 23, 31,
    38, 46, 54, 62, 39, 47, 55, 63,
};

/// q_scale_type == 1 mapping (H.262 Table, ff_mpeg2_non_linear_qscale).
static const uint8_t kMpeg2NonLinearQscale[32] = {
    0,   1,   2,   3,   4,   5,   6,   7,
    8,  10,  12,  14,  16,  18,  20,  22,
    24, 28,  32,  36,  40,  44,  48,  52,
    56, 64,  72,  80,  88,  96, 104, 112,
};

/// Sign-extends the low 12 bits of `v` (MPEG-2 escape level).
inline int32_t signExtend12(uint32_t v) {
  return (v & 0x800u) ? (int32_t)(v | 0xFFFFF000u) : (int32_t)v;
}

}  // namespace

int mpeg2MapQscale(int quantizerScaleCode, int qScaleType) {
  if (qScaleType == 1) return kMpeg2NonLinearQscale[quantizerScaleCode & 31];
  return quantizerScaleCode << 1;  // q_scale_type == 0: linear, code * 2
}

bool mpeg2ParseSequenceExtension(BitReader& br, Mpeg2SequenceExtension* out) {
  Mpeg2SequenceExtension s;
  br.u(8);  // profile_and_level_indication (profile/level not needed)
  s.progressiveSequence = br.flag();
  s.chromaFormat = (int)br.u(2);
  br.u(2);  // horizontal_size_extension (sizes stay from sequence_header)
  br.u(2);  // vertical_size_extension
  br.u(12);  // bit_rate_extension
  br.flag();  // marker_bit (consumed)
  if (br.error()) return false;
  s.present = true;
  *out = s;
  return true;
}

bool mpeg2ParsePictureExtension(BitReader& br, Mpeg2PictureExtension* out) {
  Mpeg2PictureExtension p;
  p.fCode[0][0] = (int)br.u(4);
  p.fCode[0][1] = (int)br.u(4);
  p.fCode[1][0] = (int)br.u(4);
  p.fCode[1][1] = (int)br.u(4);
  /* f_code == 0 is forbidden for every direction (the unused directions
     in an I-picture carry 15, not 0). */
  for (int d = 0; d < 2; d++)
    for (int a = 0; a < 2; a++)
      if (p.fCode[d][a] == 0) return false;

  p.intraDcPrecision = (int)br.u(2);
  p.pictureStructure = (int)br.u(2);
  p.topFieldFirst = br.flag();
  p.framePredFrameDct = br.flag();
  p.concealmentMotionVectors = br.flag();
  p.qScaleType = (int)br.u(1);
  p.intraVlcFormat = (int)br.u(1);
  p.alternateScan = br.flag();
  p.repeatFirstField = br.flag();
  p.chroma420Type = (int)br.u(1);
  p.progressiveFrame = br.flag();

  /* composite_display_flag is conditional on a frame-structured
     progressive picture; the fixtures and this scope always carry 0. */
  if (p.pictureStructure == 3 && p.progressiveFrame) {
    p.compositeDisplayFlag = br.flag();
    if (p.compositeDisplayFlag) {
      /* The remaining composite fields (v_axis/field_sequence/sub_carrier/
         burst_amplitude/sub_carrier_phase) are outside this decoder's
         scope; report the flag honestly to the caller as unsupported. */
    }
  }

  if (br.error()) return false;
  p.present = true;
  *out = p;
  return true;
}

bool mpeg2DecodeIntraBlock(BitReader& br, const Mpeg2PictureExtension& pic, int blockIndex,
                          int32_t lastDc[3], const uint16_t* quantMatrix, int qscale,
                          int32_t coef[64]) {
  memset(coef, 0, 64 * sizeof(int32_t));

  const int component = blockIndex < 4 ? 0 : blockIndex - 3;  // 0=Y,1=Cb,2=Cr
  const uint16_t* dcCode = component == 0 ? kDcLumCode : kDcChromaCode;
  const uint8_t* dcBits = component == 0 ? kDcLumBits : kDcChromaBits;
  const int dcMaxBits = component == 0 ? kDcLumMaxBits : kDcChromaMaxBits;

  int dcSize = br.readVlc(dcCode, dcBits, 12, dcMaxBits);
  if (dcSize < 0) return false;
  int32_t diff = readDcDifferential(br, dcSize);
  lastDc[component] += diff;
  /* H.262 DC scaling: the predictor lives in 128 << precision units and
     the block coefficient is brought to the IDCT scale by 1 << (3 - p)
     (verified against ffmpeg's mpeg2_decode_block_intra and the fixture
     coefficient dumps: precision 2, predictor 512, diff -286 -> dc 226 ->
     coef[0] 452). */
  coef[0] = lastDc[component] * (int32_t)(1 << (3 - pic.intraDcPrecision));

  const uint16_t* acCode = pic.intraVlcFormat == 1 ? kMpeg2AcCode : kAcCode;
  const uint8_t* acBits = pic.intraVlcFormat == 1 ? kMpeg2AcBits : kAcBits;
  const uint8_t* scan = pic.alternateScan ? kMpeg2AlternateScan : kZigzag;

  int32_t mismatch = coef[0] ^ 1;  // parity accumulator for clause 7.4.4
  int i = 0;  // scan index of the next AC coefficient (DC is scan position 0)

  for (;;) {
    int idx = br.readVlc(acCode, acBits, kAcTableSize, kAcMaxBits);
    if (idx < 0) return false;
    if (idx == kAcEobIndex) break;

    int run;
    int level;
    bool negative;
    if (idx == kAcEscapeIndex) {
      run = (int)br.u(6) + 1;
      int32_t lvl = signExtend12(br.u(12));
      if (lvl == 0 || lvl == -2048) return false;  // illegal MPEG-2 escape levels
      negative = lvl < 0;
      level = negative ? -lvl : lvl;
    } else {
      run = kAcRun[idx] + 1;  // the RL table's run already excludes the coded coef
      level = kAcLevel[idx];
      negative = br.flag();
    }

    i += run;
    if (i > 63) return false;
    int j = scan[i];
    int32_t dq = (int32_t)((int64_t)level * qscale * quantMatrix[j] >> 4);
    coef[j] = negative ? -dq : dq;
    mismatch ^= coef[j];
  }

  /* Mismatch control in the natural (raster) coefficient domain, before
     the IDCT: make the sum of all 64 coefficients odd by flipping the low
     bit of F[7][7] (raster index 63). */
  coef[63] ^= (mismatch & 1);
  return true;
}

bool mpeg2DecodeInterBlock(BitReader& br, const Mpeg2PictureExtension& pic,
                           const uint16_t* nonIntraMatrix, int qscale, int32_t coef[64]) {
  memset(coef, 0, 64 * sizeof(int32_t));
  const uint8_t* scan = pic.alternateScan ? kMpeg2AlternateScan : kZigzag;

  int32_t mismatch = 1;
  int i = -1;

  /*
   * First-coefficient shortcut shared by MPEG-1/2 inter blocks: a leading
   * '1' followed by the sign bit codes (run=0, level=1) at scan position
   * 0 (the only Table B.14 codes whose first bit is 1 are this shortcut
   * and EOB, which is only read after a coefficient). MPEG-2 uses the
   * >>5 inter dequant without the MPEG-1 per-coefficient oddification.
   */
  if (br.peekBits(1) == 1) {
    br.skipBits(1);
    bool negative = br.flag();
    int32_t dq = (int32_t)((3 * qscale * (int)nonIntraMatrix[0]) >> 5);
    coef[0] = negative ? -dq : dq;
    mismatch ^= coef[0];
    i = 0;
  }

  for (;;) {
    /* Inter residuals always use the Table B.14 codes even when the
       picture's intra_vlc_format selects the second intra table. */
    int idx = br.readVlc(kAcCode, kAcBits, kAcTableSize, kAcMaxBits);
    if (idx < 0) return false;
    if (idx == kAcEobIndex) break;

    int run;
    int level;
    bool negative;
    if (idx == kAcEscapeIndex) {
      run = (int)br.u(6) + 1;
      int32_t lvl = signExtend12(br.u(12));
      if (lvl == 0 || lvl == -2048) return false;
      negative = lvl < 0;
      level = negative ? -lvl : lvl;
    } else {
      run = kAcRun[idx] + 1;
      level = kAcLevel[idx];
      negative = br.flag();
    }

    i += run;
    if (i > 63) return false;
    int j = scan[i];
    int32_t dq = (int32_t)(((int64_t)(level * 2 + 1) * qscale * nonIntraMatrix[j]) >> 5);
    coef[j] = negative ? -dq : dq;
    mismatch ^= coef[j];
  }

  coef[63] ^= (mismatch & 1);
  return true;
}

}  // namespace tinympg
