/*
  task_support/sparse_room_test.cpp

  Regression + specification tests for WDL's sparse partitioned convolution
  preparation mode (WDL_SparseConvolutionEngine in WDL/convoengine.h/.cpp).

  Registered groups (see task_review/driver.c):
    normal        - sparse room: retained identity, dropped-tap sum E,
                    late echo stays at its original delay, A*E + FFT error bound,
                    Add/Advance chunk switching, real storage/MAC savings
    boundary      - tie-breaking and E, head-vs-K failure and previous
                    response preservation, independent per-channel plans
    compatibility - stock WDL_ConvolutionEngine semantics vs double direct
                    convolution, latency/frame framing, all-retained sparse
                    engine matching the stock FFT path

  Assertions use TASK_CHECK from task_review/check.h; this file registers
  task_cases/task_case_count and defines no strong main (the review driver
  supplies main and task_check). A weak fallback main + task_check are provided
  so that `bash task_support/run.sh target` (which links this file without the
  review driver) can run the same cases and print TASK_TARGET_OK on its own.
*/

#include "task_review/check.h"
#include "WDL/convoengine.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#if defined(__GNUC__) || defined(__clang__)
#define TASK_WEAK_SYMBOL __attribute__((weak))
#else
#define TASK_WEAK_SYMBOL
#endif

