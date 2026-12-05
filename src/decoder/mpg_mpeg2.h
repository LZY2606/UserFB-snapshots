#pragma once
#include <stdint.h>
#include <stddef.h>
#include "mpg_bitreader.h"
#include "mpg_headers.h"
#include "mpg_macroblock.h"
#include "mpg_motion.h"
#include "../common/mpg_frame.h"
#include "../common/mpg_tables.h"

/*
 * MPEG-2 (ISO/IEC 13818-2 / H.262) frame-picture decoding, added to the
 * same tinympg::Decoder/TinyMPGDecoder entry point as the existing
 * MPEG-1 path (mpg_decoder.h dispatches here once a sequence_extension has
 * been seen). This module is deliberately scoped to the same 8-bit 4:2:0
 * progressive, frame-structured, frame_pred_frame_dct streams the task
 * fixtures use; everything outside that scope (field pictures, scalable
 * extensions, quant_matrix_extension, concealment motion vectors,
 * repeat_first_field, ...) is rejected by mpg_mpeg2.cpp's extension parsers
 * with DecodeStatus::kUnsupported/kError *before* the current picture's
 * first slice is decoded - never skipped and then decoded as MPEG-1.
 *
 * The block reconstruction rules here are the H.262 ones, which differ
 * from the calibrated MPEG-1 path in mpg_macroblock.h on purpose:
 *   - intra DC is scaled by (1 << (3 - intra_dc_precision)) on a DC
 *     predictor initialised to 128 << intra_dc_precision (clause 7.4.1/
 *     7.4.2);
 *   - the 5-bit quantizer_scale_code is mapped through the picture's
 *     q_scale_type table (linear: code << 1; non-linear: the H.262
 *     table), and that mapped qscale drives every dequant;
 *   - intra AC uses shift >>4 with the selected intra VLC table
 *     (intra_vlc_format 0 = the MPEG-1 Table B.14 codes, 1 = the second
 *     H.262 table) and the selected scan (zigzag or the alternate vertical
 *     scan);
 *   - inter blocks use the Table B.14 codes (the second intra VLC table
 *     never applies to inter) with the (2*level+1) formula at >>5;
 *   - MPEG-2 escape is a 6-bit run followed by a signed 12-bit level
 *     (0 and -2048 are illegal);
 *   - there is NO per-coefficient oddification: instead the whole block's
 *     coefficient sum is made odd by flipping the low bit of the natural
 *     raster position [7][7] (coef[63]) after dequant, before the IDCT
 *     (clause 7.4.4 mismatch control);
 *   - the four picture_coding_extension f_codes are independent per
 *     direction AND axis (f_code[0][0] forward-horizontal, f_code[0][1]
 *     forward-vertical, f_code[1][0] backward-horizontal,
 *     f_code[1][1] backward-vertical) and drive each motion component's
 *     residual width and modulo wrap - the legacy 3-bit values in the
 *     MPEG-1-shaped picture_header are ignored for MPEG-2 pictures.
 *
 * The start-code demux, carry/streaming machinery, reference picture
 * management and display reordering all stay in mpg_decoder.h unchanged;
 * the slice drivers below mirror decodeSliceIntra/P/B() there so the
 * existing skip-run inheritance and reference handling keep working.
 *
 * Tables and the non-template block/extension parsing live in
 * src/decoder/mpg_mpeg2.cpp (compiled by the task build's glob that
 * collects every .cpp under src); the Frame-dependent macroblock/slice
 * orchestration is inline template code here, matching the rest of the
 * header-only decoder.
 */

