// task_support/feature_check.cpp
//
// Regression entry for the offline segmented alignment component beside
// Analysis/DelayEstimator.h (Analysis/OfflineAlignment.h).
//
// Registered with the task_support/check.h driver: every case returns int and
// reports through TASK_CHECK; the driver supplies main(). The required groups
// are candidates, anchors and resampling (see task_support/driver.c).

#include "check.h"

#include "Analysis/OfflineAlignment.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>

using dspark::AudioBufferView;
using dspark::OfflineAlignment;

namespace {

constexpr double kSr = 48000.0;
constexpr double kPi = 3.1415926535897932384626433832795;

using AlignF = OfflineAlignment<float>;
using AlignD = OfflineAlignment<double>;

/// Deterministic LCG noise (the same generator family as task_support/baseline.cpp).
std::vector<float> lcgNoise(int n, unsigned seed)
{
    std::vector<float> a(static_cast<std::size_t>(n));
    unsigned s = seed;
    for (int i = 0; i < n; ++i)
    {
        s = 1664525u * s + 1013904223u;
        a[static_cast<std::size_t>(i)] =
            static_cast<float>(static_cast<int>(s >> 16) - 32768) / 32768.0f;
    }
    return a;
}

/// Known assumed-hardware drift map used by the PCM regression: the delivery
/// coordinate matching reference coordinate r is q(r) = r + delta(r). It starts
/// twenty-odd samples late and then drifts slowly with a small smooth wobble.
double knownDelta(double r, double n)
{
    return 23.0 + 18.0 * (r / n) + 2.0 * std::sin(2.0 * kPi * r / (n * 0.30));
}

struct Exhibition
{
    std::vector<float> reference;
    std::vector<float> delivery;
    int referenceSamples = 0;
    int deliverySamples = 0;
};

/**
 * Builds two same-rate PCM tracks with continuous tonal/noise bed, intermittent
 * repeated drum strikes (including a close double-strike that creates a
 * second correlation period), digital silence gaps and a delivery rendered
 * through the known time map with independent linear interpolation.
 */
Exhibition makeExhibition(int n, unsigned seed)
{
    Exhibition ex;
    ex.referenceSamples = n;
    ex.reference.assign(static_cast<std::size_t>(n), 0.0f);

    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> uni(-1.0, 1.0);

    // Continuous bed: heavily low-passed noise plus slow sustained pads so every
    // non-silent window carries broad timing information.
    double lp = 0.0;
    for (int i = 0; i < n; ++i)
    {
        const double w = uni(rng);
        lp = 0.985 * lp + 0.015 * w;
        double pad = 0.0;
        pad += 0.05 * std::sin(2.0 * kPi * 220.0 * i / kSr);
        pad += 0.04 * std::sin(2.0 * kPi * 277.18 * i / kSr + 0.7);
        pad += 0.03 * std::sin(2.0 * kPi * 329.63 * i / kSr + 1.3);
        const double env = 0.6 + 0.4 * std::sin(2.0 * kPi * i / (kSr * 2.0));
        ex.reference[static_cast<std::size_t>(i)] = static_cast<float>(1.2 * lp + pad * env);
    }

    // Kick with pitch drop and a noise attack; `companion` adds a near
    // identical second strike 128 samples later (the repeated-hit ambiguity).
    auto addKick = [&](int t, double amp, int companion)
    {
        for (int k = 0; k < 4000 && t + k < n; ++k)
        {
            const double e = std::exp(-k / 220.0);
            const double f = 120.0 * std::exp(-k / 120.0) + 45.0;
            const double phase = 2.0 * kPi * f * k / kSr;
            ex.reference[static_cast<std::size_t>(t + k)] +=
                static_cast<float>(amp * e * std::sin(phase));
            if (k < 40)
                ex.reference[static_cast<std::size_t>(t + k)] +=
                    static_cast<float>(amp * 0.5 * std::exp(-k / 40.0) * uni(rng));
        }
        if (companion)
        {
            const int t2 = t + 128;
            for (int k = 0; k < 1500 && t2 + k < n; ++k)
            {
                const double e = std::exp(-k / 120.0);
                ex.reference[static_cast<std::size_t>(t2 + k)] +=
                    static_cast<float>(amp * 0.7 * e *
                                       std::sin(2.0 * kPi * 90.0 * k / kSr));
            }
        }
    };
    for (int t = 4800; t < n - 4000; t += 19200) addKick(t, 0.9, 1);
    for (const int t : {26000, 71000, 128000, 196000, 222000}) addKick(t, 0.7, 1);

    // Digital silence: a long gap that separates segments and a shorter gap
    // that no single window can fully contain.
    auto silence = [&](int a, int b)
    {
        for (int i = a; i < b && i < n; ++i)
            ex.reference[static_cast<std::size_t>(i)] = 0.0f;
    };
    silence(150000, 174000);
    silence(96000, 98600);

    double peak = 0.0;
    for (float v : ex.reference) peak = std::max(peak, static_cast<double>(std::abs(v)));
    for (float& v : ex.reference) v = static_cast<float>(v * (0.8 / peak));

    // Render the delivery through the known map using linear interpolation,
    // deliberately a different interpolator than the aligner's Catmull-Rom.
    const int m = n + 128;
    ex.deliverySamples = m;
    ex.delivery.assign(static_cast<std::size_t>(m), 0.0f);
    auto inverseMap = [&](int j) -> double
    {
        double lo = -60.0, hi = static_cast<double>(n);
        for (int it = 0; it < 40; ++it)
        {
            const double mid = 0.5 * (lo + hi);
            const double q = mid + knownDelta(mid, static_cast<double>(n));
            if (q < j) lo = mid; else hi = mid;
        }
        return 0.5 * (lo + hi);
    };
    for (int j = 0; j < m; ++j)
    {
        const double r = inverseMap(j);
        if (r < 0.0 || r >= n - 1) continue;
        const int ri = static_cast<int>(std::floor(r));
        const double t = r - ri;
        const double v = static_cast<double>(ex.reference[static_cast<std::size_t>(ri)]) * (1.0 - t)
                       + static_cast<double>(ex.reference[static_cast<std::size_t>(ri + 1)]) * t;
        ex.delivery[static_cast<std::size_t>(j)] = static_cast<float>(0.92 * v);
    }
    return ex;
}

AlignF::Options regressionOptions()
{
    AlignF::Options o;
    o.windowSamples = 4096;
    o.stepSamples = 1024;
    o.maxAbsDelaySamples = 256;
    o.maxDriftSamples = 2.0;
    o.minConfidence = 0.35;
    o.minCandidateSpacing = 32.0;
    return o;
}

AlignF::Result runOneShot(const std::vector<float>& ref, const std::vector<float>& del,
                          const AlignF::Options& o)
{
    const float* rp = ref.data();
    const float* dp = del.data();
    return AlignF::align(AudioBufferView<const float>(&rp, 1, static_cast<int>(ref.size())),
                          AudioBufferView<const float>(&dp, 1, static_cast<int>(del.size())),
                          kSr, o);
}

/// Structural invariants that every returned window's candidates must satisfy.
int checkCandidateInvariants(const AlignF::Result& r, const AlignF::Options& o)
{
    for (std::size_t k = 0; k < r.windows.size(); ++k)
    {
        const auto& cs = r.windows[k];
        TASK_CHECK(cs.size() <= 3);
        for (std::size_t i = 0; i < cs.size(); ++i)
        {
            const AlignF::Candidate& c = cs[i];
            TASK_CHECK(std::isfinite(c.delaySamples));
            TASK_CHECK(std::abs(c.delaySamples) <= static_cast<double>(o.maxAbsDelaySamples) + 1e-9);
            TASK_CHECK(c.confidence >= o.minConfidence - 1e-12);
            TASK_CHECK(c.confidence <= 1.0 + 1e-9);
            TASK_CHECK(c.generationOrder == static_cast<int>(i));
            TASK_CHECK(std::abs(c.deliveryPosition - (c.referencePosition + c.delaySamples)) < 1e-9);
            if (i > 0)
            {
                TASK_CHECK(cs[i - 1].peakStrength >= c.peakStrength - 1e-12);
                TASK_CHECK(std::abs(c.delaySamples - cs[i - 1].delaySamples) >=
                           o.minCandidateSpacing - 1e-9);
            }
            for (std::size_t j = 0; j < i; ++j)
                TASK_CHECK(std::abs(c.delaySamples - cs[j].delaySamples) >=
                           o.minCandidateSpacing - 1e-9);
        }
    }
    return 0;
}

} // namespace

