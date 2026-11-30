// Sparse ("prepared") FFT convolution regression tests.
//
// Verifies WDL_ConvolutionEngine::SetImpulseSparse():
//   * partition selection identity, head retention and tie-breaking
//   * the per-channel discarded-tap absolute sum E
//   * the error bound A*E against double-precision direct convolution
//   * that dropped partitions really free persistent spectrum memory and
//     remove the per-block multiply-adds (they are not zeroed and looped)
//   * original delay offsets of retained partitions (no echoes pulled early)
//   * latency / FFT block semantics and the untouched dense path
//   * failure leaves the previously prepared response in place

#include "WDL/convoengine.h"
#include "task_review/check.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

typedef std::vector<float> FVec;
typedef std::vector<FVec> FMat;

const double kFftErrTol = 1e-5; // generous per-sample bound on float FFT noise

struct EngineRun {
  FMat out;
  long long mul = 0;
  long long apply = 0;
};

// Largest absolute input sample.
double MaxAbs(const FMat &in) {
  double a = 0.0;
  for (size_t c = 0; c < in.size(); c++)
    for (size_t i = 0; i < in[c].size(); i++) {
      const double v = std::fabs((double)in[c][i]);
      if (v > a) a = v;
    }
  return a;
}

// Drives Add/Avail/Get/Advance until outn samples are produced. Feeds `chunk`
// input samples per Add and stops padding once the input is exhausted.
void RunEngine(WDL_ConvolutionEngine &e, const FMat &in, int chunk, int outn,
               EngineRun &r) {
  const int nch = (int)in.size();
  r.out.assign(nch, FVec(outn, 0.0f));
  const int inlen = nch ? (int)in[0].size() : 0;
  int pos = 0, produced = 0, guard = 0;
  std::vector<float *> ptrs(nch);
  std::vector<FVec> tail(nch);
  while (produced < outn && guard++ < 1000000) {
    int n = chunk;
    if (pos + n > inlen) n = inlen - pos;
    if (n < 0) n = 0;
    for (int c = 0; c < nch; c++) {
      if (pos < inlen)
        ptrs[c] = const_cast<float *>(&in[c][pos]);
      else
        ptrs[c] = const_cast<float *>(&in[c][0]);
    }
    // Feed a zero-padded tail once the input is used up so the FFT tail
    // (last partition's overlap) is fully flushed.
    if (nch && pos < inlen && pos + n > inlen) {
      for (int c = 0; c < nch; c++) {
        if (!tail[c].empty()) tail[c].clear();
        tail[c].assign(in[c].begin() + pos, in[c].end());
        tail[c].resize(n, 0.0f);
        ptrs[c] = tail[c].data();
      }
    } else if (nch && pos >= inlen) {
      for (int c = 0; c < nch; c++) {
        if ((int)tail[c].size() < n) tail[c].assign(n, 0.0f);
        ptrs[c] = tail[c].data();
      }
    }
    e.Add(nch ? ptrs.data() : NULL, n, nch);
    pos += n;
    const int got = e.Avail(outn - produced);
    if (got > 0) {
      float **p = e.Get();
      for (int c = 0; c < nch; c++)
        for (int i = 0; i < got && produced + i < outn; i++)
          r.out[c][produced + i] = p[c][i];
      e.Advance(got);
      produced += got;
    }
    if (n <= 0 && got <= 0) break;
  }
  r.mul = e.GetComplexMultiplyCount();
  r.apply = e.GetPartitionApplyCount();
}

// Double-precision direct convolution y[n] = sum_k x[n-k] h[k].
FVec DirectConv(const FVec &x, const FVec &h, int outn) {
  FVec y(outn, 0.0f);
  for (int n = 0; n < outn; n++) {
    double acc = 0.0;
    const int kmax = n < (int)h.size() ? n : (int)h.size() - 1;
    for (int k = 0; k <= kmax; k++) acc += (double)x[n - k] * (double)h[k];
    y[n] = (float)acc;
  }
  return y;
}

double MaxDiff(const FVec &a, const FVec &b) {
  double m = 0.0;
  const size_t n = a.size() < b.size() ? a.size() : b.size();
  for (size_t i = 0; i < n; i++) {
    const double d = std::fabs((double)a[i] - (double)b[i]);
    if (d > m) m = d;
  }
  return m;
}

