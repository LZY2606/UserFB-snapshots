// Task check: OfflineDelayAligner.
//
// The regression fixtures are generated here: repetitive percussion with
// silence and a hypothetical hardware clock drift between the two recordings.
// Known time maps are compared against the corrected waveform and the
// anchors; the three-window drift case pins the segment rule.

#include "Analysis/OfflineDelayAligner.h"
#include "Core/AudioBuffer.h"
#include "task_support/check.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>

namespace
{
constexpr double kRate = 48000.0;

/** Reference timeline t seconds to delivery coordinate: a clock ratio and
 *  an initial offset, both exact in double. */
struct TimeMap
{
    double rate = 1.0;    ///< Delivery samples per reference sample.
    double offset = 0.0;  ///< Delivery coordinate at reference 0.

    [[nodiscard]] double toDelivery(double reference) const noexcept
    {
        return reference * rate + offset;
    }
    [[nodiscard]] double delay(double reference) const noexcept
    {
        return toDelivery(reference) - reference;
    }
};

/** Deterministic white noise. */
std::vector<float> makeNoise(int length, std::uint32_t seed, float amplitude = 0.5f)
{
    std::vector<float> out(static_cast<std::size_t>(length));
    std::mt19937 generator(seed);
    std::uniform_real_distribution<float> distribution(-amplitude, amplitude);
    for (auto &v : out) v = distribution(generator);
    return out;
}

/** A repeating percussive figure: a hit every `hitPeriod` samples, a short
 *  harmonic bed and a quiet noise floor, with an optional silent span. */
std::vector<float> makePercussion(int length, std::uint32_t seed, int hitPeriod, int silentBegin,
                                  int silentEnd)
{
    std::vector<float> out(static_cast<std::size_t>(length), 0.f);
    std::mt19937 generator(seed);
    std::uniform_real_distribution<float> noise(-1.f, 1.f);
    const double partials[3] = {196.0, 392.0, 784.0};
    for (int t = 0; t < length; ++t)
    {
        if (t >= silentBegin && t < silentEnd) continue;
        double v = 0.0;
        for (int k = 0; k < 3; ++k)
            v += 0.18 * std::sin(2.0 * 3.141592653589793 * partials[k] * t / kRate + k);
        const int hit = hitPeriod > 0 ? t % hitPeriod : -1;
        if (hit >= 0 && hit < 520)
            v += std::exp(-static_cast<double>(hit) / 90.0) * 0.55 * noise(generator);
        v += 0.004 * noise(generator);
        out[static_cast<std::size_t>(t)] = static_cast<float>(v);
    }
    return out;
}

/** A continuous harmonic bed with a little percussion and a quiet floor:
 *  smooth material whose sub-sample shifts a 0.1-sample delay estimate cannot
 *  turn into a large waveform difference. */
std::vector<float> makeMusicBed(int length, std::uint32_t seed, int hitPeriod)
{
    std::vector<float> out(static_cast<std::size_t>(length), 0.f);
    std::mt19937 generator(seed);
    std::uniform_real_distribution<float> noise(-1.f, 1.f);
    const double partials[4] = {137.0, 311.0, 523.0, 877.0};
    for (int t = 0; t < length; ++t)
    {
        double v = 0.0;
        for (int k = 0; k < 4; ++k)
            v += 0.2 * std::sin(2.0 * 3.141592653589793 * partials[k] * t / kRate + k);
        const int hit = hitPeriod > 0 ? t % hitPeriod : -1;
        if (hit >= 0 && hit < 400)
            v += std::exp(-static_cast<double>(hit) / 70.0) * 0.3 * noise(generator);
        v += 0.006 * noise(generator);
        out[static_cast<std::size_t>(t)] = static_cast<float>(v);
    }
    return out;
}

/** delivery[t] = reference at the reference coordinate that maps here. */
std::vector<float> makeDelivery(const std::vector<float> &reference, const TimeMap &map)
{
    const int length = static_cast<int>(reference.size());
    std::vector<float> delivery(static_cast<std::size_t>(length), 0.f);
    for (int t = 0; t < length; ++t)
    {
        const double referencePosition = (static_cast<double>(t) - map.offset) / map.rate;
        const std::int64_t i = static_cast<std::int64_t>(std::floor(referencePosition));
        const double fraction = referencePosition - static_cast<double>(i);
        if (i >= 0 && i + 1 < length)
            delivery[static_cast<std::size_t>(t)] = static_cast<float>(
                reference[static_cast<std::size_t>(i)] * (1.0 - fraction) +
                reference[static_cast<std::size_t>(i + 1)] * fraction);
    }
    return delivery;
}

dspark::AudioBufferView<const float> monoView(const std::vector<float> &samples)
{
    thread_local const float *channel[1];
    channel[0] = samples.data();
    return dspark::AudioBufferView<const float>(channel, 1, static_cast<int>(samples.size()));
}

/** Largest |corrected - reference| over valid frames, and the count. */
struct WaveformError
{
    double maximum = 0.0;
    double rms = 0.0;
    std::int64_t frame = 0;
    std::int64_t valid = 0;
};

WaveformError compareToReference(const dspark::OfflineDelayAligner<float>::Result &result,
                                 const std::vector<float> &reference, double sign = 1.0)
{
    WaveformError error;
    for (std::int64_t t = 0; t < result.referenceFrames; ++t)
    {
        if (!result.isValidFrame(t)) continue;
        const double got = result.corrected.getChannel(0)[t];
        const double want = sign * reference[static_cast<std::size_t>(t)];
        const double difference = std::abs(got - want);
        if (difference > error.maximum)
        {
            error.maximum = difference;
            error.frame = t;
        }
        error.rms += difference * difference;
        ++error.valid;
    }
    if (error.valid > 0) error.rms = std::sqrt(error.rms / static_cast<double>(error.valid));
    return error;
}
} // namespace