// ============================================================================
// candidates group
// ============================================================================

// Per-window extraction reuses the cross-spectrum plus sub-sample refinement:
// a clean shift is recovered exactly, polarity is reported, the repeated-strike
// window yields the ordered separated candidates, and the confidence / delay
// gates and spacing rule behave as specified.
static int case_candidates_window_rules(void)
{
    const int W = 4096;

    // 1) Clean exact integer shift of deterministic noise.
    {
        std::vector<float> a = lcgNoise(W, 7u);
        std::vector<float> b(static_cast<std::size_t>(W), 0.0f);
        for (int i = 23; i < W; ++i) b[static_cast<std::size_t>(i)] = a[static_cast<std::size_t>(i - 23)];
        AlignF::Options o;
        o.windowSamples = W; o.stepSamples = 1024; o.maxAbsDelaySamples = 256;
        o.minConfidence = 0.5; o.minCandidateSpacing = 16.0;
        AlignF::Result r = runOneShot(a, b, o);
        TASK_CHECK(r.valid);
        TASK_CHECK(r.windows.size() == 1);
        const auto& cs = r.windows[0];
        TASK_CHECK(cs.size() == 1);
        TASK_CHECK(std::abs(cs[0].referencePosition - 2048.0) < 1e-9);
        TASK_CHECK(std::abs(cs[0].delaySamples - 23.0) < 0.05);
        TASK_CHECK(cs[0].confidence > 0.9);
        TASK_CHECK(!cs[0].inverted);
        TASK_CHECK(!r.inverted);
        TASK_CHECK(checkCandidateInvariants(r, o) == 0);
    }

    // 2) Polarity inversion is reported on the candidate and the result.
    {
        std::vector<float> a = lcgNoise(W, 7u);
        std::vector<float> b(static_cast<std::size_t>(W), 0.0f);
        for (int i = 23; i < W; ++i) b[static_cast<std::size_t>(i)] = -a[static_cast<std::size_t>(i - 23)];
        AlignF::Options o;
        o.windowSamples = W; o.stepSamples = 1024; o.maxAbsDelaySamples = 256;
        o.minConfidence = 0.5; o.minCandidateSpacing = 16.0;
        AlignF::Result r = runOneShot(a, b, o);
        TASK_CHECK(r.valid);
        TASK_CHECK(r.inverted);
        TASK_CHECK(r.windows[0][0].inverted);
        TASK_CHECK(std::abs(r.windows[0][0].delaySamples - 23.0) < 0.05);
    }

    // 3) Two identical strike pairs 128 samples apart make three peaks: the
    //    true 23-sample alignment (strongest) and the +-128 cross alignments.
    {
        std::vector<float> a(static_cast<std::size_t>(W), 0.0f);
        std::vector<float> b(static_cast<std::size_t>(W), 0.0f);
        auto burst = [](std::vector<float>& x, int t, float amp)
        {
            for (int k = 0; k < 200 && t + k < static_cast<int>(x.size()); ++k)
                x[static_cast<std::size_t>(t + k)] +=
                    amp * std::exp(-k / 30.0f) * std::sin(2.0f * static_cast<float>(kPi) * 90.0f * k /
                                                          static_cast<float>(kSr));
        };
        burst(a, 1200, 1.0f); burst(a, 1328, 0.9f);
        burst(a, 2600, 0.8f); burst(a, 2728, 0.7f);
        for (int i = 23; i < W; ++i) b[static_cast<std::size_t>(i)] = a[static_cast<std::size_t>(i - 23)];

        AlignF::Options o;
        o.windowSamples = W; o.stepSamples = 1024; o.maxAbsDelaySamples = 256;
        o.minConfidence = 0.3; o.minCandidateSpacing = 1.0;
        AlignF::Result r = runOneShot(a, b, o);
        TASK_CHECK(r.valid);
        const auto& cs = r.windows[0];
        TASK_CHECK(cs.size() == 3);
        TASK_CHECK(std::abs(cs[0].delaySamples - 23.0) < 0.05);
        TASK_CHECK(cs[0].peakStrength >= cs[1].peakStrength);
        TASK_CHECK(cs[1].peakStrength >= cs[2].peakStrength);
        bool hasMinus105 = false, hasPlus151 = false;
        for (const auto& c : cs)
        {
            if (std::abs(c.coarseDelaySamples - (-105.0)) <= 2.0) hasMinus105 = true;
            if (std::abs(c.coarseDelaySamples - 151.0) <= 2.0) hasPlus151 = true;
        }
        TASK_CHECK(hasMinus105);
        TASK_CHECK(hasPlus151);
        TASK_CHECK(checkCandidateInvariants(r, o) == 0);

        // With a wide refined-delay spacing and the confidence gate, the two
        // close cross-period candidates are suppressed around the true peak.
        AlignF::Options wide = o;
        wide.minConfidence = 0.5;
        wide.minCandidateSpacing = 200.0;
        AlignF::Result rw = runOneShot(a, b, wide);
        const auto& cw = rw.windows[0];
        TASK_CHECK(cw.size() == 1);
        TASK_CHECK(std::abs(cw[0].delaySamples - 23.0) < 0.05);
        TASK_CHECK(checkCandidateInvariants(rw, wide) == 0);
    }

    // 4) Unrelated material passes no confidence gate; a delay outside the
    //    absolute search bound with a high gate yields no segment.
    {
        std::vector<float> a = lcgNoise(W, 11u);
        std::vector<float> b = lcgNoise(W, 99u);
        AlignF::Options o;
        o.windowSamples = W; o.stepSamples = 1024; o.maxAbsDelaySamples = 256;
        o.minConfidence = 0.5; o.minCandidateSpacing = 16.0;
        AlignF::Result r = runOneShot(a, b, o);
        TASK_CHECK(!r.valid);
        std::size_t total = 0;
        for (const auto& win : r.windows) total += win.size();
        TASK_CHECK(total == 0);
    }
    {
        std::vector<float> a = lcgNoise(W, 7u);
        std::vector<float> b(static_cast<std::size_t>(W), 0.0f);
        for (int i = 100; i < W; ++i) b[static_cast<std::size_t>(i)] = a[static_cast<std::size_t>(i - 100)];
        AlignF::Options o;
        o.windowSamples = W; o.stepSamples = 1024; o.maxAbsDelaySamples = 10;
        o.minConfidence = 0.9; o.minCandidateSpacing = 1.0;
        AlignF::Result r = runOneShot(a, b, o);
        TASK_CHECK(!r.valid);
    }
    return 0;
}

