// OfflineAudioAligner regression cases for the task harness.
//
// Three groups, driven by task_support/driver.c:
//   candidates  per-window GCC-PHAT candidate extraction, ordering and gates
//   anchors     reachable-path segments, inferred midpoints and drift chaining
//   resampling  reference-length corrected audio, validity marks and streaming
//
// The signals are generated here: repeated hits, silence and an assumed
// hardware drift, with the time map known in advance so the production result
// is checked against both the map and the rendered waveform.

#include "task_support/check.h"

#include "Analysis/OfflineAudioAligner.h"
#include "Core/FFT.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <random>
#include <vector>

namespace {

using Aligner = dspark::OfflineAudioAligner<float>;
using AResult = Aligner::Result;
using Options = Aligner::Options;

constexpr double kSampleRate = 48000.0;

std::vector<float> whiteNoise(int n, uint32_t seed)
{
    std::mt19937 rng(seed);
    std::normal_distribution<float> gauss(0.0f, 0.5f);
    std::vector<float> v(static_cast<size_t>(n));
    for (float& x : v) x = gauss(rng);
    return v;
}

// Band-limits to the lower eighth of the band, where a four-point stencil is
// accurate, keeping the signal broadband enough for a sharp correlation.
void bandLimit(std::vector<float>& signal)
{
    const int n = static_cast<int>(signal.size());
    dspark::FFTReal<double> fft(static_cast<size_t>(n));
    std::vector<double> work(signal.begin(), signal.end());
    std::vector<double> spectrum(static_cast<size_t>(n + 2), 0.0);
    fft.forward(work.data(), spectrum.data());
    for (int k = 0; k <= n / 2; ++k)
        if (k > n / 8) { spectrum[static_cast<size_t>(2 * k)] = 0.0;
                         spectrum[static_cast<size_t>(2 * k + 1)] = 0.0; }
    fft.inverse(spectrum.data(), work.data());
    for (int i = 0; i < n; ++i) signal[static_cast<size_t>(i)] = static_cast<float>(work[static_cast<size_t>(i)]);
}

// Exact band-limited fractional delay in the frequency domain.
std::vector<float> exactDelay(const std::vector<float>& input, double delay)
{
    const int n = static_cast<int>(input.size());
    dspark::FFTReal<double> fft(static_cast<size_t>(n));
    std::vector<double> work(input.begin(), input.end());
    std::vector<double> spectrum(static_cast<size_t>(n + 2), 0.0);
    fft.forward(work.data(), spectrum.data());
    for (int k = 0; k <= n / 2; ++k)
    {
        std::complex<double> c(spectrum[static_cast<size_t>(2 * k)],
                               spectrum[static_cast<size_t>(2 * k + 1)]);
        c *= std::polar(1.0, -2.0 * dspark::pi<double> * k * delay / n);
        if (k == n / 2) c = std::complex<double>(c.real(), 0.0);
        spectrum[static_cast<size_t>(2 * k)] = c.real();
        spectrum[static_cast<size_t>(2 * k + 1)] = c.imag();
    }
    std::vector<double> out(static_cast<size_t>(n));
    fft.inverse(spectrum.data(), out.data());
    std::vector<float> result(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) result[static_cast<size_t>(i)] = static_cast<float>(out[static_cast<size_t>(i)]);
    return result;
}

AResult alignOnce(const std::vector<float>& ref, const std::vector<float>& del, const Options& options)
{
    const float* rp = ref.data();
    const float* dp = del.data();
    return Aligner::align(dspark::AudioBufferView<const float>(&rp, 1, static_cast<int>(ref.size())),
                          dspark::AudioBufferView<const float>(&dp, 1, static_cast<int>(del.size())),
                          kSampleRate, options);
}

// The deterministic 0 / {0,10} / 10 three-window construction.
struct BreakSignal
{
    static constexpr int frame = 128;
    static constexpr int n = 3 * frame;
    std::vector<float> ref, del;
};

BreakSignal makeBreakSignal()
{
    BreakSignal sig;
    sig.ref.assign(BreakSignal::n, 0.0f);
    sig.del.assign(BreakSignal::n, 0.0f);
    auto noiseA = whiteNoise(BreakSignal::frame, 101u);
    auto noiseB = whiteNoise(BreakSignal::frame, 202u);
    for (int i = 0; i < BreakSignal::frame; ++i)
    {
        // Window 0: independent material at delay 0.
        sig.ref[static_cast<size_t>(i)] = noiseA[static_cast<size_t>(i)];
        sig.del[static_cast<size_t>(i)] = noiseA[static_cast<size_t>(i)];
        // Window 1: period-10 content, so lags 0 and +-10 all match exactly.
        const float periodic = std::sin(2.0f * dspark::pi<float> * (i % 10) / 10.0f);
        sig.ref[static_cast<size_t>(BreakSignal::frame + i)] = periodic;
        sig.del[static_cast<size_t>(BreakSignal::frame + i)] = periodic;
        // Window 2: independent material delivered ten samples late.
        sig.ref[static_cast<size_t>(2 * BreakSignal::frame + i)] = noiseB[static_cast<size_t>(i)];
        if (i >= 10)
            sig.del[static_cast<size_t>(2 * BreakSignal::frame + i)] =
                noiseB[static_cast<size_t>(i - 10)];
    }
    return sig;
}

Options breakOptions()
{
    Options o;
    o.windowSamples = BreakSignal::frame;
    o.hopSamples = BreakSignal::frame;
    o.maxAbsDelaySamples = 12;
    o.maxAnchorDriftSamples = 1.0;
    o.minConfidence = 0.6;
    o.minCandidateSpacingSamples = 5.0;
    return o;
}

bool hasCandidateNear(const Aligner::WindowResult& window, double target, double tolerance)
{
    for (const auto& c : window.candidates)
        if (std::abs(c.delaySamples - target) <= tolerance) return true;
    return false;
}

} // namespace