// Builds the retained-only impulse from the reported kept partition ids.
FVec RetainedImpulse(const WDL_ImpulseBuffer &imp, int ch,
                     WDL_ConvolutionEngine &sparse, int chunk) {
  const int len = imp.impulses[ch].GetSize();
  FVec h(len, 0.0f);
  for (int i = 0; i < sparse.GetSparseKeptBlockCount(ch); i++) {
    const int id = sparse.GetSparseKeptBlockId(ch, i);
    for (int t = 0; t < chunk && id * chunk + t < len; t++)
      h[id * chunk + t] = imp.impulses[ch].Get()[id * chunk + t];
  }
  return h;
}

struct RoomSpec {
  int fft;
  int nblocks;
  int nch;
  int head;
  int loud_block[4]; // partition ids given a strong audible tap
};

int ChunkOf(const RoomSpec &s) { return s.fft / 2; }
int LenOf(const RoomSpec &s) { return s.nblocks * ChunkOf(s); }

// IR with a loud early "head", a couple of loud late echoes in the visible
// hole, and quiet reverberant tails everywhere else.
void BuildRoom(WDL_ImpulseBuffer &imp, const RoomSpec &s) {
  imp.SetLength(LenOf(s));
  imp.SetNumChannels(s.nch, false);
  const int chunk = ChunkOf(s);
  const int len = LenOf(s);
  for (int c = 0; c < s.nch; c++) {
    float *t = imp.impulses[c].Get();
    for (int i = 0; i < len; i++)
      t[i] = (float)(2e-3 * std::sin(i * 0.017 + c * 1.7)); // low-level tail
    for (int i = 0; i < chunk; i++) // strong head partition content
      t[i] += (float)(0.35 * std::sin(i * 0.8 + c));
    for (int k = 0; k < 4; k++) {
      const int id = s.loud_block[k];
      if (id >= 0 && id < s.nblocks)
        t[id * chunk + (id % (chunk > 1 ? chunk : 1))] +=
            (c ? -1.0f : 1.0f) * (float)(0.5 + 0.15 * k);
    }
  }
}

// Signed, non-trivial input, including a few impulses. The returned buffers
// are `total` long: siglen samples of signal followed by zeros so the engine's
// FFT tail can be flushed by feeding the whole buffer.
FMat BuildInput(int nch, int siglen, int total) {
  FMat in(nch, FVec(total, 0.0f));
  for (int c = 0; c < nch; c++)
    for (int i = 0; i < siglen && i < total; i++) {
      double v = 0.30 * std::sin(i * 0.19 + c * 1.3) +
                 0.10 * std::sin(i * 0.71 + c);
      if (i == 7 || i == 41) v += (c ? -0.6 : 0.8);
      in[c][i] = (float)v;
    }
  return in;
}

// Runs the sparse preparation once so the first group shares setup.
void MakeSparsePair(const RoomSpec &spec, int max_keep,
                    WDL_ImpulseBuffer &imp, WDL_ConvolutionEngine &sparse) {
  BuildRoom(imp, spec);
  const int r = sparse.SetImpulseSparse(&imp, max_keep, spec.head, spec.fft);
  (void)r;
}

// Sum of |tap| over the original partitions NOT in the kept set.
double ReferenceDiscardedSum(const WDL_ImpulseBuffer &imp, int ch,
                             WDL_ConvolutionEngine &sparse, int chunk) {
  const int len = imp.impulses[ch].GetSize();
  const int nb = (len + chunk - 1) / chunk;
  std::vector<char> kept(nb, 0);
  for (int i = 0; i < sparse.GetSparseKeptBlockCount(ch); i++)
    kept[sparse.GetSparseKeptBlockId(ch, i)] = 1;
  double e = 0.0;
  for (int id = 0; id < nb; id++) {
    if (kept[id]) continue;
    const int n = (len - id * chunk) < chunk ? (len - id * chunk) : chunk;
    for (int i = 0; i < n; i++)
      e += std::fabs((double)imp.impulses[ch].Get()[id * chunk + i]);
  }
  return e;
}

bool BlocksAscending(WDL_ConvolutionEngine &s, int ch) {
  int prev = -1;
  for (int i = 0; i < s.GetSparseKeptBlockCount(ch); i++) {
    const int id = s.GetSparseKeptBlockId(ch, i);
    if (id <= prev) return false;
    prev = id;
  }
  return true;
}

// ---------------------------------------------------------------------------
// normal