// ============================================================================
// anchors group
// ============================================================================

// The exact connectivity regression from the task: three consecutive windows
// carry delays 0, {0,10}, 10 with drift limit 1. The first two windows have one
// reachable path (0 -> 0) which cannot continue to the third window; the
// unconnected third window starts its own segment.
static int case_anchors_three_window_drift_split(void)
{
    AlignF::Options o;
    o.maxDriftSamples = 1.0;
    o.minCandidateSpacing = 1.0;
    o.minConfidence = 0.0;

    std::vector<std::vector<AlignF::Candidate>> windows(3);
    windows[0].push_back(AlignF::Candidate{});
    windows[0][0].referencePosition = 1000.0;
    windows[0][0].delaySamples = 0.0;
    windows[0][0].deliveryPosition = 1000.0;
    windows[0][0].confidence = 0.9;
    windows[0][0].generationOrder = 0;
    windows[0][0].peakStrength = 1.0;

    windows[1].push_back(AlignF::Candidate{});
    windows[1][0].referencePosition = 1256.0;
    windows[1][0].delaySamples = 0.0;
    windows[1][0].deliveryPosition = 1256.0;
    windows[1][0].confidence = 0.9;
    windows[1][0].generationOrder = 0;
    windows[1][0].peakStrength = 1.0;
    windows[1].push_back(AlignF::Candidate{});
    windows[1][1].referencePosition = 1256.0;
    windows[1][1].delaySamples = 10.0;
    windows[1][1].deliveryPosition = 1266.0;
    windows[1][1].confidence = 0.8;
    windows[1][1].generationOrder = 1;
    windows[1][1].peakStrength = 0.5;

    windows[2].push_back(AlignF::Candidate{});
    windows[2][0].referencePosition = 1512.0;
    windows[2][0].delaySamples = 10.0;
    windows[2][0].deliveryPosition = 1522.0;
    windows[2][0].confidence = 0.9;
    windows[2][0].generationOrder = 0;
    windows[2][0].peakStrength = 1.0;

    const std::vector<AlignF::Segment> segments = AlignF::planSegments(windows, o);
    TASK_CHECK(segments.size() == 2);

    const AlignF::Segment& first = segments[0];
    TASK_CHECK(first.firstWindow == 0);
    TASK_CHECK(first.lastWindow == 1);
    TASK_CHECK(first.anchors.size() == 2);
    TASK_CHECK(!first.anchors[0].inferred && !first.anchors[1].inferred);
    TASK_CHECK(std::abs(first.anchors[0].delaySamples - 0.0) < 1e-12);
    TASK_CHECK(std::abs(first.anchors[1].delaySamples - 0.0) < 1e-12);
    TASK_CHECK(first.anchors[0].windowIndex == 0 && first.anchors[1].windowIndex == 1);
    TASK_CHECK(std::abs(first.totalConfidence - 1.8) < 1e-12);

    const AlignF::Segment& second = segments[1];
    TASK_CHECK(second.firstWindow == 2 && second.lastWindow == 2);
    TASK_CHECK(second.anchors.size() == 1);
    TASK_CHECK(!second.anchors[0].inferred);
    TASK_CHECK(std::abs(second.anchors[0].delaySamples - 10.0) < 1e-12);

    // Explicitly: no segment spans all three windows from the origin.
    bool pathReachesThird = false;
    for (const auto& s : segments)
        if (s.firstWindow == 0 && s.lastWindow == 2) pathReachesThird = true;
    TASK_CHECK(!pathReachesThird);

    // The decoy at window 1 (delay 10) does connect to window 2's delay 10,
    // but it is unreachable from the segment origin under drift 1: this is why
    // the first path closes after window 1.
    return 0;
}