namespace {

// ---------------------------------------------------------------------------
// Small reference / rendering helpers (double-precision oracle is in the cases)
// ---------------------------------------------------------------------------

struct Rendered {
  std::vector<float> ch[2];
};

// Renders `in` (1 or 2 channels) through any engine exposing
// Add/Avail/Get/Advance with the WDL signatures. The signal is followed by
// flushN zero samples so the overlap-add tail is fully pulled. addN controls
// Add() fragment sizes; pullN is the Avail() want; advSlice fragments Advance.
template <class E>
Rendered renderStream(E &e, const std::vector<std::vector<float> > &in,
                      int addN, int pullN, int advSlice, int flushN) {
  const int nch = (int)in.size();
  Rendered out;
  std::vector<std::vector<float> > full(nch);
  const size_t sigLen = in[0].size();
  const size_t total = sigLen + (size_t)flushN;
  for (int c = 0; c < nch; ++c) {
    full[c].assign(total, 0.0f);
    std::copy(in[c].begin(), in[c].end(), full[c].begin());
  }

  size_t pos = 0;
  while (pos < total) {
    const int n = (int)std::min<size_t>(addN, total - pos);
    WDL_FFT_REAL *bufs[2] = {
      (WDL_FFT_REAL *)full[0].data() + pos,
      nch > 1 ? (WDL_FFT_REAL *)full[1].data() + pos : NULL
    };
    e.Add(bufs, n, nch);
    pos += (size_t)n;

    for (;;) {
      const int got = e.Avail(pullN);
      if (got <= 0) break;
      WDL_FFT_REAL **p = e.Get();
      if (!p) break;
      for (int c = 0; c < nch; ++c)
        for (int i = 0; i < got; ++i)
          out.ch[c].push_back((float)p[c][i]);
      int rem = got;
      while (rem > 0) {
        const int s = std::min(advSlice > 0 ? advSlice : got, rem);
        e.Advance(s);
        rem -= s;
      }
    }
  }
  return out;
}

static std::vector<double> directConv(const std::vector<float> &x,
                                      const std::vector<float> &h) {
  std::vector<double> y(x.size() + h.size() - 1, 0.0);
  for (size_t i = 0; i < x.size(); ++i)
    for (size_t j = 0; j < h.size(); ++j)
      y[i + j] += (double)x[i] * (double)h[j];
  return y;
}

static double maxStreamDiff(const std::vector<float> &a,
                            const std::vector<float> &b) {
  double m = 0.0;
  const size_t n = std::min(a.size(), b.size());
  for (size_t i = 0; i < n; ++i)
    m = std::max(m, std::fabs((double)a[i] - (double)b[i]));
  return m;
}

struct ChanReport {
  double eRet = 0.0;   // engine vs double convolution with the RETAINED response
  double eFull = 0.0;  // engine vs double convolution with the FULL response
  double maxDrop = 0.0; // max |conv(x, hFull-hRet)|
  int ncmp = 0;
};

static ChanReport measureChannel(const std::vector<float> &out,
                                  const std::vector<float> &x,
                                  const std::vector<float> &hFull,
                                  const std::vector<float> &hRet) {
  ChanReport r;
  const std::vector<double> yFull = directConv(x, hFull);
  const std::vector<double> yRet = directConv(x, hRet);
  const int n = (int)std::min(out.size(), std::min(yFull.size(), yRet.size()));
  r.ncmp = n;
  for (int i = 0; i < n; ++i) {
    r.eRet = std::max(r.eRet, std::fabs((double)out[i] - yRet[i]));
    r.eFull = std::max(r.eFull, std::fabs((double)out[i] - yFull[i]));
  }
  // The discarded response is hFull - hRet in the time domain.
  std::vector<float> hDrop(hFull.size());
  for (size_t i = 0; i < hFull.size(); ++i) hDrop[i] = hFull[i] - hRet[i];
  const std::vector<double> yDrop = directConv(x, hDrop);
  for (size_t i = 0; i < yDrop.size(); ++i) r.maxDrop = std::max(r.maxDrop, std::fabs(yDrop[i]));
  return r;
}

// Independent copy of the specified selection rule, used as an oracle.
struct OraclePlan {
  std::vector<int> ids;
  double E = 0.0;
  int nraw = 0;
};

static OraclePlan oraclePlan(const std::vector<float> &h, int L, int cs,
                            int K, int H) {
  OraclePlan pl;
  pl.nraw = (L + cs - 1) / cs;
  std::vector<double> score(pl.nraw, 0.0);
  for (int t = 0; t < L; ++t) score[t / cs] += std::fabs((double)h[t]);

  const int head = std::min(H, pl.nraw); // the first H partitions that exist
  std::vector<char> keep(pl.nraw, 0);
  for (int p = 0; p < head; ++p) keep[p] = 1;

  const int take = std::min(K - head, pl.nraw - head);
  for (int s = 0; s < take; ++s) {
    int best = -1;
    for (int p = head; p < pl.nraw; ++p) {
      if (keep[p]) continue;
      // Strict comparison while scanning ascending: exact ties keep the earlier id.
      if (best < 0 || score[p] > score[best]) best = p;
    }
    if (best >= 0) keep[best] = 1;
  }
  for (int p = 0; p < pl.nraw; ++p)
    if (keep[p]) pl.ids.push_back(p);
  for (int t = 0; t < L; ++t)
    if (!keep[t / cs]) pl.E += std::fabs((double)h[t]);
  return pl;
}

// Zero every raw partition not listed in ids -> the retained time response.
static std::vector<float> retainedResponse(const std::vector<float> &h, int cs,
                                           const int *ids, int nids) {
  std::vector<float> r = h;
  const int L = (int)h.size();
  const int nraw = (L + cs - 1) / cs;
  for (int p = 0; p < nraw; ++p) {
    bool kept = false;
    for (int j = 0; j < nids; ++j)
      if (ids[j] == p) { kept = true; break; }
    if (!kept)
      for (int i = p * cs; i < std::min(L, (p + 1) * cs); ++i) r[i] = 0.0f;
  }
  return r;
}

// Deterministic signed stereo test signal; every block is well above the
// engine's silence threshold so reduction counters are fully deterministic.
static void denseStereoSignal(int samples, std::vector<float> &xl,
                              std::vector<float> &xr) {
  xl.assign(samples, 0.0f);
  xr.assign(samples, 0.0f);
  for (int i = 0; i < samples; ++i) {
    const uint32_t u = (uint32_t)((uint32_t)i * 1103515245u + 12345u);
    const float v = 0.25f + 0.75f * ((float)(u & 0x7fffffff) / (float)0x7fffffff);
    xl[i] = v;
    xr[i] = -v;
  }
}

// ---------------------------------------------------------------------------
// The "sparse room" fixture:
//   fft=64 -> partition cs=32, nraw=10 raw partitions, L=320 taps.
//   Head H=2 forces partitions 0,1 (direct pulse + early reflection).
//   Partitions 2..7 are a visible low-energy hole (six +/-0.02/0.015 taps).
//   Partition 8 holds an audible signed echo AFTER the hole; partition 9 a
//   smaller tail. K=4 selects head {0,1} plus the two strongest remainders
//   {8 (echo), 9 (tail)} -> retained ids [0,1,8,9] on both channels.
// ---------------------------------------------------------------------------
static const int kRoomFft = 64;
static const int kRoomCs = kRoomFft / 2; // 32
static const int kRoomNraw = 10;
static const int kRoomL = kRoomNraw * kRoomCs; // 320
static const int kRoomK = 4;
static const int kRoomH = 2;
static const int kRoomFlush = (kRoomNraw + 2) * kRoomCs; // 384

static bool buildRoomImpulse(WDL_ImpulseBuffer &imp,
                             std::vector<float> &hL, std::vector<float> &hR) {
  if (imp.SetLength(kRoomL) != kRoomL) return false;
  imp.SetNumChannels(2, false);
  if (imp.GetNumChannels() != 2 || imp.impulses[1].GetSize() != kRoomL) return false;

  hL.assign(kRoomL, 0.0f);
  hR.assign(kRoomL, 0.0f);

  // Left channel: direct pulse + head reflection, then the hole, then echo.
  hL[0] = 1.0f;                 // partition 0 (head), delay 0
  hL[33] = 0.5f;                // partition 1 (head), delay 33
  // Partitions 2..7 are the visible low-energy hole (six tiny signed taps).
  hL[64] = 0.02f;               // partition 2
  hL[96] = -0.02f;              // partition 3
  hL[128] = 0.02f;              // partition 4
  hL[160] = -0.02f;             // partition 5
  hL[192] = 0.02f;              // partition 6
  hL[224] = -0.02f;             // partition 7
  hL[260] = 0.8f;               // partition 8 echo at original delay 8*32+4 = 260
  hL[290] = 0.3f;               // partition 9 tail at delay 9*32+2 = 290

  // Right channel: independent signed response with its own echo position/sign.
  hR[0] = -0.7f;                // partition 0 (head)
  hR[35] = 0.4f;                // partition 1 (head), delay 35
  // Partitions 2..7 hole at intra-partition offset +1.
  hR[65] = 0.015f;              // partition 2
  hR[97] = -0.015f;             // partition 3
  hR[129] = 0.015f;             // partition 4
  hR[161] = -0.015f;            // partition 5
  hR[193] = 0.015f;             // partition 6
  hR[225] = -0.015f;            // partition 7
  hR[259] = -0.65f;             // partition 8 signed echo at delay 8*32+3 = 259
  hR[288] = 0.2f;               // partition 9 tail at delay 288

  std::memcpy(imp.impulses[0].Get(), hL.data(), kRoomL * sizeof(float));
  std::memcpy(imp.impulses[1].Get(), hR.data(), kRoomL * sizeof(float));
  return true;
}

} // namespace

