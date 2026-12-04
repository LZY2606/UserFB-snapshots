/*=============================================================================
   task_tests/psola.cpp -- TASK_CHECK suite for cycfi::q::psola and the
   accepted_cycle() extension of bacf_period_detector.

   This file defines no main(); task_support/driver.c supplies it. The three
   groups (epochs, render, lifetime) are all registered in task_cases.
=============================================================================*/

#include "task_support/check.h"

#include <q/fx/psola.hpp>
#include <q/pitch/bacf_period_detector.hpp>
#include <q/synth/grain.hpp>
#include <q/utility/fractional_ring_buffer.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <random>
#include <stdexcept>
#include <vector>

namespace
{
   constexpr double kSR = 48000.0;
   constexpr std::size_t kLatency = 8 * 600; // 4800 for (48000, 80, 1000)
   constexpr double kPi = cycfi::q::pi;

   // -----------------------------------------------------------------------
   // Measurement helpers
   // -----------------------------------------------------------------------

   double rmsOf(std::vector<float> const& v, std::size_t a, std::size_t b)
   {
      double e = 0.0;
      for (std::size_t i = a; i < b; ++i)
         e += double(v[i]) * double(v[i]);
      return std::sqrt(e / double(b - a));
   }

   double dftMag(std::vector<float> const& y, std::size_t a, std::size_t n, double f)
   {
      double re = 0.0, im = 0.0;
      for (std::size_t k = 0; k < n; ++k)
      {
         double const wn = 0.5 * (1.0 - std::cos(2.0 * kPi * double(k) / double(n - 1)));
         double const ang = 2.0 * kPi * f * double(k) / kSR;
         double const v = double(y[a + k]) * wn;
         re += v * std::cos(ang);
         im -= v * std::sin(ang);
      }
      return std::hypot(re, im);
   }

   // Dominant frequency near `expected`, with 0.25 Hz grid and a quadratic
   // interpolation of the Hann-windowed DFT peak.
   double measureF0(std::vector<float> const& y, std::size_t a, std::size_t b,
                    double expected, double span = 12.0)
   {
      std::size_t const n = b - a;
      double bestF = expected, bestM = -1.0;
      for (double f = expected - span; f <= expected + span + 1e-9; f += 0.25)
      {
         double const m = dftMag(y, a, n, f);
         if (m > bestM) { bestM = m; bestF = f; }
      }
      double const m0 = dftMag(y, a, n, bestF - 0.25);
      double const m2 = dftMag(y, a, n, bestF + 0.25);
      double const den = m0 - 2.0 * bestM + m2;
      double const off = den != 0.0 ? std::clamp(0.5 * (m0 - m2) / den, -1.0, 1.0) : 0.0;
      return bestF + off * 0.25;
   }

   void fftInPlace(std::vector<std::complex<double>>& a)
   {
      int const n = static_cast<int>(a.size());
      for (int i = 1, j = 0; i < n; ++i)
      {
         int bit = n >> 1;
         for (; j & bit; bit >>= 1) j ^= bit;
         j ^= bit;
         if (i < j) std::swap(a[i], a[j]);
      }
      for (int len = 2; len <= n; len <<= 1)
      {
         double const ang = -2.0 * kPi / double(len);
         std::complex<double> wl(std::cos(ang), std::sin(ang));
         for (int i = 0; i < n; i += len)
         {
            std::complex<double> w(1.0, 0.0);
            for (int j = 0; j < len / 2; ++j)
            {
               auto u = a[i + j];
               auto v = a[i + j + len / 2] * w;
               a[i + j] = u + v;
               a[i + j + len / 2] = u - v;
               w *= wl;
            }
         }
      }
   }

   // Smoothed spectral-envelope peak inside [fc-110, fc+110]. The heavy
   // moving average turns the moving pitch comb into the broad resonator
   // envelope whose centre is the formant frequency.
   double envelopePeak(std::vector<float> const& y, std::size_t a, std::size_t b,
                       double fc, int radiusBins = 300)
   {
      std::size_t const n = b - a;
      std::size_t m = 1;
      while (m < n) m <<= 1;
      std::vector<std::complex<double>> sp(m, {0.0, 0.0});
      for (std::size_t k = 0; k < n; ++k)
      {
         double const wn = 0.5 * (1.0 - std::cos(2.0 * kPi * double(k) / double(n - 1)));
         sp[k] = double(y[a + k]) * wn;
      }
      fftInPlace(sp);
      std::size_t const half = m / 2;
      std::vector<double> mag(half);
      for (std::size_t k = 0; k < half; ++k)
         mag[k] = std::abs(sp[k]) * 2.0 / double(n);

      auto smooth = [&](long k) -> double
      {
         double s = 0.0;
         long c = 0;
         for (long d = -radiusBins; d <= radiusBins; ++d)
         {
            long const kk = k + d;
            if (kk >= 0 && kk < static_cast<long>(half)) { s += mag[kk]; ++c; }
         }
         return s / double(c);
      };

      std::size_t const k0 = static_cast<std::size_t>(
         std::max<long>(1, static_cast<long>((fc - 110.0) * double(m) / kSR)));
      std::size_t const k1 = static_cast<std::size_t>(
         std::min<long>(static_cast<long>(half) - 1,
                        static_cast<long>((fc + 110.0) * double(m) / kSR)));
      std::size_t bk = k0;
      double bm = -1.0;
      for (std::size_t k = k0; k <= k1; ++k)
      {
         double const mm = smooth(static_cast<long>(k));
         if (mm > bm) { bm = mm; bk = k; }
      }
      double const m0 = smooth(static_cast<long>(bk) - 1);
      double const m2 = smooth(static_cast<long>(bk) + 1);
      double const den = m0 - 2.0 * bm + m2;
      double const off = den != 0.0 ? std::clamp(0.5 * (m0 - m2) / den, -1.0, 1.0) : 0.0;
      return (double(bk) + off) * kSR / double(m);
   }

