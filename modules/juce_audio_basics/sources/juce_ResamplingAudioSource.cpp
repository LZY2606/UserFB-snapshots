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

ResamplingAudioSource::ResamplingAudioSource (AudioSource* const inputSource,
                                              const bool deleteInputWhenDeleted,
                                              const int channels)
    : input (inputSource, deleteInputWhenDeleted),
      positionableInput (dynamic_cast<PositionableAudioSource*> (inputSource)),
      numChannels (channels)
{
    jassert (input != nullptr);
    zeromem (coefficients, sizeof (coefficients));
}

ResamplingAudioSource::~ResamplingAudioSource() {}

void ResamplingAudioSource::setResamplingRatio (const double samplesInPerOutputSample)
{
    jassert (samplesInPerOutputSample > 0);

    const SpinLock::ScopedLockType sl (ratioLock);
    ratio = jmax (0.0, samplesInPerOutputSample);
}

void ResamplingAudioSource::prepareToPlay (int samplesPerBlockExpected, double sampleRate)
{
    const SpinLock::ScopedLockType sl (ratioLock);

    auto scaledBlockSize = roundToInt (samplesPerBlockExpected * ratio);
    input->prepareToPlay (scaledBlockSize, sampleRate * ratio);

    buffer.setSize (numChannels, scaledBlockSize + 32);

    filterStates.calloc (numChannels);
    srcBuffers.calloc (numChannels);
    destBuffers.calloc (numChannels);
    createLowPass (ratio);

    flushBuffers();
}

void ResamplingAudioSource::flushBuffers()
{
    const ScopedLock sl (callbackLock);

    buffer.clear();
    bufferPos = 0;
    sampsInBuffer = 0;
    subSampleOffset = 0.0;
    anchorSourceFrame = 0;
    sessionStartFrame = 0;
    anchorFrameKnown = false;
    inputFilterCheckpoints.clear();
    resetFilters();
}

void ResamplingAudioSource::releaseResources()
{
    input->releaseResources();
    buffer.setSize (numChannels, 0);
}

