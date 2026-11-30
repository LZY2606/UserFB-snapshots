#include <StftPitchShift/TimeWarp.h>
#include <StftPitchShift/StftPitchShift.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>
#include <limits>
#include <span>
#include <vector>

#include "task_support/check.h"

using stftpitchshift::TimeAnchor;
using stftpitchshift::TimeWarp;

// provided by task_support/legacy_abi.cpp
void legacy_render(const double* input, size_t size, double* output);

namespace
{
  constexpr double PI = 3.14159265358979323846;

  std::span<const double> aspan(const std::vector<double>& v, size_t off, size_t len)
  {
    return std::span<const double>(v).subspan(off, len);
  }

  std::span<double> aspan(std::vector<double>& v, size_t off)
  {
    return std::span<double>(v).subspan(off);
  }

  struct RunResult
  {
    std::vector<double> out;
    size_t consumed = 0;
    bool done = false;
    bool contract = true; // consumed/produced never exceeded the offer
  };

  // feeds input and drains output in the given chunk size patterns
  RunResult runChunked(
    TimeWarp& tw,
    const std::vector<double>& in,
    const size_t totalOut,
    const std::vector<size_t>& inChunks,
    const std::vector<size_t>& outChunks)
  {
    RunResult result;
    result.out.assign(totalOut, 0.0);

    size_t sent = 0;
    size_t got = 0;
    size_t ii = 0;
    size_t oi = 0;

    for (long guard = 0; !result.done && guard < 4000000; ++guard)
    {
      size_t ic = inChunks[ii++ % inChunks.size()];
      size_t oc = outChunks[oi++ % outChunks.size()];

      if (ic > in.size() - sent) ic = in.size() - sent;
      if (oc > totalOut - got) oc = totalOut - got;

      const bool end = (sent + ic == in.size());

      const auto r = tw.process(
        aspan(in, sent, ic),
        std::span<double>(result.out).subspan(got, oc),
        end);

      if (r.consumed > ic || r.produced > oc) result.contract = false;

      sent += r.consumed;
      got += r.produced;
      result.done = r.done;
    }

    result.consumed = sent;
    return result;
  }

  double maxAbsDiff(const std::vector<double>& a, const std::vector<double>& b)
  {
    double err = 0;
    for (size_t i = 0; i < a.size(); ++i)
    {
      err = std::max(err, std::abs(a[i] - b[i]));
    }
    return err;
  }

  double rms(const std::vector<double>& x, size_t start, size_t len)
  {
    double e = 0;
    for (size_t i = 0; i < len; ++i) e += x[start + i] * x[start + i];
    return e / static_cast<double>(len);
  }

  // direct correlation tone frequency estimate with parabolic refinement
  double toneFreq(const std::vector<double>& x, size_t start, size_t len, double sr, double fapprox)
  {
    auto power = [&](double f)
    {
      const double step = -2.0 * PI * f / sr;
      double c = 0, s = 0;
      for (size_t n = 0; n < len; ++n)
      {
        const double a = step * static_cast<double>(n);
        c += x[start + n] * std::cos(a);
        s += x[start + n] * std::sin(a);
      }
      return c * c + s * s;
    };

    double best = fapprox;
    double bestP = 0;

    for (double f = fapprox - 8.0; f <= fapprox + 8.0; f += 0.25)
    {
      const double p = power(f);
      if (p > bestP) { bestP = p; best = f; }
    }

    const double ym = power(best - 0.25);
    const double y0 = power(best);
    const double yp = power(best + 0.25);
    const double den = ym - 2.0 * y0 + yp;
    const double d = (den != 0) ? 0.5 * (ym - yp) / den : 0.0;

    return best + d * 0.25;
  }

  double wrapPhase(double phase)
  {
    const double pi = 2.0 * 3.14159265358979323846;
    return phase - pi * std::floor(phase / pi + 0.5);
  }