// ---------------------------------------------------------------------------
// Case 1 (normal): identity/E selection, echo delay/sign preservation, and the
// A*E + numerical-error bound against double-precision direct convolution.
// ---------------------------------------------------------------------------
extern "C" int case_normal_room_identity_echo_bound(void) {
  WDL_fft_init();
  WDL_ImpulseBuffer imp;
  std::vector<float> hL, hR;
  TASK_CHECK(buildRoomImpulse(imp, hL, hR));

  WDL_SparseConvolutionEngine e;
  TASK_CHECK(e.Prepare(&imp, kRoomK, kRoomH, kRoomFft) == kRoomCs);
  TASK_CHECK(e.GetLatency() == kRoomCs);       // FFT block latency unchanged
  TASK_CHECK(e.GetFFTSize() == kRoomFft);
  TASK_CHECK(e.GetChannelCount() == 2);
  TASK_CHECK(e.GetMaxRawPartitionCount() == kRoomNraw);
  TASK_CHECK(e.GetK() == kRoomK && e.GetH() == kRoomH);

  const int expectIds[2][4] = {{0, 1, 8, 9}, {0, 1, 8, 9}};
  const std::vector<float> h[2] = {hL, hR};
  double expectEch[2];
  for (int c = 0; c < 2; ++c) {
    const OraclePlan op = oraclePlan(h[c], kRoomL, kRoomCs, kRoomK, kRoomH);
    TASK_CHECK(e.GetRawPartitionCount(c) == op.nraw);
    TASK_CHECK(e.GetRetainedCount(c) == (int)op.ids.size());
    const int *ids = e.GetRetainedIndices(c);
    TASK_CHECK(ids != NULL);
    for (int j = 0; j < 4; ++j) {
      TASK_CHECK(ids[j] == expectIds[c][j]);   // hard-coded selection identity
      TASK_CHECK(ids[j] == op.ids[j]);         // agrees with independent oracle
    }
    TASK_CHECK(std::fabs(e.GetDiscardedAbsSumChannel(c) - op.E) < 1e-12);
    expectEch[c] = op.E;
  }
  const double Eall = e.GetDiscardedAbsSum();
  TASK_CHECK(std::fabs(Eall - (expectEch[0] + expectEch[1])) < 1e-12);
  TASK_CHECK(std::fabs(e.GetDiscardedAbsSumChannel(0) - 0.12) < 2e-7);
  TASK_CHECK(std::fabs(e.GetDiscardedAbsSumChannel(1) - 0.09) < 2e-7);

  // The source impulse object must be untouched by preparation.
  TASK_CHECK(std::memcmp(imp.impulses[0].Get(), hL.data(), kRoomL * sizeof(float)) == 0);
  TASK_CHECK(std::memcmp(imp.impulses[1].Get(), hR.data(), kRoomL * sizeof(float)) == 0);

  // Focused short-pulse stereo render: the audible echo must land at its
  // ORIGINAL partition delay, with the hole positions genuinely silent.
  {
    std::vector<std::vector<float> > d(2, std::vector<float>(64, 0.0f));
    d[0][0] = 1.0f;   // left short pulse, positive
    d[1][0] = 1.0f;   // right short pulse (IR carries the negative sign)
    const Rendered r = renderStream(e, d, kRoomCs, kRoomCs, kRoomCs, kRoomFlush);
    TASK_CHECK(r.ch[0].size() == 448 && r.ch[1].size() == 448); // (64+384)/32 blocks

    TASK_CHECK(std::fabs(r.ch[0][0] - 1.0f) < 1e-4);     // head tap delay 0
    TASK_CHECK(std::fabs(r.ch[0][33] - 0.5f) < 1e-4);    // head partition 1
    for (int idx : {64, 96, 128, 160, 192, 224})
      TASK_CHECK(std::fabs(r.ch[0][idx]) < 1e-3);        // visible hole removed
    TASK_CHECK(std::fabs(r.ch[0][260] - 0.8f) < 1e-4);  // echo at original delay 260
    TASK_CHECK(r.ch[0][260] > 0.5f);                     // audible

    TASK_CHECK(std::fabs(r.ch[1][0] - (-0.7f)) < 1e-4);  // signed head tap preserved
    TASK_CHECK(std::fabs(r.ch[1][35] - 0.4f) < 1e-4);
    for (int idx : {65, 97, 129, 161, 193, 225})
      TASK_CHECK(std::fabs(r.ch[1][idx]) < 1e-3);
    TASK_CHECK(std::fabs(r.ch[1][259] - (-0.65f)) < 1e-4); // signed echo at delay 259
    TASK_CHECK(r.ch[1][259] < -0.5f);                    // audible, correct sign/place

    // Numerical error of the implementation against the retained response.
    for (int c = 0; c < 2; ++c) {
      const int *ids = e.GetRetainedIndices(c);
      const std::vector<float> hRet = retainedResponse(h[c], kRoomCs, ids, 4);
      const ChanReport rep = measureChannel(r.ch[c], d[c], h[c], hRet);
      TASK_CHECK(rep.eRet < 1e-3); // float FFT vs double direct convolution
    }
  }

  // Rich signed stereo signal with amplitude ceiling A = 1.0. The theorem:
  //   |y_sparse[n] - y_full[n]| <= A * E_c + FFT numerical error.
  {
    std::vector<float> xl(256, 0.0f), xr(256, 0.0f);
    xl[0] = 1.0f; xl[1] = -0.5f; xl[2] = 0.25f; xl[5] = -0.125f;
    xl[40] = 0.7f; xl[120] = -0.3f; xl[200] = 0.4f;
    xr[0] = -1.0f; xr[1] = 0.6f; xr[3] = -0.4f; xr[41] = -0.8f;
    xr[130] = 0.25f; xr[210] = -0.5f;
    const float A = 1.0f;
    for (float v : xl) TASK_CHECK(std::fabs((double)v) <= (double)A);
    for (float v : xr) TASK_CHECK(std::fabs((double)v) <= (double)A);

    WDL_SparseConvolutionEngine e2;
    TASK_CHECK(e2.Prepare(&imp, kRoomK, kRoomH, kRoomFft) == kRoomCs);
    const std::vector<std::vector<float> > x = {xl, xr};
    const Rendered r = renderStream(e2, x, 32, 32, 32, kRoomFlush);
    TASK_CHECK(r.ch[0].size() == 640 && r.ch[1].size() == 640); // 20 fixed frames of 32

    for (int c = 0; c < 2; ++c) {
      const int *ids = e2.GetRetainedIndices(c);
      const std::vector<float> hRet = retainedResponse(h[c], kRoomCs, ids, 4);
      const ChanReport rep = measureChannel(r.ch[c], x[c], h[c], hRet);

      // Stage 1: implementation vs the RETAINED response -> numerical error bound.
      TASK_CHECK(rep.ncmp >= 256 + kRoomL - 1);
      TASK_CHECK(rep.eRet < 1e-3);
      std::printf("  [normal] ch%d eRet=%.3e eFull=%.3e maxDrop=%.3e E_c=%.6f\n",
                  c, rep.eRet, rep.eFull, rep.maxDrop, expectEch[c]);

      // The discarded convolution itself obeys |drop| <= A*E_c.
      TASK_CHECK(rep.maxDrop <= (double)A * expectEch[c] + 1e-12);
      // Stage 2: full response error <= A*E (total returned E) + numerical bound.
      TASK_CHECK(rep.eFull <= (double)A * Eall + rep.eRet + 1e-9);
      // Sharper per-channel form of the same bound.
      TASK_CHECK(rep.eFull <= (double)A * expectEch[c] + rep.eRet + 1e-9);
      // Triangle decomposition sanity: full error is drop plus numerical error.
      TASK_CHECK(rep.eFull <= rep.maxDrop + rep.eRet + 1e-9);
    }
  }
  std::printf("  [normal] room selection/E/echo/bound checks passed E=%.10f\n", Eall);
  return 0;
}