void ResamplingAudioSource::getNextAudioBlock (const AudioSourceChannelInfo& info)
{
    const ScopedLock sl (callbackLock);

    double localRatio;

    {
        const SpinLock::ScopedLockType ratioSl (ratioLock);
        localRatio = ratio;
    }

    if (! approximatelyEqual (lastRatio, localRatio))
    {
        createLowPass (localRatio);
        lastRatio = localRatio;
    }

    const int sampsNeeded = roundToInt (info.numSamples * localRatio) + 3;

    int bufferSize = buffer.getNumSamples();

    if (bufferSize < sampsNeeded + 8)
    {
        bufferPos %= bufferSize;
        bufferSize = sampsNeeded + 32;
        buffer.setSize (buffer.getNumChannels(), bufferSize, true, true);
    }

    bufferPos %= bufferSize;

    int endOfBufferPos = bufferPos + sampsInBuffer;
    const int channelsToProcess = jmin (numChannels, info.buffer->getNumChannels());

    // After a flush the ring is empty and the next fill starts at the input's
    // current (located) source frame. Capture it so ring slots can be mapped to
    // absolute source frames for source-change refresh.
    if (! anchorFrameKnown)
    {
        anchorSourceFrame = positionableInput != nullptr ? positionableInput->getNextReadPosition() : 0;
        sessionStartFrame = anchorSourceFrame;
        anchorFrameKnown = true;
    }

    // Checkpoints only describe the chunks filled by this callback; a change
    // notification always arrives between callbacks, so the latest set is enough
    // to rebuild the input filter over the pending window.
    inputFilterCheckpoints.clear();

    while (sampsNeeded > sampsInBuffer)
    {
        endOfBufferPos %= bufferSize;

        int numToDo = jmin (sampsNeeded - sampsInBuffer,
                            bufferSize - endOfBufferPos);

        AudioSourceChannelInfo readInfo (&buffer, endOfBufferPos, numToDo);
        input->getNextAudioBlock (readInfo);

        if (localRatio > 1.0001)
        {
            // for down-sampling, pre-apply the filter..

            // Snapshot the filter state at the boundary before this chunk and the
            // absolute source frame of its first sample. If an in-place source edit
            // later overlaps the pending window, this lets notifySourceChanged()
            // rebuild the filtered samples and filter history exactly without
            // resetting the phase or the filters.
            InputFilterCheckpoint checkpoint;
            checkpoint.startFrame = anchorSourceFrame + (int64) sampsInBuffer;
            checkpoint.state.resize ((size_t) channelsToProcess);

            for (int i = 0; i < channelsToProcess; ++i)
                checkpoint.state[(size_t) i] = filterStates[i];

            inputFilterCheckpoints.push_back (std::move (checkpoint));

            for (int i = channelsToProcess; --i >= 0;)
                applyFilter (buffer.getWritePointer (i, endOfBufferPos), numToDo, filterStates[i]);
        }

        sampsInBuffer += numToDo;
        endOfBufferPos += numToDo;
    }

    for (int channel = 0; channel < channelsToProcess; ++channel)
    {
        destBuffers[channel] = info.buffer->getWritePointer (channel, info.startSample);
        srcBuffers[channel] = buffer.getReadPointer (channel);
    }

    int nextPos = (bufferPos + 1) % bufferSize;

    for (int m = info.numSamples; --m >= 0;)
    {
        jassert (sampsInBuffer > 0 && nextPos != endOfBufferPos);

        const float alpha = (float) subSampleOffset;

        for (int channel = 0; channel < channelsToProcess; ++channel)
            *destBuffers[channel]++ = srcBuffers[channel][bufferPos]
                                        + alpha * (srcBuffers[channel][nextPos] - srcBuffers[channel][bufferPos]);

        subSampleOffset += localRatio;

        while (subSampleOffset >= 1.0)
        {
            if (++bufferPos >= bufferSize)
                bufferPos = 0;

            --sampsInBuffer;
            ++anchorSourceFrame;

            nextPos = (bufferPos + 1) % bufferSize;
            subSampleOffset -= 1.0;
        }
    }

    if (localRatio < 0.9999)
    {
        // for up-sampling, apply the filter after transposing..
        for (int i = channelsToProcess; --i >= 0;)
            applyFilter (info.buffer->getWritePointer (i, info.startSample), info.numSamples, filterStates[i]);
    }
    else if (localRatio <= 1.0001 && info.numSamples > 0)
    {
        // if the filter's not currently being applied, keep it stoked with the last couple of samples to avoid discontinuities
        for (int i = channelsToProcess; --i >= 0;)
        {
            const float* const endOfBuffer = info.buffer->getReadPointer (i, info.startSample + info.numSamples - 1);
            FilterState& fs = filterStates[i];

            if (info.numSamples > 1)
            {
                fs.y2 = fs.x2 = *(endOfBuffer - 1);
            }
            else
            {
                fs.y2 = fs.y1;
                fs.x2 = fs.x1;
            }

            fs.y1 = fs.x1 = *endOfBuffer;
        }
    }

    jassert (sampsInBuffer >= 0);
}

void ResamplingAudioSource::createLowPass (const double frequencyRatio)
{
    const double proportionalRate = (frequencyRatio > 1.0) ? 0.5 / frequencyRatio
                                                           : 0.5 * frequencyRatio;

    const double n = 1.0 / std::tan (MathConstants<double>::pi * jmax (0.001, proportionalRate));
    const double nSquared = n * n;
    const double c1 = 1.0 / (1.0 + MathConstants<double>::sqrt2 * n + nSquared);

    setFilterCoefficients (c1,
                           c1 * 2.0f,
                           c1,
                           1.0,
                           c1 * 2.0 * (1.0 - nSquared),
                           c1 * (1.0 - MathConstants<double>::sqrt2 * n + nSquared));
}

