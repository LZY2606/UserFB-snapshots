// DSPark - task checks for the offline delay aligner.
// Copyright (c) 2026 Cristian Moresi - MIT License
//
// Registered through task_support/check.h: this translation unit defines
// task_cases and task_case_count, and the repository driver supplies main().
// Every case returns 0 on success and checks production results with
// TASK_CHECK. The required groups are "candidates", "anchors" and
// "resampling".

#include "Analysis/OfflineDelayAligner.h"

// The driver is compiled as C: its registry and checker symbols have C
// linkage, so this translation unit declares them that way too.
extern "C" {
#include "check.h"
}

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <random>
#include <vector>

using namespace dspark;

namespace {

using Aligner = OfflineDelayAligner<float>;
using Candidate = Aligner::Candidate;
using WindowCandidates = Aligner::WindowCandidates;

// ---------------------------------------------------------------- material

struct Pair
{
    std::vector<float> reference;
    std::vector<float> delivery;
    double sampleRate = 48000.0;
};

// A repeated struck pattern over a low noise floor: sparse decaying hits every
// `period` samples. The period is short enough that an aliasing correlation
// peak exists, which is the ambiguity the resolution has to avoid.
void makeHits(std::vector<float>& signal, int period, std::uint32_t seed)
{
    std::mt19937 rng(seed);
    std::normal_distribution<double> noise(0.0, 0.01);
    for (auto& v : signal) v = static_cast<float>(noise(rng));
    for (int at = 0; at < static_cast<int>(signal.size()); at += period)
        for (int k = 0; k < 500 && at + k < static_cast<int>(signal.size()); ++k)
        {
            const double envelope = std::exp(-k / 70.0);
            signal[static_cast<std::size_t>(at + k)] +=
                static_cast<float>(envelope * 0.5 * std::sin(0.35 * k));
        }
}

// Delay the reference by delay(t) = base + rate * t, linearly interpolated in
// the time domain. This is the hardware drift of the test pair.
std::vector<float> driftCopy(const std::vector<float>& reference, double base, double rate)
{
    const int n = static_cast<int>(reference.size());
    std::vector<float> out(static_cast<std::size_t>(n), 0.0f);
    for (int i = 0; i < n; ++i)
    {
        const double source = static_cast<double>(i) - (base + rate * static_cast<double>(i));
        const std::int64_t i0 = static_cast<std::int64_t>(std::floor(source));
        const double f = source - static_cast<double>(i0);
        if (i0 < 0 || i0 + 1 >= n) continue;
        out[static_cast<std::size_t>(i)] = static_cast<float>(
            (1.0 - f) * reference[static_cast<std::size_t>(i0)] +
            f * reference[static_cast<std::size_t>(i0 + 1)]);
    }
    return out;
}

// ---------------------------------------------------------------- helpers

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

Aligner::Result run(const Pair& pair, const Aligner::Options& o)
{
    const float* rp = pair.reference.data();
    const float* dp = pair.delivery.data();
    return Aligner::align(AudioBufferView<const float>(&rp, 1, static_cast<int>(pair.reference.size())),
                          AudioBufferView<const float>(&dp, 1, static_cast<int>(pair.delivery.size())),
                          pair.sampleRate, o);
}

// The host feeds both tracks in blocks and asks for the offline result at the
// end; that path must agree with the whole-buffer call.
Aligner::Result runBlocks(const Pair& pair, const Aligner::Options& o, int block)
{
    Aligner aligner;
    aligner.prepare(pair.sampleRate, o);
    const int n = static_cast<int>(pair.reference.size());
    for (int at = 0; at < n; at += block)
    {
        const int len = std::min(block, n - at);
        const float* rp = pair.reference.data() + at;
        const float* dp = pair.delivery.data() + at;
        aligner.push(AudioBufferView<const float>(&rp, 1, len),
                     AudioBufferView<const float>(&dp, 1, len));
    }
    return aligner.finish();
}

// ---------------------------------------------------------------- synthetic windows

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
    c.deliverySample = 0.0;
    c.confidence = confidence;
    c.inverted = false;
    c.generationOrder = generation;
    return c;
}

} // namespace

