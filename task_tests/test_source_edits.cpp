// ==============================================================================
//
//  task_tests/test_source_edits.cpp
//
//  Tests for AudioTransportSource::notifySourceChanged(Range<int64>) and the
//  connected BufferingAudioSource / ResamplingAudioSource refresh path.
//
//  The harness driver (task_support/driver.c, compiled as C++) provides main()
//  and runs every case registered in task_cases. Each case must drive the real
//  JUCE transport / buffering / resampling classes and check the actual PCM
//  with TASK_CHECK; a case returns 0 on success and 1 (via TASK_CHECK) on
//  failure.
//
// ==============================================================================

#include "task_support/check.h"

#include <juce_audio_devices/juce_audio_devices.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <vector>

namespace
{

using namespace juce;

// Keep JUCE initialised for the whole driver process (the driver owns main).
struct TaskJuceInitialiser
{
    ScopedJuceInitialiser_GUI gui;
};

static TaskJuceInitialiser taskJuceInitialiser;

constexpr float kReferenceTolerance = 2.0e-5f;
constexpr float kExactCopyTolerance = 1.0e-6f;
constexpr int kSourceLength = 8192;
constexpr int kReadAheadBufferSize = 4096;

// ------------------------------------------------------------------------------
// Deterministic source content. The same functions build the live and reference
// streams so comparisons are meaningful.
// ------------------------------------------------------------------------------

static float originalSample (int channel, int64 frame)
{
    const double x = static_cast<double> (frame);
    double value = 0.30 * std::sin (x * (0.031 + 0.013 * channel) + 1.7 * channel)
                 + 0.12 * std::sin (x * 0.0091 + 0.6 * channel)
                 + 0.05 * ((frame % 53) == static_cast<int64> (11 + 7 * channel) ? 1.0 : 0.0);
    return static_cast<float> (value);
}

// Replacement content for an edited future interval. variant 0 is the rich
// first edit; variant 1 is the distinct final content used by double-edit
// tests (last write must win).
static float replacementSample (int channel, int64 frame, int variant)
{
    if (variant == 1)
        return static_cast<float> (0.75 + 0.10 * std::sin (static_cast<double> (frame) * 0.21)
                                   + 0.02 * channel);

    const double x = static_cast<double> (frame);
    return static_cast<float> (-0.55 + 0.25 * std::sin (x * 0.107 + 2.1 * channel)
                                + 0.08 * (((frame % 7) == 0) ? 1.0 : -1.0));
}

// ------------------------------------------------------------------------------
// Rich, addressable, non-looping mono/stereo float source with an internal lock.
// ------------------------------------------------------------------------------

struct PatternSource final : PositionableAudioSource
{
    PatternSource (int channels, int64 length)
        : numChannels (channels), totalLength (length), data (static_cast<size_t> (channels))
    {
        for (int c = 0; c < numChannels; ++c)
        {
            data[static_cast<size_t> (c)].resize (static_cast<size_t> (totalLength));

            for (int64 i = 0; i < totalLength; ++i)
                data[static_cast<size_t> (c)][static_cast<size_t> (i)] = originalSample (c, i);
        }
    }

    void prepareToPlay (int, double) override {}
    void releaseResources() override {}

    void setNextReadPosition (int64 newPosition) override
    {
        const ScopedLock lock (dataLock);
        position = newPosition;
    }

    int64 getNextReadPosition() const override
    {
        const ScopedLock lock (dataLock);
        return position;
    }

    int64 getTotalLength() const override { return totalLength; }
    bool isLooping() const override { return false; }

    void applyEdit (Range<int64> range, int variant)
    {
        const ScopedLock lock (dataLock);
        const int64 start = jmax<int64> (0, range.getStart());
        const int64 end   = jmin<int64> (totalLength, range.getEnd());

        for (int c = 0; c < numChannels; ++c)
            for (int64 i = start; i < end; ++i)
                data[static_cast<size_t> (c)][static_cast<size_t> (i)]
                    = replacementSample (c, i, variant);
    }

    void applyChannelEdit (int channel, Range<int64> range, int variant)
    {
        if (channel < 0 || channel >= numChannels)
            return;

        const ScopedLock lock (dataLock);
        const int64 start = jmax<int64> (0, range.getStart());
        const int64 end   = jmin<int64> (totalLength, range.getEnd());

        for (int64 i = start; i < end; ++i)
            data[static_cast<size_t> (channel)][static_cast<size_t> (i)]
                = replacementSample (channel, i, variant);
    }

    void getNextAudioBlock (const AudioSourceChannelInfo& info) override
    {
        const ScopedLock lock (dataLock);

        for (int c = 0; c < info.buffer->getNumChannels(); ++c)
        {
            const int sourceChannel = jmin (c, numChannels - 1);

            for (int i = 0; i < info.numSamples; ++i)
            {
                const int64 frame = position + i;
                const float value = (frame >= 0 && frame < totalLength)
                                        ? data[static_cast<size_t> (sourceChannel)][static_cast<size_t> (frame)]
                                        : 0.0f;

                info.buffer->setSample (c, info.startSample + i, value);
            }
        }

        position += info.numSamples;
    }

