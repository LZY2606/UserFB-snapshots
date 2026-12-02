#pragma once
#include <stdint.h>
#include "../common/Logger.h"
#include "h264_bitreader.h"
#include "h264_config.h"
#include "h264_nal.h"
#include "h264_sps_pps.h"

/*
 * Header-only: slice_header() parsing, spec clause 7.3.3. Only I and P
 * slices are supported (B/SP/SI are flagged unsupported). Up to
 * H264_MAX_REF_FRAMES reference pictures are supported (see
 * h264_config.h/Decoder::setMaxRefFrames()), with the *default* reference
 * picture list construction (clause 8.2.4.2), the *short-term*
 * ref_pic_list_modification() reordering (clause 8.2.4.3.1, modification
 * idc 0/1) and *sliding window* reference marking (clause 8.2.5.3).
 * Long-term list modification (idc 2) and adaptive_ref_pic_marking_mode
 * (MMCO-based marking) are both fully parsed (to keep the bitstream in sync
 * for the fields that follow) but flagged unsupported if actually present,
 * rather than implementing their full semantics.
 */

namespace tinyh264 {

/**
 * slice_type % 5 (clause 7.4.3, Table 7-6): the wire value can also be
 * offset by +5 to additionally signal "all other slices in this picture
 * have the same type" (handled by taking `% 5` when parsing, see
 * SliceHeader::sliceType). Only kSliceI and kSliceP are actually
 * supported - B/SP/SI slices are parsed far enough to flag
 * SliceHeader::unsupported but never decoded.
 */
enum SliceTypeBase {
  kSliceP = 0,
  kSliceB = 1,
  kSliceI = 2,
  kSliceSP = 3,
  kSliceSI = 4,
};

/**
 * One ref_pic_list_modification() operation for list 0 (clause 7.3.3.1).
 * `idc` is modification_of_pic_nums_idc: 0/1 = short-term picture-number
 * delta (diffPicNumMinus1 carries abs_diff_pic_num_minus1), 2 = long-term
 * (longTermPicNum carries long_term_pic_num), 3 = end of the loop (never
 * stored). The decoder applies idc 0/1 per clause 8.2.4.3.1 when building the
 * slice's per-slice RefPicList0; idc 2 is parsed and then flags the whole
 * slice unsupported (long-term references are out of scope).
 */
struct RefPicListModOp {
  uint32_t idc = 3;
  uint32_t diffPicNumMinus1 = 0;  ///< abs_diff_pic_num_minus1 (idc 0/1)
  uint32_t longTermPicNum = 0;     ///< long_term_pic_num (idc 2)
};

/// Max modification operations recorded from one slice header (the parser's
/// runaway guard is the same bound; real streams emit at most the active
/// reference count + a couple of ops).
static constexpr int kMaxRefListModOps = 64;

/**
 * Parsed slice_header() (clause 7.3.3) plus the fields it computes with
 * help from the active SPS/PPS (e.g. sliceQp). Fully re-parsed for every
 * slice NAL - nothing here is cached across slices/pictures.
 */
struct SliceHeader {
  bool valid = false;
  bool unsupported = false;

  uint32_t firstMbInSlice = 0;
  uint32_t sliceTypeRaw = 0;
  uint8_t sliceType = 0;  // sliceTypeRaw % 5, one of SliceTypeBase
  uint32_t ppsId = 0;
  uint32_t frameNum = 0;
  bool isIdr = false;
  uint32_t idrPicId = 0;

  uint32_t picOrderCntLsb = 0;
  int32_t deltaPicOrderCntBottom = 0;
  int32_t deltaPicOrderCnt[2] = {0, 0};

  uint32_t redundantPicCnt = 0;

  bool numRefIdxActiveOverrideFlag = false;
  uint32_t numRefIdxL0ActiveMinus1 = 0;  // effective value filled below

  bool refPicListModificationFlagL0 = false;
  /// Parsed L0 modification operations in wire order (excludes the idc==3
  /// terminator); applied per slice by Decoder::buildModifiedRefListL0().
  RefPicListModOp refL0Mods[kMaxRefListModOps] = {};
  int refL0ModCount = 0;
  /// Set when an L0 modification uses idc 2 (long-term) or an unknown idc -
  /// the syntax is consumed but the slice is reported unsupported.
  bool refL0ModUsesLongTerm = false;

  bool noOutputOfPriorPicsFlag = false;
  bool longTermReferenceFlag = false;
  bool adaptiveRefPicMarkingModeFlag = false;
  bool memoryManagementControlOp5 = false;  // MMCO 5 seen (resets POC/frame_num)

  int32_t sliceQpDelta = 0;
  int32_t sliceQp = 0;  // derived: pps.picInitQpMinus26 + 26 + sliceQpDelta

