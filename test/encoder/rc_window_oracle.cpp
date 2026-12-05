#include "rc_window_oracle.h"

#include <stdio.h>
#include <string.h>

namespace RcOracle {

int64_t DivRound(int64_t x, int64_t y) {
  if (y == 0) {
    return x / (y + 1);
  }
  return (y / 2 + x) / y;
}

static int64_t Max64(int64_t a, int64_t b) { return a > b ? a : b; }

Rates DeriveRates(const LayerConfig& cfg) {
  Rates r;
  memset(&r, 0, sizeof(r));

  const int fps = cfg.outputFrameRate > 0 ? cfg.outputFrameRate : 1;
  r.bitsPerFrame = (int)DivRound(cfg.spatialBitrate, fps);
  r.maxSpatialBitrate = cfg.maxSpatialBitrate;
  r.maxBitrateSpecified = cfg.maxSpatialBitrate >= 0;
  r.maxBitsPerFrame = r.maxBitrateSpecified ? (int)DivRound(cfg.maxSpatialBitrate, fps) : 0;
  r.bufferSizeSkip = (int)DivRound((int64_t)cfg.spatialBitrate * kSkipRatioPercent, 100);
  r.gopSize = 1 << (cfg.decompStages > 0 ? cfg.decompStages : 0);
  r.gopNumberInVgop = kVgopSize / r.gopSize;
  r.frameSkipEnabled = cfg.frameSkipEnabled;
  r.fixRcOvershoot = cfg.fixRcOvershoot;
  return r;
}

Oracle::Oracle() : configured_(false), layerCount_(0) {
  memset(&window_, 0, sizeof(window_));
  window_.intervalShift = kHalfTimeCheckWindowMs;
  memset(rates_, 0, sizeof(rates_));
  memset(layers_, 0, sizeof(layers_));
}

void Oracle::Configure(int layerCount, const LayerConfig* configs) {
  layerCount_ = layerCount;
  for (int i = 0; i < layerCount; ++i) {
    rates_[i] = DeriveRates(configs[i]);
  }
  configured_ = true;
}

void Oracle::ApplyVgopReset(int did) {
  LayerLedger& L = layers_[did];
  const Rates& R = rates_[did];
  if (R.fixRcOvershoot) {
    const int leftInVgop = R.gopNumberInVgop - L.gopIndexInVGop;
    L.remainingBits -= leftInVgop * (L.lastAllocatedBits / (R.gopNumberInVgop > 0 ? R.gopNumberInVgop : 1));
  }
  if (R.fixRcOvershoot && L.remainingBits < 0) {
    // Carry the deficit instead of forgiving it.
    L.remainingBits += kVgopSize * R.bitsPerFrame;
  } else {
    L.remainingBits = kVgopSize * R.bitsPerFrame;
  }
  if (R.fixRcOvershoot) {
    L.lastAllocatedBits = L.remainingBits;
  }
  L.frameCodedInVGop = 0;
  L.gopIndexInVGop = 0;
  L.skipFrameInVGop = 0;
}

void Oracle::OnWindowEvent(int64_t timestampMs, const int* participants, int participantCount) {
  if (!window_.refresh) {
    // First event of an epoch anchors both timestamps and clears every
    // participating layer's accumulators and shift flags.
    window_.startTs = timestampMs;
    window_.currentTs = timestampMs;
    window_.refresh = true;
    for (int i = 0; i < participantCount; ++i) {
      LayerLedger& L = layers_[participants[i]];
      L.bufferSkip = 0;
      L.bufferMax[kWindowOdd] = 0;
      L.bufferMax[kWindowEven] = 0;
      L.needShift[kWindowOdd] = false;
      L.needShift[kWindowEven] = false;
    }
  } else {
    window_.currentTs = timestampMs;
  }

  window_.interval = (int)(window_.currentTs - window_.startTs);

  // Entering the second half of the full window arms exactly one shift.
  if (window_.interval >= kHalfTimeCheckWindowMs && !window_.shiftReset) {
    window_.shiftReset = true;
    for (int i = 0; i < participantCount; ++i) {
      LayerLedger& L = layers_[participants[i]];
      const bool carried = L.bufferMax[kWindowOdd] > 0 &&
                           L.bufferMax[kWindowOdd] != L.bufferMax[kWindowEven];
      L.needShift[kWindowEven] = carried;
      L.bufferMax[kWindowOdd] = 0;
    }
  }

  window_.intervalShift = window_.interval >= kHalfTimeCheckWindowMs
                              ? window_.interval - kHalfTimeCheckWindowMs
                              : window_.interval + kHalfTimeCheckWindowMs;

  // Closing the full window rewinds the epoch; a zero interval (new epoch
  // right after an IDR refresh) also lands here.
  if (window_.interval >= kTimeCheckWindowMs || window_.interval == 0) {
    window_.startTs = window_.currentTs;
    window_.interval = 0;
    window_.shiftReset = false;
    for (int i = 0; i < participantCount; ++i) {
      LayerLedger& L = layers_[participants[i]];
      L.needShift[kWindowOdd] = L.bufferMax[kWindowEven] > 0;
      L.bufferMax[kWindowEven] = 0;
    }
  }
}

SkipReason Oracle::EvaluateLayer(int did) const {
  SkipReason r;
  memset(&r, 0, sizeof(r));
  const LayerLedger& L = layers_[did];
  const Rates& R = rates_[did];
  if (!R.frameSkipEnabled || !R.maxBitrateSpecified) {
    return r;
  }

  const int sent = R.bitsPerFrame;
  const int outMax = R.maxBitsPerFrame;
  const int predTarget = (int)((DivRound(L.bufferSkip, sent) + 1) >> 1);
  const int predPeak =
      (int)((Max64(DivRound(L.bufferMax[kWindowEven], outMax), 0) + 1) >> 1);

  const int64_t availFull =
      DivRound((int64_t)(kTimeCheckWindowMs - window_.interval) * R.maxSpatialBitrate, 1000);
  const int64_t availShift =
      DivRound((int64_t)(kTimeCheckWindowMs - window_.intervalShift) * R.maxSpatialBitrate, 1000);

  const int64_t bufPeak = L.bufferMax[kWindowEven];
  const int64_t bufOdd = L.bufferMax[kWindowOdd];

  r.targetBuffer = L.continualSkipFrames <= predTarget && L.bufferSkip > R.bufferSizeSkip;
  // Reason B is only live when the peak-buffer estimate is positive: the
  // production estimate clamps a negative buffer to zero before halving, and
  // zero can never satisfy the "consecutive skips allowed" bound.
  r.peakBudget = L.continualSkipFrames <= predPeak && window_.interval > kHalfTimeCheckWindowMs &&
                 bufPeak + L.predFrameBit - availFull > 0 && bufPeak >= 0;
  r.shiftEven = window_.interval > kHalfTimeCheckWindowMs && L.needShift[kWindowEven] &&
                bufPeak + L.predFrameBit - availFull + outMax > 0;
  r.shiftOdd = window_.intervalShift > kHalfTimeCheckWindowMs && L.needShift[kWindowOdd] &&
               bufOdd + L.predFrameBit - availShift + outMax > 0;
  return r;
}

bool Oracle::DecideSvcGroup(int64_t timestampMs, const int* participants, int participantCount,
                            int* triggerDid, SkipReason* reason) {
  SkipReason localReason;
  if (reason == NULL) {
    reason = &localReason;
  }
  memset(reason, 0, sizeof(*reason));
  int localTrigger = -1;
  if (triggerDid == NULL) {
    triggerDid = &localTrigger;
  }
  *triggerDid = -1;
  if (!configured_ || !rates_[0].frameSkipEnabled) {
    return false;
  }
  // Mirror the production walk: each participant is first checked for the
  // sticky target-buffer verdict, then for its max-br reasons; the first
  // participant to trip anything skips the whole group and the scan stops.
  for (int i = 0; i < participantCount; ++i) {
    const int did = participants[i];
    if (layers_[did].pendingTargetSkip) {
      SkipReason rr = EvaluateLayer(did);
      rr.targetBuffer = true;
      *triggerDid = did;
      *reason = rr;
      return true;
    }
    const Rates& R = rates_[did];
    if (!R.maxBitrateSpecified) {
      continue;
    }
    SkipReason rr = EvaluateLayer(did);
    if (rr.any()) {
      *triggerDid = did;
      *reason = rr;
      return true;
    }
  }
  (void)timestampMs;
  return false;
}

bool Oracle::DecideSimulcastLayer(int64_t timestampMs, int did, SkipReason* reason) {
  memset(reason, 0, sizeof(*reason));
  if (!configured_ || !rates_[did].frameSkipEnabled) {
    return false;
  }
  if (layers_[did].pendingTargetSkip) {
    SkipReason rr = EvaluateLayer(did);
    rr.targetBuffer = true;
    *reason = rr;
    return true;
  }
  if (!rates_[did].maxBitrateSpecified) {
    return false;
  }
  SkipReason rr = EvaluateLayer(did);
  if (rr.any()) {
    *reason = rr;
    return true;
  }
  (void)timestampMs;
  return false;
}

void Oracle::CommitSkipGroup(const int* participants, int participantCount) {
  for (int i = 0; i < participantCount; ++i) {
    LayerLedger& L = layers_[participants[i]];
    L.pendingTargetSkip = false;
    L.skipFlag = false;
    L.continualSkipFrames++;
  }
}

void Oracle::CommitSkipLayer(int did) {
  LayerLedger& L = layers_[did];
  L.pendingTargetSkip = false;
  L.skipFlag = false;
  L.continualSkipFrames++;
}

void Oracle::CommitNoSkipLayer(int did) {
  layers_[did].skipFlag = false;
}

void Oracle::BeginCodedFrame(int did, bool temporalZero, bool isIntra, bool firstCodedFrame) {
  LayerLedger& L = layers_[did];
  L.continualSkipFrames = 0;

  if (firstCodedFrame && isIntra) {
    // RcInitRefreshParameter followed by RcInitVGop.
    L.bufferSkip = 0;
    L.bufferMax[kWindowEven] = 0;
    L.bufferMax[kWindowOdd] = 0;
    L.predFrameBit = 0;
    L.gopIndexInVGop = 0;
    if (rates_[did].fixRcOvershoot) {
      L.lastAllocatedBits = 0;
    }
    L.remainingBits = 0;
    ApplyVgopReset(did);
  }

  if (temporalZero) {
    // RcUpdateTemporalZero: restart the VGOP at a GOP boundary or on any I.
    if (L.gopIndexInVGop == rates_[did].gopNumberInVgop || isIntra) {
      ApplyVgopReset(did);
    }
    L.gopIndexInVGop++;
  }
}

void Oracle::SettleCoded(int did, int64_t chargedBits, int avgFrameQpAfter) {
  LayerLedger& L = layers_[did];
  const Rates& R = rates_[did];

  L.remainingBits -= (int)chargedBits;

  // RcTraceFrameBits: iPredFrameBit is a half/half EMA of charged bits,
  // truncated exactly as the production expression is.
  if (L.predFrameBit != 0) {
    const int64_t prior = L.predFrameBit;
    L.predFrameBit = (int)((int64_t)5 * chargedBits + (int64_t)5 * prior) / 10;
  } else {
    L.predFrameBit = (int)chargedBits;
  }

  // RcVBufferCalculationSkip runs only when frame skipping is enabled; a
  // coded frame charges both the target and the two staggered peak buffers.
  if (R.frameSkipEnabled) {
    L.bufferSkip += chargedBits - R.bitsPerFrame;
    L.bufferMax[kWindowEven] += chargedBits - R.maxBitsPerFrame;
    L.bufferMax[kWindowOdd] += chargedBits - R.maxBitsPerFrame;
  }

  L.frameDqBits = (int)chargedBits;
  L.averageFrameQp = avgFrameQpAfter;
  L.frameCodedInVGop++;
}

void Oracle::SettleSkippedLayer(int did) {
  LayerLedger& L = layers_[did];
  const Rates& R = rates_[did];
  L.bufferSkip = L.bufferSkip - R.bitsPerFrame;
  L.bufferMax[kWindowEven] -= R.maxBitsPerFrame;
  L.bufferMax[kWindowOdd] -= R.maxBitsPerFrame;
  L.bufferSkip = Max64(L.bufferSkip, 0);
  L.remainingBits += R.bitsPerFrame;
  L.skipFrameNum++;
  L.skipFrameInVGop++;
}

void ReportMismatch(const char* group, int64_t timestampMs, int layer,
                    const char* field, int64_t expected, int64_t actual) {
  printf("RC_MISMATCH group=%s ts=%lld layer=%d field=%s expected=%lld actual=%lld\n",
         group, (long long)timestampMs, layer, field, (long long)expected, (long long)actual);
  fflush(stdout);
}

} // namespace RcOracle
