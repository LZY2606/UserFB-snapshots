/*******************************************************************************

"A Collection of Useful C++ Classes for Digital Signal Processing"
 By Vinnie Falco

Official project location:
https://github.com/vinniefalco/DSPFilters

See Documentation.cpp for contact information, notes, and bibliography.

--------------------------------------------------------------------------------

License: MIT License (http://www.opensource.org/licenses/mit-license.php)
Copyright (c) 2009 by Vinnie Falco

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.

*******************************************************************************/

#include "DspFilters/ZeroPhase.h"
#include "DspFilters/Butterworth.h"
#include "DspFilters/Cascade.h"

#include <cstddef>
#include <limits>
#include <new>
#include <vector>

namespace Dsp {

namespace {

enum { MaxZeroPhaseStages = 4 };

// Cascade coefficients in the normalized (a0 == 1) form used by
// DspFilters' DirectFormI/II realtime states.
struct Coefficients
{
  int numStages;
  double b0[MaxZeroPhaseStages];
  double b1[MaxZeroPhaseStages];
  double b2[MaxZeroPhaseStages];
  double a1[MaxZeroPhaseStages];
  double a2[MaxZeroPhaseStages];
};

// Second order Direct Form I state, same difference equation as
// Dsp::DirectFormI but without the denormal-prevention offset so the
// offline result is exactly the cascade recurrence.
struct StageState
{
  double x1, x2, y1, y2;
};

inline bool isFinite (double v)
{
  return std::numeric_limits<double>::has_infinity
    ? (v == v && v != std::numeric_limits<double>::infinity()
              && v != -std::numeric_limits<double>::infinity())
    : (v == v);
}

inline bool isFiniteComplex (complex_t c)
{
  return isFinite (c.real()) && isFinite (c.imag());
}

// Gather the normalized coefficients of a designed cascade and reject
// anything that cannot be processed stably with the current precision.
template <class Filter>
bool extractCoefficients (Filter& filter, Coefficients& c)
{
  c.numStages = filter.getNumStages();
  if (c.numStages <= 0 || c.numStages > MaxZeroPhaseStages)
    return false;

  for (int i = 0; i < c.numStages; ++i)
  {
    const Biquad& s = filter[i];

    const double a0 = s.getA0();
    const double a1 = s.getA1();
    const double a2 = s.getA2();
    const double b0 = s.getB0();
    const double b1 = s.getB1();
    const double b2 = s.getB2();

    if (!isFinite (a0) || !isFinite (a1) || !isFinite (a2) ||
        !isFinite (b0) || !isFinite (b1) || !isFinite (b2))
      return false;

    // a0 is 1 in this design, but keep the normalization general.
    if (a0 == 0)
      return false;

    c.a1[i] = a1 / a0;
    c.a2[i] = a2 / a0;
    c.b0[i] = b0 / a0;
    c.b1[i] = b1 / a0;
    c.b2[i] = b2 / a0;

    if (!isFinite (c.a1[i]) || !isFinite (c.a2[i]) ||
        !isFinite (c.b0[i]) || !isFinite (c.b1[i]) || !isFinite (c.b2[i]))
      return false;

    // The pole polynomial of a stable, causally realizable section must
    // have strictly positive DC and Nyquist sums. These same sums are the
    // denominators of the steady-state initialization below.
    const double dcDen = 1. + c.a1[i] + c.a2[i];
    const double nyqDen = 1. - c.a1[i] + c.a2[i];
    if (!isFinite (dcDen) || !isFinite (nyqDen) ||
        dcDen <= 0 || nyqDen <= 0)
      return false;
  }

  return true;
}

// Steady-state state for a constant input: initialize the section with
// x[n-1] = x[n-2] = its constant input and y[n-1] = y[n-2] = its constant
// output, obtained from the section's own DC gain. The DC gain of every
// section in the cascade is forwarded so each section starts on its own
// operating point instead of sharing one register value.
bool initializeSteadyState (const Coefficients& c, double input,
                            StageState* st)
{
  double steady = input;
  for (int i = 0; i < c.numStages; ++i)
  {
    const double dcGain = (c.b0[i] + c.b1[i] + c.b2[i]) /
                          (1. + c.a1[i] + c.a2[i]);
    if (!isFinite (dcGain) || !isFinite (steady))
      return false;

    st[i].x1 = steady;
    st[i].x2 = steady;
    st[i].y1 = steady * dcGain;
    st[i].y2 = steady * dcGain;

    if (!isFinite (st[i].y1) || !isFinite (st[i].y2))
      return false;

    steady *= dcGain;
  }
  return true;
}

// Run the cascade once over n samples spaced by "step". When "init" is
// true the states start from the constant steady state of the first
// sample; otherwise they continue from what the caller placed there.
bool runCascade (double* x, std::ptrdiff_t step, size_t n,
                 const Coefficients& c, StageState* st, bool init)
{
  if (n == 0)
    return true;

  if (init && !initializeSteadyState (c, x[0], st))
    return false;

  for (size_t k = 0; k < n; ++k)
  {
    double v = x[k * step];

    for (int i = 0; i < c.numStages; ++i)
    {
      const double out = c.b0[i] * v + c.b1[i] * st[i].x1 + c.b2[i] * st[i].x2
                       - c.a1[i] * st[i].y1 - c.a2[i] * st[i].y2;

      if (!isFinite (out))
        return false;

      st[i].x2 = st[i].x1;
      st[i].y2 = st[i].y1;
      st[i].x1 = v;
      st[i].y1 = out;
      v = out;
    }

    x[k * step] = v;
  }

  return true;
}

template <class Filter>
bool designAndRun (double* work, size_t start, size_t frames,
                   size_t channels, unsigned order, double sampleRate,
                   double cutoff)
{
  Filter filter;
  filter.setup (static_cast<int> (order), sampleRate, cutoff);

  Coefficients c;
  if (!extractCoefficients (filter, c))
    return false;

  // Odd reflection length p = min(frames-1, 6*numStages).
  size_t p = 0;
  {
    const size_t sixStages = 6 * static_cast<size_t> (c.numStages);
    p = (frames - 1 < sixStages) ? (frames - 1) : sixStages;
  }

  const size_t extFrames = frames + 2 * p;
  if (extFrames < frames)
    return false;

  std::vector<double> ext (extFrames);
  std::vector<double> channelExt (extFrames);

  std::vector<StageState> statesForward (static_cast<size_t> (c.numStages));
  std::vector<StageState> statesBackward (static_cast<size_t> (c.numStages));

  for (size_t ch = 0; ch < channels; ++ch)
  {
    const size_t off = start + ch;

    // Build the odd-reflection extension: the interior is mirrored and
    // negated about each endpoint, so sample index -k maps to 2*x[0]-x[k]
    // and index frames-1+k maps to 2*x[frames-1]-x[frames-1-k].
    for (size_t k = 0; k < p; ++k)
      ext[k] = 2. * work[off] - work[off + (p - k) * channels];

    for (size_t k = 0; k < frames; ++k)
      ext[p + k] = work[off + k * channels];

    for (size_t k = 0; k < p; ++k)
      ext[p + frames + k] =
        2. * work[off + (frames - 1) * channels]
        - work[off + (frames - 2 - k) * channels];

    for (size_t k = 0; k < extFrames; ++k)
      if (!isFinite (ext[k]))
        return false;

    // Forward pass over the whole extension.
    if (!runCascade (&ext[0], 1, extFrames, c, &statesForward[0], true))
      return false;

    for (size_t k = 0; k < extFrames; ++k)
      channelExt[k] = ext[extFrames - 1 - k];

    // Backward pass; the reverse of the forward output is the input.
    if (!runCascade (&channelExt[0], 1, extFrames, c, &statesBackward[0], true))
      return false;

    // Put the twice-filtered signal back in time order and keep only the
    // original middle interval.
    for (size_t k = 0; k < frames; ++k)
    {
      const double out = channelExt[extFrames - 1 - (p + k)];
      if (!isFinite (out))
        return false;
      work[off + k * channels] = out;
    }
  }

  return true;
}

} // namespace

bool zeroPhaseButterworth (double* interleaved,
                           size_t frames,
                           size_t channels,
                           bool highpass,
                           unsigned order,
                           double sampleRate,
                           double cutoff)
{
  if (interleaved == 0)
    return false;
  if (channels < 1 || channels > 8)
    return false;
  if (order < 1 || order > 8)
    return false;
  if (!isFinite (sampleRate) || !isFinite (cutoff))
    return false;
  if (!(sampleRate > 0.) || !(cutoff > 0.) || !(cutoff < sampleRate / 2.))
    return false;
  if (frames < 1)
    return false;
  if (frames > std::numeric_limits<size_t>::max() / channels)
    return false;

  const size_t total = frames * channels;

  for (size_t i = 0; i < total; ++i)
    if (!isFinite (interleaved[i]))
      return false;

  try
  {
    // Work on a copy so any failure leaves the caller's buffer untouched.
    std::vector<double> saved (interleaved, interleaved + total);
    std::vector<double> work (saved);

    bool ok = highpass
      ? designAndRun<Butterworth::HighPass<8> > (
          &work[0], 0, frames, channels, order, sampleRate, cutoff)
      : designAndRun<Butterworth::LowPass<8> > (
          &work[0], 0, frames, channels, order, sampleRate, cutoff);

    if (!ok)
      return false;

    for (size_t i = 0; i < total; ++i)
      if (!isFinite (work[i]))
        return false;

    std::copy (work.begin(), work.end(), interleaved);
    return true;
  }
  catch (const std::bad_alloc&)
  {
    return false;
  }
}

} // namespace Dsp