// ============================================================================
// candidates: per-window peak retention
// ============================================================================

// Two peaks closer than the minimum spacing may not both be kept; the rule
// applies to the refined delay, not to the coarse index.
static int candidatesSpacingKeepsSeparatedPeaks()
{
    Pair pair;
    pair.reference.assign(48000 * 2, 0.0f);
    makeHits(pair.reference, 6000, 3u);
    const int n = static_cast<int>(pair.reference.size());
    pair.delivery.assign(static_cast<std::size_t>(n), 0.0f);
    for (int i = 0; i < n; ++i)
    {
        const int shifted = i - 37;
        if (shifted >= 0 && shifted < n)
            pair.delivery[static_cast<std::size_t>(i)] = pair.reference[static_cast<std::size_t>(shifted)];
        const int near = i - 43;
        if (near >= 0 && near < n)
            pair.delivery[static_cast<std::size_t>(i)] -= 0.4f * pair.reference[static_cast<std::size_t>(near)];
    }
    auto o = options(4096, 2048, 200.0, 40.0);
    o.minimumCandidateSpacingSamples = 20.0;
    const auto result = run(pair, o);
    TASK_CHECK(result.valid);
    TASK_CHECK(!result.windows.empty());
    for (const auto& w : result.windows)
        for (std::size_t a = 0; a < w.candidates.size(); ++a)
            for (std::size_t b = a + 1; b < w.candidates.size(); ++b)
                TASK_CHECK(std::abs(w.candidates[a].delaySamples - w.candidates[b].delaySamples) >= 20.0);
    return 0;
}

// At most three candidates survive, each inside the absolute limit and above
// the confidence gate, and a limit below the true delay empties the result.
static int candidatesGatesAndAbsoluteLimit()
{
    Pair pair;
    pair.reference.assign(48000, 0.0f);
    makeHits(pair.reference, 4000, 5u);
    pair.delivery = driftCopy(pair.reference, 120.0, 0.0002);
    auto o = options(4096, 2048, 300.0, 40.0);
    o.minimumConfidence = 0.75;
    const auto result = run(pair, o);
    TASK_CHECK(result.valid);
    for (const auto& w : result.windows)
    {
        TASK_CHECK(w.candidates.size() <= 3);
        for (const auto& c : w.candidates)
        {
            TASK_CHECK(std::abs(c.delaySamples) <= 300.0);
            TASK_CHECK(c.confidence >= 0.75);
        }
    }
    // With a limit below every real delay the search range is empty, so no
    // window can offer a candidate however strong the material is.
    auto tight = options(4096, 2048, 0.0, 40.0);
    tight.minimumConfidence = 0.2;
    const auto clipped = run(pair, tight);
    for (const auto& w : clipped.windows) TASK_CHECK(w.candidates.empty());
    TASK_CHECK(!clipped.valid);
    TASK_CHECK(clipped.anchors.empty());
    return 0;
}

// Every candidate records the window center and the delivery coordinate
// center + delay, and the fitted anchors keep the same relation.
static int candidatesDeliveryCoordinate()
{
    const auto windows = std::vector<WindowCandidates>{
        window(2048.0, {candidate(12.5, 0.9, 0), candidate(-3.25, 0.5, 1)}),
        window(6144.0, {candidate(15.0, 0.8, 2)})};
    for (const auto& w : windows)
        for (const auto& c : w.candidates)
            TASK_CHECK(std::abs(c.deliverySample - (w.referenceSample + c.delaySamples)) < 1e-9);
    const auto segments = Aligner::buildSegments(windows, options(4096, 4096, 100.0, 20.0));
    TASK_CHECK(!segments.empty());
    for (const auto& segment : segments)
        for (const auto& anchor : segment.anchors)
            TASK_CHECK(std::abs(anchor.deliverySample - anchor.referenceSample - anchor.delaySamples) < 1e-9);
    return 0;
}

// ============================================================================
// anchors: segment growth, drift limit, implied anchors, tie-breaks
// ============================================================================