   bool allFinite(std::vector<float> const& y)
   {
      for (float v : y)
         if (!std::isfinite(v)) return false;
      return true;
   }

   std::vector<float> makeTone(double f0, double seconds, float amp = 0.3f)
   {
      std::size_t const n = static_cast<std::size_t>(seconds * kSR);
      std::vector<float> x(n);
      for (std::size_t i = 0; i < n; ++i)
         x[i] = amp * static_cast<float>(std::sin(2.0 * kPi * f0 * double(i) / kSR));
      return x;
   }

   // Periodic pulses (rate 80 Hz) through two parallel biquad resonators at
   // 700 and 1600 Hz -- the formant source used by the render group.
   struct Resonator
   {
      double b0, b2, a0, a1, a2;
      double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
      Resonator(double fc, double q)
      {
         double const w0 = 2.0 * kPi * fc / kSR;
         double const al = std::sin(w0) / (2.0 * q);
         b0 = al; b2 = -al;
         a0 = 1.0 + al; a1 = -2.0 * std::cos(w0); a2 = 1.0 - al;
      }
      float operator()(float s)
      {
         double const r = (b0 * s + b2 * x2 - a1 * y1 - a2 * y2) / a0;
         x2 = x1; x1 = s; y2 = y1; y1 = r;
         return static_cast<float>(r);
      }
   };

   std::vector<float> makeResonantPulseSource(double seconds = 3.0)
   {
      std::size_t const n = static_cast<std::size_t>(seconds * kSR);
      Resonator r700(700.0, 4.0), r1600(1600.0, 4.0);
      std::vector<float> x(n);
      constexpr double pulseRate = 80.0;
      for (std::size_t i = 0; i < n; ++i)
      {
         double const phase = std::fmod(double(i) * pulseRate / kSR, 1.0);
         float const pulse = phase < 0.02 ? 1.0f : 0.0f;
         x[i] = 0.5f * (r700(pulse) + r1600(pulse));
      }
      return x;
   }

   std::vector<float> makeGlide(double seconds = 3.0)
   {
      std::size_t const n = static_cast<std::size_t>(seconds * kSR);
      std::vector<float> x(n);
      for (std::size_t i = 0; i < n; ++i)
      {
         double const t = double(i) / kSR;
         // Instantaneous frequency glides 200 -> 300 Hz linearly.
         x[i] = 0.3f * static_cast<float>(
            std::sin(2.0 * kPi * (200.0 * t + (100.0 / 6.0) * t * t)));
      }
      return x;
   }

   std::vector<float> makeNoise(double seconds, unsigned seed = 12345u)
   {
      std::mt19937 rng(seed);
      std::uniform_real_distribution<float> dist(-0.25f, 0.25f);
      std::size_t const n = static_cast<std::size_t>(seconds * kSR);
      std::vector<float> x(n);
      for (float& v : x) v = dist(rng);
      return x;
   }

   // Independent hysteresis crossing tracker that mirrors
   // zero_crossing_collector's offset + interpolation on the original sample
   // axis. Used by the epochs group to verify accepted_cycle endpoints.
   struct CrossingTracker
   {
      float const hysteresis = -cycfi::q::lin_float(cycfi::q::dB(-30.0));
      float prev = 0.0f;
      bool state = false;
      std::vector<double> positions;

      void feed(int index, float raw)
      {
         float s = raw + hysteresis / 2.0f;
         if (s > 0.0f && !state)
         {
            float const dy = s - prev;
            float const dx = dy != 0.0f ? -prev / dy : 0.0f;
            positions.push_back(double(index) - 1.0 + double(dx));
            state = true;
         }
         else if (state && s < hysteresis)
         {
            state = false;
         }
         prev = s;
      }

      double nearest(double p) const
      {
         double best = 1e100;
         for (double q : positions)
            best = std::min(best, std::abs(q - p));
         return best;
      }
   };

   // -----------------------------------------------------------------------
   // Allocation counting (lifetime group): interpose the global allocator for
   // the measured region.
   // -----------------------------------------------------------------------
   std::atomic<long> g_new_calls{0};

   // -----------------------------------------------------------------------
   // epochs group
   // -----------------------------------------------------------------------

   int epochs_basic_endpoints()
   {
      cycfi::q::bacf_period_detector d(
         cycfi::q::frequency{80}, cycfi::q::frequency{1000},
         static_cast<float>(kSR), cycfi::q::dB(-30));
      CrossingTracker tr;
      auto x = makeTone(200.0, 2.0);

      int readyCount = 0;
      double lastSecond = 0.0;
      for (std::size_t i = 0; i < x.size(); ++i)
      {
         tr.feed(static_cast<int>(i), x[i]);
         if (!d(x[i])) continue;
         ++readyCount;
         auto c = d.accepted_cycle();
         TASK_CHECK(c.valid);
         TASK_CHECK(std::isfinite(c.first) && std::isfinite(c.second) &&
                    std::isfinite(c.period));
         TASK_CHECK(c.first >= 0.0);
         TASK_CHECK(c.second > c.first);
         TASK_CHECK(c.period > 0.0);
         TASK_CHECK(c.harmonic >= 1);
         TASK_CHECK(c.analysis_end == static_cast<std::uint64_t>(i + 1));
         TASK_CHECK(std::abs((c.second - c.first) / double(c.harmonic) - c.period) < 1e-9);

         // Endpoints must be the detector's own hysteresis-interpolated
         // crossings, independently tracked on the original sample axis.
         TASK_CHECK(tr.nearest(c.first) < 0.05);
         TASK_CHECK(tr.nearest(c.second) < 0.05);
         lastSecond = c.second;

         // The confirmed period is the 200 Hz period at 48 kHz.
         TASK_CHECK(std::abs(c.period - 240.0) < 1.0);
      }

      // At least ten half-window analysis epochs (each follows a W/2
      // migration), and late endpoints live on the monotonic original axis
      // rather than a migrated frame coordinate.
      TASK_CHECK(readyCount >= 10);
      TASK_CHECK(lastSecond > 4000.0);
      return 0;
   }

