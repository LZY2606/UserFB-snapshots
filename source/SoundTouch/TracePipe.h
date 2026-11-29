////////////////////////////////////////////////////////////////////////////////
///
/// TracePipe - internal FIFO that carries PCM samples together with one
/// SourceRow per frame through the processing stages. The PCM side is a plain
/// FIFOSampleBuffer so that the existing sample processing code keeps operating
/// on exactly the same buffers; rows travel in parallel and are consumed in
/// strict lock-step with the samples.
///
/// This header is internal to the SoundTouch library.
///
////////////////////////////////////////////////////////////////////////////////

#ifndef SOUNDTOUCH_TRACE_PIPE_H
#define SOUNDTOUCH_TRACE_PIPE_H

#include <cstdint>
#include <vector>

#include "STTypes.h"
#include "FIFOSampleBuffer.h"
#include "SourceTrace.h"

namespace soundtouch
{

/// Insert one (frame, weight) contribution into a row, keeping frames in
/// strictly ascending order. Contributions of the same frame are merged.
/// Exact zeroes are dropped, nonzero (also negative) terms are kept.
void rowAddTerm(SourceRow &row, uint64_t frame, double weight);

/// Add every term of 'src' multiplied by 'scale' to 'dst', merging entries
/// that refer to the same frame.
void rowMergeScaled(SourceRow &dst, const SourceRow &src, double scale);

class TracePipe
{
protected:
    /// PCM samples, identical layout/behavior to the previous standalone
    /// FIFOSampleBuffer members.
    FIFOSampleBuffer sampleBuffer;

    /// One row per frame currently in 'sampleBuffer'. Empty rows mark frames
    /// that have no real source identity (padding silence).
    std::vector<SourceRow> rows;

    /// Index of the first still-valid row inside 'rows'.
    size_t rowPos = 0;

public:
    TracePipe(int numChannels = 2);

    void setChannels(int numChannels);
    int getChannels() const;

    /// Direct access to the PCM side, needed by the unchanged DSP routines.
    FIFOSampleBuffer &pcm() { return sampleBuffer; }
    const FIFOSampleBuffer &pcm() const { return sampleBuffer; }

    /// Append samples that carry no source identity. An empty row is stored
    /// for every pushed frame.
    void putTraced(const SAMPLETYPE *samples, uint numSamples,
                   const SourceRow *frameRows);

    /// Reserve PCM write space for direct (DSP-style) writes. Pair with
    /// commit() once the produced rows are known.
    SAMPLETYPE *ptrEnd(uint slackCapacity);

    /// Commit frames previously reserved with ptrEnd(). 'frameRows' must
    /// contain exactly numSamples entries.
    void commit(uint numSamples, const SourceRow *frameRows);

    /// Append rows only, for frames whose PCM was already pushed through
    /// pcm().putSamples(). 'frameRows' must contain exactly numSamples entries.
    void commitRows(uint numSamples, const SourceRow *frameRows);

    /// Append PCM/rows taken from another pipe starting at frame 'srcIndex'.
    void copyFrom(TracePipe &src, uint srcIndex, uint numSamples);

    /// Read frames out, optionally handing over their rows (moved). Returns
    /// the number of frames delivered.
    uint receiveSamples(SAMPLETYPE *output, uint maxSamples,
                        std::vector<SourceRow> *outRows);

    /// Remove frames from the front, discarding PCM and rows.
    uint receiveSamples(uint maxSamples);

    /// Drop rows for 'numSamples' front frames without touching the PCM side.
    /// Used when a DSP routine already consumed the PCM itself.
    void consumeRowsOnly(uint numSamples);

    uint numSamples() const { return sampleBuffer.numSamples(); }
    int isEmpty() const { return sampleBuffer.isEmpty(); }
    void clear();

    /// Trim the pipe down to numSamples frames, PCM and rows together.
    uint adjustAmountOfSamples(uint numSamples);

    /// Row belonging to the frame at 'index' relative to the pipe front.
    const SourceRow &rowAt(uint index) const { return rows[rowPos + index]; }

    /// Contiguous row storage, e.g. for feeding another stage. The pointer
    /// is adjusted for frames already consumed from the front.
    const SourceRow *rowData() const { return rows.data() + rowPos; }

    /// Number of SourceWeight terms currently held by this pipe.
    size_t storageTerms() const;
};

} // namespace soundtouch

#endif // SOUNDTOUCH_TRACE_PIPE_H
