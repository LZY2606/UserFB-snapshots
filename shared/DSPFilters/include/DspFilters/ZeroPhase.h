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
 * Offline zero-phase (forward-backward) Butterworth filter.
 *
 * Filters "frames" interleaved samples in place, using the same
 * Butterworth design and normalized cascade coefficients as the
 * realtime filters. The segment is extended at both ends with odd
 * reflections, filtered forward, reversed, filtered forward again,
 * reversed back, and the original middle interval is returned.
 *
 * This is a two-pass result; no magnitude compensation is applied.
 *
 * Returns false and leaves the input untouched if the parameters are
 * invalid, if any sample is not finite, or if finite, stably processable
 * coefficients or finite intermediate results cannot be produced.
 */
bool zeroPhaseButterworth (double* interleaved,
                           size_t frames,
                           size_t channels,
                           bool highpass,
                           unsigned order,
                           double sampleRate,
                           double cutoff);

}

#endif
