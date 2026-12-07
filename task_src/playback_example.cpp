// ==============================================================================
//
//  task_src/playback_example.cpp
//
//  A device-free demonstration of AudioTransportSource::notifySourceChanged().
//
//  It builds the real JUCE chain
//
//      AudioTransportSource -> ResamplingAudioSource (48000 -> 32000, 3/2)
//                            -> BufferingAudioSource (4096 frames, background)
//                            -> editable in-memory stereo source
//
//  renders a short prefix, rewrites a future source interval in place, calls
//  notifySourceChanged() and keeps rendering. It then compares the result with
//  an independent reference chain whose source was edited before playback
//  started, using the same chunk schedule, and prints the maximum sample
//  error. No audio device is opened: all output is rendered into AudioBuffer.
//
//  The main() is guarded by TASK_BUILD_PLAYBACK_EXAMPLE because
//  task_support/build.sh compiles every task_src/*.cpp and links the resulting
//  object into the baseline/target harness binaries (which already provide
//  their own main). Build and run this example with:
//
//      bash task_support/run_example.sh
//
//  or manually (after `bash task_support/build.sh baseline`):
//
//      c++ -std=c++17 -O0 -DNDEBUG \
//          -DJUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1 -DJUCE_STANDALONE_APPLICATION=1 \
//          -DJUCE_USE_CURL=0 -DJUCE_WEB_BROWSER=0 -DTASK_BUILD_PLAYBACK_EXAMPLE \
//          -I. -Imodules -pthread \
//          task_src/playback_example.cpp \
//          .task-build/juce_core.o .task-build/juce_events.o \
//          .task-build/juce_audio_basics.o .task-build/transport.o \
//          -framework Cocoa -framework Foundation -framework IOKit \
//          -framework Security -framework Accelerate \
//          -o .task-build/playback_example
//      .task-build/playback_example
//
//  C++17.
//
// ==============================================================================

#include <juce_audio_devices/juce_audio_devices.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#ifdef TASK_BUILD_PLAYBACK_EXAMPLE

namespace
{

using namespace juce;

constexpr int kSourceRate = 48000;
constexpr int kDeviceRate = 32000;          // source/device = 3/2 (pre-filter)
constexpr int kChannels = 2;
constexpr int kLength = 8192;
constexpr int kReadAhead = 4096;
constexpr int kPrefixFrames = 64;           // device frames delivered before the edit
constexpr int kTotalFrames = 1024;          // device frames rendered in total
constexpr int kEditLength = 128;
constexpr float kTolerance = 2.0e-5f;

float sourceSample (int channel, int64 frame)
{
    const double x = static_cast<double> (frame);
    return static_cast<float> (0.30 * std::sin (x * (0.031 + 0.013 * channel) + 1.7 * channel)
                                 + 0.12 * std::sin (x * 0.0091 + 0.6 * channel));
}

float replacementSample (int channel, int64 frame)
{
    const double x = static_cast<double> (frame);
    return static_cast<float> (-0.55 + 0.25 * std::sin (x * 0.107 + 2.1 * channel));
}

// Finite, addressable, non-looping stereo float source with an in-place edit
// method. The caller (this example) performs the rewrite before notifying; the
// source itself is a plain data holder.
struct EditableMemorySource final : PositionableAudioSource
{
    std::vector<std::vector<float>> pcm;
    int64 pos = 0;

    EditableMemorySource()
    {
        pcm.resize (static_cast<size_t> (kChannels));

        for (int c = 0; c < kChannels; ++c)
        {
            pcm[static_cast<size_t> (c)].assign (static_cast<size_t> (kLength), 0.0f);

            for (int64 i = 0; i < kLength; ++i)
                pcm[static_cast<size_t> (c)][static_cast<size_t> (i)] = sourceSample (c, i);
        }
    }

    void prepareToPlay (int, double) override {}
    void releaseResources() override {}
    void setNextReadPosition (int64 p) override { pos = p; }
    int64 getNextReadPosition() const override { return pos; }
    int64 getTotalLength() const override { return kLength; }
    bool isLooping() const override { return false; }

    void rewrite (Range<int64> range)
    {
        for (int c = 0; c < kChannels; ++c)
            for (int64 i = range.getStart(); i < range.getEnd(); ++i)
                pcm[static_cast<size_t> (c)][static_cast<size_t> (i)] = replacementSample (c, i);
    }