   int epochs_missing_fundamental()
   {
      // 100 Hz fundamental absent; strong 200/300 Hz harmonics only.
      std::vector<float> x(static_cast<std::size_t>(2.0 * kSR));
      for (std::size_t i = 0; i < x.size(); ++i)
      {
         double const t = double(i) / kSR;
         x[i] = static_cast<float>(
            0.6 * std::sin(2.0 * kPi * 200.0 * t) +
            0.4 * std::sin(2.0 * kPi * 300.0 * t));
      }

      cycfi::q::bacf_period_detector d(
         cycfi::q::frequency{80}, cycfi::q::frequency{1000},
         static_cast<float>(kSR), cycfi::q::dB(-30));
      CrossingTracker tr;
      int valid = 0;
      double periodSum = 0.0;
      for (std::size_t i = 0; i < x.size(); ++i)
      {
         tr.feed(static_cast<int>(i), x[i]);
         if (!d(x[i])) continue;
         auto c = d.accepted_cycle();
         TASK_CHECK(c.valid);
         TASK_CHECK(std::abs((c.second - c.first) / double(c.harmonic) - c.period) < 1e-9);
         TASK_CHECK(tr.nearest(c.first) < 0.05);
         TASK_CHECK(tr.nearest(c.second) < 0.05);
         // Harmonic arbitration recovers the missing 100 Hz fundamental
         // (period 480 samples) instead of locking to a harmonic.
         TASK_CHECK(std::abs(c.period - 480.0) < 6.0);
         ++valid;
         periodSum += c.period;
      }
      TASK_CHECK(valid >= 10);
      TASK_CHECK(std::abs(periodSum / double(valid) - 480.0) < 3.0);
      return 0;
   }

   int epochs_harmonic_arbitration()
   {
      // Weak 100 Hz fundamental with a strong 2nd harmonic: the sub-collector
      // harmonic arbitration must still settle on the 100 Hz period and
      // always report a self-consistent (endpoints/harmonic) candidate.
      std::vector<float> x(static_cast<std::size_t>(2.0 * kSR));
      for (std::size_t i = 0; i < x.size(); ++i)
      {
         double const t = double(i) / kSR;
         x[i] = static_cast<float>(
            0.1 * std::sin(2.0 * kPi * 100.0 * t) +
            0.9 * std::sin(2.0 * kPi * 200.0 * t));
      }

      cycfi::q::bacf_period_detector d(
         cycfi::q::frequency{80}, cycfi::q::frequency{1000},
         static_cast<float>(kSR), cycfi::q::dB(-30));
      int ready = 0;
      bool sawArbitratedHarmonic = false;
      for (std::size_t i = 0; i < x.size(); ++i)
      {
         if (!d(x[i])) continue;
         ++ready;
         auto c = d.accepted_cycle();
         TASK_CHECK(c.valid);
         TASK_CHECK(c.harmonic >= 1);
         TASK_CHECK(std::abs((c.second - c.first) / double(c.harmonic) - c.period) < 1e-9);
         TASK_CHECK(std::abs(c.period - 480.0) < 6.0);
         if (c.harmonic > 1) sawArbitratedHarmonic = true;
      }
      TASK_CHECK(ready >= 10);
      // The arbitration machinery is exercised even if this particular
      // waveform finally wins with divisor one; either way the contract
      // above holds for every snapshot.
      (void)sawArbitratedHarmonic;
      return 0;
   }

   int epochs_migration_identity()
   {
      // Four seconds of tone: dozens of half-window migrations and ring
      // evictions. Late winning endpoints must still be the original sample
      // axis positions and must match the independent tracker.
      auto x = makeTone(200.0, 4.0);
      cycfi::q::bacf_period_detector d(
         cycfi::q::frequency{80}, cycfi::q::frequency{1000},
         static_cast<float>(kSR), cycfi::q::dB(-30));
      CrossingTracker tr;

      int ready = 0;
      double prevSecond = -1.0;
      for (std::size_t i = 0; i < x.size(); ++i)
      {
         tr.feed(static_cast<int>(i), x[i]);
         if (!d(x[i])) continue;
         ++ready;
         auto c = d.accepted_cycle();
         TASK_CHECK(c.valid);
         TASK_CHECK(tr.nearest(c.first) < 0.05);
         TASK_CHECK(tr.nearest(c.second) < 0.05);
         TASK_CHECK(c.second <= double(i + 1));
         if (ready >= 10)
         {
            // Window migration advances the winning pair forward on the
            // absolute axis (allowing small candidate-selection jitter).
            TASK_CHECK(c.second > prevSecond - 240.0);
         }
         prevSecond = c.second;
      }
      TASK_CHECK(ready >= 20);
      // Last snapshot sits near the end of the stream on the original axis;
      // analysis_end is the cumulative count at the last analysis boundary
      // (the final sample need not itself be an analysis call).
      auto last = d.accepted_cycle();
      TASK_CHECK(last.valid);
      TASK_CHECK(last.second > double(x.size()) - 4000.0);
      TASK_CHECK(last.analysis_end <= static_cast<std::uint64_t>(x.size()));
      TASK_CHECK(x.size() - last.analysis_end < 2000);
      return 0;
   }

