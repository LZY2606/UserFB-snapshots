// Test suite for AudioTransportSource::notifySourceChanged(Range<int64>).
//
// Exercises the real JUCE transport -> BufferingAudioSource (background
// TimeSliceThread read-ahead) -> ResamplingAudioSource chain with a controllable
// editable memory source. Three groups are registered:
//   prefetch    - cache invalidation through the background prefetch path,
//                 including a deterministic read-barrier race with an in-flight
//                 old read, asymmetric stereo and direct-vs-prefetch comparison
//   resampling  - source/device ratios 3/2 (input pre-filter) and 2/3
//                 (output post-filter), compared against a separately built
//                 reference that already contains the edited future
//   continuity  - chunk-size independence, no-notify / empty-range behaviour,
//                 explicit seek + pause/resume, and two consecutive edits
//
// This file has no main(): task_support/driver.c provides it and calls the
// task_cases table registered below.

#include "task_support/check.h"

#include <juce_audio_devices/juce_audio_devices.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

using juce::int64;

namespace
{
constexpr double kSampleTolerance = 2.0e-5;

using PatternFn = std::function<float (int channel, int64 frame)>;

// Deterministic, band-rich test signal (per-channel phase makes stereo asymmetric).
float basePattern (int channel, int64 frame)
{
    const double x = static_cast<double> (frame);
    const double c = static_cast<double> (channel);

    const double v = 0.35 * std::sin (x * 0.113 + c * 1.7)
                   + 0.18 * std::sin (x * 0.037 + c * 0.6)
                   + 0.07 * std::sin (x * 0.91 + c * 2.3);
    return static_cast<float> (v);
}

// Completely different future content used by every edit.
float editPattern (int channel, int64 frame)
{
    const double x = static_cast<double> (frame);
    const double c = static_cast<double> (channel);

    const double v = -0.60
                   + 0.25 * std::sin (x * 0.31 + c * 2.1)
                   + 0.10 * std::sin (x * 1.37 + c * 0.9);
    return static_cast<float> (v);
}

PatternFn finalPatternFor (juce::Range<int64> editRange)
{
    return [editRange] (int channel, int64 frame) -> float
    {
        return editRange.contains (frame) ? editPattern (channel, frame)
                                          : basePattern (channel, frame);
    };
}

// A finite, addressable, non-looping float source whose PCM can be rewritten in
// place. Each block read takes the data mutex and therefore observes either a
// complete old or complete new snapshot. An optional one-shot barrier makes the
// background prefetch read block after capturing its (old) snapshot, which lets
// a test deterministically intersect a notification with an in-flight read.
struct TestSource final : juce::PositionableAudioSource
{
    TestSource (int numChannelsToUse, int64 numFrames, PatternFn base, PatternFn edit)
        : numChannels (numChannelsToUse),
          length (numFrames),
          pcm (static_cast<size_t> (numChannelsToUse),
               std::vector<float> (static_cast<size_t> (numFrames), 0.0f)),
          baseFn (std::move (base)),
          editFn (std::move (edit))
    {
        for (int c = 0; c < numChannels; ++c)
            for (int64 i = 0; i < length; ++i)
                pcm[static_cast<size_t> (c)][static_cast<size_t> (i)] = baseFn (c, i);
    }

    void prepareToPlay (int, double) override {}
    void releaseResources() override {}

    void setNextReadPosition (int64 newPosition) override { position.store (newPosition); }
    int64 getNextReadPosition() const override { return position.load(); }
    int64 getTotalLength() const override { return length; }
    bool isLooping() const override { return false; }

    float valueAt (int channel, int64 frame) const
    {
        if (frame < 0 || frame >= length)
            return 0.0f;

        return pcm[static_cast<size_t> (channel)][static_cast<size_t> (frame)];
    }

    void applyEdit (juce::Range<int64> range)
    {
        std::lock_guard<std::mutex> dataLock (dataMutex);
        editRange = range;
        editApplied = true;

        for (int c = 0; c < numChannels; ++c)
            for (int64 i = range.getStart(); i < range.getEnd(); ++i)
                pcm[static_cast<size_t> (c)][static_cast<size_t> (i)] = editFn (c, i);
    }

    // ---- controllable read barrier -----------------------------------------
    void armBarrier (juce::Range<int64> targetRange)
    {
        std::lock_guard<std::mutex> barrierLock (barrierMutex);
        target = targetRange;
        armed = true;
        entered = false;
        released = false;
        fired = false;
        enteredRange = juce::Range<int64> (0, 0);
        snapshot.clear();
    }

    bool waitUntilEntered (int timeoutMs = 15000)
    {
        std::unique_lock<std::mutex> lock (barrierMutex);
        return barrierCondition.wait_for (lock, std::chrono::milliseconds (timeoutMs),
                                          [this] { return entered; });
    }

    void releaseBarrier()
    {
        {
            std::lock_guard<std::mutex> lock (barrierMutex);
            released = true;
        }
        barrierCondition.notify_all();
    }