// Gap bridging (one empty window -> twice the drift cap + inferred midpoint),
// long-blank splitting and the strict delivery-coordinate increase rule.
static int case_anchors_gap_and_coordinate_rules(void)
{
    auto cand = [](double r, double d, double conf = 0.9, int order = 0)
    {
        AlignF::Candidate c;
        c.referencePosition = r;
        c.delaySamples = d;
        c.deliveryPosition = r + d;
        c.confidence = conf;
        c.generationOrder = order;
        c.peakStrength = 1.0;
        return c;
    };

    // One empty grid window between windows 0 and 2: drift 2 allows |3-0|=3
    // under the doubled cap 4, and the midpoint anchor is inserted.
    {
        AlignF::Options o; o.maxDriftSamples = 2.0;
        std::vector<std::vector<AlignF::Candidate>> w(3);
        w[0].push_back(cand(0.0, 0.0));
        w[2].push_back(cand(2048.0, 3.0));
        auto segs = AlignF::planSegments(w, o);
        TASK_CHECK(segs.size() == 1);
        const auto& a = segs[0].anchors;
        TASK_CHECK(a.size() == 3);
        TASK_CHECK(!a[0].inferred && a[1].inferred && !a[2].inferred);
        TASK_CHECK(std::abs(a[1].referencePosition - 1024.0) < 1e-9);
        TASK_CHECK(std::abs(a[1].deliveryPosition - (0.0 + 2051.0) / 2.0) < 1e-9);
        TASK_CHECK(std::abs(a[1].delaySamples - 1.5) < 1e-9);
        TASK_CHECK(a[1].confidence == 0.0);
        TASK_CHECK(a[1].windowIndex == -1 && a[1].candidateOrder == -1);
        TASK_CHECK(segs[0].totalConfidence > 1.7);

        // Same map with drift 1: doubled cap is 2 < 3 -> hard split.
        o.maxDriftSamples = 1.0;
        auto split = AlignF::planSegments(w, o);
        TASK_CHECK(split.size() == 2);
        TASK_CHECK(split[0].anchors.size() == 1 && split[1].anchors.size() == 1);
    }

    // Two empty windows (grid gap 3) are a long blank even with a huge drift.
    {
        AlignF::Options o; o.maxDriftSamples = 100.0;
        std::vector<std::vector<AlignF::Candidate>> w(4);
        w[0].push_back(cand(0.0, 0.0));
        w[3].push_back(cand(3000.0, 5.0));
        auto segs = AlignF::planSegments(w, o);
        TASK_CHECK(segs.size() == 2);
    }

    // Delivery coordinates must increase strictly even when drift is allowed.
    {
        AlignF::Options o; o.maxDriftSamples = 1000.0;
        std::vector<std::vector<AlignF::Candidate>> w(2);
        w[0].push_back(cand(1000.0, 100.0)); // q = 1100
        w[1].push_back(cand(1100.0, -50.0)); // q = 1050 (goes backwards)
        auto segs = AlignF::planSegments(w, o);
        TASK_CHECK(segs.size() == 2);
    }

    // Equal delivery coordinates are not strictly increasing either.
    {
        AlignF::Options o; o.maxDriftSamples = 1000.0;
        std::vector<std::vector<AlignF::Candidate>> w(2);
        w[0].push_back(cand(1000.0, 0.0));   // q = 1000
        w[1].push_back(cand(1100.0, -100.0)); // q = 1000 equal
        auto segs = AlignF::planSegments(w, o);
        TASK_CHECK(segs.size() == 2);
    }
    return 0;
}