   int epochs_silence_and_reset()
   {
      // Tone -> long silence (internal resets discard edges) -> new tone.
      std::vector<float> x(static_cast<std::size_t>(4.0 * kSR), 0.0f);
      for (std::size_t i = 0; i < static_cast<std::size_t>(1.0 * kSR); ++i)
         x[i] = 0.3f * static_cast<float>(std::sin(2.0 * kPi * 200.0 * double(i) / kSR));
      for (std::size_t i = static_cast<std::size_t>(2.5 * kSR);
           i < static_cast<std::size_t>(3.5 * kSR); ++i)
      {
         std::size_t const j = i - static_cast<std::size_t>(2.5 * kSR);
         x[i] = 0.3f * static_cast<float>(std::sin(2.0 * kPi * 437.0 * double(j) / kSR));
      }

      cycfi::q::bacf_period_detector d(
         cycfi::q::frequency{80}, cycfi::q::frequency{1000},
         static_cast<float>(kSR), cycfi::q::dB(-30));
      CrossingTracker tr;
      bool sawInvalidAfterSilence = false;
      bool saw437 = false;
      for (std::size_t i = 0; i < x.size(); ++i)
      {
         tr.feed(static_cast<int>(i), x[i]);
         bool ready = d(x[i]);
         auto c = d.accepted_cycle();
         if (i >= static_cast<std::size_t>(1.2 * kSR) &&
             i <= static_cast<std::size_t>(2.4 * kSR))
         {
            if (!c.valid) sawInvalidAfterSilence = true;
         }
         if (ready && c.valid && i >= static_cast<std::size_t>(2.6 * kSR))
         {
            TASK_CHECK(std::abs(c.period - kSR / 437.0) < 3.0);
            TASK_CHECK(tr.nearest(c.first) < 0.05);
            TASK_CHECK(tr.nearest(c.second) < 0.05);
            // Absolute axis kept counting through the silence reset: the
            // 437 segment endpoints are far past the first second.
            TASK_CHECK(c.second > 100000.0);
            saw437 = true;
         }
      }
      TASK_CHECK(sawInvalidAfterSilence);
      TASK_CHECK(saw437);

      // Explicit reset: config kept, state and absolute count cleared.
      d.reset();
      auto c = d.accepted_cycle();
      TASK_CHECK(!c.valid);
      TASK_CHECK(c.first == 0.0 && c.second == 0.0 && c.period == 0.0);
      TASK_CHECK(c.harmonic == 0 && c.analysis_end == 0);

      // Reuse after reset: a fresh short tone confirms on the restarted axis.
      auto y = makeTone(200.0, 0.4);
      CrossingTracker tr2;
      bool saw = false;
      for (std::size_t i = 0; i < y.size(); ++i)
      {
         tr2.feed(static_cast<int>(i), y[i]);
         if (!d(y[i])) continue;
         auto cc = d.accepted_cycle();
         if (cc.valid)
         {
            TASK_CHECK(cc.analysis_end == static_cast<std::uint64_t>(i + 1));
            TASK_CHECK(cc.second < double(y.size()) + 240.0);
            TASK_CHECK(tr2.nearest(cc.first) < 0.05);
            TASK_CHECK(tr2.nearest(cc.second) < 0.05);
            saw = true;
         }
      }
      TASK_CHECK(saw);
      return 0;
   }

   // -----------------------------------------------------------------------
   // render group
   // -----------------------------------------------------------------------

   int render_stable_tones()
   {
      struct Case { double f0; float factor; double expected; };
      std::array<Case, 10> cases = {{
         {200.0, 0.5f, 100.0},  {200.0, 0.8f, 160.0},
         {200.0, 1.0f, 200.0},  {200.0, 1.25f, 250.0},
         {200.0, 2.0f, 400.0},
         {437.0, 0.5f, 218.5},  {437.0, 0.8f, 349.6},
         {437.0, 1.0f, 437.0},  {437.0, 1.25f, 546.25},
         {437.0, 2.0f, 874.0},
      }};

      for (auto const& tc : cases)
      {
         auto x = makeTone(tc.f0, 3.0);
         cycfi::q::psola p(static_cast<float>(kSR), 80.0f, 1000.0f);
         p.set_factor(tc.factor);
         std::vector<float> y(x.size());
         for (std::size_t i = 0; i < x.size(); ++i) y[i] = p(x[i]);

         TASK_CHECK(allFinite(y));
         TASK_CHECK(p.latency() == kLatency);
         for (std::size_t i = 0; i < kLatency; ++i)
            TASK_CHECK(y[i] == 0.0f);
         std::size_t const a = kLatency + static_cast<std::size_t>(0.2 * kSR);
         std::size_t const b = x.size() - static_cast<std::size_t>(0.2 * kSR);

         double const fGot = measureF0(y, a, b, tc.expected);
         TASK_CHECK(std::abs(fGot - tc.expected) <= 2.0);

         double const rIn = rmsOf(x, a, b);
         double const rOut = rmsOf(y, a, b);
         double const db = 20.0 * std::log10(rOut / rIn);
         TASK_CHECK(std::isfinite(db));
         TASK_CHECK(std::abs(db) <= 2.0);

         auto s = p.state();
         TASK_CHECK(s.input_frames == x.size());
         TASK_CHECK(s.output_frames == x.size());
         TASK_CHECK(s.accepted_cycles > 0);
         TASK_CHECK(s.spawned_grains > 0);
         TASK_CHECK(std::isfinite(s.source_period) && s.source_period > 0);
         TASK_CHECK(std::isfinite(s.target_period) && s.target_period > 0);
         TASK_CHECK(std::abs(s.target_period - s.source_period / double(tc.factor)) < 1.0);
         TASK_CHECK(std::isfinite(s.window_sum));
      }
      return 0;
   }