// ============================================================================
// candidates
// ============================================================================

// At most three candidates per window, all inside the absolute delay cap and
// above the confidence gate, and every kept pair separated on the refined
// delay by at least the requested spacing.
static int candidates_respect_cap_gate_and_spacing()
{
    constexpr int n = 4096;
    auto ref = whiteNoise(n, 7u);
    auto del = exactDelay(ref, 7.5);
    Options o;
    o.windowSamples = 256;
    o.hopSamples = 128;
    o.maxAbsDelaySamples = 16;
    o.maxAnchorDriftSamples = 2.0;
    o.minConfidence = 0.5;
    o.minCandidateSpacingSamples = 6.0;
    const auto r = alignOnce(ref, del, o);
    TASK_CHECK(r.valid);
    TASK_CHECK(!r.windows.empty());
    for (const auto& w : r.windows)
    {
        TASK_CHECK(static_cast<int>(w.candidates.size()) <= 3);
        for (const auto& c : w.candidates)
        {
            TASK_CHECK(std::abs(c.delaySamples) <= static_cast<double>(o.maxAbsDelaySamples) + 1e-9);
            TASK_CHECK(c.confidence >= o.minConfidence - 1e-9);
            TASK_CHECK(std::abs((c.deliverySample - static_cast<double>(w.center))
                                - c.delaySamples) < 1e-9);
        }
        for (size_t i = 0; i < w.candidates.size(); ++i)
            for (size_t j = i + 1; j < w.candidates.size(); ++j)
                TASK_CHECK(std::abs(w.candidates[i].delaySamples
                                    - w.candidates[j].delaySamples)
                           >= o.minCandidateSpacingSamples - 1e-9);
    }
    return 0;
}