// Path selection: maximum real-anchor confidence sum; ties prefer the
// lexicographically smaller absolute-delay sequence; remaining ties resolve by
// candidate generation order. Inferred anchors never score.
static int case_anchors_path_selection_tiebreaks(void)
{
    auto cand = [](double r, double d, double conf, int order)
    {
        AlignF::Candidate c;
        c.referencePosition = r;
        c.delaySamples = d;
        c.deliveryPosition = r + d;
        c.confidence = conf;
        c.generationOrder = order;
        c.peakStrength = 1.0;
        return c;
    };

    // Higher confidence sum wins.
    {
        AlignF::Options o; o.maxDriftSamples = 100.0;
        std::vector<std::vector<AlignF::Candidate>> w(2);
        w[0].push_back(cand(0.0, 0.0, 0.9, 0));
        w[1].push_back(cand(100.0, 5.0, 0.8, 0));
        w[1].push_back(cand(100.0, 9.0, 0.9, 1));
        auto segs = AlignF::planSegments(w, o);
        TASK_CHECK(segs.size() == 1);
        TASK_CHECK(segs[0].anchors.size() == 2);
        TASK_CHECK(std::abs(segs[0].anchors[1].delaySamples - 9.0) < 1e-12);
    }

    // Equal score: lexicographically smaller |delay| sequence wins.
    {
        AlignF::Options o; o.maxDriftSamples = 100.0;
        std::vector<std::vector<AlignF::Candidate>> w(2);
        w[0].push_back(cand(0.0, 0.0, 0.9, 0));
        w[1].push_back(cand(100.0, 5.0, 0.9, 0));
        w[1].push_back(cand(100.0, 9.0, 0.9, 1));
        auto segs = AlignF::planSegments(w, o);
        TASK_CHECK(std::abs(segs[0].anchors[1].delaySamples - 5.0) < 1e-12);
    }

    // Equal |delay| sequence (+5 vs -5): earlier generation order wins.
    {
        AlignF::Options o; o.maxDriftSamples = 100.0;
        std::vector<std::vector<AlignF::Candidate>> w(2);
        w[0].push_back(cand(0.0, 0.0, 0.9, 0));
        w[1].push_back(cand(100.0, -5.0, 0.9, 1)); // generation order 1
        w[1].push_back(cand(100.0, 5.0, 0.9, 0));  // generation order 0
        auto segs = AlignF::planSegments(w, o);
        TASK_CHECK(std::abs(segs[0].anchors[1].delaySamples - 5.0) < 1e-12);
    }

    // A long chain with one ambiguous window still picks the high-confidence
    // consistent chain end to end.
    {
        AlignF::Options o; o.maxDriftSamples = 2.0;
        std::vector<std::vector<AlignF::Candidate>> w(4);
        for (int k = 0; k < 4; ++k)
        {
            const double r = 1000.0 * k;
            w[k].push_back(cand(r, 23.0 + 0.2 * k, 0.99, 0));
            w[k].push_back(cand(r, 23.0 + 0.2 * k + 128.0, 0.4, 1)); // drum-period decoy
        }
        auto segs = AlignF::planSegments(w, o);
        TASK_CHECK(segs.size() == 1);
        TASK_CHECK(segs[0].anchors.size() == 4);
        for (int k = 0; k < 4; ++k)
            TASK_CHECK(std::abs(segs[0].anchors[k].delaySamples - (23.0 + 0.2 * k)) < 1e-9);
    }
    return 0;
}