void ResamplingAudioSource::setFilterCoefficients (double c1, double c2, double c3, double c4, double c5, double c6)
{
    const double a = 1.0 / c4;

    c1 *= a;
    c2 *= a;
    c3 *= a;
    c5 *= a;
    c6 *= a;

    coefficients[0] = c1;
    coefficients[1] = c2;
    coefficients[2] = c3;
    coefficients[3] = c4;
    coefficients[4] = c5;
    coefficients[5] = c6;
}

void ResamplingAudioSource::resetFilters()
{
    if (filterStates != nullptr)
        filterStates.clear ((size_t) numChannels);
}

void ResamplingAudioSource::applyFilter (float* samples, int num, FilterState& fs)
{
    while (--num >= 0)
    {
        const double in = *samples;

        double out = coefficients[0] * in
                     + coefficients[1] * fs.x1
                     + coefficients[2] * fs.x2
                     - coefficients[4] * fs.y1
                     - coefficients[5] * fs.y2;

       #if JUCE_INTEL
        if (! (out < -1.0e-8 || out > 1.0e-8))
            out = 0;
       #endif

        fs.x2 = fs.x1;
        fs.x1 = in;
        fs.y2 = fs.y1;
        fs.y1 = out;

        *samples++ = (float) out;
    }
}

void ResamplingAudioSource::readRawSourceRange (int64 startFrame, int numSamples,
                                               AudioBuffer<float>& destination)
{
    if (numSamples <= 0 || destination.getNumSamples() < numSamples)
        return;

    // Prefer a non-consuming absolute read through the BufferingAudioSource so
    // that its playback position / ring accounting are not disturbed by this
    // repair read. For a direct PositionableAudioSource input, save and restore
    // its read position because the normal fill path reads contiguously.
    if (auto* buffering = dynamic_cast<BufferingAudioSource*> (input.get()))
    {
        buffering->readSourceRangeForRefresh (startFrame, numSamples, destination, 0);
        return;
    }

    if (positionableInput != nullptr)
    {
        const auto savedPosition = positionableInput->getNextReadPosition();

        positionableInput->setNextReadPosition (startFrame);

        AudioSourceChannelInfo info (&destination, 0, numSamples);
        positionableInput->getNextAudioBlock (info);

        positionableInput->setNextReadPosition (savedPosition);
        return;
    }

    destination.clear();
}

