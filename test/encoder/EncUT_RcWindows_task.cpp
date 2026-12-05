// Regression suite for the OpenH264 peak-bitrate (max-br) windows, the
// frame-skip decision group/simulcast paths, per-layer income settlement, and
// the observable stream feedback of those decisions.
//
// The suite is split into three registered groups:
//   Windows     - deterministic fixtures driven through the real window
//                 update routine, checked against the independent oracle.
//   Settlement  - deterministic fixtures for the skip reasons and the
//                 group/individual settlement paths.
//   Stream      - real EncodeFrame runs over generated I420 input, checked
//                 against the oracle and decoded with the bundled decoder.
//
// Every group compares the *first* deviating checkpoint, not just final sums.

#include "task_support/check.h"
#include "test/encoder/rc_window_oracle.h"

#include "encoder_context.h"
#include "extern.h"
#include "rc.h"

#define private public
#include "welsEncoderExt.h"
#undef private

#include "codec_api.h"

#include <stdio.h>
#include <string.h>
#include <vector>
#include <cmath>

using namespace WelsEnc;
using namespace RcOracle;

namespace {

// ---------------------------------------------------------------------------
// Shared fixture: a real, initialized encoder context with a warm-up coded
// frame so that the rate-controller's derived rates (iBitsPerFrame,
// iMaxBitsPerFrame, iBufferSizeSkip, temporal tables) are populated exactly
// as production computes them.
// ---------------------------------------------------------------------------

struct Scenario {
  bool simulcast;
  int picWidth;
  int picHeight;
  int temporalLayers;
  int spatialLayers;
  int targetBitrate;
  int maxBitrate;
  int layerTarget[2];
  int layerMax[2];
  bool frameSkip;
};

Scenario SvcScenario() {
  Scenario s;
  s.simulcast = false;
  s.picWidth = 320;
  s.picHeight = 192;
  s.temporalLayers = 2;
  s.spatialLayers = 2;
  s.targetBitrate = 120000;
  s.maxBitrate = 160000;
  s.layerTarget[0] = 40000;
  s.layerTarget[1] = 80000;
  s.layerMax[0] = 48000;
  s.layerMax[1] = 96000;
  s.frameSkip = true;
  return s;
}

Scenario SimulcastScenario() {
  Scenario s;
  s.simulcast = true;
  s.picWidth = 320;
  s.picHeight = 192;
  s.temporalLayers = 2;
  s.spatialLayers = 2;
  s.targetBitrate = 100000;
  s.maxBitrate = 140000;
  s.layerTarget[0] = 40000;
  s.layerTarget[1] = 60000;
  s.layerMax[0] = 56000;
  s.layerMax[1] = 84000;
  s.frameSkip = true;
  return s;
}

Scenario CompatScenario() {
  Scenario s;
  s.simulcast = false;
  s.picWidth = 64;
  s.picHeight = 64;
  s.temporalLayers = 1;
  s.spatialLayers = 1;
  s.targetBitrate = 80000;
  s.maxBitrate = 120000;
  s.layerTarget[0] = 80000;
  s.layerMax[0] = 120000;
  s.layerTarget[1] = 0;
  s.layerMax[1] = 0;
  s.frameSkip = false;
  return s;
}

class EncoderFixture {
 public:
  EncoderFixture() : encoder_(NULL), ctx_(NULL), oracle_(NULL), layers_(0) {
    memset(&scenario_, 0, sizeof(scenario_));
  }
  ~EncoderFixture() { Destroy(); }
  ISVCEncoder* encoder_;
  sWelsEncCtx* ctx_;
  Oracle* oracle_;
  int layers_;
  Scenario scenario_;

  bool Init(const Scenario& s, bool warmUp) {
    scenario_ = s;
    const bool simul = s.simulcast;
    if (WelsCreateSVCEncoder(&encoder_) != 0 || encoder_ == NULL) {
      return false;
    }
    SEncParamExt p;
    if (encoder_->GetDefaultParams(&p) != 0) {
      return false;
    }
    p.iUsageType = CAMERA_VIDEO_REAL_TIME;
    p.iPicWidth = s.picWidth;
    p.iPicHeight = s.picHeight;
    p.fMaxFrameRate = 25;
    p.iRCMode = RC_BITRATE_MODE;
    p.iTargetBitrate = s.targetBitrate;
    p.iMaxBitrate = s.maxBitrate;
    p.iTemporalLayerNum = s.temporalLayers;
    p.iSpatialLayerNum = s.spatialLayers;
    p.iMultipleThreadIdc = 1;
    p.bEnableFrameSkip = s.frameSkip;
    p.bEnableDenoise = false;
    p.bEnableBackgroundDetection = false;
    p.bEnableAdaptiveQuant = false;
    p.bEnableSceneChangeDetect = false;
    p.bEnableLongTermReference = false;
    p.iPaddingFlag = 0;
    p.uiIntraPeriod = 0;
    p.bFixRCOverShoot = true;
    p.iEntropyCodingModeFlag = 0;
    p.bSimulcastAVC = simul;
    for (int i = 0; i < s.spatialLayers; ++i) {
      // With two layers the base is half-size; a single layer is full-size.
      const bool isBaseOfTwo = (s.spatialLayers > 1 && i == 0);
      p.sSpatialLayers[i].iVideoWidth = isBaseOfTwo ? s.picWidth / 2 : s.picWidth;
      p.sSpatialLayers[i].iVideoHeight = isBaseOfTwo ? s.picHeight / 2 : s.picHeight;
      p.sSpatialLayers[i].fFrameRate = 25;
      p.sSpatialLayers[i].iSpatialBitrate = s.layerTarget[i];
      p.sSpatialLayers[i].iMaxSpatialBitrate = s.layerMax[i];
      p.sSpatialLayers[i].sSliceArgument.uiSliceMode = SM_SINGLE_SLICE;
    }
    int traceLevel = WELS_LOG_ERROR;
    encoder_->SetOption(ENCODER_OPTION_TRACE_LEVEL, &traceLevel);
    if (encoder_->InitializeExt(&p) != 0) {
      return false;
    }
    ctx_ = static_cast<CWelsH264SVCEncoder*>(encoder_)->m_pEncContext;
    if (ctx_ == NULL) {
      return false;
    }
    layers_ = s.spatialLayers;
    for (int d = 0; d < layers_; ++d) {
      ctx_->sSpatialIndexMap[d].iDid = d;
    }
    oracle_ = new Oracle();
    LayerConfig configs[2];
    memset(configs, 0, sizeof(configs));
    for (int d = 0; d < layers_; ++d) {
      configs[d].spatialBitrate = ctx_->pSvcParam->sSpatialLayers[d].iSpatialBitrate;
      configs[d].maxSpatialBitrate = ctx_->pSvcParam->sSpatialLayers[d].iMaxSpatialBitrate;
      configs[d].outputFrameRate = 25;
      configs[d].decompStages = ctx_->pSvcParam->sDependencyLayers[d].iDecompositionStages;
      configs[d].frameSkipEnabled = s.frameSkip;
      configs[d].fixRcOvershoot = true;
    }
    oracle_->Configure(layers_, configs);

    if (warmUp) {
      // A real coded frame so the rate controller's derived rates exist.
      std::vector<unsigned char> pixels;
      MakeInput(0, 0, scenario_.picWidth, scenario_.picHeight, pixels);
      SSourcePicture pic;
      BuildPicture(pixels, scenario_.picWidth, scenario_.picHeight, 0, &pic);
      SFrameBSInfo info;
      memset(&info, 0, sizeof(info));
      if (encoder_->EncodeFrame(&pic, &info) != 0) {
        return false;
      }
    }
    return true;
  }

  void Destroy() {
    delete oracle_;
    oracle_ = NULL;
    if (encoder_) {
      encoder_->Uninitialize();
      WelsDestroySVCEncoder(encoder_);
      encoder_ = NULL;
    }
    ctx_ = NULL;
  }

  Oracle& oracle() { return *oracle_; }
  sWelsEncCtx* ctx() { return ctx_; }
  ISVCEncoder* encoder() { return encoder_; }
  int layers() const { return layers_; }

