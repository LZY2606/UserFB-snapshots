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


#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <new>
#include <vector>

#include "zita-resampler/scrub-resampler.h"
#include "zita-resampler/resampler-table.h"


// ----------------------------------------------------------------------------
//
//  ScrubResampler
//
//  Renders band-limited audio from a random-access PCM source so that a
//  scrub can slow a forward pass down to zero and then run backwards.
//  Unlike Resampler, VResampler and CResampler it does not consume a
//  forward input stream: every output frame is computed directly from
//  the source frames around its own position.
//
//  The interpolation kernel is a windowed sinc whose width and cutoff
//  follow the true source speed.  With r the source speed in frames per
//  output frame, H = ceil(32 r), f = (1 - 2.6/32)/r and d = j - p,
//
//      g(d) = f sinc(f d) (0.384 + 0.500 cos(pi d / H)
//                                + 0.116 cos(2 pi d / H))  for |d| < H
//
//  and zero outside.  The kernel is tabulated by Resampler_table, using
//  the same phase interpolation and reference-counted lifetime handling
//  as the other resamplers.  The tables are prepared during setup();
//  render() never calls sin/cos, never allocates and never takes the
//  global table mutex.
//
//  The source cache is a window of consecutive source frames.  Samples
//  are only ever fetched from the Reader, never unpacked ahead of time,
//  and a frame once fetched stays cached until it is evicted from the
//  window.
//
// ----------------------------------------------------------------------------


namespace
{

// Phase rows per coefficient table, intermediate cutoff substeps per
// integer support width, and the largest support.
const unsigned SCRUB_NP    = 64;
const unsigned SCRUB_NSUB  = 8;
const unsigned SCRUB_MAX_H = 128;

// Exact support for a step: ceil(32 * |step| / 65536), with a minimum
// of 32 at or below nominal speed.
inline int scrub_h (int32_t step)
{
    int64_t a = step < 0 ? -(int64_t) step : (int64_t) step;
    if (a <= 65536) return 32;
    return (int) ((32 * a + 65535) / 65536);
}


// Exact speed r = max(1, |step| / 65536).
inline double scrub_r (int32_t step)
{
    int64_t a = step < 0 ? -(int64_t) step : (int64_t) step;
    if (a <= 65536) return 1.0;
    return (double) a * (1.0 / 65536.0);
}


// Map a step to a pair of neighbouring cutoff tables of support h and
// the linear blend between them.  Returns the first table index and
// sets *blend.
int scrub_table_index (const unsigned *tab_base, int32_t step,
                       double *blend)
{
    int h = scrub_h (step);
    if (h == 32)
    {
        *blend = 0.0;
        return (int) tab_base [32];
    }
    double r = scrub_r (step);
    double lo = (h - 1) / 32.0;
    double u = (r - lo) * 32.0 * SCRUB_NSUB;
    int ki = (int) floor (u);
    if (ki < 0) ki = 0;
    if (ki >= (int) SCRUB_NSUB) ki = (int) SCRUB_NSUB - 1;
    double b = u - ki;
    if (b < 0) b = 0;
    if (b > 1) b = 1;
    *blend = b;
    return (int) tab_base [h] + ki;
}


} // namespace


struct ScrubResampler::Impl
{
    // Sliding window of consecutive source frames, capacity equal to
    // 'capacity' frames.  'valid' marks frames actually fetched from
    // the Reader.  Window positions may lie outside [0, length); such
    // slots are simply never fetched.
    float    *cache;                  // capacity * channels floats
    unsigned char *valid;             // capacity
    uint64_t  base;
    uint64_t  end;                    // base + capacity
    size_t    capacity;
    bool      used;                   // window has been positioned

    // Staging area for one reader request (<= 256 frames).
    float    *stage;                  // 256 * channels

    // Coefficient bank, built once in setup().
    std::vector<Resampler_table *> tables;
    unsigned  tab_base [SCRUB_MAX_H + 1];   // first table index of each h

    // Geometry.
    unsigned  channels;
    uint64_t  length;
    unsigned  cache_frames;
    unsigned  max_block;
    Reader    reader;
    void     *user;

    int64_t   pos;                    // next position, Q16 source frames
    bool      ready;

    // Render scratch.
    float    *acc;                    // channels

    Impl (void);
    ~Impl (void);

    void release (void);
    void drop_cache (void);
    bool build_tables (void);

    bool cached (uint64_t idx) const
    {
        return used && idx >= base && idx < end && valid [idx - base];
    }