int CaseSelectionIdentity() {
  RoomSpec spec = {32, 40, 2, 1, {5, 9, 22, 30}};
  WDL_ImpulseBuffer imp;
  WDL_ConvolutionEngine s;
  const int r = (BuildRoom(imp, spec), s.SetImpulseSparse(&imp, 6, spec.head, spec.fft));
  TASK_CHECK(r == spec.fft / 2);
  TASK_CHECK(s.IsSparse());
  TASK_CHECK(s.GetFFTSize() == spec.fft);
  TASK_CHECK(s.GetLatency() == spec.fft / 2);
  for (int c = 0; c < spec.nch; c++) {
    TASK_CHECK(s.GetSparseKeptBlockCount(c) == 6);
    TASK_CHECK(BlocksAscending(s, c));
    // head partition 0 always present
    TASK_CHECK(s.GetSparseKeptBlockId(c, 0) == 0);
    // every explicitly loud echo survived; the quiet partitions did not
    for (int k = 0; k < 4; k++) {
      int want = spec.loud_block[k], found = 0;
      for (int i = 0; i < 6; i++)
        if (s.GetSparseKeptBlockId(c, i) == want) found = 1;
      TASK_CHECK(found);
    }
    TASK_CHECK(s.GetStoredImpulseBufferBytes(c) == 6 * spec.fft * 2 * (int)sizeof(float));
  }
  return 0;
}

int CaseErrorSum() {
  RoomSpec spec = {32, 40, 2, 1, {5, 9, 22, 30}};
  WDL_ImpulseBuffer imp;
  WDL_ConvolutionEngine s;
  TASK_CHECK((BuildRoom(imp, spec), s.SetImpulseSparse(&imp, 6, spec.head, spec.fft)) > 0);
  for (int c = 0; c < spec.nch; c++) {
    const double e = s.GetSparseDiscardedAbsSum(c);
    const double ref = ReferenceDiscardedSum(imp, c, s, ChunkOf(spec));
    TASK_CHECK(e > 0.0);
    TASK_CHECK(std::fabs(e - ref) <= 1e-5 * (1.0 + ref));
    TASK_CHECK(s.GetSparseErrorSum() >= e);
  }
  TASK_CHECK(s.GetSparseErrorSum() ==
             (s.GetSparseDiscardedAbsSum(0) > s.GetSparseDiscardedAbsSum(1)
                  ? s.GetSparseDiscardedAbsSum(0)
                  : s.GetSparseDiscardedAbsSum(1)));
  return 0;
}

int CaseErrorBound() {
  RoomSpec spec = {32, 40, 2, 1, {5, 9, 22, 30}};
  WDL_ImpulseBuffer imp;
  WDL_ConvolutionEngine s;
  TASK_CHECK((BuildRoom(imp, spec), s.SetImpulseSparse(&imp, 6, spec.head, spec.fft)) > 0);
  const int outn = 260 + LenOf(spec) + 48;
  const FMat in = BuildInput(spec.nch, 260, outn);
  const double A = MaxAbs(in);
  EngineRun run;
  RunEngine(s, in, 16, outn, run);

  for (int c = 0; c < spec.nch; c++) {
    const FVec full = DirectConv(in[c], FVec(imp.impulses[c].Get(),
                                            imp.impulses[c].Get() + LenOf(spec)), outn);
    const FVec kept = DirectConv(in[c], RetainedImpulse(imp, c, s, ChunkOf(spec)), outn);
    // Implementation vs the exact convolution with the retained response.
    const double fft_err = MaxDiff(run.out[c], kept);
    // ... and vs the full response, against the promised A*E bound.
    const double full_err = MaxDiff(run.out[c], full);
    const double bound = A * s.GetSparseDiscardedAbsSum(c);
    TASK_CHECK(fft_err <= kFftErrTol);
    TASK_CHECK(full_err <= bound + fft_err + 1e-9);
    TASK_CHECK(full_err > 0.0); // the hole is audibly present
  }
  return 0;
}