// The repeated-beat ambiguity leaves both delays in the middle window, while
// the first window holds only delay 0 and the last only delay 10.
static int candidates_repeated_hit_keeps_both_beats()
{
    const auto sig = makeBreakSignal();
    const auto r = alignOnce(sig.ref, sig.del, breakOptions());
    TASK_CHECK(r.valid);
    TASK_CHECK(r.windows.size() == 3);
    TASK_CHECK(hasCandidateNear(r.windows[0], 0.0, 0.5));
    TASK_CHECK(hasCandidateNear(r.windows[1], 0.0, 0.6));
    TASK_CHECK(hasCandidateNear(r.windows[1], 10.0, 0.6));
    TASK_CHECK(hasCandidateNear(r.windows[2], 10.0, 0.6));
    return 0;
}

// Window centres advance by the hop, and the delivery coordinate is the
// reference centre plus the refined delay for every published candidate.
static int candidates_centers_advance_by_hop()
{
    constexpr int n = 2048;
    auto ref = whiteNoise(n, 13u);
    auto del = exactDelay(ref, 4.0);
    Options o;
    o.windowSamples = 256;
    o.hopSamples = 128;
    o.maxAbsDelaySamples = 16;
    o.maxAnchorDriftSamples = 2.0;
    o.minConfidence = 0.5;
    o.minCandidateSpacingSamples = 6.0;
    const auto r = alignOnce(ref, del, o);
    TASK_CHECK(r.windows.size() >= 5);
    for (size_t i = 1; i < r.windows.size(); ++i)
        TASK_CHECK(r.windows[i].center - r.windows[i - 1].center == o.hopSamples);
    for (const auto& w : r.windows)
        for (const auto& c : w.candidates)
            TASK_CHECK(std::abs(c.deliverySample - (static_cast<double>(w.center) + c.delaySamples))
                       < 1e-9);
    return 0;
}

// A confidence gate above what the material scores empties every window.
static int candidates_confidence_gate_discards()
{
    constexpr int n = 2048;
    auto ref = whiteNoise(n, 31u);
    auto del = exactDelay(ref, 3.0);
    Options o = breakOptions();
    o.windowSamples = 256;
    o.hopSamples = 128;
    o.minConfidence = 0.999999;
    const auto r = alignOnce(ref, del, o);
    TASK_CHECK(r.valid);
    bool anyCandidate = false;
    for (const auto& w : r.windows) anyCandidate = anyCandidate || !w.empty();
    TASK_CHECK(!anyCandidate);
    return 0;
}

// ============================================================================
// anchors
// ============================================================================

// Required break: with a per-window drift limit of one sample, windows one and
// two connect through delay 0, but window three's delay 10 cannot be reached,
// so the first segment ends at window two and window three starts its own.
static int anchors_path_reaches_two_windows_then_breaks()
{
    const auto sig = makeBreakSignal();
    const auto r = alignOnce(sig.ref, sig.del, breakOptions());
    TASK_CHECK(r.segments.size() >= 2);

    const auto& first = r.segments[0].anchors;
    TASK_CHECK(first.size() == 2);
    TASK_CHECK(!first[0].inferred && !first[1].inferred);
    TASK_CHECK(first[0].referenceSample == BreakSignal::frame / 2);
    TASK_CHECK(first[1].referenceSample == BreakSignal::frame + BreakSignal::frame / 2);
    TASK_CHECK(std::abs(first[0].delaySamples) < 0.5);
    TASK_CHECK(std::abs(first[1].delaySamples) < 0.5);

    // No anchor of the first segment may sit at the third window centre.
    const int64_t thirdCenter = 2 * BreakSignal::frame + BreakSignal::frame / 2;
    for (const auto& a : first) TASK_CHECK(a.referenceSample != thirdCenter);

    const auto& second = r.segments[1].anchors;
    TASK_CHECK(!second.empty());
    TASK_CHECK(second.front().referenceSample == thirdCenter);
    TASK_CHECK(std::abs(second.front().delaySamples - 10.0) < 0.6);
    return 0;
}