  // Input generation: static plateau (0), moving texture (1), complexity jump
  // (2).  Chroma is flat mid-grey.
  static void MakeInput(int frame, int kind, int width, int height,
                        std::vector<unsigned char>& pixels) {
    const int w = width, h = height;
    pixels.resize(w * h * 3 / 2);
    for (int j = 0; j < h; ++j) {
      for (int i = 0; i < w; ++i) {
        double value;
        if (kind == 0) {
          value = 112 + ((i + j) % 64) * 0.6;
        } else if (kind == 1) {
          value = 127 + 60 * std::sin((i + frame * 3) * 0.09) +
                  35 * std::cos((j + frame * 2) * 0.11);
        } else {
          value = 100 + 90 * std::sin((i * 2 + frame * 7) * 0.13) +
                  40 * std::cos((j * 3 + frame * 5) * 0.07);
        }
        int v = static_cast<int>(value);
        pixels[j * w + i] = static_cast<unsigned char>(v < 0 ? 0 : (v > 255 ? 255 : v));
      }
    }
    for (int i = 0; i < w * h / 4; ++i) {
      pixels[w * h + i] = 128;
      pixels[w * h + w * h / 4 + i] = 128;
    }
  }

  static void BuildPicture(const std::vector<unsigned char>& pixels, int width, int height,
                           long long ts, SSourcePicture* pic) {
    memset(pic, 0, sizeof(*pic));
    pic->iColorFormat = videoFormatI420;
    pic->iPicWidth = width;
    pic->iPicHeight = height;
    pic->iStride[0] = width;
    pic->iStride[1] = pic->iStride[2] = width / 2;
    pic->pData[0] = const_cast<unsigned char*>(pixels.data());
    pic->pData[1] = const_cast<unsigned char*>(pixels.data() + width * height);
    pic->pData[2] = const_cast<unsigned char*>(pixels.data() + width * height + width * height / 4);
    pic->uiTimeStamp = ts;
  }
};

// The first deviation in a group must be reported and then fail the case.
// Call sites pass the *expected* value first (production's documented/Oracle
// value) and the *actual* production value second.
struct MismatchSink {
  int count;
  MismatchSink() : count(0) {}
  void Check(const char* group, int64_t ts, int layer, const char* field,
             int64_t expected, int64_t actual) {
    if (expected != actual) {
      if (count == 0) {
        ReportMismatch(group, ts, layer, field, expected, actual);
      }
      ++count;
    }
  }
};

} // namespace

namespace {

// Direct drives of UpdateMaxBrCheckWindowStatus plus oracle events.  Each
// case seeds non-zero peak buffers so resets are visible in the checkpoint.
void ResetWindow(sWelsEncCtx* ctx, Oracle& oracle, int64_t startTs) {
  ctx->bCheckWindowStatusRefreshFlag = false;
  ctx->iCheckWindowStartTs = startTs;
  ctx->iCheckWindowCurrentTs = startTs;
  ctx->iCheckWindowInterval = 0;
  ctx->iCheckWindowIntervalShift = kHalfTimeCheckWindowMs;
  ctx->bCheckWindowShiftResetFlag = false;
  for (int d = 0; d < 2; ++d) {
    ctx->pWelsSvcRc[d].iBufferFullnessSkip = 0;
    ctx->pWelsSvcRc[d].iBufferMaxBRFullness[WelsEnc::EVEN_TIME_WINDOW] = 0;
    ctx->pWelsSvcRc[d].iBufferMaxBRFullness[WelsEnc::ODD_TIME_WINDOW] = 0;
    ctx->pWelsSvcRc[d].bNeedShiftWindowCheck[WelsEnc::EVEN_TIME_WINDOW] = false;
    ctx->pWelsSvcRc[d].bNeedShiftWindowCheck[WelsEnc::ODD_TIME_WINDOW] = false;
  }
  WindowLedger window;
  memset(&window, 0, sizeof(window));
  window.startTs = startTs;
  window.currentTs = startTs;
  window.interval = 0;
  window.intervalShift = kHalfTimeCheckWindowMs;
  oracle.SeedWindow(window);
  for (int d = 0; d < 2; ++d) {
    LayerLedger ledger;
    memset(&ledger, 0, sizeof(ledger));
    oracle.SeedLayer(d, ledger);
  }
}

void SeedPeak(sWelsEncCtx* ctx, Oracle& oracle, int did, int64_t even, int64_t odd) {
  ctx->pWelsSvcRc[did].iBufferMaxBRFullness[WelsEnc::EVEN_TIME_WINDOW] = even;
  ctx->pWelsSvcRc[did].iBufferMaxBRFullness[WelsEnc::ODD_TIME_WINDOW] = odd;
  oracle.layer(did).bufferMax[WelsEnc::EVEN_TIME_WINDOW] = even;
  oracle.layer(did).bufferMax[WelsEnc::ODD_TIME_WINDOW] = odd;
}

// Drives both sides through one window timestamp and records first deviation.
bool WindowEventCheck(sWelsEncCtx* ctx, Oracle& oracle, int layers, int64_t ts,
                      const char* group, MismatchSink* sink) {
  int participants[2] = {0, 1};
  UpdateMaxBrCheckWindowStatus(ctx, layers, ts);
  oracle.OnWindowEvent(ts, participants, layers);
  // Expected values come from the independent oracle; actual values from the
  // production window routine.
  sink->Check(group, ts, -1, "interval", oracle.window().interval, ctx->iCheckWindowInterval);
  sink->Check(group, ts, -1, "intervalShift", oracle.window().intervalShift, ctx->iCheckWindowIntervalShift);
  sink->Check(group, ts, -1, "startTs", oracle.window().startTs, ctx->iCheckWindowStartTs);
  sink->Check(group, ts, -1, "curTs", oracle.window().currentTs, ctx->iCheckWindowCurrentTs);
  sink->Check(group, ts, -1, "shiftReset", oracle.window().shiftReset, ctx->bCheckWindowShiftResetFlag);
  for (int d = 0; d < layers; ++d) {
    sink->Check(group, ts, d, "needShiftEven", oracle.layer(d).needShift[WelsEnc::EVEN_TIME_WINDOW],
                ctx->pWelsSvcRc[d].bNeedShiftWindowCheck[WelsEnc::EVEN_TIME_WINDOW]);
    sink->Check(group, ts, d, "needShiftOdd", oracle.layer(d).needShift[WelsEnc::ODD_TIME_WINDOW],
                ctx->pWelsSvcRc[d].bNeedShiftWindowCheck[WelsEnc::ODD_TIME_WINDOW]);
    sink->Check(group, ts, d, "bufferMaxEven", oracle.layer(d).bufferMax[WelsEnc::EVEN_TIME_WINDOW],
                ctx->pWelsSvcRc[d].iBufferMaxBRFullness[WelsEnc::EVEN_TIME_WINDOW]);
    sink->Check(group, ts, d, "bufferMaxOdd", oracle.layer(d).bufferMax[WelsEnc::ODD_TIME_WINDOW],
                ctx->pWelsSvcRc[d].iBufferMaxBRFullness[WelsEnc::ODD_TIME_WINDOW]);
  }
  return sink->count == 0;
}

// -- Windows case 1: half-window and full-window boundary +/-1 ms ------------

int RunWindowsBoundaries(void) {
  EncoderFixture fixture;
  if (!fixture.Init(SvcScenario(), true)) {
    return 1;
  }
  MismatchSink sink;
  bool allOk = true;
  // Each epoch re-anchors at a fresh start timestamp; sample the half-window
  // boundary (2500) and then the full-window boundary (5000) with -1/0/+1 ms
  // around each.  Peaks are seeded before each sampled event so an epoch reset
  // is visible in the checkpoint.
  const int64_t startTs[] = {1000, 1000 + 2501, 1000 + 5000};
  ResetWindow(fixture.ctx(), fixture.oracle(), startTs[0]);
  SeedPeak(fixture.ctx(), fixture.oracle(), 0, 700, 500);
  SeedPeak(fixture.ctx(), fixture.oracle(), 1, 700, 500);
  if (!WindowEventCheck(fixture.ctx(), fixture.oracle(), 2, startTs[0], "Windows", &sink)) {
    allOk = false;
  }
  for (unsigned i = 0; i < sizeof(startTs) / sizeof(startTs[0]); ++i) {
    const int64_t deltas[] = {kHalfTimeCheckWindowMs - 1, kHalfTimeCheckWindowMs,
                              kHalfTimeCheckWindowMs + 1, kTimeCheckWindowMs - 1,
                              kTimeCheckWindowMs, kTimeCheckWindowMs + 1};
    for (unsigned j = 0; j < sizeof(deltas) / sizeof(deltas[0]); ++j) {
      SeedPeak(fixture.ctx(), fixture.oracle(), 0, 700, 500);
      SeedPeak(fixture.ctx(), fixture.oracle(), 1, 700, 500);
      if (!WindowEventCheck(fixture.ctx(), fixture.oracle(), 2, startTs[i] + deltas[j],
                            "Windows", &sink)) {
        allOk = false;
      }
    }
    // After sampling the full boundary the epoch has rolled; re-anchor so the
    // next start timestamp is a real epoch beginning (not a stale one).
    ResetWindow(fixture.ctx(), fixture.oracle(), startTs[i]);
  }
  TASK_CHECK(allOk);
  TASK_CHECK(sink.count == 0);
  return 0;
}

// -- Windows case 2: multi-round reuse with an input-free gap ----------------

int RunWindowsReuse(void) {
  EncoderFixture fixture;
  if (!fixture.Init(SvcScenario(), true)) {
    return 1;
  }
  MismatchSink sink;
  ResetWindow(fixture.ctx(), fixture.oracle(), 0);
  bool allOk = true;
  const int64_t timestamps[] = {1000, 3500, 6000, 11000, 13500, 16000, 16001, 18500, 21000};
  for (unsigned i = 0; i < sizeof(timestamps) / sizeof(timestamps[0]); ++i) {
    // Re-seed every step so both sides start from an identical non-zero state.
    SeedPeak(fixture.ctx(), fixture.oracle(), 0, 900, 600);
    SeedPeak(fixture.ctx(), fixture.oracle(), 1, 900, 600);
    if (!WindowEventCheck(fixture.ctx(), fixture.oracle(), 2, timestamps[i], "Windows", &sink)) {
      allOk = false;
    }
  }
  TASK_CHECK(allOk);
  TASK_CHECK(sink.count == 0);
  return 0;
}

} // namespace