int CaseStereoIndependent() {
  RoomSpec spec = {32, 40, 2, 0, {2, 11, 19, 27}};
  WDL_ImpulseBuffer imp;
  WDL_ConvolutionEngine s;
  TASK_CHECK((BuildRoom(imp, spec), s.SetImpulseSparse(&imp, 4, spec.head, spec.fft)) > 0);
  // Each loud echo is positive in ch0 and negative in ch1, so the per-channel
  // spectra must remain independent (no left/right matrix mixing).
  const int outn = 200 + LenOf(spec) + 32;
  const FMat in = BuildInput(spec.nch, 200, outn);
  EngineRun run;
  RunEngine(s, in, 13, outn, run);
  for (int c = 0; c < spec.nch; c++) {
    const FVec kept = DirectConv(in[c], RetainedImpulse(imp, c, s, ChunkOf(spec)), outn);
    TASK_CHECK(MaxDiff(run.out[c], kept) <= kFftErrTol);
    // A cross-mixed channel would correlate with the other input channel's IR.
    const FVec wrong = DirectConv(in[1 - c],
                                  RetainedImpulse(imp, 1 - c, s, ChunkOf(spec)), outn);
    TASK_CHECK(MaxDiff(run.out[c], wrong) > 1e-3);
  }
  return 0;
}

// ---------------------------------------------------------------------------
// boundary

int CaseTieBreak() {
  // Equal-energy partitions: the earlier one wins the remaining slots.
  const int fft = 32, chunk = 16, len = chunk * 8;
  WDL_ImpulseBuffer imp;
  imp.SetLength(len);
  imp.SetNumChannels(1, false);
  float *t = imp.impulses[0].Get();
  for (int i = 0; i < len; i++) t[i] = 0.0f;
  const int loud[8] = {1, 0, 0, 0, 0, 0, 0, 0}; // block 0 is the only non-tied one
  for (int b = 0; b < 8; b++)
    t[b * chunk + b] = loud[b] ? 0.5f : 0.25f; // blocks 1..7 all score 0.25

  WDL_ConvolutionEngine s;
  TASK_CHECK(s.SetImpulseSparse(&imp, 4, 0, fft) > 0);
  // 4 slots: block 0 (0.5) then the three earliest tied blocks (1, 2, 3).
  const int want[4] = {0, 1, 2, 3};
  TASK_CHECK(s.GetSparseKeptBlockCount(0) == 4);
  for (int i = 0; i < 4; i++) TASK_CHECK(s.GetSparseKeptBlockId(0, i) == want[i]);
  // Discarded = blocks 4..7, each 0.25.
  TASK_CHECK(std::fabs(s.GetSparseDiscardedAbsSum(0) - 4.0 * 0.25) < 1e-6);
  return 0;
}

int CaseHeadRetention() {
  RoomSpec spec = {32, 40, 1, 0, {-1, -1, -1, -1}}; // nothing loud -> all tails
  WDL_ImpulseBuffer imp;
  BuildRoom(imp, spec);
  WDL_ConvolutionEngine s;
  TASK_CHECK(s.SetImpulseSparse(&imp, 5, 5, spec.fft) > 0);
  TASK_CHECK(s.GetSparseKeptBlockCount(0) == 5);
  for (int i = 0; i < 5; i++) TASK_CHECK(s.GetSparseKeptBlockId(0, i) == i);

  // Head partitions win over louder later ones when they are mandatory.
  const int fft = 32, chunk = 16, len = chunk * 6;
  WDL_ImpulseBuffer h;
  h.SetLength(len);
  h.SetNumChannels(1, false);
  float *t = h.impulses[0].Get();
  memset(t, 0, len * sizeof(float));
  t[5 * chunk + 1] = 10.0f; // far louder than block 0
  t[0] = 0.01f;
  WDL_ConvolutionEngine hs;
  TASK_CHECK(hs.SetImpulseSparse(&h, 2, 2, fft) > 0);
  TASK_CHECK(hs.GetSparseKeptBlockId(0, 0) == 0);
  TASK_CHECK(hs.GetSparseKeptBlockId(0, 1) == 1); // block 1 exists (len spans 6)
  TASK_CHECK(hs.GetSparseKeptBlockCount(0) == 2);
  return 0;
}