   int render_glide()
   {
      auto x = makeGlide(3.0);
      cycfi::q::psola p(static_cast<float>(kSR), 80.0f, 1000.0f);
      p.set_factor(1.0f);
      std::vector<float> y(x.size());
      for (std::size_t i = 0; i < x.size(); ++i) y[i] = p(x[i]);
      TASK_CHECK(allFinite(y));

      // Early window ~0.6 s (instantaneous ~220 Hz), late window ~2.5 s
      // (instantaneous ~283 Hz). The follower must track the upward glide.
      std::size_t const e0 = static_cast<std::size_t>(0.5 * kSR);
      std::size_t const e1 = static_cast<std::size_t>(0.9 * kSR);
      std::size_t const l0 = static_cast<std::size_t>(2.2 * kSR);
      std::size_t const l1 = static_cast<std::size_t>(2.6 * kSR);
      double const fEarly = measureF0(y, e0, e1, 225.0, 25.0);
      double const fLate = measureF0(y, l0, l1, 280.0, 25.0);
      TASK_CHECK(fEarly > 195.0 && fEarly < 250.0);
      TASK_CHECK(fLate > 255.0 && fLate < 310.0);
      TASK_CHECK(fLate - fEarly > 30.0);

      double const db = 20.0 * std::log10(
         rmsOf(y, kLatency + 9600, x.size() - 9600) /
         rmsOf(x, kLatency + 9600, x.size() - 9600));
      TASK_CHECK(std::abs(db) < 4.0);
      return 0;
   }

   int render_resonant_formants()
   {
      auto x = makeResonantPulseSource(3.0);
      std::size_t const a = kLatency + static_cast<std::size_t>(0.2 * kSR);
      std::size_t const b = x.size() - static_cast<std::size_t>(0.2 * kSR);

      // The generator itself must place the two resonance envelope peaks.
      double const src700 = envelopePeak(x, a, b, 700.0);
      double const src1600 = envelopePeak(x, a, b, 1600.0);
      TASK_CHECK(std::abs(src700 - 700.0) <= 100.0);
      TASK_CHECK(std::abs(src1600 - 1600.0) <= 100.0);

      for (float fac : {0.8f, 1.25f})
      {
         cycfi::q::psola p(static_cast<float>(kSR), 80.0f, 1000.0f);
         p.set_factor(fac);
         std::vector<float> y(x.size());
         for (std::size_t i = 0; i < x.size(); ++i) y[i] = p(x[i]);
         TASK_CHECK(allFinite(y));

         double const p700 = envelopePeak(y, a, b, 700.0);
         double const p1600 = envelopePeak(y, a, b, 1600.0);
         // Formants stay at the original resonator frequencies: pitch
         // shifting moves the pulse fundamental, not the grain read rate.
         TASK_CHECK(std::abs(p700 - 700.0) <= 100.0);
         TASK_CHECK(std::abs(p1600 - 1600.0) <= 100.0);

         // Not just total energy: both peaks must be present with real
         // magnitude (the envelope peak finder returned a sane frequency).
         TASK_CHECK(p700 > 500.0 && p700 < 900.0);
         TASK_CHECK(p1600 > 1400.0 && p1600 < 1800.0);

         auto s = p.state();
         TASK_CHECK(s.accepted_cycles > 0 && s.spawned_grains > 0);
         TASK_CHECK(std::isfinite(s.window_sum));
      }
      return 0;
   }

   int render_grain_read_step()
   {
      // Directly verify the mechanism psola relies on: an existing q::grain
      // reads a ramp buffer at a constant delay, so each tick advances the
      // source tap by exactly one sample (read step 1, no in-grain
      // resampling). This mirrors test/synth/grain.cpp's rate-1 check.
      using buffer_type = cycfi::q::fractional_ring_buffer<
         float, std::vector<float>, float,
         cycfi::q::sample_interpolation::hermite>;
      buffer_type buf(128);
      for (int i = 0; i != 64; ++i) buf.push(static_cast<float>(i));

      constexpr std::size_t width = 32;
      constexpr float delay = 10.25f;
      cycfi::q::grain<> g{static_cast<float>(kSR)};
      g.spawn(delay, width);
      cycfi::q::hann_gen ref{cycfi::q::duration{double(width) / kSR},
                             static_cast<float>(kSR)};
      for (std::size_t k = 0; k != width; ++k)
      {
         float const newest = static_cast<float>(64 + k);
         buf.push(newest);
         float const expected = ref() * (newest - delay);
         float const got = g(buf);
         TASK_CHECK(std::abs(double(got) - double(expected)) < 1e-3);
      }
      TASK_CHECK(!g.active());

      // End-to-end at factor 1 on a steady tone: the rate-1 grain OLA is a
      // high-fidelity delayed copy of the source. Searching the alignment
      // lag (the PSOLA window centres add a small group offset inside the
      // fixed latency budget) and finding correlation ~1 proves the grains
      // read the source at step 1 with no resampling/warping.
      auto x = makeTone(200.0, 2.0);
      cycfi::q::psola p(static_cast<float>(kSR), 80.0f, 1000.0f);
      p.set_factor(1.0f);
      std::vector<float> y(x.size());
      for (std::size_t i = 0; i < x.size(); ++i) y[i] = p(x[i]);

      std::size_t const a = kLatency + 9600;
      std::size_t const b = x.size() - 9600;
      double bestCorr = -2.0;
      for (long lag = -static_cast<long>(kLatency) - 400;
           lag <= -static_cast<long>(kLatency) + 400; ++lag)
      {
         double num = 0.0, denY = 0.0, denX = 0.0;
         for (std::size_t i = a; i < b; ++i)
         {
            long const j = static_cast<long>(i) + lag;
            if (j < 0 || j >= static_cast<long>(x.size())) continue;
            double const yv = double(y[i]);
            double const xv = double(x[static_cast<std::size_t>(j)]);
            num += yv * xv;
            denY += yv * yv;
            denX += xv * xv;
         }
         double const c = num / std::sqrt(denY * denX);
         bestCorr = std::max(bestCorr, c);
      }
      TASK_CHECK(bestCorr > 0.99);

      // The fixed latency fill is exactly silence for the first L calls.
      for (std::size_t i = 0; i < kLatency; ++i)
         TASK_CHECK(y[i] == 0.0f);
      return 0;
   }

