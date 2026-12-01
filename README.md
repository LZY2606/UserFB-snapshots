# zita-resampler

Zita-resampler is a C++ library for sample rate conversion of
audio signals. Full documentation is available in HTML format,
see the 'docs' directory.


ScrubResampler
--------------

`ScrubResampler` (header `source/zita-resampler/scrub-resampler.h`)
renders band-limited audio straight from a random-access PCM source,
for scrubbing a timeline: a forward pass can slow to a standstill and
then run backwards without a forward-only input stream. The existing
`Resampler`, `VResampler` and `CResampler` keep their original
forward-stream interfaces.

### Units

* A *source frame* is one sample per channel in the material. The
  material is `length` source frames long (0 .. 2^40), with `channels`
  interleaved channels (1 .. 8).
* An *output frame* is one interleaved output sample set written by
  `render()`.
* Source positions are signed 64-bit Q16 values: the integer part is a
  source-frame index and the low 16 bits are the fraction of a frame.
  `step_q16` is likewise a per-output-frame step, so `65536` is one
  source frame per output frame (speed 1), `0` holds the position, and
  `-65536` is playback at speed -1.
* `render()` steps are limited to [-262144, 262144], i.e. [-4, +4] times
  speed. Positions may run past either end of the material; samples
  outside read as zero and a later step may come back.

### Anti-aliasing when reversing

The interpolation kernel is a windowed sinc whose width `H` and cutoff
`f` follow the true source speed `r`:

```
r   = max(1, |step_q16| / 65536)
H   = ceil(32 r)
f   = (1 - 2.6/32) / r
g(d)= f sinc(f d) (0.384 + 0.500 cos(pi d/H) + 0.116 cos(2 pi d/H))
```

for `|d| < H`, and zero outside. At high speed the kernel widens and its
cutoff falls, so for example a reverse pass at 4x still band-limits the
output instead of aliasing it. The sign of the step only chooses the
direction of travel; the kernel is symmetric (the fractional part of the
position is never negated), so reversing and going forward again pass
through the same fractional positions.

### Source reader

```
enum class SourceStatus { Ready, Busy, Error };
struct ReadResult { size_t frames; SourceStatus status; };
using Reader = ReadResult (*)(void *user, uint64_t first,
                              size_t frames, float *interleaved);
```

The reader is called with an absolute, non-negative `first` and a count
of at most 256 frames, never beyond `length`. It fills all channels of
the requested contiguous prefix and returns how many frames it actually
produced (a short read is fine for `Ready`, which must make progress).
`Busy` and `Error` may return a valid prefix too; that prefix is kept.
`render()` never polls a busy source: it returns `Busy` at once with the
complete output prefix already produced, leaving the position and step
for that frame unconsumed, so the caller can resubmit the remaining
`step_q16` array. Cached source frames are never requested twice until
they are evicted, and at zero speed repeated renders do not call the
reader at all.

### Example

```cpp
#include "zita-resampler/scrub-resampler.h"
#include <cmath>
#include <vector>

struct Track
{
    unsigned channels;
    unsigned long long length;
    const std::vector<float> *pcm;
};

static ReadResult read_track (void *user, uint64_t first,
                              size_t frames, float *out)
{
    Track *t = (Track *) user;
    size_t n = 0;
    while (n < frames && first + n < t->length)
    {
        for (unsigned c = 0; c < t->channels; c++)
            out [n * t->channels + c] = (*t->pcm) [(first + n) * t->channels + c];
        n++;
    }
    return ReadResult { n, SourceStatus::Ready };
}

int main ()
{
    // A short mono track: 0.5 * sin at 0.01 cycles/source-frame.
    const unsigned long long len = 1u << 18;
    std::vector<float> pcm (len);
    for (unsigned long long i = 0; i < len; i++)
        pcm [i] = 0.5f * std::sin (2 * M_PI * 0.01 * (double) i);
    Track track { 1, len, &pcm };

    ScrubResampler r;
    r.setup (track.channels, track.length, 2048, 256, read_track, &track);

    // Scrub: +0.5x for a while, stop, then -0.5x.  256 output frames.
    std::vector<int32_t> step (256, 32768);
    for (int n = 128; n < 192; n++) step [n] = 0;
    for (int n = 192; n < 256; n++) step [n] = -32768;

    std::vector<float> out (256 * track.channels);
    size_t produced = 0;
    RenderStatus st = r.render (step.data (), 256, out.data (), &produced);
    if (st == RenderStatus::Busy || st == RenderStatus::SourceError)
    {
        // Retry from produced with step.data () + produced; the position
        // and step of the unfinished frame were not consumed.
    }
    r.clear ();
    return st == RenderStatus::Ok ? 0 : 1;
}
```

`setup()` prepares the coefficient tables (independent of the material
length), `render()` performs no heap allocation and takes no lock.
`seek()` repositions the next source frame and drops the cached window;
`clear()` releases everything, after which `render()` returns `Invalid`.


Release 1.8.0  (30/12/2020)
---------------------------

* Added SSE2 support for Resampler and VResampler.
  This is enabled by default in the Makefile.
* Cleanup and some minor bug fixes.


Release 1.6.2  (25/08/2018)
---------------------------

* Maintenance release.


Release 1.6.0  (16/10/2016)
---------------------------

* Added VResampler::set_phase ().


Release 1.2.0  (25/09/2012)
---------------------------

* Added the zretune application and its manpage.


Release 1.1.0  (26/01/2012)
---------------------------

* VResampler class added - provides arbitrary and variable
  resampling ratio, see docs.

* This release is NOT binary compatible with previous ones
  (0.x.x) and requires recompilation of applications using it.

* This release is API compatible with the previous one. But if
  you are using the now deprecated filtlen() function please
  replace this by inpsize() which provides the same information. 

* The inpdist() function has been added, see docs.

* The ratio_a() and ratio_b() calls have been removed, if this
  is a problem (I'd be surprised) they can be added again.

* The include files are now in $PREFIX/include/zita-resampler/.
  Please DO remove any old ones manually after installing this
  version. Compiling using the old includes and linking with
  the new library will create havoc.

* #defines and static functions are added for compile time and
  run time version checking, see resampler-table.h. 

-- 
FA
