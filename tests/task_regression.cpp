// Regression checks for Dsp::zeroPhaseButterworth.
//
// The expected results are produced by an independent Direct Form I
// recurrence that reads the cascade coefficients from a separately
// designed Butterworth filter. It does not call into ZeroPhase.cpp.

#include "task_support/check.h"

#include "DspFilters/Butterworth.h"
#include "DspFilters/ZeroPhase.h"

#include <cmath>
#include <complex>
#include <cstring>
#include <limits>
#include <vector>

namespace {

const double kTol = 1e-10;

bool close (double a, double b, double tol = kTol)
{
  if (!(a == a) || !(b == b))
    return false;
  return std::fabs (a - b) <= tol * (1. + std::fabs (a) + std::fabs (b));
}

struct RefStages
{
  int n;
  double b[4][3];
  double a[4][3]; // a[.][0] is implicit 1
};

template <class Filter>
void collectRef (Filter& filter, RefStages& r)
{
  r.n = filter.getNumStages();
  for (int i = 0; i < r.n; ++i)
  {
    const double a0 = filter[i].getA0();
    r.a[i][0] = 1.;
    r.a[i][1] = filter[i].getA1() / a0;
    r.a[i][2] = filter[i].getA2() / a0;
    r.b[i][0] = filter[i].getB0() / a0;
    r.b[i][1] = filter[i].getB1() / a0;
    r.b[i][2] = filter[i].getB2() / a0;
  }
}

void refDesign (RefStages& r, bool highpass, unsigned order,
                double sampleRate, double cutoff)
{
  if (highpass)
  {
    Dsp::Butterworth::HighPass<8> f;
    f.setup (static_cast<int> (order), sampleRate, cutoff);
    collectRef (f, r);
  }
  else
  {
    Dsp::Butterworth::LowPass<8> f;
    f.setup (static_cast<int> (order), sampleRate, cutoff);
    collectRef (f, r);
  }
}

struct RefState
{
  std::vector<double> x1, x2, y1, y2;