    int  ensure (int64_t a, int64_t b);       // 0 ok, 1 busy, 2 error
    void slide (uint64_t new_base);
    void render_frame (int64_t p, int32_t step, int64_t lo, int64_t hi);
};


ScrubResampler::Impl::Impl (void) :
    cache (0),
    valid (0),
    base (0),
    end (0),
    capacity (0),
    used (false),
    stage (0),
    channels (0),
    length (0),
    cache_frames (0),
    max_block (0),
    reader (0),
    user (0),
    pos (0),
    ready (false),
    acc (0)
{
    for (unsigned i = 0; i <= SCRUB_MAX_H; i++) tab_base [i] = 0;
}


ScrubResampler::Impl::~Impl (void)
{
    release ();
}


void ScrubResampler::Impl::release (void)
{
    for (size_t i = 0; i < tables.size (); i++)
    {
        Resampler_table::destroy (tables [i]);
    }
    tables.clear ();

    delete[] cache;
    delete[] valid;
    delete[] stage;
    delete[] acc;
    cache = 0;
    valid = 0;
    stage = 0;
    acc   = 0;

    channels = 0;
    length = 0;
    cache_frames = 0;
    max_block = 0;
    reader = 0;
    user = 0;
    pos = 0;
    ready = false;
    used = false;
    base = 0;
    end = 0;
    capacity = 0;
}


void ScrubResampler::Impl::drop_cache (void)
{
    used = false;
    base = 0;
    end = 0;
    if (valid) memset (valid, 0, capacity);
}


// Build the coefficient bank.  r == 1 is the specified cutoff with a
// 64-tap support; wider supports are tabulated in bands of SCRUB_NSUB
// substeps between consecutive integer support widths.  Every table is
// created with the explicit-cutoff factory, which matches cutoff and
// window type exactly, so tables of different cutoffs are never merged.
bool ScrubResampler::Impl::build_tables (void)
{
    tables.clear ();
    for (unsigned i = 0; i <= SCRUB_MAX_H; i++) tab_base [i] = 0;

    // r == 1: H = 32, cutoff 1 - 2.6/32.
    tab_base [32] = (unsigned) tables.size ();
    {
        Resampler_table *T = Resampler_table::create_scrub (
                1.0 - 2.6 / 32.0, 32, SCRUB_NP);
        if (!T) return false;
        tables.push_back (T);
    }

    // H = 33 .. 128, with SCRUB_NSUB + 1 cutoff values per width.
    for (unsigned h = 33; h <= SCRUB_MAX_H; h++)
    {
        tab_base [h] = (unsigned) tables.size ();
        for (unsigned k = 0; k <= SCRUB_NSUB; k++)
        {
            double r = (h - 1) / 32.0 + (double) k / (SCRUB_NSUB * 32.0);
            Resampler_table *T = Resampler_table::create_scrub (
                    (1.0 - 2.6 / 32.0) / r, h, SCRUB_NP);
            if (!T) return false;
            tables.push_back (T);
        }
    }
    return true;
}


// Shift the window so that it starts at new_base, keeping the valid
// frames that remain inside.  Window capacity is unchanged.
void ScrubResampler::Impl::slide (uint64_t new_base)
{
    if (new_base == base) return;

    int64_t shift = (int64_t) base - (int64_t) new_base;
    size_t cap = capacity;

    if (shift > 0)
    {
        // Move right; frames at index i go to i + shift.
        size_t keep = (size_t) shift < cap ? cap - (size_t) shift : 0;
        memmove (cache + (size_t) shift * channels, cache,
                 keep * channels * sizeof (float));
        memmove (valid + (size_t) shift, valid, keep);
        memset (valid, 0, (size_t) shift);
    }
    else
    {
        // Move left; frames at index i go to i - m.
        size_t m = (size_t) (-shift);
        if (m >= cap) { memset (valid, 0, cap); }
        else
        {
            size_t keep = cap - m;
            memmove (cache, cache + m * channels,
                     keep * channels * sizeof (float));
            memmove (valid, valid + m, keep);
            memset (valid + keep, 0, m);
        }
    }
    // Wrap Y = X + D: a window's position is arbitrary, only the index
    // mapping matters.
    base = new_base;
    end = base + (uint64_t) cap;
}