  // independent reference: naive DFT based window overlap with the
  // dual hop phase vocoder and variable distance normalization
  std::vector<double> referenceWarp(
    const std::vector<double>& in,
    const size_t N,
    const size_t hop,
    const double sr,
    const std::vector<TimeAnchor>& anchors)
  {
    const size_t totalIn = anchors.back().source;
    const size_t totalOut = anchors.back().output;
    const double pi = 2.0 * std::acos(-1.0);

    auto mapOut = [&](double c)
    {
      size_t seg = anchors.size() - 2;

      if (c <= static_cast<double>(anchors.front().source))
      {
        seg = 0;
      }
      else if (c < static_cast<double>(anchors.back().source))
      {
        for (size_t i = 0; i + 1 < anchors.size(); ++i)
        {
          if (static_cast<double>(anchors[i].source) <= c &&
              c <= static_cast<double>(anchors[i + 1].source))
          {
            seg = i;
            break;
          }
        }
      }

      const auto& a = anchors[seg];
      const auto& b = anchors[seg + 1];
      const double slope =
        static_cast<double>(b.output - a.output) /
        static_cast<double>(b.source - a.source);

      return static_cast<double>(a.output) + (c - static_cast<double>(a.source)) * slope;
    };

    auto oc = [&](size_t k) { return std::llround(mapOut(static_cast<double>(k * hop))); };

    std::vector<double> w(N);
    const double wp = 2.0 * std::acos(-1.0) / N;
    for (size_t i = 0; i < N; ++i) w[i] = 0.5 - 0.5 * std::cos(wp * static_cast<double>(i));

    const size_t B = N / 2 + 1;
    const double freqInc = sr / N;

    std::vector<double> prevPhase(B, 0.0);
    std::vector<double> synthPhase(B, 0.0);
    std::vector<double> out(totalOut, 0.0);
    std::vector<double> norm(totalOut, 0.0);

    long prevO = 0;

    for (size_t k = 0; ; ++k)
    {
      const long o = oc(k);
      if (o - static_cast<long>(N / 2) >= static_cast<long>(totalOut)) break;

      std::vector<double> frame(N, 0.0);
      for (size_t n = 0; n < N; ++n)
      {
        const long idx = static_cast<long>(k * hop) - static_cast<long>(N / 2) + static_cast<long>(n);
        if (idx >= 0 && static_cast<size_t>(idx) < totalIn) frame[n] = in[idx] * w[n];
      }

      std::vector<std::complex<double>> X(B);
      for (size_t m = 0; m < B; ++m)
      {
        std::complex<double> sum(0, 0);
        for (size_t n = 0; n < N; ++n)
        {
          sum += frame[n] * std::polar(1.0, -pi * static_cast<double>(m * n) / N);
        }
        X[m] = (2.0 / N) * sum;
      }

      const double incA = pi * hop / N;
      std::vector<double> mag(B), freq(B);
      for (size_t m = 0; m < B; ++m)
      {
        const double ph = std::arg(X[m]);
        const double delta = ph - prevPhase[m];
        prevPhase[m] = ph;
        const double j = wrapPhase(delta - static_cast<double>(m) * incA) / incA;
        freq[m] = (static_cast<double>(m) + j) * freqInc;
        mag[m] = std::abs(X[m]);
      }

      const double hopOut = (k == 0)
        ? static_cast<double>(hop) // first frame anchored to its analysis phase
        : static_cast<double>(o - prevO);
      prevO = o;
      const double incS = pi * hopOut / N;
      for (size_t m = 0; m < B; ++m)
      {
        const double j = (freq[m] - static_cast<double>(m) * freqInc) / freqInc;
        synthPhase[m] += (static_cast<double>(m) + j) * incS;
        X[m] = std::polar(mag[m], synthPhase[m]);
      }

      for (size_t n = 0; n < N; ++n)
      {
        double v = 0.5 * X[0].real();
        for (size_t m = 1; m + 1 < B; ++m)
        {
          v += (X[m] * std::polar(1.0, pi * static_cast<double>(m * n) / N)).real();
        }
        v += 0.5 * X[N / 2].real() * ((n & 1) ? -1.0 : 1.0);

        const long pos = o - static_cast<long>(N / 2) + static_cast<long>(n);
        if (pos >= 0 && static_cast<size_t>(pos) < totalOut)
        {
          out[pos] += v * w[n];
          norm[pos] += w[n] * w[n];
        }
      }
    }

    for (size_t t = 0; t < totalOut; ++t) out[t] /= norm[t];

    return out;
  }

