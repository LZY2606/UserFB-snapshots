/*!
 * \file EncUT_RcWindows_task.cpp
 *
 * Regression for the staggered peak-rate windows and the two frame-skip
 * settlement paths (whole SVC group vs. single simulcast layer).
 *
 * The expected numbers always come from rc_window_oracle's independent
 * ledgers; production is only driven through its public functions and public
 * EncodeFrame API. Every intermediate state is compared, so the first
 * deviation is reported with RC_MISMATCH rather than only end sums.
 */
#include "task_support/check.h"

#include <cstring>
#include <vector>

#include "rc_window_oracle.h"

// Internal context access for the direct-driven cases. The keyword swap is
// local to this translation unit and never reaches the production build.
#define private public
#include "welsEncoderExt.h"
#include "rc.h"
#undef private

using namespace rcwindow;

namespace {

const int kWidthBase = 32;
const int kHeightBase = 32;
const int kWidthEnh = 64;
const int kHeightEnh = 64;
const float kFrameRate = 10.0f;

const int kBaseBitrate = 12000;
const int kBaseMaxBitrate = 18000;
const int kEnhBitrate = 24000;
const int kEnhMaxBitrate = 36000;

const char* kGroupWindows = "Windows";
const char* kGroupSettlement = "Settlement";
const char* kGroupStream = "Stream";

struct PictureStorage {
  std::vector<unsigned char> plane;
  SSourcePicture pic;
  PictureStorage (int width, int height) : plane (width * height * 3 / 2) {
    std::memset (&pic, 0, sizeof (pic));
    pic.iColorFormat = videoFormatI420;
    pic.iPicWidth = width;
    pic.iPicHeight = height;
    pic.iStride[0] = width;
    pic.iStride[1] = pic.iStride[2] = width / 2;
    pic.pData[0] = plane.data();
    pic.pData[1] = plane.data() + width * height;
    pic.pData[2] = pic.pData[1] + width * height / 4;
  }
};

class EncoderHarness {
 public:
  EncoderHarness() : encoder (NULL), ctx (NULL) {}

  bool Start (const SEncParamExt& param) {
    if (WelsCreateSVCEncoder (&encoder) != 0 || encoder == NULL)
      return false;
    int level = WELS_LOG_ERROR;
    encoder->SetOption (ENCODER_OPTION_TRACE_LEVEL, &level);
    if (encoder->InitializeExt (&param) != cmResultSuccess)
      return false;
    ctx = reinterpret_cast<sWelsEncCtx*> (ProbeContext (encoder));
    return ctx != NULL && ctx->pWelsSvcRc != NULL;
  }

  ~EncoderHarness() {
    if (encoder) {
      encoder->Uninitialize();
      WelsDestroySVCEncoder (encoder);
    }
  }

  // Encode one real frame so the per-layer RC constants (bits per frame,
  // buffer sizes, spatial index map) exist, then reset only the window/buffer
  // bookkeeping that the direct-driven cases own themselves.
  bool PrimeAndReset (PictureStorage& storage, long long ts) {
    storage.pic.uiTimeStamp = ts;
    SFrameBSInfo info;
    std::memset (&info, 0, sizeof (info));
    if (encoder->EncodeFrame (&storage.pic, &info) != cmResultSuccess)
      return false;
    if (info.eFrameType == videoFrameTypeSkip)
      return false;
    ctx->bCheckWindowStatusRefreshFlag = false;
    ctx->bCheckWindowShiftResetFlag = false;
    ctx->iCheckWindowInterval = 0;
    ctx->iCheckWindowIntervalShift = 0;
    for (int did = 0; did < ctx->pSvcParam->iSpatialLayerNum; ++did) {
      SWelsSvcRc& rc = ctx->pWelsSvcRc[did];
      rc.iBufferFullnessSkip = 0;
      rc.iBufferMaxBRFullness[0] = rc.iBufferMaxBRFullness[1] = 0;
      rc.bNeedShiftWindowCheck[0] = rc.bNeedShiftWindowCheck[1] = false;
      rc.iContinualSkipFrames = 0;
      rc.bSkipFlag = false;
    }
    return true;
  }

