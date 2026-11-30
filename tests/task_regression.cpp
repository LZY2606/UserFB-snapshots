// Regression tests for Dsp::zeroPhaseButterworth.
//
// The reference below reimplements the two pass, edge extended filtering with
// a Direct Form I recurrence, which is a different realization from the
// Direct Form II used by the production entry point. Comparing the two
// exercises the design, the reflection, the steady state seeding and the
// direction reversal independently of the API implementation.

#include "DspFilters/ZeroPhase.h"
#include "DspFilters/Butterworth.h"

#include "task_support/check.h"

#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <vector>

namespace {

struct Section
{
  double b0, b1, b2, a1, a2;
};

std::vector<Section> designSections (bool highpass, unsigned order,
                                     double sampleRate, double cutoff)
{
  std::vector<Section> sections;
  if (highpass) {
    Dsp::Butterworth::HighPass<8> filter;
    filter.setup ((int) order, sampleRate, cutoff);
    for (int i = 0; i < filter.getNumStages(); ++i) {
      const Dsp::BiquadBase& s = filter[i];
      Section sec = { s.m_b0, s.m_b1, s.m_b2, s.m_a1, s.m_a2 };
      sections.push_back (sec);
    }
  } else {
    Dsp::Butterworth::LowPass<8> filter;
    filter.setup ((int) order, sampleRate, cutoff);
    for (int i = 0; i < filter.getNumStages(); ++i) {
      const Dsp::BiquadBase& s = filter[i];
      Section sec = { s.m_b0, s.m_b1, s.m_b2, s.m_a1, s.m_a2 };
      sections.push_back (sec);
    }
  }
  return sections;
}

// Direct Form I pass over data[first .. first + (count-1)*dir].
//
// Every section is primed from the constant steady state belonging to the
// first value it sees on this pass, which is the pass input scaled by the
// direct current gain of all the sections ahead of it.
void referencePass (std::vector<double>& data,
                    std::ptrdiff_t first,
                    std::ptrdiff_t dir,
                    size_t count,
                    const std::vector<Section>& sections)
{
  const size_t numSections = sections.size();

  std::vector<double> x1 (numSections), x2 (numSections);
  std::vector<double> y1 (numSections), y2 (numSections);

  const double passInput = data[(size_t) first];
  double inputGain = 1.;

  for (size_t i = 0; i < numSections; ++i)
  {
    const Section& s = sections[i];
    const double dcGain = (s.b0 + s.b1 + s.b2) / (1. + s.a1 + s.a2);
    const double in = passInput * inputGain;

    x1[i] = in;
    x2[i] = in;
    y1[i] = in * dcGain;
    y2[i] = in * dcGain;

    inputGain *= dcGain;
  }

  std::ptrdiff_t index = first;
  for (size_t n = 0; n < count; ++n, index += dir)
  {
    double in = data[(size_t) index];
    for (size_t i = 0; i < numSections; ++i)
    {
      const Section& s = sections[i];
      const double out = s.b0 * in + s.b1 * x1[i] + s.b2 * x2[i]
                       - s.a1 * y1[i] - s.a2 * y2[i];
      x2[i] = x1[i];
      x1[i] = in;
      y2[i] = y1[i];
      y1[i] = out;
      in = out;
    }
    data[(size_t) index] = in;
  }
}

std::vector<double> referenceZeroPhase (const std::vector<double>& input,
                                        bool highpass, unsigned order,
                                        double sampleRate, double cutoff)
{
  const std::vector<Section> sections =
    designSections (highpass, order, sampleRate, cutoff);

  const size_t frames = input.size();
  const size_t p = std::min (frames - 1, 6 * sections.size());

  std::vector<double> ext (frames + 2 * p);
  for (size_t i = 0; i < frames; ++i)
    ext[p + i] = input[i];
  for (size_t j = 1; j <= p; ++j) {
    ext[p - j] = 2. * input[0] - input[j];
    ext[p + frames - 1 + j] =
      2. * input[frames - 1] - input[frames - 1 - j];
  }

  referencePass (ext, 0, 1, ext.size(), sections);
  referencePass (ext, (std::ptrdiff_t) ext.size() - 1, -1, ext.size(),
                 sections);

  return std::vector<double> (ext.begin() + p, ext.begin() + p + frames);
}

// Runs the API on one channel of an interleaved buffer, returning that
// channel.
std::vector<double> runChannel (std::vector<double> input,
                                size_t channels, size_t channel,
                                bool highpass, unsigned order,
                                double sampleRate, double cutoff,
                                bool* ok)
{
  std::vector<double> buffer (input.size() * channels, 0.);
  for (size_t i = 0; i < input.size(); ++i)
    buffer[i * channels + channel] = input[i];

  *ok = Dsp::zeroPhaseButterworth (buffer.data(), input.size(), channels,
                                   highpass, order, sampleRate, cutoff);

  std::vector<double> out (input.size());
  for (size_t i = 0; i < input.size(); ++i)
    out[i] = buffer[i * channels + channel];
  return out;
}

bool closeAbs (double a, double b, double tol)
{
  return std::fabs (a - b) <= tol;
}

bool closeRel (double a, double b, double tol)
{
  const double scale = 1. + std::fmax (std::fabs (a), std::fabs (b));
  return std::fabs (a - b) <= tol * scale;
}

bool allFinite (const std::vector<double>& x)
{
  for (size_t i = 0; i < x.size(); ++i)
    if (!(x[i] == x[i]) ||
        x[i] == std::numeric_limits<double>::infinity() ||
        x[i] == -std::numeric_limits<double>::infinity())
      return false;
  return true;
}

// -------------------------------------------------------------------------
// Cases

// Two channels, one impulse and one step, compared with the independent
// Direct Form I reference.
int case_twoChannelImpulseAndStep()
{
  const size_t frames = 257;
  const size_t channels = 2;
  std::vector<double> ch0 (frames, 0.), ch1 (frames, 0.);
  ch0[37] = 1.;
  for (size_t i = 0; i < frames; ++i)
    ch1[i] = (i < 100) ? 0. : 0.75;

  bool ok0 = false, ok1 = false;
  const std::vector<double> out0 =
    runChannel (ch0, channels, 0, false, 4, 48000., 5000., &ok0);
  const std::vector<double> out1 =
    runChannel (ch1, channels, 1, false, 4, 48000., 5000., &ok1);
  TASK_CHECK (ok0 && ok1);
  TASK_CHECK (allFinite (out0) && allFinite (out1));

  const std::vector<double> ref0 =
    referenceZeroPhase (ch0, false, 4, 48000., 5000.);
  const std::vector<double> ref1 =
    referenceZeroPhase (ch1, false, 4, 48000., 5000.);

  for (size_t i = 0; i < frames; ++i) {
    TASK_CHECK (closeRel (out0[i], ref0[i], 1e-9));
    TASK_CHECK (closeRel (out1[i], ref1[i], 1e-9));
  }

  // Low pass keeps the step level away from the edges.
  TASK_CHECK (closeAbs (out1[200], 0.75, 1e-9));
  return 0;
}

// Length one and very short blocks must be accepted and stay finite.
int case_lengthOneAndShort()
{
  {
    // A single low pass frame sits exactly at its own steady state, so the
    // unit direct current gain returns it unchanged.
    const double in = 0.625;
    std::vector<double> buffer (1, in);
    bool ok = Dsp::zeroPhaseButterworth (buffer.data(), 1, 1, false, 8,
                                         48000., 3000.);
    TASK_CHECK (ok);
    TASK_CHECK (allFinite (buffer));
    TASK_CHECK (closeAbs (buffer[0], in, 1e-9));
  }
  {
    // A single high pass frame is likewise at its steady state; the zero
    // direct current gain removes it. Both agree with the reference.
    std::vector<double> x (1, -0.25);
    bool ok = false;
    const std::vector<double> out =
      runChannel (x, 1, 0, true, 1, 48000., 3000., &ok);
    TASK_CHECK (ok);
    TASK_CHECK (allFinite (out));
    TASK_CHECK (closeAbs (out[0], 0., 1e-9));
    const std::vector<double> ref =
      referenceZeroPhase (x, true, 1, 48000., 3000.);
    TASK_CHECK (closeRel (out[0], ref[0], 1e-9));
  }
  {
    // Very short blocks, several orders and both responses, must match the
    // reference recurrence and stay finite.
    for (unsigned order = 1; order <= 8; ++order) {
      for (int hp = 0; hp <= 1; ++hp) {
        for (size_t frames = 2; frames <= 6; ++frames) {
          std::vector<double> x (frames);
          for (size_t i = 0; i < frames; ++i)
            x[i] = (i & 1) ? 0.6 : -0.35;
          bool ok = false;
          const std::vector<double> out =
            runChannel (x, 1, 0, hp != 0, order, 48000., 2400., &ok);
          TASK_CHECK (ok);
          TASK_CHECK (allFinite (out));
          const std::vector<double> ref =
            referenceZeroPhase (x, hp != 0, order, 48000., 2400.);
          for (size_t i = 0; i < frames; ++i)
            TASK_CHECK (closeRel (out[i], ref[i], 1e-8));
        }
      }
    }
  }
  return 0;
}

// A low pass preserves a nonzero direct current, including at the edges, with
// no fake transition introduced by the pass start up.
int case_lowpassPreservesDc()
{
  const size_t frames = 513;
  for (unsigned order = 1; order <= 8; ++order) {
    std::vector<double> x (frames, 0.5);
    bool ok = false;
    const std::vector<double> out =
      runChannel (x, 1, 0, false, order, 48000., 2000., &ok);
    TASK_CHECK (ok);
    TASK_CHECK (allFinite (out));
    for (size_t i = 0; i < frames; ++i)
      TASK_CHECK (closeAbs (out[i], 0.5, 1e-8));
  }
  return 0;
}

// A high pass rejects a constant input everywhere.
int case_highpassRejectsDc()
{
  const size_t frames = 513;
  for (unsigned order = 1; order <= 8; ++order) {
    std::vector<double> x (frames, -0.4);
    bool ok = false;
    const std::vector<double> out =
      runChannel (x, 1, 0, true, order, 48000., 3000., &ok);
    TASK_CHECK (ok);
    TASK_CHECK (allFinite (out));
    for (size_t i = 0; i < frames; ++i)
      TASK_CHECK (closeAbs (out[i], 0., 1e-8));
  }
  return 0;
}

// A longer impulse must stay centred: no group delay shift.
int case_longImpulseStaysCentred()
{
  const size_t frames = 1025;
  const size_t centre = 512;

  for (unsigned order = 2; order <= 8; order += 2) {
    std::vector<double> x (frames, 0.);
    x[centre] = 1.;
    bool ok = false;
    const std::vector<double> out =
      runChannel (x, 1, 0, false, order, 48000., 3200., &ok);
    TASK_CHECK (ok);
    TASK_CHECK (allFinite (out));

    // Peak stays at the impulse position.
    size_t peak = 0;
    for (size_t i = 1; i < frames; ++i)
      if (std::fabs (out[i]) > std::fabs (out[peak]))
        peak = i;
    TASK_CHECK (peak == centre);

    // Response around the centre is symmetric and non trivial. The main
    // lobe is positive and falls off from the peak; further out it is
    // allowed to ring (a zero phase low pass impulse response is sinc like).
    TASK_CHECK (out[centre] > 0.01);
    TASK_CHECK (out[centre] < 1.);
    TASK_CHECK (out[centre - 1] > 0.);
    TASK_CHECK (out[centre - 1] < out[centre]);
    TASK_CHECK (out[centre + 1] < out[centre]);
    for (size_t i = 1; i <= 35; ++i) {
      TASK_CHECK (closeAbs (out[centre - i], out[centre + i], 1e-9));
      TASK_CHECK (std::fabs (out[centre - i]) <= std::fabs (out[centre]));
    }

    // The reference agrees as well.
    const std::vector<double> ref =
      referenceZeroPhase (x, false, order, 48000., 3200.);
    for (size_t i = 0; i < frames; ++i)
      TASK_CHECK (closeRel (out[i], ref[i], 1e-9));
  }
  return 0;
}

// Invalid arguments and non finite input fail without touching the buffer.
int case_invalidArgumentsAreAtomic()
{
  const size_t frames = 4;
  const size_t channels = 2;
  double buffer[8] = { 0.5, 1., -0.5, 0.8, 0.25, -0.75, 0.125, -0.375 };
  double saved[8];
  std::memcpy (saved, buffer, sizeof buffer);

  struct Attempt {
    size_t frames, channels;
    unsigned order;
    double rate, cutoff;
    bool highpass;
  } attempts[] = {
    { frames, channels, 0, 48000., 4000., false },
    { frames, channels, 9, 48000., 4000., false },
    { frames, 0, 3, 48000., 4000., false },
    { frames, 9, 3, 48000., 4000., false },
    { frames, channels, 3, 48000., 0., false },
    { frames, channels, 3, 48000., -100., false },
    { frames, channels, 3, 48000., 24000., false },
    { frames, channels, 3, 48000., 30000., false },
    { frames, channels, 3, 0., 4000., false },
    { frames, channels, 3, -48000., 4000., false },
    { frames, channels, 3,
      std::numeric_limits<double>::quiet_NaN(), 4000., false },
    { frames, channels, 3,
      48000., std::numeric_limits<double>::infinity(), false },
    { 0, channels, 3, 48000., 4000., false },
  };

  for (size_t i = 0; i < sizeof (attempts) / sizeof (attempts[0]); ++i) {
    const Attempt& a = attempts[i];
    std::memcpy (buffer, saved, sizeof buffer);
    TASK_CHECK (!Dsp::zeroPhaseButterworth (
      buffer, a.frames, a.channels, a.highpass, a.order, a.rate, a.cutoff));
    TASK_CHECK (!std::memcmp (buffer, saved, sizeof buffer));
  }

  // A null buffer is rejected.
  TASK_CHECK (!Dsp::zeroPhaseButterworth (
    nullptr, frames, channels, false, 3, 48000., 4000.));

  // A non finite sample is rejected, and nothing is modified.
  std::memcpy (buffer, saved, sizeof buffer);
  buffer[3] = std::numeric_limits<double>::quiet_NaN();
  double withNan[8];
  std::memcpy (withNan, buffer, sizeof buffer);
  TASK_CHECK (!Dsp::zeroPhaseButterworth (
    buffer, frames, channels, false, 3, 48000., 4000.));
  TASK_CHECK (!std::memcmp (buffer, withNan, sizeof buffer));

  std::memcpy (buffer, saved, sizeof buffer);
  buffer[5] = std::numeric_limits<double>::infinity();
  std::memcpy (withNan, buffer, sizeof buffer);
  TASK_CHECK (!Dsp::zeroPhaseButterworth (
    buffer, frames, channels, false, 3, 48000., 4000.));
  TASK_CHECK (!std::memcmp (buffer, withNan, sizeof buffer));

  // Finite inputs whose odd reflection would overflow still fail
  // atomically, because the extension itself must be finite.
  {
    const double huge = std::numeric_limits<double>::max();
    double extreme[8] = { huge, -huge, 1., -1., huge, -huge, 1., -1. };
    double before[8];
    std::memcpy (before, extreme, sizeof extreme);
    TASK_CHECK (!Dsp::zeroPhaseButterworth (
      extreme, 4, 2, false, 2, 48000., 4000.));
    TASK_CHECK (!std::memcmp (extreme, before, sizeof extreme));
  }

  return 0;
}

// Channels are independent, the block is processed in place, and memory
// before and after the block is untouched.
int case_channelsIndependentAndGuarded()
{
  const size_t frames = 64;
  const size_t channels = 3;
  const size_t guard = 8;

  std::vector<double> reference (frames * channels);
  for (size_t i = 0; i < frames; ++i) {
    reference[i * channels + 0] = (i == 10) ? 1. : 0.;
    reference[i * channels + 1] = (i < 20) ? 0. : 0.5;
    reference[i * channels + 2] = std::sin (0.2 * (double) i);
  }

  // Expected per channel from the independently run one channel path.
  std::vector<std::vector<double> > expected (channels);
  for (size_t c = 0; c < channels; ++c) {
    std::vector<double> x (frames);
    for (size_t i = 0; i < frames; ++i)
      x[i] = reference[i * channels + c];
    bool ok = false;
    expected[c] = runChannel (x, 1, 0, false, 5, 44100., 6000., &ok);
    TASK_CHECK (ok);
  }

  const double sentinel = 1234.5;
  std::vector<double> buffered (frames * channels + 2 * guard, sentinel);
  for (size_t i = 0; i < frames * channels; ++i)
    buffered[guard + i] = reference[i];

  const bool ok = Dsp::zeroPhaseButterworth (
    buffered.data() + guard, frames, channels, false, 5, 44100., 6000.);
  TASK_CHECK (ok);

  for (size_t i = 0; i < guard; ++i)
    TASK_CHECK (buffered[i] == sentinel);
  for (size_t i = 0; i < guard; ++i)
    TASK_CHECK (buffered[guard + frames * channels + i] == sentinel);

  for (size_t c = 0; c < channels; ++c)
    for (size_t i = 0; i < frames; ++i)
      TASK_CHECK (closeRel (buffered[guard + i * channels + c],
                            expected[c][i], 1e-9));

  return 0;
}

} // namespace

extern const struct task_case task_cases[] = {
  { "ZeroPhase", "two_channel_impulse_and_step", case_twoChannelImpulseAndStep },
  { "ZeroPhase", "length_one_and_short",         case_lengthOneAndShort },
  { "ZeroPhase", "lowpass_preserves_dc",         case_lowpassPreservesDc },
  { "ZeroPhase", "highpass_rejects_dc",          case_highpassRejectsDc },
  { "ZeroPhase", "long_impulse_stays_centred",   case_longImpulseStaysCentred },
  { "ZeroPhase", "invalid_arguments_are_atomic", case_invalidArgumentsAreAtomic },
  { "ZeroPhase", "channels_independent_guarded", case_channelsIndependentAndGuarded },
};

extern const size_t task_case_count =
  sizeof (task_cases) / sizeof (task_cases[0]);
