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

    /** Refreshes the resampler's small input window after the source's PCM was
        overwritten in place for the half-open source-frame range
        @c [sourceFrames.getStart(), sourceFrames.getEnd()).

        The range is in the input source's frame coordinates (the same frames the
        resampler interpolates from). Samples already held in the internal ring
        that overlap the range are re-read and, for down-sampling ratios where the
        low-pass is applied to the input, the input filter history is rebuilt over
        the affected segment. The fractional interpolation phase
        (subSampleOffset), the ring read position and the output-side filter state
        are all preserved: this is a cache refresh, not a seek, and it never calls
        flushBuffers(), prepareToPlay() or releaseResources().

        An empty range or one that does not overlap the currently buffered input
        window is a no-op (the next fill will simply read the new contents). This
        is normally driven by AudioTransportSource::notifySourceChanged().
    */
    void notifySourceChanged (Range<int64> sourceFrames);

    //==============================================================================
    void prepareToPlay (int samplesPerBlockExpected, double sampleRate) override;
    void releaseResources() override;
    void getNextAudioBlock (const AudioSourceChannelInfo&) override;

private:
    //==============================================================================
    OptionalScopedPointer<AudioSource> input;
    PositionableAudioSource* positionableInput = nullptr;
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

    // Absolute source frame corresponding to the sample currently at ring slot
    // bufferPos (the left endpoint of the next interpolation). It advances by
    // one for every source sample consumed by the interpolation loop, so source
    // frames can be mapped onto the circular ring without touching the phase.
    int64 anchorSourceFrame = 0;
    bool anchorFrameKnown = false;
    // Source frame where the current (post-flush) continuous stream starts; the
    // filter state was zeroed there, so it is the fallback replay origin.
    int64 sessionStartFrame = 0;

    void setFilterCoefficients (double c1, double c2, double c3, double c4, double c5, double c6);
    void createLowPass (double proportionalRate);

    struct FilterState
    {
        double x1, x2, y1, y2;
    };

    HeapBlock<FilterState> filterStates;
    void resetFilters();

    void applyFilter (float* samples, int num, FilterState& fs);

    // Snapshot of the input low-pass state immediately before a filter chunk is
    // processed, together with the absolute source frame of that chunk's first
    // sample. Used to rebuild filter history after an in-place edit without
    // resetting the filter or the interpolation phase.
    struct InputFilterCheckpoint
    {
        int64 startFrame = 0;
        std::vector<FilterState> state;
    };

    std::vector<InputFilterCheckpoint> inputFilterCheckpoints;

    void readRawSourceRange (int64 startFrame, int numSamples, AudioBuffer<float>& destination);
    void refreshBufferedRange (Range<int64> changed, double currentRatio);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ResamplingAudioSource)
};

} // namespace juce
