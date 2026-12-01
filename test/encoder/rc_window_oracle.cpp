/*!
 * \file rc_window_oracle.cpp
 *
 * Independent ledger implementation plus read-only observation points for the
 * rate-control window regression. Expectations are computed from the window
 * semantics and rounding rules; production window/skip/settlement functions are
 * only ever driven by the test cases, never used to derive expected values.
 */
#include "rc_window_oracle.h"

#include <cstring>

// Read-only access to the concrete encoder and its internal context. The
// keyword swap is local to this translation unit and is not part of any
// production build target.
#define private public
#include "welsEncoderExt.h"
#include "rc.h"
#undef private

namespace rcwindow {

int64_t DivRound (int64_t x, int64_t y) {
  // Mirrors the half-denominator rounding used per frame in production,
  // expressed directly for the 64-bit ledger values (y is always positive).
  return (x + y / 2) / y;
}

int64_t Max64 (int64_t a, int64_t b) {
  return a > b ? a : b;
}

void ReportMismatch (const char* group, long long timestamp_ms, int did,
                     const char* field, int64_t expected, int64_t actual) {
  std::fprintf (stderr,
                "RC_MISMATCH group=%s ts=%lld did=%d field=%s expected=%lld actual=%lld\n",
                group, static_cast<long long> (timestamp_ms), did, field,
                static_cast<long long> (expected), static_cast<long long> (actual));
}

LayerLedger& WindowOracle::MutableLedger (int did) {
  for (size_t i = 0; i < layers_.size(); ++i) {
    if (layers_[i].did == did)
      return layers_[i];
  }
  LayerLedger fresh;
  std::memset (&fresh, 0, sizeof (fresh));
  fresh.did = did;
  layers_.push_back (fresh);
  return layers_.back();
}

int WindowOracle::IndexOf (int did) const {
  for (size_t i = 0; i < layers_.size(); ++i) {
    if (layers_[i].did == did)
      return static_cast<int> (i);
  }
  return -1;
}

void WindowOracle::Configure (int spatial_num, bool simulcast, bool frame_skip_enabled) {
  spatial_num_ = spatial_num;
  simulcast_ = simulcast;
  frame_skip_enabled_ = frame_skip_enabled;
  layers_.clear();
  refresh_ = false;
  shift_reset_ = false;
  start_ts_ = current_ts_ = 0;
  interval_ = interval_shift_ = 0;
}

void WindowOracle::AddLayer (int did, int32_t bits_per_frame, int32_t max_bits_per_frame,
                             int32_t buffer_size_skip, int32_t max_spatial_bitrate) {
  LayerLedger& l = MutableLedger (did);
  l.bits_per_frame = bits_per_frame;
  l.max_bits_per_frame = max_bits_per_frame;
  l.buffer_size_skip = buffer_size_skip;
  l.max_spatial_bitrate = max_spatial_bitrate;
  l.target_fullness = 0;
  l.max_fullness[kEvenWindow] = l.max_fullness[kOddWindow] = 0;
  l.need_shift_check[kEvenWindow] = l.need_shift_check[kOddWindow] = false;
  l.remaining_bits = 0;
  l.pred_frame_bit = 0;
  l.frame_dq_bits = 0;
  l.continual_skip = 0;
  l.total_skip = 0;
  l.vgop_skip = 0;
  l.skip_flag = false;
}

void WindowOracle::WindowEvent (long long timestamp_ms) {
  if (refresh_) {
    current_ts_ = timestamp_ms;
  } else {
    // First event opens the first window and zeroes every ledger.
    current_ts_ = start_ts_ = timestamp_ms;
    refresh_ = true;
    for (size_t i = 0; i < layers_.size(); ++i) {
      layers_[i].target_fullness = 0;
      layers_[i].max_fullness[kOddWindow] = 0;
      layers_[i].max_fullness[kEvenWindow] = 0;
      layers_[i].need_shift_check[kOddWindow] = false;
      layers_[i].need_shift_check[kEvenWindow] = false;
    }
  }

  interval_ = static_cast<int32_t> (current_ts_ - start_ts_);

  // Half-period boundary: the odd (shifted) window closes and its overflow is
  // converted into a compensation flag for the even window.
  if (interval_ >= kHalfWindowMs && !shift_reset_) {
    shift_reset_ = true;
    for (size_t i = 0; i < layers_.size(); ++i) {
      LayerLedger& l = layers_[i];
      l.need_shift_check[kEvenWindow] =
        (l.max_fullness[kOddWindow] > 0 && l.max_fullness[kOddWindow] != l.max_fullness[kEvenWindow]);
      l.max_fullness[kOddWindow] = 0;
    }
  }

  interval_shift_ = (interval_ >= kHalfWindowMs)
                    ? interval_ - kHalfWindowMs
                    : interval_ + kHalfWindowMs;

  // Full-period boundary: the even window closes and its overflow arms the odd
  // compensation flag for the next staggered cycle.
  if (interval_ >= kWindowMs || interval_ == 0) {
    start_ts_ = current_ts_;
    interval_ = 0;
    shift_reset_ = false;
    for (size_t i = 0; i < layers_.size(); ++i) {
      LayerLedger& l = layers_[i];
      l.need_shift_check[kOddWindow] = (l.max_fullness[kEvenWindow] > 0);
      l.max_fullness[kEvenWindow] = 0;
    }
  }
}

void WindowOracle::EncodedIncome (int did, int32_t frame_dq_bits) {
  LayerLedger& l = MutableLedger (did);
  l.frame_dq_bits = frame_dq_bits;
  // Every encoded frame earns its real cost against the target allowance and
  // against each of the two staggered peak allowances.
  l.target_fullness += static_cast<int64_t> (frame_dq_bits) - l.bits_per_frame;
  l.max_fullness[kEvenWindow] += static_cast<int64_t> (frame_dq_bits) - l.max_bits_per_frame;
  l.max_fullness[kOddWindow] += static_cast<int64_t> (frame_dq_bits) - l.max_bits_per_frame;
  // Equal-weight predictor of the next frame's cost.
  l.pred_frame_bit = (l.pred_frame_bit == 0)
                     ? frame_dq_bits
                     : (l.pred_frame_bit + frame_dq_bits) / 2;
}

void WindowOracle::PictureInit (int did) {
  MutableLedger (did).continual_skip = 0;
}

void WindowOracle::MarkFrameSkipped (int did) {
  MutableLedger (did).continual_skip++;
}

void WindowOracle::SkipSettlement (int did) {
  LayerLedger& l = MutableLedger (did);
  // A skipped frame earns one target allowance and one peak allowance per
  // window, but never any encoded cost.
  l.target_fullness = Max64 (0, l.target_fullness - l.bits_per_frame);
  l.max_fullness[kEvenWindow] -= l.max_bits_per_frame;
  l.max_fullness[kOddWindow] -= l.max_bits_per_frame;
  l.remaining_bits += l.bits_per_frame;
  l.total_skip++;
  l.vgop_skip++;
}

void WindowOracle::ObserveAllocation (int did, int32_t remaining_after_allocation) {
  MutableLedger (did).remaining_bits = remaining_after_allocation;
}

void WindowOracle::ObserveVgopReset (int did) {
  // VGOP refills are production allocation decisions; track them as observed
  // events so later settlement deltas stay comparable.
  MutableLedger (did).vgop_skip = 0;
}

void WindowOracle::ObserveInitial (int did, int32_t remaining_bits,
                                   int32_t pred_frame_bit,
                                   int32_t frame_dq_bits) {
  LayerLedger& l = MutableLedger (did);
  l.remaining_bits = remaining_bits;
  l.pred_frame_bit = pred_frame_bit;
  l.frame_dq_bits = frame_dq_bits;
}

bool WindowOracle::PredictLayerSkip (int did) const {
  if (!frame_skip_enabled_)
    return false;
  const LayerLedger& l = layers_[IndexOf (did)];

  const int64_t target_allowance = l.bits_per_frame;
  const int64_t peak_allowance = l.max_bits_per_frame;

  // How many further skips the current target/peak debt would justify.
  const int64_t predicted_target_skips =
    (DivRound (l.target_fullness, target_allowance) + 1) / 2;
  const int64_t predicted_peak_skips =
    (Max64 (DivRound (l.max_fullness[kEvenWindow], peak_allowance), 0) + 1) / 2;

  // Budget still earned by the time the current window and the shifted window
  // reach their 5000ms ends.
  const int64_t available_in_window =
    DivRound (static_cast<int64_t> (kWindowMs - interval_) * l.max_spatial_bitrate, 1000);
  const int64_t available_in_shift_window =
    DivRound (static_cast<int64_t> (kWindowMs - interval_shift_) * l.max_spatial_bitrate, 1000);

  // Reason 1: target virtual buffer over its threshold.
  const bool target_buffer_overflow =
    (l.continual_skip <= predicted_target_skips) &&
    (l.target_fullness > l.buffer_size_skip);

  // Reason 2: current peak budget cannot absorb the predicted frame.
  const bool peak_budget_short =
    (l.continual_skip <= predicted_peak_skips) &&
    (interval_ > kHalfWindowMs) &&
    (l.max_fullness[kEvenWindow] + l.pred_frame_bit - available_in_window > 0);

  // Reason 3: overflow carried out of the previous odd (shifted) window.
  const bool even_window_compensation =
    (interval_ > kHalfWindowMs) && l.need_shift_check[kEvenWindow] &&
    (l.max_fullness[kEvenWindow] + l.pred_frame_bit - available_in_window + peak_allowance > 0);

  // Reason 4: overflow carried out of the previous even (full) window.
  const bool odd_window_compensation =
    (interval_shift_ > kHalfWindowMs) && l.need_shift_check[kOddWindow] &&
    (l.max_fullness[kOddWindow] + l.pred_frame_bit - available_in_shift_window + peak_allowance > 0);

  return target_buffer_overflow || peak_budget_short ||
         even_window_compensation || odd_window_compensation;
}

bool WindowOracle::PredictSvcFrameSkip() const {
  for (size_t i = 0; i < layers_.size(); ++i) {
    if (PredictLayerSkip (layers_[i].did))
      return true;
  }
  return false;
}

const LayerLedger& WindowOracle::Ledger (int did) const {
  return layers_[IndexOf (did)];
}

// ---- read-only observation points -----------------------------------------

WelsEnc::TagWelsEncCtx* ProbeContext (ISVCEncoder* encoder) {
  ::WelsEnc::CWelsH264SVCEncoder* concrete =
    static_cast< ::WelsEnc::CWelsH264SVCEncoder*> (encoder);
  return reinterpret_cast<WelsEnc::TagWelsEncCtx*> (concrete->m_pEncContext);
}

ProductionWindowState ReadWindowState (ISVCEncoder* encoder) {
  WelsEnc::sWelsEncCtx* ctx =
    reinterpret_cast<WelsEnc::sWelsEncCtx*> (ProbeContext (encoder));
  ProductionWindowState s;
  s.interval = ctx->iCheckWindowInterval;
  s.interval_shift = ctx->iCheckWindowIntervalShift;
  s.refresh = ctx->bCheckWindowStatusRefreshFlag;
  s.shift_reset = ctx->bCheckWindowShiftResetFlag;
  s.start_ts = ctx->iCheckWindowStartTs;
  s.current_ts = ctx->iCheckWindowCurrentTs;
  return s;
}

ProductionLayerState ReadLayerState (ISVCEncoder* encoder, int did) {
  WelsEnc::sWelsEncCtx* ctx =
    reinterpret_cast<WelsEnc::sWelsEncCtx*> (ProbeContext (encoder));
  const WelsEnc::SWelsSvcRc& rc = ctx->pWelsSvcRc[did];
  ProductionLayerState s;
  std::memset (&s, 0, sizeof (s));
  s.did = did;
  s.target_fullness = rc.iBufferFullnessSkip;
  s.max_fullness[0] = rc.iBufferMaxBRFullness[0];
  s.max_fullness[1] = rc.iBufferMaxBRFullness[1];
  s.need_shift_check[0] = rc.bNeedShiftWindowCheck[0];
  s.need_shift_check[1] = rc.bNeedShiftWindowCheck[1];
  s.remaining_bits = rc.iRemainingBits;
  s.pred_frame_bit = rc.iPredFrameBit;
  s.frame_dq_bits = rc.iFrameDqBits;
  s.continual_skip = rc.iContinualSkipFrames;
  s.total_skip = rc.iSkipFrameNum;
  s.vgop_skip = rc.iSkipFrameInVGop;
  s.bits_per_frame = rc.iBitsPerFrame;
  s.max_bits_per_frame = rc.iMaxBitsPerFrame;
  s.buffer_size_skip = rc.iBufferSizeSkip;
  s.max_spatial_bitrate = ctx->pSvcParam->sSpatialLayers[did].iMaxSpatialBitrate;
  s.average_qp = rc.iAverageFrameQp;
  s.skip_flag = rc.bSkipFlag;
  return s;
}

int ReadSpatialNum (ISVCEncoder* encoder) {
  WelsEnc::sWelsEncCtx* ctx =
    reinterpret_cast<WelsEnc::sWelsEncCtx*> (ProbeContext (encoder));
  return ctx->pSvcParam->iSpatialLayerNum;
}

bool ReadSimulcast (ISVCEncoder* encoder) {
  WelsEnc::sWelsEncCtx* ctx =
    reinterpret_cast<WelsEnc::sWelsEncCtx*> (ProbeContext (encoder));
  return ctx->pSvcParam->bSimulcastAVC;
}

bool ReadFrameSkipEnabled (ISVCEncoder* encoder) {
  WelsEnc::sWelsEncCtx* ctx =
    reinterpret_cast<WelsEnc::sWelsEncCtx*> (ProbeContext (encoder));
  return ctx->pSvcParam->bEnableFrameSkip;
}

static bool CheckI64 (const char* group, long long ts, int did, const char* field,
                      int64_t expected, int64_t actual) {
  if (expected == actual)
    return true;
  ReportMismatch (group, ts, did, field, expected, actual);
  return false;
}

bool CompareLayerState (const char* group, long long ts,
                        const WindowOracle& oracle, int did,
                        const ProductionLayerState& a) {
  const LayerLedger& e = oracle.Ledger (did);
  bool ok = true;
  ok &= CheckI64 (group, ts, did, "target_fullness", e.target_fullness, a.target_fullness);
  ok &= CheckI64 (group, ts, did, "max_fullness_even", e.max_fullness[0], a.max_fullness[0]);
  ok &= CheckI64 (group, ts, did, "max_fullness_odd", e.max_fullness[1], a.max_fullness[1]);
  ok &= CheckI64 (group, ts, did, "need_shift_even", e.need_shift_check[0], a.need_shift_check[0]);
  ok &= CheckI64 (group, ts, did, "need_shift_odd", e.need_shift_check[1], a.need_shift_check[1]);
  ok &= CheckI64 (group, ts, did, "remaining_bits", e.remaining_bits, a.remaining_bits);
  ok &= CheckI64 (group, ts, did, "pred_frame_bit", e.pred_frame_bit, a.pred_frame_bit);
  ok &= CheckI64 (group, ts, did, "frame_dq_bits", e.frame_dq_bits, a.frame_dq_bits);
  ok &= CheckI64 (group, ts, did, "continual_skip", e.continual_skip, a.continual_skip);
  ok &= CheckI64 (group, ts, did, "total_skip", e.total_skip, a.total_skip);
  ok &= CheckI64 (group, ts, did, "vgop_skip", e.vgop_skip, a.vgop_skip);
  ok &= CheckI64 (group, ts, did, "bits_per_frame", e.bits_per_frame, a.bits_per_frame);
  ok &= CheckI64 (group, ts, did, "max_bits_per_frame", e.max_bits_per_frame, a.max_bits_per_frame);
  ok &= CheckI64 (group, ts, did, "buffer_size_skip", e.buffer_size_skip, a.buffer_size_skip);
  return ok;
}

bool CompareWindowState (const char* group, long long ts,
                         const WindowOracle& oracle,
                         const ProductionWindowState& a) {
  bool ok = true;
  ok &= CheckI64 (group, ts, -1, "window_interval", oracle.Interval(), a.interval);
  ok &= CheckI64 (group, ts, -1, "window_interval_shift", oracle.IntervalShift(), a.interval_shift);
  ok &= CheckI64 (group, ts, -1, "window_refresh", oracle.Refresh(), a.refresh);
  ok &= CheckI64 (group, ts, -1, "window_shift_reset", oracle.ShiftReset(), a.shift_reset);
  ok &= CheckI64 (group, ts, -1, "window_start_ts", oracle.StartTs(), a.start_ts);
  ok &= CheckI64 (group, ts, -1, "window_current_ts", oracle.CurrentTs(), a.current_ts);
  return ok;
}

// ---- Annex-B parsing -------------------------------------------------------

static int StartCodeLength (const unsigned char* p) {
  if (p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 1)
    return 4;
  if (p[0] == 0 && p[1] == 0 && p[2] == 1)
    return 3;
  return 0;
}

FrameParseRecord ParseAccessUnit (const SFrameBSInfo& info) {
  FrameParseRecord out;
  out.timestamp = info.uiTimeStamp;
  out.frame_type = info.eFrameType;
  out.au_bytes = info.iFrameSizeInBytes;
  out.parameter_set_nals = 0;
  out.prefix_nals = 0;
  out.slice_nals = 0;

  int total = 0;
  for (int li = 0; li < info.iLayerNum; ++li) {
    const SLayerBSInfo& sl = info.sLayerInfo[li];
    LayerAuRecord lr;
    lr.did = sl.uiSpatialId;
    lr.temporal_id = sl.uiTemporalId;
    lr.layer_type = sl.uiLayerType;
    lr.frame_type = sl.eFrameType;
    lr.total_bytes = 0;

    const unsigned char* ptr = sl.pBsBuf;
    for (int n = 0; n < sl.iNalCount; ++n) {
      const int nal_len = sl.pNalLengthInByte[n];
      const int sc = StartCodeLength (ptr);
      NalRecord nr;
      nr.byte_length = nal_len;
      nr.nal_type = ptr[sc] & 0x1f;
      // SVC extension NALs carry the dependency id in the third NAL byte.
      if (nr.nal_type == NAL_UNIT_PREFIX || nr.nal_type == NAL_UNIT_CODED_SLICE_EXT)
        nr.did = (ptr[sc + 2] & 0x70) >> 4;
      else
        nr.did = 0;
      lr.nals.push_back (nr);
      lr.total_bytes += nal_len;

      if (nr.nal_type == NAL_UNIT_SPS || nr.nal_type == NAL_UNIT_PPS ||
          nr.nal_type == NAL_UNIT_SUBSET_SPS)
        ++out.parameter_set_nals;
      else if (nr.nal_type == NAL_UNIT_PREFIX)
        ++out.prefix_nals;
      else if (nr.nal_type == NAL_UNIT_CODED_SLICE ||
               nr.nal_type == NAL_UNIT_CODED_SLICE_IDR ||
               nr.nal_type == NAL_UNIT_CODED_SLICE_EXT)
        ++out.slice_nals;

      ptr += nal_len;
    }
    out.layers.push_back (lr);
    total += lr.total_bytes;
  }
  // The AU total must agree with the independently summed layer lengths.
  if (total != out.au_bytes)
    out.au_bytes = -1;
  return out;
}

// ---- deterministic I420 content --------------------------------------------

void FillI420Frame (std::vector<unsigned char>& plane, int width, int height,
                    int frame_index, int complexity_jump_frame) {
  const int y_size = width * height;
  const int chroma = y_size / 4;
  const bool jumped = frame_index >= complexity_jump_frame;
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      // Moving texture plus a static band; the jump adds a second frequency.
      int v = (x * 5 + y * 11 + frame_index * 7) & 0xff;
      v ^= ((x + frame_index) * (y + 3)) & 0x3f;
      if (jumped)
        v = (v * 3 + ((x ^ y) & 0x1f) * 7) & 0xff;
      if (y >= height / 2)
        v = (v + 40) & 0xff;  // static lower band offset
      plane[y * width + x] = static_cast<unsigned char> (v);
    }
  }
  for (int i = 0; i < chroma * 2; ++i) {
    int v = 128 + (((i * 13 + frame_index * 5) ^ (jumped ? 0x5a : 0x11)) & 0x1f) - 16;
    plane[y_size + i] = static_cast<unsigned char> (v & 0xff);
  }
}