    void getNextAudioBlock (const juce::AudioSourceChannelInfo& info) override
    {
        const int numSamples = info.numSamples;
        const int channelsToWrite = juce::jmin (numChannels, info.buffer->getNumChannels());
        const int64 start = position.load();
        const juce::Range<int64> request (start, start + static_cast<int64> (numSamples));

        bool shouldBlock = false;
        {
            std::lock_guard<std::mutex> lock (barrierMutex);
            shouldBlock = armed && ! fired && ! request.getIntersectionWith (target).isEmpty();
        }

        if (shouldBlock)
        {
            // Capture a complete snapshot at entry. Because the caller applies
            // the edit only after waitUntilEntered(), this snapshot is the OLD
            // content even though the read completes after the rewrite.
            std::vector<std::vector<float>> captured (
                static_cast<size_t> (channelsToWrite),
                std::vector<float> (static_cast<size_t> (numSamples), 0.0f));

            {
                std::lock_guard<std::mutex> dataLock (dataMutex);

                for (int c = 0; c < channelsToWrite; ++c)
                    for (int i = 0; i < numSamples; ++i)
                        captured[static_cast<size_t> (c)][static_cast<size_t> (i)]
                            = valueAt (c, start + i);
            }

            {
                std::unique_lock<std::mutex> lock (barrierMutex);
                snapshot = std::move (captured);
                enteredRange = request;
                entered = true;
                ++blockedReadCount;
                barrierCondition.notify_all();

                barrierCondition.wait_for (lock, std::chrono::seconds (30),
                                            [this] { return released; });
                fired = true;
            }

            // Publish the in-flight OLD snapshot into the caller's buffer.
            for (int c = 0; c < channelsToWrite; ++c)
                for (int i = 0; i < numSamples; ++i)
                    info.buffer->setSample (c, info.startSample + i,
                                            snapshot[static_cast<size_t> (c)][static_cast<size_t> (i)]);

            position.store (start + numSamples);
            return;
        }

        {
            std::lock_guard<std::mutex> dataLock (dataMutex);

            for (int c = 0; c < channelsToWrite; ++c)
                for (int i = 0; i < numSamples; ++i)
                    info.buffer->setSample (c, info.startSample + i, valueAt (c, start + i));
        }

        position.store (start + numSamples);
    }

    int numChannels = 1;
    int64 length = 0;
    std::vector<std::vector<float>> pcm;

    std::mutex dataMutex;
    std::atomic<int64> position { 0 };

    juce::Range<int64> editRange { 0, 0 };
    bool editApplied = false;
    PatternFn baseFn;
    PatternFn editFn;

    std::mutex barrierMutex;
    std::condition_variable barrierCondition;
    bool armed = false;
    bool entered = false;
    bool released = false;
    bool fired = false;
    juce::Range<int64> target { 0, 0 };
    juce::Range<int64> enteredRange { 0, 0 };
    std::vector<std::vector<float>> snapshot;
    std::atomic<int> blockedReadCount { 0 };
};

// Owns one real transport pipeline and accumulates every pulled device block.
struct Harness
{
    int channels = 1;
    std::unique_ptr<TestSource> source;
    std::unique_ptr<juce::TimeSliceThread> thread;
    std::unique_ptr<juce::AudioTransportSource> transport;
    std::vector<std::vector<float>> captured;

    void init (int channelCount, int64 sourceLength, PatternFn basePattern,
               PatternFn editPattern = {},
               double sourceRate = 0.0, double deviceRate = 44100.0,
               int prepareBlock = 64, int readAheadBufferSize = 0)
    {
        channels = channelCount;
        source = std::make_unique<TestSource> (channelCount, sourceLength,
                                              std::move (basePattern), std::move (editPattern));
        transport = std::make_unique<juce::AudioTransportSource>();

        if (readAheadBufferSize > 0)
        {
            thread = std::make_unique<juce::TimeSliceThread> ("task-test-prefetch");
            thread->startThread();
        }

        transport->setSource (source.get(), readAheadBufferSize, thread.get(),
                              sourceRate, channelCount);
        transport->prepareToPlay (prepareBlock, deviceRate);
        transport->start();

        captured.assign (static_cast<size_t> (channels), {});
    }

    void pull (int numSamples)
    {
        juce::AudioBuffer<float> buffer (channels, numSamples);
        buffer.clear();

        juce::AudioSourceChannelInfo info (&buffer, 0, numSamples);
        transport->getNextAudioBlock (info);

        for (int c = 0; c < channels; ++c)
        {
            const float* pointer = buffer.getReadPointer (c);
            captured[static_cast<size_t> (c)].insert (
                captured[static_cast<size_t> (c)].end(), pointer, pointer + numSamples);
        }
    }

    void pullTotal (int totalFrames, const std::vector<int>& schedule)
    {
        int done = 0;
        size_t index = 0;

        while (done < totalFrames)
        {
            int block = schedule.empty() ? totalFrames - done : schedule[index++ % schedule.size()];
            block = juce::jmin (block, totalFrames - done);

            if (block <= 0)
                break;

            pull (block);
            done += block;
        }
    }