    int numChannels;
    int64 totalLength;
    std::vector<std::vector<float>> data;
    mutable CriticalSection dataLock;
    int64 position = 0;
};

// ------------------------------------------------------------------------------
// Controllable read barrier: the first read intersecting gateRange copies the
// (old) snapshot into the destination, signals "entered" and blocks on a gate
// until the test releases it. This reproduces a notification intersecting an
// in-flight old prefetch read using only synchronisation signals.
// ------------------------------------------------------------------------------

struct BarrierSource final : PositionableAudioSource
{
    explicit BarrierSource (int channels)
        : numChannels (channels), pcm (static_cast<size_t> (channels))
    {
        for (int c = 0; c < numChannels; ++c)
            pcm[static_cast<size_t> (c)].assign (static_cast<size_t> (length), 0.25f);
    }

    void prepareToPlay (int, double) override {}
    void releaseResources() override {}

    void setNextReadPosition (int64 newPosition) override { position.store (newPosition); }
    int64 getNextReadPosition() const override { return position.load(); }
    int64 getTotalLength() const override { return length; }
    bool isLooping() const override { return false; }

    void disarm() { armed.store (false); }

    void setEdit (Range<int64> range, float value)
    {
        const int64 start = jmax<int64> (0, range.getStart());
        const int64 end   = jmin<int64> (length, range.getEnd());

        for (int c = 0; c < numChannels; ++c)
            for (int64 i = start; i < end; ++i)
                pcm[static_cast<size_t> (c)][static_cast<size_t> (i)] = value;
    }

    void getNextAudioBlock (const AudioSourceChannelInfo& info) override
    {
        const int64 start = position.load();
        ++totalCalls;

        bool gateThisCall = false;

        if (armed.load() && info.numSamples > 0)
        {
            const int64 end = start + info.numSamples;

            if (start < gateRange.getEnd() && gateRange.getStart() < end)
            {
                if (armed.exchange (false))
                {
                    gateThisCall = true;
                    ++gatedCalls;
                    gatedStart = start;
                }
            }
        }

        // The gated read publishes the OLD snapshot into the caller's buffer
        // before blocking, exactly like a read that started before the rewrite.
        copyData (info, start);

        if (gateThisCall)
        {
            entered.signal();
            release.wait (10000.0);
        }

        position.store (start + info.numSamples);
    }

    void copyData (const AudioSourceChannelInfo& info, int64 start)
    {
        for (int c = 0; c < info.buffer->getNumChannels(); ++c)
        {
            const int sourceChannel = jmin (c, numChannels - 1);

            for (int i = 0; i < info.numSamples; ++i)
            {
                const int64 frame = start + i;
                const float value = (frame >= 0 && frame < length)
                                        ? pcm[static_cast<size_t> (sourceChannel)][static_cast<size_t> (frame)]
                                        : 0.0f;

                info.buffer->setSample (c, info.startSample + i, value);
            }
        }
    }

    int numChannels = 2;
    int64 length = kSourceLength;
    std::vector<std::vector<float>> pcm;

    std::atomic<int64> position { 0 };
    std::atomic<bool> armed { true };
    std::atomic<int> gatedCalls { 0 };
    std::atomic<int> totalCalls { 0 };
    int64 gatedStart = -1;