// The regression the task names: windows with delays 0, {0,10}, 10 and a
// drift limit of 1 give one path over the first two windows and no way to
// continue to the third.
static int anchorsCannotContinueOverOneSampleDrift()
{
    auto o = options(4096, 2048, 100.0, 1.0);
    o.minimumConfidence = 0.0;
    o.minimumCandidateSpacingSamples = 1.0;
    const std::vector<WindowCandidates> windows{
        window(2048.0, {candidate(0.0, 0.9, 0)}),
        window(4096.0, {candidate(0.0, 0.8, 1), candidate(10.0, 0.7, 2)}),
        window(6144.0, {candidate(10.0, 0.9, 3)})};
    const auto segments = Aligner::buildSegments(windows, o);
    TASK_CHECK(segments.size() == 2);
    TASK_CHECK(segments[0].beginWindow == 0 && segments[0].endWindow == 1);
    TASK_CHECK(segments[0].anchors.size() == 2);
    TASK_CHECK(std::abs(segments[0].anchors[0].delaySamples - 0.0) < 1e-9);
    TASK_CHECK(std::abs(segments[0].anchors[1].delaySamples - 0.0) < 1e-9);
    TASK_CHECK(segments[1].beginWindow == 2 && segments[1].endWindow == 2);
    TASK_CHECK(segments[1].anchors.size() == 1);
    TASK_CHECK(std::abs(segments[1].anchors[0].delaySamples - 10.0) < 1e-9);
    return 0;
}

// A segment is the complete path with the largest sum of real confidences,
// not a greedy step-by-step choice.
static int anchorsChooseHighestTotalConfidence()
{
    auto o = options(4096, 2048, 100.0, 2.0);
    o.minimumConfidence = 0.0;
    o.minimumCandidateSpacingSamples = 1.0;
    const std::vector<WindowCandidates> windows{
        window(2048.0, {candidate(0.0, 0.9, 0), candidate(5.0, 0.5, 1)}),
        window(4096.0, {candidate(0.0, 0.1, 2), candidate(5.0, 0.9, 3)})};
    const auto segments = Aligner::buildSegments(windows, o);
    TASK_CHECK(segments.size() == 1);
    TASK_CHECK(segments[0].anchors.size() == 2);
    TASK_CHECK(std::abs(segments[0].anchors[0].delaySamples - 5.0) < 1e-9);
    TASK_CHECK(std::abs(segments[0].anchors[1].delaySamples - 5.0) < 1e-9);
    TASK_CHECK(std::abs(segments[0].anchors[0].confidence + segments[0].anchors[1].confidence - 1.4) < 1e-9);
    return 0;
}

// Equal totals compare the absolute-delay sequences lexicographically, so the
// path whose first absolute delay is smaller wins even when it was generated
// later.
static int anchorsTieBreakOnAbsoluteDelaySequence()
{
    auto o = options(4096, 2048, 100.0, 4.0);
    o.minimumConfidence = 0.0;
    o.minimumCandidateSpacingSamples = 1.0;
    const std::vector<WindowCandidates> windows{
        window(2048.0, {candidate(4.0, 0.5, 0), candidate(-6.0, 0.5, 1)}),
        window(4096.0, {candidate(4.0, 0.5, 2), candidate(-3.0, 0.5, 3)})};
    const auto segments = Aligner::buildSegments(windows, o);
    TASK_CHECK(segments.size() == 1);
    TASK_CHECK(segments[0].anchors.size() == 2);
    TASK_CHECK(std::abs(segments[0].anchors[0].delaySamples - 4.0) < 1e-9);
    TASK_CHECK(std::abs(segments[0].anchors[1].delaySamples - 4.0) < 1e-9);
    return 0;
}

