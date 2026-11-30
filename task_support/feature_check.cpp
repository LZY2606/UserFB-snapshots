//=======================================================================
/** @file feature_check.cpp
 *  @brief Regression checks for the streaming transient timeline.
 *
 *  Registered through task_support/check.h and driven by task_support/driver.c
 *  (no main() in this file). Signals are self-generated sine waves,
 *  amplitude jumps and gapped segments; every scenario is fed through the
 *  same Gist instance with several block sizes to prove that the covered
 *  windows, source sample positions and scores do not depend on how the
 *  PCM is split.
 */
//=======================================================================

#include "check.h"
#include "Gist.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

static const double SAMPLE_RATE = 16000.0;
static const double TWO_PI = 6.28318530717958647692528;
static const int ANALYSIS_WINDOW = 256;
static const int ANALYSIS_HOP = 128;

struct Segment
{
    long long origin;
    std::vector<double> samples;
};

static double toneSample (long long index, double frequency, double amplitude)
{
    return amplitude * std::sin (TWO_PI * frequency * static_cast<double> (index) / SAMPLE_RATE);
}

static bool approxEqual (double a, double b)
{
    double scale = std::max (1.0, std::max (std::fabs (a), std::fabs (b)));
    return std::fabs (a - b) <= 1e-12 * scale;
}

static void feedChunks (Gist<double>& gist, const std::vector<double>& signal,
                        long long origin, int chunkSize)
{
    for (int offset = 0; offset < static_cast<int> (signal.size());)
    {
        int count = std::min (chunkSize, static_cast<int> (signal.size()) - offset);
        gist.processAudioBlock (signal.data() + offset, count, origin + offset);
        offset += count;
    }
}

static void runTimeline (const std::vector<Segment>& segments, int chunkSize,
                         int windowSize, int hopSize, double threshold,
                         std::vector<long long>& positions,
                         std::vector<double>& scores,
                         std::vector<long long>& markers)
{
    Gist<double> gist (512, static_cast<int> (SAMPLE_RATE));
    gist.configureTransientTimeline (windowSize, hopSize, threshold);

    for (const Segment& segment : segments)
    {
        if (chunkSize <= 0)
            gist.processAudioBlock (segment.samples, segment.origin);
        else
            feedChunks (gist, segment.samples, segment.origin, chunkSize);
    }

    positions = gist.getTransientScorePositions();
    scores = gist.getTransientScores();
    markers = gist.getTransientMarkerPositions();
}

static bool sameResults (const std::vector<long long>& positionsA,
                         const std::vector<double>& scoresA,
                         const std::vector<long long>& markersA,
                         const std::vector<long long>& positionsB,
                         const std::vector<double>& scoresB,
                         const std::vector<long long>& markersB)
{
    if (positionsA.size() != positionsB.size() || scoresA.size() != scoresB.size()
        || markersA.size() != markersB.size())
        return false;

    for (size_t i = 0; i < positionsA.size(); ++i)
    {
        if (positionsA[i] != positionsB[i] || !approxEqual (scoresA[i], scoresB[i]))
            return false;
    }

    for (size_t i = 0; i < markersA.size(); ++i)
    {
        if (markersA[i] != markersB[i])
            return false;
    }

    return true;
}

/** Every marker must be strictly above the threshold, strictly above its
 *  left neighbour, at least equal to its right neighbour, and both
 *  neighbours must be adjacent windows of the same segment (centres one
 *  hop apart). The first and last score of a segment can never be marked. */
static bool markersObeyRules (const std::vector<long long>& positions,
                              const std::vector<double>& scores,
                              const std::vector<long long>& markers,
                              int hopSize, double threshold)
{
    if (positions.size() != scores.size())
        return false;

    for (long long marker : markers)
    {
        size_t index = 0;
        while (index < positions.size() && positions[index] != marker)
            ++index;

        if (index == 0 || index >= positions.size() - 1)
            return false;

        if (positions[index] - positions[index - 1] != hopSize
            || positions[index + 1] - positions[index] != hopSize)
            return false;

        if (!(scores[index] > threshold
              && scores[index] > scores[index - 1]
              && scores[index] >= scores[index + 1]))
            return false;
    }

    return true;
}