  std::vector<double> tone(size_t len, double sr, double f0, double amp, double dc = 0.0)
  {
    std::vector<double> x(len);
    for (size_t i = 0; i < len; ++i)
    {
      x[i] = dc + amp * std::sin(2.0 * PI * f0 * static_cast<double>(i) / sr);
    }
    return x;
  }

  // ---------------------------------------------------------------- phase

  int phase_identity()
  {
    // dc, non-integer window count
    {
      const size_t len = 5000;
      auto in = tone(len, 48000, 437, 0.4, 0.3);
      TimeWarp tw(512, 64, 48000, { { 0, 0 }, { len, len } });
      auto r = runChunked(tw, in, len, { len }, { len });
      TASK_CHECK(r.done && r.contract && r.consumed == len);
      TASK_CHECK(maxAbsDiff(r.out, in) <= 2e-8);
    }

    // head and tail impulses
    {
      const size_t len = 5000;
      std::vector<double> in(len, 0.0);
      in[0] = 0.9;
      in[len - 1] = -0.7;
      in[len / 2] = 0.4;
      TimeWarp tw(512, 128, 48000, { { 0, 0 }, { len, len } });
      auto r = runChunked(tw, in, len, { len }, { len });
      TASK_CHECK(r.done && r.contract && r.consumed == len);
      TASK_CHECK(maxAbsDiff(r.out, in) <= 2e-8);
    }

    // shorter than one hop
    {
      const size_t len = 37;
      std::vector<double> in(len);
      for (size_t i = 0; i < len; ++i)
      {
        in[i] = 0.1 + 0.3 * std::sin(2.0 * PI * 7.0 * static_cast<double>(i) / len);
      }
      TimeWarp tw(512, 128, 48000, { { 0, 0 }, { len, len } });
      auto r = runChunked(tw, in, len, { len }, { len });
      TASK_CHECK(r.done && r.contract && r.consumed == len);
      TASK_CHECK(maxAbsDiff(r.out, in) <= 2e-8);
    }

    // other supported configuration, non-integer window count
    {
      const size_t len = 10000;
      auto in = tone(len, 44100, 437, 0.4, 0.2);
      TimeWarp tw(1024, 256, 44100, { { 0, 0 }, { len, len } });
      auto r = runChunked(tw, in, len, { 997 }, { 613 });
      TASK_CHECK(r.done && r.contract && r.consumed == len);
      TASK_CHECK(maxAbsDiff(r.out, in) <= 2e-8);
    }

    return 0;
  }

  int phase_chunked_bitexact()
  {
    const size_t len = 3000;
    const std::vector<TimeAnchor> anchors { { 0, 0 }, { 1024, 512 }, { 3000, 3000 } };

    std::vector<double> in(len);
    for (size_t i = 0; i < len; ++i)
    {
      in[i] =
        0.3 * std::sin(2.0 * PI * 437.0 * i / 48000.0) +
        0.1 * std::sin(2.0 * PI * 1777.0 * i / 48000.0) +
        0.05 * std::cos(2.0 * PI * 61.0 * i / 48000.0);
    }

    TimeWarp whole(512, 128, 48000, anchors);
    const auto a = runChunked(whole, in, 3000, { 3000 }, { 3000 });

    TimeWarp chunked(512, 128, 48000, anchors);
    const auto b = runChunked(chunked, in, 3000, { 1, 7, 113 }, { 1, 17, 257 });

    TASK_CHECK(a.done && a.contract);
    TASK_CHECK(b.done && b.contract && b.consumed == len);
    TASK_CHECK(a.out.size() == b.out.size());
    TASK_CHECK(0 == std::memcmp(a.out.data(), b.out.data(), a.out.size() * sizeof(double)));

    return 0;
  }

