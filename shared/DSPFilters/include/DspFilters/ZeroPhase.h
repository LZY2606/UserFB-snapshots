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

#ifndef DSPFILTERS_ZEROPHASE_H
#define DSPFILTERS_ZEROPHASE_H

#include "DspFilters/Common.h"

#include <cstddef>

namespace Dsp {

/*
 * Offline (non real time) zero phase Butterworth filtering.
 *
 * Applies the same Butterworth low pass or high pass design used by the
 * real time classes to an interleaved buffer, but runs the cascade in both
 * directions so the phase response cancels. The block is processed in
 * place; nothing outside the block is touched.
 *
 * The signal is odd reflected about both endpoints to build finite
 * extensions (the reflection is y = 2 * edge - mirror sample). Each pass
 * starts every second order section from the constant steady state that
 * belongs to that section's own first input, so the direct current gain
 * of the cascade is carried through the stages instead of being reset to
 * zero at the block edges. The input is only modified once the complete
 * result is known to be finite, so a failure leaves it untouched.
 *
 * Returns false for invalid arguments, non finite coefficients or data,
 * or if any intermediate result is not finite.
 */
bool zeroPhaseButterworth (double* interleaved,
                           size_t frames,
                           size_t channels,
                           bool highpass,
                           unsigned order,
                           double sampleRate,
                           double cutoff);

} // namespace Dsp

#endif
