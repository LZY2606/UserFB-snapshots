#ifndef RC_WINDOW_ORACLE_H
#define RC_WINDOW_ORACLE_H

#include <stdint.h>
#include <stddef.h>

/*
 * Independent accounting model for the two staggered max-bitrate windows and
 * the frame-skip / settlement ledger of the OpenH264 bitrate controller.
 *
 * The model is driven only by timestamped window events and observed
 * per-layer income.  It never calls the production window-update, skip
 * decision or settlement routines, and its event handling is written from
 * the documented ledger semantics rather than from their branch loops.
 */

namespace RcOracle {

// Window indices.  Named distinctly from the production enum so both can be
// included in one translation unit.
enum { kWindowEven = 0, kWindowOdd = 1, kWindowTotal = 2 };

// Boundaries actually shipped by the implementation.
static const int kTimeCheckWindowMs = 5000;
static const int kHalfTimeCheckWindowMs = 2500;
static const int kVgopSize = 8;
static const int kSkipRatioPercent = 50;

// WELS_DIV_ROUND: (y/2 + x) / y, or x/(y+1) when y == 0, C truncation.
int64_t DivRound(int64_t x, int64_t y);

// Layer configuration as it reaches the rate controller.
struct LayerConfig {
  int spatialBitrate;
  int maxSpatialBitrate;    // < 0 means UNSPECIFIED_BIT_RATE
  int outputFrameRate;
  int decompStages;         // iDecompositionStages of this dependency layer
  bool frameSkipEnabled;
  bool fixRcOvershoot;
};

// Values the controller derives from a LayerConfig.
struct Rates {
  int bitsPerFrame;         // iBitsPerFrame
  int maxBitsPerFrame;      // iMaxBitsPerFrame
  int maxSpatialBitrate;
  int bufferSizeSkip;       // iBufferSizeSkip
  int gopSize;              // kiGopSize = 1 << iDecompositionStages
  int gopNumberInVgop;      // VGOP_SIZE / kiGopSize
  bool maxBitrateSpecified;
  bool frameSkipEnabled;
  bool fixRcOvershoot;
};

Rates DeriveRates(const LayerConfig& cfg);

struct WindowLedger {
  bool refresh;             // bCheckWindowStatusRefreshFlag
  int64_t startTs;          // iCheckWindowStartTs
  int64_t currentTs;        // iCheckWindowCurrentTs
  int interval;             // iCheckWindowInterval
  int intervalShift;        // iCheckWindowIntervalShift
  bool shiftReset;          // bCheckWindowShiftResetFlag
  bool needShift[kWindowTotal]; // bNeedShiftWindowCheck
};

struct LayerLedger {
  int64_t bufferSkip;                       // iBufferFullnessSkip
  int64_t bufferMax[kWindowTotal];     // iBufferMaxBRFullness
  int remainingBits;                        // iRemainingBits
  int skipFrameNum;                         // cumulative skipped frames
  int skipFrameInVGop;                      // skipped frames in current VGOP
  int continualSkipFrames;                  // consecutive skipped frames
  int predFrameBit;                         // iPredFrameBit
  int frameDqBits;                          // last charged layer bits
  int averageFrameQp;                       // iAverageFrameQp after settle
  bool pendingTargetSkip;                   // sticky bSkipFlag from settlement
  bool skipFlag;                            // decision result for this frame
  bool needShift[kWindowTotal];        // bNeedShiftWindowCheck

  // VGOP bookkeeping needed for remaining-bits resets.
  int gopIndexInVGop;
  int frameCodedInVGop;
  int lastAllocatedBits;
};

struct SkipReason {
  bool targetBuffer;
  bool peakBudget;
  bool shiftEven;
  bool shiftOdd;
  bool any() const { return targetBuffer || peakBudget || shiftEven || shiftOdd; }
};

class Oracle {
 public:
  Oracle();

  void Configure(int layerCount, const LayerConfig* configs);

  // Deterministic fixture seeding.
  void SeedWindow(const WindowLedger& w) { window_ = w; }
  void SeedLayer(int did, const LayerLedger& l) { layers_[did] = l; }

  WindowLedger& window() { return window_; }
  const WindowLedger& window() const { return window_; }
  LayerLedger& layer(int did) { return layers_[did]; }
  const LayerLedger& layer(int did) const { return layers_[did]; }

  // UpdateMaxBrCheckWindowStatus at a frame timestamp.  participants[] are
  // the dependency ids the call walked, in walk order.
  void OnWindowEvent(int64_t timestampMs, const int* participants, int participantCount);

  // WelsRcCheckFrameStatus group semantics.  On skip the first triggering
  // participant is reported; the whole participating set is committed.
  // SVC: one trigger skips the entire group.
  bool DecideSvcGroup(int64_t timestampMs, const int* participants, int participantCount,
                      int* triggerDid, SkipReason* reason);
  // Simulcast: only the layer being checked is committed.
  bool DecideSimulcastLayer(int64_t timestampMs, int did, SkipReason* reason);

  // Commit decision outcome (counter / sticky-flag portion only).
  void CommitSkipGroup(const int* participants, int participantCount);
  void CommitSkipLayer(int did);
  void CommitNoSkipLayer(int did);

  // Coded-frame lifecycle: picture init then picture info update.
  // temporalZero: uiTemporalId == 0.  isIntra: eSliceType == I_SLICE.
  // firstCodedFrame: the encoder's first Intra picture (iIdrNum == 0).
  void BeginCodedFrame(int did, bool temporalZero, bool isIntra, bool firstCodedFrame);
  // chargedBits: iLayerSize << 3 as the controller charged it.
  // avgFrameQpAfter: iAverageFrameQp after RcUpdatePictureQpBits.
  void SettleCoded(int did, int64_t chargedBits, int avgFrameQpAfter);

  // Skipped-frame settlement for one dependency layer
  // (UpdateBufferWhenFrameSkipped).
  void SettleSkippedLayer(int did);

 private:
  // Pure evaluation of the four max-br reasons for one layer.
  SkipReason EvaluateLayer(int did) const;
  void ApplyVgopReset(int did);

  bool configured_;
  int layerCount_;
  Rates rates_[2];
  WindowLedger window_;
  LayerLedger layers_[2];
};

// Prints exactly one machine-readable first-deviation line.
void ReportMismatch(const char* group, int64_t timestampMs, int layer,
                    const char* field, int64_t expected, int64_t actual);

} // namespace RcOracle

#endif // RC_WINDOW_ORACLE_H
