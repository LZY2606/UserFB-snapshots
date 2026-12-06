//=======================================================================
/** @file feature_check.cpp
 *  @brief Regression checks for the Gist streaming transient timeline.
 *
 * Self-generated signals (steady sine, amplitude jumps, gapped segments)
 * are fed through processAudioBlock() under many different chunkings.
 * Registered through task_support/check.h; the driver supplies main().
 */
//=======================================================================

#include "check.h"
#include "Gist.h"

#include <cmath>
#include <cstddef>
#include <vector>
#include <algorithm>

namespace
{
    constexpr int kWindow = 64;     // analysis window length
    constexpr int kHop = 32;        // hops per window: two hops per window
    constexpr int kRate = 44100;

    using Point = Gist<double>::TransientPoint;

    // steady tone: four cycles per 64-sample window, period 16 samples
    double toneSample (long long n)
    {
        return std::sin (2.0 * M_PI * 4.0 * static_cast<double> (n) / 64.0);
    }

    // silence up to sample 256, then a half-amplitude version of the tone
    double jumpSample (long long n)
    {
        return (n < 256) ? 0.0 : (0.5 * toneSample (n));
    }

    std::vector<double> makeSignal (long long length, double (*sampleFn) (long long),
                                    long long offset = 0)
    {
        std::vector<double> v (static_cast<size_t> (length));
        for (long long i = 0; i < length; i++)
            v[static_cast<size_t> (i)] = sampleFn (offset + i);
        return v;
    }

    // feed one contiguous signal, chopped into blocks of at most chunkSize
    void feedChunked (Gist<double>& g, long long start,
                      const std::vector<double>& v, int chunkSize)
    {
        for (size_t i = 0; i < v.size();)
        {
            size_t n = std::min (static_cast<size_t> (chunkSize), v.size() - i);
            g.processAudioBlock (start + static_cast<long long> (i),
                                 v.data() + i, static_cast<int> (n));
            i += n;
        }
    }

    bool sameTimeline (const std::vector<Point>& a, const std::vector<Point>& b)
    {
        if (a.size() != b.size())
            return false;

        for (size_t i = 0; i < a.size(); i++)
        {
            if (a[i].sourceSample != b[i].sourceSample)
                return false;
            if (a[i].isTransient != b[i].isTransient)
                return false;

            double scale = std::max (1.0, std::abs (a[i].score));
            if (std::abs (a[i].score - b[i].score) > 1e-12 * scale)
                return false;
        }
        return true;
    }

    // independent re-implementation of the marker rule, restricted to one
    // segment: score strictly over threshold, strictly over the left
    // neighbour and at least equal to the right neighbour
    std::vector<size_t> expectedMarkerIndices (const std::vector<Point>& tl,
                                               double threshold,
                                               size_t segmentFirst,
                                               size_t segmentEnd)
    {
        std::vector<size_t> out;
        for (size_t i = segmentFirst + 1; i + 1 < segmentEnd; i++)
        {
            if (tl[i].score > threshold &&
                tl[i].score > tl[i - 1].score &&
                tl[i].score >= tl[i + 1].score)
            {
                out.push_back (i);
            }
        }
        return out;
    }

    bool markerSetsMatch (const std::vector<Point>& markers,
                          const std::vector<Point>& tl,
                          const std::vector<size_t>& expected)
    {
        if (markers.size() != expected.size())
            return false;
        for (size_t k = 0; k < expected.size(); k++)
        {
            if (markers[k].sourceSample != tl[expected[k]].sourceSample)
                return false;
            if (!markers[k].isTransient)
                return false;
        }
        return true;
    }
}

//=======================================================================
// timeline group
//=======================================================================

// identical signals cut into arbitrary blocks must analyse the same
// absolute windows and produce bit-identical centres and scores
static int timeline_chunking_invariance()
{
    const auto signal = makeSignal (512, &jumpSample);

    Gist<double> reference (kWindow, kRate);
    reference.configureTransientTimeline (kHop, 1.0);
    reference.processAudioBlock (0, signal);
    const auto& ref = reference.getTransientTimeline();

    // 15 windows fit into 512 samples (starts 0..448), the first two only
    // build phase history, so 13 scored windows remain, centres 96..480
    TASK_CHECK (ref.size() == 13);
    TASK_CHECK (ref.front().sourceSample == 96);
    TASK_CHECK (ref.back().sourceSample == 480);

    const int chunkSizes[] = {1, 7, 31, 33, 64, 100, 257, 511};
    for (int chunk : chunkSizes)
    {
        Gist<double> g (kWindow, kRate);
        g.configureTransientTimeline (kHop, 1.0);
        feedChunked (g, 0, signal, chunk);
        TASK_CHECK (sameTimeline (g.getTransientTimeline(), ref));
    }
    return 0;
}