  int phase_reference()
  {
    const size_t N = 512;
    const size_t hop = 64;
    const double sr = 48000;
    const std::vector<TimeAnchor> anchors { { 0, 0 }, { 1024, 1536 }, { 3000, 2800 } };

    std::vector<double> in(3000);
    for (size_t i = 0; i < in.size(); ++i)
    {
      in[i] =
        0.4 * std::sin(2.0 * PI * 437.0 * i / sr) +
        0.1 * std::sin(2.0 * PI * 931.0 * i / sr);
    }

    const auto ref = referenceWarp(in, N, hop, sr, anchors);

    TimeWarp tw(N, hop, sr, anchors);
    const auto got = runChunked(tw, in, 2800, { 113 }, { 257 });

    TASK_CHECK(got.done && got.contract && got.consumed == in.size());
    TASK_CHECK(got.out.size() == ref.size());

    // the interior (covering both slopes and the kink at output 1536)
    // matches the independent reference tightly
    double interior = 0;
    for (size_t i = 0; i < 2000; ++i)
    {
      interior = std::max(interior, std::abs(got.out[i] - ref[i]));
    }
    TASK_CHECK(interior <= 1e-9);

    // the tail windows reach beyond the signal end, where the phase
    // vocoder legitimately amplifies the sub-1e-12 difference between
    // the independent DFT and the production RFFT, so the whole range
    // is additionally checked against a loose bound
    TASK_CHECK(maxAbsDiff(got.out, ref) <= 1e-3);

    return 0;
  }

  int phase_stretch_tone()
  {
    const double sr = 48000;
    const size_t len = 16384;

    for (const double factor : { 0.5, 1.5, 2.0 })
    {
      const size_t totalOut = static_cast<size_t>(std::llround(len * factor));
      const std::vector<TimeAnchor> anchors { { 0, 0 }, { len, totalOut } };

      auto in = tone(len, sr, 437, 0.3);

      TimeWarp tw(1024, 128, sr, anchors);
      const auto r = runChunked(tw, in, totalOut, { 997 }, { 613 });

      TASK_CHECK(r.done && r.contract && r.consumed == len);
      TASK_CHECK(r.out.size() == totalOut); // correct length alone is not enough

      const size_t start = totalOut / 2 - 2048;
      const size_t slen = 4096;

      const double f0 = toneFreq(r.out, start, slen, sr, 437.0);
      TASK_CHECK(std::abs(f0 - 437.0) <= 2.0);

      const double db = 10.0 * std::log10(
        rms(r.out, start, slen) / rms(in, len / 2 - 2048, 4096));
      TASK_CHECK(std::abs(db) <= 2.0);
    }

    return 0;
  }

  int phase_kinked_two_tone()
  {
    const double sr = 48000;
    const size_t len = 16384;
    const std::vector<TimeAnchor> anchors { { 0, 0 }, { 8192, 4096 }, { 16384, 20480 } };

    std::vector<double> in(len);
    for (size_t i = 0; i < len; ++i)
    {
      in[i] =
        0.25 * std::sin(2.0 * PI * 437.0 * i / sr) +
        0.1 * std::sin(2.0 * PI * 931.0 * i / sr);
    }

    TimeWarp tw(512, 64, sr, anchors);
    const auto r = runChunked(tw, in, 20480, { 113 }, { 257 });

    TASK_CHECK(r.done && r.contract && r.consumed == len);
    TASK_CHECK(r.out.size() == 20480);

    // steady region of the compressed segment (slope 0.5)
    TASK_CHECK(std::abs(toneFreq(r.out, 1024, 2048, sr, 437.0) - 437.0) <= 2.0);
    TASK_CHECK(std::abs(toneFreq(r.out, 1024, 2048, sr, 931.0) - 931.0) <= 2.0);

    // steady region of the stretched segment (slope 2)
    TASK_CHECK(std::abs(toneFreq(r.out, 10240, 8192, sr, 437.0) - 437.0) <= 2.0);
    TASK_CHECK(std::abs(toneFreq(r.out, 10240, 8192, sr, 931.0) - 931.0) <= 2.0);

    const double eIn = rms(in, 4096, 8192);
    TASK_CHECK(std::abs(10.0 * std::log10(rms(r.out, 1024, 2048) / eIn)) <= 2.0);
    TASK_CHECK(std::abs(10.0 * std::log10(rms(r.out, 10240, 8192) / eIn)) <= 2.0);

    return 0;
  }