    void notify (juce::Range<int64> range)
    {
        transport->notifySourceChanged (range);
    }

    void teardown()
    {
        if (transport != nullptr)
            transport->setSource (nullptr);

        if (thread != nullptr)
            thread->stopThread (2000);

        transport.reset();
        thread.reset();
        source.reset();
    }

    ~Harness()
    {
        teardown();
    }
};

struct RenderedStream
{
    std::vector<std::vector<float>> channels;
    int frameCount = 0;
};

// Builds an independent reference pipeline whose source already has the final
// content, and renders totalFrames device frames with the given chunk schedule.
RenderedStream renderReference (int channelCount, int64 sourceLength, PatternFn finalContent,
                                double sourceRate, double deviceRate, int prepareBlock,
                                const std::vector<int>& schedule, int totalFrames,
                                int readAheadBufferSize = 0)
{
    Harness reference;
    reference.init (channelCount, sourceLength, std::move (finalContent), {},
                    sourceRate, deviceRate, prepareBlock, readAheadBufferSize);
    reference.pullTotal (totalFrames, schedule);

    RenderedStream result;
    result.channels = std::move (reference.captured);
    result.frameCount = totalFrames;
    reference.teardown();
    return result;
}

double maximumAbsoluteError (const std::vector<std::vector<float>>& actual,
                             const std::vector<std::vector<float>>& expected,
                             int channelCount, int firstFrame, int frameCount)
{
    double maximum = 0.0;

    for (int c = 0; c < channelCount; ++c)
    {
        for (int i = 0; i < frameCount; ++i)
        {
            const int index = firstFrame + i;
            const double difference =
                std::abs (static_cast<double> (actual[static_cast<size_t> (c)][static_cast<size_t> (index)])
                          - static_cast<double> (expected[static_cast<size_t> (c)][static_cast<size_t> (index)]));
            maximum = juce::jmax (maximum, difference);
        }
    }

    return maximum;
}

// Mirrors the ResamplingAudioSource phase accumulation so a test can place an edit
// at the contract minimum (ceil(q) + 2) relative to the current anchor.
struct PhaseSimulation
{
    double fractionalPhase = 0.0;
    int64 sourceWraps = 0;

    void advance (int deviceFrames, double ratio)
    {
        for (int i = 0; i < deviceFrames; ++i)
        {
            fractionalPhase += ratio;

            while (fractionalPhase >= 1.0)
            {
                fractionalPhase -= 1.0;
                ++sourceWraps;
            }
        }
    }
};

void ensureJuceInitialised()
{
    static juce::ScopedJuceInitialiser_GUI juceInitialiser;
    (void) juceInitialiser;
}

const std::vector<int> kIrregularSchedule = { 64, 128, 37, 256, 64, 100, 51, 192, 13, 211 };
const std::vector<int> kReferenceSchedule = { 256, 128, 64, 192, 33, 96, 320 };

} // namespace

//==============================================================================
// Group: prefetch
//==============================================================================

// The exact baseline scenario (constant 0.25 source, edit frames 128..191 to
// -0.5) but with notifySourceChanged() after the rewrite: the cached region must
// now refresh and the output at source frame 128 must be the new value.
static int case_prefetch_refresh_mid_cache()
{
    ensureJuceInitialised();

    constexpr int64 kLength = 8192;
    constexpr int64 kEditStart = 128;
    constexpr int64 kEditEnd = 192;

    Harness harness;
    harness.init (1, kLength, [] (int, int64) { return 0.25f; },
                  [] (int, int64) { return -0.5f; },
                  0.0, 44100.0, 64, 4096);

    harness.pull (64);
    TASK_CHECK (std::abs (harness.captured[0][0] - 0.25f) < 1.0e-6f);

    harness.source->applyEdit (juce::Range<int64> (kEditStart, kEditEnd));
    harness.notify (juce::Range<int64> (kEditStart, kEditEnd));

    harness.pull (192);

    // 64 prefix frames + 192 frames: captured index == source frame (ratio 1,
    // no seek). The sample at source 128 is the first edited frame and is the
    // exact sample the un-notified baseline leaves stale at 0.25.
    TASK_CHECK (harness.captured[0].size() == 256u);
    TASK_CHECK (std::abs (harness.captured[0][kEditStart] - (-0.5f)) < 1.0e-6f);

    double maxError = 0.0;
    for (int64 i = 0; i < 256; ++i)
    {
        const float expected = (i >= kEditStart && i < kEditEnd) ? -0.5f : 0.25f;
        maxError = juce::jmax (maxError, std::abs (static_cast<double> (harness.captured[0][static_cast<size_t> (i)])
                                                  - static_cast<double> (expected)));
    }

    std::printf ("INFO prefetch_refresh_mid_cache max_error=%.3e\n", maxError);
    TASK_CHECK (maxError <= kSampleTolerance);

    // Neighbouring cached samples must stay untouched and continuous.
    TASK_CHECK (std::abs (harness.captured[0][kEditStart - 1] - 0.25f) < 1.0e-6f);
    TASK_CHECK (std::abs (harness.captured[0][kEditEnd] - 0.25f) < 1.0e-6f);

    harness.teardown();
    return 0;
}