    Range<int64> gateRange { 0, 2048 };
    WaitableEvent entered { false };
    WaitableEvent release { false };
};

// ------------------------------------------------------------------------------
// Small PCM helpers.
// ------------------------------------------------------------------------------

static double maxAbsDifference (const std::vector<float>& a,
                                const std::vector<float>& b,
                                size_t count)
{
    double worst = 0.0;

    for (size_t i = 0; i < count && i < a.size() && i < b.size(); ++i)
        worst = jmax (worst, static_cast<double> (std::abs (a[i] - b[i])));

    return worst;
}

static void renderChunkToVectors (AudioTransportSource& transport,
                                  int channels,
                                  int numSamples,
                                  std::vector<std::vector<float>>& output)
{
    AudioBuffer<float> buffer (channels, numSamples);
    buffer.clear();

    transport.getNextAudioBlock (AudioSourceChannelInfo (&buffer, 0, numSamples));

    for (int c = 0; c < channels; ++c)
    {
        const float* pointer = buffer.getReadPointer (c);
        output[static_cast<size_t> (c)].insert (output[static_cast<size_t> (c)].end(),
                                                pointer, pointer + numSamples);
    }
}

// q = last positioned source start (0 in these scenarios) + delivered device
// frames * sourceRate / deviceRate. The contract asks for edits at
// ceil(q) + 2 or later; compute that minimum boundary.
static int64 minimumEditStart (int prefixDeviceFrames, int sourceRate, int deviceRate)
{
    const double q = static_cast<double> (prefixDeviceFrames)
                   * static_cast<double> (sourceRate)
                   / static_cast<double> (deviceRate);

    return static_cast<int64> (std::ceil (q - 1.0e-9)) + 2;
}

// ------------------------------------------------------------------------------
// Full transport-chain scenario runner used by the resampling/continuity cases.
// ------------------------------------------------------------------------------

struct ScenarioConfig
{
    int sourceRate = 44100;        // 0 means no resampling correction
    int deviceRate = 44100;
    int channels = 2;
    int sourceLength = kSourceLength;
    std::vector<int> chunks;       // callback block sizes in order
    int prefixChunks = 0;          // leading chunks rendered before the edit
    int64 editStart = -1;          // -1 = no edit at all
    int editLength = 128;
    int editVariant = 0;
    bool liveNotification = true;  // true: rewrite+notify at boundary; false: pre-edited reference
    bool doubleEdit = false;       // live: two writes/notifies to the same range
    bool probeEmptyNotifies = false;
};

struct ScenarioResult
{
    std::vector<std::vector<float>> output;
    bool refreshOk = true;
};

static ScenarioResult runTransportScenario (const ScenarioConfig& config)
{
    ScenarioResult result;
    result.output.resize (static_cast<size_t> (config.channels));

    TimeSliceThread thread ("task-test-prefetch");
    thread.startThread();

    PatternSource source (config.channels, config.sourceLength);

    if (! config.liveNotification && config.editStart >= 0)
    {
        source.applyEdit (Range<int64> (config.editStart,
                                        config.editStart + config.editLength),
                          config.editVariant);
    }

    AudioTransportSource transport;
    transport.setSource (&source,
                         kReadAheadBufferSize,
                         &thread,
                         static_cast<double> (config.sourceRate),
                         config.channels);
    transport.prepareToPlay (256, static_cast<double> (config.deviceRate));
    transport.start();

    for (int k = 0; k < static_cast<int> (config.chunks.size()); ++k)
    {
        if (k == config.prefixChunks)
        {
            if (config.probeEmptyNotifies)
            {
                transport.notifySourceChanged (Range<int64> ());
                transport.notifySourceChanged (Range<int64> (config.sourceLength + 100,
                                                              config.sourceLength + 200));
            }

            if (config.liveNotification && config.editStart >= 0)
            {
                const Range<int64> editRange (config.editStart,
                                               config.editStart + config.editLength);

                source.applyEdit (editRange, 0);
                transport.notifySourceChanged (editRange);
                result.refreshOk = transport.waitForSourceChangedRefresh (10000)
                                    && result.refreshOk;

                if (config.doubleEdit)
                {
                    source.applyEdit (editRange, 1);
                    transport.notifySourceChanged (editRange);
                    result.refreshOk = transport.waitForSourceChangedRefresh (10000)
                                        && result.refreshOk;
                }
            }
        }

        renderChunkToVectors (transport, config.channels, config.chunks[k], result.output);
    }

    transport.setSource (nullptr);
    thread.stopThread (5000);

    return result;
}

// Render a PatternSource directly (no transport, no buffering) with the same
// chunk schedule, after applying the given channel edits. This is the
// independent "direct source" reference.
static std::vector<std::vector<float>> renderDirectReference (
    int channels, int64 length, const std::vector<int>& chunks,
    const std::vector<std::pair<int, Range<int64>>>& channelEdits,
    int editVariant)
{
    PatternSource source (channels, length);

    for (const auto& edit : channelEdits)
        source.applyChannelEdit (edit.first, edit.second, editVariant);

    std::vector<std::vector<float>> output (static_cast<size_t> (channels));

    for (int numSamples : chunks)
    {
        AudioBuffer<float> buffer (channels, numSamples);
        buffer.clear();
        source.getNextAudioBlock (AudioSourceChannelInfo (&buffer, 0, numSamples));

        for (int c = 0; c < channels; ++c)
        {
            const float* pointer = buffer.getReadPointer (c);
            output[static_cast<size_t> (c)].insert (output[static_cast<size_t> (c)].end(),
                                                    pointer, pointer + numSamples);
        }
    }

    return output;
}

static size_t totalFrames (const std::vector<std::vector<float>>& output)
{
    return output.empty() ? 0 : output[0].size();
}

static size_t scheduleSize (const std::vector<int>& schedule)
{
    size_t total = 0;
    for (int numSamples : schedule)
        total += static_cast<size_t> (numSamples);
    return total;
}

// ==============================================================================
// GROUP prefetch
// ==============================================================================

// Reproduce the exact race: the background reader is blocked inside an old read
// that already copied the pre-edit snapshot into the ring when
// notifySourceChanged() is called. The notification must return, the stale
// publication must not win, and the following PCM must be the new content.
static int case_prefetch_barrier_inflight_old_read()
{
    const int channels = 2;
    const Range<int64> editRange (128, 192);

    BarrierSource source (channels);
    TimeSliceThread thread ("task-barrier-race");
    thread.startThread();

    BufferingAudioSource buffer (&source, thread, false,
                                kReadAheadBufferSize, channels, false);
    buffer.prepareToPlay (64, 44100.0);

    // Wait until the prefetch thread is inside the gated old read.
    TASK_CHECK (source.entered.wait (10000.0));
    TASK_CHECK (source.gatedCalls.load() == 1);
    TASK_CHECK (source.gatedStart == 0);

    // Rewrite the future interval while the old read is still in flight.
    source.setEdit (editRange, -0.5f);

    // The notification must return even though the read-ahead thread holds the
    // buffer's callback lock inside the gated source call. The invalidation is
    // recorded immediately, while the old read is still blocked in flight.
    buffer.notifySourceChanged (editRange);
    TASK_CHECK (buffer.hasPendingSourceChanges());

    // Release the old read; it finishes and publishes its (old) chunk. The
    // dirty-range mechanism must reject that span for playback and trigger a
    // fresh read of [128,192).
    source.release.signal();

    TASK_CHECK (buffer.waitForSourceChangedRefresh (10000));
    TASK_CHECK (! buffer.hasPendingSourceChanges());

    AudioBuffer<float> output (channels, 256);
    output.clear();
    buffer.getNextAudioBlock (AudioSourceChannelInfo (&output, 0, 256));

    // Independent direct reference with the final content.
    BarrierSource direct (channels);
    direct.disarm();
    direct.setEdit (editRange, -0.5f);
    AudioBuffer<float> reference (channels, 256);
    reference.clear();
    direct.getNextAudioBlock (AudioSourceChannelInfo (&reference, 0, 256));

    double worstExpected = 0.0;
    double worstVsDirect = 0.0;

    for (int c = 0; c < channels; ++c)
    {
        for (int i = 0; i < 256; ++i)
        {
            const float expected = (i >= 128 && i < 192) ? -0.5f : 0.25f;
            worstExpected = jmax (worstExpected,
                                  static_cast<double> (std::abs (output.getSample (c, i) - expected)));
            worstVsDirect = jmax (worstVsDirect,
                                  static_cast<double> (std::abs (output.getSample (c, i)
                                                                 - reference.getSample (c, i))));
        }
    }

    std::printf ("CASE_DIAG prefetch/barrier worstExpected=%.3e worstVsDirect=%.3e "
                 "gated=%d totalSourceCalls=%d\n",
                 worstExpected, worstVsDirect,
                 source.gatedCalls.load(), source.totalCalls.load());

    TASK_CHECK (worstExpected <= kExactCopyTolerance);
    TASK_CHECK (worstVsDirect <= 1.0e-7);

    // Boundary spot checks on both channels (the barrier source applies the
    // same edit to the stereo pair); edited and untouched frames must differ.
    TASK_CHECK (std::abs (output.getSample (0, 128) - (-0.5f)) <= kExactCopyTolerance);
    TASK_CHECK (std::abs (output.getSample (1, 191) - (-0.5f)) <= kExactCopyTolerance);
    TASK_CHECK (std::abs (output.getSample (0, 127) - 0.25f) <= kExactCopyTolerance);
    TASK_CHECK (std::abs (output.getSample (1, 192) - 0.25f) <= kExactCopyTolerance);

    buffer.releaseResources();
    thread.stopThread (5000);
    return 0;
}

// Compare the prefetched path against a direct source rendering for an
// asymmetric stereo edit (different ranges and content per channel), driven
// with different callback chunk sizes.
static int case_prefetch_direct_vs_prefetch_asymmetric_stereo()
{
    const int channels = 2;
    const int64 length = kSourceLength;

    const Range<int64> editChannel0 (300, 420);
    const Range<int64> editChannel1 (260, 380);
    const Range<int64> notifyUnion (260, 420);

    // First four 64-frame chunks deliver the 256-frame prefix (q = 256); the
    // union start 260 is exactly ceil(256) + 4, inside the contract.
    const std::vector<int> schedule = { 64, 64, 64, 64, 128, 64, 128, 256, 128, 128, 64 };
    const int prefixChunks = 4;

    PatternSource source (channels, length);
    TimeSliceThread thread ("task-stereo-prefetch");
    thread.startThread();

    BufferingAudioSource buffer (&source, thread, false,
                                kReadAheadBufferSize, channels, true);
    buffer.prepareToPlay (64, 44100.0);

    std::vector<std::vector<float>> buffered (static_cast<size_t> (channels));

    auto renderBufferedChunk = [&] (int numSamples)
    {
        AudioBuffer<float> chunk (channels, numSamples);
        chunk.clear();
        buffer.getNextAudioBlock (AudioSourceChannelInfo (&chunk, 0, numSamples));

        for (int c = 0; c < channels; ++c)
        {
            const float* p = chunk.getReadPointer (c);
            buffered[static_cast<size_t> (c)].insert (buffered[static_cast<size_t> (c)].end(),
                                                      p, p + numSamples);
        }
    };

    for (int k = 0; k < prefixChunks; ++k)
        renderBufferedChunk (schedule[static_cast<size_t> (k)]);

    // Asymmetric per-channel rewrite of the not-yet-played future.
    source.applyChannelEdit (0, editChannel0, 0);
    source.applyChannelEdit (1, editChannel1, 0);
    buffer.notifySourceChanged (notifyUnion);
    TASK_CHECK (buffer.waitForSourceChangedRefresh (10000));

    for (int k = prefixChunks; k < static_cast<int> (schedule.size()); ++k)
        renderBufferedChunk (schedule[static_cast<size_t> (k)]);

    const std::vector<std::pair<int, Range<int64>>> directEdits = {
        { 0, editChannel0 }, { 1, editChannel1 }
    };
    const auto direct = renderDirectReference (channels, length, schedule, directEdits, 0);

    TASK_CHECK (totalFrames (buffered) == static_cast<size_t> (1152));
    TASK_CHECK (totalFrames (direct) == static_cast<size_t> (1152));

    double worst = 0.0;
    for (int c = 0; c < channels; ++c)
        worst = jmax (worst, maxAbsDifference (buffered[static_cast<size_t> (c)],
                                              direct[static_cast<size_t> (c)], 1152));

    std::printf ("CASE_DIAG prefetch/asymmetric-stereo worstVsDirect=%.3e\n", worst);
    TASK_CHECK (worst <= kExactCopyTolerance);

    // Channel-specific content must appear on the right channel/range.
    TASK_CHECK (std::abs (buffered[0][350] - replacementSample (0, 350, 0)) <= kExactCopyTolerance);
    TASK_CHECK (std::abs (buffered[1][320] - replacementSample (1, 320, 0)) <= kExactCopyTolerance);
    // Channel 0's edit starts at 300: frame 280 on ch0 is unchanged; channel 1
    // was edited from 260 so frame 280 on ch1 is new.
    TASK_CHECK (std::abs (buffered[0][280] - originalSample (0, 280)) <= kExactCopyTolerance);
    TASK_CHECK (std::abs (buffered[1][280] - replacementSample (1, 280, 0)) <= kExactCopyTolerance);

    buffer.releaseResources();
    thread.stopThread (5000);
    return 0;
}

// Two consecutive rewrites of the same not-yet-played interval: the final
// content must win, with each refresh synchronised through signals/events.
static int case_prefetch_two_consecutive_edits_last_wins()
{
    const int channels = 1;
    const int64 length = kSourceLength;
    const Range<int64> editRange (130, 258);   // prefix is one 128-frame chunk -> q = 128

    const std::vector<int> schedule = { 128, 64, 64, 256, 128, 128 };
    const int prefixChunks = 1;

    PatternSource source (channels, length);
    TimeSliceThread thread ("task-double-edit");
    thread.startThread();

    BufferingAudioSource buffer (&source, thread, false,
                                kReadAheadBufferSize, channels, true);
    buffer.prepareToPlay (64, 44100.0);

    std::vector<std::vector<float>> buffered (static_cast<size_t> (channels));

    auto renderBufferedChunk = [&] (int n)
    {
        AudioBuffer<float> chunk (channels, n);
        chunk.clear();
        buffer.getNextAudioBlock (AudioSourceChannelInfo (&chunk, 0, n));
        const float* p = chunk.getReadPointer (0);
        buffered[0].insert (buffered[0].end(), p, p + n);
    };

    renderBufferedChunk (schedule[0]);

    source.applyEdit (editRange, 0);
    buffer.notifySourceChanged (editRange);
    TASK_CHECK (buffer.waitForSourceChangedRefresh (10000));

    source.applyEdit (editRange, 1);
    buffer.notifySourceChanged (editRange);
    TASK_CHECK (buffer.waitForSourceChangedRefresh (10000));

    for (int k = prefixChunks; k < static_cast<int> (schedule.size()); ++k)
        renderBufferedChunk (schedule[static_cast<size_t> (k)]);

    const std::vector<std::pair<int, Range<int64>>> finalEdits = { { 0, editRange } };
    const auto direct = renderDirectReference (channels, length, schedule, finalEdits, 1);

    TASK_CHECK (totalFrames (buffered) == static_cast<size_t> (768));
    TASK_CHECK (totalFrames (direct) == static_cast<size_t> (768));

    const double worst = maxAbsDifference (buffered[0], direct[0], 768);
    std::printf ("CASE_DIAG prefetch/two-edits worstVsFinalDirect=%.3e\n", worst);
    TASK_CHECK (worst <= kExactCopyTolerance);

    // A sample inside the edited span must equal the SECOND replacement.
    TASK_CHECK (std::abs (buffered[0][200] - replacementSample (0, 200, 1)) <= kExactCopyTolerance);
    TASK_CHECK (std::abs (buffered[0][200] - replacementSample (0, 200, 0)) > 1.0e-3f);

    buffer.releaseResources();
    thread.stopThread (5000);
    return 0;
}

// ==============================================================================
// GROUP resampling
// ==============================================================================

// Compare the live notify path against a reference pipeline whose source was
// already replaced before playback, for a given source/device rate ratio and
// chunk schedule. Checks the unchanged prefix against an unedited reference
// and the post-notify PCM against the pre-edited reference within 2e-5.
static int runResamplingReferenceCase (const char* caseLabel,
                                       int sourceRate,
                                       int deviceRate,
                                       const std::vector<int>& schedule,
                                       int prefixChunks)
{
    const int channels = 2;
    int prefixDeviceFrames = 0;

    for (int k = 0; k < prefixChunks; ++k)
        prefixDeviceFrames += schedule[static_cast<size_t> (k)];

    const int64 editStart = minimumEditStart (prefixDeviceFrames, sourceRate, deviceRate);
    const int editLength = 128;
    const Range<int64> editRange (editStart, editStart + editLength);

    ScenarioConfig live;
    live.sourceRate = sourceRate;
    live.deviceRate = deviceRate;
    live.channels = channels;
    live.chunks = schedule;
    live.prefixChunks = prefixChunks;
    live.editStart = editStart;
    live.editLength = editLength;
    live.editVariant = 0;
    live.liveNotification = true;

    ScenarioConfig editedReference = live;
    editedReference.liveNotification = false;

    ScenarioConfig originalReference = live;
    originalReference.editStart = -1;
    originalReference.liveNotification = false;

    const ScenarioResult liveResult = runTransportScenario (live);
    const ScenarioResult editedResult = runTransportScenario (editedReference);
    const ScenarioResult originalResult = runTransportScenario (originalReference);

    TASK_CHECK (liveResult.refreshOk);

    const size_t totalDeviceFrames = totalFrames (liveResult.output);
    TASK_CHECK (totalDeviceFrames == scheduleSize (schedule));

    double prefixError = 0.0;
    double postError = 0.0;

    for (int c = 0; c < channels; ++c)
    {
        for (size_t i = 0; i < static_cast<size_t> (prefixDeviceFrames); ++i)
        {
            const double d = std::abs (liveResult.output[static_cast<size_t> (c)][i]
                                       - originalResult.output[static_cast<size_t> (c)][i]);
            prefixError = jmax (prefixError, d);
        }

        for (size_t i = static_cast<size_t> (prefixDeviceFrames); i < totalDeviceFrames; ++i)
        {
            postError = jmax (postError,
                              static_cast<double> (std::abs (liveResult.output[static_cast<size_t> (c)][i]
                                                             - editedResult.output[static_cast<size_t> (c)][i])));
        }
    }

    std::printf ("CASE_DIAG resampling/%s src=%d dev=%d edit=[%lld,%lld) "
                 "prefixErr=%.3e postErr=%.3e tol=%.0e\n",
                 caseLabel, sourceRate, deviceRate,
                 static_cast<long long> (editStart),
                 static_cast<long long> (editStart + editLength),
                 prefixError, postError, static_cast<double> (kReferenceTolerance));

    TASK_CHECK (prefixError <= 1.0e-6f);
    TASK_CHECK (postError <= kReferenceTolerance);

    // The notified interval really changed the output somewhere after the
    // boundary (guard against a no-op implementation passing by coincidence).
    double changedSignal = 0.0;
    for (int c = 0; c < channels; ++c)
        for (size_t i = static_cast<size_t> (prefixDeviceFrames); i < totalDeviceFrames; ++i)
            changedSignal = jmax (changedSignal,
                                  static_cast<double> (std::abs (liveResult.output[c][i]
                                                                 - originalResult.output[c][i])));
    TASK_CHECK (changedSignal > 1.0e-3);

    return 0;
}

static int case_resampling_ratio_3_over_2_prefilter()
{
    // source/device = 48000/32000 = 3/2: the ResamplingAudioSource applies the
    // anti-alias low-pass to the INPUT (pre-filter) before linear interpolation.
    const std::vector<int> schedule = { 64, 64, 64, 128, 128, 256, 128, 128, 64 };
    return runResamplingReferenceCase ("3over2-prefilter", 48000, 32000, schedule, 1);
}

static int case_resampling_ratio_2_over_3_output_filter()
{
    // source/device = 32000/48000 = 2/3: up-sampling, the low-pass is applied
    // to the OUTPUT after interpolation.
    const std::vector<int> schedule = { 64, 64, 64, 128, 128, 256, 128, 128, 64 };
    return runResamplingReferenceCase ("2over3-outputfilter", 32000, 48000, schedule, 1);
}

// Different callback chunking must not change the continuous sample stream:
// run the same scenario with a uniform and a fragmented schedule (same prefix
// frame count and same total) and compare the live outputs with each other and
// with the fragmented schedule's own pre-edited reference, for both ratios.
static int case_resampling_chunk_sizes_invariant()
{
    const std::vector<int> uniform = { 64, 64, 64, 64, 128, 128, 256, 128, 128 };
    // Prefix: 37 + 27 = 64 (same D as the uniform prefix chunk of 64).
    const std::vector<int> fragmented = { 37, 27, 96, 96, 192, 192, 256, 128 };

    TASK_CHECK (scheduleSize (uniform) == 1024);
    TASK_CHECK (scheduleSize (fragmented) == 1024);

    const int ratios[2][2] = { { 48000, 32000 }, { 32000, 48000 } };

    for (const auto& ratio : ratios)
    {
        const int sourceRate = ratio[0];
        const int deviceRate = ratio[1];
        const int64 editStart = minimumEditStart (64, sourceRate, deviceRate);
        const Range<int64> editRange (editStart, editStart + 128);

        ScenarioConfig uniformLive;
        uniformLive.sourceRate = sourceRate;
        uniformLive.deviceRate = deviceRate;
        uniformLive.channels = 2;
        uniformLive.chunks = uniform;
        uniformLive.prefixChunks = 1;
        uniformLive.editStart = editStart;

        ScenarioConfig fragmentedLive;
        fragmentedLive.sourceRate = sourceRate;
        fragmentedLive.deviceRate = deviceRate;
        fragmentedLive.channels = 2;
        fragmentedLive.chunks = fragmented;
        fragmentedLive.prefixChunks = 2;
        fragmentedLive.editStart = editStart;

        ScenarioConfig fragmentedReference = fragmentedLive;
        fragmentedReference.liveNotification = false;

        const ScenarioResult a = runTransportScenario (uniformLive);
        const ScenarioResult b = runTransportScenario (fragmentedLive);
        const ScenarioResult ref = runTransportScenario (fragmentedReference);

        TASK_CHECK (a.refreshOk && b.refreshOk);
        TASK_CHECK (totalFrames (a.output) == 1024);
        TASK_CHECK (totalFrames (b.output) == 1024);
        TASK_CHECK (totalFrames (ref.output) == 1024);

        double chunkError = 0.0;
        double refError = 0.0;

        for (int c = 0; c < 2; ++c)
        {
            chunkError = jmax (chunkError,
                               maxAbsDifference (a.output[c], b.output[c], 1024));

            for (size_t i = 64; i < 1024; ++i)
                refError = jmax (refError,
                                static_cast<double> (std::abs (b.output[c][i] - ref.output[c][i])));
        }

        std::printf ("CASE_DIAG resampling/chunk-invariance src=%d dev=%d "
                     "chunkingErr=%.3e fragmentedRefPostErr=%.3e\n",
                     sourceRate, deviceRate, chunkError, refError);

        TASK_CHECK (chunkError <= kReferenceTolerance);
        TASK_CHECK (refError <= kReferenceTolerance);
    }

    return 0;
}

// ==============================================================================
// GROUP continuity
// ==============================================================================

// Long mono stream at ratio 1 with small varied chunks: the notify must produce
// exactly the continuous pre-edited stream (no skip, no repeat, no gap).
static int case_continuity_stream_no_skip_no_repeat()
{
    const int channels = 1;
    const int prefixDeviceFrames = 128;
    const int64 editStart = minimumEditStart (prefixDeviceFrames, 44100, 44100);
    const int editLength = 200;

    std::vector<int> schedule = { 64, 64 };
    int remaining = 2048 - prefixDeviceFrames;
    const int sizes[] = { 16, 32, 64, 128, 16, 48, 24, 96 };
    size_t sizeIndex = 0;

    while (remaining > 0)
    {
        int n = sizes[sizeIndex % (sizeof (sizes) / sizeof (sizes[0]))];
        ++sizeIndex;
        n = jmin (n, remaining);
        schedule.push_back (n);
        remaining -= n;
    }

    ScenarioConfig live;
    live.sourceRate = 0;                 // pure transport + buffering, no resampler
    live.deviceRate = 44100;
    live.channels = channels;
    live.chunks = schedule;
    live.prefixChunks = 2;
    live.editStart = editStart;
    live.editLength = editLength;

    ScenarioConfig reference = live;
    reference.liveNotification = false;

    const ScenarioResult liveResult = runTransportScenario (live);
    const ScenarioResult referenceResult = runTransportScenario (reference);

    TASK_CHECK (liveResult.refreshOk);
    TASK_CHECK (totalFrames (liveResult.output) == 2048);
    TASK_CHECK (totalFrames (referenceResult.output) == 2048);

    const double worst = maxAbsDifference (liveResult.output[0], referenceResult.output[0], 2048);
    std::printf ("CASE_DIAG continuity/stream worstVsPreEditedReference=%.3e editStart=%lld\n",
                 worst, static_cast<long long> (editStart));
    TASK_CHECK (worst <= kExactCopyTolerance);

    // Frame accounting: every requested frame is present exactly once and the
    // edited span carries the new content at its centre.
    TASK_CHECK (std::abs (liveResult.output[0][static_cast<size_t> (editStart + 100)]
                          - replacementSample (0, editStart + 100, 0)) <= kExactCopyTolerance);

    return 0;
}

// Empty / out-of-range notifications must be no-ops; a stream with the probes
// must be bit-for-bit the same as a stream with no notification at all.
static int case_continuity_empty_and_out_of_range_notify()
{
    const int channels = 1;
    const std::vector<int> schedule = { 64, 64, 128, 32, 256, 64, 128 };

    ScenarioConfig probed;
    probed.sourceRate = 0;
    probed.deviceRate = 44100;
    probed.channels = channels;
    probed.chunks = schedule;
    probed.prefixChunks = 2;
    probed.editStart = -1;
    probed.probeEmptyNotifies = true;

    ScenarioConfig plain = probed;
    plain.probeEmptyNotifies = false;

    const ScenarioResult probedResult = runTransportScenario (probed);
    const ScenarioResult plainResult = runTransportScenario (plain);

    TASK_CHECK (probedResult.refreshOk);
    TASK_CHECK (totalFrames (probedResult.output) == scheduleSize (schedule));

    const double worst = maxAbsDifference (probedResult.output[0], plainResult.output[0],
                                            scheduleSize (schedule));
    std::printf ("CASE_DIAG continuity/empty-notify worstVsPlain=%.3e\n", worst);
    TASK_CHECK (worst == 0.0);

    return 0;
}

// Explicit positioning must keep working after the new code paths: seek far
// ahead (outside the initial prefetch window), wait for the block to be ready,
// and verify the PCM at the sought position; then seek back to zero.
static int case_continuity_explicit_seek_still_works()
{
    const int channels = 1;
    PatternSource source (channels, kSourceLength);
    TimeSliceThread thread ("task-seek");
    thread.startThread();

    AudioTransportSource transport;
    transport.setSource (&source, kReadAheadBufferSize, &thread, 0.0, channels);
    transport.prepareToPlay (64, 44100.0);
    transport.start();

    // A normal prefix block first.
    AudioBuffer<float> prefix (channels, 64);
    prefix.clear();
    transport.getNextAudioBlock (AudioSourceChannelInfo (&prefix, 0, 64));
    TASK_CHECK (std::abs (prefix.getSample (0, 0) - originalSample (0, 0)) <= kExactCopyTolerance);

    const int64 seekFrame = 6000;
    transport.setNextReadPosition (seekFrame);

    AudioBuffer<float> sought (channels, 64);
    sought.clear();
    AudioSourceChannelInfo soughtInfo (&sought, 0, 64);
    TASK_CHECK (transport.waitForNextAudioBlockReady (soughtInfo, 10000));
    transport.getNextAudioBlock (soughtInfo);

    double seekError = 0.0;
    for (int i = 0; i < 64; ++i)
        seekError = jmax (seekError,
                          static_cast<double> (std::abs (sought.getSample (0, i)
                                                         - originalSample (0, seekFrame + i))));
    std::printf ("CASE_DIAG continuity/seek-to-%lld error=%.3e\n",
                 static_cast<long long> (seekFrame), seekError);
    TASK_CHECK (seekError <= kExactCopyTolerance);

    // Seek back to the start and verify the beginning again.
    transport.setNextReadPosition (0);
    AudioBuffer<float> back (channels, 64);
    back.clear();
    AudioSourceChannelInfo backInfo (&back, 0, 64);
    TASK_CHECK (transport.waitForNextAudioBlockReady (backInfo, 10000));
    transport.getNextAudioBlock (backInfo);

    double backError = 0.0;
    for (int i = 0; i < 64; ++i)
        backError = jmax (backError,
                          static_cast<double> (std::abs (back.getSample (0, i)
                                                         - originalSample (0, i))));
    std::printf ("CASE_DIAG continuity/seek-back-to-0 error=%.3e\n", backError);
    TASK_CHECK (backError <= kExactCopyTolerance);

    transport.setSource (nullptr);
    thread.stopThread (5000);
    return 0;
}

// No-notify playback of a exact ramp must be sample-perfect; stop()/the fade
// block and restart must resume from the advanced position without skipping or
// repeating.
static int case_continuity_pause_resume_and_no_notify()
{
    const int channels = 1;

    struct RampSource final : PositionableAudioSource
    {
        int64 length = kSourceLength;
        std::atomic<int64> position { 0 };

        void prepareToPlay (int, double) override {}
        void releaseResources() override {}
        void setNextReadPosition (int64 p) override { position.store (p); }
        int64 getNextReadPosition() const override { return position.load(); }
        int64 getTotalLength() const override { return length; }
        bool isLooping() const override { return false; }

        void getNextAudioBlock (const AudioSourceChannelInfo& info) override
        {
            const int64 start = position.load();

            for (int i = 0; i < info.numSamples; ++i)
            {
                const int64 frame = start + i;
                const float value = (frame >= 0 && frame < length)
                                        ? static_cast<float> (frame) * 0.001f
                                        : 0.0f;

                for (int c = 0; c < info.buffer->getNumChannels(); ++c)
                    info.buffer->setSample (c, info.startSample + i, value);
            }

            position.store (start + info.numSamples);
        }
    };

    RampSource source;
    TimeSliceThread thread ("task-pause");
    thread.startThread();

    AudioTransportSource transport;
    transport.setSource (&source, kReadAheadBufferSize, &thread, 0.0, channels);
    transport.prepareToPlay (64, 44100.0);
    transport.start();

    // No-notify normal playback: exact ramp at the start.
    AudioBuffer<float> first (channels, 64);
    first.clear();
    transport.getNextAudioBlock (AudioSourceChannelInfo (&first, 0, 64));
    double firstError = 0.0;
    for (int i = 0; i < 64; ++i)
        firstError = jmax (firstError,
                           static_cast<double> (std::abs (first.getSample (0, i) - static_cast<float> (i) * 0.001f)));
    TASK_CHECK (firstError <= kExactCopyTolerance);

    // One more block so the transport position is at 128.
    AudioBuffer<float> beforePause (channels, 64);
    beforePause.clear();
    transport.getNextAudioBlock (AudioSourceChannelInfo (&beforePause, 0, 64));

    // stop() waits for the post-stop callback state; in this manual driver the
    // next callback performs the documented fade-out and completes the stop.
    transport.stop();
    TASK_CHECK (! transport.isPlaying());

    AudioBuffer<float> fade (channels, 64);
    fade.clear();
    transport.getNextAudioBlock (AudioSourceChannelInfo (&fade, 0, 64));

    // Fade starts at gain 1 on the first sample (source frame 128 -> 0.128).
    TASK_CHECK (std::abs (fade.getSample (0, 0) - 0.128f) < 2.0e-3f);
    // The last sample is ramped to (near) zero.
    TASK_CHECK (std::abs (fade.getSample (0, 63)) < 0.02f);

    // Resume: the next block must continue at frame 192 (three 64-frame blocks
    // have been delivered: 0, 64, 128).
    transport.start();
    TASK_CHECK (transport.isPlaying());

    AudioBuffer<float> resumed (channels, 64);
    resumed.clear();
    transport.getNextAudioBlock (AudioSourceChannelInfo (&resumed, 0, 64));

    double resumeError = 0.0;
    for (int i = 0; i < 64; ++i)
        resumeError = jmax (resumeError,
                            static_cast<double> (std::abs (resumed.getSample (0, i)
                                                           - static_cast<float> (192 + i) * 0.001f)));
    std::printf ("CASE_DIAG continuity/pause-resume resumeError=%.3e fadeLast=%.4f\n",
                 resumeError, fade.getSample (0, 63));
    TASK_CHECK (resumeError <= kExactCopyTolerance);

    transport.setSource (nullptr);
    thread.stopThread (5000);
    return 0;
}

} // namespace

