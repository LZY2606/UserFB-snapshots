// DSPark - Offline delay-aligner contracts.
// Copyright (c) 2026 Cristian Moresi - MIT License

#include "../Analysis/OfflineDelayAligner.h"
#include "../Core/ProcessorTraits.h"
#include "dspark_test.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <random>
#include <vector>

using namespace dspark;
static_assert(!AudioProcessor<OfflineDelayAligner<float>, float>);

namespace
{
using Aligner = OfflineDelayAligner<float>;
using Candidate = Aligner::Candidate;
using WindowCandidates = Aligner::WindowCandidates;

// A repeated struck pattern over a low noise floor.
void addHits(std::vector<float>& signal, int period, std::uint32_t seed)
{
    std::mt19937 rng(seed);
    std::normal_distribution<double> noise(0.0, 0.01);
    for (auto& value : signal) value = static_cast<float>(noise(rng));
    for (int at = 0; at < static_cast<int>(signal.size()); at += period)
        for (int k = 0; k < 500 && at + k < static_cast<int>(signal.size()); ++k)
        {
            const double envelope = std::exp(-k / 70.0);
            signal[static_cast<std::size_t>(at + k)] +=
                static_cast<float>(envelope * 0.5 * std::sin(0.35 * k));
        }
}

// Delay the reference by base + rate * i, linearly interpolated.
std::vector<float> drifted(const std::vector<float>& reference, double base, double rate)
{
    const int n = static_cast<int>(reference.size());
    std::vector<float> out(static_cast<std::size_t>(n), 0.0f);
    for (int i = 0; i < n; ++i)
    {
        const double source = static_cast<double>(i) - (base + rate * static_cast<double>(i));
        const std::int64_t i0 = static_cast<std::int64_t>(std::floor(source));
        const double fraction = source - static_cast<double>(i0);
        if (i0 < 0 || i0 + 1 >= n) continue;
        out[static_cast<std::size_t>(i)] = static_cast<float>(
            (1.0 - fraction) * reference[static_cast<std::size_t>(i0)] +
            fraction * reference[static_cast<std::size_t>(i0 + 1)]);
    }
    return out;
}

Aligner::Options options(int window = 4096, int hop = 2048, double absDelay = 200.0,
                         double drift = 40.0)
{
    Aligner::Options o;
    o.windowSamples = window;
    o.hopSamples = hop;
    o.maxAbsDelaySamples = absDelay;
    o.maxDriftSamples = drift;
    o.minimumConfidence = 0.2;
    o.minimumCandidateSpacingSamples = 20.0;
    return o;
}

WindowCandidates window(double referenceSample, std::initializer_list<Candidate> candidates)
{
    WindowCandidates w;
    w.referenceSample = referenceSample;
    w.candidates.assign(candidates.begin(), candidates.end());
    for (auto& c : w.candidates) c.deliverySample = referenceSample + c.delaySamples;
    return w;
}

Candidate candidate(double delay, double confidence, std::size_t generation)
{
    Candidate c;
    c.delaySamples = delay;
    c.confidence = confidence;
    c.generationOrder = generation;
    return c;
}
} // namespace

DSPARK_TEST(OfflineDelayAligner_needs_at_least_one_complete_window)
{
    Aligner aligner;
    aligner.prepare(48000.0, options());
    std::vector<float> audio(4096 - 1, 0.0f);
    addHits(audio, 800, 3u);
    const float* p = audio.data();
    aligner.push(AudioBufferView<const float>(&p, 1, static_cast<int>(audio.size())),
                 AudioBufferView<const float>(&p, 1, static_cast<int>(audio.size())));
    const auto result = aligner.finish();
    EXPECT_FALSE(result.valid);
    EXPECT_TRUE(result.windows.empty());
    EXPECT_TRUE(result.segments.empty());
    // The output still has the reference's length and is entirely invalid.
    EXPECT_EQ(result.output.getNumSamples(), static_cast<int>(audio.size()));
    for (std::size_t i = 0; i < result.outputValid.size(); ++i) EXPECT_EQ(result.outputValid[i], 0);
}

DSPARK_TEST(OfflineDelayAligner_rejects_invalid_options)
{
    Aligner aligner;
    auto o = options();
    o.hopSamples = o.windowSamples + 1;
    aligner.prepare(48000.0, o);
    EXPECT_FALSE(aligner.isPrepared());
    EXPECT_FALSE(aligner.finish().valid);

    auto bad = options();
    bad.minimumConfidence = 1.5;
    aligner.prepare(48000.0, bad);
    EXPECT_FALSE(aligner.isPrepared());

    // A valid prepare after an invalid one is accepted again.
    aligner.prepare(48000.0, options());
    EXPECT_TRUE(aligner.isPrepared());
}