// ---------------------------------------------------------------------------
// Case 2 (normal): several Add/Avail/Advance fragment sizes must give the same
// stream, and every configuration must satisfy the error bound.
// ---------------------------------------------------------------------------
extern "C" int case_normal_chunk_switch_bound(void) {
  WDL_fft_init();
  WDL_ImpulseBuffer imp;
  std::vector<float> hL, hR;
  TASK_CHECK(buildRoomImpulse(imp, hL, hR));
  const std::vector<float> h[2] = {hL, hR};

  std::vector<float> xl(256, 0.0f), xr(256, 0.0f);
  xl[0] = 1.0f; xl[1] = -0.5f; xl[40] = 0.7f; xl[120] = -0.3f; xl[200] = 0.4f;
  xr[0] = -1.0f; xr[1] = 0.6f; xr[41] = -0.8f; xr[130] = 0.25f; xr[210] = -0.5f;
  const std::vector<std::vector<float> > x = {xl, xr};

  const int cfgs[4][3] = {{1, 1, 1}, {7, 13, 5}, {32, 32, 32}, {100, 64, 17}};
  Rendered base;
  bool haveBase = false;
  double Eall = -1.0;
  for (int ci = 0; ci < 4; ++ci) {
    WDL_SparseConvolutionEngine e;
    TASK_CHECK(e.Prepare(&imp, kRoomK, kRoomH, kRoomFft) == kRoomCs);
    Eall = e.GetDiscardedAbsSum();
    const Rendered r = renderStream(e, x, cfgs[ci][0], cfgs[ci][1], cfgs[ci][2], kRoomFlush);
    TASK_CHECK(r.ch[0].size() == 640 && r.ch[1].size() == 640);

    if (haveBase) {
      const double dL = maxStreamDiff(base.ch[0], r.ch[0]);
      const double dR = maxStreamDiff(base.ch[1], r.ch[1]);
      std::printf("  [chunk] add=%3d pull=%3d adv=%3d streamDiff L=%.3e R=%.3e\n",
                  cfgs[ci][0], cfgs[ci][1], cfgs[ci][2], dL, dR);
      TASK_CHECK(dL < 1e-12 && dR < 1e-12); // block decomposition is chunk invariant
    } else {
      base = r;
      haveBase = true;
    }

    for (int c = 0; c < 2; ++c) {
      const int *ids = e.GetRetainedIndices(c);
      const std::vector<float> hRet = retainedResponse(h[c], kRoomCs, ids, 4);
      const ChanReport rep = measureChannel(r.ch[c], x[c], h[c], hRet);
      TASK_CHECK(rep.eRet < 1e-3);
      TASK_CHECK(rep.eFull <= 1.0 * Eall + rep.eRet + 1e-9);
    }
  }
  TASK_CHECK(haveBase);
  return 0;
}

