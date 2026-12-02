// Device-free playback example for AudioTransportSource::notifySourceChanged().
//
// This is a standalone C++17 console program (it has its own main(), so it is
// deliberately kept outside task_src/, whose *.cpp files are compiled into the
// task harness binaries that already provide a main()). It drives the real
// JUCE transport -> BufferingAudioSource (background read-ahead) ->
// ResamplingAudioSource chain entirely offline: no audio device is opened.
//
// It shows the intended edit-refresh flow:
//   1. play a short prefix with the original PCM,
//   2. overwrite a *future* source-frame interval in place,
//   3. call AudioTransportSource::notifySourceChanged(Range<int64>),
//      which refreshes the prefetch cache and the resampler's pending window
//      while keeping the fractional phase and filter state,
//   4. keep rendering and compare the continuation against an independent
//      reference that was built with the edited content from the very start.
//
// Build (macOS arm64, same flags as task_support/build.sh) after
// `bash task_support/run.sh baseline` has produced .task-build/*.o:
//
//   c++ -std=c++17 -O2 -DNDEBUG \
//       -DJUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1 -DJUCE_STANDALONE_APPLICATION=1 \
//       -DJUCE_USE_CURL=0 -DJUCE_WEB_BROWSER=0 -I. -Imodules -pthread \
//       task_example/device_free_source_edit.cpp \
//       .task-build/juce_core.o .task-build/juce_events.o \
//       .task-build/juce_audio_basics.o .task-build/transport.o \
//       -framework Cocoa -framework Foundation -framework IOKit \
//       -framework Security -framework Accelerate \
//       -o "$TMPDIR/device_free_source_edit" && "$TMPDIR/device_free_source_edit"
//
// On Linux drop the frameworks and add -ldl -lrt.

#include <juce_audio_devices/juce_audio_devices.h>

#include <cmath>
#include <cstdio>
#include <vector>

using juce::int64;

namespace
{
constexpr double kTolerance = 2.0e-5;

float originalSample (int64 frame)
{
    const double x = static_cast<double> (frame);
    return static_cast<float> (0.35 * std::sin (x * 0.113) + 0.18 * std::sin (x * 0.037));
}

float editedSample (int64 frame)
{
    const double x = static_cast<double> (frame);
    return static_cast<float> (-0.60 + 0.25 * std::sin (x * 0.31) + 0.10 * std::sin (x * 1.37));
}

// Minimal finite, addressable, non-looping mono float source.
struct MemorySource final : juce::PositionableAudioSource
{
    MemorySource (int64 numFrames, bool editedFromStart,
                  juce::Range<int64> editRange)
        : length (numFrames),
          pcm (static_cast<size_t> (numFrames)),
          edit (editRange),
          editedFromStart (editedFromStart)
    {
        for (int64 i = 0; i < length; ++i)
            pcm[static_cast<size_t> (i)] =
                (editedFromStart && edit.contains (i)) ? editedSample (i) : originalSample (i);
    }

    void prepareToPlay (int, double) override {}
    void releaseResources() override {}
    void setNextReadPosition (int64 p) override { position = p; }
    int64 getNextReadPosition() const override { return position; }
    int64 getTotalLength() const override { return length; }
    bool isLooping() const override { return false; }

    void rewriteRange (juce::Range<int64> range)
    {
        edit = range;
        for (int64 i = range.getStart(); i < range.getEnd(); ++i)
            pcm[static_cast<size_t> (i)] = editedSample (i);
    }

    void getNextAudioBlock (const juce::AudioSourceChannelInfo& info) override
    {
        for (int i = 0; i < info.numSamples; ++i)
        {
            const int64 frame = position + i;
            const float value = (frame >= 0 && frame < length) ? pcm[static_cast<size_t> (frame)] : 0.0f;
            info.buffer->setSample (0, info.startSample + i, value);
        }

        position += info.numSamples;
    }