// The headline regression: C++-generated two-track PCM with repeated drum
// strikes, digital silence and a known hardware-drift map. The recovered anchor
// map is checked against the known mapping and the rendered reference-length
// audio against the actual reference waveform; chunk feeding must match the
// one-shot result.
static int case_anchors_pcm_drift_regression(void)
{
    const int n = 240000; // 5 s at 48 kHz
    Exhibition ex = makeExhibition(n, 12345u);
    TASK_CHECK(static_cast<int>(ex.reference.size()) == n);
    TASK_CHECK(ex.deliverySamples == n + 128);

    const AlignF::Options o = regressionOptions();
    AlignF::Result r = runOneShot(ex.reference, ex.delivery, o);

    TASK_CHECK(r.valid);
    TASK_CHECK(r.sampleRate == kSr);
    TASK_CHECK(r.referenceSamples == static_cast<std::size_t>(n));
    TASK_CHECK(r.deliverySamples == static_cast<std::size_t>(ex.deliverySamples));
    TASK_CHECK(!r.inverted); // Main regression track has normal polarity.
    TASK_CHECK(r.windows.size() == 231);
    TASK_CHECK(r.segments.size() == 2);

    // Long silence [150000,174000) empties grid windows 147..165 (grid gap 20),
    // so the partition is exactly the pre-silence and post-silence runs.
    TASK_CHECK(r.segments[0].firstWindow == 0);
    TASK_CHECK(r.segments[0].lastWindow == 146);
    TASK_CHECK(r.segments[0].anchors.size() == 147);
    TASK_CHECK(r.segments[1].firstWindow == 166);
    TASK_CHECK(r.segments[1].lastWindow == 230);
    TASK_CHECK(r.segments[1].anchors.size() == 65);
    for (const auto& s : r.segments)
        for (const auto& a : s.anchors)
            TASK_CHECK(!a.inferred); // Both breaks are long blanks, not one-window bridges.

    // Every real anchor must sit on the known time map within a small fraction
    // of a sample (the only larger readings are the windows half-overlapping
    // the abrupt silence edges).
    double maxMapError = 0.0;
    int realAnchors = 0;
    for (const auto& s : r.segments)
        for (const auto& a : s.anchors)
        {
            ++realAnchors;
            const double known = knownDelta(a.referencePosition, static_cast<double>(n));
            maxMapError = std::max(maxMapError, std::abs(a.delaySamples - known));
            TASK_CHECK(std::abs(a.deliveryPosition -
                                (a.referencePosition + a.delaySamples)) < 1e-9);
        }
    TASK_CHECK(realAnchors == 212);
    std::printf("  regression max anchor-vs-known map error = %.4f samples\n", maxMapError);
    TASK_CHECK(maxMapError < 0.6);
    TASK_CHECK(std::abs(r.segments[0].anchors.front().delaySamples - 23.51) < 0.2);
    TASK_CHECK(r.segments[1].anchors.back().delaySamples > 42.0);

    // Reference-length corrected audio and validity mask.
    TASK_CHECK(r.corrected.size() == ex.reference.size());
    TASK_CHECK(r.validMask.size() == ex.reference.size());

    long long validCount = 0;
    double sumSq = 0.0, maxErr = 0.0;
    double meanOut = 0.0, meanRef = 0.0;
    for (int i = 0; i < n; ++i)
    {
        if (r.validMask[static_cast<std::size_t>(i)])
        {
            ++validCount;
            const double y = static_cast<double>(r.corrected[static_cast<std::size_t>(i)]);
            const double x = static_cast<double>(ex.reference[static_cast<std::size_t>(i)]);
            const double e = y - x;
            sumSq += e * e;
            maxErr = std::max(maxErr, std::abs(e));
            meanOut += y; meanRef += x;
        }
    }
    // Invalid samples must be exactly zero.
    for (int i = 0; i < n; ++i)
        if (!r.validMask[static_cast<std::size_t>(i)])
            TASK_CHECK(r.corrected[static_cast<std::size_t>(i)] == 0.0f);

    const double rmse = std::sqrt(sumSq / static_cast<double>(validCount));
    const double invV = 1.0 / static_cast<double>(validCount);
    meanOut *= invV; meanRef *= invV;
    double cov = 0.0, varO = 0.0, varR = 0.0;
    for (int i = 0; i < n; ++i)
        if (r.validMask[static_cast<std::size_t>(i)])
        {
            const double y = static_cast<double>(r.corrected[static_cast<std::size_t>(i)]) - meanOut;
            const double x = static_cast<double>(ex.reference[static_cast<std::size_t>(i)]) - meanRef;
            cov += y * x; varO += y * y; varR += x * x;
        }
    const double correlation = cov / std::sqrt(varO * varR);
    std::printf("  regression valid=%lld rmse=%.6f maxErr=%.4f corr=%.6f\n",
                validCount, rmse, maxErr, correlation);
    TASK_CHECK(validCount > 200000 && validCount < 230000);
    TASK_CHECK(rmse < 0.02);
    TASK_CHECK(maxErr < 0.7);
    TASK_CHECK(correlation > 0.999);

    // Chunked feeding (odd block sizes) must produce the identical offline
    // result to the whole-buffer call: the host feeds blocks then fetches once.
    {
        AlignF engine;
        engine.prepare(kSr, o);
        const int block = 377;
        for (int p = 0; p < n; p += block)
        {
            const int lenR = std::min(block, n - p);
            const int lenD = std::min(block, ex.deliverySamples - p);
            const float* rp = ex.reference.data() + p;
            const float* dp = ex.delivery.data() + p;
            engine.push(AudioBufferView<const float>(&rp, 1, lenR),
                        AudioBufferView<const float>(&dp, 1, lenD));
        }
        AlignF::Result chunked = engine.align();
        TASK_CHECK(chunked.valid);
        TASK_CHECK(chunked.segments.size() == r.segments.size());
        TASK_CHECK(chunked.corrected.size() == r.corrected.size());
        TASK_CHECK(chunked.validMask.size() == r.validMask.size());
        int diffs = 0;
        for (std::size_t i = 0; i < r.corrected.size(); ++i)
        {
            if (chunked.corrected[i] != r.corrected[i]) ++diffs;
            if (chunked.validMask[i] != r.validMask[i]) ++diffs;
        }
        TASK_CHECK(diffs == 0);
        for (std::size_t s = 0; s < r.segments.size(); ++s)
        {
            TASK_CHECK(chunked.segments[s].anchors.size() == r.segments[s].anchors.size());
            for (std::size_t a = 0; a < r.segments[s].anchors.size(); ++a)
            {
                const auto& x = chunked.segments[s].anchors[a];
                const auto& y = r.segments[s].anchors[a];
                TASK_CHECK(std::abs(x.referencePosition - y.referencePosition) < 1e-9);
                TASK_CHECK(std::abs(x.deliveryPosition - y.deliveryPosition) < 1e-9);
                TASK_CHECK(std::abs(x.delaySamples - y.delaySamples) < 1e-9);
                TASK_CHECK(x.inferred == y.inferred);
            }
        }
    }
    return 0;
}

