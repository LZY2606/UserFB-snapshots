// alpha_tape v1.00 -- ISC license
//
// An independent companion to canvas_ity for recording and offline replaying
// the alpha-weighted compositing operations that canvas_ity performs.
//
// This header is self-contained: it does not include (and has no dependency
// on) canvas_ity.hpp.  Only alpha_tape.cpp needs to be linked in order to
// hold, serialize, deserialize, replay, and differentiate a captured tape.
//
// A tape is an immutable description of the per-pixel compositing writes that
// a canvas performed while a capture session was active.  Every write stores
// the coverage and paint (or filtered shadow) contribution BEFORE any global
// alpha, the clip visibility, the Porter-Duff operator, and an optional tag
// naming one shared scalar alpha parameter.  Replaying re-derives the whole
// image from the recorded background for a new parameter vector, and reports
// the analytic gradient of sum(adjoint * image) with respect to each shared
// parameter.  Every other quantity (geometry, paint, clipping, operator, and
// replacement bytes) is treated as a constant.
//
// See task_support/alpha_contract.md for the binary protocol.

#ifndef CANVAS_ITY_ALPHA_TAPE_HPP
#define CANVAS_ITY_ALPHA_TAPE_HPP

#include <cstddef>
#include <istream>
#include <ostream>
#include <vector>

namespace canvas_ity
{

/// @brief  Counts of the pixel stores that a capture actually recorded.
///
/// `writes` counts every direct store to the pixel buffer performed by the
/// production rendering loops, including stores whose source was fully
/// transparent.  `shadow_writes` is the subset done by the shadow pass and
/// `barrier_writes` is the subset done by put_image_data().  Save/restore and
/// skipped coverage are not counted.
struct AlphaStats
{
    std::size_t writes;
    std::size_t shadow_writes;
    std::size_t barrier_writes;
};

/// @brief  Result of AlphaTape::evaluate().
///
/// Both vectors hold width*height*4 row-major RGBA double components in linear
/// premultiplied form.  `image` is the replayed image; `gradient` holds the
/// derivative of sum(adjoint * image) with respect to each shared parameter.
struct AlphaResult
{
    std::vector< double > image;
    std::vector< double > gradient;
};

/// @brief  An immutable recording of alpha-weighted pixel composites.
class AlphaTape
{
public:
    /// @brief  Construct an empty tape (zero size, no parameters, no records).
    ///
    /// An empty tape cannot be evaluated or serialized.
    ///
    AlphaTape();

    /// @brief  Width of the captured canvas in pixels.
    std::size_t width() const;

    /// @brief  Height of the captured canvas in pixels.
    std::size_t height() const;

    /// @brief  The parameter vector the capture began with.
    const std::vector< double > &parameters() const;

    /// @brief  Counts of the pixel stores that were recorded.
    AlphaStats stats() const;

    /// @brief  Replay the tape for a new parameter vector.
    ///
    /// Runs from the recorded background through every record in order,
    /// starting from zero each call, so repeated and interleaved calls are
    /// independent.  Never touches a canvas and performs no numerical
    /// differentiation.
    ///
    /// @param parameters       one value in [0, 1] per shared parameter
    /// @param output_adjoint   width*height*4 adjoint values for the image
    /// @return                 the replayed image and parameter gradient
    /// @throws std::invalid_argument for an empty tape, a wrong-sized or
    ///         non-finite adjoint, or a wrong-sized, non-finite, or
    ///         out-of-range parameter vector
    ///
    AlphaResult evaluate(
        const std::vector< double > &parameters,
        const std::vector< double > &output_adjoint ) const;

    /// @brief  Write the tape in the canonical little-endian binary format.
    ///
    /// @throws std::runtime_error if the tape is empty, exceeds the protocol
    ///         limits, or the stream fails
    ///
    void save(
        std::ostream &stream ) const;

    /// @brief  Read a tape in the canonical little-endian binary format.
    ///
    /// A new tape is returned only after the entire input has been validated;
    /// a malformed input throws std::runtime_error.
    ///
    static AlphaTape load(
        std::istream &stream );

private:
    friend class AlphaTapeBuilder;

    std::size_t size_x;
    std::size_t size_y;
    std::vector< double > initial_parameters;
    std::vector< double > background;
    AlphaStats counts;

    struct record
    {
        unsigned char kind;
        unsigned long long pixel;
        unsigned char operation;
        int tag;
        double alpha;
        double visibility;
        double source[ 4 ];
    };
    std::vector< record > records;
};

/// @brief  Internal accumulator used by canvas capture.
///
/// Not part of the public replay API: it exists so that canvas_ity.hpp can
/// build an AlphaTape without reaching into its private storage.  It owns the
/// same immutable data that the finished tape will hold.
class AlphaTapeBuilder
{
public:
    AlphaTapeBuilder();

    bool begin(
        std::size_t width,
        std::size_t height,
        const std::vector< double > &parameters,
        const std::vector< double > &background );

    void record(
        unsigned char kind,
        unsigned long long pixel,
        unsigned char operation,
        int tag,
        double alpha,
        double visibility,
        const double source[ 4 ] );

    const std::vector< double > &parameters() const;
    std::size_t width() const;
    std::size_t height() const;

    AlphaTape finish();

private:
    AlphaTape tape;
    std::size_t writes;
    std::size_t shadow_writes;
    std::size_t barrier_writes;
};

}

#endif // CANVAS_ITY_ALPHA_TAPE_HPP
