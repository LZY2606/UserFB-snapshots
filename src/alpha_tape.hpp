// alpha_tape.hpp -- ISC license
//
// Permission to use, copy, modify, and/or distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.
//
// THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
// WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
// MERCHANTABILITY AND FITNESS.  IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
// ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
// WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
// ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
// OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.

// ======== ABOUT ========
//
// This module is the rasterizer-free half of the alpha-capture pipeline.
// It owns an immutable record of the pixel composites that a canvas_ity
// canvas actually performed while a capture session was active, and it can
// replay those composites under a new set of drawing-alpha parameters while
// computing the analytic gradient of sum(adjoint * image) with respect to
// every shared alpha parameter.
//
// The header is fully self-contained: it depends only on the C++17 standard
// library, never on canvas_ity.hpp, and has no build-time configuration
// macros.  Link exactly one translation unit that defines
// ALPHA_TAPE_IMPLEMENTATION (the accompanying alpha_tape.cpp does so).
//
// Images, the initial background, and source colors are row-major
// width*height*4 arrays of IEEE754 binary64 values, in RGBA order, using the
// same linear, premultiplied color space as the producing canvas.
//
// The on-disk protocol is a little-endian, unpadded stream described by
// ALPHATP1:
//
//     8 bytes  ASCII magic "ALPHATP1"
//     uint32   width, height, parameter_count
//     uint64   record_count
//     width*height*4 binary64 initial background values
//     parameter_count binary64 original parameter values
//     record_count fixed 62-byte records, each made of
//         uint8  kind (0 = main composite, 1 = shadow composite,
//                     2 = direct pixel replacement)
//         uint64 pixel_index
//         uint8  composite operator enum
//         int32  parameter tag (-1 = unbound)
//         binary64 constant_alpha
//         binary64 clip_visibility
//         4 x binary64 source RGBA
//
// A tape is immutable once produced: evaluate(), save(), and the accessors
// never modify it, so evaluations may be repeated or interleaved freely and
// copies share the same underlying record storage.

#ifndef ALPHA_TAPE_HPP
#define ALPHA_TAPE_HPP

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <memory>
#include <vector>

namespace canvas_ity
{

// Counts of the pixel stores that were recorded.  "writes" covers every
// main, shadow, and direct-replacement store; "shadow_writes" is the shadow
// subset and "barrier_writes" the direct pixel replacement subset.
struct AlphaStats
{
    std::size_t writes;
    std::size_t shadow_writes;
    std::size_t barrier_writes;
};

// One recorded pixel store.  For composite kinds (0 and 1) source is the
// coverage*paint or filtered-shadow color before the drawing alpha; for the
// replacement kind (2) it is the premultiplied replacement color and the
// remaining fields carry the fixed canonical values op=0, tag=-1,
// constant_alpha=1, clip=1.
struct AlphaRecord
{
    std::uint8_t kind;
    std::uint64_t pixel_index;
    std::uint8_t op;
    std::int32_t tag;
    double constant_alpha;
    double clip;
    double source[ 4 ];
};

// The output of one replay: the full floating-point image in row-major
// RGBA and one analytic gradient entry per recorded parameter.
struct AlphaResult
{
    std::vector< double > image;
    std::vector< double > gradient;
};

// The immutable payload of a finished tape.  The canvas capture code fills
// one of these while a session is active and hands it to AlphaTape when the
// session ends; afterwards it is never mutated.
struct AlphaCaptureData
{
    std::size_t width = 0;
    std::size_t height = 0;
    std::vector< double > parameters;
    std::vector< double > background;
    std::vector< AlphaRecord > records;
    AlphaStats stats = AlphaStats{ 0, 0, 0 };
};

class AlphaTape
{
public:

    // Construct an empty tape.  An empty tape has zero dimensions, no
    // parameters, and zero stats; it cannot be evaluated or serialized.
    AlphaTape();

    // Tapes are cheap to copy because they share immutable record storage.
    AlphaTape(
        AlphaTape const &that );
    AlphaTape &operator=(
        AlphaTape const &that );
    AlphaTape(
        AlphaTape &&that ) noexcept;
    AlphaTape &operator=(
        AlphaTape &&that ) noexcept;
    ~AlphaTape();

    std::size_t width() const;
    std::size_t height() const;
    std::vector< double > const &parameters() const;
    AlphaStats stats() const;

    // Replay every recorded operation from the recorded background, using
    // the supplied parameter values in place of the bound drawing alphas,
    // and back-propagate the output adjoint through the whole sequence.
    // The adjoint is a row-major width*height*4 RGBA array.  Throws
    // std::invalid_argument on an empty tape, a parameter or adjoint vector
    // of the wrong length, non-finite values, or parameters outside [0,1].
    AlphaResult evaluate(
        std::vector< double > const &parameters,
        std::vector< double > const &output_adjoint ) const;

    // Write the canonical little-endian protocol.  Throws
    // std::runtime_error if the stream cannot accept the whole tape.
    void save(
        std::ostream &stream ) const;

    // Read and fully validate a tape before returning it.  Any protocol
    // violation (bad magic, truncation, trailing bytes, over-limit sizes,
    // unknown enumerants, noncanonical fields, non-finite data) throws
    // std::runtime_error; no partially constructed tape is published.
    static AlphaTape load(
        std::istream &stream );

    // Private construction entry point used by the canvas capture code.
    explicit AlphaTape(
        std::shared_ptr< AlphaCaptureData > data );

private:
    std::shared_ptr< AlphaCaptureData > data_;
};

} // namespace canvas_ity

#endif // ALPHA_TAPE_HPP
