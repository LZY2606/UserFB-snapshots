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

#include "DspFilters/Common.h"
#include "DspFilters/ZeroPhase.h"
#include "DspFilters/Butterworth.h"

#include <cmath>
#include <limits>
#include <vector>

namespace Dsp {

namespace {

// The maximum filter order, and therefore the maximum number of second
// order sections, supported by the offline entry point.
const int maxOrder = 8;
const int maxStages = (maxOrder + 1) / 2;

bool isFinite (double v)
{
  return v == v && v != std::numeric_limits<double>::infinity()
                && v != -std::numeric_limits<double>::infinity();
}

// Runs the cascade once over one channel, in the direction given by dir
// (+1 forward, -1 backward), starting at index first.
//
// On this pass's first sample every section is started from the constant
// steady state belonging to the value that section receives first. Because
// each section is seeded from its own first input, the direct current gain
// of the earlier sections is carried into the later ones rather than each
// section being forced to the same starting register.
//
// Returns false if a steady state cannot be formed or any intermediate
// sample is not finite.
bool runCascade (Cascade& filter,
                 std::vector<double>& data,
                 std::ptrdiff_t first,
                 std::ptrdiff_t dir,
                 size_t count)
{
  const int numStages = filter.getNumStages();

  // Working direct form II state, one pair per section.
  double w1[maxStages];
  double w2[maxStages];
  for (int i = 0; i < maxStages; ++i) {
    w1[i] = 0.;
    w2[i] = 0.;
  }

  std::ptrdiff_t index = first;
  for (size_t n = 0; n < count; ++n, index += dir)
  {
    double in = data[(size_t) index];

    for (int i = 0; i < numStages; ++i)
    {
      const BiquadBase& s = filter[i];
      const double den = 1. + s.m_a1 + s.m_a2;

      if (n == 0) {
        // Constant steady state for this section's first input: v = x/den.
        if (!isFinite (den) || den == 0.)
          return false;
        w1[i] = in / den;
        w2[i] = w1[i];
      }

      const double v = in - s.m_a1 * w1[i] - s.m_a2 * w2[i];
      const double out = s.m_b0 * v + s.m_b1 * w1[i] + s.m_b2 * w2[i];
      w2[i] = w1[i];
      w1[i] = v;

      if (!isFinite (out))
        return false;
      in = out;
    }

    data[(size_t) index] = in;
  }

  return true;
}

// Builds one odd reflection of the block around both endpoints:
//
//   ext[0] .. ext[p-1]            odd reflection about x[0]
//   ext[p] .. ext[p + frames-1]   the block itself
//   ext[p + frames] ..            odd reflection about x[frames-1]
//
// The reflected sample is twice the endpoint minus the mirrored interior
// sample. p is capped at frames-1 so the mirrored index always stays inside
// the block; for a single frame p is zero and the extension is the sample.
// Returns false if a reflected sample is not finite.
bool buildExtension (const std::vector<double>& x,
                     size_t frames,
                     size_t p,
                     std::vector<double>& ext)
{
  ext.resize (frames + 2 * p);

  for (size_t i = 0; i < frames; ++i)
    ext[p + i] = x[i];

  const double lo = x[0];
  const double hi = x[frames - 1];

  for (size_t j = 1; j <= p; ++j)
  {
    const double left  = 2. * lo - x[j];
    const double right = 2. * hi - x[frames - 1 - j];
    if (!isFinite (left) || !isFinite (right))
      return false;
    ext[p - j]              = left;
    ext[p + frames - 1 + j] = right;
  }

  return true;
}

// Checks that the designed sections can be realized in this precision:
// every coefficient finite and every pole strictly inside the unit circle.
bool sectionsAreRealizable (Cascade& filter, int numStages)
{
  for (int i = 0; i < numStages; ++i)
  {
    const BiquadBase& s = filter[i];
    if (!isFinite (s.m_a0) || !isFinite (s.m_a1) || !isFinite (s.m_a2) ||
        !isFinite (s.m_b0) || !isFinite (s.m_b1) || !isFinite (s.m_b2))
      return false;

    // Poles solve z^2 + a1 z + a2 = 0.
    const double a1 = s.m_a1;
    const double a2 = s.m_a2;
    const double disc = a1 * a1 - 4. * a2;
    if (!isFinite (disc))
      return false;

    if (disc >= 0) {
      const double r = std::sqrt (disc);
      const double p1 = (-a1 + r) / 2.;
      const double p2 = (-a1 - r) / 2.;
      if (!(std::fabs (p1) < 1.) || !(std::fabs (p2) < 1.))
        return false;
    } else {
      if (!(std::sqrt (a2) < 1.))
        return false;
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
  if (!interleaved || frames == 0)
    return false;
  if (channels < 1 || channels > 8)
    return false;
  if (order < 1 || order > (unsigned) maxOrder)
    return false;
  if (!isFinite (sampleRate) || sampleRate <= 0)
    return false;
  if (!isFinite (cutoff) || cutoff <= 0 || cutoff >= sampleRate / 2)
    return false;

  for (size_t i = 0; i < frames * channels; ++i)
    if (!isFinite (interleaved[i]))
      return false;

  // Design the cascade with the library's existing Butterworth code. The
  // PoleFilter wrappers supply the cascade storage for maxOrder.
  Butterworth::LowPass<maxOrder> lowPass;
  Butterworth::HighPass<maxOrder> highPassFilter;

  Cascade* filter;
  if (highpass) {
    highPassFilter.setup ((int) order, sampleRate, cutoff);
    filter = &highPassFilter;
  } else {
    lowPass.setup ((int) order, sampleRate, cutoff);
    filter = &lowPass;
  }

  const int numStages = (int) ((order + 1) / 2);
  if (!sectionsAreRealizable (*filter, numStages))
    return false;

  const size_t p = std::min (frames - 1, (size_t) (6 * numStages));

  // Work on a private copy so the caller's buffer is only touched on
  // success.
  std::vector<double> original (frames * channels);
  for (size_t i = 0; i < frames * channels; ++i)
    original[i] = interleaved[i];

  std::vector<double> result (frames * channels);
  std::vector<double> ext;
  std::vector<double> channel (frames);

  for (size_t c = 0; c < channels; ++c)
  {
    for (size_t i = 0; i < frames; ++i)
      channel[i] = original[i * channels + c];

    if (!buildExtension (channel, frames, p, ext))
      return false;

    // Forward pass, then backward pass over the whole extension. The block
    // itself returns to the centre of the buffer.
    if (!runCascade (*filter, ext, 0, 1, ext.size()))
      return false;
    if (!runCascade (*filter, ext, (std::ptrdiff_t) ext.size() - 1, -1,
                     ext.size()))
      return false;

    for (size_t i = 0; i < frames; ++i)
      result[i * channels + c] = ext[p + i];
  }

  for (size_t i = 0; i < frames * channels; ++i)
    interleaved[i] = result[i];

  return true;
}

} // namespace Dsp
