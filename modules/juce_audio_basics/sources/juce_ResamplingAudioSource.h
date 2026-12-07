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

#include <vector>

namespace juce
{

//==============================================================================
/**
    A type of AudioSource that takes an input source and changes its sample rate.

    @see AudioSource, LagrangeInterpolator, CatmullRomInterpolator

    @tags{Audio}
*/
class JUCE_API  ResamplingAudioSource  : public AudioSource
{
public:
    //==============================================================================
    /** Creates a ResamplingAudioSource for a given input source.

        @param inputSource              the input source to read from
        @param deleteInputWhenDeleted   if true, the input source will be deleted when
                                        this object is deleted
        @param numChannels              the number of channels to process
    */
    ResamplingAudioSource (AudioSource* inputSource,
                           bool deleteInputWhenDeleted,
                           int numChannels = 2);

    /** Destructor. */
    ~ResamplingAudioSource() override;

    /** Changes the resampling ratio.

        (This value can be changed at any time, even while the source is running).

        @param samplesInPerOutputSample     if set to 1.0, the input is passed through; higher
                                            values will speed it up; lower values will slow it
                                            down. The ratio must be greater than 0
    */
    void setResamplingRatio (double samplesInPerOutputSample);

    /** Returns the current resampling ratio.

        This is the value that was set by setResamplingRatio().
    */
    double getResamplingRatio() const noexcept                  { return ratio; }

    /** Clears any buffers and filters that the resampler is using. */
    void flushBuffers();

    /** Notifies the resampler that a range of its INPUT source frames was
        rewritten in place.

        The range uses the input source's frame coordinates (before resampling).
        Unlike flushBuffers(), this preserves the fractional interpolation phase
        (subSampleOffset / buffer position) and the low-pass filter history:
        only the small window of input samples that had already been pulled into
        this resampler is refreshed, re-running the input anti-alias filter from
        the state just before the changed span. Samples already delivered to the
        output are untouched.

        Ranges that do not overlap the already-pulled input window need no
        resampler-local work; the upstream BufferingAudioSource invalidation makes
        subsequent pulls read the new content. An empty range does nothing.
    */
    void notifySourceChanged (Range<int64> sourceFrames);

    /** Sets the absolute input-frame coordinate corresponding to the start of
        the next pulled stream. Used by AudioTransportSource after an explicit
        seek (which also calls flushBuffers()) so change notifications can map
        their source-frame range onto the internal buffer.
    */
    void resetPositionTracking (int64 sourceFrame);

    //==============================================================================
    void prepareToPlay (int samplesPerBlockExpected, double sampleRate) override;
    void releaseResources() override;
    void getNextAudioBlock (const AudioSourceChannelInfo&) override;

private:
    //==============================================================================
    OptionalScopedPointer<AudioSource> input;
    double ratio = 1.0, lastRatio = 1.0;
    AudioBuffer<float> buffer;
    int bufferPos = 0, sampsInBuffer = 0;
    double subSampleOffset = 0.0;
    double coefficients[6];
    SpinLock ratioLock;
    CriticalSection callbackLock;
    const int numChannels;
    HeapBlock<float*> destBuffers;
    HeapBlock<const float*> srcBuffers;

    void setFilterCoefficients (double c1, double c2, double c3, double c4, double c5, double c6);
    void createLowPass (double proportionalRate);

    struct FilterState
    {
        double x1, x2, y1, y2;
    };

    HeapBlock<FilterState> filterStates;
    void resetFilters();

    void applyFilter (float* samples, int num, FilterState& fs);

    // Per-channel rolling log of the input (pre-resample) biquad state after
    // each processed input frame, keyed by absolute source frame. It lets a
    // source-change refresh re-run the pre-filter over a tiny already-pulled
    // span from the exact state at the change boundary without flushing.
    static constexpr int filterHistorySize = 64;
    std::vector<FilterState> filterHistoryStates;
    std::vector<int64> filterHistoryFrames;
    std::vector<int> filterHistoryHead;

    void applyInputFilterChunk (float* samples, int num, FilterState& fs,
                                int channel, int64 startFrame);
    const FilterState* findFilterCheckpoint (int channel, int64 frame) const;

    // Absolute input-source frame held at the circular buffer's bufferPos slot
    // (the integer interpolation head), and one past the last pulled frame.
    int64 headSourceFrame = 0;
    int64 nextInputFrame = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ResamplingAudioSource)
};

} // namespace juce