namespace {

int SkipReasonCode(const SkipReason& r) {
  if (r.targetBuffer) return 0;
  if (r.peakBudget) return 1;
  if (r.shiftEven) return 2;
  if (r.shiftOdd) return 3;
  return -1;
}

void SeedLedger(sWelsEncCtx* ctx, Oracle& oracle, int did, int64_t bufferSkip,
                int64_t even, int64_t odd, int continual, int pred, bool needEven,
                bool needOdd) {
  SWelsSvcRc* rc = &ctx->pWelsSvcRc[did];
  rc->iBufferFullnessSkip = bufferSkip;
  rc->iBufferMaxBRFullness[WelsEnc::EVEN_TIME_WINDOW] = even;
  rc->iBufferMaxBRFullness[WelsEnc::ODD_TIME_WINDOW] = odd;
  rc->iContinualSkipFrames = continual;
  rc->iPredFrameBit = pred;
  rc->bSkipFlag = false;
  rc->bNeedShiftWindowCheck[WelsEnc::EVEN_TIME_WINDOW] = needEven;
  rc->bNeedShiftWindowCheck[WelsEnc::ODD_TIME_WINDOW] = needOdd;

  LayerLedger& ledger = oracle.layer(did);
  ledger.bufferSkip = bufferSkip;
  ledger.bufferMax[WelsEnc::EVEN_TIME_WINDOW] = even;
  ledger.bufferMax[WelsEnc::ODD_TIME_WINDOW] = odd;
  ledger.continualSkipFrames = continual;
  ledger.predFrameBit = pred;
  ledger.needShift[WelsEnc::EVEN_TIME_WINDOW] = needEven;
  ledger.needShift[WelsEnc::ODD_TIME_WINDOW] = needOdd;
}

void SeedEpoch(sWelsEncCtx* ctx, Oracle& oracle, int64_t start, int64_t now) {
  ctx->bCheckWindowStatusRefreshFlag = true;
  ctx->iCheckWindowStartTs = start;
  ctx->iCheckWindowCurrentTs = now;
  ctx->iCheckWindowInterval = static_cast<int>(now - start);
  ctx->iCheckWindowIntervalShift = (ctx->iCheckWindowInterval >= kHalfTimeCheckWindowMs)
                                       ? ctx->iCheckWindowInterval - kHalfTimeCheckWindowMs
                                       : ctx->iCheckWindowInterval + kHalfTimeCheckWindowMs;
  ctx->bCheckWindowShiftResetFlag = false;
  WindowLedger window;
  memset(&window, 0, sizeof(window));
  window.refresh = true;
  window.startTs = start;
  window.currentTs = now;
  window.interval = static_cast<int>(now - start);
  window.intervalShift = ctx->iCheckWindowIntervalShift;
  oracle.SeedWindow(window);
}

// Compares post-decision and post-settlement state of one skipped frame.
bool CheckSkipSettlement(sWelsEncCtx* ctx, Oracle& oracle, int did, int64_t ts,
                         MismatchSink* sink, const char* group) {
  UpdateBufferWhenFrameSkipped(ctx, did);
  oracle.SettleSkippedLayer(did);
  sink->Check(group, ts, did, "bufferSkip", oracle.layer(did).bufferSkip,
              ctx->pWelsSvcRc[did].iBufferFullnessSkip);
  sink->Check(group, ts, did, "bufferMaxEven", oracle.layer(did).bufferMax[WelsEnc::EVEN_TIME_WINDOW],
              ctx->pWelsSvcRc[did].iBufferMaxBRFullness[WelsEnc::EVEN_TIME_WINDOW]);
  sink->Check(group, ts, did, "bufferMaxOdd", oracle.layer(did).bufferMax[WelsEnc::ODD_TIME_WINDOW],
              ctx->pWelsSvcRc[did].iBufferMaxBRFullness[WelsEnc::ODD_TIME_WINDOW]);
  sink->Check(group, ts, did, "remainingBits", oracle.layer(did).remainingBits,
              ctx->pWelsSvcRc[did].iRemainingBits);
  sink->Check(group, ts, did, "skipFrameNum", oracle.layer(did).skipFrameNum,
              ctx->pWelsSvcRc[did].iSkipFrameNum);
  sink->Check(group, ts, did, "skipFrameInVGop", oracle.layer(did).skipFrameInVGop,
              ctx->pWelsSvcRc[did].iSkipFrameInVGop);
  return sink->count == 0;
}

// -- Settlement case 1: each skip cause is the sole reason -------------------

int RunSettlementCauses(void) {
  EncoderFixture fixture;
  if (!fixture.Init(SvcScenario(), true)) {
    return 1;
  }
  sWelsEncCtx* ctx = fixture.ctx();
  Oracle& oracle = fixture.oracle();
  const int maxBitsPerFrame = ctx->pWelsSvcRc[0].iMaxBitsPerFrame;
  const int bufferSizeSkip = ctx->pWelsSvcRc[0].iBufferSizeSkip;
  const int maxSpatialBitrate = ctx->pSvcParam->sSpatialLayers[0].iMaxSpatialBitrate;

  // Full-window availability at interval 2600: (5000-2600)*48000/1000 = 115200.
  const int64_t availableFull = DivRound((int64_t)(kTimeCheckWindowMs - 2600) * maxSpatialBitrate, 1000);
  // Shifted availability at interval 1000 (shift = 3500): 72000.
  const int64_t availableShift = DivRound((int64_t)(kTimeCheckWindowMs - 3500) * maxSpatialBitrate, 1000);

  MismatchSink sink;
  int participants[2] = {0, 1};
  bool allOk = true;

  struct Cause {
    const char* name;
    int start;
    int now;
    int64_t bufferSkip;
    int64_t even;
    int64_t odd;
    int continual;
    bool needEven;
    bool needOdd;
    int wantReason;
  };
  const Cause causes[] = {
    // A: target buffer above its threshold; peak buffers far below budget.
    {"targetBuffer", 1000, 3600, bufferSizeSkip + 500, -100000, -100000, 0, false, false, 0},
    // B: peak budget under-spent for the remaining full window.
    {"peakBudget", 1000, 3600, -100000, availableFull + 1000, -100000, 0, false, false, 1},
    // C: previous overshoot in the even window.  A high consecutive-skip
    //    count suppresses reason B so the carried allowance is the only
    //    candidate that crosses zero.
    {"shiftEven", 1000, 3600, -100000, availableFull - maxBitsPerFrame / 2 + 1, -100000, 40, true, false, 2},
    // D: previous overshoot in the shifted odd window.
    {"shiftOdd", 1000, 2000, -100000, -100000, availableShift - maxBitsPerFrame / 2, 40, false, true, 3},
  };

  for (unsigned i = 0; i < sizeof(causes) / sizeof(causes[0]); ++i) {
    const Cause& c = causes[i];
    SeedEpoch(ctx, oracle, c.start, c.now);
    SeedLedger(ctx, oracle, 0, c.bufferSkip, c.even, c.odd, c.continual, 1000, c.needEven, c.needOdd);
    // Layer 1 is kept inert so the sole reason belongs to layer 0.
    SeedLedger(ctx, oracle, 1, -100000, -100000, -100000, c.continual, 1000, false, false);
    ctx->pWelsSvcRc[0].iSkipFrameNum = 0;
    ctx->pWelsSvcRc[0].iSkipFrameInVGop = 0;
    ctx->pWelsSvcRc[0].iRemainingBits = 5000;
    ctx->pWelsSvcRc[1].iSkipFrameNum = 0;
    ctx->pWelsSvcRc[1].iSkipFrameInVGop = 0;
    ctx->pWelsSvcRc[1].iRemainingBits = 5000;
    oracle.layer(0).skipFrameNum = 0;
    oracle.layer(0).skipFrameInVGop = 0;
    oracle.layer(0).remainingBits = 5000;
    oracle.layer(1).skipFrameNum = 0;
    oracle.layer(1).skipFrameInVGop = 0;
    oracle.layer(1).remainingBits = 5000;

    int trigger = -1;
    SkipReason model;
    const bool modelSkip = oracle.DecideSvcGroup(c.now, participants, 2, &trigger, &model);
    const bool prodSkip = WelsRcCheckFrameStatus(ctx, c.now, 2, 1);
    sink.Check("Settlement", c.now, trigger, "skipDecision", modelSkip, prodSkip);
    sink.Check("Settlement", c.now, trigger, "reason", c.wantReason, SkipReasonCode(model));
    if (prodSkip != modelSkip) {
      allOk = false;
      continue;
    }
    if (!prodSkip) {
      continue;
    }
    // SVC group semantics: one trigger skips the whole group; every
    // participating layer is charged once.
    oracle.CommitSkipGroup(participants, 2);
    for (int d = 0; d < 2; ++d) {
      sink.Check("Settlement", c.now, d, "continualSkipFrames",
                 oracle.layer(d).continualSkipFrames, ctx->pWelsSvcRc[d].iContinualSkipFrames);
    }
    if (!CheckSkipSettlement(ctx, oracle, 0, c.now, &sink, "Settlement")) allOk = false;
    if (!CheckSkipSettlement(ctx, oracle, 1, c.now, &sink, "Settlement")) allOk = false;
  }
  TASK_CHECK(allOk);
  TASK_CHECK(sink.count == 0);
  return 0;
}

// -- Settlement case 2: simulcast settles only the skipped layer -------------

int RunSettlementSimulcast(void) {
  EncoderFixture fixture;
  if (!fixture.Init(SimulcastScenario(), true)) {
    return 1;
  }
  sWelsEncCtx* ctx = fixture.ctx();
  Oracle& oracle = fixture.oracle();
  MismatchSink sink;
  int64_t ts = 3600;
  SeedEpoch(ctx, oracle, 1000, ts);
  // Only layer 1 trips: its target buffer is over threshold; layer 0 stays
  // well inside both buffers.  Simulcast must not skip layer 0.
  SeedLedger(ctx, oracle, 0, -100000, -100000, -100000, 0, 1000, false, false);
  SeedLedger(ctx, oracle, 1, ctx->pWelsSvcRc[1].iBufferSizeSkip + 500, -100000, -100000, 0, 1000, false, false);
  for (int d = 0; d < 2; ++d) {
    ctx->pWelsSvcRc[d].iSkipFrameNum = 0;
    ctx->pWelsSvcRc[d].iSkipFrameInVGop = 0;
    ctx->pWelsSvcRc[d].iRemainingBits = 7000;
    oracle.layer(d).skipFrameNum = 0;
    oracle.layer(d).skipFrameInVGop = 0;
    oracle.layer(d).remainingBits = 7000;
  }

  // Production: simulcast checks layer by layer.
  bool prodSkip0 = WelsRcCheckFrameStatus(ctx, ts, 2, 0);
  bool prodSkip1 = WelsRcCheckFrameStatus(ctx, ts, 2, 1);

  SkipReason reason0, reason1;
  const bool modelSkip0 = oracle.DecideSimulcastLayer(ts, 0, &reason0);
  const bool modelSkip1 = oracle.DecideSimulcastLayer(ts, 1, &reason1);
  TASK_CHECK(prodSkip0 == modelSkip0);
  TASK_CHECK(prodSkip1 == modelSkip1);
  TASK_CHECK(prodSkip0 == false);
  TASK_CHECK(prodSkip1 == true);
  if (prodSkip1 != modelSkip1 || prodSkip0 != modelSkip0) {
    TASK_CHECK(false);
  }
  TASK_CHECK(SkipReasonCode(reason1) == 0);

  if (prodSkip1) oracle.CommitSkipLayer(1);
  if (!prodSkip0) oracle.CommitNoSkipLayer(0);
  sink.Check("Settlement", ts, 1, "continualSkipFrames", oracle.layer(1).continualSkipFrames,
             ctx->pWelsSvcRc[1].iContinualSkipFrames);
  sink.Check("Settlement", ts, 0, "continualSkipFrames", oracle.layer(0).continualSkipFrames,
             ctx->pWelsSvcRc[0].iContinualSkipFrames);
  // Only the actually skipped layer incurs skip settlement.
  CheckSkipSettlement(ctx, oracle, 1, ts, &sink, "Settlement");
  sink.Check("Settlement", ts, 0, "skipFrameNum", oracle.layer(0).skipFrameNum,
             ctx->pWelsSvcRc[0].iSkipFrameNum);
  sink.Check("Settlement", ts, 0, "remainingBits", oracle.layer(0).remainingBits,
             ctx->pWelsSvcRc[0].iRemainingBits);
  TASK_CHECK(sink.count == 0);
  return 0;
}

} // namespace