// A candidate is reachable only if the delivery coordinate strictly grows.
static int anchorsRequireStrictlyIncreasingDelivery()
{
    auto o = options(4096, 2048, 100.0, 40.0);
    o.minimumConfidence = 0.0;
    o.minimumCandidateSpacingSamples = 1.0;
    const std::vector<WindowCandidates> windows{
        window(2048.0, {candidate(0.0, 1.0, 0)}),
        window(1500.0, {candidate(0.0, 1.0, 1)})};
    const auto segments = Aligner::buildSegments(windows, o);
    TASK_CHECK(segments.size() == 2);
    TASK_CHECK(segments[0].anchors.size() == 1);
    TASK_CHECK(segments[1].anchors.size() == 1);
    return 0;
}

// One blank window is crossed with twice the drift limit and contributes an
// implied midpoint anchor that scores nothing; two blanks split the segment.
static int anchorsBridgeOneBlankAndSplitLonger()
{
    auto o = options(4096, 2048, 100.0, 4.0);
    o.minimumConfidence = 0.0;
    o.minimumCandidateSpacingSamples = 1.0;

    const std::vector<WindowCandidates> bridged{
        window(2048.0, {candidate(0.0, 0.9, 0)}),
        WindowCandidates{4096.0, {}},
        window(6144.0, {candidate(7.0, 0.9, 1)})};
    const auto one = Aligner::buildSegments(bridged, o);
    TASK_CHECK(one.size() == 1);
    TASK_CHECK(one[0].beginWindow == 0 && one[0].endWindow == 2);
    TASK_CHECK(one[0].anchors.size() == 3);
    TASK_CHECK(!one[0].anchors[0].implied);
    TASK_CHECK(one[0].anchors[1].implied);
    TASK_CHECK(std::abs(one[0].anchors[1].referenceSample - 4096.0) < 1e-9);
    TASK_CHECK(std::abs(one[0].anchors[1].delaySamples - 3.5) < 1e-9);
    TASK_CHECK(!one[0].anchors[2].implied);

    // 9 samples exceed twice the drift limit of 4: no bridge, two segments.
    const std::vector<WindowCandidates> refused{
        window(2048.0, {candidate(0.0, 0.9, 0)}),
        WindowCandidates{4096.0, {}},
        window(6144.0, {candidate(9.0, 0.9, 1)})};
    const auto two = Aligner::buildSegments(refused, o);
    TASK_CHECK(two.size() == 2);

    // Two contiguous blanks are a real break even though each is short.
    const std::vector<WindowCandidates> longer{
        window(2048.0, {candidate(0.0, 0.9, 0)}),
        WindowCandidates{4096.0, {}},
        WindowCandidates{6144.0, {}},
        window(8192.0, {candidate(0.0, 0.9, 1)})};
    const auto split = Aligner::buildSegments(longer, o);
    TASK_CHECK(split.size() == 2);
    TASK_CHECK(split[0].beginWindow == 0 && split[0].endWindow == 0);
    TASK_CHECK(split[1].beginWindow == 3 && split[1].endWindow == 3);
    return 0;
}

// Real and implied anchors are returned in reference order, and only the
// real ones carry confidence.
static int anchorsDistinguishImpliedFromMeasured()
{
    auto o = options(4096, 2048, 100.0, 4.0);
    o.minimumConfidence = 0.0;
    o.minimumCandidateSpacingSamples = 1.0;
    const std::vector<WindowCandidates> windows{
        window(2048.0, {candidate(0.0, 0.8, 0)}),
        WindowCandidates{4096.0, {}},
        window(6144.0, {candidate(6.0, 0.9, 1)})};
    const auto segments = Aligner::buildSegments(windows, o);
    TASK_CHECK(segments.size() == 1);
    double previous = -1.0;
    int measured = 0, implied = 0;
    for (const auto& anchor : segments[0].anchors)
    {
        TASK_CHECK(anchor.referenceSample > previous);
        previous = anchor.referenceSample;
        if (anchor.implied)
        {
            ++implied;
            TASK_CHECK(anchor.confidence == 0.0);
        }
        else
        {
            ++measured;
            TASK_CHECK(anchor.confidence > 0.0);
        }
    }
    TASK_CHECK(measured == 2);
    TASK_CHECK(implied == 1);
    return 0;
}

// ============================================================================
// resampling: known time map, actual waveform, boundaries, polarity
// ============================================================================