// Deterministic race: arm a one-shot barrier on the prefetch read that covers
// the edit, wait until that OLD read is in flight, rewrite the source, invoke
// the notification on a worker thread, release the barrier via synchronisation
// signals, then verify the post-notification PCM is the new stereo content.
static int case_prefetch_barrier_inflight_read()
{
    ensureJuceInitialised();

    constexpr int kChannels = 2;
    constexpr int64 kLength = 16384;
    constexpr int64 kSeek = 5488;             // EDIT_START - 512
    constexpr int64 kEditStart = 6000;
    constexpr int64 kEditEnd = 6064;
    constexpr int kTotalFrames = 2048;       // renders kSeek .. kSeek+kTotalFrames

    Harness harness;
    harness.init (kChannels, kLength, basePattern, editPattern,
                  0.0, 44100.0, 64, 4096);

    const juce::Range<int64> editRange (kEditStart, kEditEnd);
    harness.source->armBarrier (editRange);

    // Locate just before the edit so the next background chunk intersects it.
    harness.transport->setNextReadPosition (kSeek);

    TASK_CHECK (harness.source->waitUntilEntered());
    TASK_CHECK (! harness.source->enteredRange.getIntersectionWith (editRange).isEmpty());
    TASK_CHECK (harness.source->enteredRange.getStart() <= kEditStart);
    TASK_CHECK (harness.source->enteredRange.getEnd() >= kEditEnd);

    // The in-flight read captured the OLD snapshot at entry (before the edit).
    const int64 snapshotOffset = kEditStart - harness.source->enteredRange.getStart();

    for (int c = 0; c < kChannels; ++c)
    {
        const float capturedOld = harness.source->snapshot[static_cast<size_t> (c)]
                                 [static_cast<size_t> (snapshotOffset)];
        TASK_CHECK (std::abs (capturedOld - basePattern (c, kEditStart)) < 1.0e-6f);
        TASK_CHECK (std::abs (capturedOld - editPattern (c, kEditStart)) > 0.1f);
    }

    // Now rewrite the future interval. The blocked read still carries its old
    // snapshot; subsequent reads observe the new content.
    harness.source->applyEdit (editRange);

    std::atomic<bool> notificationStarted { false };
    std::thread notifier ([&]
    {
        notificationStarted.store (true, std::memory_order_release);
        harness.notify (editRange);
    });

    // Synchronisation signal (atomic flag + barrier condition variable), no
    // sleeps or timing guesses: release the in-flight read once the notification
    // call has started. The notification's quiesce waits for this old read and
    // then refreshes the cached range itself.
    while (! notificationStarted.load (std::memory_order_acquire))
        std::this_thread::yield();

    harness.source->releaseBarrier();
    notifier.join();

    TASK_CHECK (harness.source->blockedReadCount.load() >= 1);

    // Render from the located start. All needed data is inside the refreshed
    // read-ahead window; use varied chunk sizes.
    harness.pullTotal (kTotalFrames, kIrregularSchedule);
    TASK_CHECK (harness.captured[0].size() == static_cast<size_t> (kTotalFrames));
    TASK_CHECK (harness.captured[1].size() == static_cast<size_t> (kTotalFrames));

    double maxError = 0.0;
    double maxOldLeak = 0.0;

    for (int c = 0; c < kChannels; ++c)
    {
        for (int frame = 0; frame < kTotalFrames; ++frame)
        {
            const int64 sourceFrame = kSeek + frame;
            const float actual = harness.captured[static_cast<size_t> (c)][static_cast<size_t> (frame)];
            const float expected = finalPatternFor (editRange) (c, sourceFrame);
            maxError = juce::jmax (maxError, std::abs (static_cast<double> (actual) - static_cast<double> (expected)));

            if (editRange.contains (sourceFrame))
                maxOldLeak = juce::jmax (maxOldLeak,
                                         std::abs (static_cast<double> (actual) - static_cast<double> (basePattern (c, sourceFrame))));
        }
    }

    std::printf ("INFO prefetch_barrier_race max_error=%.3e old_content_leak=%.3e\n",
                 maxError, maxOldLeak);
    TASK_CHECK (maxError <= kSampleTolerance);
    // The old snapshot must not survive in the edited region.
    TASK_CHECK (maxOldLeak > 0.1);

    harness.teardown();
    return 0;
}