int CaseHeadTooBigFails() {
  RoomSpec spec = {32, 40, 2, 0, {3, 7, 11, 15}};
  WDL_ImpulseBuffer imp;
  BuildRoom(imp, spec);
  WDL_ConvolutionEngine s;
  TASK_CHECK(s.SetImpulseSparse(&imp, 9, 2, spec.fft) > 0);
  const int keep0 = s.GetSparseKeptBlockCount(0);
  const double e1 = s.GetSparseDiscardedAbsSum(1);
  const int before = s.GetStoredImpulseBufferBytes();

  // head_keep (7) > max_keep (5): must fail and keep the old response.
  TASK_CHECK(s.SetImpulseSparse(&imp, 5, 7, spec.fft) < 0);
  TASK_CHECK(s.GetSparseKeptBlockCount(0) == keep0);
  TASK_CHECK(s.GetSparseDiscardedAbsSum(1) == e1);
  TASK_CHECK(s.GetStoredImpulseBufferBytes() == before);
  TASK_CHECK(s.IsSparse());
  return 0;
}

int CaseHeadCountsExisting() {
  // Only two partitions exist; asking to force-keep ten is fine as long as
  // max_keep holds the two that actually exist.
  const int fft = 32, chunk = 16, len = chunk * 2;
  WDL_ImpulseBuffer imp;
  imp.SetLength(len);
  imp.SetNumChannels(1, false);
  memset(imp.impulses[0].Get(), 0, len * sizeof(float));
  imp.impulses[0].Get()[0] = 1.0f;
  WDL_ConvolutionEngine s;
  TASK_CHECK(s.SetImpulseSparse(&imp, 2, 10, fft) > 0);
  TASK_CHECK(s.GetSparseKeptBlockCount(0) == 2);
  // ... but max_keep smaller than the existing head must fail.
  TASK_CHECK(s.SetImpulseSparse(&imp, 1, 10, fft) < 0);
  return 0;
}

int CaseKeepEverything() {
  RoomSpec spec = {64, 20, 2, 3, {4, 9, 14, 18}};
  WDL_ImpulseBuffer imp;
  BuildRoom(imp, spec);
  WDL_ConvolutionEngine s;
  TASK_CHECK(s.SetImpulseSparse(&imp, spec.nblocks, spec.head, spec.fft) > 0);
  TASK_CHECK(s.GetSparseErrorSum() == 0.0);
  for (int c = 0; c < spec.nch; c++) {
    TASK_CHECK(s.GetSparseKeptBlockCount(c) == spec.nblocks);
    for (int i = 0; i < spec.nblocks; i++) TASK_CHECK(s.GetSparseKeptBlockId(c, i) == i);
    TASK_CHECK(s.GetSparseDiscardedAbsSum(c) == 0.0);
  }
  // With nothing discarded, sparse processing is exactly the dense one.
  WDL_ConvolutionEngine d;
  d.SetImpulse(&imp, spec.fft);
  const int outn = 220 + LenOf(spec) + 40;
  const FMat in = BuildInput(spec.nch, 220, outn);
  EngineRun ds, ss;
  RunEngine(d, in, 16, outn, ds);
  RunEngine(s, in, 16, outn, ss);
  for (int c = 0; c < spec.nch; c++)
    TASK_CHECK(MaxDiff(ds.out[c], ss.out[c]) <= 1e-6);
  TASK_CHECK(ds.mul == ss.mul);
  TASK_CHECK(ds.apply == ss.apply);
  return 0;
}

int CaseMaxKeepZero() {
  RoomSpec spec = {32, 24, 1, 0, {2, 5, 9, 13}};
  WDL_ImpulseBuffer imp;
  BuildRoom(imp, spec);
  WDL_ConvolutionEngine s;
  TASK_CHECK(s.SetImpulseSparse(&imp, 0, 0, spec.fft) > 0);
  TASK_CHECK(s.GetSparseKeptBlockCount(0) == 0);
  TASK_CHECK(s.GetStoredImpulseBufferBytes(0) == 0);
  TASK_CHECK(s.IsSparse());
  TASK_CHECK(s.GetSparseDiscardedAbsSum(0) > 0.0);
  const int outn = 120;
  const FMat in = BuildInput(1, 120, outn);
  EngineRun run;
  RunEngine(s, in, 8, outn, run);
  for (int i = 0; i < 120; i++) TASK_CHECK(run.out[0][i] == 0.0f);
  TASK_CHECK(run.apply == 0);
  TASK_CHECK(run.mul == 0);
  return 0;
}

// ---------------------------------------------------------------------------
// compatibility