// One fully empty window is jumped over: a single segment gains one inferred
// anchor at the linear midpoint, carrying no score, between two real anchors.
static int anchors_single_empty_window_gets_midpoint()
{
    constexpr int n = 1200, delay = 4;
    auto ref = whiteNoise(n, 9u);
    std::vector<float> del(static_cast<size_t>(n), 0.0f);
    for (int i = delay; i < n; ++i) del[static_cast<size_t>(i)] = ref[static_cast<size_t>(i - delay)];
    // Window centres for frame 256 / hop 128 include 512, spanning 384..640.
    for (int i = 384; i < 640; ++i) { ref[static_cast<size_t>(i)] = 0.0f; del[static_cast<size_t>(i)] = 0.0f; }

    Options o;
    o.windowSamples = 256;
    o.hopSamples = 128;
    o.maxAbsDelaySamples = 16;
    o.maxAnchorDriftSamples = 2.0;
    o.minConfidence = 0.5;
    o.minCandidateSpacingSamples = 6.0;
    const auto r = alignOnce(ref, del, o);

    TASK_CHECK(r.segments.size() == 1);
    const auto& anchors = r.segments[0].anchors;
    int inferred = 0, inferredIndex = -1;
    for (size_t i = 0; i < anchors.size(); ++i)
        if (anchors[i].inferred) { ++inferred; inferredIndex = static_cast<int>(i); }
    TASK_CHECK(inferred == 1);
    TASK_CHECK(inferredIndex > 0 && inferredIndex + 1 < static_cast<int>(anchors.size()));
    const auto& mid = anchors[static_cast<size_t>(inferredIndex)];
    TASK_CHECK(mid.referenceSample == 512);
    TASK_CHECK(mid.confidence == 0.0);
    const auto& before = anchors[static_cast<size_t>(inferredIndex - 1)];
    const auto& after = anchors[static_cast<size_t>(inferredIndex + 1)];
    TASK_CHECK(!before.inferred && !after.inferred);
    TASK_CHECK(std::abs(mid.deliverySample
                        - 0.5 * (before.deliverySample + after.deliverySample)) < 1e-9);
    return 0;
}

// A long blank (three or more empty windows) cannot be jumped: it splits into
// two segments and inserts no inferred anchor across the blank.
static int anchors_long_blank_splits_without_inferred_anchor()
{
    constexpr int n = 1600, delay = 5;
    auto ref = whiteNoise(n, 17u);
    std::vector<float> del(static_cast<size_t>(n), 0.0f);
    for (int i = delay; i < n; ++i) del[static_cast<size_t>(i)] = ref[static_cast<size_t>(i - delay)];
    for (int i = 384; i < 1024; ++i) { ref[static_cast<size_t>(i)] = 0.0f; del[static_cast<size_t>(i)] = 0.0f; }

    Options o;
    o.windowSamples = 256;
    o.hopSamples = 128;
    o.maxAbsDelaySamples = 16;
    o.maxAnchorDriftSamples = 2.0;
    o.minConfidence = 0.5;
    o.minCandidateSpacingSamples = 6.0;
    const auto r = alignOnce(ref, del, o);

    TASK_CHECK(r.segments.size() >= 2);
    for (const auto& segment : r.segments)
        for (const auto& a : segment.anchors) TASK_CHECK(!a.inferred);
    TASK_CHECK(r.segments.back().anchors.back().referenceSample > r.segments.front().anchors.back().referenceSample);
    return 0;
}

// A piecewise-integer hardware drift is tracked inside one segment: every real
// anchor matches the known delay map and the delivery positions strictly grow.
static int anchors_drift_follows_known_time_map()
{
    constexpr int n = 8192;
    auto source = whiteNoise(n, 41u);
    bandLimit(source);
    auto ref = source;
    std::vector<float> del(static_cast<size_t>(n), 0.0f);
    const auto mapDelay = [](int position) { return 20 + position / 1000; };
    for (int x = 0; x < n; ++x)
    {
        const int d = mapDelay(x);
        if (x - d >= 0) del[static_cast<size_t>(x)] = ref[static_cast<size_t>(x - d)];
    }

    Options o;
    o.windowSamples = 512;
    o.hopSamples = 256;
    o.maxAbsDelaySamples = 64;
    o.maxAnchorDriftSamples = 2.0;
    o.minConfidence = 0.5;
    o.minCandidateSpacingSamples = 8.0;
    const auto r = alignOnce(ref, del, o);

    TASK_CHECK(r.segments.size() == 1);
    const auto& anchors = r.segments[0].anchors;
    TASK_CHECK(anchors.size() >= 5);
    double previousDelivery = -1.0;
    for (const auto& a : anchors)
    {
        TASK_CHECK(!a.inferred);
        const double expected = static_cast<double>(mapDelay(static_cast<int>(a.referenceSample)));
        TASK_CHECK(std::abs(a.delaySamples - expected) < 0.6);
        TASK_CHECK(a.deliverySample > previousDelivery);
        previousDelivery = a.deliverySample;
    }
    return 0;
}