// ---------------------------------------------------------------------------
// Case 3 (normal): real persistent storage and per-block multiply-add counts.
// Dense non-silent stereo signal, one 32-sample block at a time; counter deltas
// follow the original-offset addressing ramp (a retained partition is applied
// only once its source history block exists), and steady-state deltas are
// exactly retained-slots * channels * fft bins.
// ---------------------------------------------------------------------------
extern "C" int case_normal_real_storage_and_mac_counts(void) {
  WDL_fft_init();
  WDL_ImpulseBuffer imp;
  TASK_CHECK(imp.SetLength(kRoomL) == kRoomL);
  imp.SetNumChannels(2, false);
  std::vector<float> h0(kRoomL, 0.0f), h1(kRoomL, 0.0f);
  for (int p = 0; p < kRoomNraw; ++p) {
    h0[p * kRoomCs + 2] = 0.1f + 0.01f * p;
    h1[p * kRoomCs + 5] = -(0.1f + 0.01f * p);
  }
  std::memcpy(imp.impulses[0].Get(), h0.data(), kRoomL * sizeof(float));
  std::memcpy(imp.impulses[1].Get(), h1.data(), kRoomL * sizeof(float));

  WDL_SparseConvolutionEngine eS; // K=4,H=2 -> [0,1,8,9]
  WDL_SparseConvolutionEngine eF; // K=99    -> all 10 partitions
  TASK_CHECK(eS.Prepare(&imp, 4, 2, kRoomFft) == kRoomCs);
  TASK_CHECK(eF.Prepare(&imp, 99, 2, kRoomFft) == kRoomCs);

  // Persistent spectrum memory is genuinely compact, not nblocks-sized zeros.
  TASK_CHECK(eS.GetStoredSpectrumPartitions() == 8);
  TASK_CHECK(eS.GetStoredSpectrumFloats() == 8 * kRoomFft * 2);
  TASK_CHECK(eF.GetStoredSpectrumPartitions() == 20);
  TASK_CHECK(eF.GetStoredSpectrumFloats() == 20 * kRoomFft * 2);
  TASK_CHECK(eS.GetStoredSpectrumFloats() < eF.GetStoredSpectrumFloats());

  const int B = 24;
  std::vector<float> blk0(kRoomCs), blk1(kRoomCs);
  long long cumS = 0, cumF = 0;
  const int sparseIds[4] = {0, 1, 8, 9};
  for (int b = 0; b < B; ++b) {
    for (int i = 0; i < kRoomCs; ++i) {
      const uint32_t u = (uint32_t)((uint32_t)(b * kRoomCs + i) * 1103515245u + 12345u);
      const float v = 0.25f + 0.75f * ((float)(u & 0x7fffffff) / (float)0x7fffffff);
      blk0[i] = v;
      blk1[i] = -v;
    }
    WDL_FFT_REAL *bufs[2] = {blk0.data(), blk1.data()};
    const long long beforeS = eS.GetPartitionApplyCount();
    const long long beforeF = eF.GetPartitionApplyCount();
    const long long beforeBinS = eS.GetComplexBinMultiplyCount();
    const long long beforeBinF = eF.GetComplexBinMultiplyCount();

    eS.Add(bufs, kRoomCs, 2);
    eF.Add(bufs, kRoomCs, 2);
    TASK_CHECK(eS.Avail(kRoomCs) == kRoomCs);
    TASK_CHECK(eF.Avail(kRoomCs) == kRoomCs);
    TASK_CHECK(eS.Get() != NULL && eF.Get() != NULL);
    eS.Advance(kRoomCs);
    eF.Advance(kRoomCs);

    const long long dS = eS.GetPartitionApplyCount() - beforeS;
    const long long dF = eF.GetPartitionApplyCount() - beforeF;
    TASK_CHECK(eS.GetComplexBinMultiplyCount() - beforeBinS == dS * kRoomFft);
    TASK_CHECK(eF.GetComplexBinMultiplyCount() - beforeBinF == dF * kRoomFft);
    int expectSc = 0;
    for (int j = 0; j < 4; ++j)
      if (sparseIds[j] <= b) ++expectSc; // original offset ramp
    const int expectFc = (b < kRoomNraw) ? b + 1 : kRoomNraw;
    TASK_CHECK(dS == 2LL * expectSc); // stereo: two independent channels
    TASK_CHECK(dF == 2LL * expectFc);
    cumS += dS;
    cumF += dF;

    if (b == 15) { // steady state: holes are never visited
      std::printf("  [mac] steady block b=15 sparse applies=%lld (8) full=%lld (20)\n", dS, dF);
      TASK_CHECK(dS == 8);
      TASK_CHECK(dF == 20);
    }
  }
  TASK_CHECK(eS.GetPartitionApplyCount() == cumS);
  TASK_CHECK(eF.GetPartitionApplyCount() == cumF);
  TASK_CHECK(eS.GetComplexBinMultiplyCount() == cumS * kRoomFft);
  TASK_CHECK(eF.GetComplexBinMultiplyCount() == cumF * kRoomFft);
  TASK_CHECK(eS.GetProcessedBlockCount() == 2 * B);
  TASK_CHECK(eF.GetProcessedBlockCount() == 2 * B);
  // The dropped holes remove 60% of the per-block partition reductions in
  // steady state (4 of 10 retained per channel).
  TASK_CHECK(8 * kRoomFft < 20 * kRoomFft);
  std::printf("  [mac] cumulative applies sparse=%lld full=%lld; storage %d vs %d floats\n",
              cumS, cumF, eS.GetStoredSpectrumFloats(), eF.GetStoredSpectrumFloats());
  return 0;
}

