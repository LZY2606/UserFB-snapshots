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

    filterHistoryStates.assign ((size_t) numChannels * filterHistorySize, FilterState { 0, 0, 0, 0 });
    filterHistoryFrames.assign ((size_t) numChannels * filterHistorySize, (int64) -1);
    filterHistoryHead.assign ((size_t) numChannels, 0);

    headSourceFrame = 0;
    nextInputFrame = 0;

    flushBuffers();
}

void ResamplingAudioSource::flushBuffers()
{
    const ScopedLock sl (callbackLock);

    buffer.clear();
    bufferPos = 0;
    sampsInBuffer = 0;
    subSampleOffset = 0.0;
    resetFilters();

    headSourceFrame = 0;
    nextInputFrame = 0;

    if (! filterHistoryFrames.empty())
        std::fill (filterHistoryFrames.begin(), filterHistoryFrames.end(), (int64) -1);

    std::fill (filterHistoryHead.begin(), filterHistoryHead.end(), 0);
}

void ResamplingAudioSource::resetPositionTracking (int64 sourceFrame)
{
    const ScopedLock sl (callbackLock);

    headSourceFrame = sourceFrame;
    nextInputFrame = sourceFrame;

    if (! filterHistoryFrames.empty())
        std::fill (filterHistoryFrames.begin(), filterHistoryFrames.end(), (int64) -1);

    std::fill (filterHistoryHead.begin(), filterHistoryHead.end(), 0);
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

            for (int i = channelsToProcess; --i >= 0;)
                applyInputFilterChunk (buffer.getWritePointer (i, endOfBufferPos),
                                      numToDo, filterStates[i], i, nextInputFrame);
        }

        nextInputFrame += numToDo;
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
            ++headSourceFrame;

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

void ResamplingAudioSource::applyInputFilterChunk (float* samples, int num, FilterState& fs,
                                                   int channel, int64 startFrame)
{
    const int historySize = filterHistorySize;

    for (int i = 0; i < num; ++i)
    {
        const double in = (double) samples[i];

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

        samples[i] = (float) out;

        if (channel >= 0 && channel < numChannels && ! filterHistoryStates.empty())
        {
            const int base = channel * historySize;
            const int slot = filterHistoryHead[(size_t) channel];

            filterHistoryFrames[(size_t) (base + slot)] = startFrame + i;
            filterHistoryStates[(size_t) (base + slot)] = fs;

            filterHistoryHead[(size_t) channel] = (slot + 1) % historySize;
        }
    }
}

const ResamplingAudioSource::FilterState*
ResamplingAudioSource::findFilterCheckpoint (int channel, int64 frame) const
{
    if (channel < 0 || channel >= numChannels || filterHistoryFrames.empty())
        return nullptr;

    const int base = channel * filterHistorySize;

    for (int i = 0; i < filterHistorySize; ++i)
    {
        if (filterHistoryFrames[(size_t) (base + i)] == frame)
            return &filterHistoryStates[(size_t) (base + i)];
    }

    return nullptr;
}

void ResamplingAudioSource::notifySourceChanged (Range<int64> sourceFrames)
{
    const ScopedLock sl (callbackLock);

    if (sourceFrames.isEmpty() || buffer.getNumSamples() <= 0 || filterStates == nullptr)
        return;

    double localRatio;
    {
        const SpinLock::ScopedLockType ratioSl (ratioLock);
        localRatio = ratio;
    }

    const int64 headFrame = headSourceFrame;   // absolute frame at bufferPos
    const int64 pulledEnd = nextInputFrame;    // one past the last pulled frame
    const int64 changeStart = sourceFrames.getStart();
    const int64 changeEnd   = sourceFrames.getEnd();

    // Nothing already pulled into this resampler overlaps the edit: the normal
    // pull path (through the invalidated BufferingAudioSource) picks up the new
    // content. Phase and filter state stay exactly as they are.
    if (changeStart >= pulledEnd || changeEnd <= headFrame)
        return;

    // Under the AudioTransportSource contract the edit starts at least
    // ceil(q) + 2, i.e. strictly after the interpolation head; clamp for the
    // general case anyway.
    const int64 repairStart = jmax (changeStart, headFrame);

    // For down-sampling the input biquad runs ahead of the interpolation head
    // and its state/history cover the whole queued tail, so re-filter from the
    // boundary through the end of the pulled window. For up-sampling the buffer
    // holds raw samples and only the edited overlap needs replacing; the output
    // filter state belongs to already delivered frames and is untouched.
    const int64 rawEnd = (localRatio > 1.0001) ? pulledEnd
                                               : jmin (changeEnd, pulledEnd);
    const int repairLength = (int) (rawEnd - repairStart);

    if (repairLength <= 0)
        return;

    if (localRatio > 1.0001)
    {
        for (int channel = 0; channel < numChannels; ++channel)
        {
            if (const FilterState* stateBeforeChange = findFilterCheckpoint (channel,
                                                                             repairStart - 1))
            {
                filterStates[channel] = *stateBeforeChange;
            }
        }
    }

    // Fetch the fresh samples for the repair span at explicit source positions.
    AudioBuffer<float> fresh (numChannels, repairLength);
    bool readFresh = false;

    if (auto* buffering = dynamic_cast<BufferingAudioSource*> (input.get()))
    {
        buffering->readSourceRangeDirectly (repairStart, repairLength, fresh, 0);
        readFresh = true;
    }
    else if (auto* positionable = dynamic_cast<PositionableAudioSource*> (input.get()))
    {
        const int64 savedPosition = positionable->getNextReadPosition();

        positionable->setNextReadPosition (repairStart);
        AudioSourceChannelInfo freshInfo (&fresh, 0, repairLength);
        positionable->getNextAudioBlock (freshInfo);
        positionable->setNextReadPosition (savedPosition);

        readFresh = true;
    }

    if (! readFresh)
        return;

    // Place the fresh samples into the circular buffer slots that correspond to
    // the repaired absolute frames, applying the preserved-state input filter
    // for the down-sampling case exactly as the normal pull path would.
    const int ringSize = buffer.getNumSamples();
    const int headSlot = bufferPos;

    for (int channel = 0; channel < numChannels; ++channel)
    {
        int framesRemaining = repairLength;
        int sourceOffset = 0;
        int64 frame = repairStart;

        while (framesRemaining > 0)
        {
            const int ringIndex = (int) ((headSlot + (frame - headFrame)) % ringSize);
            const int chunk = jmin (framesRemaining, ringSize - ringIndex);

            buffer.copyFrom (channel, ringIndex, fresh, channel, sourceOffset, chunk);

            if (localRatio > 1.0001)
            {
                applyInputFilterChunk (buffer.getWritePointer (channel, ringIndex),
                                       chunk, filterStates[channel], channel, frame);
            }

            frame += chunk;
            sourceOffset += chunk;
            framesRemaining -= chunk;
        }
    }

    // Queue accounting, bufferPos and subSampleOffset are deliberately left
    // untouched: the notification is not a seek and the fractional phase is
    // preserved.
}

} // namespace juce
