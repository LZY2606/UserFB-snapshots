// ----------------------------------------------------------------------------
//
//  Copyright (C) 2026 Fons Adriaensen <fons@linuxaudio.org>
//
//  This program is free software; you can redistribute it and/or modify
//  it under the terms of the GNU General Public License as published by
//  the Free Software Foundation; either version 3 of the License, or
//  (at your option) any later version.
//
//  This program is distributed in the hope that it will be useful,
//  but WITHOUT ANY WARRANTY; without even the implied warranty of
//  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
//  GNU General Public License for more details.
//
//  You should have received a copy of the GNU General Public License
//  along with this program.  If not, see <http://www.gnu.org/licenses/>.
//
// ----------------------------------------------------------------------------


#ifndef __SCRUB_RESAMPLER_H
#define __SCRUB_RESAMPLER_H


#include <stddef.h>
#include <stdint.h>


// Status of a source read request.  Ready may return a short prefix,
// Busy and Error may return a valid prefix as well.
enum class SourceStatus { Ready, Busy, Error };


// Result of one Reader invocation.  'frames' is the number of complete
// interleaved frames in the requested contiguous prefix, never more
// than the number requested.
struct ReadResult
{
    size_t       frames;
    SourceStatus status;
};


// Random-access PCM source, borrowed for the lifetime of the resampler.
// 'first' is an absolute, non-negative source frame index, 'frames' is
// the requested count and 'interleaved' receives frames * channels
// floats.  The reader must stay within the material length.
using Reader = ReadResult (*) (void *user, uint64_t first,
                               size_t frames, float *interleaved);


enum class RenderStatus { Ok, Busy, SourceError, Invalid };


class ScrubResampler
{
public:

    ScrubResampler (void);
    ~ScrubResampler (void);

    // Prepare for a source of 'channels' (1..8) interleaved channels and
    // 'length' (0..2^40) source frames.  The source cache holds
    // 'cacheFrames' (512..4096) frames, requests are capped at
    // 'maxBlock' (1..1024) frames.  The source is borrowed until
    // clear(), the next position is source frame 0.
    bool setup (unsigned channels, uint64_t length, unsigned cacheFrames,
                unsigned maxBlock, Reader reader, void *user);

    // Move the next source position to source_q16 (Q16 source frames),
    // discarding the cached material.  Fails, leaving the object
    // unchanged, if the position cannot be represented.
    bool seek (int64_t source_q16);

    // Render 'request' output frames.  step_q16[n] is the signed source
    // step for output frame n, in Q16 source frames ([-4, 4] times
    // speed).  Each frame is sampled at the current position and then
    // the position advances by step_q16[n] / 65536.  Output is
    // interleaved float.  On Busy/SourceError the complete prefix
    // already produced is returned in *produced; the current position
    // and step are not consumed and the same step array may be
    // resubmitted.  On Invalid nothing is produced or modified.
    RenderStatus render (const int32_t *step_q16, size_t request,
                         float *output, size_t *produced);

    // Next source position in Q16 source frames.
    int64_t position_q16 (void) const;

    // Release all resources; render() returns Invalid afterwards.
    void clear (void);

private:

    struct Impl;
    Impl *_impl;

    ScrubResampler (const ScrubResampler &);
    ScrubResampler &operator= (const ScrubResampler &);
};


#endif