// window centres follow absolute source positions, not block boundaries
static int timeline_absolute_offset_anchoring()
{
    const auto signal = makeSignal (512, &jumpSample);
    constexpr long long kOffset = 1000;

    Gist<double> atZero (kWindow, kRate);
    atZero.configureTransientTimeline (kHop, 1.0);
    atZero.processAudioBlock (0, signal);

    Gist<double> atOffset (kWindow, kRate);
    atOffset.configureTransientTimeline (kHop, 1.0);
    feedChunked (atOffset, kOffset, signal, 37);

    const auto& a = atZero.getTransientTimeline();
    const auto& b = atOffset.getTransientTimeline();
    TASK_CHECK (a.size() == b.size());
    for (size_t i = 0; i < a.size(); i++)
    {
        TASK_CHECK (b[i].sourceSample == a[i].sourceSample + kOffset);
        double scale = std::max (1.0, std::abs (a[i].score));
        TASK_CHECK (std::abs (a[i].score - b[i].score) <= 1e-12 * scale);
    }
    return 0;
}

// a periodic tone seen through identical, grid-aligned windows has no
// spectral change: every complex spectral difference score is ~0
static int timeline_steady_tone_scores_near_zero()
{
    const auto tone = makeSignal (512, &toneSample);

    Gist<double> g (kWindow, kRate);
    g.configureTransientTimeline (kHop, 0.0);
    feedChunked (g, 0, tone, 13);

    const auto& tl = g.getTransientTimeline();
    TASK_CHECK (tl.size() == 13);
    for (const auto& p : tl)
        TASK_CHECK (p.score < 1e-9);
    return 0;
}

//=======================================================================
// discontinuities group
//=======================================================================

// a non-contiguous block starts a new segment: segment counter, warm-up
// windows and window centres all follow the new absolute origin
static int discontinuity_gap_starts_new_segment()
{
    const auto seg1 = makeSignal (192, &toneSample);
    const auto seg2 = makeSignal (256, &jumpSample);

    Gist<double> g (kWindow, kRate);
    g.configureTransientTimeline (kHop, 1.0);
    feedChunked (g, 0, seg1, 50);
    g.processAudioBlock (300, seg2); // samples 192..299 are missing

    TASK_CHECK (g.getTransientSegmentCount() == 2);

    const auto& tl = g.getTransientTimeline();
    // segment 1: 5 windows -> 3 points (centres 96,128,160)
    // segment 2: 7 windows -> 5 points, first centre 300+96
    TASK_CHECK (tl.size() == 8);
    TASK_CHECK (tl[0].sourceSample == 96);
    TASK_CHECK (tl[2].sourceSample == 160);
    TASK_CHECK (tl[3].sourceSample == 396);
    TASK_CHECK (tl.back().sourceSample == 300 + 224);

    // nothing may be analysed inside the gap
    for (const auto& p : tl)
        TASK_CHECK (p.sourceSample <= 160 || p.sourceSample >= 396);
    return 0;
}

// phase history must be rebuilt from real windows of the new segment:
// a periodic tone after a gap scores ~0 instead of producing a fake onset
static int discontinuity_phase_reset_across_gap()
{
    const auto tone = makeSignal (400, &toneSample);

    Gist<double> g (kWindow, kRate);
    g.configureTransientTimeline (kHop, 0.0);
    g.processAudioBlock (0, tone.data(), 192);
    // gap of 44 samples: not a multiple of the 16-sample period, so carried
    // phase would corrupt the first score if the history were not reset
    g.processAudioBlock (236, tone.data() + 192, 208);

    TASK_CHECK (g.getTransientSegmentCount() == 2);
    const auto& tl = g.getTransientTimeline();
    TASK_CHECK (!tl.empty());

    bool sawSecondSegment = false;
    for (const auto& p : tl)
    {
        if (p.sourceSample >= 236 + 96)
        {
            sawSecondSegment = true;
            TASK_CHECK (p.score < 1e-9);
        }
    }
    TASK_CHECK (sawSecondSegment);
    return 0;
}