    int64 length;
    std::vector<float> pcm;
    juce::Range<int64> edit;
    bool editedFromStart;
    int64 position = 0;
};

// Renders exactly totalDeviceFrames from a transport pipeline, appending each
// block to out. chunkSchedule is cycled (last block truncated).
void render (juce::AudioTransportSource& transport, int channels, int totalFrames,
             const std::vector<int>& schedule, std::vector<float>& out)
{
    int done = 0;
    std::size_t index = 0;

    while (done < totalFrames)
    {
        int block = schedule.empty() ? totalFrames - done : schedule[index++ % schedule.size()];
        block = juce::jmin (block, totalFrames - done);

        juce::AudioBuffer<float> buffer (channels, block);
        buffer.clear();

        juce::AudioSourceChannelInfo info (&buffer, 0, block);
        transport.getNextAudioBlock (info);

        const float* data = buffer.getReadPointer (0);
        out.insert (out.end(), data, data + block);
        done += block;
    }
}

double maxAbsDifference (const std::vector<float>& a, const std::vector<float>& b,
                         int first, int count)
{
    double result = 0.0;

    for (int i = 0; i < count; ++i)
        result = juce::jmax (result, std::abs (static_cast<double> (a[static_cast<std::size_t> (first + i)])
                                              - static_cast<double> (b[static_cast<std::size_t> (first + i)])));

    return result;
}
} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI juceInitialiser;

    constexpr int64 kLength = 16384;
    constexpr double kDeviceRate = 44100.0;
    constexpr double kSourceRate = 66150.0;   // source/device = 3/2 (pre-filter path)
    constexpr int kPrefixFrames = 128;       // two 64-frame callbacks -> q = 192 source frames
    constexpr int kPostFrames = 1536;
    constexpr int kTotalFrames = kPrefixFrames + kPostFrames;

    // Edit starts at the contract minimum: ceil(q) + 2 with q = 128 * 3/2 = 192.
    const juce::Range<int64> editRange (194, 450);

    // ---- Live pipeline: buffered + resampled, edit delivered by notification ----
    MemorySource liveSource (kLength, false, editRange);
    juce::TimeSliceThread prefetchThread ("example-prefetch");
    prefetchThread.startThread();

    juce::AudioTransportSource live;
    live.setSource (&liveSource, 4096, &prefetchThread, kSourceRate, 1);
    live.prepareToPlay (64, kDeviceRate);
    live.start();

    std::vector<float> liveOutput;
    render (live, 1, kPrefixFrames, { 64 }, liveOutput);

    // Rewrite the not-yet-played future interval and tell the transport. This is
    // the only new call: no setSource/prepare/pause/seek, phase and filters kept.
    liveSource.rewriteRange (editRange);
    live.notifySourceChanged (editRange);

    render (live, 1, kPostFrames, { 64, 128, 37, 256, 64, 100, 51, 192 }, liveOutput);

    live.setSource (nullptr);
    prefetchThread.stopThread (2000);

    // ---- Reference: same start and ratio, edited content present from t=0 ----
    MemorySource referenceSource (kLength, true, editRange);
    juce::AudioTransportSource reference;
    reference.setSource (&referenceSource, 0, nullptr, kSourceRate, 1); // direct
    reference.prepareToPlay (128, kDeviceRate);
    reference.start();

    std::vector<float> referenceOutput;
    render (reference, 1, kTotalFrames, { 256, 128, 64, 192, 33, 96, 320 }, referenceOutput);

    reference.setSource (nullptr);

    const double prefixError = maxAbsDifference (liveOutput, referenceOutput, 0, kPrefixFrames);
    const double continuationError =
        maxAbsDifference (liveOutput, referenceOutput, kPrefixFrames, kPostFrames);

    std::printf ("EXAMPLE prefix_max_err=%.3e continuation_max_err=%.3e tolerance=%.0e\n",
                 prefixError, continuationError, kTolerance);
    std::printf ("EXAMPLE first edited-continuation sample live=%.6f reference=%.6f\n",
                 liveOutput[static_cast<std::size_t> (kPrefixFrames)],
                 referenceOutput[static_cast<std::size_t> (kPrefixFrames)]);

    const bool ok = prefixError <= kTolerance && continuationError <= kTolerance;
    std::printf ("EXAMPLE_%s\n", ok ? "OK" : "FAILED");

    return ok ? 0 : 1;
}