  // ---------------------------------------------------------------- stream

  int stream_backpressure()
  {
    const size_t len = 2000;
    const size_t totalOut = 3000;
    const std::vector<TimeAnchor> anchors { { 0, 0 }, { len, totalOut } };

    std::vector<double> in(len);
    for (size_t i = 0; i < len; ++i)
    {
      in[i] =
        0.3 * std::sin(2.0 * PI * 220.0 * i / 48000.0) +
        0.1 * std::sin(2.0 * PI * 1777.0 * i / 48000.0);
    }

    TimeWarp tw0(512, 128, 48000, anchors);
    const auto ref = runChunked(tw0, in, totalOut, { len }, { totalOut });
    TASK_CHECK(ref.done && ref.contract);

    const std::vector<std::vector<size_t>> schedules { { 1 }, { 17 }, { 257 }, { 1, 17, 257 } };

    for (const auto& inChunks : std::vector<std::vector<size_t>> { { 1, 7, 113 }, { 777 } })
    {
      for (const auto& outChunks : schedules)
      {
        TimeWarp tw(512, 128, 48000, anchors);
        const auto r = runChunked(tw, in, totalOut, inChunks, outChunks);
        TASK_CHECK(r.done && r.contract && r.consumed == len);
        TASK_CHECK(tw.inputFrames() == len && tw.outputFrames() == totalOut);
        TASK_CHECK(0 == std::memcmp(r.out.data(), ref.out.data(), totalOut * sizeof(double)));
      }
    }

    return 0;
  }

  int stream_empty_output_stalls()
  {
    TimeWarp tw(512, 128, 48000, { { 0, 0 }, { 1000, 1000 } });

    std::vector<double> in(1000, 0.4);
    std::vector<double> out(1000, 0.0);

    // empty output: no progress at all
    const auto r0 = tw.process(aspan(in, 0, 100), std::span<double> {}, false);
    TASK_CHECK(r0.consumed == 0 && r0.produced == 0 && !r0.done);
    TASK_CHECK(tw.inputFrames() == 0 && tw.outputFrames() == 0);

    // empty input with nothing queued yet
    const auto r1 = tw.process(std::span<const double> {}, std::span<double>(out).subspan(0, 10), false);
    TASK_CHECK(r1.consumed == 0 && r1.produced == 0 && !r1.done);
    TASK_CHECK(tw.inputFrames() == 0 && tw.outputFrames() == 0);

    // the instance is still fully usable afterwards
    const auto r = runChunked(tw, in, 1000, { 1000 }, { 1000 });
    TASK_CHECK(r.done && r.consumed == 1000);
    TASK_CHECK(maxAbsDiff(r.out, in) <= 2e-8);

    return 0;
  }

