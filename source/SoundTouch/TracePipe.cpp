////////////////////////////////////////////////////////////////////////////////
///
/// TracePipe implementation plus the small SourceRow algebra used by the
/// tracing stage implementations.
///
////////////////////////////////////////////////////////////////////////////////

#include <algorithm>
#include <utility>

#include "TracePipe.h"

using namespace soundtouch;

namespace soundtouch
{

/// Insert one (frame, weight) contribution into a row, keeping frames in
/// strictly ascending order. Contributions of the same frame are merged.
/// Exact zeroes - including terms that cancel exactly after merging - are
/// dropped; nonzero terms (negative ones included) are always kept.
void rowAddTerm(SourceRow &row, uint64_t frame, double weight)
{
    if (weight == 0.0) return;

    // Binary search for the insertion position / an existing entry.
    size_t lo = 0, hi = row.size();
    while (lo < hi)
    {
        size_t mid = (lo + hi) / 2;
        if (row[mid].frame < frame) lo = mid + 1;
        else hi = mid;
    }

    if (lo < row.size() && row[lo].frame == frame)
    {
        row[lo].weight += weight;
        if (row[lo].weight == 0.0)
        {
            row.erase(row.begin() + (long)lo);
        }
        return;
    }

    row.insert(row.begin() + (long)lo, SourceWeight{frame, weight});
}

/// Add every term of 'src' multiplied by 'scale' to 'dst', merging entries
/// that refer to the same frame.
void rowMergeScaled(SourceRow &dst, const SourceRow &src, double scale)
{
    if (scale == 0.0) return;
    for (const SourceWeight &term : src)
    {
        rowAddTerm(dst, term.frame, term.weight * scale);
    }
}

} // namespace soundtouch


TracePipe::TracePipe(int numChannels) :
    sampleBuffer(numChannels)
{
}


void TracePipe::setChannels(int numChannels)
{
    sampleBuffer.setChannels(numChannels);
    rows.clear();
    rowPos = 0;
}


int TracePipe::getChannels() const
{
    return const_cast<FIFOSampleBuffer &>(sampleBuffer).getChannels();
}


SAMPLETYPE *TracePipe::ptrEnd(uint slackCapacity)
{
    return sampleBuffer.ptrEnd(slackCapacity);
}


void TracePipe::putTraced(const SAMPLETYPE *samples, uint numSamples,
                          const SourceRow *frameRows)
{
    if (numSamples == 0) return;
    sampleBuffer.putSamples(samples, numSamples);
    rows.insert(rows.end(), frameRows, frameRows + numSamples);
}


void TracePipe::commit(uint numSamples, const SourceRow *frameRows)
{
    if (numSamples == 0) return;
    sampleBuffer.putSamples(numSamples);
    rows.insert(rows.end(), frameRows, frameRows + numSamples);
}


void TracePipe::commitRows(uint numSamples, const SourceRow *frameRows)
{
    if (numSamples == 0) return;
    rows.insert(rows.end(), frameRows, frameRows + numSamples);
}


void TracePipe::copyFrom(TracePipe &src, uint srcIndex, uint numSamples)
{
    if (numSamples == 0) return;
    const uint ch = (uint)src.getChannels();
    sampleBuffer.putSamples(src.sampleBuffer.ptrBegin() + ch * srcIndex,
                            numSamples);
    rows.insert(rows.end(),
                src.rows.begin() + (long)(src.rowPos + srcIndex),
                src.rows.begin() + (long)(src.rowPos + srcIndex + numSamples));
}


uint TracePipe::receiveSamples(SAMPLETYPE *output, uint maxSamples,
                               std::vector<SourceRow> *outRows)
{
    // FIFOSampleBuffer::receiveSamples(output, max) already removes the
    // returned frames from the PCM side, so row bookkeeping must not call
    // back into the PCM buffer. Handle the row queue directly here.
    uint num = sampleBuffer.receiveSamples(output, maxSamples);
    if (outRows)
    {
        outRows->resize(num);
        for (uint i = 0; i < num; ++i)
        {
            (*outRows)[i] = std::move(rows[rowPos + i]);
        }
    }
    rowPos += num;
    if (rowPos == rows.size())
    {
        rows.clear();
        rowPos = 0;
    }
    else if (rowPos >= 256 && rowPos * 2 >= rows.size())
    {
        rows.erase(rows.begin(), rows.begin() + (long)rowPos);
        rowPos = 0;
    }
    return num;
}


uint TracePipe::receiveSamples(uint maxSamples)
{
    uint num = sampleBuffer.receiveSamples(maxSamples);
    rowPos += num;
    if (rowPos == rows.size())
    {
        rows.clear();
        rowPos = 0;
    }
    else if (rowPos >= 256 && rowPos * 2 >= rows.size())
    {
        rows.erase(rows.begin(), rows.begin() + (long)rowPos);
        rowPos = 0;
    }
    return num;
}


void TracePipe::consumeRowsOnly(uint numSamples)
{
    if (numSamples == 0) return;
    rowPos += numSamples;
    if (rowPos == rows.size())
    {
        rows.clear();
        rowPos = 0;
    }
    else if (rowPos >= 256 && rowPos * 2 >= rows.size())
    {
        rows.erase(rows.begin(), rows.begin() + (long)rowPos);
        rowPos = 0;
    }
}


void TracePipe::clear()
{
    sampleBuffer.clear();
    rows.clear();
    rowPos = 0;
}


uint TracePipe::adjustAmountOfSamples(uint numSamples)
{
    uint result = sampleBuffer.adjustAmountOfSamples(numSamples);
    uint live = (uint)(rows.size() - rowPos);
    if (result < live)
    {
        rows.resize(rowPos + result);
    }
    return result;
}


size_t TracePipe::storageTerms() const
{
    size_t total = 0;
    for (size_t i = rowPos; i < rows.size(); ++i)
    {
        total += rows[i].size();
    }
    return total;
}