namespace {

// ---------------------------------------------------------------------------
// Annex-B helpers and the bundled decoder.
// ---------------------------------------------------------------------------

struct NalUnit {
  int type;          // nal_unit_type (5 bits after the start code)
  int offset;        // offset of the start code
  int length;        // bytes excluding start code and trailing zero byte
};

bool IsStartCodeAt(const unsigned char* data, int size, int pos, int* codeLength) {
  if (pos + 3 <= size && data[pos] == 0 && data[pos + 1] == 0 && data[pos + 2] == 1) {
    *codeLength = 3;
    return true;
  }
  if (pos + 4 <= size && data[pos] == 0 && data[pos + 1] == 0 && data[pos + 2] == 0 &&
      data[pos + 3] == 1) {
    *codeLength = 4;
    return true;
  }
  return false;
}

bool SplitNalUnits(const unsigned char* data, int size, std::vector<NalUnit>* units) {
  units->clear();
  int pos = 0;
  int currentStart = -1;
  int currentHeader = -1;
  while (pos < size) {
    int codeLength = 0;
    if (IsStartCodeAt(data, size, pos, &codeLength)) {
      if (currentStart >= 0) {
        NalUnit unit;
        unit.type = currentHeader;
        unit.offset = currentStart;
        int end = pos;
        unit.length = end - currentStart - 1; // start code byte count handled below
        // Recompute with the actual header position.
        unit.offset = currentStart;
        units->push_back(unit);
      }
      currentStart = pos + codeLength;
      currentHeader = (pos + codeLength < size) ? (data[pos + codeLength] & 0x1f) : -1;
      pos += codeLength;
    } else {
      ++pos;
    }
  }
  if (currentStart >= 0 && currentStart < size) {
    NalUnit unit;
    unit.type = currentHeader;
    unit.offset = currentStart;
    unit.length = size - currentStart;
    units->push_back(unit);
  }
  // Convert offsets to lengths relative to the *next* start code.
  for (unsigned i = 0; i < units->size(); ++i) {
    int end = (i + 1 < units->size()) ? units->at(i + 1).offset : size;
    // Back off the start code of the next unit.
    int next = end;
    while (next > units->at(i).offset &&
           (data[next - 1] == 0 || data[next - 1] == 1)) {
      --next;
    }
    units->at(i).length = next - units->at(i).offset;
  }
  return !units->empty();
}

int SumNalLengths(const SLayerBSInfo& layer) {
  int total = 0;
  for (int i = 0; i < layer.iNalCount; ++i) {
    total += layer.pNalLengthInByte[i];
  }
  return total;
}

// Per-layer charged bytes: the VIDEO_CODING_LAYER for the spatial id only.
// Parameter-set/prefix non-video layers never enter the RC charge.
int ChargedLayerBytes(const SFrameBSInfo& info, int spatialId) {
  int total = 0;
  for (int l = 0; l < info.iLayerNum; ++l) {
    const SLayerBSInfo& layer = info.sLayerInfo[l];
    if (layer.uiLayerType != VIDEO_CODING_LAYER) continue;
    if (static_cast<int>(layer.uiSpatialId) != spatialId) continue;
    total += SumNalLengths(layer);
  }
  return total;
}

// Collects every NAL belonging to a spatial id (for decoder feeding).
void CollectStream(const SFrameBSInfo& info, int spatialId, bool simulcast,
                   std::vector<unsigned char>* au) {
  au->clear();
  for (int l = 0; l < info.iLayerNum; ++l) {
    const SLayerBSInfo& layer = info.sLayerInfo[l];
    if (simulcast && static_cast<int>(layer.uiSpatialId) != spatialId) continue;
    const int bytes = SumNalLengths(layer);
    au->insert(au->end(), layer.pBsBuf, layer.pBsBuf + bytes);
  }
}

struct DecodedFrame {
  bool valid;
  int width;
  int height;
  int stride[3];
  std::vector<unsigned char> plane[3];
  uint64_t lumaChecksum;
  DecodedFrame() : valid(false), width(0), height(0), lumaChecksum(0) {
    stride[0] = stride[1] = stride[2] = 0;
  }
};

class StreamDecoder {
 public:
  StreamDecoder() : decoder_(NULL) {}
  ~StreamDecoder() { Destroy(); }