  ISVCEncoder* encoder;
  sWelsEncCtx* ctx;
};

void SeedOracleFromProduction (WindowOracle& oracle, const sWelsEncCtx* ctx) {
  const int n = ctx->pSvcParam->iSpatialLayerNum;
  oracle.Configure (n, ctx->pSvcParam->bSimulcastAVC,
                    ctx->pSvcParam->bEnableFrameSkip);
  for (int did = 0; did < n; ++did) {
    const SWelsSvcRc& rc = ctx->pWelsSvcRc[did];
    oracle.AddLayer (did, rc.iBitsPerFrame, rc.iMaxBitsPerFrame,
                     rc.iBufferSizeSkip,
                     ctx->pSvcParam->sSpatialLayers[did].iMaxSpatialBitrate);
    // The priming frame already produced allocation/expenditure values; seed
    // them so the first compared intermediate state cannot drift silently.
    oracle.ObserveInitial (did, rc.iRemainingBits, rc.iPredFrameBit,
                           rc.iFrameDqBits);
  }
}

bool CheckAllLayers (const char* group, long long ts, const EncoderHarness& h,
                     const WindowOracle& oracle) {
  bool ok = true;
  ProductionWindowState ws = ReadWindowState (h.encoder);
  ok = CompareWindowState (group, ts, oracle, ws) && ok;
  for (int did = 0; did < h.ctx->pSvcParam->iSpatialLayerNum; ++did) {
    ProductionLayerState ls = ReadLayerState (h.encoder, did);
    ok = CompareLayerState (group, ts, oracle, did, ls) && ok;
  }
  return ok;
}

// Drive one boundary event on both ledgers and compare immediately.
bool DriveWindowEvent (const char* group, EncoderHarness& h,
                       WindowOracle& oracle, long long ts) {
  WelsEnc::UpdateMaxBrCheckWindowStatus (h.ctx,
                                         h.ctx->pSvcParam->iSpatialLayerNum, ts);
  oracle.WindowEvent (ts);
  return CheckAllLayers (group, ts, h, oracle);
}

// Put exactly the same crafted debt on both ledgers.
void SetDebt (EncoderHarness& h, WindowOracle& oracle, int did,
              int64_t target_fullness, int64_t even_fullness,
              int64_t odd_fullness) {
  SWelsSvcRc& rc = h.ctx->pWelsSvcRc[did];
  rc.iBufferFullnessSkip = target_fullness;
  rc.iBufferMaxBRFullness[kEvenWindow] = even_fullness;
  rc.iBufferMaxBRFullness[kOddWindow] = odd_fullness;
  LayerLedger& l = const_cast<LayerLedger&> (oracle.Ledger (did));
  l.target_fullness = target_fullness;
  l.max_fullness[kEvenWindow] = even_fullness;
  l.max_fullness[kOddWindow] = odd_fullness;
}

void SetPredictor (EncoderHarness& h, WindowOracle& oracle, int did,
                   int32_t pred_bits) {
  h.ctx->pWelsSvcRc[did].iPredFrameBit = pred_bits;
  const_cast<LayerLedger&> (oracle.Ledger (did)).pred_frame_bit = pred_bits;
}

// Replay one production skip event on the oracle: continuous counter first
// (WelsRcCheckFrameStatus), then the per-layer allowance settlement
// (UpdateBufferWhenFrameSkipped). The two stay explicitly separated.
void ReplaySkip (WindowOracle& oracle, int did) {
  oracle.MarkFrameSkipped (did);
  oracle.SkipSettlement (did);
}

// ---- Windows group ---------------------------------------------------------

int WindowsBoundaryEdges() {
  SEncParamExt param;
  BuildMainSvcParam (param, kWidthBase, kHeightBase, kWidthEnh, kHeightEnh,
                     kBaseBitrate, kBaseMaxBitrate, kEnhBitrate,
                     kEnhMaxBitrate, kFrameRate);
  EncoderHarness h;
  TASK_CHECK (h.Start (param));
  PictureStorage storage (kWidthEnh, kHeightEnh);
  TASK_CHECK (h.PrimeAndReset (storage, 0));

  WindowOracle oracle;
  SeedOracleFromProduction (oracle, h.ctx);

  // 1ms before, exactly on, and 1ms after both boundaries (2500/5000ms),
  // across more than one full cycle.
  const long long stamps[] = {
    0, 2499, 2500, 2501, 4999, 5000, 5001,
    7499, 7500, 7501, 9999, 10000, 10001
  };
  for (size_t i = 0; i < sizeof (stamps) / sizeof (stamps[0]); ++i) {
    // Non-zero income between boundaries so the resets move real ledgers on
    // both sides.
    if (i % 2 == 1) {
      for (int did = 0; did < 2; ++did) {
        const int32_t dq = h.ctx->pWelsSvcRc[did].iMaxBitsPerFrame + 400;
        h.ctx->pWelsSvcRc[did].iFrameDqBits = dq;
        oracle.EncodedIncome (did, dq);
        SWelsSvcRc& rc = h.ctx->pWelsSvcRc[did];
        rc.iBufferFullnessSkip += (dq - rc.iBitsPerFrame);
        rc.iBufferMaxBRFullness[0] += (dq - rc.iMaxBitsPerFrame);
        rc.iBufferMaxBRFullness[1] += (dq - rc.iMaxBitsPerFrame);
        rc.iPredFrameBit = (rc.iPredFrameBit == 0) ? dq
                           : (rc.iPredFrameBit + dq) / 2;
      }
    }
    TASK_CHECK (DriveWindowEvent (kGroupWindows, h, oracle, stamps[i]));
  }

  // The exact-boundary frame at 5000ms restarted the window.
  const ProductionWindowState at5001 = ReadWindowState (h.encoder);
  TASK_CHECK (at5001.interval == 1);
  TASK_CHECK (at5001.interval_shift == 2501);
  TASK_CHECK (at5001.refresh);
  return 0;
}

int WindowsReuseAndGap() {
  SEncParamExt param;
  BuildMainSvcParam (param, kWidthBase, kHeightBase, kWidthEnh, kHeightEnh,
                     kBaseBitrate, kBaseMaxBitrate, kEnhBitrate,
                     kEnhMaxBitrate, kFrameRate);
  EncoderHarness h;
  TASK_CHECK (h.Start (param));
  PictureStorage storage (kWidthEnh, kHeightEnh);
  TASK_CHECK (h.PrimeAndReset (storage, 0));

  WindowOracle oracle;
  SeedOracleFromProduction (oracle, h.ctx);

  // First full cycle.
  const long long first[] = {0, 1000, 2500, 4000, 5000};
  for (size_t i = 0; i < sizeof (first) / sizeof (first[0]); ++i)
    TASK_CHECK (DriveWindowEvent (kGroupWindows, h, oracle, first[i]));

  // Mid-stream interval with no input: timestamps jump. The ledgers must
  // survive the silence untouched while the window phase keeps advancing.
  const int64_t saved_target[2] = {
    h.ctx->pWelsSvcRc[0].iBufferFullnessSkip,
    h.ctx->pWelsSvcRc[1].iBufferFullnessSkip
  };
  TASK_CHECK (DriveWindowEvent (kGroupWindows, h, oracle, 12000));
  TASK_CHECK (DriveWindowEvent (kGroupWindows, h, oracle, 12500));
  TASK_CHECK (h.ctx->pWelsSvcRc[0].iBufferFullnessSkip == saved_target[0]);
  TASK_CHECK (h.ctx->pWelsSvcRc[1].iBufferFullnessSkip == saved_target[1]);

  // Reuse for another cycle after the gap. The window restarted at 17000, so
  // 22000 reaches the next full-period boundary and resets the interval to 0.
  const long long second[] = {13000, 14500, 14501, 17000, 17500, 22000};
  for (size_t i = 0; i < sizeof (second) / sizeof (second[0]); ++i)
    TASK_CHECK (DriveWindowEvent (kGroupWindows, h, oracle, second[i]));

  ProductionWindowState ws = ReadWindowState (h.encoder);
  TASK_CHECK (ws.interval == 0);             // reset exactly at 22000
  TASK_CHECK (ws.shift_reset == false);
  return 0;
}

// ---- Settlement group ------------------------------------------------------

// SVC whole-group skip: one layer's judge fires, WelsRcCheckFrameStatus skips
// the whole group, and every participating layer is settled exactly once.
bool RunSvcSkipCase (const char* name, long long decision_ts,
                     int64_t target0, int64_t even0, int64_t odd0,
                     int32_t pred0, int64_t target1, int64_t even1,
                     int64_t odd1, int32_t pred1) {
  SEncParamExt param;
  BuildMainSvcParam (param, kWidthBase, kHeightBase, kWidthEnh, kHeightEnh,
                     kBaseBitrate, kBaseMaxBitrate, kEnhBitrate,
                     kEnhMaxBitrate, kFrameRate);
  EncoderHarness h;
  TASK_CHECK (h.Start (param));
  PictureStorage storage (kWidthEnh, kHeightEnh);
  TASK_CHECK (h.PrimeAndReset (storage, 0));

  WindowOracle oracle;
  SeedOracleFromProduction (oracle, h.ctx);

  TASK_CHECK (DriveWindowEvent (name, h, oracle, 0));
  if (decision_ts > 0)
    TASK_CHECK (DriveWindowEvent (name, h, oracle, decision_ts));

  SetDebt (h, oracle, 0, target0, even0, odd0);
  SetDebt (h, oracle, 1, target1, even1, odd1);
  SetPredictor (h, oracle, 0, pred0);
  SetPredictor (h, oracle, 1, pred1);

  // The independent judge has to flag a layer before production decides.
  TASK_CHECK (oracle.PredictLayerSkip (0) || oracle.PredictLayerSkip (1));

  WelsEnc::CheckFrameSkipBasedMaxbr (h.ctx, decision_ts, 0);
  TASK_CHECK (h.ctx->pWelsSvcRc[0].bSkipFlag);

  const bool skipped = WelsEnc::WelsRcCheckFrameStatus (h.ctx, decision_ts, 2, 0);
  TASK_CHECK (skipped);
  for (int did = 0; did < 2; ++did) {
    TASK_CHECK (h.ctx->pWelsSvcRc[did].iContinualSkipFrames == 1);
    TASK_CHECK (!h.ctx->pWelsSvcRc[did].bSkipFlag);
    TASK_CHECK (h.ctx->pWelsSvcRc[did].uiLastTimeStamp == decision_ts);
  }

  // Decision and settlement are separate steps. Settle every participating
  // layer exactly once: one target allowance, one allowance per peak window,
  // but never an encoded cost (iFrameDqBits keeps its priming value).
  for (int did = 0; did < 2; ++did) {
    const int32_t dq_before = h.ctx->pWelsSvcRc[did].iFrameDqBits;
    WelsEnc::UpdateBufferWhenFrameSkipped (h.ctx, did);
    ReplaySkip (oracle, did);
    TASK_CHECK (h.ctx->pWelsSvcRc[did].iFrameDqBits == dq_before);
    TASK_CHECK (h.ctx->pWelsSvcRc[did].iSkipFrameNum == 1);
  }
  TASK_CHECK (CheckAllLayers (name, decision_ts, h, oracle));

  // Second consecutive skip: continuous and cumulative counters keep moving
  // together on both ledgers.
  SetDebt (h, oracle, 0, target0, even0, odd0);
  SetDebt (h, oracle, 1, target1, even1, odd1);
  TASK_CHECK (WelsEnc::WelsRcCheckFrameStatus (h.ctx, decision_ts, 2, 0));
  for (int did = 0; did < 2; ++did) {
    TASK_CHECK (h.ctx->pWelsSvcRc[did].iContinualSkipFrames == 2);
    WelsEnc::UpdateBufferWhenFrameSkipped (h.ctx, did);
    ReplaySkip (oracle, did);
  }
  TASK_CHECK (CheckAllLayers (name, decision_ts, h, oracle));
  return true;
}

int SettlementTargetOnly() {
  SEncParamExt param;
  BuildMainSvcParam (param, kWidthBase, kHeightBase, kWidthEnh, kHeightEnh,
                     kBaseBitrate, kBaseMaxBitrate, kEnhBitrate,
                     kEnhMaxBitrate, kFrameRate);
  EncoderHarness h;
  TASK_CHECK (h.Start (param));
  PictureStorage storage (kWidthEnh, kHeightEnh);
  TASK_CHECK (h.PrimeAndReset (storage, 0));
  // Target buffer over its threshold; peak buffers negative, interval 0 so
  // every windowed peak judge is disabled: target overflow is the only reason.
  const int64_t t0 = h.ctx->pWelsSvcRc[0].iBufferSizeSkip + 800;
  const int64_t t1 = h.ctx->pWelsSvcRc[1].iBufferSizeSkip + 800;
  TASK_CHECK (RunSvcSkipCase (kGroupSettlement, 0, t0, -5000, -5000, 0,
                              t1, -5000, -5000, 0));
  return 0;
}

int SettlementPeakOnly() {
  SEncParamExt param;
  BuildMainSvcParam (param, kWidthBase, kHeightBase, kWidthEnh, kHeightEnh,
                     kBaseBitrate, kBaseMaxBitrate, kEnhBitrate,
                     kEnhMaxBitrate, kFrameRate);
  EncoderHarness h;
  TASK_CHECK (h.Start (param));
  PictureStorage storage (kWidthEnh, kHeightEnh);
  TASK_CHECK (h.PrimeAndReset (storage, 0));
  const SWelsSvcRc& rc0 = h.ctx->pWelsSvcRc[0];
  // At ts=3000 the even window is live; current peak budget is short while
  // the target buffer is empty and no carried flag is armed.
  const int64_t available = DivRound (
      static_cast<int64_t> (kWindowMs - 3000) * kBaseMaxBitrate, 1000);
  const int64_t even0 = available - rc0.iMaxBitsPerFrame + 1 + 1200;
  TASK_CHECK (RunSvcSkipCase (kGroupSettlement, 3000, 0, even0, -3000, 2000,
                              0, even0 + 1000, -3000, 2000));
  return 0;
}

int SettlementEvenCompensation() {
  SEncParamExt param;
  BuildMainSvcParam (param, kWidthBase, kHeightBase, kWidthEnh, kHeightEnh,
                     kBaseBitrate, kBaseMaxBitrate, kEnhBitrate,
                     kEnhMaxBitrate, kFrameRate);
  EncoderHarness h;
  TASK_CHECK (h.Start (param));
  PictureStorage storage (kWidthEnh, kHeightEnh);
  TASK_CHECK (h.PrimeAndReset (storage, 0));

  WindowOracle oracle;
  SeedOracleFromProduction (oracle, h.ctx);
  TASK_CHECK (DriveWindowEvent (kGroupSettlement, h, oracle, 0));

  // Debt accumulated only in the odd window before the 2500ms boundary.
  SetDebt (h, oracle, 0, 0, -2000, 3000);
  SetDebt (h, oracle, 1, 0, -2000, 3000);
  TASK_CHECK (DriveWindowEvent (kGroupSettlement, h, oracle, 2500));
  TASK_CHECK (h.ctx->pWelsSvcRc[0].bNeedShiftWindowCheck[kEvenWindow]);
  TASK_CHECK (h.ctx->pWelsSvcRc[0].iBufferMaxBRFullness[kOddWindow] == 0);

  // At ts=2600 the interval (2600) is past 2500, so the even-window judge is
  // live while the odd shifted-window judge (shift interval 100) is gated.
  // Make the raw peak condition <= 0 so only the carried compensation fires.
  const SWelsSvcRc& rc0 = h.ctx->pWelsSvcRc[0];
  const int64_t available = DivRound (
      static_cast<int64_t> (kWindowMs - 2600) * kBaseMaxBitrate, 1000);
  const int64_t even0 = available;  // raw: even + 0 - available == 0
  TASK_CHECK (even0 - available + rc0.iMaxBitsPerFrame > 0);
  SetDebt (h, oracle, 0, 0, even0, 0);
  SetDebt (h, oracle, 1, 0, even0 + 500, 0);
  SetPredictor (h, oracle, 0, 0);
  SetPredictor (h, oracle, 1, 0);
  // Move both windows to the 2600ms phase before judging.
  TASK_CHECK (DriveWindowEvent (kGroupSettlement, h, oracle, 2600));

  TASK_CHECK (oracle.PredictLayerSkip (0));
  WelsEnc::CheckFrameSkipBasedMaxbr (h.ctx, 2600, 0);
  TASK_CHECK (h.ctx->pWelsSvcRc[0].bSkipFlag);
  TASK_CHECK (WelsEnc::WelsRcCheckFrameStatus (h.ctx, 2600, 2, 0));
  for (int did = 0; did < 2; ++did) {
    WelsEnc::UpdateBufferWhenFrameSkipped (h.ctx, did);
    ReplaySkip (oracle, did);
  }
  TASK_CHECK (CheckAllLayers (kGroupSettlement, 2600, h, oracle));
  return 0;
}

int SettlementOddCompensation() {
  SEncParamExt param;
  BuildMainSvcParam (param, kWidthBase, kHeightBase, kWidthEnh, kHeightEnh,
                     kBaseBitrate, kBaseMaxBitrate, kEnhBitrate,
                     kEnhMaxBitrate, kFrameRate);
  EncoderHarness h;
  TASK_CHECK (h.Start (param));
  PictureStorage storage (kWidthEnh, kHeightEnh);
  TASK_CHECK (h.PrimeAndReset (storage, 0));

  WindowOracle oracle;
  SeedOracleFromProduction (oracle, h.ctx);
  TASK_CHECK (DriveWindowEvent (kGroupSettlement, h, oracle, 0));
  // Positive even debt before the full-period boundary arms the odd flag.
  SetDebt (h, oracle, 0, 0, 4000, -1000);
  SetDebt (h, oracle, 1, 0, 4000, -1000);
  TASK_CHECK (DriveWindowEvent (kGroupSettlement, h, oracle, 5000));
  TASK_CHECK (h.ctx->pWelsSvcRc[0].bNeedShiftWindowCheck[kOddWindow]);
  TASK_CHECK (h.ctx->pWelsSvcRc[0].iBufferMaxBRFullness[kEvenWindow] == 0);

  // Just into the new cycle the even judges are disabled (interval < 2500);
  // the odd shifted-window compensation is the only possible reason.
  const SWelsSvcRc& rc0 = h.ctx->pWelsSvcRc[0];
  const int64_t available_shift = DivRound (
      static_cast<int64_t> (kWindowMs - 2600) * kBaseMaxBitrate, 1000);
  const int64_t odd0 = available_shift - rc0.iMaxBitsPerFrame + 1;
  TASK_CHECK (odd0 - available_shift + rc0.iMaxBitsPerFrame > 0);
  SetDebt (h, oracle, 0, 0, 0, odd0);
  SetDebt (h, oracle, 1, 0, 0, odd0 + 500);
  SetPredictor (h, oracle, 0, 0);
  SetPredictor (h, oracle, 1, 0);
  // Move both windows to the 5100ms phase: interval 100 (even judges gated),
  // shifted interval 2600 (odd compensation judge live).
  TASK_CHECK (DriveWindowEvent (kGroupSettlement, h, oracle, 5100));

  TASK_CHECK (oracle.PredictLayerSkip (0));
  WelsEnc::CheckFrameSkipBasedMaxbr (h.ctx, 5100, 0);
  TASK_CHECK (h.ctx->pWelsSvcRc[0].bSkipFlag);
  TASK_CHECK (WelsEnc::WelsRcCheckFrameStatus (h.ctx, 5100, 2, 0));
  for (int did = 0; did < 2; ++did) {
    WelsEnc::UpdateBufferWhenFrameSkipped (h.ctx, did);
    ReplaySkip (oracle, did);
  }
  TASK_CHECK (CheckAllLayers (kGroupSettlement, 5100, h, oracle));
  return 0;
}

int SettlementSimulcastSingleLayer() {
  SEncParamExt param;
  BuildSimulcastParam (param, kWidthBase, kHeightBase, kWidthEnh, kHeightEnh,
                       kBaseBitrate, kBaseMaxBitrate, kEnhBitrate,
                       kEnhMaxBitrate, kFrameRate);
  EncoderHarness h;
  TASK_CHECK (h.Start (param));
  PictureStorage storage (kWidthEnh, kHeightEnh);
  TASK_CHECK (h.PrimeAndReset (storage, 0));

  WindowOracle oracle;
  SeedOracleFromProduction (oracle, h.ctx);
  TASK_CHECK (DriveWindowEvent (kGroupSettlement, h, oracle, 0));

  // Only layer 1 is pushed over its target threshold; layer 0 stays healthy.
  const int64_t debt1 = h.ctx->pWelsSvcRc[1].iBufferSizeSkip + 800;
  SetDebt (h, oracle, 0, 0, -5000, -5000);
  SetDebt (h, oracle, 1, debt1, -5000, -5000);

  TASK_CHECK (!oracle.PredictLayerSkip (0));
  TASK_CHECK (!WelsEnc::WelsRcCheckFrameStatus (h.ctx, 0, 2, 0));
  TASK_CHECK (h.ctx->pWelsSvcRc[0].iContinualSkipFrames == 0);
  TASK_CHECK (h.ctx->pWelsSvcRc[0].iSkipFrameNum == 0);

  TASK_CHECK (oracle.PredictLayerSkip (1));
  TASK_CHECK (WelsEnc::WelsRcCheckFrameStatus (h.ctx, 0, 2, 1));
  TASK_CHECK (h.ctx->pWelsSvcRc[1].iContinualSkipFrames == 1);
  const int64_t layer0_target = h.ctx->pWelsSvcRc[0].iBufferFullnessSkip;
  const int64_t layer0_even = h.ctx->pWelsSvcRc[0].iBufferMaxBRFullness[0];
  const int32_t layer0_remaining = h.ctx->pWelsSvcRc[0].iRemainingBits;

  // Simulcast settles only the layer that actually skipped.
  WelsEnc::UpdateBufferWhenFrameSkipped (h.ctx, 1);
  ReplaySkip (oracle, 1);

  // The non-skipped layer's ledger must not be touched.
  TASK_CHECK (h.ctx->pWelsSvcRc[0].iBufferFullnessSkip == layer0_target);
  TASK_CHECK (h.ctx->pWelsSvcRc[0].iBufferMaxBRFullness[0] == layer0_even);
  TASK_CHECK (h.ctx->pWelsSvcRc[0].iRemainingBits == layer0_remaining);
  TASK_CHECK (h.ctx->pWelsSvcRc[0].iSkipFrameNum == 0);
  TASK_CHECK (h.ctx->pWelsSvcRc[1].iSkipFrameNum == 1);
  TASK_CHECK (CheckAllLayers (kGroupSettlement, 0, h, oracle));
  return 0;
}

int SettlementSingleLayerNoSkip() {
  SEncParamExt param;
  BuildSingleLayerParam (param, kWidthEnh, kHeightEnh, 64000, 96000,
                         kFrameRate);
  EncoderHarness h;
  TASK_CHECK (h.Start (param));
  PictureStorage storage (kWidthEnh, kHeightEnh);
  TASK_CHECK (h.PrimeAndReset (storage, 0));

  WindowOracle oracle;
  SeedOracleFromProduction (oracle, h.ctx);
  TASK_CHECK (DriveWindowEvent (kGroupSettlement, h, oracle, 0));

  // Even with enormous debt, frame skipping is disabled on this control.
  SWelsSvcRc& rc = h.ctx->pWelsSvcRc[0];
  rc.iBufferFullnessSkip = rc.iBufferSizeSkip + 100000;
  rc.iBufferMaxBRFullness[0] = rc.iBufferMaxBRFullness[1] = 100000;
  LayerLedger& l = const_cast<LayerLedger&> (oracle.Ledger (0));
  l.target_fullness = rc.iBufferFullnessSkip;
  l.max_fullness[0] = l.max_fullness[1] = 100000;

  TASK_CHECK (!oracle.PredictLayerSkip (0));
  WelsEnc::CheckFrameSkipBasedMaxbr (h.ctx, 3000, 0);
  TASK_CHECK (!rc.bSkipFlag);
  TASK_CHECK (!WelsEnc::WelsRcCheckFrameStatus (h.ctx, 3000, 1, 0));
  TASK_CHECK (rc.iContinualSkipFrames == 0);
  TASK_CHECK (rc.iSkipFrameNum == 0);
  TASK_CHECK (CheckAllLayers (kGroupSettlement, 3000, h, oracle));
  return 0;
}

// ---- Stream group ----------------------------------------------------------

struct StreamCounters {
  int encoded_frames;
  int skipped_frames;
  int post_skip_p_frames;
  int parameter_set_nals;
  int prefix_nals;
  int slice_nals;
  int oracle_predicted_skips;
};

int CountNonVclBytes (const FrameParseRecord& rec) {
  int bytes = 0;
  for (size_t li = 0; li < rec.layers.size(); ++li) {
    if (rec.layers[li].layer_type == NON_VIDEO_CODING_LAYER)
      bytes += rec.layers[li].total_bytes;
  }
  return bytes;
}

// Mirror one encoded frame: each really-charged layer earns its production
// dq bits, and the charged layer bytes must be prefix+slice rather than the
// whole AU.
bool ReplayEncodedFrame (WindowOracle& oracle, sWelsEncCtx* ctx,
                         const FrameParseRecord& rec, bool& seen_skip,
                         StreamCounters& counters) {
  int charged_bytes = 0;
  for (size_t li = 0; li < rec.layers.size(); ++li) {
    const LayerAuRecord& lr = rec.layers[li];
    if (lr.layer_type != VIDEO_CODING_LAYER)
      continue;
    const SWelsSvcRc& rc = ctx->pWelsSvcRc[lr.did];
    TASK_CHECK (rc.iFrameDqBits == lr.total_bytes * 8);
    oracle.EncodedIncome (lr.did, rc.iFrameDqBits);
    oracle.ObserveAllocation (lr.did, rc.iRemainingBits);
    // Note: the continuous skip counter is reset by production picture init,
    // which is an allocation event observed via SyncVgopResets/ReadLayerState,
    // not by the income update itself.
    charged_bytes += lr.total_bytes;
  }
  TASK_CHECK (charged_bytes + CountNonVclBytes (rec) == rec.au_bytes);
  ++counters.encoded_frames;
  if (seen_skip && rec.frame_type == videoFrameTypeP)
    ++counters.post_skip_p_frames;
  return true;
}

// VGOP refills happen on production allocation boundaries; observe the exact
// reset event from the production counter rather than guessing its frame.
void SyncVgopResets (WindowOracle& oracle, const sWelsEncCtx* ctx,
                     int32_t prev_vgop_skip[2]) {
  for (int did = 0; did < ctx->pSvcParam->iSpatialLayerNum; ++did) {
    const int32_t now = ctx->pWelsSvcRc[did].iSkipFrameInVGop;
    if (now < prev_vgop_skip[did])
      oracle.ObserveVgopReset (did);
    prev_vgop_skip[did] = now;
  }
}

// The continuous skip counter is reset by production picture init on any
// encoded frame; mirror the observed transition instead of assuming a frame.
void SyncContinualSkip (WindowOracle& oracle, const sWelsEncCtx* ctx,
                        int32_t prev_cont[2]) {
  for (int did = 0; did < ctx->pSvcParam->iSpatialLayerNum; ++did) {
    const int32_t now = ctx->pWelsSvcRc[did].iContinualSkipFrames;
    if (now < prev_cont[did])
      oracle.PictureInit (did);
    prev_cont[did] = now;
  }
}

int StreamSvcFeedback() {
  SEncParamExt param;
  BuildMainSvcParam (param, kWidthBase, kHeightBase, kWidthEnh, kHeightEnh,
                     kBaseBitrate, kBaseMaxBitrate, kEnhBitrate,
                     kEnhMaxBitrate, kFrameRate);
  const int frames = 112;       // 11.2s: beyond two complete 5s windows
  EncoderHarness h;
  TASK_CHECK (h.Start (param));
  PictureStorage storage (kWidthEnh, kHeightEnh);
  WindowOracle oracle;
  StreamCounters counters;
  std::memset (&counters, 0, sizeof (counters));
  bool seeded = false;
  bool seen_skip = false;
  int32_t prev_skip_num[2] = {0, 0};
  int32_t prev_vgop_skip[2] = {0, 0};
  int32_t prev_cont[2] = {0, 0};

  ISVCDecoder* dec_full = NULL;
  ISVCDecoder* dec_base = NULL;
  TASK_CHECK (WelsCreateDecoder (&dec_full) == 0 && dec_full);
  TASK_CHECK (WelsCreateDecoder (&dec_base) == 0 && dec_base);
  SDecodingParam dp;
  std::memset (&dp, 0, sizeof (dp));
  dp.uiTargetDqLayer = 255;
  dp.eEcActiveIdc = ERROR_CON_DISABLE;
  dp.sVideoProperty.eVideoBsType = VIDEO_BITSTREAM_SVC;
  TASK_CHECK (dec_full->Initialize (&dp) == 0);
  dp.sVideoProperty.eVideoBsType = VIDEO_BITSTREAM_AVC;
  TASK_CHECK (dec_base->Initialize (&dp) == 0);
  long long last_full_ts = -1;
  long long last_base_ts = -1;

  for (int f = 0; f < frames; ++f) {
    FillI420Frame (storage.plane, kWidthEnh, kHeightEnh, f, frames / 2);
    const long long ts = static_cast<long long> (f) * 100;
    if (seeded)
      oracle.WindowEvent (ts);
    storage.pic.uiTimeStamp = ts;
    SFrameBSInfo info;
    std::memset (&info, 0, sizeof (info));
    TASK_CHECK (h.encoder->EncodeFrame (&storage.pic, &info) == cmResultSuccess);
    if (!seeded) {
      SeedOracleFromProduction (oracle, h.ctx);
      oracle.WindowEvent (ts);
      seeded = true;
    }
    FrameParseRecord rec = ParseAccessUnit (info);
    TASK_CHECK (rec.au_bytes >= 0);
    counters.parameter_set_nals += rec.parameter_set_nals;
    counters.prefix_nals += rec.prefix_nals;
    counters.slice_nals += rec.slice_nals;

    if (info.eFrameType == videoFrameTypeSkip) {
      seen_skip = true;
      ++counters.skipped_frames;
      // The oracle independently covers the four peak/target window reasons.
      // Production also has a separate VGOP-bits constraint
      // (RcVBufferCalculationSkip) outside the window model; when only that
      // path fires the window prediction may stay false, but the settlement
      // bookkeeping below must still match exactly.
      counters.oracle_predicted_skips += oracle.PredictSvcFrameSkip() ? 1 : 0;
      // SVC: every participating layer is charged exactly one settlement.
      for (int did = 0; did < 2; ++did) {
        TASK_CHECK (h.ctx->pWelsSvcRc[did].iSkipFrameNum ==
                    prev_skip_num[did] + 1);
        ReplaySkip (oracle, did);
        prev_skip_num[did] = h.ctx->pWelsSvcRc[did].iSkipFrameNum;
      }
    } else {
      ReplayEncodedFrame (oracle, h.ctx, rec, seen_skip, counters);
      for (int did = 0; did < 2; ++did)
        prev_skip_num[did] = h.ctx->pWelsSvcRc[did].iSkipFrameNum;

      // Full SVC AU: identity, dimensions, three planes, reference continuity.
      unsigned char* dst[3] = {NULL, NULL, NULL};
      SBufferInfo bi;
      std::memset (&bi, 0, sizeof (bi));
      TASK_CHECK (dec_full->DecodeFrameNoDelay (info.sLayerInfo[0].pBsBuf,
                                                info.iFrameSizeInBytes,
                                                dst, &bi) == dsErrorFree);
      TASK_CHECK (bi.iBufferStatus == 1 && dst[0] && dst[1] && dst[2]);
      TASK_CHECK (bi.UsrData.sSystemBuffer.iWidth == kWidthEnh);
      TASK_CHECK (bi.UsrData.sSystemBuffer.iHeight == kHeightEnh);
      // Reference continuity: the decoded output timestamp never goes
      // backwards across the skip gap (NoDelay may lag by one buffered frame).
      TASK_CHECK (static_cast<long long> (bi.uiOutYuvTimeStamp) >= last_full_ts);
      last_full_ts = static_cast<long long> (bi.uiOutYuvTimeStamp);
      int full_framenum = -1;
      TASK_CHECK (dec_full->GetOption (DECODER_OPTION_FRAME_NUM,
                                       &full_framenum) == cmResultSuccess);
      TASK_CHECK (full_framenum >= 0);
      uint64_t checksum = 0;
      for (int p = 0; p < 3; ++p) {
        const int stride = bi.UsrData.sSystemBuffer.iStride[p == 0 ? 0 : 1];
        const int rows = (p == 0) ? kHeightEnh : kHeightEnh / 2;
        for (int y = 0; y < rows; ++y)
          for (int x = 0; x < (p == 0 ? kWidthEnh : kWidthEnh / 2); ++x)
            checksum = checksum * 33u + dst[p][y * stride + x];
      }
      TASK_CHECK (checksum != 0);

      // Base-layer extraction decodes on its own AVC decoder.
      std::vector<unsigned char> base_au = ExtractDependency (info, 0);
      TASK_CHECK (!base_au.empty());
      std::memset (&bi, 0, sizeof (bi));
      dst[0] = dst[1] = dst[2] = NULL;
      TASK_CHECK (dec_base->DecodeFrameNoDelay (base_au.data(),
                                                static_cast<int> (base_au.size()),
                                                dst, &bi) == dsErrorFree);
      TASK_CHECK (bi.iBufferStatus == 1 && dst[0] && dst[1] && dst[2]);
      TASK_CHECK (bi.UsrData.sSystemBuffer.iWidth == kWidthBase);
      TASK_CHECK (bi.UsrData.sSystemBuffer.iHeight == kHeightBase);
      TASK_CHECK (static_cast<long long> (bi.uiOutYuvTimeStamp) >= last_base_ts);
      last_base_ts = static_cast<long long> (bi.uiOutYuvTimeStamp);
      int base_framenum = -1;
      TASK_CHECK (dec_base->GetOption (DECODER_OPTION_FRAME_NUM,
                                       &base_framenum) == cmResultSuccess);
      TASK_CHECK (base_framenum >= 0);
    }

    SyncVgopResets (oracle, h.ctx, prev_vgop_skip);
    SyncContinualSkip (oracle, h.ctx, prev_cont);
    TASK_CHECK (CheckAllLayers (kGroupStream, ts, h, oracle));
  }

  dec_full->Uninitialize();
  dec_base->Uninitialize();
  WelsDestroyDecoder (dec_full);
  WelsDestroyDecoder (dec_base);

  TASK_CHECK (counters.skipped_frames > 0);
  TASK_CHECK (counters.post_skip_p_frames > 0);
  TASK_CHECK (counters.parameter_set_nals > 0);
  TASK_CHECK (counters.prefix_nals > 0);
  TASK_CHECK (counters.slice_nals > 0);
  // The independent window model must account for a real subset of the skips;
  // the remainder are the separate production VGOP-bits constraint skips.
  TASK_CHECK (counters.oracle_predicted_skips > 0);
  TASK_CHECK (counters.oracle_predicted_skips <= counters.skipped_frames);
  return 0;
}

int StreamSimulcastFeedback() {
  SEncParamExt param;
  BuildSimulcastParam (param, kWidthBase, kHeightBase, kWidthEnh, kHeightEnh,
                       kBaseBitrate, kBaseMaxBitrate, kEnhBitrate,
                       kEnhMaxBitrate, kFrameRate);
  const int frames = 112;
  EncoderHarness h;
  TASK_CHECK (h.Start (param));
  PictureStorage storage (kWidthEnh, kHeightEnh);
  WindowOracle oracle;
  StreamCounters counters;
  std::memset (&counters, 0, sizeof (counters));
  bool seeded = false;
  bool seen_skip = false;
  int32_t prev_skip_num[2] = {0, 0};
  int32_t prev_vgop_skip[2] = {0, 0};
  int32_t prev_cont[2] = {0, 0};

  ISVCDecoder* dec[2] = {NULL, NULL};
  for (int did = 0; did < 2; ++did) {
    TASK_CHECK (WelsCreateDecoder (&dec[did]) == 0 && dec[did]);
    SDecodingParam dp;
    std::memset (&dp, 0, sizeof (dp));
    dp.uiTargetDqLayer = 255;
    dp.eEcActiveIdc = ERROR_CON_DISABLE;
    dp.sVideoProperty.eVideoBsType = VIDEO_BITSTREAM_AVC;
    TASK_CHECK (dec[did]->Initialize (&dp) == 0);
  }
  int last_framenum[2] = {-1, -1};
  long long last_ts[2] = {-1, -1};

  for (int f = 0; f < frames; ++f) {
    FillI420Frame (storage.plane, kWidthEnh, kHeightEnh, f, frames / 2);
    const long long ts = static_cast<long long> (f) * 100;
    if (seeded)
      oracle.WindowEvent (ts);
    storage.pic.uiTimeStamp = ts;
    SFrameBSInfo info;
    std::memset (&info, 0, sizeof (info));
    TASK_CHECK (h.encoder->EncodeFrame (&storage.pic, &info) == cmResultSuccess);
    if (!seeded) {
      SeedOracleFromProduction (oracle, h.ctx);
      oracle.WindowEvent (ts);
      seeded = true;
    }
    FrameParseRecord rec = ParseAccessUnit (info);
    TASK_CHECK (rec.au_bytes >= 0);
    counters.parameter_set_nals += rec.parameter_set_nals;
    counters.slice_nals += rec.slice_nals;

    // Simulcast AVC must never emit SVC-only NAL types or prefix NALs.
    TASK_CHECK (rec.prefix_nals == 0);
    for (size_t li = 0; li < rec.layers.size(); ++li)
      for (size_t n = 0; n < rec.layers[li].nals.size(); ++n) {
        const int t = rec.layers[li].nals[n].nal_type;
        TASK_CHECK (t != NAL_UNIT_PREFIX && t != NAL_UNIT_CODED_SLICE_EXT &&
                    t != NAL_UNIT_SUBSET_SPS);
      }

    if (info.eFrameType == videoFrameTypeSkip)
      seen_skip = true;

    // Settlement is a production event: a layer whose cumulative skip counter
    // advanced is the only layer that earned an allowance this frame. When the
    // whole AU is skipped both layers may advance; when only one layer skips
    // the other layer goes on to be encoded normally.
    for (int did = 0; did < 2; ++did) {
      const int32_t now = h.ctx->pWelsSvcRc[did].iSkipFrameNum;
      if (now > prev_skip_num[did]) {
        ++counters.skipped_frames;
        // Count window-model predictions; VGOP-constraint skips are outside
        // the peak window model and may not be predicted here.
        counters.oracle_predicted_skips += oracle.PredictLayerSkip (did) ? 1 : 0;
        ReplaySkip (oracle, did);
      }
      prev_skip_num[did] = now;
    }

    if (info.eFrameType != videoFrameTypeSkip)
      ReplayEncodedFrame (oracle, h.ctx, rec, seen_skip, counters);

    // Feed the two independent AVC streams, one AU per layer per frame.
    for (int did = 0; did < 2; ++did) {
      std::vector<unsigned char> au;
      for (int li = 0; li < info.iLayerNum; ++li) {
        const SLayerBSInfo& sl = info.sLayerInfo[li];
        if (sl.uiSpatialId != did || sl.eFrameType == videoFrameTypeSkip)
          continue;
        int len = 0;
        for (int n = 0; n < sl.iNalCount; ++n)
          len += sl.pNalLengthInByte[n];
        au.insert (au.end(), sl.pBsBuf, sl.pBsBuf + len);
      }
      if (au.empty())
        continue;
      unsigned char* dst[3] = {NULL, NULL, NULL};
      SBufferInfo bi;
      std::memset (&bi, 0, sizeof (bi));
      TASK_CHECK (dec[did]->DecodeFrameNoDelay (au.data(),
                                                static_cast<int> (au.size()),
                                                dst, &bi) == dsErrorFree);
      TASK_CHECK (bi.iBufferStatus == 1 && dst[0] && dst[1] && dst[2]);
      const int expect_w = did == 0 ? kWidthBase : kWidthEnh;
      const int expect_h = did == 0 ? kHeightBase : kHeightEnh;
      TASK_CHECK (bi.UsrData.sSystemBuffer.iWidth == expect_w);
      TASK_CHECK (bi.UsrData.sSystemBuffer.iHeight == expect_h);
      TASK_CHECK (static_cast<long long> (bi.uiOutYuvTimeStamp) >= last_ts[did]);
      last_ts[did] = static_cast<long long> (bi.uiOutYuvTimeStamp);
      int frame_num = -1;
      TASK_CHECK (dec[did]->GetOption (DECODER_OPTION_FRAME_NUM,
                                       &frame_num) == cmResultSuccess);
      TASK_CHECK (frame_num >= 0);
      last_framenum[did] = frame_num;
    }

    SyncVgopResets (oracle, h.ctx, prev_vgop_skip);
    SyncContinualSkip (oracle, h.ctx, prev_cont);
    TASK_CHECK (CheckAllLayers (kGroupStream, ts, h, oracle));
  }

  for (int did = 0; did < 2; ++did) {
    dec[did]->Uninitialize();
    WelsDestroyDecoder (dec[did]);
  }
  TASK_CHECK (counters.skipped_frames > 0);
  TASK_CHECK (counters.post_skip_p_frames > 0);
  TASK_CHECK (counters.slice_nals > 0);
  TASK_CHECK (counters.oracle_predicted_skips > 0);
  TASK_CHECK (counters.oracle_predicted_skips <= counters.skipped_frames);
  return 0;
}

int StreamIndependentInstances() {
  SEncParamExt param;
  BuildMainSvcParam (param, kWidthBase, kHeightBase, kWidthEnh, kHeightEnh,
                     kBaseBitrate, kBaseMaxBitrate, kEnhBitrate,
                     kEnhMaxBitrate, kFrameRate);
  const int frames = 64;
  EncoderHarness a;
  EncoderHarness b;
  TASK_CHECK (a.Start (param));
  TASK_CHECK (b.Start (param));
  PictureStorage storage_a (kWidthEnh, kHeightEnh);
  PictureStorage storage_b (kWidthEnh, kHeightEnh);
  WindowOracle oracle_a;
  WindowOracle oracle_b;
  bool seeded = false;
  int skip_count = 0;
  int32_t prev_skip_a[2] = {0, 0};
  int32_t prev_skip_b[2] = {0, 0};
  int32_t prev_vgop_a[2] = {0, 0};
  int32_t prev_vgop_b[2] = {0, 0};

  for (int f = 0; f < frames; ++f) {
    FillI420Frame (storage_a.plane, kWidthEnh, kHeightEnh, f, frames / 2);
    storage_b.plane = storage_a.plane;  // identical input
    const long long ts = static_cast<long long> (f) * 100;
    if (seeded) {
      oracle_a.WindowEvent (ts);
      oracle_b.WindowEvent (ts);
    }
    storage_a.pic.uiTimeStamp = storage_b.pic.uiTimeStamp = ts;

    // Interleave the two independent instances; their books are separate.
    SFrameBSInfo ia;
    SFrameBSInfo ib;
    std::memset (&ia, 0, sizeof (ia));
    std::memset (&ib, 0, sizeof (ib));
    TASK_CHECK (a.encoder->EncodeFrame (&storage_a.pic, &ia) == cmResultSuccess);
    TASK_CHECK (b.encoder->EncodeFrame (&storage_b.pic, &ib) == cmResultSuccess);
    if (!seeded) {
      SeedOracleFromProduction (oracle_a, a.ctx);
      SeedOracleFromProduction (oracle_b, b.ctx);
      oracle_a.WindowEvent (ts);
      oracle_b.WindowEvent (ts);
      seeded = true;
    }

    TASK_CHECK (ia.eFrameType == ib.eFrameType);
    TASK_CHECK (ia.iFrameSizeInBytes == ib.iFrameSizeInBytes);
    if (ia.iFrameSizeInBytes > 0)
      TASK_CHECK (std::memcmp (ia.sLayerInfo[0].pBsBuf,
                               ib.sLayerInfo[0].pBsBuf,
                               ia.iFrameSizeInBytes) == 0);

    if (ia.eFrameType == videoFrameTypeSkip) {
      ++skip_count;
      for (int did = 0; did < 2; ++did) {
        ReplaySkip (oracle_a, did);
        ReplaySkip (oracle_b, did);
      }
    } else {
      FrameParseRecord ra = ParseAccessUnit (ia);
      FrameParseRecord rb = ParseAccessUnit (ib);
      for (size_t li = 0; li < ra.layers.size(); ++li) {
        const LayerAuRecord& lr = ra.layers[li];
        if (lr.layer_type != VIDEO_CODING_LAYER)
          continue;
        const int did = lr.did;
        oracle_a.EncodedIncome (did, a.ctx->pWelsSvcRc[did].iFrameDqBits);
        oracle_b.EncodedIncome (did, b.ctx->pWelsSvcRc[did].iFrameDqBits);
        oracle_a.ObserveAllocation (did, a.ctx->pWelsSvcRc[did].iRemainingBits);
        oracle_b.ObserveAllocation (did, b.ctx->pWelsSvcRc[did].iRemainingBits);
        oracle_a.PictureInit (did);
        oracle_b.PictureInit (did);
        TASK_CHECK (ra.layers[li].total_bytes == rb.layers[li].total_bytes);
      }
    }
    for (int did = 0; did < 2; ++did) {
      TASK_CHECK (a.ctx->pWelsSvcRc[did].iSkipFrameNum >= prev_skip_a[did]);
      TASK_CHECK (b.ctx->pWelsSvcRc[did].iSkipFrameNum >= prev_skip_b[did]);
      prev_skip_a[did] = a.ctx->pWelsSvcRc[did].iSkipFrameNum;
      prev_skip_b[did] = b.ctx->pWelsSvcRc[did].iSkipFrameNum;
    }
    SyncVgopResets (oracle_a, a.ctx, prev_vgop_a);
    SyncVgopResets (oracle_b, b.ctx, prev_vgop_b);
    TASK_CHECK (a.ctx->pWelsSvcRc != b.ctx->pWelsSvcRc);
    TASK_CHECK (CheckAllLayers (kGroupStream, ts, a, oracle_a));
    TASK_CHECK (CheckAllLayers (kGroupStream, ts, b, oracle_b));
  }
  TASK_CHECK (skip_count > 0);
  return 0;
}

}  // namespace

extern const struct task_case task_cases[] = {
  { kGroupWindows, "boundary_edges", WindowsBoundaryEdges },
  { kGroupWindows, "reuse_and_gap", WindowsReuseAndGap },
  { kGroupSettlement, "target_buffer_only", SettlementTargetOnly },
  { kGroupSettlement, "peak_budget_only", SettlementPeakOnly },
  { kGroupSettlement, "even_window_compensation", SettlementEvenCompensation },
  { kGroupSettlement, "odd_window_compensation", SettlementOddCompensation },
  { kGroupSettlement, "simulcast_single_layer", SettlementSimulcastSingleLayer },
  { kGroupSettlement, "single_layer_no_skip", SettlementSingleLayerNoSkip },
  { kGroupStream, "svc_full_pipeline", StreamSvcFeedback },
  { kGroupStream, "simulcast_full_pipeline", StreamSimulcastFeedback },
  { kGroupStream, "independent_instances", StreamIndependentInstances },
};
extern const size_t task_case_count =
  sizeof (task_cases) / sizeof (task_cases[0]);