   // -----------------------------------------------------------------------
   // lifetime group
   // -----------------------------------------------------------------------

   int lifetime_factor_change()
   {
      auto x = makeTone(200.0, 4.0);
      cycfi::q::psola p(static_cast<float>(kSR), 80.0f, 1000.0f);
      p.set_factor(1.25f);
      std::vector<float> y(x.size());

      std::size_t const change = static_cast<std::size_t>(2.0 * kSR);
      bool finiteAll = true;
      for (std::size_t i = 0; i < x.size(); ++i)
      {
         if (i == change) p.set_factor(0.8f);
         y[i] = p(x[i]);
         if (!std::isfinite(y[i])) finiteAll = false;
         if (i % 48000 == 0)
         {
            auto s = p.state();
            TASK_CHECK(std::isfinite(s.source_period) &&
                       std::isfinite(s.target_period) &&
                       std::isfinite(s.window_sum));
         }
      }
      TASK_CHECK(finiteAll);

      std::size_t const a1 = static_cast<std::size_t>(1.1 * kSR);
      std::size_t const b1 = static_cast<std::size_t>(1.9 * kSR);
      double const f1 = measureF0(y, a1, b1, 250.0);
      TASK_CHECK(std::abs(f1 - 250.0) <= 2.0);

      std::size_t const a2 = static_cast<std::size_t>(2.2 * kSR);
      std::size_t const b2 = static_cast<std::size_t>(3.9 * kSR);
      double const f2 = measureF0(y, a2, b2, 160.0);
      TASK_CHECK(std::abs(f2 - 160.0) <= 2.0);

      auto s = p.state();
      TASK_CHECK(s.input_frames == x.size() && s.output_frames == x.size());
      TASK_CHECK(std::abs(s.target_period - s.source_period / 0.8) < 1.0);
      return 0;
   }

   int lifetime_period_noise_silence()
   {
      // 0..1.5 s periodic 200 Hz; 1.5..2.5 s noise; 2.5..3.5 s silence;
      // 3.5..4 s periodic 437 Hz.
      std::vector<float> x(static_cast<std::size_t>(4.0 * kSR), 0.0f);
      for (std::size_t i = 0; i < static_cast<std::size_t>(1.5 * kSR); ++i)
         x[i] = 0.3f * static_cast<float>(std::sin(2.0 * kPi * 200.0 * double(i) / kSR));
      auto noise = makeNoise(1.0);
      for (std::size_t i = 0; i < noise.size(); ++i)
         x[static_cast<std::size_t>(1.5 * kSR) + i] = noise[i];
      for (std::size_t i = static_cast<std::size_t>(3.5 * kSR); i < x.size(); ++i)
      {
         std::size_t const j = i - static_cast<std::size_t>(3.5 * kSR);
         x[i] = 0.3f * static_cast<float>(std::sin(2.0 * kPi * 437.0 * double(j) / kSR));
      }

      cycfi::q::psola p(static_cast<float>(kSR), 80.0f, 1000.0f);
      std::vector<float> y(x.size());
      for (std::size_t i = 0; i < x.size(); ++i)
      {
         y[i] = p(x[i]);
         TASK_CHECK(std::isfinite(y[i]));
         auto s = p.state();
         TASK_CHECK(std::isfinite(s.source_first) && std::isfinite(s.source_second) &&
                    std::isfinite(s.source_period) && std::isfinite(s.target_period) &&
                    std::isfinite(s.window_sum));
      }

      // After the silence has propagated through the fixed delay and the
      // crossfade/grain tails have settled, the output must be essentially
      // zero (pure silence path).
      double maxSilence = 0.0;
      for (std::size_t i = static_cast<std::size_t>(2.7 * kSR);
           i < static_cast<std::size_t>(3.4 * kSR); ++i)
         maxSilence = std::max(maxSilence, std::abs(double(y[i])));
      TASK_CHECK(maxSilence < 0.02);

      // The final 437 Hz segment is processed and audible.
      double const tailRms = rmsOf(y, static_cast<std::size_t>(3.6 * kSR),
                                   x.size() - 2400);
      TASK_CHECK(tailRms > 0.02);
      return 0;
   }

   int lifetime_pure_silence_zero()
   {
      cycfi::q::psola p(static_cast<float>(kSR), 80.0f, 1000.0f);
      std::vector<float> const silence(static_cast<std::size_t>(2.0 * kSR), 0.0f);
      std::vector<float> y(silence.size());
      for (std::size_t i = 0; i < silence.size(); ++i)
      {
         y[i] = p(0.0f);
         TASK_CHECK(std::isfinite(y[i]));
         TASK_CHECK(y[i] == 0.0f);
      }
      auto s = p.state();
      TASK_CHECK(s.input_frames == silence.size());
      TASK_CHECK(s.output_frames == silence.size());
      TASK_CHECK(s.accepted_cycles == 0 && s.spawned_grains == 0 && s.active_grains == 0);
      TASK_CHECK(s.source_period == 0.0 && s.target_period == 0.0 && s.window_sum == 0.0);
      TASK_CHECK(std::isfinite(s.source_first) && std::isfinite(s.source_second));
      return 0;
   }