// ---- parameter builders ----------------------------------------------------

static void ApplyCommonScope (SEncParamExt& p) {
  p.iUsageType = CAMERA_VIDEO_REAL_TIME;
  p.iRCMode = RC_BITRATE_MODE;
  p.bFixRCOverShoot = true;
  p.iMultipleThreadIdc = 1;
  p.iTemporalLayerNum = 2;
  p.bEnableFrameSkip = true;
  p.iPaddingFlag = 0;
  p.bEnableLongTermReference = false;
  p.bEnableDenoise = false;
  p.bEnableBackgroundDetection = false;
  p.bEnableAdaptiveQuant = false;
  p.bEnableSceneChangeDetect = false;
  p.bEnableSSEI = false;
  p.uiIntraPeriod = 32;
}

static void FillLayer (SSpatialLayerConfig& l, int w, int h, float fps, int br, int max_br) {
  l.iVideoWidth = w;
  l.iVideoHeight = h;
  l.fFrameRate = fps;
  l.iSpatialBitrate = br;
  l.iMaxSpatialBitrate = max_br;
  l.sSliceArgument.uiSliceMode = SM_SINGLE_SLICE;
  l.sSliceArgument.uiSliceNum = 1;
}

void BuildMainSvcParam (SEncParamExt& param, int base_width, int base_height,
                        int enh_width, int enh_height, int base_bitrate,
                        int base_max_bitrate, int enh_bitrate,
                        int enh_max_bitrate, float frame_rate) {
  std::memset (&param, 0, sizeof (param));
  ApplyCommonScope (param);
  param.iSpatialLayerNum = 2;
  param.bSimulcastAVC = false;
  param.bPrefixNalAddingCtrl = false;
  param.iPicWidth = enh_width;
  param.iPicHeight = enh_height;
  param.fMaxFrameRate = frame_rate;
  param.iTargetBitrate = base_bitrate + enh_bitrate;
  param.iMaxBitrate = base_max_bitrate + enh_max_bitrate;
  FillLayer (param.sSpatialLayers[0], base_width, base_height, frame_rate,
             base_bitrate, base_max_bitrate);
  FillLayer (param.sSpatialLayers[1], enh_width, enh_height, frame_rate,
             enh_bitrate, enh_max_bitrate);
}