// a gap arriving while a window is only partly assembled discards the
// partial window instead of stitching samples across the gap into it
static int discontinuity_discards_partial_window()
{
    const auto a = makeSignal (80, &toneSample);   // 1 full window, 48 pending
    const auto b = makeSignal (256, &jumpSample);

    Gist<double> g (kWindow, kRate);
    g.configureTransientTimeline (kHop, 1.0);
    g.processAudioBlock (0, a);
    TASK_CHECK (g.getTransientTimeline().empty()); // warm-up only, no points
    g.processAudioBlock (500, b);                  // discontinuity

    TASK_CHECK (g.getTransientSegmentCount() == 2);
    const auto& tl = g.getTransientTimeline();
    TASK_CHECK (tl.size() == 5);                   // only segment 2 scored
    TASK_CHECK (tl.front().sourceSample == 500 + 96);
    for (const auto& p : tl)
        TASK_CHECK (p.sourceSample >= 596);
    return 0;
}

//=======================================================================
// observations group
//=======================================================================

// scores and markers are stored values that can be read any number of
// times; reading never advances the analysis
static int observations_repeated_reads_are_stable()
{
    const auto signal = makeSignal (512, &jumpSample);

    Gist<double> g (kWindow, kRate);
    g.configureTransientTimeline (kHop, 1.0);
    feedChunked (g, 0, signal, 41);

    const auto& tl = g.getTransientTimeline();
    const size_t pointsBefore = tl.size();
    const auto markers1 = g.getTransientMarkers();
    const auto markers2 = g.getTransientMarkers();
    const auto markers3 = g.getTransientMarkers();
    TASK_CHECK (markers1.size() == markers2.size());
    TASK_CHECK (markers2.size() == markers3.size());
    for (size_t i = 0; i < markers1.size(); i++)
    {
        TASK_CHECK (markers1[i].sourceSample == markers2[i].sourceSample);
        TASK_CHECK (markers2[i].sourceSample == markers3[i].sourceSample);
        TASK_CHECK (markers1[i].score == markers2[i].score);
    }

    // pure reads must not consume anything
    TASK_CHECK (g.getTransientTimeline().size() == pointsBefore);
    return 0;
}

// threshold (strict), left/right neighbour rule and same-segment-only
// neighbours, checked against an independent re-implementation
static int observations_marker_rules()
{
    const auto signal = makeSignal (512, &jumpSample);

    Gist<double> g (kWindow, kRate);
    g.configureTransientTimeline (kHop, 1.0);
    g.processAudioBlock (0, signal);
    const auto& tl = g.getTransientTimeline();

    const size_t peak = static_cast<size_t> (
        std::max_element (tl.begin(), tl.end(),
                          [] (const Point& a, const Point& b) { return a.score < b.score; }) -
        tl.begin());

    // the amplitude step sits in window start 224 or 256 (centres 256/288)
    TASK_CHECK (peak > 0 && peak + 1 < tl.size());
    TASK_CHECK (tl[peak].sourceSample >= 256 && tl[peak].sourceSample <= 288);
    const double peakScore = tl[peak].score;
    TASK_CHECK (peakScore > 0.0);

    // threshold half the peak: engine output must equal the spec rule
    const double lowThreshold = 0.5 * peakScore;
    g.configureTransientTimeline (kHop, lowThreshold);
    g.processAudioBlock (0, signal);
    const auto expected = expectedMarkerIndices (g.getTransientTimeline(),
                                                 lowThreshold, 0,
                                                 g.getTransientTimeline().size());
    TASK_CHECK (markerSetsMatch (g.getTransientMarkers(),
                                 g.getTransientTimeline(), expected));
    TASK_CHECK (!g.getTransientMarkers().empty());

    // threshold equal to the peak: strict inequality forbids every marker
    g.configureTransientTimeline (kHop, peakScore);
    g.processAudioBlock (0, signal);
    TASK_CHECK (g.getTransientMarkers().empty());
    return 0;
}

