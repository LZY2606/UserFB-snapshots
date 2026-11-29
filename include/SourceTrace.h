////////////////////////////////////////////////////////////////////////////////
///
/// SourceTrace.h - Public source contribution tracing types for SoundTouch.
///
/// A SourceRow describes one output sample (frame) as a linear combination of
/// real input frames. The same row applies to every channel. Frames are
/// identified by the integer input frame number supplied when tracing was
/// enabled; they are not floating point time positions.
///
////////////////////////////////////////////////////////////////////////////////

#ifndef SOUNDTOUCH_SOURCE_TRACE_PUBLIC_H
#define SOUNDTOUCH_SOURCE_TRACE_PUBLIC_H

#include <cstdint>
#include <vector>

namespace soundtouch
{

/// A single contribution of one real input frame to an output sample.
struct SourceWeight
{
    /// Number of the real input frame, counting from the firstFrame value
    /// given to enableSourceTrace().
    uint64_t frame;

    /// Linear coefficient with which this frame contributes. May be negative.
    double weight;
};

/// The complete set of source contributions for a single output frame.
/// Rows are always kept sorted by 'frame' in strictly ascending order,
/// without duplicate frame numbers. An empty row means the output frame is
/// produced solely from padding silence that has no source identity.
using SourceRow = std::vector<SourceWeight>;

} // namespace soundtouch

#endif // SOUNDTOUCH_SOURCE_TRACE_PUBLIC_H
