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
    An AudioSource which takes another source as input, and buffers it using a thread.

    Create this as a wrapper around another thread, and it will read-ahead with
    a background thread to smooth out playback. You can either create one of these
    directly, or use it indirectly using an AudioTransportSource.

    @see PositionableAudioSource, AudioTransportSource

    @tags{Audio}
*/
class JUCE_API  BufferingAudioSource  : public PositionableAudioSource,
                                        private TimeSliceClient
{
public:
    //==============================================================================
    /** Creates a BufferingAudioSource.

        @param source                       the input source to read from
        @param backgroundThread             a background thread that will be used for the
                                            background read-ahead. This object must not be deleted
                                            until after any BufferingAudioSources that are using it
                                            have been deleted!
        @param deleteSourceWhenDeleted      if true, then the input source object will
                                            be deleted when this object is deleted
        @param numberOfSamplesToBuffer      the size of buffer to use for reading ahead
        @param numberOfChannels             the number of channels that will be played
        @param prefillBufferOnPrepareToPlay if true, then calling prepareToPlay on this object will
                                            block until the buffer has been filled
    */
    BufferingAudioSource (PositionableAudioSource* source,
                          TimeSliceThread& backgroundThread,
                          bool deleteSourceWhenDeleted,
                          int numberOfSamplesToBuffer,
                          int numberOfChannels = 2,
                          bool prefillBufferOnPrepareToPlay = true);

    /** Destructor.

        The input source may be deleted depending on whether the deleteSourceWhenDeleted
        flag was set in the constructor.
    */
    ~BufferingAudioSource() override;

    //==============================================================================
    /** Implementation of the AudioSource method. */
    void prepareToPlay (int samplesPerBlockExpected, double sampleRate) override;

    /** Implementation of the AudioSource method. */
    void releaseResources() override;

    /** Implementation of the AudioSource method. */
    void getNextAudioBlock (const AudioSourceChannelInfo&) override;

    //==============================================================================
    /** Implements the PositionableAudioSource method. */
    void setNextReadPosition (int64 newPosition) override;

    /** Implements the PositionableAudioSource method. */
    int64 getNextReadPosition() const override;

    /** Implements the PositionableAudioSource method. */
    int64 getTotalLength() const override       { return source->getTotalLength(); }

    /** Implements the PositionableAudioSource method. */
    bool isLooping() const override             { return source->isLooping(); }

    /** A useful function to block until the next the buffer info can be filled.

        This is useful for offline rendering.
    */
    bool waitForNextAudioBlockReady (const AudioSourceChannelInfo& info, uint32 timeout);

    //==============================================================================
    /** Tells the buffer that a range of the wrapped source's sample data has been
        rewritten in place.

        The range is expressed in the wrapped source's own sample frames (the same
        coordinate space as setNextReadPosition()/getNextReadPosition()), and must
        not change the source length or sample rate.

        Calling this does NOT seek, clear the playback position or reset any
        resampler state downstream. Cached ring data overlapping the range is
        marked invalid immediately: subsequent getNextAudioBlock() calls never
        copy stale samples from it, and any background read that was already in
        flight when the notification arrived cannot publish the invalidated
        span as valid cache. The background reader re-reads the affected frames
        from the source as soon as possible.

        An empty range is ignored. The caller is responsible for synchronising
        the actual data rewrite with this call (each source read must observe a
        complete old or new snapshot); this method only keeps the cache coherent.

        This method is safe to call from a thread other than the audio callback
        and the background read-ahead thread.
    */
    void notifySourceChanged (Range<int64> sourceFrames);

    /** Reads an explicit range of source frames directly from the wrapped
        source into @p destination, at @p destinationStartSample.

        Unlike getNextAudioBlock(), this bypasses the read-ahead ring and does
        not advance the playback cursor. It serialises against the background
        reader's source access and is used by the resampling layer to refresh a
        small already-pulled window while preserving its phase and filter state.
    */
    void readSourceRangeDirectly (int64 startFrame, int numFrames,
                                 AudioBuffer<float>& destination, int destinationStartSample);

    /** Blocks until every range previously reported through notifySourceChanged()
        has been re-read from the source into the ring, or @p timeoutMs elapses.

        Returns true if no invalidated range remained pending (or the refresh
        completed), false on timeout. This is intended for offline rendering and
        deterministic tests; the real-time callback path never needs to call it.
    */
    bool waitForSourceChangedRefresh (int timeoutMs);

    /** Returns true if at least one range reported through notifySourceChanged()
        has not yet been re-read into the ring. Primarily useful for
        synchronising offline rendering and tests. */
    bool hasPendingSourceChanges() const;

private:
    //==============================================================================
    Range<int> getValidBufferRange (int numSamples) const;
    bool readNextBufferChunk();
    void readBufferSection (int64 start, int length, int bufferOffset);
    int useTimeSlice() override;

    void addDirtyRange (Range<int64> rangeToAdd);
    void subtractDirtyRange (Range<int64> rangeToRemove);

    //==============================================================================
    OptionalScopedPointer<PositionableAudioSource> source;
    TimeSliceThread& backgroundThread;
    int numberOfSamplesToBuffer, numberOfChannels;
    AudioBuffer<float> buffer;
    CriticalSection callbackLock, bufferRangeLock;
    WaitableEvent bufferReadyEvent;
    WaitableEvent refreshCompleteEvent;
    int64 bufferValidStart = 0, bufferValidEnd = 0;
    std::atomic<int64> nextPlayPos { 0 };
    double sampleRate = 0;
    bool wasSourceLooping = false, isPrepared = false;
    const bool prefillBuffer;

    // Ranges of source frames whose ring contents are known to be stale because
    // the source was rewritten in place. Guarded by bufferRangeLock.
    std::vector<Range<int64>> dirtyRanges;

    // Monotonic counter bumped by every notifySourceChanged() while holding
    // bufferRangeLock. A background chunk records the epoch it was planned at
    // and refuses to clear dirty markers if a newer notification landed while
    // its read was in flight.
    uint64_t changeEpoch = 0;

    //==============================================================================
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BufferingAudioSource)
};

} // namespace juce
