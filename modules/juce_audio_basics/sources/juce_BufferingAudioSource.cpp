/*
  ==============================================================================

   This file is part of the JUCE library.
   Copyright (c) 2022 - Raw Material Software Limited

   JUCE is an open source library subject to commercial or open-source
   licensing.

   The code included in this file is provided under the terms of the ISC license
   http://www.isc.org/downloads/software-support-policy/isc-license. Permission
   To use, copy, modify, and/or distribute this software for any purpose with or
   without fee is hereby granted provided that the above copyright notice and
   this permission notice appear in all copies.

   JUCE IS PROVIDED "AS IS" WITHOUT ANY WARRANTY, AND ALL WARRANTIES, WHETHER
   EXPRESSED OR IMPLIED, INCLUDING MERCHANTABILITY AND FITNESS FOR PURPOSE, ARE
   DISCLAIMED.

  ==============================================================================
*/

namespace juce
{

BufferingAudioSource::BufferingAudioSource (PositionableAudioSource* s,
                                            TimeSliceThread& thread,
                                            bool deleteSourceWhenDeleted,
                                            int bufferSizeSamples,
                                            int numChannels,
                                            bool prefillBufferOnPrepareToPlay)
    : source (s, deleteSourceWhenDeleted),
      backgroundThread (thread),
      numberOfSamplesToBuffer (jmax (1024, bufferSizeSamples)),
      numberOfChannels (numChannels),
      prefillBuffer (prefillBufferOnPrepareToPlay)
{
    jassert (source != nullptr);

    jassert (numberOfSamplesToBuffer > 1024); // not much point using this class if you're
                                              //  not using a larger buffer..
}

BufferingAudioSource::~BufferingAudioSource()
{
    releaseResources();
}

//==============================================================================
void BufferingAudioSource::prepareToPlay (int samplesPerBlockExpected, double newSampleRate)
{
    auto bufferSizeNeeded = jmax (samplesPerBlockExpected * 2, numberOfSamplesToBuffer);

    if (! approximatelyEqual (newSampleRate, sampleRate)
         || bufferSizeNeeded != buffer.getNumSamples()
         || ! isPrepared)
    {
        backgroundThread.removeTimeSliceClient (this);

        isPrepared = true;
        sampleRate = newSampleRate;

        source->prepareToPlay (samplesPerBlockExpected, newSampleRate);

        buffer.setSize (numberOfChannels, bufferSizeNeeded);
        buffer.clear();

        const ScopedLock sl (bufferRangeLock);

        bufferValidStart = 0;
        bufferValidEnd = 0;

        backgroundThread.addTimeSliceClient (this);

        do
        {
            const ScopedUnlock ul (bufferRangeLock);

            backgroundThread.moveToFrontOfQueue (this);
            Thread::sleep (5);
        }
        while (prefillBuffer
         && (bufferValidEnd - bufferValidStart < jmin (((int) newSampleRate) / 4, buffer.getNumSamples() / 2)));
    }
}

void BufferingAudioSource::releaseResources()
{
    isPrepared = false;
    backgroundThread.removeTimeSliceClient (this);

    buffer.setSize (numberOfChannels, 0);

    // MSVC2017 seems to need this if statement to not generate a warning during linking.
    // As source is set in the constructor, there is no way that source could
    // ever equal this, but it seems to make MSVC2017 happy.
    if (source != this)
        source->releaseResources();
}

void BufferingAudioSource::getNextAudioBlock (const AudioSourceChannelInfo& info)
{
    const auto numSamples = info.numSamples;
    const auto pos = nextPlayPos.load();

    // Work out the contiguous source-frame segments of this request that the
    // ring currently holds AND that have not been invalidated by an in-place
    // source edit. Computed under bufferRangeLock so the decision is atomic
    // with respect to notifySourceChanged() and chunk publication.
    struct ValidSegment { int64 startFrame; int length; };
    std::vector<ValidSegment> segments;
    bool totalCacheMiss = false;

    {
        const ScopedLock sl (bufferRangeLock);

        const int64 rawStart = jmax (bufferValidStart, pos);
        const int64 rawEnd   = jmin (bufferValidEnd, pos + numSamples);

        if (rawEnd <= rawStart)
        {
            totalCacheMiss = true;
        }
        else
        {
            std::vector<Range<int64>> pieces;
            pieces.emplace_back (rawStart, rawEnd);

            for (const auto& dirty : dirtyRanges)
            {
                std::vector<Range<int64>> remaining;
                remaining.reserve (pieces.size() * 2);

                for (const auto& piece : pieces)
                {
                    const auto overlap = piece.getIntersectionWith (dirty);

                    if (overlap.isEmpty())
                    {
                        remaining.push_back (piece);
                    }
                    else
                    {
                        if (piece.getStart() < overlap.getStart())
                            remaining.emplace_back (piece.getStart(), overlap.getStart());

                        if (overlap.getEnd() < piece.getEnd())
                            remaining.emplace_back (overlap.getEnd(), piece.getEnd());
                    }
                }

                pieces.swap (remaining);
            }

            for (const auto& piece : pieces)
                segments.push_back ({ piece.getStart(), (int) (piece.getEnd() - piece.getStart()) });
        }
    }

    if (totalCacheMiss)
    {
        // Total cache miss: keep the original behaviour of filling silence and
        // leaving the play position where it was so the background reader can
        // catch up from the same position.
        info.clearActiveBufferRegion();
        return;
    }

    // Dirty holes and partial misses stay silent, matching the class's existing
    // cache-miss handling; the background reader repopulates them.
    info.buffer->clear (info.startSample, numSamples);

    const ScopedLock sl (callbackLock);

    const int channelsToCopy = jmin (numberOfChannels, info.buffer->getNumChannels());
    const int ringSize = buffer.getNumSamples();

    for (const auto& segment : segments)
    {
        const int destinationOffset = info.startSample + (int) (segment.startFrame - pos);
        int framesLeft = segment.length;
        int64 frame = segment.startFrame;
        int copiedInSegment = 0;

        while (framesLeft > 0 && ringSize > 0)
        {
            const int ringIndex = (int) (frame % ringSize);
            const int chunk = jmin (framesLeft, ringSize - ringIndex);

            for (int chan = 0; chan < channelsToCopy; ++chan)
            {
                info.buffer->copyFrom (chan,
                                       destinationOffset + copiedInSegment,
                                       buffer, chan, ringIndex, chunk);
            }

            frame += chunk;
            copiedInSegment += chunk;
            framesLeft -= chunk;
        }
    }

    nextPlayPos += numSamples;
}

bool BufferingAudioSource::waitForNextAudioBlockReady (const AudioSourceChannelInfo& info, uint32 timeout)
{
    if (source == nullptr || source->getTotalLength() <= 0)
        return false;

    if ((nextPlayPos + info.numSamples < 0)
        || (! isLooping() && nextPlayPos > getTotalLength()))
        return true;

    const auto startTime = Time::getMillisecondCounter();
    auto now = startTime;

    auto elapsed = (now >= startTime ? now - startTime
                                     : (std::numeric_limits<uint32>::max() - startTime) + now);

    while (elapsed <= timeout)
    {
        const auto bufferRange = getValidBufferRange (info.numSamples);

        const auto validStart = bufferRange.getStart();
        const auto validEnd = bufferRange.getEnd();

        if (validStart <= 0
            && validStart < validEnd
            && validEnd >= info.numSamples)
        {
            return true;
        }

        if (elapsed < timeout
            && ! bufferReadyEvent.wait (static_cast<int> (timeout - elapsed)))
        {
            return false;
        }

        now = Time::getMillisecondCounter();
        elapsed = (now >= startTime ? now - startTime
                                    : (std::numeric_limits<uint32>::max() - startTime) + now);
    }

    return false;
}

int64 BufferingAudioSource::getNextReadPosition() const
{
    jassert (source->getTotalLength() > 0);
    const auto pos = nextPlayPos.load();

    return (source->isLooping() && nextPlayPos > 0)
                    ? pos % source->getTotalLength()
                    : pos;
}

void BufferingAudioSource::setNextReadPosition (int64 newPosition)
{
    const ScopedLock sl (bufferRangeLock);

    nextPlayPos = newPosition;
    backgroundThread.moveToFrontOfQueue (this);
}

Range<int> BufferingAudioSource::getValidBufferRange (int numSamples) const
{
    const ScopedLock sl (bufferRangeLock);

    const auto pos = nextPlayPos.load();

    return { (int) (jlimit (bufferValidStart, bufferValidEnd, pos) - pos),
             (int) (jlimit (bufferValidStart, bufferValidEnd, pos + numSamples) - pos) };
}

bool BufferingAudioSource::readNextBufferChunk()
{
    int64 newBVS, newBVE, sectionToReadStart, sectionToReadEnd;
    bool isDirtyRepair = false;
    uint64 plannedEpoch = 0;

    {
        const ScopedLock sl (bufferRangeLock);

        if (wasSourceLooping != isLooping())
        {
            wasSourceLooping = isLooping();
            bufferValidStart = 0;
            bufferValidEnd = 0;
        }

        // A notified edit always takes priority: re-read the first stale span
        // (at most one maxChunkSize per slice) straight from the source.
        if (! dirtyRanges.empty())
        {
            const auto& dirty = dirtyRanges[0];

            sectionToReadStart = dirty.getStart();
            sectionToReadEnd   = jmin (dirty.getEnd(), sectionToReadStart + 2048);

            isDirtyRepair = true;
            plannedEpoch = changeEpoch;
        }
        else
        {
            newBVS = jmax ((int64) 0, nextPlayPos.load());
            newBVE = newBVS + buffer.getNumSamples() - 4;
            sectionToReadStart = 0;
            sectionToReadEnd = 0;

            constexpr int maxChunkSize = 2048;

            if (newBVS < bufferValidStart || newBVS >= bufferValidEnd)
            {
                newBVE = jmin (newBVE, newBVS + maxChunkSize);

                sectionToReadStart = newBVS;
                sectionToReadEnd = newBVE;

                bufferValidStart = 0;
                bufferValidEnd = 0;
            }
            else if (std::abs ((int) (newBVS - bufferValidStart)) > 512
                      || std::abs ((int) (newBVE - bufferValidEnd)) > 512)
            {
                newBVE = jmin (newBVE, bufferValidEnd + maxChunkSize);

                sectionToReadStart = bufferValidEnd;
                sectionToReadEnd = newBVE;

                bufferValidStart = newBVS;
                bufferValidEnd = jmin (bufferValidEnd, newBVE);
            }
        }
    }

    if (sectionToReadStart == sectionToReadEnd)
        return false;

    jassert (buffer.getNumSamples() > 0);

    const auto bufferIndexStart = (int) (sectionToReadStart % buffer.getNumSamples());
    const auto bufferIndexEnd   = (int) (sectionToReadEnd   % buffer.getNumSamples());

    if (bufferIndexStart < bufferIndexEnd)
    {
        readBufferSection (sectionToReadStart,
                           (int) (sectionToReadEnd - sectionToReadStart),
                           bufferIndexStart);
    }
    else
    {
        const auto initialSize = buffer.getNumSamples() - bufferIndexStart;

        readBufferSection (sectionToReadStart,
                           initialSize,
                           bufferIndexStart);

        readBufferSection (sectionToReadStart + initialSize,
                           (int) (sectionToReadEnd - sectionToReadStart) - initialSize,
                           0);
    }

    {
        const ScopedLock sl2 (bufferRangeLock);

        if (isDirtyRepair)
        {
            // If another notification arrived while this chunk was being read,
            // the snapshot it fetched may predate that edit: keep the dirty
            // markers so the next slice re-reads the span. The chunk's ring
            // contents are filtered out by getNextAudioBlock() regardless.
            if (changeEpoch == plannedEpoch)
            {
                subtractDirtyRange (Range<int64> (sectionToReadStart, sectionToReadEnd));

                if (dirtyRanges.empty())
                    refreshCompleteEvent.signal();
            }
        }
        else
        {
            bufferValidStart = newBVS;
            bufferValidEnd = newBVE;
        }
    }

    bufferReadyEvent.signal();
    return true;
}

void BufferingAudioSource::addDirtyRange (Range<int64> rangeToAdd)
{
    // Caller holds bufferRangeLock. Merge into the sorted, coalesced set.
    std::vector<Range<int64>> merged;
    merged.reserve (dirtyRanges.size() + 1);

    Range<int64> current = rangeToAdd;
    bool added = false;

    for (const auto& existing : dirtyRanges)
    {
        if (existing.getEnd() < current.getStart())
        {
            merged.push_back (existing);
        }
        else if (existing.getStart() <= current.getEnd())
        {
            current = Range<int64> (jmin (current.getStart(), existing.getStart()),
                                    jmax (current.getEnd(),   existing.getEnd()));
        }
        else
        {
            if (! added)
            {
                merged.push_back (current);
                added = true;
            }

            merged.push_back (existing);
        }
    }

    if (! added)
        merged.push_back (current);

    dirtyRanges.swap (merged);
}

void BufferingAudioSource::subtractDirtyRange (Range<int64> rangeToRemove)
{
    // Caller holds bufferRangeLock.
    std::vector<Range<int64>> result;
    result.reserve (dirtyRanges.size() * 2);

    for (const auto& dirty : dirtyRanges)
    {
        const auto overlap = dirty.getIntersectionWith (rangeToRemove);

        if (overlap.isEmpty())
        {
            result.push_back (dirty);
        }
        else
        {
            if (dirty.getStart() < overlap.getStart())
                result.emplace_back (dirty.getStart(), overlap.getStart());

            if (overlap.getEnd() < dirty.getEnd())
                result.emplace_back (overlap.getEnd(), dirty.getEnd());
        }
    }

    dirtyRanges.swap (result);
}

void BufferingAudioSource::notifySourceChanged (Range<int64> sourceFrames)
{
    if (sourceFrames.isEmpty() || source == nullptr)
        return;

    const auto totalLength = source->getTotalLength();

    if (totalLength <= 0)
        return;

    sourceFrames = sourceFrames.getIntersectionWith (Range<int64> (0, totalLength));

    if (sourceFrames.isEmpty())
        return;

    {
        const ScopedLock sl (bufferRangeLock);

        ++changeEpoch;
        addDirtyRange (sourceFrames);
    }

    // Prompt the background reader to service the invalidated span immediately.
    backgroundThread.moveToFrontOfQueue (this);
}

void BufferingAudioSource::readSourceRangeDirectly (int64 startFrame, int numFrames,
                                                    AudioBuffer<float>& destination,
                                                    int destinationStartSample)
{
    if (numFrames <= 0 || source == nullptr)
        return;

    const ScopedLock sl (callbackLock);

    if (source->getNextReadPosition() != startFrame)
        source->setNextReadPosition (startFrame);

    AudioSourceChannelInfo info (&destination, destinationStartSample, numFrames);
    source->getNextAudioBlock (info);
}

bool BufferingAudioSource::waitForSourceChangedRefresh (int timeoutMs)
{
    const auto deadline = Time::getMillisecondCounter() + (uint32) jmax (0, timeoutMs);

    for (;;)
    {
        {
            const ScopedLock sl (bufferRangeLock);

            if (dirtyRanges.empty())
                return true;
        }

        const auto now = Time::getMillisecondCounter();

        if ((int32) (deadline - now) <= 0)
            return false;

        refreshCompleteEvent.wait (jmin<double> (100.0, (double) (deadline - now)));
    }
}

bool BufferingAudioSource::hasPendingSourceChanges() const
{
    const ScopedLock sl (bufferRangeLock);
    return ! dirtyRanges.empty();
}

void BufferingAudioSource::readBufferSection (int64 start, int length, int bufferOffset)
{
    if (source->getNextReadPosition() != start)
        source->setNextReadPosition (start);

    AudioSourceChannelInfo info (&buffer, bufferOffset, length);

    const ScopedLock sl (callbackLock);
    source->getNextAudioBlock (info);
}

int BufferingAudioSource::useTimeSlice()
{
    return readNextBufferChunk() ? 1 : 100;
}

} // namespace juce