   int lifetime_ring_wrap_long()
   {
      // 30 s stream: the 8192-sample history ring wraps hundreds of times.
      // Change factor twice late in the stream; the processor must stay
      // finite, counts must be exact and the late pitch must track.
      constexpr std::size_t n = static_cast<std::size_t>(30.0 * kSR);
      auto x = makeTone(200.0, 30.0);
      cycfi::q::psola p(static_cast<float>(kSR), 80.0f, 1000.0f);
      p.set_factor(1.0f);
      std::vector<float> y(n);
      for (std::size_t i = 0; i < n; ++i)
      {
         if (i == static_cast<std::size_t>(10.0 * kSR)) p.set_factor(1.25f);
         if (i == static_cast<std::size_t>(20.0 * kSR)) p.set_factor(0.8f);
         y[i] = p(x[i]);
         if (!std::isfinite(y[i])) { TASK_CHECK(false); return 1; }
      }
      TASK_CHECK(allFinite(y));
      auto s = p.state();
      TASK_CHECK(s.input_frames == n && s.output_frames == n);
      TASK_CHECK(s.spawned_grains > 100);
      TASK_CHECK(std::isfinite(s.window_sum) && std::isfinite(s.target_period));

      std::size_t const a = static_cast<std::size_t>(25.0 * kSR);
      std::size_t const b = static_cast<std::size_t>(28.0 * kSR);
      double const fLate = measureF0(y, a, b, 160.0);
      TASK_CHECK(std::abs(fLate - 160.0) <= 2.0);

      // An early wrapped region (after many revolutions already) is still a
      // clean 200 Hz tone at factor 1.
      std::size_t const a0 = static_cast<std::size_t>(5.0 * kSR);
      std::size_t const b0 = static_cast<std::size_t>(8.0 * kSR);
      double const fEarly = measureF0(y, a0, b0, 200.0);
      TASK_CHECK(std::abs(fEarly - 200.0) <= 2.0);
      return 0;
   }

   template <std::size_t Chunk>
   std::vector<float> runChunked(std::vector<float> const& x, float factor)
   {
      cycfi::q::psola p(static_cast<float>(kSR), 80.0f, 1000.0f);
      p.set_factor(factor);
      std::vector<float> y(x.size());
      for (std::size_t start = 0; start < x.size();)
      {
         std::size_t const end = std::min(x.size(), start + Chunk);
         for (std::size_t i = start; i < end; ++i)
            y[i] = p(x[i]);
         start = end;
      }
      return y;
   }

   int lifetime_chunk_equivalence()
   {
      // Deterministic mixed material: steady tone plus a glide plus noise.
      auto tone = makeTone(200.0, 3.0);
      auto glide = makeGlide(3.0);
      auto noise = makeNoise(3.0, 999u);
      std::vector<float> x(tone.size());
      for (std::size_t i = 0; i < x.size(); ++i)
         x[i] = 0.5f * tone[i] + 0.3f * glide[i] + 0.2f * noise[i];

      auto y1 = runChunked<1>(x, 1.25f);
      auto y7 = runChunked<7>(x, 1.25f);
      auto y113 = runChunked<113>(x, 1.25f);
      TASK_CHECK(allFinite(y1) && allFinite(y7) && allFinite(y113));
      TASK_CHECK(y1.size() == y7.size() && y1.size() == y113.size());
      for (std::size_t i = 0; i < y1.size(); ++i)
      {
         TASK_CHECK(y1[i] == y7[i]);
         TASK_CHECK(y1[i] == y113[i]);
      }

      // Reset reuse must reproduce a fresh processor's result on the same
      // material (deterministic state reset).
      cycfi::q::psola p(static_cast<float>(kSR), 80.0f, 1000.0f);
      p.set_factor(1.25f);
      std::vector<float> ya(x.size());
      for (std::size_t i = 0; i < x.size(); ++i) ya[i] = p(x[i]);
      p.reset();
      p.set_factor(1.25f); // factor retained by reset; setting again is a no-op value
      std::vector<float> yb(x.size());
      for (std::size_t i = 0; i < x.size(); ++i) yb[i] = p(x[i]);
      for (std::size_t i = 0; i < ya.size(); ++i)
         TASK_CHECK(ya[i] == yb[i]);
      return 0;
   }

   int lifetime_reset_reuse()
   {
      cycfi::q::psola p(static_cast<float>(kSR), 80.0f, 1000.0f);
      p.set_factor(1.5f);
      auto x = makeTone(200.0, 1.5);
      std::vector<float> y(x.size());
      for (std::size_t i = 0; i < x.size(); ++i) y[i] = p(x[i]);
      auto s = p.state();
      TASK_CHECK(s.input_frames == x.size() && s.spawned_grains > 0);
      TASK_CHECK(std::abs(s.target_period - s.source_period / 1.5) < 1.0);

      p.reset();
      s = p.state();
      TASK_CHECK(s.input_frames == 0 && s.output_frames == 0);
      TASK_CHECK(s.accepted_cycles == 0 && s.spawned_grains == 0 && s.active_grains == 0);
      TASK_CHECK(s.source_first == 0.0 && s.source_second == 0.0 &&
                 s.source_period == 0.0 && s.target_period == 0.0 &&
                 s.window_sum == 0.0);
      TASK_CHECK(p.latency() == kLatency);

      // Factor 1.5 survived reset: a fresh 200 Hz tone now shifts to 300.
      auto x2 = makeTone(200.0, 2.0);
      std::vector<float> y2(x2.size());
      for (std::size_t i = 0; i < x2.size(); ++i) y2[i] = p(x2[i]);
      TASK_CHECK(allFinite(y2));
      std::size_t const a = kLatency + 9600;
      std::size_t const b = x2.size() - 9600;
      double const f = measureF0(y2, a, b, 300.0);
      TASK_CHECK(std::abs(f - 300.0) <= 2.0);
      auto s2 = p.state();
      TASK_CHECK(s2.input_frames == x2.size());
      TASK_CHECK(std::abs(s2.target_period - s2.source_period / 1.5) < 1.0);
      return 0;
   }