int CaseLatencyAndOffsets() {
  RoomSpec spec = {32, 40, 1, 1, {8, 17, 26, 35}};
  WDL_ImpulseBuffer imp;
  BuildRoom(imp, spec);
  const int keep = 5;
  WDL_ConvolutionEngine s;
  TASK_CHECK(s.SetImpulseSparse(&imp, keep, spec.head, spec.fft) > 0);
  // Latency and FFT size keep their dense meaning.
  TASK_CHECK(s.GetLatency() == spec.fft / 2);
  TASK_CHECK(s.GetFFTSize() == spec.fft);

  // A unit impulse at input n=M lands at n=M+ir_delay; a retained late
  // partition must not be pulled earlier by the dropped middle partitions.
  const int M = 320;
  const int outn = M + LenOf(spec) + 8;
  FMat in(1, FVec(outn, 0.0f));
  in[0][M] = 1.0f;
  EngineRun run;
  RunEngine(s, in, 16, outn, run);
  const FVec kept = DirectConv(in[0], RetainedImpulse(imp, 0, s, ChunkOf(spec)), outn);
  TASK_CHECK(MaxDiff(run.out[0], kept) <= kFftErrTol);

  // Every retained partition contributes at its original absolute offset.
  for (int i = 0; i < s.GetSparseKeptBlockCount(0); i++) {
    const int id = s.GetSparseKeptBlockId(0, i);
    const int off = M + id * ChunkOf(spec);
    float peak = 0.0f;
    for (int t = 0; t < ChunkOf(spec) && off + t < outn; t++)
      if (std::fabs(run.out[0][off + t]) > std::fabs(peak)) peak = run.out[0][off + t];
    TASK_CHECK(std::fabs(peak) > 1e-3f);
  }
  return 0;
}

int CaseMemoryAndWorkSaved() {
  RoomSpec spec = {32, 40, 1, 1, {6, 12, 25, 33}};
  WDL_ImpulseBuffer imp;
  BuildRoom(imp, spec);
  WDL_ConvolutionEngine d, s;
  TASK_CHECK(d.SetImpulse(&imp, spec.fft) == spec.fft / 2);
  TASK_CHECK(s.SetImpulseSparse(&imp, 5, spec.head, spec.fft) > 0);

  // Persistent spectrum memory really shrinks (holes are not zeroed blocks).
  const int per_block = spec.fft * 2 * (int)sizeof(float);
  TASK_CHECK(s.GetStoredImpulseBufferBytes(0) == 5 * per_block);
  TASK_CHECK(s.GetStoredImpulseBufferBytes(0) < d.GetStoredImpulseBufferBytes(0));
  TASK_CHECK(d.GetStoredImpulseBufferBytes(0) >= spec.nblocks * per_block);

  const int outn = 400 + LenOf(spec) + 32;
  const FMat in = BuildInput(1, 400, outn);
  EngineRun dr, sr;
  d.ResetConvolutionCounters();
  RunEngine(d, in, 16, outn, dr);
  s.ResetConvolutionCounters();
  RunEngine(s, in, 16, outn, sr);
  TASK_CHECK(dr.apply > 0 && sr.apply > 0);
  TASK_CHECK(sr.apply < dr.apply);
  TASK_CHECK(sr.mul < dr.mul);
  // Cost tracks exactly the retained partition count feeding the reduction.
  TASK_CHECK(sr.mul == 5 * (long long)spec.fft * (long long)(sr.apply / 5));
  TASK_CHECK(dr.mul == (long long)spec.nblocks * (long long)spec.fft *
                            (long long)(dr.apply / spec.nblocks));
  return 0;
}

int CaseAddAdvanceSizes() {
  RoomSpec spec = {32, 32, 2, 1, {5, 11, 19, 27}};
  WDL_ImpulseBuffer imp;
  BuildRoom(imp, spec);
  WDL_ConvolutionEngine ref;
  TASK_CHECK(ref.SetImpulseSparse(&imp, 4, spec.head, spec.fft) > 0);
  const int outn = 260 + LenOf(spec) + 16;
  const FMat in = BuildInput(spec.nch, 260, outn);
  EngineRun base;
  RunEngine(ref, in, 16, outn, base);
  const int chunks[] = {1, 3, 7, 16, 17, 64, 100};
  for (size_t k = 0; k < sizeof(chunks) / sizeof(chunks[0]); k++) {
    WDL_ConvolutionEngine s;
    TASK_CHECK(s.SetImpulseSparse(&imp, 4, spec.head, spec.fft) > 0);
    EngineRun r;
    RunEngine(s, in, chunks[k], outn, r);
    for (int c = 0; c < spec.nch; c++)
      TASK_CHECK(MaxDiff(r.out[c], base.out[c]) <= 1e-6);
    TASK_CHECK(r.mul == base.mul);
    TASK_CHECK(r.apply == base.apply);
  }
  return 0;
}