static const int CHUNK_SIZES[] = {1, 7, 37, 128, 256, 333};

//=======================================================================
// timeline group
//=======================================================================

/** A steady sine tone analysed with different block sizes must cover the
 *  same windows at the same source positions and yield identical scores. */
static int timeline_sine_chunking_invariance()
{
    const int numSamples = 2048;
    std::vector<double> tone (numSamples);
    for (int i = 0; i < numSamples; ++i)
        tone[i] = toneSample (i, 440.0, 0.5);

    std::vector<Segment> segments = {{0, tone}};

    std::vector<long long> refPositions, refMarkers;
    std::vector<double> refScores;
    runTimeline (segments, 0, ANALYSIS_WINDOW, ANALYSIS_HOP, 0.0,
                 refPositions, refScores, refMarkers);

    // 15 windows fit; the first two only prime the phase second difference,
    // so 13 scores are published, starting at the third window's centre
    TASK_CHECK (refPositions.size() == 13);
    TASK_CHECK (refScores.size() == refPositions.size());
    TASK_CHECK (refPositions.front() == 2 * ANALYSIS_HOP + ANALYSIS_WINDOW / 2);
    TASK_CHECK (refPositions.back() == (numSamples - ANALYSIS_WINDOW) + ANALYSIS_WINDOW / 2);

    for (size_t i = 1; i < refPositions.size(); ++i)
        TASK_CHECK (refPositions[i] - refPositions[i - 1] == ANALYSIS_HOP);

    for (int chunkSize : CHUNK_SIZES)
    {
        std::vector<long long> positions, markers;
        std::vector<double> scores;
        runTimeline (segments, chunkSize, ANALYSIS_WINDOW, ANALYSIS_HOP, 0.0,
                     positions, scores, markers);
        TASK_CHECK (sameResults (refPositions, refScores, refMarkers,
                                 positions, scores, markers));
    }

    return 0;
}

/** An amplitude jump must produce a marker at the window covering the jump,
 *  obeying the threshold/neighbour rules, independently of chunk size. */
static int timeline_amplitude_jump_marker()
{
    const int numSamples = 2048;
    const long long jumpSample = 512;
    std::vector<double> signal (numSamples);
    for (int i = 0; i < numSamples; ++i)
        signal[i] = (i < jumpSample) ? 0.0 : toneSample (i, 440.0, 0.8);

    std::vector<Segment> segments = {{0, signal}};

    std::vector<long long> refPositions, refMarkers;
    std::vector<double> refScores;
    runTimeline (segments, 0, ANALYSIS_WINDOW, ANALYSIS_HOP, 0.0,
                 refPositions, refScores, refMarkers);

    TASK_CHECK (!refMarkers.empty());
    TASK_CHECK (markersObeyRules (refPositions, refScores, refMarkers,
                                  ANALYSIS_HOP, 0.0));

    // the strongest score is the window centred on, or immediately after,
    // the jump, and it must itself have been emitted as a marker
    size_t peakIndex = static_cast<size_t> (
        std::max_element (refScores.begin(), refScores.end()) - refScores.begin());
    long long peakPosition = refPositions[peakIndex];
    TASK_CHECK (peakPosition == jumpSample || peakPosition == jumpSample + ANALYSIS_HOP);
    TASK_CHECK (std::find (refMarkers.begin(), refMarkers.end(), peakPosition)
                != refMarkers.end());

    // nothing in the silent region before the jump is marked
    for (long long marker : refMarkers)
        TASK_CHECK (marker >= jumpSample);

    for (int chunkSize : CHUNK_SIZES)
    {
        std::vector<long long> positions, markers;
        std::vector<double> scores;
        runTimeline (segments, chunkSize, ANALYSIS_WINDOW, ANALYSIS_HOP, 0.0,
                     positions, scores, markers);
        TASK_CHECK (sameResults (refPositions, refScores, refMarkers,
                                 positions, scores, markers));
    }

    // a threshold above every score suppresses all markers but leaves the
    // published scores and positions untouched
    std::vector<long long> highPositions, highMarkers;
    std::vector<double> highScores;
    runTimeline (segments, 0, ANALYSIS_WINDOW, ANALYSIS_HOP, 1.0e12,
                 highPositions, highScores, highMarkers);
    TASK_CHECK (highMarkers.empty());
    TASK_CHECK (highPositions == refPositions);
    TASK_CHECK (highScores.size() == refScores.size());
    for (size_t i = 0; i < refScores.size(); ++i)
        TASK_CHECK (approxEqual (highScores[i], refScores[i]));

    return 0;
}