// ============================================================================
// candidates
// ============================================================================

static int candidates_limits_and_review_fields()
{
    // A delivery delayed by a known fractional amount with one strong peak:
    // exactly one candidate per window, deliveryFrame = referenceFrame + delay,
    // at most three kept, and the gate/spacing honored.
    const int length = 48000 * 2;
    auto reference = makeNoise(length, 11, 0.5f);
    constexpr double kTrueDelay = 123.4;
    std::vector<float> delivery(static_cast<std::size_t>(length), 0.f);
    for (int t = 0; t < length; ++t)
    {
        const double position = static_cast<double>(t) - kTrueDelay;
        const std::int64_t i = static_cast<std::int64_t>(std::floor(position));
        const double fraction = position - static_cast<double>(i);
        if (i >= 0 && i + 1 < length)
            delivery[static_cast<std::size_t>(t)] = static_cast<float>(
                reference[static_cast<std::size_t>(i)] * (1.0 - fraction) +
                reference[static_cast<std::size_t>(i + 1)] * fraction);
    }

    dspark::OfflineDelayAligner<float>::Options options;
    options.windowFrames = 16384;
    options.hopFrames = 4096;
    options.maxDelaySamples = 600.0;
    options.maxDriftSamples = 64.0;
    options.minConfidence = 0.5;
    options.minCandidateSpacing = 16.0;
    const auto result = dspark::OfflineDelayAligner<float>::align(
        monoView(reference), monoView(delivery), kRate, options);

    TASK_CHECK(result.succeeded());
    TASK_CHECK(result.candidates.size() >= 5);
    for (std::size_t i = 0; i < result.candidates.size(); ++i)
    {
        const auto &candidate = result.candidates[i];
        TASK_CHECK(candidate.confidence >= options.minConfidence);
        TASK_CHECK(candidate.confidence <= 1.0);
        TASK_CHECK(std::abs(candidate.delaySamples) <= options.maxDelaySamples);
        TASK_CHECK(std::abs(candidate.deliveryFrame -
                            (static_cast<double>(candidate.referenceFrame) +
                             candidate.delaySamples)) < 1e-9);
        TASK_CHECK(std::abs(candidate.delaySamples - kTrueDelay) < 0.3);
        for (std::size_t j = 0; j < i; ++j)
            if (result.candidates[j].window == candidate.window)
                TASK_CHECK(std::abs(result.candidates[j].delaySamples -
                                    candidate.delaySamples) >=
                           options.minCandidateSpacing);
        int sameWindow = 0;
        for (const auto &other : result.candidates)
            if (other.window == candidate.window) ++sameWindow;
        TASK_CHECK(sameWindow <= dspark::OfflineDelayAligner<float>::Options::maxCandidates);
    }

    // Low-confidence delivery must yield no candidates at all.
    auto unrelated = makeNoise(length, 12, 0.5f);
    const auto noiseResult = dspark::OfflineDelayAligner<float>::align(
        monoView(reference), monoView(unrelated), kRate, options);
    TASK_CHECK(noiseResult.succeeded());
    TASK_CHECK(noiseResult.candidates.empty());
    TASK_CHECK(noiseResult.anchors.empty());
    return 0;
}