int CaseDenseUnaffected() {
  // Dense mode keeps its original meaning after using sparse mode on the
  // same engine object, and the sparse accessors report the identity map.
  RoomSpec spec = {32, 24, 2, 1, {4, 9, 14, 20}};
  WDL_ImpulseBuffer imp;
  BuildRoom(imp, spec);
  WDL_ConvolutionEngine s;
  TASK_CHECK(s.SetImpulseSparse(&imp, 4, spec.head, spec.fft) > 0);
  TASK_CHECK(s.IsSparse());
  TASK_CHECK(s.SetImpulse(&imp, spec.fft) == spec.fft / 2);
  TASK_CHECK(!s.IsSparse());
  TASK_CHECK(s.GetSparseErrorSum() == 0.0);
  TASK_CHECK(s.GetStoredImpulseBlockCount(0) == spec.nblocks);
  for (int i = 0; i < spec.nblocks; i++) TASK_CHECK(s.GetStoredImpulseBlockId(0, i) == i);
  TASK_CHECK(s.GetStoredImpulseBufferBytes(0) >= spec.nblocks * spec.fft * 2 * (int)sizeof(float));

  const int outn = 180 + LenOf(spec) + 32;
  const FMat in = BuildInput(spec.nch, 180, outn);
  EngineRun run;
  RunEngine(s, in, 16, outn, run);
  for (int c = 0; c < spec.nch; c++) {
    FVec h(imp.impulses[c].Get(), imp.impulses[c].Get() + LenOf(spec));
    TASK_CHECK(MaxDiff(run.out[c], DirectConv(in[c], h, outn)) <= kFftErrTol);
  }
  return 0;
}

int CaseImpulseOffset() {
  // impulse_sample_offset shifts the response start. Sparse selection operates
  // on the offset window, so Sparse must be exactly dense SetImpulse over that
  // window. (Past the window end dense and sparse differ only by dense reading
  // the un-offset continuation of a short IR, which is not part of the bound.)
  RoomSpec spec = {32, 40, 1, 1, {5, 9, 22, 30}};
  WDL_ImpulseBuffer imp;
  BuildRoom(imp, spec);
  const int off = 3 * ChunkOf(spec);
  const int slen = LenOf(spec) - off;

  WDL_ConvolutionEngine d, s;
  TASK_CHECK(d.SetImpulse(&imp, spec.fft, off) == spec.fft / 2);
  TASK_CHECK(s.SetImpulseSparse(&imp, 6, spec.head, spec.fft, off) > 0);
  TASK_CHECK(s.GetSparseKeptBlockId(0, 0) == 0); // head now starts at the offset
  TASK_CHECK(s.GetStoredImpulseBufferBytes(0) ==
             s.GetSparseKeptBlockCount(0) * spec.fft * 2 * (int)sizeof(float));

  const int siglen = 240;
  const int outn = siglen + slen + 24;
  const FMat in = BuildInput(1, siglen, outn);
  EngineRun dr, sr;
  RunEngine(d, in, 16, outn, dr);
  RunEngine(s, in, 16, outn, sr);

  // Exact over the full offset window: sparse is dense applied to that window.
  FVec h(slen);
  for (int i = 0; i < slen; i++) h[i] = imp.impulses[0].Get()[off + i];
  const FVec ref = DirectConv(in[0], h, outn);
  TASK_CHECK(MaxDiff(dr.out[0], ref) <= kFftErrTol);

  FVec hkept(slen, 0.0f);
  for (int i = 0; i < s.GetSparseKeptBlockCount(0); i++) {
    const int id = s.GetSparseKeptBlockId(0, i);
    for (int t = 0; t < ChunkOf(spec) && id * ChunkOf(spec) + t < slen; t++)
      hkept[id * ChunkOf(spec) + t] = h[id * ChunkOf(spec) + t];
  }
  const FVec keptref = DirectConv(in[0], hkept, outn);
  TASK_CHECK(MaxDiff(sr.out[0], keptref) <= kFftErrTol);
  const double bound = MaxAbs(in) * s.GetSparseDiscardedAbsSum(0);
  TASK_CHECK(MaxDiff(sr.out[0], ref) <= bound + kFftErrTol);

  // The discarded sum is measured on the offset window only.
  const double e = s.GetSparseDiscardedAbsSum(0);
  double refsum = 0.0;
  std::vector<char> kept((slen + ChunkOf(spec) - 1) / ChunkOf(spec), 0);
  for (int i = 0; i < s.GetSparseKeptBlockCount(0); i++)
    kept[s.GetSparseKeptBlockId(0, i)] = 1;
  for (int id = 0; id < (int)kept.size(); id++) {
    if (kept[id]) continue;
    const int n = slen - id * ChunkOf(spec);
    for (int i = 0; i < n && i < ChunkOf(spec); i++)
      refsum += std::fabs((double)imp.impulses[0].Get()[off + id * ChunkOf(spec) + i]);
  }
  TASK_CHECK(std::fabs(e - refsum) <= 1e-5 * (1.0 + refsum));
  return 0;
}