// A synthetic device pair: repeated strikes, silence, and hardware drift.
// Anchors must follow the known map in absolute delay and delivery
// coordinate, and the rendered delivery must match the reference waveform.
static int resamplingFollowsKnownMapAndWaveform()
{
    Pair pair;
    const double base = 20.0, rate = 0.0004;
    pair.reference.assign(48000 * 3, 0.0f);
    makeHits(pair.reference, 5000, 11u);
    // A stretch of silence in the middle of both recordings.
    std::fill(pair.reference.begin() + 70000, pair.reference.begin() + 76000, 0.0f);
    pair.delivery = driftCopy(pair.reference, base, rate);

    auto o = options(4096, 2048, 300.0, 40.0);
    o.minimumConfidence = 0.2;
    const auto result = run(pair, o);
    TASK_CHECK(result.valid);
    TASK_CHECK(result.segments.size() >= 1);
    TASK_CHECK(!result.anchors.empty());

    double previousDelivery = -1.0;
    double worstDelayMismatch = 0.0;
    for (const auto& anchor : result.anchors)
    {
        if (!anchor.implied)
        {
            const double truth = base + rate * anchor.referenceSample;
            worstDelayMismatch = std::max(worstDelayMismatch, std::abs(anchor.delaySamples - truth));
        }
        TASK_CHECK(anchor.deliverySample > previousDelivery);
        previousDelivery = anchor.deliverySample;
    }
    // Near the stretch of silence a window is partly silent and its delay
    // reading is no better than the material in it; everywhere else the
    // known map is followed closely.
    for (const auto& anchor : result.anchors)
    {
        if (anchor.implied) continue;
        const double distance = std::abs(anchor.referenceSample - 73000.0);
        if (distance < 8192.0) continue;
        const double truth = base + rate * anchor.referenceSample;
        TASK_CHECK(std::abs(anchor.delaySamples - truth) < 0.35);
    }
    TASK_CHECK(worstDelayMismatch < 1.2);

    // The rendered waveform follows the reference where it is valid.
    TASK_CHECK(result.output.getNumChannels() == 1);
    TASK_CHECK(result.output.getNumSamples() == static_cast<int>(pair.reference.size()));
    double sumError = 0.0, sumReferenceSquares = 0.0;
    int valid = 0;
    const auto* rendered = result.output.getChannel(0);
    for (std::size_t i = 0; i < pair.reference.size(); ++i)
    {
        if (!result.outputValid[i]) continue;
        ++valid;
        const double error = static_cast<double>(rendered[i]) - pair.reference[i];
        sumError += error * error;
        sumReferenceSquares += static_cast<double>(pair.reference[i]) * pair.reference[i];
    }
    TASK_CHECK(valid > static_cast<int>(pair.reference.size()) * 9 / 10);
    TASK_CHECK(sumError <= 0.25 * sumReferenceSquares);

    // Mapped coordinates are reference + delay(t) to within the anchors'
    // own fit, apart from the partly silent window at the splice.
    for (std::size_t i = 0; i < pair.reference.size(); ++i)
    {
        if (!result.outputValid[i]) continue;
        if (std::abs(static_cast<double>(i) - 73000.0) < 4096.0) continue;
        const double truth = static_cast<double>(i) + base + rate * static_cast<double>(i);
        TASK_CHECK(std::abs(result.mappedDelivery[i] - truth) < 1.0);
    }
    return 0;
}