// Same edit through the direct (readAhead=0) path and the background-prefetch
// path; both must match an independently rendered final-content reference and
// each other, including with irregular callback chunk sizes.
static int case_prefetch_direct_vs_prefetch()
{
    ensureJuceInitialised();

    constexpr int kChannels = 1;
    constexpr int64 kLength = 16384;
    constexpr int64 kEditStart = 2048;
    constexpr int64 kEditEnd = 2176;
    constexpr int kPrefixFrames = 256;
    constexpr int kPostFrames = 2048;
    constexpr int kTotalFrames = kPrefixFrames + kPostFrames;

    const juce::Range<int64> editRange (kEditStart, kEditEnd);
    const PatternFn finalContent = finalPatternFor (editRange);

    Harness direct;
    direct.init (kChannels, kLength, basePattern, editPattern, 0.0, 44100.0, 64, 0);
    direct.pullTotal (kPrefixFrames, { 64 });
    direct.source->applyEdit (editRange);
    direct.notify (editRange);
    direct.pullTotal (kPostFrames, kIrregularSchedule);

    Harness buffered;
    buffered.init (kChannels, kLength, basePattern, editPattern, 0.0, 44100.0, 64, 4096);
    buffered.pullTotal (kPrefixFrames, { 64 });
    buffered.source->applyEdit (editRange);
    buffered.notify (editRange);
    buffered.pullTotal (kPostFrames, kIrregularSchedule);

    RenderedStream reference = renderReference (kChannels, kLength, finalContent,
                                                0.0, 44100.0, 64, kReferenceSchedule,
                                                kTotalFrames, 0);

    TASK_CHECK (direct.captured[0].size() == static_cast<size_t> (kTotalFrames));
    TASK_CHECK (buffered.captured[0].size() == static_cast<size_t> (kTotalFrames));
    TASK_CHECK (reference.channels[0].size() == static_cast<size_t> (kTotalFrames));

    const double directError = maximumAbsoluteError (direct.captured, reference.channels,
                                                     kChannels, 0, kTotalFrames);
    const double bufferedError = maximumAbsoluteError (buffered.captured, reference.channels,
                                                        kChannels, 0, kTotalFrames);
    const double pathDifference = maximumAbsoluteError (buffered.captured, direct.captured,
                                                        kChannels, 0, kTotalFrames);

    std::printf ("INFO prefetch_direct_vs_prefetch errors direct=%.3e buffered=%.3e paths=%.3e\n",
                 directError, bufferedError, pathDifference);

    TASK_CHECK (directError <= kSampleTolerance);
    TASK_CHECK (bufferedError <= kSampleTolerance);
    TASK_CHECK (pathDifference <= kSampleTolerance);

    direct.teardown();
    buffered.teardown();
    return 0;
}

//==============================================================================
// Group: resampling
//==============================================================================

// Shared comparison for a full transport + buffering + resampling chain. The
// live stream plays an old prefix, edits a future source range at the contract
// minimum margin (ceil(q)+2), notifies, then continues with irregular blocks.
// An old-content reference checks the prefix; a final-content reference
// (different chunk schedule) checks every post-notification sample.
// liveReadAhead selects the background-prefetch path (4096) or a direct source
// into the resampler (0), which exercises the resampler's direct-input repair.
static int runResamplingCase (const char* caseLabel, int channels,
                              double sourceRate, double deviceRate,
                              int prefixFrames, int64 editStartOverride, int64 editLength,
                              int liveReadAhead)
{
    ensureJuceInitialised();

    constexpr int64 kLength = 16384;
    const double ratio = sourceRate / deviceRate;

    PhaseSimulation phase;
    phase.advance (prefixFrames, ratio);

    int64 editStart = editStartOverride;

    if (editStart < 0)
    {
        // Contract minimum: ceil(q) + 2 with q = prefixFrames * ratio.
        const double q = static_cast<double> (prefixFrames) * ratio;
        editStart = static_cast<int64> (std::ceil (q - 1.0e-9)) + 2;
    }

    const juce::Range<int64> editRange (editStart, editStart + editLength);
    TASK_CHECK (editRange.getEnd() <= kLength);

    const PatternFn finalContent = finalPatternFor (editRange);

    Harness live;
    live.init (channels, kLength, basePattern, editPattern,
               sourceRate, deviceRate, 64, liveReadAhead);

    // Prefix delivered in fixed 64-frame callbacks.
    live.pullTotal (prefixFrames, { 64 });

    live.source->applyEdit (editRange);
    live.notify (editRange);

    constexpr int kPostFrames = 1536;
    live.pullTotal (kPostFrames, kIrregularSchedule);

    const int totalFrames = prefixFrames + kPostFrames;

    RenderedStream oldReference = renderReference (channels, kLength, basePattern,
                                                   sourceRate, deviceRate, 64,
                                                   kReferenceSchedule, totalFrames, 4096);
    RenderedStream newReference = renderReference (channels, kLength, finalContent,
                                                   sourceRate, deviceRate, 64,
                                                   kReferenceSchedule, totalFrames, 0);

    TASK_CHECK (live.captured.size() == static_cast<size_t> (channels));
    TASK_CHECK (oldReference.channels.size() == static_cast<size_t> (channels));
    TASK_CHECK (newReference.channels.size() == static_cast<size_t> (channels));

    const double prefixError = maximumAbsoluteError (live.captured, oldReference.channels,
                                                     channels, 0, prefixFrames);
    const double postError = maximumAbsoluteError (live.captured, newReference.channels,
                                                   channels, prefixFrames, kPostFrames);
    const double postOldDifference = maximumAbsoluteError (live.captured, oldReference.channels,
                                                           channels, prefixFrames, kPostFrames);

    std::printf ("INFO %s ratio=%.6f edit=[%lld,%lld) wraps=%lld phase=%.6f "
                 "prefix_err=%.3e post_err=%.3e post_vs_old=%.3e\n",
                 caseLabel, ratio, static_cast<long long> (editRange.getStart()),
                 static_cast<long long> (editRange.getEnd()),
                 static_cast<long long> (phase.sourceWraps), phase.fractionalPhase,
                 prefixError, postError, postOldDifference);

    // Prefix must be identical to the pre-edit rendering.
    TASK_CHECK (prefixError <= kSampleTolerance);

    // Post-notification PCM must match the already-edited reference sample by
    // sample (within the required absolute tolerance).
    TASK_CHECK (postError <= kSampleTolerance);

    // And the edit must actually be audible in the continuation (not a no-op
    // that keeps serving the old cache).
    TASK_CHECK (postOldDifference > 0.05);

    live.teardown();
    return 0;
}