//=======================================================================
// discontinuities group
//=======================================================================

/** A gap between block start positions opens a new segment: each segment
 *  primes its own phase history, no window bridges the gap, and neighbours
 *  are never taken across it. */
static int discontinuity_gap_opens_new_segment()
{
    const int segmentLength = 1024;
    std::vector<double> segmentA (segmentLength);
    std::vector<double> segmentB (segmentLength);
    for (int i = 0; i < segmentLength; ++i)
    {
        segmentA[i] = toneSample (i, 330.0, 0.5);
        segmentB[i] = toneSample (i, 880.0, 0.5);
    }

    const long long gapOrigin = 5000;
    std::vector<Segment> segments = {{0, segmentA}, {gapOrigin, segmentB}};

    std::vector<long long> refPositions, refMarkers;
    std::vector<double> refScores;
    runTimeline (segments, 0, ANALYSIS_WINDOW, ANALYSIS_HOP, 0.0,
                 refPositions, refScores, refMarkers);

    // 7 windows per segment, 5 published scores per segment
    TASK_CHECK (refPositions.size() == 10);
    TASK_CHECK (refPositions.front() == 2 * ANALYSIS_HOP + ANALYSIS_WINDOW / 2);
    TASK_CHECK (refPositions[4] == 896);
    TASK_CHECK (refPositions[5] == gapOrigin + 2 * ANALYSIS_HOP + ANALYSIS_WINDOW / 2);
    TASK_CHECK (refPositions[5] - refPositions[4] > 4000);
    TASK_CHECK (markersObeyRules (refPositions, refScores, refMarkers,
                                  ANALYSIS_HOP, 0.0));

    for (int chunkSize : CHUNK_SIZES)
    {
        std::vector<long long> positions, markers;
        std::vector<double> scores;
        runTimeline (segments, chunkSize, ANALYSIS_WINDOW, ANALYSIS_HOP, 0.0,
                     positions, scores, markers);
        TASK_CHECK (sameResults (refPositions, refScores, refMarkers,
                                 positions, scores, markers));
    }

    return 0;
}

/** A partial window accumulated before a gap is discarded, and a block
 *  starting at or before the expected position (overlap) also restarts the
 *  segment instead of being stitched onto the old data. */