void ResamplingAudioSource::refreshBufferedRange (Range<int64> changed, double currentRatio)
{
    const int bufferSize = buffer.getNumSamples();
    const int channelsToProcess = jmin (numChannels, buffer.getNumChannels());

    if (bufferSize <= 0 || channelsToProcess <= 0)
        return;

    const int64 anchor = anchorSourceFrame;
    const int64 ringEnd = anchor + (int64) sampsInBuffer; // exclusive

    // The notification range was already intersected with [anchor, ringEnd), so
    // changed covers only ring-valid frames. Repair from the first dirty frame
    // through the ring tail: for the pre-filter path the IIR state at the tail
    // depends causally on every edited frame, so the affected filtered segment
    // and the filter state must be rebuilt together.
    const int64 firstDirty = jmax (changed.getStart(), anchor);
    const int64 repairEnd = ringEnd;

    if (firstDirty >= repairEnd)
        return;

    if (currentRatio <= 1.0001)
    {
        // Up-sampling / passthrough: the ring stores raw source samples (the low
        // pass, if any, runs on the output after interpolation and its state is
        // unaffected by the not-yet-interpolated input edit). Replace the dirty
        // ring slots with fresh raw samples and leave subSampleOffset, bufferPos
        // and the output filter states untouched.
        const int length = (int) (repairEnd - firstDirty);
        AudioBuffer<float> raw (channelsToProcess, length);

        readRawSourceRange (firstDirty, length, raw);

        for (int channel = 0; channel < channelsToProcess; ++channel)
        {
            for (int k = 0; k < length; ++k)
            {
                const int slot = (bufferPos + (int) (firstDirty + (int64) k - anchor)) % bufferSize;
                buffer.setSample (channel, slot, raw.getSample (channel, k));
            }
        }

        return;
    }

    // Down-sampling (ratio > 1): the ring holds pre-filtered samples and
    // filterStates sits at the ring tail. Replay the filter over a contiguous
    // raw segment starting from a saved boundary state so the rebuilt ring
    // values and the final filter state are identical to a stream that had the
    // new contents from the locate point on.
    int64 replayStart = firstDirty;
    std::vector<FilterState> replayState ((size_t) channelsToProcess);
    bool haveReplayState = false;

    if (! inputFilterCheckpoints.empty())
    {
        const auto& checkpoint = inputFilterCheckpoints.front();

        if (checkpoint.state.size() == (size_t) channelsToProcess
            && checkpoint.startFrame <= firstDirty)
        {
            replayStart = checkpoint.startFrame;

            for (int channel = 0; channel < channelsToProcess; ++channel)
                replayState[(size_t) channel] = checkpoint.state[(size_t) channel];

            haveReplayState = true;
        }
    }

    if (! haveReplayState)
    {
        // Defensive fallback: replay from the start of the current post-flush
        // stream, where resetFilters() zeroed the state.
        replayStart = sessionStartFrame;

        for (int channel = 0; channel < channelsToProcess; ++channel)
            replayState[(size_t) channel] = FilterState {};
    }

    const int replayLength = (int) (repairEnd - replayStart);

    if (replayLength <= 0)
        return;

    AudioBuffer<float> raw (channelsToProcess, replayLength);
    readRawSourceRange (replayStart, replayLength, raw);

    for (int channel = 0; channel < channelsToProcess; ++channel)
    {
        FilterState state = replayState[(size_t) channel];

        for (int k = 0; k < replayLength; ++k)
        {
            const int64 frame = replayStart + (int64) k;
            const double in = (double) raw.getSample (channel, k);

            double out = coefficients[0] * in
                         + coefficients[1] * state.x1
                         + coefficients[2] * state.x2
                         - coefficients[4] * state.y1
                         - coefficients[5] * state.y2;

           #if JUCE_INTEL
            if (! (out < -1.0e-8 || out > 1.0e-8))
                out = 0;
           #endif

            state.x2 = state.x1;
            state.x1 = in;
            state.y2 = state.y1;
            state.y1 = out;

            if (frame >= firstDirty)
            {
                const int slot = (bufferPos + (int) (frame - anchor)) % bufferSize;
                buffer.setSample (channel, slot, (float) out);
            }
        }

        filterStates[channel] = state;
    }
}

void ResamplingAudioSource::notifySourceChanged (Range<int64> sourceFrames)
{
    if (sourceFrames.isEmpty() || input == nullptr)
        return;

    const ScopedLock sl (callbackLock);

    double currentRatio;

    {
        const SpinLock::ScopedLockType ratioSl (ratioLock);
        currentRatio = ratio;
    }

    // Before the first fill after a flush there is no pending input window and
    // no phase history to protect; the next callback reads the edited source.
    if (! anchorFrameKnown || sampsInBuffer <= 0 || buffer.getNumSamples() <= 0)
        return;

    const int64 anchor = anchorSourceFrame;
    const int64 ringEnd = anchor + (int64) sampsInBuffer;

    // Explicitly intersect the notification with the valid ring window.
    // Range::getIntersectionWith() can return an inverted range when disjoint.
    const int64 overlapStart = jmax<int64> (sourceFrames.getStart(), anchor);
    const int64 overlapEnd = jmin<int64> (sourceFrames.getEnd(), ringEnd);

    if (overlapEnd <= overlapStart)
    {
        // The edit does not touch samples currently held by the resampler. The
        // buffering layer has already been refreshed by the transport, so the
        // next fill pulls the new contents with the phase and filters untouched.
        return;
    }

    refreshBufferedRange (Range<int64> (overlapStart, overlapEnd), currentRatio);
}

} // namespace juce