// sourceRate/deviceRate = 3/2: the ResamplingAudioSource down-samples and applies
// its low-pass to the INPUT before interpolation. The edit is placed at the
// tight contract margin so it intersects the resampler's pending filtered window
// and exercises the filter-history rebuild.
static int case_resample_3_over_2_prefilter()
{
    return runResamplingCase ("resample_3_2_prefilter", 1,
                              66150.0, 44100.0,
                              128, /*editStartOverride=*/-1, 256,
                              /*liveReadAhead=*/4096);
}

// Same 3/2 pre-filter scenario but with read-ahead disabled: the resampler reads
// the editable source directly, exercising the direct-input repair/position
// save-restore path in ResamplingAudioSource::notifySourceChanged().
static int case_resample_3_over_2_direct_input()
{
    return runResamplingCase ("resample_3_2_direct_input", 1,
                              66150.0, 44100.0,
                              128, /*editStartOverride=*/-1, 256,
                              /*liveReadAhead=*/0);
}

// sourceRate/deviceRate = 2/3: up-sampling with the low-pass applied to the
// OUTPUT after interpolation. Stereo with channel-asymmetric signals/edits.
static int case_resample_2_over_3_postfilter()
{
    return runResamplingCase ("resample_2_3_postfilter", 2,
                              32000.0, 48000.0,
                              192, /*editStartOverride=*/-1, 256,
                              /*liveReadAhead=*/4096);
}

//==============================================================================
// Group: continuity
//==============================================================================

// Chunk boundaries must not change the continuous sample stream, and a playback
// that never receives an edit notification keeps its original behaviour. Empty /
// out-of-range notifications must be harmless no-ops. The long irregular-block
// comparison runs over the synchronous direct chain (so offline pulls can never
// outrun a background prefetch); a separate bounded check exercises the buffered
// no-notify path inside the prepare-time prefill window.
static int case_continuity_chunk_sizes_and_no_notify()
{
    ensureJuceInitialised();

    constexpr int64 kLength = 16384;
    constexpr int kTotalFrames = 4096;

    struct Config { int channels; double sourceRate; double deviceRate; const char* label; };
    const Config configs[] = {
        { 1, 0.0,    44100.0, "direct_ratio_1" },
        { 1, 66150.0, 44100.0, "resample_3_2" },
        { 2, 32000.0, 48000.0, "resample_2_3_stereo" },
    };

    for (const Config& config : configs)
    {
        Harness live;
        // readAhead = 0: the transport drives the source/resampler synchronously,
        // making the offline render deterministic.
        live.init (config.channels, kLength, basePattern, {},
                   config.sourceRate, config.deviceRate, 64, 0);

        // Weird / empty / out-of-range notifications must be no-ops.
        live.notify (juce::Range<int64> (0, 0));
        live.notify (juce::Range<int64> (kLength + 100, kLength + 200));
        live.notify (juce::Range<int64> (-100, 0));

        live.pullTotal (kTotalFrames, kIrregularSchedule);

        // Reference with a different chunk schedule and a different prepare block.
        RenderedStream reference = renderReference (config.channels, kLength, basePattern,
                                                   config.sourceRate, config.deviceRate, 128,
                                                   kReferenceSchedule, kTotalFrames, 0);

        const double error = maximumAbsoluteError (live.captured, reference.channels,
                                                    config.channels, 0, kTotalFrames);

        std::printf ("INFO continuity_chunks %s max_error=%.3e frames=%d\n",
                     config.label, error, kTotalFrames);
        TASK_CHECK (error <= kSampleTolerance);

        live.teardown();
    }

    // Buffered (background prefetch) path with no edit at all. The schedule sums
    // to 1024 frames, within the >= 2048-frame window that prepareToPlay()
    // guarantees is prefilled, so every block is served from the cache.
    {
        const std::vector<int> boundedSchedule = { 64, 128, 37, 256, 64, 100, 51, 192, 13, 119 };

        Harness buffered;
        buffered.init (1, kLength, basePattern, {}, 0.0, 44100.0, 64, 4096);
        buffered.notify (juce::Range<int64> (0, 0));
        buffered.pullTotal (1024, boundedSchedule);

        RenderedStream reference = renderReference (1, kLength, basePattern,
                                                     0.0, 44100.0, 64,
                                                     { 256, 128, 64, 192 }, 1024, 0);

        const double error = maximumAbsoluteError (buffered.captured, reference.channels,
                                                    1, 0, 1024);

        std::printf ("INFO continuity_chunks buffered_no_notify max_error=%.3e\n", error);
        TASK_CHECK (error <= kSampleTolerance);

        buffered.teardown();
    }

    return 0;
}