    void getNextAudioBlock (const AudioSourceChannelInfo& info) override
    {
        for (int c = 0; c < info.buffer->getNumChannels(); ++c)
        {
            for (int i = 0; i < info.numSamples; ++i)
            {
                const int64 frame = pos + i;
                const float value = (frame >= 0 && frame < kLength)
                                        ? pcm[static_cast<size_t> (jmin (c, kChannels - 1))]
                                             [static_cast<size_t> (frame)]
                                        : 0.0f;
                info.buffer->setSample (c, info.startSample + i, value);
            }
        }

        pos += info.numSamples;
    }
};

// Renders one transport chain with the given chunk schedule. When
// editBeforeStart is true the edit is already in the source before the chain
// is built (reference); otherwise the prefix is rendered first, the source is
// rewritten and notifySourceChanged() is called at the boundary (live).
std::vector<std::vector<float>> renderChain (const std::vector<int>& chunks,
                                             int prefixChunks,
                                             int64 editStart,
                                             bool editBeforeStart,
                                             bool& refreshOk)
{
    refreshOk = true;

    EditableMemorySource source;

    if (editBeforeStart && editStart >= 0)
        source.rewrite (Range<int64> (editStart, editStart + kEditLength));

    TimeSliceThread thread ("playback-example-prefetch");
    thread.startThread();

    AudioTransportSource transport;
    transport.setSource (&source, kReadAhead, &thread,
                         static_cast<double> (kSourceRate), kChannels);
    transport.prepareToPlay (256, static_cast<double> (kDeviceRate));
    transport.start();

    std::vector<std::vector<float>> output (static_cast<size_t> (kChannels));

    for (int k = 0; k < static_cast<int> (chunks.size()); ++k)
    {
        if (k == prefixChunks && ! editBeforeStart && editStart >= 0)
        {
            const Range<int64> editRange (editStart, editStart + kEditLength);

            source.rewrite (editRange);

            // The new API: tell the transport that the future source interval
            // changed. Phase/filter state of the resampler is preserved and the
            // background prefetch's stale reads are invalidated.
            transport.notifySourceChanged (editRange);
            refreshOk = transport.waitForSourceChangedRefresh (10000) && refreshOk;
        }

        AudioBuffer<float> block (kChannels, chunks[static_cast<size_t> (k)]);
        block.clear();
        transport.getNextAudioBlock (AudioSourceChannelInfo (&block, 0, chunks[static_cast<size_t> (k)]));

        for (int c = 0; c < kChannels; ++c)
        {
            const float* p = block.getReadPointer (c);
            output[static_cast<size_t> (c)].insert (output[static_cast<size_t> (c)].end(),
                                                     p, p + chunks[static_cast<size_t> (k)]);
        }
    }

    transport.setSource (nullptr);
    thread.stopThread (5000);

    return output;
}

} // namespace

int main()
{
    ScopedJuceInitialiser_GUI juceInit;

    // Same varied chunking for live and reference; the schedule sums to
    // kTotalFrames, with the first 64 frames as the pre-notification prefix.
    const std::vector<int> chunks = { 64, 64, 64, 128, 128, 256, 128, 128, 64 };
    const int prefixChunks = 1;

    // q = 64 device frames * (48000 / 32000) = 96 source frames; the contract
    // starts the edit at ceil(q) + 2 = 98.
    const int64 editStart = 98;

    std::printf ("playback example: source=%dHz device=%dHz ratio=%.3f edit=[%lld,%lld)\n",
                 kSourceRate, kDeviceRate,
                 static_cast<double> (kSourceRate) / static_cast<double> (kDeviceRate),
                 static_cast<long long> (editStart),
                 static_cast<long long> (editStart + kEditLength));

    bool liveRefreshOk = false;
    bool refRefreshOk = false;
    bool originalRefreshOk = false;

    const auto live = renderChain (chunks, prefixChunks, editStart, false, liveRefreshOk);
    const auto editedReference = renderChain (chunks, prefixChunks, editStart, true, refRefreshOk);
    const auto originalReference = renderChain (chunks, prefixChunks, -1, true, originalRefreshOk);

    if (! (liveRefreshOk && refRefreshOk && originalRefreshOk))
    {
        std::printf ("PLAYBACK_EXAMPLE_FAIL: prefetch refresh did not complete\n");
        return 2;
    }

    const size_t total = live.empty() ? 0 : live[0].size();

    double prefixError = 0.0;
    double postError = 0.0;

    for (int c = 0; c < kChannels; ++c)
    {
        for (size_t i = 0; i < static_cast<size_t> (kPrefixFrames); ++i)
        {
            prefixError = jmax (prefixError,
                                static_cast<double> (std::abs (live[static_cast<size_t> (c)][i]
                                                               - originalReference[static_cast<size_t> (c)][i])));
        }

        for (size_t i = static_cast<size_t> (kPrefixFrames); i < total; ++i)
            postError = jmax (postError,
                              static_cast<double> (std::abs (live[static_cast<size_t> (c)][i]
                                                             - editedReference[static_cast<size_t> (c)][i])));
    }

    const int64 firstEditedOutput = kPrefixFrames; // first post-prefix device frame
    std::printf ("prefix sample ch0[0]=%.6f (unchanged content=%.6f)\n",
                 live[0][0], sourceSample (0, 0));
    std::printf ("post-notify sample ch0[%lld]=%.6f reference=%.6f\n",
                 static_cast<long long> (firstEditedOutput + 2),
                 live[0][static_cast<size_t> (firstEditedOutput + 2)],
                 editedReference[0][static_cast<size_t> (firstEditedOutput + 2)]);
    std::printf ("max prefix error vs unedited reference: %.3e\n", prefixError);
    std::printf ("max post-notify error vs pre-edited reference: %.3e (tol %.0e)\n",
                 postError, static_cast<double> (kTolerance));

    if (total != static_cast<size_t> (kTotalFrames) || prefixError > 1.0e-6f || postError > kTolerance)
    {
        std::printf ("PLAYBACK_EXAMPLE_FAIL: total=%zu prefixErr=%.3e postErr=%.3e\n",
                     total, prefixError, postError);
        return 1;
    }

    std::printf ("PLAYBACK_EXAMPLE_OK frames=%zu prefixErr=%.3e postErr=%.3e\n",
                 total, prefixError, postError);
    return 0;
}

#endif // TASK_BUILD_PLAYBACK_EXAMPLE