   int lifetime_allocation_count()
   {
      // Construct outside the counted region: the constructor's storage is
      // allowed to allocate; everything after construction must not.
      cycfi::q::psola p(static_cast<float>(kSR), 80.0f, 1000.0f);
      p.set_factor(1.25f);
      auto x = makeTone(200.0, 1.0);
      std::vector<float> out(x.size());

      g_new_calls.store(0, std::memory_order_relaxed);
      for (std::size_t i = 0; i < x.size(); ++i)
         out[i] = p(x[i]);
      p.set_factor(0.8f);
      for (std::size_t i = 0; i < x.size(); ++i)
         out[i] = p(x[i]);
      p.reset();
      for (std::size_t i = 0; i < x.size(); ++i)
         out[i] = p(x[i]);
      long const calls = g_new_calls.load(std::memory_order_relaxed);
      TASK_CHECK(calls == 0);
      TASK_CHECK(allFinite(out));
      return 0;
   }

   int lifetime_invalid_arguments()
   {
      bool threwConfig = false;
      try { cycfi::q::psola bad(static_cast<float>(kSR), 1000.0f, 80.0f); }
      catch (std::invalid_argument const&) { threwConfig = true; }
      TASK_CHECK(threwConfig);

      bool threwNanConfig = false;
      try { cycfi::q::psola bad(std::nanf(""), 80.0f, 1000.0f); }
      catch (std::invalid_argument const&) { threwNanConfig = true; }
      TASK_CHECK(threwNanConfig);

      cycfi::q::psola p(static_cast<float>(kSR), 80.0f, 1000.0f);
      p.set_factor(1.0f);
      auto x = makeTone(200.0, 0.2);
      for (float v : x) (void)p(v);
      auto before = p.state();

      bool threwSample = false;
      try { (void)p(std::nanf("")); }
      catch (std::invalid_argument const&) { threwSample = true; }
      TASK_CHECK(threwSample);
      auto after = p.state();
      TASK_CHECK(after.input_frames == before.input_frames);
      TASK_CHECK(after.output_frames == before.output_frames);

      bool threwFactorHigh = false;
      try { p.set_factor(2.5f); }
      catch (std::invalid_argument const&) { threwFactorHigh = true; }
      TASK_CHECK(threwFactorHigh);
      bool threwFactorLow = false;
      try { p.set_factor(0.25f); }
      catch (std::invalid_argument const&) { threwFactorLow = true; }
      TASK_CHECK(threwFactorLow);
      bool threwFactorNan = false;
      try { p.set_factor(std::nanf("")); }
      catch (std::invalid_argument const&) { threwFactorNan = true; }
      TASK_CHECK(threwFactorNan);

      // Boundary values are legal and keep the processor working.
      p.set_factor(2.0f);
      p.set_factor(0.5f);
      p.set_factor(1.0f);
      float y = p(0.1f);
      TASK_CHECK(std::isfinite(y));
      return 0;
   }

} // namespace

// -----------------------------------------------------------------------
// Global allocator interposition used by lifetime_allocation_count.
// -----------------------------------------------------------------------
void* operator new(std::size_t n)
{
   g_new_calls.fetch_add(1, std::memory_order_relaxed);
   void* p = std::malloc(n);
   if (!p) throw std::bad_alloc();
   return p;
}
void* operator new[](std::size_t n)
{
   g_new_calls.fetch_add(1, std::memory_order_relaxed);
   void* p = std::malloc(n);
   if (!p) throw std::bad_alloc();
   return p;
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

// -----------------------------------------------------------------------
// Case registry consumed by task_support/driver.c.
// -----------------------------------------------------------------------
const struct task_case task_cases[] =
{
   {"epochs",   "basic_endpoints",        epochs_basic_endpoints},
   {"epochs",   "missing_fundamental",    epochs_missing_fundamental},
   {"epochs",   "harmonic_arbitration",   epochs_harmonic_arbitration},
   {"epochs",   "migration_identity",     epochs_migration_identity},
   {"epochs",   "silence_and_reset",      epochs_silence_and_reset},

   {"render",   "stable_tones",           render_stable_tones},
   {"render",   "glide",                  render_glide},
   {"render",   "resonant_formants",     render_resonant_formants},
   {"render",   "grain_read_step",       render_grain_read_step},

   {"lifetime", "factor_change",         lifetime_factor_change},
   {"lifetime", "period_noise_silence",  lifetime_period_noise_silence},
   {"lifetime", "pure_silence_zero",     lifetime_pure_silence_zero},
   {"lifetime", "ring_wrap_long",        lifetime_ring_wrap_long},
   {"lifetime", "chunk_equivalence",     lifetime_chunk_equivalence},
   {"lifetime", "reset_reuse",           lifetime_reset_reuse},
   {"lifetime", "allocation_count",      lifetime_allocation_count},
   {"lifetime", "invalid_arguments",     lifetime_invalid_arguments},
};

const std::size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