// Explicit seek (with rate scaling and resampler flush) and pause/resume must
// keep their original behaviour; the refresh feature must not interfere.
static int case_continuity_seek_pause_resume()
{
    ensureJuceInitialised();

    constexpr int64 kLength = 16384;

    // --- Pause / resume through the buffered ratio-1 path (no seek) --------
    {
        Harness harness;
        harness.init (1, kLength, basePattern, {}, 0.0, 44100.0, 64, 4096);

        harness.pull (256);

        // Verify the prefix is the original signal.
        double prefixError = 0.0;
        for (int i = 0; i < 256; ++i)
            prefixError = juce::jmax (prefixError,
                                      std::abs (static_cast<double> (harness.captured[0][i])
                                                - static_cast<double> (basePattern (0, i))));
        TASK_CHECK (prefixError <= kSampleTolerance);

        // stop() clears playing before waiting for a callback to observe the
        // stopped flag. Spawn it and synchronise on the atomic playing state so
        // the block we drive below is deterministically the fade-out block (in
        // real usage the audio thread paces these callbacks).
        std::thread stopper ([&] { harness.transport->stop(); });

        while (harness.transport->isPlaying())
            std::this_thread::yield();

        juce::AudioBuffer<float> fadeBlock (1, 64);
        fadeBlock.clear();
        juce::AudioSourceChannelInfo fadeInfo (&fadeBlock, 0, 64);
        harness.transport->getNextAudioBlock (fadeInfo);
        stopper.join();

        TASK_CHECK (! harness.transport->isPlaying());

        // The stop block is faded 1.0 -> 0.0 over its 64 samples (JUCE steps the
        // gain by 1/numSamples per sample): the first sample is untouched and the
        // last is attenuated to roughly 1/64 of the source value.
        TASK_CHECK (std::abs (fadeBlock.getSample (0, 0) - basePattern (0, 256)) < 1.0e-6f);
        TASK_CHECK (std::abs (fadeBlock.getSample (0, 63)) < 0.02f);
        TASK_CHECK (std::abs (fadeBlock.getSample (0, 63))
                    < 0.25f * std::abs (basePattern (0, 319)) + 1.0e-6f);

        // Resume: the next 128 frames are source frames 320..447 (256 pulled +
        // 64 fade block advanced the buffered position), all inside the prefilled
        // window, with no skip or replay.
        harness.transport->start();
        harness.pull (128);

        TASK_CHECK (harness.captured[0].size() == 256u + 128u);

        double resumeError = 0.0;
        for (int k = 0; k < 128; ++k)
        {
            const int64 sourceFrame = 320 + k;
            resumeError = juce::jmax (resumeError,
                                      std::abs (static_cast<double> (harness.captured[0][256 + k])
                                                - static_cast<double> (basePattern (0, sourceFrame))));
        }

        std::printf ("INFO continuity_pause_resume resume_error=%.3e\n", resumeError);
        TASK_CHECK (resumeError <= kSampleTolerance);

        harness.teardown();
    }

    // --- Explicit seek with 3/2 rate scaling + resampler flush --------------
    {
        Harness live;
        live.init (1, kLength, basePattern, {}, 66150.0, 44100.0, 64, 0);

        // Transport positions are device frames and are scaled by source/device
        // ratio. 2731 device frames * 1.5 = 4096.5 -> truncated to source 4096.
        live.transport->setNextReadPosition (2731);
        live.pullTotal (512, { 64 });

        // Independent reference with the same explicit locate and ratio, pulled
        // in different chunk sizes.
        Harness seekedReference;
        seekedReference.init (1, kLength, basePattern, {}, 66150.0, 44100.0, 64, 0);
        seekedReference.transport->setNextReadPosition (2731);
        seekedReference.pullTotal (512, kReferenceSchedule);

        const double seekError = maximumAbsoluteError (live.captured, seekedReference.captured,
                                                       1, 0, 512);
        std::printf ("INFO continuity_explicit_seek_3_2 error=%.3e\n", seekError);
        TASK_CHECK (seekError <= kSampleTolerance);

        live.teardown();
        seekedReference.teardown();
    }

    return 0;
}