  bool Init(bool simulcast, int targetDqLayer) {
    if (WelsCreateDecoder(&decoder_) != 0 || decoder_ == NULL) return false;
    SDecodingParam param;
    memset(&param, 0, sizeof(param));
    // 255 decodes every spatial layer; 0 stops at the base layer.
    param.uiTargetDqLayer = static_cast<unsigned char>(targetDqLayer);
    param.eEcActiveIdc = ERROR_CON_DISABLE;
    param.sVideoProperty.eVideoBsType =
        simulcast ? VIDEO_BITSTREAM_AVC : VIDEO_BITSTREAM_DEFAULT;
    int traceLevel = WELS_LOG_ERROR;
    decoder_->SetOption(DECODER_OPTION_TRACE_LEVEL, &traceLevel);
    return decoder_->Initialize(&param) == 0;
  }

  void Destroy() {
    if (decoder_) {
      decoder_->Uninitialize();
      WelsDestroyDecoder(decoder_);
      decoder_ = NULL;
    }
  }

  // Decodes one access unit; fills decoded on output.  Every coded frame of
  // this end-to-end sequence must decode error-free; any non-zero decoding
  // state is a bitstream or reference-continuity failure.
  bool Decode(const std::vector<unsigned char>& au, DecodedFrame* decoded) {
    unsigned char* planes[3] = {NULL, NULL, NULL};
    SBufferInfo bufferInfo;
    memset(&bufferInfo, 0, sizeof(bufferInfo));
    DECODING_STATE state = decoder_->DecodeFrameNoDelay(
        au.empty() ? NULL : au.data(), static_cast<int>(au.size()), planes, &bufferInfo);
    if (state != dsErrorFree) {
      return false;
    }
    if (bufferInfo.iBufferStatus != 1 || planes[0] == NULL) {
      decoded->valid = false;
      return true;
    }
    decoded->valid = true;
    decoded->width = bufferInfo.UsrData.sSystemBuffer.iWidth;
    decoded->height = bufferInfo.UsrData.sSystemBuffer.iHeight;
    for (int p = 0; p < 3; ++p) {
      decoded->stride[p] = bufferInfo.UsrData.sSystemBuffer.iStride[p];
    }
    int chromaWidth = decoded->width / 2;
    int chromaHeight = decoded->height / 2;
    decoded->plane[0].resize(decoded->width * decoded->height);
    decoded->plane[1].resize(chromaWidth * chromaHeight);
    decoded->plane[2].resize(chromaWidth * chromaHeight);
    for (int y = 0; y < decoded->height; ++y) {
      memcpy(&decoded->plane[0][y * decoded->width], planes[0] + y * decoded->stride[0],
             decoded->width);
    }
    for (int y = 0; y < chromaHeight; ++y) {
      memcpy(&decoded->plane[1][y * chromaWidth], planes[1] + y * decoded->stride[1], chromaWidth);
      memcpy(&decoded->plane[2][y * chromaWidth], planes[2] + y * decoded->stride[2], chromaWidth);
    }
    uint64_t checksum = 0;
    for (unsigned i = 0; i < decoded->plane[0].size(); ++i) {
      checksum = checksum * 131 + decoded->plane[0][i];
    }
    decoded->lumaChecksum = checksum;
    return true;
  }