void BuildSimulcastParam (SEncParamExt& param, int base_width, int base_height,
                          int enh_width, int enh_height, int base_bitrate,
                          int base_max_bitrate, int enh_bitrate,
                          int enh_max_bitrate, float frame_rate) {
  BuildMainSvcParam (param, base_width, base_height, enh_width, enh_height,
                     base_bitrate, base_max_bitrate, enh_bitrate,
                     enh_max_bitrate, frame_rate);
  param.bSimulcastAVC = true;
  param.eSpsPpsIdStrategy = INCREASING_ID;
}

void BuildSingleLayerParam (SEncParamExt& param, int width, int height,
                            int bitrate, int max_bitrate, float frame_rate) {
  std::memset (&param, 0, sizeof (param));
  ApplyCommonScope (param);
  param.iSpatialLayerNum = 1;
  param.iTemporalLayerNum = 1;
  param.bEnableFrameSkip = false;  // compatibility control: no skipping
  param.iPicWidth = width;
  param.iPicHeight = height;
  param.fMaxFrameRate = frame_rate;
  param.iTargetBitrate = bitrate;
  param.iMaxBitrate = max_bitrate;
  FillLayer (param.sSpatialLayers[0], width, height, frame_rate, bitrate, max_bitrate);
}

std::vector<unsigned char> ExtractDependency (const SFrameBSInfo& info, int target_did) {
  std::vector<unsigned char> out;
  out.reserve (info.iFrameSizeInBytes > 0 ? info.iFrameSizeInBytes : 0);
  for (int li = 0; li < info.iLayerNum; ++li) {
    const SLayerBSInfo& sl = info.sLayerInfo[li];
    const unsigned char* ptr = sl.pBsBuf;
    for (int n = 0; n < sl.iNalCount; ++n) {
      const int nal_len = sl.pNalLengthInByte[n];
      const int sc = StartCodeLength (ptr);
      const int nal_type = ptr[sc] & 0x1f;
      int did = 0;
      if (nal_type == NAL_UNIT_PREFIX || nal_type == NAL_UNIT_CODED_SLICE_EXT)
        did = (ptr[sc + 2] & 0x70) >> 4;
      const bool keep =
        (nal_type == NAL_UNIT_PREFIX || nal_type == NAL_UNIT_CODED_SLICE_EXT)
        ? (did == target_did)
        : (nal_type == NAL_UNIT_CODED_SLICE || nal_type == NAL_UNIT_CODED_SLICE_IDR)
          ? (target_did == 0)
          : true;  // parameter sets and other non-VCL NALs are shared
      if (keep)
        out.insert (out.end(), ptr, ptr + nal_len);
      ptr += nal_len;
    }
  }
  return out;
}

}  // namespace rcwindow