  int stream_eof_and_tail()
  {
    const std::vector<TimeAnchor> anchors { { 0, 0 }, { 1000, 1500 } };

    auto in = tone(1000, 48000, 437, 0.3);
    std::vector<double> out(1500, 0.0);

    TimeWarp tw(512, 128, 48000, anchors);

    // feed all but the last 100 frames without end
    size_t sent = 0;
    size_t got = 0;
    for (long guard = 0; sent < 900 && guard < 100000; ++guard)
    {
      const auto r = tw.process(aspan(in, sent, 900 - sent), aspan(out, got), false);
      sent += r.consumed;
      got += r.produced;
    }
    TASK_CHECK(tw.inputFrames() == 900);

    // premature end is rejected before any state change
    {
      TimeWarp tw2(512, 128, 48000, anchors);
      bool threw = false;
      try
      {
        tw2.process(aspan(in, 0, 900), aspan(out, 0), true);
      }
      catch (const std::invalid_argument&)
      {
        threw = true;
      }
      TASK_CHECK(threw);
      TASK_CHECK(tw2.inputFrames() == 0 && tw2.outputFrames() == 0);
    }

    // final chunk with end, then drain the tail with empty input
    bool done = false;
    for (long guard = 0; sent < 1000 && guard < 100000; ++guard)
    {
      const auto r = tw.process(aspan(in, sent, 1000 - sent), aspan(out, got), true);
      sent += r.consumed;
      got += r.produced;
      done = r.done;
    }
    TASK_CHECK(tw.inputFrames() == 1000);

    for (long guard = 0; !done && guard < 100000; ++guard)
    {
      const auto r = tw.process(std::span<const double> {}, aspan(out, got), false);
      got += r.produced;
      done = r.done;
    }
    TASK_CHECK(done && got == 1500);
    TASK_CHECK(tw.outputFrames() == 1500);

    return 0;
  }

  int stream_rejections()
  {
    const std::vector<TimeAnchor> anchors { { 0, 0 }, { 1000, 1500 } };

    std::vector<double> in(1001, 0.0); // one frame too many
    for (size_t i = 0; i < in.size(); ++i)
    {
      in[i] = 0.3 * std::sin(2.0 * PI * 437.0 * i / 48000.0);
    }
    std::vector<double> out(1500, 0.0);

    TimeWarp tw(512, 128, 48000, anchors);

    size_t sent = 0;
    size_t got = 0;
    for (long guard = 0; sent < 600 && guard < 100000; ++guard)
    {
      const auto r = tw.process(aspan(in, sent, 600 - sent), aspan(out, got), false);
      sent += r.consumed;
      got += r.produced;
    }
    TASK_CHECK(tw.inputFrames() == 600);

    // overlong input is rejected before any state change
    bool threw = false;
    try
    {
      tw.process(aspan(in, sent, 401), aspan(out, got), false);
    }
    catch (const std::invalid_argument&)
    {
      threw = true;
    }
    TASK_CHECK(threw);
    TASK_CHECK(tw.inputFrames() == 600);

    // non-finite pcm is rejected before any state change
    for (const double bad :
      { std::numeric_limits<double>::quiet_NaN(),
        std::numeric_limits<double>::infinity(),
        -std::numeric_limits<double>::infinity() })
    {
      std::vector<double> poison(10, 0.0);
      poison[3] = bad;
      threw = false;
      try
      {
        tw.process(std::span<const double>(poison), aspan(out, got), false);
      }
      catch (const std::invalid_argument&)
      {
        threw = true;
      }
      TASK_CHECK(threw);
      TASK_CHECK(tw.inputFrames() == 600);
    }

    // finish correctly
    for (long guard = 0; sent < 1000 && guard < 100000; ++guard)
    {
      const auto r = tw.process(aspan(in, sent, 1000 - sent), aspan(out, got), true);
      sent += r.consumed;
      got += r.produced;
    }
    bool done = false;
    for (long guard = 0; !done && guard < 100000; ++guard)
    {
      const auto r = tw.process(std::span<const double> {}, aspan(out, got), false);
      got += r.produced;
      done = r.done;
    }
    TASK_CHECK(done && got == 1500);

    // non-empty input after completion is rejected
    threw = false;
    try
    {
      tw.process(aspan(in, 0, 1), aspan(out, 0), false);
    }
    catch (const std::invalid_argument&)
    {
      threw = true;
    }
    TASK_CHECK(threw);

    // an empty call after completion is fine
    const auto r = tw.process(std::span<const double> {}, aspan(out, 0), false);
    TASK_CHECK(r.done && r.consumed == 0 && r.produced == 0);

    return 0;
  }