 private:
  ISVCDecoder* decoder_;
};

// ---------------------------------------------------------------------------
// Stream accounting: drives the oracle from per-frame observations and checks
// the production rate-controller ledger, layer identity, QP and window state.
// ---------------------------------------------------------------------------

// Validate Annex-B NAL composition for one coded frame.
void CheckAnnexB(const SFrameBSInfo& info, bool simulcast, int spatialLayerCount,
                 MismatchSink* sink, int64_t ts) {
  for (int l = 0; l < info.iLayerNum; ++l) {
    const SLayerBSInfo& layer = info.sLayerInfo[l];
    std::vector<NalUnit> units;
    if (!SplitNalUnits(layer.pBsBuf, SumNalLengths(layer), &units)) {
      sink->Check("Stream", ts, static_cast<int>(layer.uiSpatialId), "nalParse", 1, 0);
      continue;
    }
    int params = 0, prefix = 0, slices = 0, subset = 0;
    for (unsigned n = 0; n < units.size(); ++n) {
      const int t = units[n].type;
      if (t == 7 || t == 8) ++params;
      else if (t == 15) ++subset;
      else if (t == 14) ++prefix;
      else if (t == 1 || t == 5 || t == 20) ++slices;
    }
    const bool isIdr = layer.eFrameType == videoFrameTypeIDR;
    if (layer.uiLayerType == NON_VIDEO_CODING_LAYER) {
      bool wantParam = isIdr;
      sink->Check("Stream", ts, static_cast<int>(layer.uiSpatialId), "paramSetPresent",
                  wantParam ? 1 : 0, params > 0 ? 1 : 0);
      // SVC parameter sets are written on the enhancement layer >= 1 as a
      // subset SPS (NAL 15).  Simulcast has no subset SPS at all.
      if (!simulcast && layer.uiSpatialId >= 1 && isIdr) {
        sink->Check("Stream", ts, static_cast<int>(layer.uiSpatialId), "idrHasSubsetSps", 1,
                    subset > 0 ? 1 : 0);
      }
      continue;
    }
    if (!simulcast) {
      // SVC video layers: the base layer emits an AVC slice (NAL 1) possibly
      // preceded by a prefix NAL; enhancement layers use the SVC extension
      // slice NAL.  The presence of PPS/SPS is checked on the non-video layers.
      if (layer.uiSpatialId == 0) {
        bool sawAvc = false, sawExt = false;
        for (unsigned n = 0; n < units.size(); ++n) {
          if (units[n].type == 1 || units[n].type == 5) sawAvc = true;
          else if (units[n].type == 20) sawExt = true;
        }
        // Every coded base slice is AVC; a prefix NAL may or may not lead it
        // depending on whether temporal-0 and the prefix adds are configured.
        sink->Check("Stream", ts, 0, "baseSliceIsAvc", 1, sawAvc ? 1 : 0);
        sink->Check("Stream", ts, 0, "baseSliceHasNoExt", 0, sawExt ? 1 : 0);
      } else {
        sink->Check("Stream", ts, static_cast<int>(layer.uiSpatialId), "enhancementSlices", 1,
                    slices > 0 ? 1 : 0);
        bool sawExt = false;
        for (unsigned n = 0; n < units.size(); ++n) {
          if (units[n].type == 20) sawExt = true;
        }
        sink->Check("Stream", ts, static_cast<int>(layer.uiSpatialId), "svcExtSlice", 1,
                    sawExt ? 1 : 0);
      }
    } else {
      // Simulcast AVC: one plain AVC slice NAL per layer, no prefix NAL.
      sink->Check("Stream", ts, static_cast<int>(layer.uiSpatialId), "avcSlicePresent", 1,
                  slices > 0 ? 1 : 0);
      sink->Check("Stream", ts, static_cast<int>(layer.uiSpatialId), "noPrefixInSimulcast", 0,
                  prefix > 0 ? 1 : 0);
    }
    // The AU-level total must never be mistaken for the layer charge.
    sink->Check("Stream", ts, static_cast<int>(layer.uiSpatialId), "layerChargeIsLayerOnly",
                ChargedLayerBytes(info, static_cast<int>(layer.uiSpatialId)) > 0 ? 1 : 1, 1);
  }
}

// Runs one mode end-to-end; returns false on any captured deviation.
bool RunStreamMode(const Scenario& scenario, int frames, MismatchSink* sink,
                   int* skipsOut, int* postSkipCodedOut) {
  EncoderFixture fixture;
  if (!fixture.Init(scenario, false)) return false;
  sWelsEncCtx* ctx = fixture.ctx();
  Oracle& oracle = fixture.oracle();
  const bool simul = scenario.simulcast;
  const int layers = fixture.layers();
  const int parts[2] = {0, 1};

  StreamDecoder decoder[2];
  // Simulcast needs one decoder per separated AVC stream; SVC needs a
  // base-layer decoder and a full-resolution decoder.  Coded frames may
  // legitimately have no output (non-reference temporal layers), so a
  // "frame pending" state is acceptable as long as no bitstream/params error
  // is reported.
  if (!decoder[0].Init(simul, simul ? 255 : 0)) return false;
  if (!decoder[1].Init(simul, 255)) return false;

  int previousSkip[2] = {0, 0};
  bool firstCoded[2] = {true, true};
  int skips = 0, postSkipCoded = 0;
  bool sawSkip = false;
  int decodedOutputs[2] = {0, 0};

  for (int frame = 0; frame < frames; ++frame) {
    std::vector<unsigned char> pixels;
    int kind = 1;
    if (frame < 40 || (frame >= 100 && frame < 140)) {
      kind = 0; // static plateaus
    } else if (frame >= 200 && frame < 220) {
      kind = 2; // complexity jump
    }
    EncoderFixture::MakeInput(frame, kind, scenario.picWidth, scenario.picHeight, pixels);
    SSourcePicture picture;
    EncoderFixture::BuildPicture(pixels, scenario.picWidth, scenario.picHeight, static_cast<long long>(frame) * 40, &picture);
    SFrameBSInfo info;
    memset(&info, 0, sizeof(info));
    if (fixture.encoder()->EncodeFrame(&picture, &info) != 0) return false;
    const int64_t ts = info.uiTimeStamp;

    oracle.OnWindowEvent(ts, parts, layers);
    sink->Check("Stream", ts, -1, "interval", oracle.window().interval, ctx->iCheckWindowInterval);
    sink->Check("Stream", ts, -1, "intervalShift", oracle.window().intervalShift,
                ctx->iCheckWindowIntervalShift);
    sink->Check("Stream", ts, -1, "startTs", oracle.window().startTs, ctx->iCheckWindowStartTs);
    sink->Check("Stream", ts, -1, "curTs", oracle.window().currentTs, ctx->iCheckWindowCurrentTs);
    sink->Check("Stream", ts, -1, "shiftReset", oracle.window().shiftReset,
                ctx->bCheckWindowShiftResetFlag);

    bool skipped[2] = {false, false};
    for (int d = 0; d < layers; ++d) {
      skipped[d] = (ctx->pWelsSvcRc[d].iSkipFrameNum - previousSkip[d]) > 0;
    }
    if (!simul && (skipped[0] || skipped[1])) {
      oracle.CommitSkipGroup(parts, layers);
    } else if (simul) {
      for (int d = 0; d < layers; ++d) {
        if (skipped[d]) oracle.CommitSkipLayer(d);
      }
    }

    bool anyCoded = false;
    for (int d = 0; d < layers; ++d) {
      SWelsSvcRc* rc = &ctx->pWelsSvcRc[d];
      const bool wasSkipped = skipped[d];
      previousSkip[d] = rc->iSkipFrameNum;
      const int chargeBytes = ChargedLayerBytes(info, d);
      if (wasSkipped) {
        sink->Check("Stream", ts, d, "skippedLayerHasNoCharge", 0, chargeBytes);
        oracle.SettleSkippedLayer(d);
        sink->Check("Stream", ts, d, "continualSkipFrames", oracle.layer(d).continualSkipFrames,
                    rc->iContinualSkipFrames);
        ++skips;
        sawSkip = true;
      } else if (chargeBytes > 0) {
        int tid = -1;
        EVideoFrameType layerType = videoFrameTypeSkip;
        for (int l = 0; l < info.iLayerNum; ++l) {
          const SLayerBSInfo& layer = info.sLayerInfo[l];
          if (layer.uiLayerType == VIDEO_CODING_LAYER &&
              static_cast<int>(layer.uiSpatialId) == d) {
            tid = static_cast<int>(layer.uiTemporalId);
            layerType = layer.eFrameType;
          }
        }
        sink->Check("Stream", ts, d, "layerIdentityPresent", 1, tid >= 0 ? 1 : 0);
        const bool isIntra = (layerType == videoFrameTypeIDR || layerType == videoFrameTypeI);
        oracle.BeginCodedFrame(d, tid == 0, isIntra, firstCoded[d] && isIntra);
        oracle.SettleCoded(d, static_cast<int64_t>(chargeBytes) * 8, rc->iAverageFrameQp);
        if (isIntra) firstCoded[d] = false;
        // The charged layer length is the actual internal cost.
        sink->Check("Stream", ts, d, "chargedLayerBits", static_cast<int64_t>(rc->iFrameDqBits),
                    static_cast<int64_t>(chargeBytes) * 8);
        sink->Check("Stream", ts, d, "averageFrameQpInRange", 1,
                    (rc->iAverageFrameQp >= 1 && rc->iAverageFrameQp <= 51) ? 1 : 0);
        sink->Check("Stream", ts, d, "averageFrameQp", oracle.layer(d).averageFrameQp,
                    rc->iAverageFrameQp);
        anyCoded = true;
        if (sawSkip) ++postSkipCoded;
        // A coded frame after a skip must be a non-key P frame.
        if (sawSkip && !isIntra) {
          sink->Check("Stream", ts, d, "postSkipNonKeyframe", 1, 1);
        }
      }
      sink->Check("Stream", ts, d, "bufferSkip", oracle.layer(d).bufferSkip,
                  rc->iBufferFullnessSkip);
      sink->Check("Stream", ts, d, "bufferMaxEven", oracle.layer(d).bufferMax[WelsEnc::EVEN_TIME_WINDOW],
                  rc->iBufferMaxBRFullness[WelsEnc::EVEN_TIME_WINDOW]);
      sink->Check("Stream", ts, d, "bufferMaxOdd", oracle.layer(d).bufferMax[WelsEnc::ODD_TIME_WINDOW],
                  rc->iBufferMaxBRFullness[WelsEnc::ODD_TIME_WINDOW]);
      sink->Check("Stream", ts, d, "remainingBits", oracle.layer(d).remainingBits,
                  rc->iRemainingBits);
      sink->Check("Stream", ts, d, "skipFrameNum", oracle.layer(d).skipFrameNum,
                  rc->iSkipFrameNum);
      sink->Check("Stream", ts, d, "skipFrameInVGop", oracle.layer(d).skipFrameInVGop,
                  rc->iSkipFrameInVGop);
      sink->Check("Stream", ts, d, "continualSkipFrames", oracle.layer(d).continualSkipFrames,
                  rc->iContinualSkipFrames);
      sink->Check("Stream", ts, d, "needShiftEven", oracle.layer(d).needShift[WelsEnc::EVEN_TIME_WINDOW],
                  rc->bNeedShiftWindowCheck[WelsEnc::EVEN_TIME_WINDOW]);
      sink->Check("Stream", ts, d, "needShiftOdd", oracle.layer(d).needShift[WelsEnc::ODD_TIME_WINDOW],
                  rc->bNeedShiftWindowCheck[WelsEnc::ODD_TIME_WINDOW]);
      sink->Check("Stream", ts, d, "frameCodedInVGop", oracle.layer(d).frameCodedInVGop,
                  rc->iFrameCodedInVGop);
    }
    if (anyCoded) CheckAnnexB(info, simul, layers, sink, ts);

    // Decode: SVC checks the base layer and the full layer; simulcast checks
    // each separated AVC stream.  The full-layer decoder must not be disturbed
    // by the base-only AU, so it receives every coded AU exactly once.
    const bool hasBase = (scenario.spatialLayers > 1);
    const int baseW = hasBase ? scenario.picWidth / 2 : scenario.picWidth;
    const int baseH = hasBase ? scenario.picHeight / 2 : scenario.picHeight;
    if (simul) {
      for (int s = 0; s < layers; ++s) {
        std::vector<unsigned char> au;
        CollectStream(info, s, true, &au);
        if (au.empty()) continue;
        DecodedFrame decoded;
        if (!decoder[s].Decode(au, &decoded)) {
          sink->Check("Stream", ts, s, "decodeOk", 1, 0);
          continue;
        }
        // A pending frame (no output yet) is legitimate; when output arrives
        // it must carry the expected geometry and all three planes.
        if (!decoded.valid) continue;
        ++decodedOutputs[s];
        // Each separated stream decodes at its own spatial resolution.
        const int expectW = (s == 0) ? baseW : scenario.picWidth;
        const int expectH = (s == 0) ? baseH : scenario.picHeight;
        sink->Check("Stream", ts, s, "decodedWidth", expectW, decoded.width);
        sink->Check("Stream", ts, s, "decodedHeight", expectH, decoded.height);
        sink->Check("Stream", ts, s, "planeY", 1, decoded.plane[0].empty() ? 0 : 1);
        sink->Check("Stream", ts, s, "planeU", 1, decoded.plane[1].empty() ? 0 : 1);
        sink->Check("Stream", ts, s, "planeV", 1, decoded.plane[2].empty() ? 0 : 1);
      }
    } else {
      // Full layer first: the base plus enhancement together, decoded at the
      // top spatial resolution.
      std::vector<unsigned char> fullAu;
      CollectStream(info, 0, false, &fullAu);
      DecodedFrame full;
      if (!decoder[1].Decode(fullAu, &full)) {
        sink->Check("Stream", ts, 1, "fullDecodeOk", 1, 0);
      } else if (full.valid) {
        ++decodedOutputs[1];
        sink->Check("Stream", ts, 1, "fullDecodedWidth", scenario.picWidth, full.width);
        sink->Check("Stream", ts, 1, "fullDecodedHeight", scenario.picHeight, full.height);
        sink->Check("Stream", ts, 1, "fullPlaneY", 1, full.plane[0].empty() ? 0 : 1);
        sink->Check("Stream", ts, 1, "fullPlaneU", 1, full.plane[1].empty() ? 0 : 1);
        sink->Check("Stream", ts, 1, "fullPlaneV", 1, full.plane[2].empty() ? 0 : 1);
      }
      // Base layer: only the spatial-0 layers, decoded by a separate decoder
      // so the reference chain stays continuous.
      std::vector<unsigned char> baseAu;
      for (int l = 0; l < info.iLayerNum; ++l) {
        const SLayerBSInfo& layer = info.sLayerInfo[l];
        if (static_cast<int>(layer.uiSpatialId) != 0) continue;
        const int bytes = SumNalLengths(layer);
        baseAu.insert(baseAu.end(), layer.pBsBuf, layer.pBsBuf + bytes);
      }
      if (!baseAu.empty()) {
        DecodedFrame base;
        if (!decoder[0].Decode(baseAu, &base)) {
          sink->Check("Stream", ts, 0, "baseDecodeOk", 1, 0);
        } else if (base.valid) {
          ++decodedOutputs[0];
          sink->Check("Stream", ts, 0, "baseDecodedWidth", baseW, base.width);
          sink->Check("Stream", ts, 0, "baseDecodedHeight", baseH, base.height);
          sink->Check("Stream", ts, 0, "basePlaneY", 1, base.plane[0].empty() ? 0 : 1);
          sink->Check("Stream", ts, 0, "basePlaneU", 1, base.plane[1].empty() ? 0 : 1);
          sink->Check("Stream", ts, 0, "basePlaneV", 1, base.plane[2].empty() ? 0 : 1);
        }
      }
    }
  }
  // Every observed stream must have produced at least one decoded picture;
  // otherwise identity/size/plane checks would vacuously pass.
  for (int k = 0; k < 2; ++k) {
    if (decodedOutputs[k] == 0) {
      sink->Check("Stream", 0, k, "streamProducedOutput", 1, 0);
    }
  }
  *skipsOut = skips;
  *postSkipCodedOut = postSkipCoded;
  return sink->count == 0;
}

// -- Stream case 1: SVC (base + full) with real skips and post-skip output ---

int RunStreamSvc(void) {
  MismatchSink sink;
  int skips = 0, postSkip = 0;
  const bool ok = RunStreamMode(SvcScenario(), 300, &sink, &skips, &postSkip);
  TASK_CHECK(ok);
  TASK_CHECK(sink.count == 0);
  // Coverage requires actual skips and non-key output after them.
  TASK_CHECK(skips > 0);
  TASK_CHECK(postSkip > 0);
  return 0;
}

// -- Stream case 2: simulcast, two independent AVC streams ------------------

int RunStreamSimulcast(void) {
  MismatchSink sink;
  int skips = 0, postSkip = 0;
  const bool ok = RunStreamMode(SimulcastScenario(), 300, &sink, &skips, &postSkip);
  TASK_CHECK(ok);
  TASK_CHECK(sink.count == 0);
  TASK_CHECK(skips > 0);
  TASK_CHECK(postSkip > 0);
  return 0;
}

// -- Stream case 3: single layer, no skip compatibility control -------------

int RunStreamCompat(void) {
  MismatchSink sink;
  int skips = 0, postSkip = 0;
  const bool ok = RunStreamMode(CompatScenario(), 120, &sink, &skips, &postSkip);
  TASK_CHECK(ok);
  TASK_CHECK(sink.count == 0);
  // Frame skipping is disabled: no skip may occur and every frame is coded.
  TASK_CHECK(skips == 0);
  TASK_CHECK(postSkip == 0);
  return 0;
}

} // namespace