// ---------------------------------------------------------------------------
// Case 4 (boundary): exact tie-breaking (earlier partition wins) and E exact.
// fft=32 -> cs=16, nraw=8, L=128, K=4, H=2.
//   scores: p0=1.0(head), p1=0.5(head), p2=p3=p4=0.30 tie, p6=0.40,
//           p5=p7=0.20. Two free slots -> p6 then earliest of the 0.30 tie p2.
//   retained ascending: [0,1,2,6]; dropped E = 0.30+0.30+0.20+0.20 = 1.0.
// ---------------------------------------------------------------------------
extern "C" int case_boundary_tie_break_and_E(void) {
  WDL_fft_init();
  const int fft = 32, cs = 16, L = 128;
  WDL_ImpulseBuffer imp;
  TASK_CHECK(imp.SetLength(L) == L);
  std::vector<float> h(L, 0.0f);
  h[0] = 1.0f;
  h[cs + 0] = 0.5f;          // p1 at delay 16
  h[2 * cs + 0] = 0.30f;     // p2
  h[3 * cs + 3] = 0.30f;     // p3 exact tie (same |sum|, later time)
  h[4 * cs + 7] = 0.30f;     // p4 exact tie (latest)
  h[5 * cs + 0] = 0.20f;     // p5
  h[6 * cs + 0] = 0.40f;     // p6 strongest remainder
  h[7 * cs + 0] = 0.20f;     // p7
  std::memcpy(imp.impulses[0].Get(), h.data(), L * sizeof(float));

  WDL_SparseConvolutionEngine e;
  TASK_CHECK(e.Prepare(&imp, 4, 2, fft) == cs);
  TASK_CHECK(e.GetRawPartitionCount(0) == 8);
  TASK_CHECK(e.GetRetainedCount(0) == 4);
  const int *ids = e.GetRetainedIndices(0);
  const int expect[4] = {0, 1, 2, 6};
  for (int j = 0; j < 4; ++j) TASK_CHECK(ids[j] == expect[j]);

  const OraclePlan op = oraclePlan(h, L, cs, 4, 2);
  TASK_CHECK(op.ids.size() == 4);
  for (int j = 0; j < 4; ++j) TASK_CHECK(op.ids[j] == expect[j]);
  TASK_CHECK(std::fabs(e.GetDiscardedAbsSum() - op.E) < 1e-12);
  TASK_CHECK(std::fabs(e.GetDiscardedAbsSum() - 1.0) < 1e-6); // float-literal rounding

  // A different K at the same tie layout: K=5 takes p2 AND p3 (earliest two
  // of the three-way tie), leaving p4 dropped.
  WDL_SparseConvolutionEngine e2;
  TASK_CHECK(e2.Prepare(&imp, 5, 2, fft) == cs);
  TASK_CHECK(e2.GetRetainedCount(0) == 5);
  const int *ids5 = e2.GetRetainedIndices(0);
  const int expect5[5] = {0, 1, 2, 3, 6};
  for (int j = 0; j < 5; ++j) TASK_CHECK(ids5[j] == expect5[j]);
  double expE5 = 0.0;
  const int dropped5[] = {4, 5, 7};
  for (int p : dropped5)
    for (int i = p * cs; i < (p + 1) * cs; ++i) expE5 += std::fabs((double)h[i]);
  TASK_CHECK(std::fabs(e2.GetDiscardedAbsSum() - expE5) < 1e-12);
  std::printf("  [boundary] tie ids=%d,%d,%d,%d E=%.10f; K=5 ids ok E=%.10f\n",
              ids[0], ids[1], ids[2], ids[3], e.GetDiscardedAbsSum(),
              e2.GetDiscardedAbsSum());
  return 0;
}

// ---------------------------------------------------------------------------
// Case 5 (boundary): invalid re-Prepare must fail AND keep the previous response
// fully usable; a later successful re-Prepare can itself be protected by the
// same rollback rule.
// ---------------------------------------------------------------------------
extern "C" int case_boundary_failed_reprepare_keeps_previous(void) {
  WDL_fft_init();
  const int fft = 32, cs = 16, L = 128;
  WDL_ImpulseBuffer imp;
  TASK_CHECK(imp.SetLength(L) == L);
  std::vector<float> h(L, 0.0f);
  h[0] = 1.0f;
  h[cs] = 0.5f;
  h[2 * cs] = 0.30f; h[3 * cs + 3] = 0.30f; h[4 * cs + 7] = 0.30f;
  h[5 * cs] = 0.20f; h[6 * cs] = 0.40f; h[7 * cs] = 0.20f;
  std::memcpy(imp.impulses[0].Get(), h.data(), L * sizeof(float));

  WDL_SparseConvolutionEngine e;
  TASK_CHECK(e.Prepare(&imp, 4, 2, fft) == cs);
  const int *oldIds = e.GetRetainedIndices(0);
  TASK_CHECK(oldIds[0] == 0 && oldIds[1] == 1 && oldIds[2] == 2 && oldIds[3] == 6);
  const double oldE = e.GetDiscardedAbsSum();

  std::vector<float> denseL, denseR;
  denseStereoSignal(128, denseL, denseR);
  const std::vector<std::vector<float> > sig = {denseL};
  const Rendered before = renderStream(e, sig, 16, 16, 16, 160);

  // Every invalid preparation must be rejected without touching the live plan.
  TASK_CHECK(e.Prepare(&imp, 1, 2, fft) == 0);   // forced head (2) does not fit K=1
  TASK_CHECK(e.Prepare(&imp, 2, 3, fft) == 0);   // head min(3,8)=3 > K=2
  TASK_CHECK(e.Prepare(&imp, 0, 2, fft) == 0);   // K out of range
  TASK_CHECK(e.Prepare(&imp, 4, -1, fft) == 0);  // H out of range
  TASK_CHECK(e.Prepare(NULL, 4, 2, fft) == 0);   // null impulse
  TASK_CHECK(e.Prepare(&imp, 4, 2, 33) == 0);    // non-power-of-two FFT size

  // Previous response identity/E/latency are intact.
  TASK_CHECK(e.GetRetainedCount(0) == 4);
  const int *keepIds = e.GetRetainedIndices(0);
  for (int j = 0; j < 4; ++j) TASK_CHECK(keepIds[j] == oldIds[j]);
  TASK_CHECK(std::fabs(e.GetDiscardedAbsSum() - oldE) < 1e-15);
  TASK_CHECK(e.GetLatency() == cs);

  // The preserved response still renders identically after Reset (latent state
  // cleared, response kept).
  e.Reset();
  const Rendered after = renderStream(e, sig, 16, 16, 16, 160);
  TASK_CHECK(before.ch[0].size() == after.ch[0].size());
  TASK_CHECK(maxStreamDiff(before.ch[0], after.ch[0]) < 1e-12);

  // A successful re-Prepare to "keep everything" replaces the response.
  TASK_CHECK(e.Prepare(&imp, 99, 2, fft) == cs);
  TASK_CHECK(e.GetRetainedCount(0) == 8);
  TASK_CHECK(e.GetDiscardedAbsSum() == 0.0);
  for (int p = 0; p < 8; ++p) TASK_CHECK(e.GetRetainedIndices(0)[p] == p);

  // A failed re-Prepare now must preserve the all-retained response.
  TASK_CHECK(e.Prepare(&imp, 1, 9, fft) == 0); // head min(9,8)=8 > K=1
  TASK_CHECK(e.GetRetainedCount(0) == 8);
  TASK_CHECK(e.GetDiscardedAbsSum() == 0.0);
  for (int p = 0; p < 8; ++p) TASK_CHECK(e.GetRetainedIndices(0)[p] == p);
  std::printf("  [boundary] failed re-prepare preserved previous response twice\n");
  return 0;
}