// Two rewrites of the same not-yet-played interval with two different contents
// and two notifications; the final content must be what reaches the output.
// Uses the full buffering + 3/2 resampling chain so repeated refresh also runs
// through both cache layers.
static int case_continuity_two_consecutive_edits()
{
    ensureJuceInitialised();

    constexpr int kChannels = 1;
    constexpr int64 kLength = 16384;
    constexpr int kPrefixFrames = 128;       // two 64-frame callbacks -> q = 192 at r=3/2
    constexpr int64 kEditStart = 256;        // comfortably ahead of the pending window
    constexpr int64 kEditEnd = 400;
    constexpr int kMidFrames = 32;           // advance but stay before the edit
    constexpr int kPostFrames = 2048;
    constexpr int kTotalFrames = kPrefixFrames + kMidFrames + kPostFrames;

    const juce::Range<int64> editRange (kEditStart, kEditEnd);

    // First edit content: a distinct constant-ish signal (must never be heard).
    PatternFn editA = [] (int, int64 frame)
    {
        return static_cast<float> (0.15 + 0.05 * std::sin (static_cast<double> (frame) * 0.2));
    };

    // Second edit content: the canonical editPattern (final).
    PatternFn editB = editPattern;
    PatternFn finalContent = finalPatternFor (editRange); // uses editPattern == editB

    Harness live;
    live.init (kChannels, kLength, basePattern, editPattern,
               66150.0, 44100.0, 64, 4096);

    live.pullTotal (kPrefixFrames, { 64 });

    // First rewrite of the same interval to content A, then notify. The source
    // object's editFn is B but we write A directly under the source's data lock,
    // exactly as an external editor rewriting the PCM would.
    {
        std::lock_guard<std::mutex> dataLock (live.source->dataMutex);
        for (int64 i = kEditStart; i < kEditEnd; ++i)
            live.source->pcm[0][static_cast<size_t> (i)] = editA (0, i);
    }
    live.notify (editRange);

    // Advance a little without reaching the edited source region.
    live.pull (kMidFrames);

    // Second rewrite of the SAME interval to the final content B (the source's
    // configured edit pattern), then notify again.
    live.source->applyEdit (editRange);
    live.notify (editRange);

    live.pullTotal (kPostFrames, kIrregularSchedule);

    TASK_CHECK (live.captured[0].size() == static_cast<size_t> (kTotalFrames));

    RenderedStream finalReference = renderReference (kChannels, kLength, finalContent,
                                                      66150.0, 44100.0, 64,
                                                      kReferenceSchedule, kTotalFrames, 0);

    // Reference containing only the first edit A (used to prove A never leaks).
    PatternFn contentA = [editRange, editA] (int c, int64 frame) -> float
    {
        return editRange.contains (frame) ? editA (c, frame) : basePattern (c, frame);
    };
    RenderedStream referenceA = renderReference (kChannels, kLength, contentA,
                                                66150.0, 44100.0, 64,
                                                kReferenceSchedule, kTotalFrames, 0);

    const double finalError = maximumAbsoluteError (live.captured, finalReference.channels,
                                                    kChannels, 0, kTotalFrames);
    const double versusA = maximumAbsoluteError (live.captured, referenceA.channels,
                                                 kChannels, kPrefixFrames + kMidFrames, kPostFrames);

    std::printf ("INFO continuity_two_edits final_error=%.3e versus_first_edit=%.3e\n",
                 finalError, versusA);

    TASK_CHECK (finalError <= kSampleTolerance);
    TASK_CHECK (versusA > 0.05);

    live.teardown();
    return 0;
}

//==============================================================================
// Registration consumed by task_support/driver.c
//==============================================================================

const struct task_case task_cases[] = {
    { "prefetch",   "refresh_mid_cache",          case_prefetch_refresh_mid_cache },
    { "prefetch",   "barrier_inflight_read",       case_prefetch_barrier_inflight_read },
    { "prefetch",   "direct_vs_prefetch",         case_prefetch_direct_vs_prefetch },
    { "resampling", "ratio_3_over_2_prefilter",   case_resample_3_over_2_prefilter },
    { "resampling", "ratio_3_over_2_direct",      case_resample_3_over_2_direct_input },
    { "resampling", "ratio_2_over_3_postfilter", case_resample_2_over_3_postfilter },
    { "continuity", "chunk_sizes_and_no_notify",  case_continuity_chunk_sizes_and_no_notify },
    { "continuity", "seek_pause_resume",          case_continuity_seek_pause_resume },
    { "continuity", "two_consecutive_edits",     case_continuity_two_consecutive_edits },
};

const size_t task_case_count = sizeof (task_cases) / sizeof (task_cases[0]);