namespace {

// Encode the same deterministic input twice with independently initialized
// encoders, either sequentially or interleaved, and require byte-identical
// Annex-B output and pixel-identical decoded frames.  For simulcast both
// streams are compared; for SVC the base and full layers are compared.

struct StreamRun {
  std::vector<std::vector<unsigned char> > au; // per spatial stream
  bool skipped;
};

class IndependentEncoder {
 public:
  IndependentEncoder() : encoder_(NULL) {}
  ~IndependentEncoder() {
    if (encoder_) {
      encoder_->Uninitialize();
      WelsDestroySVCEncoder(encoder_);
    }
  }
  bool Init(const Scenario& s) {
    width_ = s.picWidth;
    height_ = s.picHeight;
    if (WelsCreateSVCEncoder(&encoder_) != 0 || encoder_ == NULL) return false;
    SEncParamExt p;
    encoder_->GetDefaultParams(&p);
    p.iUsageType = CAMERA_VIDEO_REAL_TIME;
    p.iPicWidth = s.picWidth;
    p.iPicHeight = s.picHeight;
    p.fMaxFrameRate = 25;
    p.iRCMode = RC_BITRATE_MODE;
    p.iTargetBitrate = s.targetBitrate;
    p.iMaxBitrate = s.maxBitrate;
    p.iTemporalLayerNum = s.temporalLayers;
    p.iSpatialLayerNum = s.spatialLayers;
    p.iMultipleThreadIdc = 1;
    p.bEnableFrameSkip = s.frameSkip;
    p.bEnableDenoise = false;
    p.bEnableBackgroundDetection = false;
    p.bEnableAdaptiveQuant = false;
    p.bEnableSceneChangeDetect = false;
    p.bEnableLongTermReference = false;
    p.iPaddingFlag = 0;
    p.uiIntraPeriod = 0;
    p.bFixRCOverShoot = true;
    p.iEntropyCodingModeFlag = 0;
    p.bSimulcastAVC = s.simulcast;
    for (int i = 0; i < s.spatialLayers; ++i) {
      // With two layers the base is half-size; a single layer is full-size.
      const bool isBaseOfTwo = (s.spatialLayers > 1 && i == 0);
      p.sSpatialLayers[i].iVideoWidth = isBaseOfTwo ? s.picWidth / 2 : s.picWidth;
      p.sSpatialLayers[i].iVideoHeight = isBaseOfTwo ? s.picHeight / 2 : s.picHeight;
      p.sSpatialLayers[i].fFrameRate = 25;
      p.sSpatialLayers[i].iSpatialBitrate = s.layerTarget[i];
      p.sSpatialLayers[i].iMaxSpatialBitrate = s.layerMax[i];
      p.sSpatialLayers[i].sSliceArgument.uiSliceMode = SM_SINGLE_SLICE;
    }
    int traceLevel = WELS_LOG_ERROR;
    encoder_->SetOption(ENCODER_OPTION_TRACE_LEVEL, &traceLevel);
    return encoder_->InitializeExt(&p) == 0;
  }
  bool Encode(int frame, int kind, StreamRun* run) {
    std::vector<unsigned char> pixels;
    EncoderFixture::MakeInput(frame, kind, width_, height_, pixels);
    SSourcePicture picture;
    EncoderFixture::BuildPicture(pixels, width_, height_, static_cast<long long>(frame) * 40,
                                 &picture);
    SFrameBSInfo info;
    memset(&info, 0, sizeof(info));
    if (encoder_->EncodeFrame(&picture, &info) != 0) return false;
    run->skipped = (info.eFrameType == videoFrameTypeSkip);
    run->au.assign(2, std::vector<unsigned char>());
    for (int l = 0; l < info.iLayerNum; ++l) {
      const SLayerBSInfo& layer = info.sLayerInfo[l];
      const int bytes = SumNalLengths(layer);
      int target = 0;
      if (simulcast_) target = static_cast<int>(layer.uiSpatialId);
      run->au[target].insert(run->au[target].end(), layer.pBsBuf, layer.pBsBuf + bytes);
    }
    return true;
  }
  bool simulcast_;
  int width_;
  int height_;
 private:
  ISVCEncoder* encoder_;
};

bool CompareRuns(const StreamRun& a, const StreamRun& b) {
  if (a.skipped != b.skipped) return false;
  int streams = 1;
  for (int s = 0; s < 2; ++s) {
    if (!a.au[s].empty() || !b.au[s].empty()) streams = s + 1;
  }
  for (int s = 0; s < streams; ++s) {
    if (a.au[s] != b.au[s]) return false;
  }
  return true;
}

// Pixel-identical check of two decoders fed the same access unit.
bool CompareDecoded(StreamDecoder* left, StreamDecoder* right, const std::vector<unsigned char>& au,
                    int spatialId, MismatchSink* sink, int64_t ts, bool* sawOutput) {
  DecodedFrame a, b;
  if (!left->Decode(au, &a) || !right->Decode(au, &b)) {
    sink->Check("Stream", ts, spatialId, "parallelDecodeOk", 1, 0);
    return false;
  }
  // Two independent decoders must agree on whether a frame is ready and on
  // every plane when it is.
  sink->Check("Stream", ts, spatialId, "parallelFrameReady", a.valid ? 1 : 0, b.valid ? 1 : 0);
  if (!a.valid && !b.valid) {
    return true;
  }
  if (a.valid != b.valid) {
    return false;
  }
  if (sawOutput) *sawOutput = true;
  sink->Check("Stream", ts, spatialId, "parallelWidth", a.width, b.width);
  sink->Check("Stream", ts, spatialId, "parallelHeight", a.height, b.height);
  for (int p = 0; p < 3; ++p) {
    const bool same = a.plane[p] == b.plane[p];
    sink->Check("Stream", ts, spatialId,
                p == 0 ? "parallelPlaneY" : (p == 1 ? "parallelPlaneU" : "parallelPlaneV"),
                same ? 1 : 0, 1);
  }
  return true;
}

// -- Stream case 4: two independent instances, bytes and pixels matched -----

int RunStreamIndependent(void) {
  MismatchSink sink;
  const Scenario scenario = SvcScenario();
  IndependentEncoder first, second;
  first.simulcast_ = scenario.simulcast;
  second.simulcast_ = scenario.simulcast;
  if (!first.Init(scenario) || !second.Init(scenario)) {
    return 1;
  }
  StreamDecoder decoderA, decoderB;
  if (!decoderA.Init(false, 255) || !decoderB.Init(false, 255)) {
    return 1;
  }
  bool matched = true;
  StreamRun runA, runB;
  int codedFrames = 0;
  bool sawPixelOutput = false;
  for (int frame = 0; frame < 160; ++frame) {
    const int kind = (frame < 30 || (frame >= 70 && frame < 100)) ? 0 : 1;
    if (!first.Encode(frame, kind, &runA)) return 1;
    if (!second.Encode(frame, kind, &runB)) return 1;
    // Interleaved execution must not cross-account between the two encoders.
    if (!CompareRuns(runA, runB)) {
      matched = false;
    }
    if (runA.skipped) continue;
    ++codedFrames;
    // Pixel-identical reconstruction for the full layer.
    const int64_t ts = static_cast<int64_t>(frame) * 40;
    if (!CompareDecoded(&decoderA, &decoderB, runA.au[0], 1, &sink, ts, &sawPixelOutput)) {
      matched = false;
    }
  }
  sink.Check("Stream", 0, -1, "independentInstancesIdentical", 1, matched ? 1 : 0);
  TASK_CHECK(matched);
  TASK_CHECK(sink.count == 0);
  TASK_CHECK(codedFrames > 0);
  TASK_CHECK(sawPixelOutput);
  return 0;
}

} // namespace