// Make sure every source frame in [a, b] is present in the cache.
// Frames outside the material are implicitly zero and need no fetch.
// Returns 0 on success, 1 if the source was Busy, 2 on a source error.
// On failure every prefix already returned remains cached.
int ScrubResampler::Impl::ensure (int64_t a, int64_t b)
{
    if (b < 0 || a >= (int64_t) length) return 0;
    if (a < 0) a = 0;
    if (b >= (int64_t) length) b = (int64_t) length - 1;
    if (a > b) return 0;

    uint64_t na = (uint64_t) a;
    uint64_t nb = (uint64_t) b;
    size_t cap = capacity;

    // Choose a window that contains [na, nb].  The legal base range is
    // [nb + 1 - cap, na].  Move as little as possible: if the request
    // extends past one end, shift just enough to bring it in, keeping
    // the rest of the resident frames.
    if (!used)
    {
        base = na;
        end = base + (uint64_t) cap;
        used = true;
        memset (valid, 0, cap);
    }
    else if (na < base || nb >= end)
    {
        uint64_t lo = (nb + 1 >= cap) ? nb + 1 - cap : 0;
        uint64_t hi = na;
        uint64_t want = base;
        if (want < lo) want = lo;
        if (want > hi) want = hi;
        slide (want);
    }

    // Fetch missing frames in reader requests of at most 256.  A request
    // always starts at the first not-yet-cached frame and covers only
    // consecutive uncached frames, so a cached prefix (including one a
    // Busy or Error read returned earlier) is never requested again.
    uint64_t p = na;
    while (p <= nb)
    {
        if (cached (p)) { p++; continue; }

        uint64_t q = p;
        while (q <= nb && !cached (q)) q++;
        size_t want = (size_t) (q - p);
        if (want > 256) want = 256;
        // Never request outside the window.
        if (p + want > end) want = (size_t) (end - p);
        if (want == 0) return 2;

        ReadResult rr = reader (user, p, want, stage);
        if (rr.frames > want) return 2;      // reader overran the request
        for (size_t i = 0; i < rr.frames; i++)
        {
            size_t slot = (size_t) (p + i - base);
            memcpy (cache + slot * channels, stage + i * channels,
                    channels * sizeof (float));
            valid [slot] = 1;
        }
        p += rr.frames;

        if (rr.status == SourceStatus::Ready)
        {
            if (rr.frames == 0) return 2;    // no progress on a Ready read
        }
        else if (rr.status == SourceStatus::Busy)
        {
            return 1;
        }
        else
        {
            return 2;
        }
    }
    return 0;
}


// Render one frame at position p.  Every slot in [lo, hi] that lies in
// the material is present in the cache.
void ScrubResampler::Impl::render_frame (int64_t p, int32_t step,
                                         int64_t lo, int64_t hi)
{
    int h = scrub_h (step);

    double blend;
    int ti = scrub_table_index (tab_base, step, &blend);
    Resampler_table *T0 = tables [ti];
    Resampler_table *T1 = tables [ti + (blend > 0.0 ? 1 : 0)];

    unsigned np = T0->nphase ();

    for (unsigned c = 0; c < channels; c++) acc [c] = 0.0f;

    int64_t frac = p & 0xFFFF;       // non-negative fractional part
    int64_t pint = p >> 16;

    for (int64_t j = lo; j <= hi; j++)
    {
        int64_t dq = (j - pint) * 65536 - frac;   // j - p in Q16
        int64_t ad = dq < 0 ? -dq : dq;

        unsigned m = (unsigned) (ad >> 16);
        if (m >= (unsigned) h) continue;
        double phi = (double) (ad & 0xFFFF) * (1.0 / 65536.0);

        // Phase-row interpolation, as in Resampler / VResampler.
        double ph = phi * np;
        unsigned row = (unsigned) ph;
        if (row >= np) { row = np - 1; ph = np; }
        double a = 1.0 - (ph - row);
        double w = ph - row;

        double g0 = a * T0->coeff (row, m) + w * T0->coeff (row + 1, m);
        double g = g0;
        if (blend > 0.0)
        {
            double g1 = a * T1->coeff (row, m) + w * T1->coeff (row + 1, m);
            g += blend * (g1 - g0);
        }

        // Frames outside the material contribute zero and are not cached.
        if (j < 0 || (uint64_t) j >= length) continue;
        const float *src = cache + (size_t) (j - base) * channels;
        float gf = (float) g;
        for (unsigned c = 0; c < channels; c++) acc [c] += gf * src [c];
    }
}


// ----------------------------------------------------------------------------
//  Public interface
// ----------------------------------------------------------------------------


ScrubResampler::ScrubResampler (void) :
    _impl (0)
{
}


ScrubResampler::~ScrubResampler (void)
{
    delete _impl;
}