// ---------------------------------------------------------------------------
// Case 6 (boundary): the same K/H apply to two independent stereo channels
// whose raw partition counts and scores differ; plans/E are per channel.
// ---------------------------------------------------------------------------
extern "C" int case_boundary_stereo_independent_plans(void) {
  WDL_fft_init();
  const int fft = 64, cs = 32;
  const int L0 = 6 * cs; // 192 -> nraw 6
  const int L1 = 8 * cs; // 256 -> nraw 8
  WDL_ImpulseBuffer imp;
  TASK_CHECK(imp.SetLength(L1) == L1);
  imp.SetNumChannels(2, false);
  // SetLength(L1) sized both channels to L1; trim conceptually by only using L0
  // taps in channel 0 and relying on the per-channel effective length... The
  // engine derives length from each buffer size, so resize channel 0 down.
  imp.impulses[0].Resize(L0);
  TASK_CHECK(imp.impulses[0].GetSize() == L0 && imp.impulses[1].GetSize() == L1);

  std::vector<float> h0(L0, 0.0f), h1(L1, 0.0f);
  for (int p = 0; p < 6; ++p) h0[p * cs + (p * 7) % cs] = 0.2f + 0.05f * ((p * 3) % 4);
  for (int p = 0; p < 8; ++p) h1[p * cs + (p * 11) % cs] = -(0.25f + 0.04f * ((p * 5) % 5));
  std::memcpy(imp.impulses[0].Get(), h0.data(), L0 * sizeof(float));
  std::memcpy(imp.impulses[1].Get(), h1.data(), L1 * sizeof(float));

  WDL_SparseConvolutionEngine e;
  TASK_CHECK(e.Prepare(&imp, 3, 2, fft) == cs);
  TASK_CHECK(e.GetChannelCount() == 2);
  TASK_CHECK(e.GetMaxRawPartitionCount() == 8);
  for (int c = 0; c < 2; ++c) {
    const std::vector<float> &h = c == 0 ? h0 : h1;
    const int L = c == 0 ? L0 : L1;
    const OraclePlan op = oraclePlan(h, L, cs, 3, 2);
    TASK_CHECK(e.GetRawPartitionCount(c) == op.nraw);
    TASK_CHECK(e.GetRetainedCount(c) == (int)op.ids.size());
    const int *ids = e.GetRetainedIndices(c);
    for (int j = 0; j < (int)op.ids.size(); ++j) TASK_CHECK(ids[j] == op.ids[j]);
    TASK_CHECK(std::fabs(e.GetDiscardedAbsSumChannel(c) - op.E) < 1e-12);
  }
  TASK_CHECK(std::fabs(e.GetDiscardedAbsSum() -
                       (e.GetDiscardedAbsSumChannel(0) + e.GetDiscardedAbsSumChannel(1))) < 1e-15);

  // H larger than a channel's raw count clamps to the existing head; with K
  // large everything is retained, and K too small for that head fails.
  TASK_CHECK(e.Prepare(&imp, 10, 20, fft) == cs);
  TASK_CHECK(e.GetRetainedCount(0) == 6 && e.GetRetainedCount(1) == 8);
  TASK_CHECK(e.GetDiscardedAbsSum() == 0.0);
  TASK_CHECK(e.Prepare(&imp, 3, 20, fft) == 0); // ch0 head clamps to 6 > K=3
  TASK_CHECK(e.GetRetainedCount(0) == 6 && e.GetRetainedCount(1) == 8); // old plan kept
  std::printf("  [boundary] stereo independent plans verified (nraw 6/8)\n");
  return 0;
}

// ---------------------------------------------------------------------------
// Case 7 (compatibility): the stock WDL_ConvolutionEngine FFT path keeps its
// latency, fixed block framing and direct-convolution accuracy.
// ---------------------------------------------------------------------------
extern "C" int case_compat_stock_engine_semantics(void) {
  WDL_fft_init();
  WDL_ImpulseBuffer imp;
  std::vector<float> hL, hR;
  TASK_CHECK(buildRoomImpulse(imp, hL, hR));
  // Use only the left response as a mono stock impulse.
  WDL_ImpulseBuffer mono;
  TASK_CHECK(mono.SetLength(kRoomL) == kRoomL);
  std::memcpy(mono.impulses[0].Get(), hL.data(), kRoomL * sizeof(float));

  WDL_ConvolutionEngine e;
  TASK_CHECK(e.SetImpulse(&mono, kRoomFft, 0, 0, false) == kRoomCs);
  TASK_CHECK(e.GetLatency() == kRoomCs);
  TASK_CHECK(e.GetFFTSize() == kRoomFft);

  std::vector<float> x(256, 0.0f);
  x[0] = 1.0f; x[1] = -0.5f; x[40] = 0.7f; x[120] = -0.3f; x[200] = 0.4f;
  const std::vector<std::vector<float> > in = {x};
  const Rendered r = renderStream(e, in, 32, 32, 32, kRoomFlush);
  TASK_CHECK(r.ch[0].size() == 640); // floor((256+384)/32)*32 fixed frame range

  const std::vector<double> y = directConv(x, hL);
  double err = 0.0;
  const int n = (int)std::min(r.ch[0].size(), y.size());
  for (int i = 0; i < n; ++i) err = std::max(err, std::fabs((double)r.ch[0][i] - y[i]));
  std::printf("  [compat] stock FFT vs double direct max err=%.3e\n", err);
  TASK_CHECK(err < 1e-4);
  TASK_CHECK(std::fabs(r.ch[0][0] - 1.0f) < 1e-4);
  TASK_CHECK(std::fabs(r.ch[0][260] - 0.8f) < 1e-4); // late echo intact in stock path
  return 0;
}