// ============================================================================
// resampling group
// ============================================================================

// Exact contract of the linear fractional coordinate map plus the four-point
// Catmull-Rom stencil (i-1, i, i+1, i+2 around floor-rounded i), boundary
// zeroing, the isolated-anchor rule and segment/gap invalidation.
static int case_resampling_catmull_rom_contract(void)
{
    // A linear ramp is reproduced exactly by Catmull-Rom at any fractional
    // offset, so the map arithmetic is checked independently of the CR formula.
    {
        const std::size_t m = 32, n = 16;
        std::vector<double> del(m);
        for (std::size_t i = 0; i < m; ++i) del[i] = 0.25 * static_cast<double>(i);
        AlignD::Segment seg;
        AlignD::Anchor a0; a0.referencePosition = 0.0; a0.deliveryPosition = 2.25; a0.delaySamples = 2.25;
        AlignD::Anchor a1; a1.referencePosition = 15.0; a1.deliveryPosition = 17.25; a1.delaySamples = 2.25;
        seg.anchors = {a0, a1};
        std::vector<double> out;
        std::vector<std::uint8_t> mask;
        AlignD::renderCorrected(std::vector<AlignD::Segment>{seg}, del.data(), m, n, out, mask);
        bool exact = true;
        for (std::size_t r = 0; r < n; ++r)
            if (!mask[r] || std::abs(out[r] - 0.25 * (static_cast<double>(r) + 2.25)) > 1e-12)
                exact = false;
        TASK_CHECK(exact);
        TASK_CHECK(mask[0] && mask[n - 1]);
    }

    // At an integer mapped coordinate the central stencil sample is returned.
    // At x = 2.5 with a single impulse at index 2 the independent CR formula
    // fixes the coefficients and the stencil order.
    {
        const std::size_t m = 8, n = 4;
        std::vector<double> del(m, 0.0);
        del[2] = 1.0;
        AlignD::Segment seg;
        AlignD::Anchor a0; a0.referencePosition = 0.0; a0.deliveryPosition = 2.0;
        AlignD::Anchor a1; a1.referencePosition = 3.0; a1.deliveryPosition = 2.0;
        seg.anchors = {a0, a1};
        std::vector<double> out;
        std::vector<std::uint8_t> mask;
        AlignD::renderCorrected(std::vector<AlignD::Segment>{seg}, del.data(), m, n, out, mask);
        for (std::size_t r = 0; r < n; ++r)
        {
            TASK_CHECK(mask[r]);
            TASK_CHECK(std::abs(out[r] - 1.0) < 1e-12);
        }

        AlignD::Segment half;
        AlignD::Anchor b0; b0.referencePosition = 0.0; b0.deliveryPosition = 2.5;
        AlignD::Anchor b1; b1.referencePosition = 1.0; b1.deliveryPosition = 2.5;
        half.anchors = {b0, b1};
        std::vector<double> out2;
        std::vector<std::uint8_t> mask2;
        AlignD::renderCorrected(std::vector<AlignD::Segment>{half}, del.data(), m, n, out2, mask2);
        const double t = 0.5, p0 = 0.0, p1 = 1.0, p2 = 0.0, p3 = 0.0;
        const double expected = 0.5 * ((2.0 * p1) + (-p0 + p2) * t +
                                       (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3) * t * t +
                                       (-p0 + 3.0 * p1 - 3.0 * p2 + p3) * t * t * t);
        TASK_CHECK(mask2[0]);
        TASK_CHECK(std::abs(out2[0] - expected) < 1e-12);
        // Uniform Catmull-Rom through (0,1,0,0) at the midpoint overshoots
        // the linear value 0.5 to 0.5625.
        TASK_CHECK(std::abs(expected - 0.5625) < 1e-12);
    }

    // Stencils whose four points leave the delivery boundary -> zero + invalid;
    // an in-bounds middle position of the same segment still renders.
    {
        const std::size_t m = 5, n = 3;
        std::vector<double> del(m, 1.0);
        AlignD::Segment seg;
        AlignD::Anchor a0; a0.referencePosition = 0.0; a0.deliveryPosition = 0.0;
        AlignD::Anchor a1; a1.referencePosition = 2.0; a1.deliveryPosition = 4.0;
        seg.anchors = {a0, a1};
        std::vector<double> out;
        std::vector<std::uint8_t> mask;
        AlignD::renderCorrected(std::vector<AlignD::Segment>{seg}, del.data(), m, n, out, mask);
        TASK_CHECK(!mask[0] && out[0] == 0.0);
        TASK_CHECK(mask[1] && out[1] == 1.0); // x = 2 -> stencil 1..4 in bounds.
        TASK_CHECK(!mask[2] && out[2] == 0.0);
    }

    // An isolated anchor is available only at its exact reference position;
    // its neighbours and the gap to another segment are zero/invalid; endpoint
    // anchors of a range segment are included.
    {
        const std::size_t m = 16, n = 10;
        std::vector<double> del(m);
        for (std::size_t i = 0; i < m; ++i) del[i] = static_cast<double>(i);
        AlignD::Segment iso;
        AlignD::Anchor a; a.referencePosition = 5.0; a.deliveryPosition = 5.0;
        iso.anchors.push_back(a);
        AlignD::Segment range;
        AlignD::Anchor c0; c0.referencePosition = 8.0; c0.deliveryPosition = 8.0;
        AlignD::Anchor c1; c1.referencePosition = 9.0; c1.deliveryPosition = 9.0;
        range.anchors = {c0, c1};
        std::vector<double> out;
        std::vector<std::uint8_t> mask;
        AlignD::renderCorrected({iso, range}, del.data(), m, n, out, mask);
        TASK_CHECK(mask[5] && out[5] == 5.0);
        for (std::size_t r = 0; r < n; ++r)
        {
            const bool covered = (r == 5) || (r == 8 || r == 9);
            if (!covered) TASK_CHECK(!mask[r] && out[r] == 0.0);
        }
        TASK_CHECK(mask[8] && out[8] == 8.0);
        TASK_CHECK(mask[9] && out[9] == 9.0);
    }
    return 0;
}