bool ScrubResampler::setup (unsigned channels, uint64_t length,
                            unsigned cacheFrames, unsigned maxBlock,
                            Reader reader, void *user)
{
    if (channels < 1 || channels > 8) return false;
    if (length > (uint64_t(1) << 40)) return false;
    if (cacheFrames < 512 || cacheFrames > 4096) return false;
    if (maxBlock < 1 || maxBlock > 1024) return false;
    if (!reader) return false;

    // With a zero-length source every frame is silence, but positions and
    // the support window would still be well defined; the format allows
    // length 0 and renders silence.

    // Prepare a complete replacement so failure leaves the object as is.
    Impl *fresh = new (std::nothrow) Impl;
    if (!fresh) return false;

    fresh->channels = channels;
    fresh->length = length;
    fresh->cache_frames = cacheFrames;
    fresh->max_block = maxBlock;
    fresh->reader = reader;
    fresh->user = user;
    fresh->capacity = cacheFrames;

    fresh->cache  = new (std::nothrow) float [cacheFrames * (size_t) channels];
    fresh->valid  = new (std::nothrow) unsigned char [cacheFrames];
    fresh->stage  = new (std::nothrow) float [256 * (size_t) channels];
    fresh->acc    = new (std::nothrow) float [channels];
    if (!fresh->cache || !fresh->valid || !fresh->stage || !fresh->acc)
    {
        delete fresh;
        return false;
    }
    memset (fresh->valid, 0, cacheFrames);

    if (!fresh->build_tables ())
    {
        delete fresh;
        return false;
    }

    fresh->pos = 0;
    fresh->ready = true;

    delete _impl;
    _impl = fresh;
    return true;
}


bool ScrubResampler::seek (int64_t source_q16)
{
    if (!_impl || !_impl->ready) return false;
    // A position is stored directly in the signed 64-bit Q16 coordinate
    // model, so setting it involves no arithmetic that could overflow.
    // Positions outside the material are valid (those samples read as
    // zero and a later step may come back); seek only changes the next
    // position and drops the cached window.  It can fail only when the
    // object is not set up.
    _impl->pos = source_q16;
    _impl->drop_cache ();
    return true;
}


int64_t ScrubResampler::position_q16 (void) const
{
    if (!_impl || !_impl->ready) return 0;
    return _impl->pos;
}


void ScrubResampler::clear (void)
{
    delete _impl;
    _impl = 0;
}


RenderStatus ScrubResampler::render (const int32_t *step_q16, size_t request,
                                     float *output, size_t *produced)
{
    if (!_impl || !_impl->ready) return RenderStatus::Invalid;

    if (request == 0)
    {
        if (produced) *produced = 0;
        return RenderStatus::Ok;
    }

    if (request > _impl->max_block || !step_q16 || !output || !produced)
    {
        if (produced) *produced = 0;
        return RenderStatus::Invalid;
    }

    Impl *d = _impl;

    // Validate the whole batch before touching any state: every step in
    // range and every running position representable in signed 64-bit.
    // Validate the whole batch before touching any state: every step in
    // range, and every running position representable in signed 64-bit
    // Q16.  Positions may leave the material through a step (those
    // samples read as zero, and a later step may come back), but must
    // not overflow the 64-bit coordinate space.
    {
        __int128 p = (__int128) d->pos;
        const __int128 lo = (__int128) INT64_MIN;
        const __int128 hi = (__int128) INT64_MAX;
        for (size_t i = 0; i < request; i++)
        {
            int32_t s = step_q16 [i];
            if (s < -262144 || s > 262144)
            {
                if (produced) *produced = 0;
                return RenderStatus::Invalid;
            }
            p += s;
            if (p < lo || p > hi)
            {
                if (produced) *produced = 0;
                return RenderStatus::Invalid;
            }
        }
    }

    *produced = 0;

    for (size_t n = 0; n < request; n++)
    {
        int32_t step = step_q16 [n];
        int64_t p = d->pos;
        int h = scrub_h (step);

        int64_t frac = p & 0xFFFF;
        int64_t pint = p >> 16;

        // Support in source-frame indices.  With frac == 0 the frame at
        // pint is the only centre tap, so the right side stops one short.
        int64_t lo = pint - (int64_t) h + 1;
        int64_t hi = pint + (int64_t) (frac ? h : h - 1);

        int rc = d->ensure (lo, hi);
        if (rc != 0)
        {
            return rc == 1 ? RenderStatus::Busy : RenderStatus::SourceError;
        }

        d->render_frame (p, step, lo, hi);

        unsigned c = d->channels;
        for (unsigned k = 0; k < c; k++)
        {
            output [n * c + k] = d->acc [k];
        }
        *produced = n + 1;

        // Validated above: this cannot overflow.
        d->pos = p + step;
    }

    return RenderStatus::Ok;
}