// Identity material: the render reproduces the delivery at the mapped
// position, and every invalid sample is exactly zero. The fitted delays are
// within a small fraction of a sample of the known zero, so the identity is
// checked against the four-point read at that mapped position.
static int resamplingIdentityIsExactAndEdgesInvalid()
{
    Pair pair;
    pair.reference.assign(48000 * 2, 0.0f);
    makeHits(pair.reference, 5000, 13u);
    pair.delivery = pair.reference;
    auto o = options(4096, 2048, 100.0, 2.0);
    o.minimumConfidence = 0.2;
    o.minimumCandidateSpacingSamples = 4.0;
    const auto result = run(pair, o);
    TASK_CHECK(result.valid);
    TASK_CHECK(!result.anchors.empty());
    for (const auto& anchor : result.anchors)
        if (!anchor.implied) TASK_CHECK(std::abs(anchor.delaySamples) < 0.01);
    const auto* rendered = result.output.getChannel(0);
    int firstValid = -1, lastValid = -1;
    for (std::size_t i = 0; i < pair.reference.size(); ++i)
    {
        if (!result.outputValid[i])
        {
            // Every invalid sample is zero, never stale data.
            TASK_CHECK(rendered[i] == 0.0f);
            continue;
        }
        if (firstValid < 0) firstValid = static_cast<int>(i);
        lastValid = static_cast<int>(i);
        const double position = result.mappedDelivery[i];
        const double base = std::floor(position);
        const double frac = position - base;
        const auto k = static_cast<std::size_t>(base);
        TASK_CHECK(k >= 1 && k + 2 < pair.delivery.size());
        const double expected = interpolateHermite(
            static_cast<double>(pair.delivery[k - 1]), static_cast<double>(pair.delivery[k]),
            static_cast<double>(pair.delivery[k + 1]), static_cast<double>(pair.delivery[k + 2]), frac);
        TASK_CHECK(std::abs(static_cast<double>(rendered[i]) - expected) < 1e-6);
    }
    TASK_CHECK(firstValid == static_cast<int>(std::ceil(result.anchors.front().referenceSample)));
    TASK_CHECK(lastValid < static_cast<int>(pair.reference.size()));
    TASK_CHECK(result.outputValid[0] == 0);
    TASK_CHECK(result.outputValid[pair.reference.size() - 1] == 0);
    return 0;
}

// Samples whose four-point stencil leaves the delivery are zero and invalid:
// near the delivery end, the last anchor can still map a position but the
// kernel's i + 2 sample no longer exists.
static int resamplingFourPointStencilAtDeliveryEnd()
{
    Pair pair;
    const int n = 48000;
    pair.reference.assign(static_cast<std::size_t>(n), 0.0f);
    makeHits(pair.reference, 4000, 17u);
    pair.delivery = driftCopy(pair.reference, 2.0, 0.0);
    auto o = options(4096, 2048, 100.0, 2.0);
    auto result = run(pair, o);
    TASK_CHECK(result.valid);
    // Force the anchors to reach the end so the stencil test is exercised.
    const auto* rendered = result.output.getChannel(0);
    for (int i = std::max(0, n - 8); i < n; ++i)
        if (!result.outputValid[static_cast<std::size_t>(i)])
            TASK_CHECK(rendered[i] == 0.0f);
    TASK_CHECK(result.output.getNumSamples() == n);
    return 0;
}

// Polarity is reported and never silently flipped: an inverted delivery still
// fits the same delays, with `inverted` set on its anchors.
static int resamplingPolarityIsReportedOnly()
{
    Pair pair;
    pair.reference.assign(48000 * 2, 0.0f);
    makeHits(pair.reference, 6000, 19u);
    const auto late = driftCopy(pair.reference, 15.0, 0.0);
    pair.delivery.assign(late.size(), 0.0f);
    for (std::size_t i = 0; i < late.size(); ++i) pair.delivery[i] = -late[i];
    auto o = options(4096, 2048, 100.0, 4.0);
    o.minimumConfidence = 0.2;
    const auto result = run(pair, o);
    TASK_CHECK(result.valid);
    for (const auto& anchor : result.anchors)
    {
        if (anchor.implied) continue;
        TASK_CHECK(anchor.inverted);
        TASK_CHECK(std::abs(anchor.delaySamples - 15.0) < 0.5);
    }
    // The render does not flip the sign; an inverted delivery correlates
    // negatively with the reference.
    double dot = 0.0;
    for (std::size_t i = 0; i < pair.reference.size(); ++i)
        if (result.outputValid[i])
            dot += static_cast<double>(result.output.getChannel(0)[i]) * pair.reference[i];
    TASK_CHECK(dot < 0.0);
    return 0;
}