  int stream_reset()
  {
    const std::vector<TimeAnchor> anchors { { 0, 0 }, { 1024, 512 }, { 2000, 2000 } };

    std::vector<double> in(2000);
    for (size_t i = 0; i < in.size(); ++i)
    {
      in[i] =
        0.3 * std::sin(2.0 * PI * 437.0 * i / 48000.0) +
        0.1 * std::cos(2.0 * PI * 931.0 * i / 48000.0);
    }
    std::vector<double> out(2000, 0.0);

    TimeWarp tw(512, 128, 48000, anchors);

    // partial run
    size_t sent = 0;
    size_t got = 0;
    for (long guard = 0; sent < 700 && guard < 100000; ++guard)
    {
      const auto r = tw.process(aspan(in, sent, 700 - sent), aspan(out, got), false);
      sent += r.consumed;
      got += r.produced;
    }
    TASK_CHECK(tw.inputFrames() == 700 && tw.outputFrames() == got);

    // reset keeps the curve but clears the complete history
    tw.reset();
    TASK_CHECK(tw.inputFrames() == 0 && tw.outputFrames() == 0);

    const auto a = runChunked(tw, in, 2000, { 113 }, { 257 });

    TimeWarp fresh(512, 128, 48000, anchors);
    const auto b = runChunked(fresh, in, 2000, { 113 }, { 257 });

    TASK_CHECK(a.done && b.done);
    TASK_CHECK(0 == std::memcmp(a.out.data(), b.out.data(), a.out.size() * sizeof(double)));

    return 0;
  }

  // ---------------------------------------------------------------- legacy

  int legacy_tone()
  {
    const size_t n = 8192;
    std::vector<double> x(n), y(n), ref(n);

    for (size_t i = 0; i < n; ++i)
    {
      x[i] =
        0.25 * std::sin(2.0 * PI * 437.0 * i / 48000.0) +
        0.08 * std::sin(2.0 * PI * 931.0 * i / 48000.0);
    }

    stftpitchshift::StftPitchShift p(512, 128, 48000);
    p.shiftpitch(x, y, 1.5);
    legacy_render(x.data(), n, ref.data());

    double err = 0;
    double energy = 0;
    for (size_t i = 0; i < n; ++i)
    {
      err = std::max(err, std::abs(y[i] - ref[i]));
      energy += y[i] * y[i];
    }

    TASK_CHECK(energy > 1.0);
    TASK_CHECK(err <= 2e-8);

    return 0;
  }

  int legacy_impulses()
  {
    const size_t n = 12000;
    std::vector<double> x(n), y(n), ref(n);

    for (size_t i = 0; i < n; ++i)
    {
      x[i] = 0.1 * std::sin(2.0 * PI * 257.0 * i / 48000.0);
      if (i % 977 == 0) x[i] += 0.6;
      if (i % 1531 == 0) x[i] -= 0.4;
    }

    stftpitchshift::StftPitchShift p(512, 128, 48000);
    p.shiftpitch(x, y, 1.5);
    legacy_render(x.data(), n, ref.data());

    double err = 0;
    double energy = 0;
    for (size_t i = 0; i < n; ++i)
    {
      err = std::max(err, std::abs(y[i] - ref[i]));
      energy += y[i] * y[i];
    }

    TASK_CHECK(energy > 1.0);
    TASK_CHECK(err <= 2e-8);

    return 0;
  }
}

extern const struct task_case task_cases[] =
{
  { "phase", "identity", phase_identity },
  { "phase", "chunked_bitexact", phase_chunked_bitexact },
  { "phase", "reference", phase_reference },
  { "phase", "stretch_tone", phase_stretch_tone },
  { "phase", "kinked_two_tone", phase_kinked_two_tone },
  { "stream", "backpressure", stream_backpressure },
  { "stream", "empty_output_stalls", stream_empty_output_stalls },
  { "stream", "eof_and_tail", stream_eof_and_tail },
  { "stream", "rejections", stream_rejections },
  { "stream", "reset", stream_reset },
  { "legacy", "tone", legacy_tone },
  { "legacy", "impulses", legacy_impulses },
};

extern const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