// ---------------------------------------------------------------------------
// Case 8 (compatibility): with K large enough to retain every partition, the
// sparse engine is numerically equivalent to the stock FFT engine on the same
// mono response and chunking, and reports E=0 / all original ids.
// ---------------------------------------------------------------------------
extern "C" int case_compat_all_retained_matches_stock(void) {
  WDL_fft_init();
  const int fft = 32, cs = 16, L = 128;
  WDL_ImpulseBuffer imp;
  TASK_CHECK(imp.SetLength(L) == L);
  std::vector<float> h(L, 0.0f);
  h[0] = 1.0f; h[cs] = 0.5f;
  for (int p = 2; p < 8; ++p) h[p * cs + (p * 3) % cs] = 0.1f + 0.03f * p;
  std::memcpy(imp.impulses[0].Get(), h.data(), L * sizeof(float));

  std::vector<float> xL, xR;
  denseStereoSignal(512, xL, xR); // dense signed pattern; use the left as mono
  const std::vector<std::vector<float> > in = {xL};
  const int flush = (8 + 2) * cs; // 160 -> total 672 = 42 blocks of 16

  WDL_SparseConvolutionEngine es;
  TASK_CHECK(es.Prepare(&imp, 99, 2, fft) == cs);
  TASK_CHECK(es.GetRetainedCount(0) == 8);
  TASK_CHECK(es.GetDiscardedAbsSum() == 0.0);
  for (int p = 0; p < 8; ++p) TASK_CHECK(es.GetRetainedIndices(0)[p] == p);
  const Rendered rs = renderStream(es, in, 16, 16, 16, flush);

  WDL_ConvolutionEngine est;
  TASK_CHECK(est.SetImpulse(&imp, fft, 0, 0, false) == cs);
  TASK_CHECK(est.GetLatency() == cs);
  const Rendered rst = renderStream(est, in, 16, 16, 16, flush);

  TASK_CHECK(rs.ch[0].size() == rst.ch[0].size());
  TASK_CHECK(rs.ch[0].size() == 672);
  const double d = maxStreamDiff(rs.ch[0], rst.ch[0]);
  std::printf("  [compat] all-retained sparse vs stock max diff=%.3e (len %zu)\n",
              d, rs.ch[0].size());
  TASK_CHECK(d < 1e-5);

  // And both agree with double direct convolution.
  const std::vector<double> y = directConv(xL, h);
  double errS = 0.0;
  const int n = (int)std::min(rs.ch[0].size(), y.size());
  for (int i = 0; i < n; ++i) errS = std::max(errS, std::fabs((double)rs.ch[0][i] - y[i]));
  TASK_CHECK(errS < 1e-4);
  return 0;
}

// ---------------------------------------------------------------------------
// Registration with task_review/driver.c
// ---------------------------------------------------------------------------
extern "C" const struct task_case task_cases[] = {
  {"normal",        "sparse_room_identity_echo_bound",            case_normal_room_identity_echo_bound},
  {"normal",        "chunk_switch_error_bound",                   case_normal_chunk_switch_bound},
  {"normal",        "real_storage_and_mac_counts",                case_normal_real_storage_and_mac_counts},
  {"boundary",      "tie_break_identity_and_E",                   case_boundary_tie_break_and_E},
  {"boundary",      "failed_reprepare_keeps_previous",            case_boundary_failed_reprepare_keeps_previous},
  {"boundary",      "stereo_independent_per_channel_plans",       case_boundary_stereo_independent_plans},
  {"compatibility", "stock_fft_engine_semantics",                 case_compat_stock_engine_semantics},
  {"compatibility", "all_retained_matches_stock_fft",             case_compat_all_retained_matches_stock},
};
extern "C" const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);

// ---------------------------------------------------------------------------
// Standalone fallback (used only when task_review/driver.c is not linked, i.e.
// `bash task_support/run.sh target`). The review driver provides strong
// task_check/main which override these weak definitions at link time.
// ---------------------------------------------------------------------------
extern "C" TASK_WEAK_SYMBOL int task_check(int value, const char *expr,
                                            const char *file, int line) {
  if (!value) std::fprintf(stderr, "FAIL %s:%d %s\n", file, line, expr);
  return value;
}

// The review driver's strong task_check/main override the weak definitions
// above/below when task_review/driver.c is linked by task_review/run.sh.
TASK_WEAK_SYMBOL int main(void) {
  WDL_fft_init();
  static const char *groups[] = {"normal", "boundary", "compatibility"};
  int failures = 0;
  unsigned totalCases = 0;
  for (unsigned g = 0; g < sizeof(groups) / sizeof(groups[0]); ++g) {
    unsigned ran = 0;
    for (size_t i = 0; i < task_case_count; ++i) {
      if (!task_cases[i].group || std::strcmp(task_cases[i].group, groups[g]) != 0) continue;
      const int rc = task_cases[i].run ? task_cases[i].run() : 3;
      std::printf("CASE %s %s rc=%d\n", task_cases[i].group, task_cases[i].name, rc);
      if (rc) failures = 1;
      ++ran;
      ++totalCases;
    }
    std::printf("GROUP %s cases=%u COMPLETE\n", groups[g], ran);
    if (!ran) failures = 1;
  }
  if (totalCases != task_case_count) failures = 1;
  if (failures) {
    std::puts("TASK_SPARSE_ROOM_TEST_FAILED");
    return 1;
  }
  std::printf("TASK_REVIEW_COMPLETE cases=%u\n", totalCases);
  std::puts("TASK_TARGET_OK");
  return 0;
}