// when the file ends on a candidate, its score stays on the timeline but
// no marker is returned; supplying the missing right neighbour confirms it
static int observations_file_ending_on_candidate()
{
    const auto signal = makeSignal (288, &jumpSample); // last point = jump window

    Gist<double> g (kWindow, kRate);
    const double probeThreshold = 1.0;
    g.configureTransientTimeline (kHop, probeThreshold);
    g.processAudioBlock (0, signal);

    const auto& tl = g.getTransientTimeline();
    TASK_CHECK (tl.size() == 6);
    TASK_CHECK (tl.back().sourceSample == 256);
    TASK_CHECK (tl.back().score > probeThreshold); // genuinely a candidate
    TASK_CHECK (!tl.back().isTransient);           // no right neighbour yet

    // the candidate is readable as a score but absent from the marker list
    const auto markersAtEnd = g.getTransientMarkers();
    for (const auto& m : markersAtEnd)
        TASK_CHECK (m.sourceSample != tl.back().sourceSample);

    // continue the same recording with one more window of samples
    const auto tail = makeSignal (64, &jumpSample, 288);
    g.processAudioBlock (288, tail);

    const auto& tl2 = g.getTransientTimeline();
    const auto expected = expectedMarkerIndices (tl2, probeThreshold, 0, tl2.size());
    TASK_CHECK (markerSetsMatch (g.getTransientMarkers(), tl2, expected));
    // 64 new samples cover two more hops, hence two more scored windows
    TASK_CHECK (tl2.size() == 8);
    TASK_CHECK (tl2.back().sourceSample == 320);
    return 0;
}

// the frame-based API and its feature queries keep working independently
// of streaming use, and streaming state is not seeded by frame calls
static int observations_legacy_frame_api_still_independent()
{
    std::vector<double> silence (kWindow, 0.0);
    std::vector<double> tone (kWindow);
    for (int i = 0; i < kWindow; i++)
        tone[static_cast<size_t> (i)] = std::sin (2.0 * M_PI * 3.0 * i / kWindow);

    Gist<double> g (kWindow, kRate);
    g.processAudioFrame (silence);
    TASK_CHECK (g.rootMeanSquare() == 0.0);
    TASK_CHECK (g.complexSpectralDifference() == 0.0);
    g.processAudioFrame (tone);
    TASK_CHECK (std::abs (g.rootMeanSquare() - std::sqrt (0.5)) < 1e-6);

    // streaming on an engine that already saw frame calls
    const auto signal = makeSignal (512, &jumpSample);
    g.configureTransientTimeline (kHop, 1.0);
    feedChunked (g, 0, signal, 17);

    Gist<double> pristine (kWindow, kRate);
    pristine.configureTransientTimeline (kHop, 1.0);
    pristine.processAudioBlock (0, signal);
    TASK_CHECK (sameTimeline (g.getTransientTimeline(),
                              pristine.getTransientTimeline()));

    // frame features still answer from the latest frame after streaming
    g.processAudioFrame (silence);
    TASK_CHECK (g.rootMeanSquare() == 0.0);
    const auto& mag = g.getMagnitudeSpectrum();
    for (double m : mag)
        TASK_CHECK (m == 0.0);
    return 0;
}

//=======================================================================
// registration
//=======================================================================

const struct task_case task_cases[] = {
    {"timeline", "chunking_invariance", &timeline_chunking_invariance},
    {"timeline", "absolute_offset_anchoring", &timeline_absolute_offset_anchoring},
    {"timeline", "steady_tone_scores_near_zero", &timeline_steady_tone_scores_near_zero},

    {"discontinuities", "gap_starts_new_segment", &discontinuity_gap_starts_new_segment},
    {"discontinuities", "phase_reset_across_gap", &discontinuity_phase_reset_across_gap},
    {"discontinuities", "discards_partial_window", &discontinuity_discards_partial_window},

    {"observations", "repeated_reads_are_stable", &observations_repeated_reads_are_stable},
    {"observations", "marker_rules", &observations_marker_rules},
    {"observations", "file_ending_on_candidate", &observations_file_ending_on_candidate},
    {"observations", "legacy_frame_api_still_independent", &observations_legacy_frame_api_still_independent},
};

const size_t task_case_count = sizeof (task_cases) / sizeof (task_cases[0]);