// ============================================================================
// resampling
// ============================================================================

// The corrected buffer and validity mask are the reference length; every
// invalid position holds an exact zero.
static int resampling_reference_length_and_zero_invalid()
{
    constexpr int n = 2048;
    auto ref = whiteNoise(n, 5u);
    auto del = exactDelay(ref, 6.25);
    Options o;
    o.windowSamples = 256;
    o.hopSamples = 128;
    o.maxAbsDelaySamples = 16;
    o.maxAnchorDriftSamples = 2.0;
    o.minConfidence = 0.5;
    o.minCandidateSpacingSamples = 6.0;
    const auto r = alignOnce(ref, del, o);

    TASK_CHECK(r.referenceLength == n);
    TASK_CHECK(static_cast<int>(r.corrected.size()) == n);
    TASK_CHECK(static_cast<int>(r.validSamples.size()) == n);
    for (int i = 0; i < n; ++i)
        if (!r.validSamples[static_cast<size_t>(i)])
            TASK_CHECK(r.corrected[static_cast<size_t>(i)] == 0.0f);
    return 0;
}

// A constant fractional delay on band-limited material is reconstructed to a
// small error over the deep interior, where every four-point stencil is valid.
static int resampling_bandlimited_fractional_delay_reconstructs()
{
    constexpr int n = 4096;
    auto ref = whiteNoise(n, 3u);
    bandLimit(ref);
    auto del = exactDelay(ref, 3.25);
    Options o;
    o.windowSamples = 256;
    o.hopSamples = 128;
    o.maxAbsDelaySamples = 16;
    o.maxAnchorDriftSamples = 2.0;
    o.minConfidence = 0.5;
    o.minCandidateSpacingSamples = 6.0;
    const auto r = alignOnce(ref, del, o);

    double energy = 0.0, error = 0.0;
    int counted = 0;
    for (int i = 256; i < n - 256; ++i)
    {
        TASK_CHECK(r.validSamples[static_cast<size_t>(i)]);
        const double e = static_cast<double>(r.corrected[static_cast<size_t>(i)])
                       - static_cast<double>(ref[static_cast<size_t>(i)]);
        error += e * e;
        energy += static_cast<double>(ref[static_cast<size_t>(i)])
                * static_cast<double>(ref[static_cast<size_t>(i)]);
        ++counted;
    }
    TASK_CHECK(counted > 0);
    TASK_CHECK(std::sqrt(error / counted) < 0.02);
    TASK_CHECK(energy > 0.0);
    return 0;
}

// A late delivery leaves the final samples without an in-bounds four-point
// stencil: they come out zero and invalid rather than reading past the end.
static int resampling_stencil_past_delivery_end_is_invalid()
{
    constexpr int n = 2048, delay = 12;
    auto ref = whiteNoise(n, 27u);
    std::vector<float> del(static_cast<size_t>(n), 0.0f);
    for (int i = delay; i < n; ++i) del[static_cast<size_t>(i)] = ref[static_cast<size_t>(i - delay)];
    Options o;
    o.windowSamples = 256;
    o.hopSamples = 128;
    o.maxAbsDelaySamples = 16;
    o.maxAnchorDriftSamples = 2.0;
    o.minConfidence = 0.5;
    o.minCandidateSpacingSamples = 6.0;
    const auto r = alignOnce(ref, del, o);

    bool foundInvalidZero = false;
    for (int i = n - 40; i < n; ++i)
        if (!r.validSamples[static_cast<size_t>(i)])
        {
            foundInvalidZero = true;
            TASK_CHECK(r.corrected[static_cast<size_t>(i)] == 0.0f);
        }
    TASK_CHECK(foundInvalidZero);
    return 0;
}