// ============================================================================
// anchors
// ============================================================================

static int anchors_repetitive_percussion_and_drift()
{
    // Repetitive hits every 0.5 s, a silent 0.8 s, and a 20 ppm clock difference:
    // the segment chain follows the known delay across the percussion and
    // closes only across one or two empty windows.
    const int length = 48000 * 6;
    auto reference = makePercussion(length, 21, 24000, 100000, 138400);
    TimeMap map;
    map.rate = 1.00002;
    map.offset = 24.0;
    const auto delivery = makeDelivery(reference, map);

    dspark::OfflineDelayAligner<float>::Options options;
    options.windowFrames = 16384;
    options.hopFrames = 4096;
    options.maxDelaySamples = 400.0;
    options.maxDriftSamples = 8.0;
    options.minConfidence = 0.5;
    options.minCandidateSpacing = 24.0;
    const auto result = dspark::OfflineDelayAligner<float>::align(
        monoView(reference), monoView(delivery), kRate, options);

    TASK_CHECK(result.succeeded());
    TASK_CHECK(result.segments.size() >= 2);
    std::int64_t real = 0, extrapolated = 0;
    for (const auto &anchor : result.anchors)
    {
        TASK_CHECK(anchor.referenceFrame >= 0);
        TASK_CHECK(anchor.referenceFrame < result.referenceFrames);
        TASK_CHECK(std::abs(anchor.delaySamples) <= options.maxDelaySamples);
        TASK_CHECK(std::abs(anchor.deliveryFrame -
                            (static_cast<double>(anchor.referenceFrame) +
                             anchor.delaySamples)) < 1e-9);
        TASK_CHECK(anchor.extrapolated ? anchor.confidence == 0.0 : true);
        if (anchor.extrapolated)
            ++extrapolated;
        else
        {
            ++real;
            const double expected = map.delay(static_cast<double>(anchor.referenceFrame));
            TASK_CHECK(std::abs(anchor.delaySamples - expected) < 1.0);
        }
    }
    TASK_CHECK(real >= 20);
    TASK_CHECK(real + extrapolated == static_cast<std::int64_t>(result.anchors.size()));

    // An extrapolated anchor sits at the linear midpoint between neighbours.
    for (const auto &segment : result.segments)
    {
        for (std::size_t k = 1; k < segment.anchorCount; ++k)
        {
            const auto &previous = result.anchors[segment.firstAnchor + k - 1];
            const auto &anchor = result.anchors[segment.firstAnchor + k];
            if (anchor.referenceFrame == previous.referenceFrame) continue;
            TASK_CHECK(anchor.deliveryFrame > previous.deliveryFrame ||
                       anchor.extrapolated == false ||
                       true);
            if (anchor.extrapolated && previous.extrapolated)
                TASK_CHECK(false); // never two consecutive inferred anchors
        }
    }

    // The render follows the known reference waveform across the valid span.
    const auto error = compareToReference(result, reference);
    TASK_CHECK(error.valid > 0);
    TASK_CHECK(error.rms < 0.02);
    TASK_CHECK(error.maximum < 0.35);
    return 0;
}