// The task's regression: three windows with delays 0, {0,10}, 10 and a drift
// limit of 1 leave one path over the first two windows and none to the third.
DSPARK_TEST(OfflineDelayAligner_path_cannot_continue_past_the_drift_limit)
{
    auto o = options(4096, 2048, 100.0, 1.0);
    o.minimumConfidence = 0.0;
    o.minimumCandidateSpacingSamples = 1.0;
    const std::vector<WindowCandidates> windows{
        window(2048.0, {candidate(0.0, 0.9, 0)}),
        window(4096.0, {candidate(0.0, 0.8, 1), candidate(10.0, 0.7, 2)}),
        window(6144.0, {candidate(10.0, 0.9, 3)})};
    const auto segments = Aligner::buildSegments(windows, o);
    EXPECT_EQ(segments.size(), std::size_t(2));
    EXPECT_EQ(segments[0].beginWindow, std::size_t(0));
    EXPECT_EQ(segments[0].endWindow, std::size_t(1));
    EXPECT_EQ(segments[0].anchors.size(), std::size_t(2));
    EXPECT_NEAR(segments[0].anchors[0].delaySamples, 0.0, 1e-9);
    EXPECT_NEAR(segments[0].anchors[1].delaySamples, 0.0, 1e-9);
    EXPECT_EQ(segments[1].beginWindow, std::size_t(2));
    EXPECT_EQ(segments[1].endWindow, std::size_t(2));
    EXPECT_EQ(segments[1].anchors.size(), std::size_t(1));
    EXPECT_NEAR(segments[1].anchors[0].delaySamples, 10.0, 1e-9);
}

// A segment is the reachable path with the highest real-confidence total.
DSPARK_TEST(OfflineDelayAligner_segment_takes_highest_total_confidence)
{
    auto o = options(4096, 2048, 100.0, 2.0);
    o.minimumConfidence = 0.0;
    o.minimumCandidateSpacingSamples = 1.0;
    const std::vector<WindowCandidates> windows{
        window(2048.0, {candidate(0.0, 0.9, 0), candidate(5.0, 0.5, 1)}),
        window(4096.0, {candidate(0.0, 0.1, 2), candidate(5.0, 0.9, 3)})};
    const auto segments = Aligner::buildSegments(windows, o);
    EXPECT_EQ(segments.size(), std::size_t(1));
    EXPECT_EQ(segments[0].anchors.size(), std::size_t(2));
    EXPECT_NEAR(segments[0].anchors[0].delaySamples, 5.0, 1e-9);
    EXPECT_NEAR(segments[0].anchors[1].delaySamples, 5.0, 1e-9);
}

// Equal totals compare the absolute delay sequences lexicographically from
// the segment start.
DSPARK_TEST(OfflineDelayAligner_tie_break_is_the_absolute_delay_sequence)
{
    auto o = options(4096, 2048, 100.0, 4.0);
    o.minimumConfidence = 0.0;
    o.minimumCandidateSpacingSamples = 1.0;
    const std::vector<WindowCandidates> windows{
        window(2048.0, {candidate(4.0, 0.5, 0), candidate(-6.0, 0.5, 1)}),
        window(4096.0, {candidate(4.0, 0.5, 2), candidate(-3.0, 0.5, 3)})};
    const auto segments = Aligner::buildSegments(windows, o);
    EXPECT_EQ(segments.size(), std::size_t(1));
    EXPECT_NEAR(segments[0].anchors[0].delaySamples, 4.0, 1e-9);
    EXPECT_NEAR(segments[0].anchors[1].delaySamples, 4.0, 1e-9);
}

// One empty window is bridged at twice the drift, with an implied midpoint
// anchor that scores nothing; two blanks split the segment.
DSPARK_TEST(OfflineDelayAligner_bridges_one_blank_and_splits_longer)
{
    auto o = options(4096, 2048, 100.0, 4.0);
    o.minimumConfidence = 0.0;
    o.minimumCandidateSpacingSamples = 1.0;

    const std::vector<WindowCandidates> bridged{
        window(2048.0, {candidate(0.0, 0.9, 0)}),
        WindowCandidates{4096.0, {}},
        window(6144.0, {candidate(7.0, 0.9, 1)})};
    const auto one = Aligner::buildSegments(bridged, o);
    EXPECT_EQ(one.size(), std::size_t(1));
    EXPECT_EQ(one[0].beginWindow, std::size_t(0));
    EXPECT_EQ(one[0].endWindow, std::size_t(2));
    EXPECT_EQ(one[0].anchors.size(), std::size_t(3));
    EXPECT_FALSE(one[0].anchors[0].implied);
    EXPECT_TRUE(one[0].anchors[1].implied);
    EXPECT_NEAR(one[0].anchors[1].referenceSample, 4096.0, 1e-9);
    EXPECT_NEAR(one[0].anchors[1].delaySamples, 3.5, 1e-9);
    EXPECT_FALSE(one[0].anchors[2].implied);

    const std::vector<WindowCandidates> longer{
        window(2048.0, {candidate(0.0, 0.9, 0)}),
        WindowCandidates{4096.0, {}},
        WindowCandidates{6144.0, {}},
        window(8192.0, {candidate(0.0, 0.9, 1)})};
    const auto split = Aligner::buildSegments(longer, o);
    EXPECT_EQ(split.size(), std::size_t(2));
    EXPECT_EQ(split[0].beginWindow, std::size_t(0));
    EXPECT_EQ(split[0].endWindow, std::size_t(0));
    EXPECT_EQ(split[1].beginWindow, std::size_t(3));
}