  explicit RefState (int n) : x1 (n), x2 (n), y1 (n), y2 (n) { }
};

// Constant steady state, forwarding each stage's DC gain.
void refInit (const RefStages& r, double in, RefState& s)
{
  double level = in;
  for (int i = 0; i < r.n; ++i)
  {
    const double dc = (r.b[i][0] + r.b[i][1] + r.b[i][2]) /
                      (1. + r.a[i][1] + r.a[i][2]);
    s.x1[i] = level;
    s.x2[i] = level;
    s.y1[i] = level * dc;
    s.y2[i] = level * dc;
    level *= dc;
  }
}

double refStep (const RefStages& r, RefState& s, double v)
{
  for (int i = 0; i < r.n; ++i)
  {
    const double out = r.b[i][0] * v + r.b[i][1] * s.x1[i] + r.b[i][2] * s.x2[i]
                     - r.a[i][1] * s.y1[i] - r.a[i][2] * s.y2[i];
    s.x2[i] = s.x1[i];
    s.y2[i] = s.y1[i];
    s.x1[i] = v;
    s.y1[i] = out;
    v = out;
  }
  return v;
}

// Independent forward/backward reference: odd reflection p =
// min(frames-1, 6*numStages), steady-state start, middle interval kept.
void refZeroPhase (std::vector<double>& x, size_t frames, size_t channels,
                   bool highpass, unsigned order,
                   double sampleRate, double cutoff)
{
  RefStages r;
  refDesign (r, highpass, order, sampleRate, cutoff);

  const size_t p = (frames - 1 < 6 * static_cast<size_t> (r.n))
                     ? frames - 1
                     : 6 * static_cast<size_t> (r.n);
  const size_t ext = frames + 2 * p;

  std::vector<double> e (ext), t (ext);

  for (size_t c = 0; c < channels; ++c)
  {
    for (size_t k = 0; k < p; ++k)
      e[k] = 2. * x[c] - x[c + (p - k) * channels];

    for (size_t k = 0; k < frames; ++k)
      e[p + k] = x[c + k * channels];

    for (size_t k = 0; k < p; ++k)
      e[p + frames + k] = 2. * x[c + (frames - 1) * channels]
                        - x[c + (frames - 2 - k) * channels];

    RefState s (r.n);
    refInit (r, e[0], s);
    for (size_t k = 0; k < ext; ++k)
      e[k] = refStep (r, s, e[k]);

    for (size_t k = 0; k < ext; ++k)
      t[k] = e[ext - 1 - k];

    RefState s2 (r.n);
    refInit (r, t[0], s2);
    for (size_t k = 0; k < ext; ++k)
      t[k] = refStep (r, s2, t[k]);

    for (size_t k = 0; k < frames; ++k)
      x[c + k * channels] = t[ext - 1 - (p + k)];
  }
}

void fillDeterministic (std::vector<double>& x, unsigned seed)
{
  for (size_t i = 0; i < x.size(); ++i)
  {
    seed = seed * 1664525u + 1013904223u;
    x[i] = (static_cast<double> ((seed >> 8) & 0xffff) / 32768.) - 1.;
  }
}

std::vector<double> referenceCopy (const std::vector<double>& input,
                                   size_t frames, size_t channels,
                                   bool highpass, unsigned order,
                                   double sampleRate, double cutoff)
{
  std::vector<double> out (input);
  refZeroPhase (out, frames, channels, highpass, order, sampleRate, cutoff);
  return out;
}

int checkAgainstReference (const std::vector<double>& input,
                           bool highpass, unsigned order,
                           double sampleRate, double cutoff,
                           size_t frames, size_t channels)
{
  std::vector<double> ref =
    referenceCopy (input, frames, channels, highpass, order,
                   sampleRate, cutoff);

  std::vector<double> got (input);
  TASK_CHECK (Dsp::zeroPhaseButterworth (&got[0], frames, channels,
                                         highpass, order,
                                         sampleRate, cutoff));
  TASK_CHECK (got.size() == ref.size());

  for (size_t i = 0; i < got.size(); ++i)
    TASK_CHECK (close (got[i], ref[i]));

  return 0;
}

//------------------------------------------------------------------------------

int stereo_impulse_matches_reference()
{
  const size_t frames = 129;
  std::vector<double> x (frames * 2, 0.);
  x[64 * 2 + 0] = 1.;
  x[20 * 2 + 1] = -0.5;

  TASK_CHECK (checkAgainstReference (x, false, 5, 48000., 3200.,
                                     frames, 2) == 0);
  return 0;
}

int stereo_step_matches_reference()
{
  const size_t frames = 128;
  std::vector<double> x (frames * 2);
  for (size_t i = 0; i < frames; ++i)
  {
    x[i * 2 + 0] = 0.75;
    x[i * 2 + 1] = -0.25;
  }

  TASK_CHECK (checkAgainstReference (x, false, 4, 48000., 4000.,
                                     frames, 2) == 0);

  // A constant is unchanged by the low pass, including at the boundary.
  std::vector<double> got (x);
  TASK_CHECK (Dsp::zeroPhaseButterworth (&got[0], frames, 2, false, 4,
                                         48000., 4000.));
  for (size_t i = 0; i < got.size(); ++i)
    TASK_CHECK (close (got[i], x[i]));
  return 0;
}

int length_one_segment()
{
  {
    double x[2] = { 0.5, -0.25 };
    TASK_CHECK (Dsp::zeroPhaseButterworth (x, 1, 2, false, 6, 48000., 5000.));
    TASK_CHECK (close (x[0], 0.5));
    TASK_CHECK (close (x[1], -0.25));
  }
  {
    double x[1] = { 0.5 };
    std::vector<double> ref (x, x + 1);
    refZeroPhase (ref, 1, 1, false, 6, 48000., 5000.);
    TASK_CHECK (Dsp::zeroPhaseButterworth (x, 1, 1, false, 6, 48000., 5000.));
    TASK_CHECK (close (x[0], ref[0]));
  }
  {
    // A one-frame high-pass segment has no DC content left.
    double x[1] = { 0.5 };
    TASK_CHECK (Dsp::zeroPhaseButterworth (x, 1, 1, true, 3, 48000., 1800.));
    TASK_CHECK (std::fabs (x[0]) < 1e-12);
  }
  return 0;
}

int very_short_segments()
{
  const size_t sizes[] = { 1, 2, 3, 4, 5, 9 };

  for (size_t s = 0; s < sizeof (sizes) / sizeof (sizes[0]); ++s)
  {
    const size_t frames = sizes[s];
    for (size_t channels = 1; channels <= 2; ++channels)
    {
      std::vector<double> x (frames * channels);
      fillDeterministic (x, static_cast<unsigned> (frames * 7 + channels));

      const std::vector<double> input (x);
      TASK_CHECK (checkAgainstReference (input, false, 7, 48000., 9000.,
                                         frames, channels) == 0);
      TASK_CHECK (checkAgainstReference (input, true, 7, 48000., 1500.,
                                         frames, channels) == 0);

      std::vector<double> got (input);
      TASK_CHECK (Dsp::zeroPhaseButterworth (&got[0], frames, channels,
                                             false, 7, 48000., 9000.));
      for (size_t i = 0; i < got.size(); ++i)
        TASK_CHECK (std::isfinite (got[i]));
    }
  }
  return 0;
}

int lowpass_preserves_nonzero_dc()
{
  const size_t frames = 257;
  const double level = 0.375;
  std::vector<double> x (frames, level);

  const std::vector<double> input (x);
  TASK_CHECK (Dsp::zeroPhaseButterworth (&x[0], frames, 1, false, 5,
                                         48000., 3200.));
  for (size_t i = 0; i < frames; ++i)
    TASK_CHECK (close (x[i], level));

  TASK_CHECK (checkAgainstReference (input, false, 8, 44100., 100.,
                                     frames, 1) == 0);
  return 0;
}

int highpass_suppresses_dc()
{
  const size_t frames = 513;
  std::vector<double> x (frames, 0.4);

  const std::vector<double> input (x);
  TASK_CHECK (Dsp::zeroPhaseButterworth (&x[0], frames, 1, true, 5,
                                         48000., 1800.));
  for (size_t i = 0; i < frames; ++i)
    TASK_CHECK (std::fabs (x[i]) < 1e-10);

  TASK_CHECK (checkAgainstReference (input, true, 6, 48000., 600.,
                                     frames, 1) == 0);
  return 0;
}

int long_impulse_not_shifted()
{
  const size_t frames = 1025;
  const size_t center = 512;

  std::vector<double> x (frames * 2, 0.);
  x[center * 2 + 0] = 1.;
  for (size_t i = 0; i < frames; ++i)
    x[i * 2 + 1] = (i % 2 == 0) ? 0.25 : -0.25;

  const std::vector<double> input (x);
  TASK_CHECK (Dsp::zeroPhaseButterworth (&x[0], frames, 2, false, 5,
                                         48000., 3200.));

  // Compare against the independent recurrence across the whole segment.
  const std::vector<double> ref =
    referenceCopy (input, frames, 2, false, 5, 48000., 3200.);
  for (size_t i = 0; i < x.size(); ++i)
    TASK_CHECK (close (x[i], ref[i]));

  // The impulse stays at the centre: it is the largest sample and the
  // response is symmetric around it well into the interior.
  const double peak = x[center * 2 + 0];
  TASK_CHECK (0.01 < peak && peak < 0.9);
  TASK_CHECK (x[(center - 1) * 2 + 0] > 0.);
  TASK_CHECK (x[(center - 1) * 2 + 0] < peak);

  for (size_t d = 1; d <= 60; ++d)
  {
    TASK_CHECK (close (x[(center - d) * 2 + 0],
                       x[(center + d) * 2 + 0]));
  }

  for (size_t d = 0; d < frames; ++d)
  {
    if (d <= 60 || d + 60 >= frames)
      continue;
    TASK_CHECK (std::fabs (x[d * 2 + 0]) <= peak);
  }

  // Nyquist alternation in the other channel is removed.
  TASK_CHECK (std::fabs (x[center * 2 + 1]) < 1e-4);
  return 0;
}

int invalid_parameters_are_atomic()
{
  const double seed[] = { 0.5, 1., -0.5, 0.8, 0.25, -0.75, 0.125, 0.375 };
  const size_t n = sizeof (seed) / sizeof (seed[0]);
  double buf[n];
  double saved[n];

  struct Bad
  {
    size_t frames;
    size_t channels;
    bool highpass;
    unsigned order;
    double sampleRate;
    double cutoff;
  };

  const Bad bad[] = {
    { 0, 1, false, 3, 48000., 1200. },
    { n, 0, false, 3, 48000., 1200. },
    { n, 9, false, 3, 48000., 1200. },
    { n, 1, false, 0, 48000., 1200. },
    { n, 1, false, 9, 48000., 1200. },
    { n, 1, false, 3, 48000., 0. },
    { n, 1, false, 3, 48000., -100. },
    { n, 1, false, 3, 48000., 24000. },
    { n, 1, false, 3, 48000., 30000. },
    { n, 1, false, 3, 0., 1200. },
    { n, 1, false, 3, -48000., 1200. },
    { n, 1, false, 3,
      std::numeric_limits<double>::quiet_NaN(), 1200. },
    { n, 1, false, 3, 48000.,
      std::numeric_limits<double>::quiet_NaN() },
    { n, 1, false, 3, 48000.,
      std::numeric_limits<double>::infinity() }
  };

  for (size_t i = 0; i < sizeof (bad) / sizeof (bad[0]); ++i)
  {
    std::memcpy (buf, seed, sizeof buf);
    std::memcpy (saved, seed, sizeof saved);
    TASK_CHECK (!Dsp::zeroPhaseButterworth (buf, bad[i].frames,
                                            bad[i].channels,
                                            bad[i].highpass,
                                            bad[i].order,
                                            bad[i].sampleRate,
                                            bad[i].cutoff));
    TASK_CHECK (!std::memcmp (buf, saved, sizeof buf));
  }

  // Non-finite samples are rejected without touching the buffer.
  {
    std::memcpy (buf, seed, sizeof buf);
    std::memcpy (saved, seed, sizeof saved);
    buf[3] = std::numeric_limits<double>::quiet_NaN();
    saved[3] = buf[3];
    TASK_CHECK (!Dsp::zeroPhaseButterworth (buf, n, 1, false, 3,
                                            48000., 1200.));
    TASK_CHECK (!std::memcmp (buf, saved, sizeof buf));
  }
  {
    std::memcpy (buf, seed, sizeof buf);
    buf[2] = std::numeric_limits<double>::infinity();
    std::memcpy (saved, buf, sizeof saved);
    TASK_CHECK (!Dsp::zeroPhaseButterworth (buf, n, 1, true, 2,
                                            48000., 1200.));
    TASK_CHECK (!std::memcmp (buf, saved, sizeof buf));
  }

  TASK_CHECK (!Dsp::zeroPhaseButterworth (0, 4, 1, false, 3, 48000., 1200.));
  return 0;
}

int channel_and_order_sweep()
{
  const size_t frames = 40;
  for (size_t channels = 1; channels <= 8; ++channels)
  {
    for (unsigned order = 1; order <= 8; ++order)
    {
      std::vector<double> x (frames * channels);
      fillDeterministic (x, static_cast<unsigned> (channels * 31 + order));
      const std::vector<double> input (x);

      TASK_CHECK (checkAgainstReference (input, false, order, 48000.,
                                         7000., frames, channels) == 0);
      TASK_CHECK (checkAgainstReference (input, true, order, 48000.,
                                         250., frames, channels) == 0);
    }
  }
  return 0;
}

int no_writes_outside_segment()
{
  const size_t pad = 5;
  const size_t frames = 17;
  const size_t channels = 2;
  const size_t total = (frames + 2 * pad) * channels;

  std::vector<double> all (total);
  fillDeterministic (all, 12345u);

  std::vector<double> interior (frames * channels);
  for (size_t i = 0; i < frames * channels; ++i)
    interior[i] = all[pad * channels + i];

  const std::vector<double> ref =
    referenceCopy (interior, frames, channels, false, 4, 48000., 6000.);

  const std::vector<double> allBefore (all);
  TASK_CHECK (Dsp::zeroPhaseButterworth (&all[pad * channels], frames,
                                         channels, false, 4,
                                         48000., 6000.));

  for (size_t i = 0; i < pad * channels; ++i)
    TASK_CHECK (all[i] == allBefore[i]);
  for (size_t i = (pad + frames) * channels; i < total; ++i)
    TASK_CHECK (all[i] == allBefore[i]);
  for (size_t i = 0; i < frames * channels; ++i)
    TASK_CHECK (close (all[pad * channels + i], ref[i]));

  return 0;
}

} // namespace

const struct task_case task_cases[] = {
  { "ZeroPhase", "stereo_impulse_matches_reference", stereo_impulse_matches_reference },
  { "ZeroPhase", "stereo_step_matches_reference", stereo_step_matches_reference },
  { "ZeroPhase", "length_one_segment", length_one_segment },
  { "ZeroPhase", "very_short_segments", very_short_segments },
  { "ZeroPhase", "lowpass_preserves_nonzero_dc", lowpass_preserves_nonzero_dc },
  { "ZeroPhase", "highpass_suppresses_dc", highpass_suppresses_dc },
  { "ZeroPhase", "long_impulse_not_shifted", long_impulse_not_shifted },
  { "ZeroPhase", "invalid_parameters_are_atomic", invalid_parameters_are_atomic },
  { "ZeroPhase", "no_writes_outside_segment", no_writes_outside_segment },
  { "ZeroPhase", "channel_and_order_sweep", channel_and_order_sweep }
};

const size_t task_case_count = sizeof (task_cases) / sizeof (task_cases[0]);