static int discontinuity_partial_window_and_overlap()
{
    // (a) sub-window block followed by a discontinuous block
    Gist<double> gist (512, static_cast<int> (SAMPLE_RATE));
    gist.configureTransientTimeline (ANALYSIS_WINDOW, ANALYSIS_HOP, 0.0);

    std::vector<double> partial (100, 0.0);
    gist.processAudioBlock (partial, 0);
    TASK_CHECK (gist.getTransientScores().empty());
    TASK_CHECK (gist.getTransientScorePositions().empty());

    std::vector<double> afterGap (1024);
    for (int i = 0; i < static_cast<int> (afterGap.size()); ++i)
        afterGap[i] = toneSample (i, 440.0, 0.5);

    gist.processAudioBlock (afterGap, 1000);
    TASK_CHECK (!gist.getTransientScores().empty());
    TASK_CHECK (gist.getTransientScorePositions().front()
                == 1000 + 2 * ANALYSIS_HOP + ANALYSIS_WINDOW / 2);

    // (b) an overlapping/backwards start opens a fresh segment; the old
    // segment's published scores stay readable but nothing is stitched
    // across the boundary
    Gist<double> overlapping (512, static_cast<int> (SAMPLE_RATE));
    overlapping.configureTransientTimeline (ANALYSIS_WINDOW, ANALYSIS_HOP, 0.0);

    std::vector<double> first (512);
    for (int i = 0; i < static_cast<int> (first.size()); ++i)
        first[i] = toneSample (i, 440.0, 0.5);
    overlapping.processAudioBlock (first, 0);
    TASK_CHECK (overlapping.getTransientScores().size() == 1);
    TASK_CHECK (overlapping.getTransientScorePositions().front() == 384);

    std::vector<double> second (1024);
    for (int i = 0; i < static_cast<int> (second.size()); ++i)
        second[i] = toneSample (i, 660.0, 0.5);
    overlapping.processAudioBlock (second, 256);

    const auto& positions = overlapping.getTransientScorePositions();
    // old segment's score is retained as an already-computed result
    TASK_CHECK (positions.front() == 384);
    // new segment primes its own phase history and starts at its own origin
    TASK_CHECK (positions[1] == 256 + 2 * ANALYSIS_HOP + ANALYSIS_WINDOW / 2);
    // the boundary scores are not hop-adjacent, so no marker can cross it
    TASK_CHECK (positions[1] - positions[0] != ANALYSIS_HOP);
    TASK_CHECK (markersObeyRules (positions, overlapping.getTransientScores(),
                                  overlapping.getTransientMarkerPositions(),
                                  ANALYSIS_HOP, 0.0));

    return 0;
}

//=======================================================================
// observations group
//=======================================================================

/** Getters are repeatable and never advance analysis; when the stream ends
 *  on a qualifying candidate, the score is returned but the marker is held
 *  back until a right neighbour arrives. */
static int observations_rereads_and_end_candidate()
{
    const int numSamples = 1024;
    const long long burstStart = 896;

    std::vector<double> signal (numSamples);
    for (int i = 0; i < numSamples; ++i)
        signal[i] = (i < burstStart) ? 0.0 : toneSample (i, 440.0, 0.9);

    Gist<double> gist (512, static_cast<int> (SAMPLE_RATE));
    gist.configureTransientTimeline (ANALYSIS_WINDOW, ANALYSIS_HOP, 0.0);
    gist.processAudioBlock (signal, 0);

    const std::vector<long long> positions = gist.getTransientScorePositions();
    const std::vector<double> scores = gist.getTransientScores();
    const std::vector<long long> markers = gist.getTransientMarkerPositions();

    TASK_CHECK (positions.size() == 5);
    TASK_CHECK (positions.back() == burstStart);
    TASK_CHECK (scores.back() > 0.0);
    TASK_CHECK (scores.back() > scores[scores.size() - 2]);

    // the file ends on this candidate: it is returned as a score but cannot
    // be a marker because it has no right neighbour
    TASK_CHECK (std::find (markers.begin(), markers.end(), positions.back())
                == markers.end());
    TASK_CHECK (markersObeyRules (positions, scores, markers, ANALYSIS_HOP, 0.0));

    // repeated reads return the same values; an empty block changes nothing
    for (int repeat = 0; repeat < 3; ++repeat)
    {
        TASK_CHECK (gist.getTransientScorePositions() == positions);
        TASK_CHECK (gist.getTransientMarkerPositions() == markers);
        TASK_CHECK (gist.getTransientScores().size() == scores.size());
    }
    std::vector<double> empty;
    gist.processAudioBlock (empty, numSamples);
    TASK_CHECK (gist.getTransientScorePositions() == positions);
    TASK_CHECK (gist.getTransientMarkerPositions() == markers);

    // continuing with the same loud tone gives the candidate a right
    // neighbour; the marker is then published without re-reading old PCM
    std::vector<double> continuation (512);
    for (int i = 0; i < static_cast<int> (continuation.size()); ++i)
        continuation[i] = toneSample (numSamples + i, 440.0, 0.9);
    gist.processAudioBlock (continuation, numSamples);

    const auto& confirmedMarkers = gist.getTransientMarkerPositions();
    TASK_CHECK (std::find (confirmedMarkers.begin(), confirmedMarkers.end(), burstStart)
                != confirmedMarkers.end());
    TASK_CHECK (markersObeyRules (gist.getTransientScorePositions(),
                                  gist.getTransientScores(),
                                  confirmedMarkers, ANALYSIS_HOP, 0.0));

    return 0;
}