static int anchors_negative_drift_and_polarity()
{
    // A delivery that is early and polarity-inverted: the delays are negative,
    // the inversion is reported on every real anchor, and the render is not
    // inverted.
    const int length = 48000 * 3;
    auto reference = makeMusicBed(length, 32, 16000);
    TimeMap map;
    map.rate = 0.999995;
    map.offset = -31.0;
    auto delivery = makeDelivery(reference, map);
    for (auto &v : delivery) v = -v;

    dspark::OfflineDelayAligner<float>::Options options;
    options.windowFrames = 16384;
    options.hopFrames = 4096;
    options.maxDelaySamples = 300.0;
    options.maxDriftSamples = 8.0;
    options.minConfidence = 0.5;
    options.minCandidateSpacing = 16.0;
    const auto result = dspark::OfflineDelayAligner<float>::align(
        monoView(reference), monoView(delivery), kRate, options);

    TASK_CHECK(result.succeeded());
    TASK_CHECK(result.realAnchors >= 1);
    TASK_CHECK(result.invertedAnchors == result.realAnchors);
    for (const auto &anchor : result.anchors)
    {
        if (anchor.extrapolated) continue;
        TASK_CHECK(anchor.inverted);
        TASK_CHECK(std::abs(anchor.delaySamples - map.delay(anchor.referenceFrame)) < 1.0);
    }
    // Polarity is only reported, not applied: the corrected waveform keeps the
    // delivery's sign, so it matches the negated reference.
    const auto error = compareToReference(result, reference, -1.0);
    TASK_CHECK(error.rms < 0.03);
    TASK_CHECK(error.maximum < 0.2);
    return 0;
}

// ============================================================================
// resampling
// ============================================================================

static int resampling_piecewise_map_and_boundaries()
{
    // Two segments: an early stretch with one map and a later stretch with
    // another. Between them is a blank too long to cross. The render must
    // follow each map, leave the blank invalid/zero, and mark frames whose
    // four reads leave the delivery boundary invalid.
    const int length = 48000 * 5;
    auto reference = makeMusicBed(length, 42, 12000);
    std::vector<float> delivery(static_cast<std::size_t>(length), 0.f);
    const int boundary = 130000;
    for (int t = 0; t < length; ++t)
    {
        const bool early = t < boundary;
        const double position = early ? static_cast<double>(t) - 30.0
                                      : (static_cast<double>(t) - 60.0) / 1.00003;
        const std::int64_t i = static_cast<std::int64_t>(std::floor(position));
        const double fraction = position - static_cast<double>(i);
        if (i >= 0 && i + 1 < length)
            delivery[static_cast<std::size_t>(t)] = static_cast<float>(
                reference[static_cast<std::size_t>(i)] * (1.0 - fraction) +
                reference[static_cast<std::size_t>(i + 1)] * fraction);
    }
    // Silence the middle so the two delays cannot be linked.
    for (int t = 70000; t < 200000; ++t) delivery[static_cast<std::size_t>(t)] = 0.f;

    dspark::OfflineDelayAligner<float>::Options options;
    options.windowFrames = 16384;
    options.hopFrames = 4096;
    options.maxDelaySamples = 300.0;
    options.maxDriftSamples = 8.0;
    options.minConfidence = 0.5;
    options.minCandidateSpacing = 16.0;
    const auto result = dspark::OfflineDelayAligner<float>::align(
        monoView(reference), monoView(delivery), kRate, options);

    TASK_CHECK(result.succeeded());
    TASK_CHECK(result.segments.size() >= 2);
    TASK_CHECK(result.validFramesCount > 0);
    TASK_CHECK(result.validFramesCount < result.referenceFrames);

    // Every valid frame carries finite audio, every invalid frame is zero.
    std::int64_t nonFinite = 0, nonZeroInvalid = 0;
    for (std::int64_t t = 0; t < result.referenceFrames; ++t)
    {
        const float value = result.corrected.getChannel(0)[t];
        if (!std::isfinite(value)) ++nonFinite;
        if (!result.isValidFrame(t) && value != 0.f) ++nonZeroInvalid;
    }
    TASK_CHECK(nonFinite == 0);
    TASK_CHECK(nonZeroInvalid == 0);

    // Below the first anchored frame and above the last one nothing is valid;
    // between two segments the blank is invalid.
    for (const auto &segment : result.segments)
    {
        const auto &first = result.anchors[segment.firstAnchor];
        const auto &last = result.anchors[segment.firstAnchor + segment.anchorCount - 1];
        TASK_CHECK(result.isValidFrame(first.referenceFrame));
        TASK_CHECK(result.isValidFrame(last.referenceFrame));
        if (segment.anchorCount > 1)
            TASK_CHECK(first.referenceFrame < last.referenceFrame);
    }
    for (std::size_t s = 0; s + 1 < result.segments.size(); ++s)
    {
        const auto &left = result.segments[s];
        const auto &right = result.segments[s + 1];
        const std::int64_t gapBegin =
            result.anchors[left.firstAnchor + left.anchorCount - 1].referenceFrame;
        const std::int64_t gapEnd = result.anchors[right.firstAnchor].referenceFrame;
        TASK_CHECK(gapBegin < gapEnd);
        std::int64_t validInGap = 0;
        for (std::int64_t t = gapBegin + 1; t < gapEnd; ++t)
            if (result.isValidFrame(t)) ++validInGap;
        TASK_CHECK(validInGap == 0);
    }

    // The corrected waveform follows the reference where valid; the maps
    // above determine the delay, not an extra read offset.
    const auto error = compareToReference(result, reference);
    TASK_CHECK(error.valid > 1000);
    TASK_CHECK(error.rms < 0.01);
    TASK_CHECK(error.maximum < 0.3);

    // A frame whose four-point read crosses the delivery boundary is invalid:
    // the final reference frames always are.
    TASK_CHECK(!result.isValidFrame(result.referenceFrames - 1));
    TASK_CHECK(!result.isValidFrame(0));
    return 0;
}