// ------------------------------------------------------------------------------
// Case registry consumed by task_support/driver.c.
// ------------------------------------------------------------------------------

const struct task_case task_cases[] = {
    { "prefetch",   "barrier_inflight_old_read",                 case_prefetch_barrier_inflight_old_read },
    { "prefetch",   "direct_vs_prefetch_asymmetric_stereo",      case_prefetch_direct_vs_prefetch_asymmetric_stereo },
    { "prefetch",   "two_consecutive_edits_last_wins",           case_prefetch_two_consecutive_edits_last_wins },

    { "resampling", "ratio_3_over_2_prefilter_reference",        case_resampling_ratio_3_over_2_prefilter },
    { "resampling", "ratio_2_over_3_output_filter_reference",    case_resampling_ratio_2_over_3_output_filter },
    { "resampling", "chunk_sizes_invariant",                     case_resampling_chunk_sizes_invariant },

    { "continuity", "stream_no_skip_no_repeat",                  case_continuity_stream_no_skip_no_repeat },
    { "continuity", "empty_and_out_of_range_notify",             case_continuity_empty_and_out_of_range_notify },
    { "continuity", "explicit_seek_still_works",                 case_continuity_explicit_seek_still_works },
    { "continuity", "pause_resume_and_no_notify",                case_continuity_pause_resume_and_no_notify },
};

const size_t task_case_count = sizeof (task_cases) / sizeof (task_cases[0]);