/** The legacy frame interface and feature queries keep working independently
 *  of the streaming timeline, and reconfiguration restarts the timeline. */
static int observations_legacy_frame_interface()
{
    Gist<double> gist (512, static_cast<int> (SAMPLE_RATE));
    gist.configureTransientTimeline (ANALYSIS_WINDOW, ANALYSIS_HOP, 0.0);

    std::vector<double> stream (1024);
    for (int i = 0; i < static_cast<int> (stream.size()); ++i)
        stream[i] = toneSample (i, 440.0, 0.5);
    gist.processAudioBlock (stream, 0);
    size_t streamScores = gist.getTransientScores().size();
    TASK_CHECK (streamScores > 0);

    std::vector<double> silence (512, 0.0);
    std::vector<double> tone (512);
    for (int i = 0; i < 512; ++i)
        tone[i] = std::sin (TWO_PI * 12.0 * i / 512.0);

    gist.processAudioFrame (silence);
    TASK_CHECK (gist.rootMeanSquare() == 0.0);
    TASK_CHECK (gist.complexSpectralDifference() == 0.0);

    gist.processAudioFrame (tone);
    TASK_CHECK (std::fabs (gist.rootMeanSquare() - std::sqrt (0.5)) < 1e-6);
    const std::vector<double>& magnitude = gist.getMagnitudeSpectrum();
    TASK_CHECK (magnitude[12] > magnitude[10] * 4);
    TASK_CHECK (gist.complexSpectralDifference() > 0.0);

    // frame-based analysis must not touch the streaming timeline state
    TASK_CHECK (gist.getTransientScores().size() == streamScores);
    TASK_CHECK (gist.getTransientScorePositions().size() == streamScores);

    // reconfiguration clears the timeline and starts analysis from scratch
    gist.configureTransientTimeline (128, 64, 1.0);
    TASK_CHECK (gist.getTransientScores().empty());
    TASK_CHECK (gist.getTransientScorePositions().empty());
    TASK_CHECK (gist.getTransientMarkerPositions().empty());

    return 0;
}

//=======================================================================
// registration
//=======================================================================
const struct task_case task_cases[] = {
    {"timeline", "sine_chunking_invariance", timeline_sine_chunking_invariance},
    {"timeline", "amplitude_jump_marker", timeline_amplitude_jump_marker},
    {"discontinuities", "gap_opens_new_segment", discontinuity_gap_opens_new_segment},
    {"discontinuities", "partial_window_and_overlap", discontinuity_partial_window_and_overlap},
    {"observations", "rereads_and_end_candidate", observations_rereads_and_end_candidate},
    {"observations", "legacy_frame_interface", observations_legacy_frame_interface},
};

const size_t task_case_count = sizeof (task_cases) / sizeof (task_cases[0]);