  uint32_t disableDeblockingFilterIdc = 0;
  int32_t sliceAlphaC0OffsetDiv2 = 0;
  int32_t sliceBetaOffsetDiv2 = 0;
};

/**
 * Consumes ref_pic_list_modification() (clause 7.3.3.1) for list 0 only
 * (no B-slice list 1, since B-slices are unsupported). Every operation is
 * recorded into `sh->refL0Mods` so Decoder::buildModifiedRefListL0() can
 * apply the supported idc 0/1 short-term reordering (clause 8.2.4.3.1).
 * idc 2 (long_term_pic_num) is parsed and recorded but flags
 * `refL0ModUsesLongTerm`; idc 3 ends the loop. Returns false on a
 * bitstream error or a runaway/overlong loop.
 */
inline bool parseRefPicListModificationL0(BitReader& br, SliceHeader* sh) {
  sh->refPicListModificationFlagL0 = br.flag();
  if (sh->refPicListModificationFlagL0) {
    uint32_t idc;
    int guard = 0;
    do {
      idc = br.ue();
      RefPicListModOp op;
      op.idc = idc;
      if (idc == 0 || idc == 1) {
        op.diffPicNumMinus1 = br.ue();  // abs_diff_pic_num_minus1
      } else if (idc == 2) {
        op.longTermPicNum = br.ue();  // long_term_pic_num
        sh->refL0ModUsesLongTerm = true;
      } else if (idc == 3) {
        break;  // end of modification loop
      } else {
        /*
         * Reserved/illegal idc: the syntax table defines no payload for
         * it, and a conformant stream never emits one. Record it so the
         * caller reports the slice unsupported rather than mis-applying it.
         */
        sh->refL0ModUsesLongTerm = true;
      }
      if (sh->refL0ModCount >= kMaxRefListModOps) {
        H264LOG.error("parseRefPicListModificationL0: too many modification operations");
        return false;
      }
      sh->refL0Mods[sh->refL0ModCount++] = op;
      if (br.error() || ++guard > kMaxRefListModOps) {
        H264LOG.error("parseRefPicListModificationL0: bitstream error or runaway loop");
        return false;
      }
    } while (true);
  }
  return true;
}

/**
 * Consumes dec_ref_pic_marking() (clause 7.3.3.3). `sh->isIdr` selects the
 * IDR vs. non-IDR syntax. Adaptive (MMCO-based) reference marking isn't
 * implemented - only the *default sliding window* process (clause
 * 8.2.5.3) is (see Decoder::decodeSlice()) - so the individual MMCO
 * operations are parsed (to stay in sync with the bitstream) but
 * discarded; parseSliceHeader() flags `adaptiveRefPicMarkingModeFlag ==
 * true` as unsupported. The one exception recorded here regardless is
 * whether MMCO op 5 ("reset frame numbering") appeared
 * (SliceHeader::memoryManagementControlOp5); currently unused by the
 * decoder (picture order count isn't tracked), kept parsed/flagged for
 * forward compatibility. Returns false on a bitstream error.
 */
inline bool parseDecRefPicMarking(BitReader& br, SliceHeader* sh) {
  if (sh->isIdr) {
    sh->noOutputOfPriorPicsFlag = br.flag();
    sh->longTermReferenceFlag = br.flag();
    return !br.error();
  }
  sh->adaptiveRefPicMarkingModeFlag = br.flag();
  if (!sh->adaptiveRefPicMarkingModeFlag) return !br.error();

  uint32_t op;
  int guard = 0;
  do {
    op = br.ue();
    switch (op) {
      case 1: br.ue(); break;                 // difference_of_pic_nums_minus1
      case 2: br.ue(); break;                 // long_term_pic_num
      case 3: br.ue(); br.ue(); break;        // diff_of_pic_nums_minus1, long_term_frame_idx
      case 4: br.ue(); break;                 // max_long_term_frame_idx_plus1
      case 5: sh->memoryManagementControlOp5 = true; break;
      case 6: br.ue(); break;                 // long_term_frame_idx
      default: break;                         // 0 = end of loop
    }
    if (br.error() || ++guard > 64) {
      H264LOG.error("parseDecRefPicMarking: bitstream error or runaway loop");
      return false;
    }
  } while (op != 0);
  return true;
}

/**
 * Parses slice_header() (clause 7.3.3) from `br` into `sh`, given the
 * already-decoded `nal` header and the SPS/PPS the slice's pic_parameter_
 * set_id refers to (looked up by the caller before calling this - the
 * slice's own ppsId is re-read here for completeness but not used to
 * look anything up). Sets `sh->unsupported` (returning true, not false)
 * for any recognized-but-unimplemented feature (B/SP/SI slice types,
 * weighted prediction, long-term ref list modification, adaptive
 * reference marking, etc.) so the caller can skip the picture cleanly;
 * short-term ref_pic_list_modification() (idc 0/1) is parsed into
 * sh->refL0Mods and applied by the decoder. Returns false only on an
 * actual bitstream/syntax error (ran out of data mid-parse). The active
 * reference count is validated by the caller against the runtime-
 * configurable maxRefFrames (Decoder::decodeSlice()), not here - this
 * function only parses the bitstream.
 */
inline bool parseSliceHeader(BitReader& br, const NalUnit& nal, const Sps& sps,
                              const Pps& pps, SliceHeader* sh) {
  *sh = SliceHeader();
  sh->isIdr = (nal.type == kNalSliceIdr);

  sh->firstMbInSlice = br.ue();
  sh->sliceTypeRaw = br.ue();
  sh->sliceType = (uint8_t)(sh->sliceTypeRaw % 5);
  sh->ppsId = br.ue();

  uint32_t frameNumBits = sps.log2MaxFrameNumMinus4 + 4;
  sh->frameNum = br.u((int)frameNumBits);

  /*
   * field_pic_flag / bottom_field_flag are never present: parseSps() already
   * flags frame_mbs_only_flag == 0 streams as unsupported before we get here.
   */

  if (sh->isIdr) {
    sh->idrPicId = br.ue();
  }

  if (sps.picOrderCntType == 0) {
    uint32_t pocLsbBits = sps.log2MaxPicOrderCntLsbMinus4 + 4;
    sh->picOrderCntLsb = br.u((int)pocLsbBits);
    if (pps.bottomFieldPicOrderInFramePresentFlag) {
      sh->deltaPicOrderCntBottom = br.se();
    }
  } else if (sps.picOrderCntType == 1 && !sps.deltaPicOrderAlwaysZeroFlag) {
    sh->deltaPicOrderCnt[0] = br.se();
    if (pps.bottomFieldPicOrderInFramePresentFlag) {
      sh->deltaPicOrderCnt[1] = br.se();
    }
  }

  if (pps.redundantPicCntPresentFlag) {
    sh->redundantPicCnt = br.ue();
  }

  if (sh->sliceType != kSliceI && sh->sliceType != kSliceSI) {
    sh->numRefIdxActiveOverrideFlag = br.flag();
    if (sh->numRefIdxActiveOverrideFlag) {
      sh->numRefIdxL0ActiveMinus1 = br.ue();
    } else {
      sh->numRefIdxL0ActiveMinus1 = pps.numRefIdxL0DefaultActiveMinus1;
    }
  }

  if (sh->sliceType != kSliceI && sh->sliceType != kSliceSI) {
    if (!parseRefPicListModificationL0(br, sh)) {
      sh->unsupported = true;
      return true;
    }
    if (sh->refPicListModificationFlagL0 && sh->refL0ModUsesLongTerm) {
      /*
       * Long-term list modification (idc 2) or a reserved idc: the
       * syntax above was consumed (and the ops recorded) to stay in sync
       * with the bitstream, but long-term references aren't implemented -
       * the slice is rejected as unsupported. The supported idc 0/1
       * short-term reordering is applied per slice by
       * Decoder::buildModifiedRefListL0() (clause 8.2.4.3.1).
       */
      H264LOG.warn(
          "parseSliceHeader: long-term/unsupported ref list modification idc present");
      sh->unsupported = true;
      return true;
    }
  }

  if (pps.weightedPredFlag &&
      (sh->sliceType == kSliceP || sh->sliceType == kSliceSP)) {
    /*
     * Explicit weighted prediction is a Main/High-profile feature; a
     * Baseline-conformant encoder never sets weighted_pred_flag. Rather
     * than implement pred_weight_table() parsing for a syntax element we
     * can't apply anyway, flag the slice unsupported now.
     */
    H264LOG.warn("parseSliceHeader: weighted prediction not supported");
    sh->unsupported = true;
    return true;
  }

  if (nal.refIdc != 0) {
    if (!parseDecRefPicMarking(br, sh)) {
      sh->unsupported = true;
      return true;
    }
    if (sh->adaptiveRefPicMarkingModeFlag) {
      /*
       * Adaptive (MMCO-based) reference marking: parsed above (to stay in
       * sync with the bitstream) but not implemented - only the default
       * sliding window process is (see parseDecRefPicMarking()'s comment
       * and Decoder::decodeSlice()).
       */
      H264LOG.warn("parseSliceHeader: adaptive (MMCO-based) reference marking not supported");
      sh->unsupported = true;
      return true;
    }
  }

  // entropy_coding_mode_flag is guaranteed false (CAVLC) by parsePps().
  sh->sliceQpDelta = br.se();
  sh->sliceQp = pps.picInitQpMinus26 + 26 + sh->sliceQpDelta;

  if (pps.deblockingFilterControlPresentFlag) {
    sh->disableDeblockingFilterIdc = br.ue();
    if (sh->disableDeblockingFilterIdc != 1) {
      sh->sliceAlphaC0OffsetDiv2 = br.se();
      sh->sliceBetaOffsetDiv2 = br.se();
    }
  }

  // pps.numSliceGroupsMinus1 > 0 (FMO) is already rejected in parsePps().

  if (br.error()) {
    H264LOG.error("parseSliceHeader: bitstream error/truncation");
    sh->unsupported = true;
    return true;
  }

  if (sh->sliceType != kSliceI && sh->sliceType != kSliceP) {
    H264LOG.warn("parseSliceHeader: slice_type=%u (B/SP/SI) not supported", sh->sliceTypeRaw);
    sh->unsupported = true;  // B / SP / SI not supported
    return true;
  }

  sh->valid = true;
  return true;
}

}  // namespace tinyh264