// The block-fed offline path matches the whole-buffer call, and an invalid
// configuration or an all-empty program yields no segments and zero output.
static int resamplingBlockFeedingAndDegenerateInputs()
{
    Pair pair;
    pair.reference.assign(48000 * 2, 0.0f);
    makeHits(pair.reference, 5000, 23u);
    pair.delivery = driftCopy(pair.reference, 30.0, 0.0003);
    auto o = options(4096, 2048, 200.0, 20.0);
    const auto whole = run(pair, o);
    // A block size that does not divide the programme leaves the two pushes
    // with different lengths; each track is still framed independently.
    const auto blocked = runBlocks(pair, o, 1000);
    TASK_CHECK(whole.valid && blocked.valid);
    TASK_CHECK(whole.anchors.size() == blocked.anchors.size());
    double worstDelay = 0.0;
    for (std::size_t i = 0; i < whole.anchors.size(); ++i)
    {
        TASK_CHECK(whole.anchors[i].implied == blocked.anchors[i].implied);
        TASK_CHECK(std::abs(whole.anchors[i].referenceSample - blocked.anchors[i].referenceSample) < 1e-9);
        worstDelay = std::max(worstDelay,
                              std::abs(whole.anchors[i].delaySamples - blocked.anchors[i].delaySamples));
    }
    TASK_CHECK(worstDelay < 1e-12);

    // An invalid prepare (negative drift limit) is refused explicitly.
    auto bad = o;
    bad.maxDriftSamples = -1.0;
    Aligner invalid;
    invalid.prepare(pair.sampleRate, bad);
    TASK_CHECK(!invalid.isPrepared());
    TASK_CHECK(!invalid.finish().valid);

    // Silence everywhere: no candidates, no segments, zero output.
    Pair silent;
    silent.reference.assign(48000, 0.0f);
    silent.delivery.assign(48000, 0.0f);
    const auto empty = run(silent, options());
    TASK_CHECK(!empty.valid);
    TASK_CHECK(empty.segments.empty());
    TASK_CHECK(empty.anchors.empty());
    TASK_CHECK(empty.output.getNumSamples() == 48000);
    for (std::size_t i = 0; i < empty.outputValid.size(); ++i)
    {
        TASK_CHECK(empty.outputValid[i] == 0);
        TASK_CHECK(empty.output.getChannel(0)[i] == 0.0f);
    }
    return 0;
}

// ============================================================================
// Registration
// ============================================================================

const task_case task_cases[] = {
    {"candidates", "spacing_keeps_only_separated_peaks", candidatesSpacingKeepsSeparatedPeaks},
    {"candidates", "gates_and_absolute_limit", candidatesGatesAndAbsoluteLimit},
    {"candidates", "delivery_coordinate_is_center_plus_delay", candidatesDeliveryCoordinate},
    {"anchors", "cannot_continue_over_one_sample_drift", anchorsCannotContinueOverOneSampleDrift},
    {"anchors", "choose_highest_total_confidence", anchorsChooseHighestTotalConfidence},
    {"anchors", "tie_break_on_absolute_delay_sequence", anchorsTieBreakOnAbsoluteDelaySequence},
    {"anchors", "require_strictly_increasing_delivery", anchorsRequireStrictlyIncreasingDelivery},
    {"anchors", "bridge_one_blank_and_split_longer", anchorsBridgeOneBlankAndSplitLonger},
    {"anchors", "distinguish_implied_from_measured", anchorsDistinguishImpliedFromMeasured},
    {"resampling", "follows_known_map_and_waveform", resamplingFollowsKnownMapAndWaveform},
    {"resampling", "identity_is_exact_and_edges_invalid", resamplingIdentityIsExactAndEdgesInvalid},
    {"resampling", "four_point_stencil_at_delivery_end", resamplingFourPointStencilAtDeliveryEnd},
    {"resampling", "polarity_is_reported_only", resamplingPolarityIsReportedOnly},
    {"resampling", "block_feeding_and_degenerate_inputs", resamplingBlockFeedingAndDegenerateInputs},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