// End-to-end resampling accuracy on a clean constant offset, output length
// contract, and the polarity-only rule: an inverted delivery is reported but
// the corrected audio keeps its polarity (it is not flipped back).
static int case_resampling_end_to_end_and_polarity(void)
{
    const int n = 96000;
    std::vector<float> ref = lcgNoise(n, 2024u);

    // Clean exact 23-sample late delivery (matching the task's opening offset).
    std::vector<float> del(static_cast<std::size_t>(n + 64), 0.0f);
    for (int i = 23; i < n; ++i) del[static_cast<std::size_t>(i + 0)] = ref[static_cast<std::size_t>(i - 23)];

    AlignF::Options o;
    o.windowSamples = 4096; o.stepSamples = 1024; o.maxAbsDelaySamples = 256;
    o.maxDriftSamples = 2.0; o.minConfidence = 0.5; o.minCandidateSpacing = 16.0;
    AlignF::Result r = runOneShot(ref, del, o);
    TASK_CHECK(r.valid);
    TASK_CHECK(r.corrected.size() == ref.size());
    TASK_CHECK(r.validMask.size() == ref.size());

    long long valid = 0; double sq = 0.0, maxE = 0.0;
    for (int i = 0; i < n; ++i)
    {
        if (!r.validMask[static_cast<std::size_t>(i)])
        {
            TASK_CHECK(r.corrected[static_cast<std::size_t>(i)] == 0.0f);
            continue;
        }
        ++valid;
        const double e = static_cast<double>(r.corrected[static_cast<std::size_t>(i)]) -
                         static_cast<double>(ref[static_cast<std::size_t>(i)]);
        sq += e * e; maxE = std::max(maxE, std::abs(e));
    }
    const double rmse = std::sqrt(sq / static_cast<double>(valid));
    std::printf("  clean shift resampling valid=%lld rmse=%.6f maxErr=%.5f\n", valid, rmse, maxE);
    TASK_CHECK(valid > 80000);
    TASK_CHECK(rmse < 0.01);
    TASK_CHECK(maxE < 0.05);

    // Inverted delivery: polarity reported, correction does not undo it.
    std::vector<float> inv(static_cast<std::size_t>(n + 64), 0.0f);
    for (int i = 23; i < n; ++i) inv[static_cast<std::size_t>(i)] = -ref[static_cast<std::size_t>(i - 23)];
    AlignF::Result ri = runOneShot(ref, inv, o);
    TASK_CHECK(ri.valid);
    TASK_CHECK(ri.inverted);
    long long vi = 0; double sqInv = 0.0;
    for (int i = 0; i < n; ++i)
    {
        if (!ri.validMask[static_cast<std::size_t>(i)]) continue;
        ++vi;
        const double e = static_cast<double>(ri.corrected[static_cast<std::size_t>(i)]) +
                         static_cast<double>(ref[static_cast<std::size_t>(i)]); // output ~= -ref
        sqInv += e * e;
    }
    TASK_CHECK(vi > 80000);
    TASK_CHECK(std::sqrt(sqInv / static_cast<double>(vi)) < 0.01);
    return 0;
}

// ============================================================================
// Registration (driven by task_support/driver.c via task_support/check.h)
// ============================================================================

const struct task_case task_cases[] = {
    {"candidates", "window_rules_ordering_gates_polarity", case_candidates_window_rules},
    {"anchors",    "three_window_drift_split",             case_anchors_three_window_drift_split},
    {"anchors",    "gap_bridge_and_coordinate_rules",      case_anchors_gap_and_coordinate_rules},
    {"anchors",    "path_selection_confidence_lex_order",  case_anchors_path_selection_tiebreaks},
    {"anchors",    "pcm_drift_repeat_silence_regression",  case_anchors_pcm_drift_regression},
    {"resampling", "catmull_rom_stencil_and_boundaries",   case_resampling_catmull_rom_contract},
    {"resampling", "end_to_end_length_and_polarity",       case_resampling_end_to_end_and_polarity},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