// The rendered delivery follows the known linear time map on a synthetic
// two-device pair with repeated strikes and drift.
DSPARK_TEST(OfflineDelayAligner_render_follows_known_drift)
{
    const double base = 20.0, rate = 0.0004;
    std::vector<float> reference(48000 * 3, 0.0f);
    addHits(reference, 5000, 11u);
    std::fill(reference.begin() + 70000, reference.begin() + 76000, 0.0f);
    const auto delivery = drifted(reference, base, rate);
    const float* rp = reference.data();
    const float* dp = delivery.data();
    const auto result = Aligner::align(
        AudioBufferView<const float>(&rp, 1, static_cast<int>(reference.size())),
        AudioBufferView<const float>(&dp, 1, static_cast<int>(delivery.size())), 48000.0,
        options(4096, 2048, 300.0, 40.0));
    EXPECT_TRUE(result.valid);
    EXPECT_EQ(result.output.getNumSamples(), static_cast<int>(reference.size()));
    for (const auto& anchor : result.anchors)
        if (!anchor.implied)
        {
            // Away from the silence splice the anchors follow the true map.
            if (std::abs(anchor.referenceSample - 73000.0) < 8192.0) continue;
            EXPECT_NEAR(anchor.delaySamples, base + rate * anchor.referenceSample, 0.35);
        }
    int valid = 0;
    for (std::size_t i = 0; i < reference.size(); ++i)
    {
        if (!result.outputValid[i]) continue;
        ++valid;
        EXPECT_NEAR(result.mappedDelivery[i],
                    static_cast<double>(i) + base + rate * static_cast<double>(i), 1.0);
    }
    EXPECT_GT(valid, static_cast<int>(reference.size() * 9 / 10));
}

// Polarity is reported and never applied.
DSPARK_TEST(OfflineDelayAligner_reports_polarity_without_flipping)
{
    std::vector<float> reference(48000 * 2, 0.0f);
    addHits(reference, 6000, 19u);
    const auto late = drifted(reference, 15.0, 0.0);
    std::vector<float> inverted(late.size());
    for (std::size_t i = 0; i < late.size(); ++i) inverted[i] = -late[i];
    const float* rp = reference.data();
    const float* dp = inverted.data();
    const auto result = Aligner::align(
        AudioBufferView<const float>(&rp, 1, static_cast<int>(reference.size())),
        AudioBufferView<const float>(&dp, 1, static_cast<int>(inverted.size())), 48000.0,
        options(4096, 2048, 100.0, 4.0));
    EXPECT_TRUE(result.valid);
    for (const auto& anchor : result.anchors)
    {
        if (anchor.implied) continue;
        EXPECT_TRUE(anchor.inverted);
        EXPECT_NEAR(anchor.delaySamples, 15.0, 0.5);
    }
    double dot = 0.0;
    for (std::size_t i = 0; i < reference.size(); ++i)
        if (result.outputValid[i])
            dot += static_cast<double>(result.output.getChannel(0)[i]) * reference[i];
    EXPECT_LT(dot, 0.0);
}

// The host's block feeding gives the same answer as one whole-buffer call.
DSPARK_TEST(OfflineDelayAligner_block_feeding_matches_whole_buffers)
{
    std::vector<float> reference(48000 * 2, 0.0f);
    addHits(reference, 5000, 23u);
    const auto delivery = drifted(reference, 30.0, 0.0003);
    const float* wholeRef = reference.data();
    const float* wholeDel = delivery.data();
    const auto whole = Aligner::align(
        AudioBufferView<const float>(&wholeRef, 1, static_cast<int>(reference.size())),
        AudioBufferView<const float>(&wholeDel, 1, static_cast<int>(delivery.size())), 48000.0,
        options(4096, 2048, 200.0, 20.0));
    Aligner blocked;
    blocked.prepare(48000.0, options(4096, 2048, 200.0, 20.0));
    const int n = static_cast<int>(reference.size());
    for (int at = 0; at < n; at += 1000)
    {
        const int len = std::min(1000, n - at);
        const float* rp = reference.data() + at;
        const float* dp = delivery.data() + at;
        blocked.push(AudioBufferView<const float>(&rp, 1, len),
                     AudioBufferView<const float>(&dp, 1, len));
    }
    const auto result = blocked.finish();
    EXPECT_TRUE(whole.valid);
    EXPECT_EQ(result.anchors.size(), whole.anchors.size());
    for (std::size_t i = 0; i < whole.anchors.size(); ++i)
    {
        EXPECT_NEAR(result.anchors[i].referenceSample, whole.anchors[i].referenceSample, 1e-9);
        EXPECT_NEAR(result.anchors[i].delaySamples, whole.anchors[i].delaySamples, 1e-12);
    }
}