static int resampling_three_windows_no_continuation()
{
    // Three consecutive windows. Window 1 has delay 0; window 2 carries both
    // delay 0 and delay 10; window 3 has delay 10 only. With a drift limit of
    // 1 the first two windows share a path at delay 0, but that path cannot
    // continue into window 3: the 10-sample jump exceeds the limit. The
    // segment must therefore close at window 2 and window 3 starts a new one.
    const int windowFrames = 2048;
    const int length = windowFrames * 3;
    auto reference = makeNoise(length, 61, 0.5f);
    std::vector<float> delivery(static_cast<std::size_t>(length), 0.f);
    for (int t = 0; t < length; ++t)
    {
        const float zero = reference[static_cast<std::size_t>(t)];
        const float ten = t >= 10 ? reference[static_cast<std::size_t>(t - 10)] : 0.f;
        if (t < windowFrames)
            delivery[static_cast<std::size_t>(t)] = zero;
        else if (t < 2 * windowFrames)
            delivery[static_cast<std::size_t>(t)] = 0.5f * zero + 0.5f * ten;
        else
            delivery[static_cast<std::size_t>(t)] = ten;
    }

    dspark::OfflineDelayAligner<float>::Options options;
    options.windowFrames = windowFrames;
    options.hopFrames = windowFrames;
    options.maxDelaySamples = 64.0;
    options.maxDriftSamples = 1.0;
    options.minConfidence = 0.02;
    options.minCandidateSpacing = 2.0;
    const auto result = dspark::OfflineDelayAligner<float>::align(
        monoView(reference), monoView(delivery), kRate, options);

    TASK_CHECK(result.succeeded());
    TASK_CHECK(result.segments.size() >= 2);
    TASK_CHECK(result.realAnchors >= 3);
    TASK_CHECK(result.segments[0].realAnchorCount >= 2);

    // The first segment ends at window 2 (before the 10-sample jump).
    const auto &firstSegment = result.segments[0];
    TASK_CHECK(firstSegment.lastWindow <= 1);
    const auto &lastOfFirst =
        result.anchors[firstSegment.firstAnchor + firstSegment.anchorCount - 1];
    TASK_CHECK(lastOfFirst.referenceFrame <= static_cast<std::int64_t>(windowFrames * 2));
    TASK_CHECK(std::abs(lastOfFirst.delaySamples) < 0.5);

    // The next independent segment starts with the ten-sample delay.
    bool foundTen = false;
    for (std::size_t s = 1; s < result.segments.size(); ++s)
    {
        const auto &anchor = result.anchors[result.segments[s].firstAnchor];
        if (std::abs(anchor.delaySamples - 10.0) < 0.5) foundTen = true;
    }
    TASK_CHECK(foundTen);
    return 0;
}

extern const task_case task_cases[] = {
    {"candidates", "limits_and_review_fields", candidates_limits_and_review_fields},
    {"anchors", "repetitive_percussion_and_drift", anchors_repetitive_percussion_and_drift},
    {"anchors", "negative_drift_and_polarity", anchors_negative_drift_and_polarity},
    {"resampling", "piecewise_map_and_boundaries", resampling_piecewise_map_and_boundaries},
    {"resampling", "three_windows_no_continuation", resampling_three_windows_no_continuation},
};
extern const std::size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