namespace tinympg {

/// Fields parsed from sequence_extension() (extension_start_code_identifier == 1).
struct Mpeg2SequenceExtension {
  bool present = false;
  bool progressiveSequence = false;  ///< progressive_sequence (must be 1 in this scope)
  int chromaFormat = 0;              ///< chroma_format: 1 = 4:2:0 (the only supported value)
};

/// Fields parsed from picture_coding_extension() (extension_start_code_identifier == 8).
struct Mpeg2PictureExtension {
  bool present = false;
  /// fCode[dir][axis]: dir 0 = forward (past), 1 = backward (future); axis 0 = horizontal, 1 = vertical.
  int fCode[2][2] = {{15, 15}, {15, 15}};
  int intraDcPrecision = 0;    ///< intra_dc_precision 0..3 -> 8/9/10/11-bit DC precision
  int pictureStructure = 3;    ///< picture_structure: 3 = frame (1/2 are field pictures, rejected)
  bool topFieldFirst = false;
  bool framePredFrameDct = true;
  bool concealmentMotionVectors = false;
  int qScaleType = 0;          ///< q_scale_type: 0 = linear (code*2), 1 = non-linear table
  int intraVlcFormat = 0;      ///< intra_vlc_format: 0 = Table B.14, 1 = the second AC table
  bool alternateScan = false;   ///< alternate_scan: 0 = zigzag, 1 = alternate vertical scan
  bool repeatFirstField = false;
  bool chroma420Type = true;
  bool progressiveFrame = true;
  bool compositeDisplayFlag = false;
};

/**
 * Parses sequence_extension payload (the bytes after the 00 00 01 B5 start
 * code), starting with extension_start_code_identifier. Returns false on a
 * truncated/illegal unit (BitReader error or impossible field values). The
 * bitrate/vbv/frame-rate-extension tail is consumed only as far as needed
 * for the supported fields; the unit is frame-bounded by the start-code
 * reader anyway.
 */
bool mpeg2ParseSequenceExtension(BitReader& br, Mpeg2SequenceExtension* out);

/**
 * Parses picture_coding_extension payload, including the conditional
 * composite_display_flag (whose presence with set bits is reported as an
 * unsupported scope by the caller via compositeDisplayFlag). Returns false
 * on truncation or an illegal value such as f_code == 0 for a coded
 * direction.
 */
bool mpeg2ParsePictureExtension(BitReader& br, Mpeg2PictureExtension* out);

/**
 * Maps a 5-bit quantizer_scale_code through the picture's q_scale_type
 * table (H.262 clause 7.4.2 / mpeg_get_qscale): type 0 returns code << 1,
 * type 1 returns ff_mpeg2_non_linear_qscale[code]. code == 0 is forbidden
 * and the caller rejects it before calling.
 */
int mpeg2MapQscale(int quantizerScaleCode, int qScaleType);

/**
 * Decodes one MPEG-2 intra 8x8 block (DC + run/level AC, H.262 rules) into
 * `coef` (raster order, zeroed on entry). `lastDc[component]` is the
 * per-component DC predictor in the precision-scaled domain
 * (initialised to 128 << intra_dc_precision by the slice driver).
 * `quantMatrix` is the active intra matrix in raster order. Applies the
 * H.262 mismatch control at coef[63] before returning. False on any
 * bitstream error / illegal escape level / overflow.
 */
bool mpeg2DecodeIntraBlock(BitReader& br, const Mpeg2PictureExtension& pic, int blockIndex,
                          int32_t lastDc[3], const uint16_t* quantMatrix, int qscale,
                          int32_t coef[64]);

/**
 * Decodes one MPEG-2 non-intra (inter) 8x8 block (all coefficients
 * run/level-coded, including the first-coefficient '1'+sign shortcut)
 * into `coef` (raster order). Uses the shared Table B.14 AC codes
 * (intra_vlc_format does not affect inter) and the (2*level+1) >>5
 * dequant, then the same mismatch control.
 */
bool mpeg2DecodeInterBlock(BitReader& br, const Mpeg2PictureExtension& pic,
                           const uint16_t* nonIntraMatrix, int qscale, int32_t coef[64]);

/**
 * Decodes all 6 blocks of one MPEG-2 intra macroblock and writes the
 * reconstructed samples directly into `frame` at (mbX, mbY) (block order
 * and placement identical to decodeIntraMacroblock() in mpg_macroblock.h).
 */
template <typename Allocator>
inline bool mpeg2DecodeIntraMacroblock(BitReader& br, Frame<Allocator>& frame, int mbX, int mbY,
                                       int32_t lastDc[3], const SequenceInfo& seq,
                                       const Mpeg2PictureExtension& pic, int qscale) {
  static const int kOffX[6] = {0, 8, 0, 8, 0, 0};
  static const int kOffY[6] = {0, 0, 8, 8, 0, 0};

  int32_t coef[64];
  int32_t pixels[64];
  for (int b = 0; b < 6; b++) {
    if (!mpeg2DecodeIntraBlock(br, pic, b, lastDc, seq.intraMatrix, qscale, coef)) return false;
    idct8x8(coef, pixels);

    uint8_t* plane;
    int stride, baseX, baseY;
    if (b < 4) {
      plane = frame.y();
      stride = frame.strideY;
      baseX = mbX * 16 + kOffX[b];
      baseY = mbY * 16 + kOffY[b];
    } else {
      plane = (b == 4) ? frame.u() : frame.v();
      stride = frame.strideC;
      baseX = mbX * 8;
      baseY = mbY * 8;
    }
    for (int y = 0; y < 8; y++) {
      uint8_t* dstRow = plane + (size_t)(baseY + y) * stride + baseX;
      const int32_t* srcRow = pixels + y * 8;
      for (int x = 0; x < 8; x++) dstRow[x] = clip255(srcRow[x]);
    }
  }
  return true;
}

/**
 * Adds a coded_block_pattern-selected MPEG-2 inter residual onto an
 * already motion-compensated macroblock, same placement/accumulation as
 * addInterResidual() in mpg_macroblock.h but with the MPEG-2 block rules.
 */
template <typename Allocator>
inline bool mpeg2AddInterResidual(BitReader& br, Frame<Allocator>& frame, int mbX, int mbY,
                                  const SequenceInfo& seq, const Mpeg2PictureExtension& pic,
                                  int qscale, int cbpPattern) {
  static const int kOffX[6] = {0, 8, 0, 8, 0, 0};
  static const int kOffY[6] = {0, 0, 8, 8, 0, 0};

  int32_t coef[64];
  int32_t residual[64];
  for (int b = 0; b < 6; b++) {
    if (!(cbpPattern & (1 << (5 - b)))) continue;
    if (!mpeg2DecodeInterBlock(br, pic, seq.nonIntraMatrix, qscale, coef)) return false;
    idct8x8(coef, residual);

    uint8_t* plane;
    int stride, baseX, baseY;
    if (b < 4) {
      plane = frame.y();
      stride = frame.strideY;
      baseX = mbX * 16 + kOffX[b];
      baseY = mbY * 16 + kOffY[b];
    } else {
      plane = (b == 4) ? frame.u() : frame.v();
      stride = frame.strideC;
      baseX = mbX * 8;
      baseY = mbY * 8;
    }
    for (int y = 0; y < 8; y++) {
      uint8_t* dstRow = plane + (size_t)(baseY + y) * stride + baseX;
      const int32_t* srcRow = residual + y * 8;
      for (int x = 0; x < 8; x++) {
        dstRow[x] = clip255((int32_t)dstRow[x] + srcRow[x]);
      }
    }
  }
  return true;
}

/**
 * Decodes one MPEG-2 P-picture macroblock. Structurally the same as
 * decodePMacroblock() (same Table B.2 P rows, same prediction/residual
 * sequencing) except: the motion component uses the extension's
 * per-axis forward f_code (pic.fCode[0][0]/[0][1]); MPEG-2 frame pictures
 * are always half-pel (the picture_header full_pel bit is legacy and is
 * cleared by the picture_coding_extension); the quantizer code is mapped
 * through pic.qScaleType; and the DC predictors reset to the
 * precision-scaled base after an inter macroblock.
 */
template <typename Allocator>
inline bool mpeg2DecodePMacroblock(BitReader& br, Frame<Allocator>& frame,
                                   const Frame<Allocator>& ref, int mbX, int mbY,
                                   int32_t lastDc[3], int32_t lastMv[2], int32_t curMv[2],
                                   const SequenceInfo& seq, const Mpeg2PictureExtension& pic,
                                   int* qscale) {
  MbTypeP mt = decodeMbTypeP(br);
  if (mt.error) return false;
  if (mt.quant) {
    int code = (int)br.u(5);
    if (code == 0) return false;
    *qscale = mpeg2MapQscale(code, pic.qScaleType);
  }

  const int dcBase = 128 << pic.intraDcPrecision;

  if (mt.intra) {
    lastMv[0] = lastMv[1] = 0;  // intra breaks the motion predictor chain
    return mpeg2DecodeIntraMacroblock(br, frame, mbX, mbY, lastDc, seq, pic, *qscale);
  }

  int mvX, mvY;
  if (mt.zeroMv) {
    lastMv[0] = lastMv[1] = 0;
    mvX = mvY = 0;
  } else {
    MotionResult rx = decodeMotionComponent(br, pic.fCode[0][0], lastMv[0]);
    if (rx.error) return false;
    lastMv[0] = rx.value;
    MotionResult ry = decodeMotionComponent(br, pic.fCode[0][1], lastMv[1]);
    if (ry.error) return false;
    lastMv[1] = ry.value;
    mvX = rx.value;
    mvY = ry.value;
  }
  curMv[0] = mvX;
  curMv[1] = mvY;
  /*
   * An inter macroblock breaks the intra DC chain; the next intra
   * macroblock starts from this picture's precision-scaled DC predictor
   * base (the MPEG-2 analogue of the MPEG-1 path's reset to 128).
   */
  lastDc[0] = lastDc[1] = lastDc[2] = dcBase;

  predictMacroblock(ref, frame, mbX, mbY, mvX, mvY);

  if (mt.hasCbp) {
    CbpResult cbp = decodeCodedBlockPattern(br);
    if (cbp.error) return false;
    if (!mpeg2AddInterResidual(br, frame, mbX, mbY, seq, pic, *qscale, cbp.pattern)) return false;
  }
  return true;
}

/**
 * Decodes one MPEG-2 B-picture macroblock - the B counterpart of
 * mpeg2DecodePMacroblock(): independent forward/backward per-axis f_codes
 * (pic.fCode[0][*] / pic.fCode[1][*]), half-pel frame prediction only,
 * precision-aware DC reset, and the same forward/backward/bidirectional
 * prediction composition as decodeBMacroblock().
 */
template <typename Allocator>
inline bool mpeg2DecodeBMacroblock(BitReader& br, Frame<Allocator>& frame,
                                   const Frame<Allocator>& refPast, const Frame<Allocator>& refFuture,
                                   int mbX, int mbY, int32_t lastDc[3], int32_t lastMvFwd[2],
                                   int32_t lastMvBack[2], int32_t curMvFwd[2], int32_t curMvBack[2],
                                   bool* curHasForward, bool* curHasBackward, bool* outWasIntra,
                                   const SequenceInfo& seq, const Mpeg2PictureExtension& pic,
                                   int* qscale) {
  MbTypeB mt = decodeMbTypeB(br);
  if (mt.error) return false;
  *outWasIntra = mt.intra;
  if (mt.quant) {
    int code = (int)br.u(5);
    if (code == 0) return false;
    *qscale = mpeg2MapQscale(code, pic.qScaleType);
  }

  const int dcBase = 128 << pic.intraDcPrecision;

  if (mt.intra) {
    lastMvFwd[0] = lastMvFwd[1] = 0;
    lastMvBack[0] = lastMvBack[1] = 0;
    return mpeg2DecodeIntraMacroblock(br, frame, mbX, mbY, lastDc, seq, pic, *qscale);
  }

  if (mt.hasForward) {
    MotionResult rx = decodeMotionComponent(br, pic.fCode[0][0], lastMvFwd[0]);
    if (rx.error) return false;
    lastMvFwd[0] = rx.value;
    MotionResult ry = decodeMotionComponent(br, pic.fCode[0][1], lastMvFwd[1]);
    if (ry.error) return false;
    lastMvFwd[1] = ry.value;
    curMvFwd[0] = rx.value;
    curMvFwd[1] = ry.value;
  }
  if (mt.hasBackward) {
    MotionResult rx = decodeMotionComponent(br, pic.fCode[1][0], lastMvBack[0]);
    if (rx.error) return false;
    lastMvBack[0] = rx.value;
    MotionResult ry = decodeMotionComponent(br, pic.fCode[1][1], lastMvBack[1]);
    if (ry.error) return false;
    lastMvBack[1] = ry.value;
    curMvBack[0] = rx.value;
    curMvBack[1] = ry.value;
  }
  *curHasForward = mt.hasForward;
  *curHasBackward = mt.hasBackward;
  lastDc[0] = lastDc[1] = lastDc[2] = dcBase;

  predictMacroblockBi(mt.hasForward ? &refPast : nullptr, mt.hasBackward ? &refFuture : nullptr,
                      frame, mbX, mbY, curMvFwd[0], curMvFwd[1], curMvBack[0], curMvBack[1]);

  if (mt.hasCbp) {
    CbpResult cbp = decodeCodedBlockPattern(br);
    if (cbp.error) return false;
    if (!mpeg2AddInterResidual(br, frame, mbX, mbY, seq, pic, *qscale, cbp.pattern)) return false;
  }
  return true;
}

/**
 * MPEG-2 I-picture slice driver - same address-increment walk as
 * Decoder::decodeSliceIntra() (nonzero increments are illegal in an I
 * slice) but with the MPEG-2 slice preamble qscale mapping and the
 * precision-scaled DC predictors reset per slice.
 */
template <typename Allocator>
inline bool mpeg2DecodeSliceI(const uint8_t* data, size_t size, int mbY, const SequenceInfo& seq,
                              const Mpeg2PictureExtension& pic, Frame<Allocator>& frame) {
  BitReader br(data, size);
  int qcode = (int)br.u(5);
  if (qcode == 0) return false;
  int qscale = mpeg2MapQscale(qcode, pic.qScaleType);
  while (br.flag()) br.skipBits(8);  // extra_bit_slice / extra_information_slice
  if (br.error()) return false;

  const int dcBase = 128 << pic.intraDcPrecision;
  int32_t lastDc[3] = {dcBase, dcBase, dcBase};
  int mbWidth = (int)seq.mbWidth;
  int mbHeight = (int)seq.mbHeight;

  MbAddrIncrement first = decodeMbAddrIncrement(br);
  if (first.error || first.endOfSlice) return false;
  int mbX = first.value;
  if (mbX >= mbWidth) return false;

  for (bool isFirst = true;; isFirst = false) {
    if (!isFirst) {
      MbAddrIncrement r = decodeMbAddrIncrement(br);
      if (r.error || r.endOfSlice) break;
      if (r.value != 0) return false;  // any skip is illegal in an I-picture
      mbX++;
      if (mbX >= mbWidth) {
        mbX = 0;
        mbY++;
        if (mbY >= mbHeight) return false;
      }
    }

    MbTypeIntra mt = decodeMbTypeIntra(br);
    if (mt.error) return false;
    if (mt.quant) {
      int code = (int)br.u(5);
      if (code == 0) return false;
      qscale = mpeg2MapQscale(code, pic.qScaleType);
    }
    if (!mpeg2DecodeIntraMacroblock(br, frame, mbX, mbY, lastDc, seq, pic, qscale)) return false;
  }
  return true;
}

/**
 * MPEG-2 P-picture slice driver - same skip-run handling as
 * Decoder::decodeSliceP(): a nonzero macroblock_address_increment is a run
 * of skipped MBs motion-compensated from the picture-persistent
 * curMv (the last real inter MB's vector, (0,0) at picture start).
 */
template <typename Allocator>
inline bool mpeg2DecodeSliceP(const uint8_t* data, size_t size, int mbY, const SequenceInfo& seq,
                              const Mpeg2PictureExtension& pic, Frame<Allocator>& frame,
                              const Frame<Allocator>& ref, int32_t curMv[2]) {
  BitReader br(data, size);
  int qcode = (int)br.u(5);
  if (qcode == 0) return false;
  int qscale = mpeg2MapQscale(qcode, pic.qScaleType);
  while (br.flag()) br.skipBits(8);
  if (br.error()) return false;

  const int dcBase = 128 << pic.intraDcPrecision;
  int32_t lastDc[3] = {dcBase, dcBase, dcBase};
  int32_t lastMv[2] = {0, 0};
  int mbWidth = (int)seq.mbWidth;
  int mbHeight = (int)seq.mbHeight;

  MbAddrIncrement first = decodeMbAddrIncrement(br);
  if (first.error || first.endOfSlice) return false;
  int mbX = first.value;
  if (mbX >= mbWidth) return false;

  for (bool isFirst = true;; isFirst = false) {
    if (!isFirst) {
      MbAddrIncrement r = decodeMbAddrIncrement(br);
      if (r.error || r.endOfSlice) break;
      for (int s = 0; s < r.value; s++) {
        mbX++;
        if (mbX >= mbWidth) {
          mbX = 0;
          mbY++;
          if (mbY >= mbHeight) return false;
        }
        predictMacroblock(ref, frame, mbX, mbY, curMv[0], curMv[1]);
      }
      mbX++;
      if (mbX >= mbWidth) {
        mbX = 0;
        mbY++;
        if (mbY >= mbHeight) return false;
      }
    }

    if (!mpeg2DecodePMacroblock(br, frame, ref, mbX, mbY, lastDc, lastMv, curMv, seq, pic, &qscale))
      return false;
  }
  return true;
}

/**
 * MPEG-2 B-picture slice driver - same generalized two-direction skip
 * inheritance as Decoder::decodeSliceB(): a skip reuses the previous real
 * MB's entire prediction mode and vectors (curHasForward/Backward +
 * curMvBFwd/Back), and a skip immediately after an intra MB is rejected.
 */
template <typename Allocator>
inline bool mpeg2DecodeSliceB(const uint8_t* data, size_t size, int mbY, const SequenceInfo& seq,
                              const Mpeg2PictureExtension& pic, Frame<Allocator>& frame,
                              const Frame<Allocator>& refPast, const Frame<Allocator>& refFuture,
                              int32_t curMvFwd[2], int32_t curMvBack[2], bool* curHasForward,
                              bool* curHasBackward, bool* prevWasIntra) {
  BitReader br(data, size);
  int qcode = (int)br.u(5);
  if (qcode == 0) return false;
  int qscale = mpeg2MapQscale(qcode, pic.qScaleType);
  while (br.flag()) br.skipBits(8);
  if (br.error()) return false;

  const int dcBase = 128 << pic.intraDcPrecision;
  int32_t lastDc[3] = {dcBase, dcBase, dcBase};
  int32_t lastMvFwd[2] = {0, 0};
  int32_t lastMvBack[2] = {0, 0};
  int mbWidth = (int)seq.mbWidth;
  int mbHeight = (int)seq.mbHeight;

  MbAddrIncrement first = decodeMbAddrIncrement(br);
  if (first.error || first.endOfSlice) return false;
  int mbX = first.value;
  if (mbX >= mbWidth) return false;

  for (bool isFirst = true;; isFirst = false) {
    if (!isFirst) {
      MbAddrIncrement r = decodeMbAddrIncrement(br);
      if (r.error || r.endOfSlice) break;
      for (int s = 0; s < r.value; s++) {
        if (*prevWasIntra) return false;  // "skip with previntra" - nothing valid to inherit
        if (!*curHasForward && !*curHasBackward) return false;
        mbX++;
        if (mbX >= mbWidth) {
          mbX = 0;
          mbY++;
          if (mbY >= mbHeight) return false;
        }
        predictMacroblockBi(*curHasForward ? &refPast : nullptr,
                            *curHasBackward ? &refFuture : nullptr, frame, mbX, mbY, curMvFwd[0],
                            curMvFwd[1], curMvBack[0], curMvBack[1]);
      }
      mbX++;
      if (mbX >= mbWidth) {
        mbX = 0;
        mbY++;
        if (mbY >= mbHeight) return false;
      }
    }

    bool wasIntra = false;
    if (!mpeg2DecodeBMacroblock(br, frame, refPast, refFuture, mbX, mbY, lastDc, lastMvFwd,
                                lastMvBack, curMvFwd, curMvBack, curHasForward, curHasBackward,
                                &wasIntra, seq, pic, &qscale))
      return false;
    *prevWasIntra = wasIntra;
  }
  return true;
}

}  // namespace tinympg