int CaseResetAndReuse() {
  RoomSpec spec = {32, 40, 1, 1, {5, 9, 22, 30}};
  WDL_ImpulseBuffer imp;
  BuildRoom(imp, spec);
  WDL_ConvolutionEngine s;
  TASK_CHECK(s.SetImpulseSparse(&imp, 6, spec.head, spec.fft) > 0);
  const int outn = 200 + LenOf(spec) + 24;
  const FMat in = BuildInput(1, 200, outn);
  EngineRun a;
  RunEngine(s, in, 16, outn, a);
  s.Reset();
  EngineRun b;
  RunEngine(s, in, 16, outn, b);
  TASK_CHECK(MaxDiff(a.out[0], b.out[0]) <= 1e-6);
  return 0;
}

int CaseUnsupportedReturns() {
  RoomSpec spec = {32, 16, 2, 0, {-1, -1, -1, -1}};
  WDL_ImpulseBuffer imp;
  BuildRoom(imp, spec);
  WDL_ConvolutionEngine s;
  // Invalid FFT size.
  TASK_CHECK(s.SetImpulseSparse(&imp, 4, 0, 24) < 0);
  // Negative head.
  TASK_CHECK(s.SetImpulseSparse(&imp, 4, -1, spec.fft) < 0);
  // More than two channels is rejected (no matrix mixing).
  imp.SetNumChannels(3, true);
  TASK_CHECK(s.SetImpulseSparse(&imp, 4, 0, spec.fft) < 0);
  // Null impulse.
  TASK_CHECK(s.SetImpulseSparse(NULL, 4, 0, spec.fft) < 0);
  return 0;
}

const struct task_case local_cases[] = {
    {"normal", "selection_identity", CaseSelectionIdentity},
    {"normal", "error_sum", CaseErrorSum},
    {"normal", "error_bound", CaseErrorBound},
    {"normal", "stereo_independent", CaseStereoIndependent},

    {"boundary", "tie_break", CaseTieBreak},
    {"boundary", "head_retention", CaseHeadRetention},
    {"boundary", "head_too_big_fails", CaseHeadTooBigFails},
    {"boundary", "head_counts_existing", CaseHeadCountsExisting},
    {"boundary", "keep_everything", CaseKeepEverything},
    {"boundary", "max_keep_zero", CaseMaxKeepZero},

    {"compatibility", "latency_and_offsets", CaseLatencyAndOffsets},
    {"compatibility", "memory_and_work_saved", CaseMemoryAndWorkSaved},
    {"compatibility", "add_advance_sizes", CaseAddAdvanceSizes},
    {"compatibility", "dense_unaffected", CaseDenseUnaffected},
    {"compatibility", "impulse_offset", CaseImpulseOffset},
    {"compatibility", "reset_and_reuse", CaseResetAndReuse},
    {"compatibility", "unsupported_returns", CaseUnsupportedReturns},
};

} // namespace

extern const struct task_case task_cases[] = {
    local_cases[0],  local_cases[1],  local_cases[2],  local_cases[3],
    local_cases[4],  local_cases[5],  local_cases[6],  local_cases[7],
    local_cases[8],  local_cases[9],  local_cases[10], local_cases[11],
    local_cases[12], local_cases[13], local_cases[14], local_cases[15],
    local_cases[16],
};
extern const size_t task_case_count = sizeof(local_cases) / sizeof(local_cases[0]);