// Feeding the two tracks block by block and then taking the offline result
// reproduces the one-shot call exactly, and polarity is reported not fixed.
static int resampling_block_feeding_matches_whole_and_reports_polarity()
{
    constexpr int n = 2048, delay = 7;
    auto base = whiteNoise(n, 53u);
    bandLimit(base);
    std::vector<float> ref = base;
    std::vector<float> del(static_cast<size_t>(n), 0.0f);
    for (int i = delay; i < n; ++i) del[static_cast<size_t>(i)] = -0.7f * ref[static_cast<size_t>(i - delay)];

    Options o;
    o.windowSamples = 256;
    o.hopSamples = 128;
    o.maxAbsDelaySamples = 16;
    o.maxAnchorDriftSamples = 2.0;
    o.minConfidence = 0.5;
    o.minCandidateSpacingSamples = 6.0;
    const auto whole = alignOnce(ref, del, o);
    TASK_CHECK(whole.valid);
    TASK_CHECK(whole.inverted);

    for (const int block : { 1, 333, 1024 })
    {
        Aligner aligner;
        aligner.prepare(kSampleRate, o);
        for (int p = 0; p < n; p += block)
        {
            const int len = std::min(block, n - p);
            const float* rp = ref.data() + p;
            const float* dp = del.data() + p;
            aligner.push(dspark::AudioBufferView<const float>(&rp, 1, len),
                         dspark::AudioBufferView<const float>(&dp, 1, len));
        }
        const auto streamed = aligner.finish();
        TASK_CHECK(streamed.valid);
        TASK_CHECK(streamed.inverted == whole.inverted);
        TASK_CHECK(streamed.segments.size() == whole.segments.size());
        TASK_CHECK(streamed.corrected.size() == whole.corrected.size());
        for (size_t i = 0; i < whole.corrected.size(); ++i)
        {
            TASK_CHECK(streamed.corrected[i] == whole.corrected[i]);
            TASK_CHECK(streamed.validSamples[i] == whole.validSamples[i]);
        }
        TASK_CHECK(streamed.segments[0].anchors.size() == whole.segments[0].anchors.size());
        for (size_t i = 0; i < whole.segments[0].anchors.size(); ++i)
            TASK_CHECK(std::abs(streamed.segments[0].anchors[i].delaySamples
                                - whole.segments[0].anchors[i].delaySamples) < 1e-9);
    }
    return 0;
}

const struct task_case task_cases[] = {
    { "candidates", "cap_gate_spacing", candidates_respect_cap_gate_and_spacing },
    { "candidates", "repeated_hit_both_beats", candidates_repeated_hit_keeps_both_beats },
    { "candidates", "centers_advance_by_hop", candidates_centers_advance_by_hop },
    { "candidates", "confidence_gate_discards", candidates_confidence_gate_discards },
    { "anchors", "two_windows_then_break", anchors_path_reaches_two_windows_then_breaks },
    { "anchors", "single_empty_window_midpoint", anchors_single_empty_window_gets_midpoint },
    { "anchors", "long_blank_splits", anchors_long_blank_splits_without_inferred_anchor },
    { "anchors", "drift_follows_known_map", anchors_drift_follows_known_time_map },
    { "resampling", "reference_length_zero_invalid", resampling_reference_length_and_zero_invalid },
    { "resampling", "bandlimited_fractional_reconstruction", resampling_bandlimited_fractional_delay_reconstructs },
    { "resampling", "stencil_past_end_invalid", resampling_stencil_past_delivery_end_is_invalid },
    { "resampling", "block_feeding_and_polarity", resampling_block_feeding_matches_whole_and_reports_polarity },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