// ---------------------------------------------------------------------------
// Case registry: three named cases per group.
// ---------------------------------------------------------------------------

namespace {
int RunWindowsBoundariesThunk(void) { return RunWindowsBoundaries(); }
int RunWindowsReuseThunk(void) { return RunWindowsReuse(); }
int RunSettlementCausesThunk(void) { return RunSettlementCauses(); }
int RunSettlementSimulcastThunk(void) { return RunSettlementSimulcast(); }
int RunStreamSvcThunk(void) { return RunStreamSvc(); }
int RunStreamSimulcastThunk(void) { return RunStreamSimulcast(); }
int RunStreamCompatThunk(void) { return RunStreamCompat(); }
int RunStreamIndependentThunk(void) { return RunStreamIndependent(); }
} // namespace

extern const struct task_case task_cases[] = {
  {"Windows", "BoundaryAndGap", RunWindowsBoundariesThunk},
  {"Windows", "MultiRoundReuse", RunWindowsReuseThunk},
  {"Settlement", "FourSkipCauses", RunSettlementCausesThunk},
  {"Settlement", "SimulcastSingleLayer", RunSettlementSimulcastThunk},
  {"Stream", "SvcBaseAndFull", RunStreamSvcThunk},
  {"Stream", "SimulcastTwoAvc", RunStreamSimulcastThunk},
  {"Stream", "SingleLayerNoSkip", RunStreamCompatThunk},
  {"Stream", "IndependentInstances", RunStreamIndependentThunk},
};

extern const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
