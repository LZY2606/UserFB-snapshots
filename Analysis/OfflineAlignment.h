// DSPark - Professional Audio DSP Framework
// Copyright (c) 2026 Cristian Moresi - MIT License

#pragma once

/**
 * @file OfflineAlignment.h
 * @brief Segmented offline alignment of two same-rate PCM recordings.
 *
 * @b OFFLINE ONLY. DelayEstimator collapses a whole programme to one delay;
 * this companion fits a piecewise delay map when the offset starts a few dozen
 * samples off and then drifts slowly (two devices running at slightly different
 * clocks), while repeated drum hits keep offering the wrong beat period as a
 * candidate.
 *
 * Pipeline
 * --------
 * 1. The caller sets the analysis window and step (in reference samples), the
 *    absolute delay bound, the per-anchor drift cap, the minimum candidate
 *    confidence and the minimum refined-delay spacing between candidates.
 * 2. Every COMPLETE reference window is analysed with the same machinery as
 *    DelayEstimator: a Hann window, the cross-spectrum delivery x conj(reference),
 *    GCC-PHAT inverse correlation, whole-sample peaks with a parabola and the
 *    phase-slope sub-sample refinement, and the same phase-consistency
 *    confidence. Up to three separated candidates survive per window. Peaks are
 *    checked strongest absolute correlation first; ties go to the smaller
 *    absolute coarse delay and then to the smaller signed coarse delay. A
 *    refined delay outside +-maxAbsDelay or below the confidence gate is
 *    dropped; candidate spacing is measured on the refined delays.
 * 3. Candidates become graph nodes on the fixed window grid. A segment starts
 *    at the first non-empty window and keeps, window by window, every candidate
 *    reachable from that origin. Two successive real anchors must obey the
 *    per-window drift cap (twice that when exactly one empty window is jumped)
 *    and their delivery coordinates must increase strictly. Jumping one empty
 *    window adds a linear midpoint *inferred* anchor; a longer blank breaks the
 *    segment. If the next non-empty window has no reachable candidate the
 *    segment closes at the last reachable window and a new segment starts at
 *    that unconnected window.
 * 4. Each segment's best complete path is the one with the largest sum of real
 *    anchor confidences (inferred anchors do not score); ties prefer the
 *    lexicographically smaller sequence of absolute delays, then the earlier
 *    candidate generation order.
 * 5. The corrected track has the reference length. Inside a segment the
 *    reference-to-delivery coordinate map is the linear interpolation between
 *    neighbouring anchors; delivery is fetched with a four-point Catmull-Rom
 *    spline around the floor-rounded integer position i using samples
 *    i-1, i, i+1, i+2. End anchors are included; an isolated anchor exists only
 *    at its exact reference position. Inter-segment gaps, outside-segment
 *    samples and samples whose four stencil points leave the delivery bounds
 *    are zero and flagged invalid. Polarity is reported, never corrected.
 *
 * The host feeds both tracks in chunks (same sample rate; channels are averaged
 * to one) and calls align() once after the last chunk. The whole-span
 * DelayEstimator result is carried in Result::wholeSpan, so the one-delay API
 * stays available alongside the segmented map.
 *
 * Threading: owner-managed; prepare() allocates, push()/align() run on the
 * owning thread. The analysis allocates per run by design (offline).
 *
 * Dependencies: DspMath.h, AudioBuffer.h, FFT.h, DelayEstimator.h.
 */

#include "../Core/DspMath.h"
#include "../Core/AudioBuffer.h"
#include "../Core/FFT.h"
#include "DelayEstimator.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace dspark {

/**
 * @class OfflineAlignment
 * @brief Windowed multi-candidate delay fitting, anchor-path selection and
 *        reference-length Catmull-Rom correction.
 *
 * @code
 *   dspark::OfflineAlignment<float> aligner;
 *   aligner.prepare(48000.0, { 4096, 1024, 512, 2.0, 0.5, 16.0 });
 *   for (each block) aligner.push(referenceBlock, deliveryBlock);
 *   const auto result = aligner.align();
 *   // result.corrected / result.validMask are the reference-length output;
 *   // result.segments[].anchors[] are the reviewable alignment anchors.
 * @endcode
 *
 * @tparam T Sample type (float or double).
 */
template <FloatType T>
class OfflineAlignment
{
public:
    /** @brief Caller-tunable analysis and path rules (all sample counts). */
    struct Options
    {
        int windowSamples = 4096;          ///< W: complete reference window length.
        int stepSamples = 1024;            ///< H: advance between window centres.
        int maxAbsDelaySamples = 512;       ///< L: refined |delay| gate and search half-range.
        double maxDriftSamples = 2.0;       ///< D: max |delay change| between adjacent anchors/windows.
        double minConfidence = 0.5;        ///< Per-candidate phase-consistency gate in [0,1].
        double minCandidateSpacing = 16.0; ///< Minimum |refined delay| separation of kept candidates.
    };

    /** @brief One measured per-window delay candidate. */
    struct Candidate
    {
        double referencePosition = 0.0;   ///< Window-centre reference coordinate c.
        double delaySamples = 0.0;        ///< Refined signed delay d; delivery coord = c + d.
        double deliveryPosition = 0.0;    ///< Candidate delivery recording coordinate q = c + d.
        double confidence = 0.0;          ///< Phase consistency in [0,1].
        double coarseDelaySamples = 0.0;  ///< Signed whole-sample correlation peak tau.
        double peakStrength = 0.0;        ///< Absolute GCC-PHAT peak magnitude.
        int generationOrder = 0;          ///< 0-based order among the window's kept candidates.
        bool inverted = false;             ///< The correlation peak is negative (polarity reported).
    };

    /** @brief A reviewable alignment anchor: a real candidate or a gap midpoint. */
    struct Anchor
    {
        double referencePosition = 0.0;    ///< Reference coordinate (window centre or bridged midpoint).
        double deliveryPosition = 0.0;   ///< Delivery coordinate q mapped to that reference point.
        double delaySamples = 0.0;        ///< q - referencePosition (the local fitted delay).
        double confidence = 0.0;          ///< Real candidates only; inferred anchors score 0.
        int windowIndex = -1;             ///< Grid window index of a real anchor; -1 for inferred.
        int candidateOrder = -1;          ///< Generation order of the source candidate; -1 inferred.
        bool inferred = false;            ///< True for a linearly interpolated gap midpoint.
        bool inverted = false;            ///< Polarity of the source real candidate.
    };

    /** @brief One chosen complete path plus any inserted midpoint anchors. */
    struct Segment
    {
        int firstWindow = -1;             ///< Grid index of the first real window.
        int lastWindow = -1;             ///< Grid index of the last real window.
        double totalConfidence = 0.0;     ///< Sum of the chosen real anchors' confidence.
        std::vector<Anchor> anchors;      ///< Ordered by reference position; real and inferred mixed.
    };

    /** @brief Everything align() returns. */
    struct Result
    {
        bool valid = false;               ///< At least one segment was selected.
        double sampleRate = 0.0;          ///< Requested sample rate.
        std::size_t referenceSamples = 0; ///< Reference length in samples (output length).
        std::size_t deliverySamples = 0;   ///< Delivered track length in samples.
        std::vector<T> corrected;         ///< Reference-length corrected audio (zero where invalid).
        std::vector<std::uint8_t> validMask; ///< 1 where corrected holds a real CR sample.
        std::vector<Segment> segments;    ///< Selected segments with real and inferred anchors.
        std::vector<std::vector<Candidate>> windows; ///< All retained candidates per grid window.
        bool inverted = false;            ///< Reported delivery polarity (never corrected).
        DelayEstimator<T>::Result wholeSpan; ///< The retained one-delay whole-program estimate.
        std::string message;              ///< Human-readable status when not valid.
    };

    /** @brief Empty instance; call prepare() before push(). */
    OfflineAlignment() = default;

    /**
     * @brief Allocates analysis state for a sample rate and option set.
     * @param sampleRate Both tracks' shared sample rate (must be > 0).
     * @param options   Window/step/limits/gates; invalid values are normalised.
     */
    void prepare(double sampleRate, Options options)
    {
        sampleRate_ = sampleRate;
        options_ = normaliseOptions(options);
        prepared_ = false;
        if (!(sampleRate_ > 0.0) || !std::isfinite(sampleRate_)) return;
        if (options_.windowSamples < 1 || options_.stepSamples < 1 ||
            options_.maxAbsDelaySamples < 1)
        {
            return;
        }
        const int w = options_.windowSamples;
        const int l = options_.maxAbsDelaySamples;
        fftSize_ = 4;
        const long long needed = static_cast<long long>(w) + 2LL * l + 4;
        while (fftSize_ < needed && fftSize_ < (1 << 26)) fftSize_ <<= 1;
        fft_ = std::make_unique<FFTReal<double>>(static_cast<std::size_t>(fftSize_));
        frameA_.assign(static_cast<std::size_t>(fftSize_ + 2), 0.0);
        frameB_.assign(static_cast<std::size_t>(fftSize_ + 2), 0.0);
        corr_.assign(static_cast<std::size_t>(fftSize_ + 2), 0.0);
        cross_.assign(static_cast<std::size_t>(fftSize_ / 2 + 1), std::complex<double> {});
        wholeMeter_.prepare(sampleRate_, l);
        meterReady_ = true;
        prepared_ = true;
    }

    /** @brief Forgets all pushed audio and results. Options and rate stay. */
    void reset()
    {
        reference_.clear();
        delivery_.clear();
        wholeMeter_.reset();
    }

    /**
     * @brief Feeds the next chunk of each track. The two chunks may differ in
     *        length (the recordings need not end together); each track is
     *        accumulated independently and channels are averaged to one, with
     *        non-finite samples replaced by silence. The retained whole-span
     *        DelayEstimator receives the views unchanged and applies its own
     *        paired trimming.
     */
    void push(AudioBufferView<const T> reference, AudioBufferView<const T> delivery)
    {
        const int rc = reference.getNumChannels();
        const int dc = delivery.getNumChannels();
        const int rn = reference.getNumSamples();
        const int dn = delivery.getNumSamples();
        if (rn > 0 && rc > 0)
        {
            reference_.reserve(reference_.size() + static_cast<std::size_t>(rn));
            for (int i = 0; i < rn; ++i)
            {
                double r = 0.0;
                for (int c = 0; c < rc; ++c)
                {
                    const double v = static_cast<double>(reference.getChannel(c)[i]);
                    r += std::isfinite(v) ? v : 0.0;
                }
                reference_.push_back(r / rc);
            }
        }
        if (dn > 0 && dc > 0)
        {
            delivery_.reserve(delivery_.size() + static_cast<std::size_t>(dn));
            for (int i = 0; i < dn; ++i)
            {
                double d = 0.0;
                for (int c = 0; c < dc; ++c)
                {
                    const double v = static_cast<double>(delivery.getChannel(c)[i]);
                    d += std::isfinite(v) ? v : 0.0;
                }
                delivery_.push_back(d / dc);
            }
        }
        if (meterReady_) wholeMeter_.push(reference, delivery);
    }

    /** @brief Runs the full offline fit and rendering over everything pushed. */
    [[nodiscard]] Result align()
    {
        Result result;
        result.sampleRate = sampleRate_;
        result.referenceSamples = reference_.size();
        result.deliverySamples = delivery_.size();

        if (!prepared_)
        {
            result.message = "OfflineAlignment::prepare was not called with valid parameters";
            return result;
        }
        if (reference_.empty() || delivery_.empty())
        {
            result.message = "No audio was pushed";
            return result;
        }

        if (meterReady_)
        {
            result.wholeSpan = wholeMeter_.estimate();
            result.inverted = result.wholeSpan.valid ? result.wholeSpan.inverted : false;
        }

        const int w = options_.windowSamples;
        const int h = options_.stepSamples;
        const long long nr = static_cast<long long>(reference_.size());
        if (nr < w)
        {
            result.message = "Reference is shorter than one complete window";
            result.corrected.assign(reference_.size(), T(0));
            result.validMask.assign(reference_.size(), 0);
            return result;
        }

        const int windowCount = static_cast<int>((nr - w) / h) + 1;
        result.windows.resize(static_cast<std::size_t>(windowCount));
        for (int k = 0; k < windowCount; ++k)
        {
            const int start = k * h;
            const double centre = static_cast<double>(start) + static_cast<double>(w) / 2.0;
            result.windows[static_cast<std::size_t>(k)] =
                analyseWindow(k, start, centre);
        }

        result.segments = planSegments(result.windows, options_);

        std::vector<double> correctedDouble;
        renderCorrected<double>(result.segments, delivery_.data(), delivery_.size(),
                                 reference_.size(), correctedDouble, result.validMask);
        result.corrected.resize(correctedDouble.size());
        for (std::size_t i = 0; i < correctedDouble.size(); ++i)
            result.corrected[i] = static_cast<T>(correctedDouble[i]);

        if (!result.inverted)
        {
            double bestStrength = -1.0;
            for (const auto& win : result.windows)
                for (const Candidate& c : win)
                    if (c.peakStrength > bestStrength)
                    {
                        bestStrength = c.peakStrength;
                        result.inverted = c.inverted;
                    }
        }

        result.valid = !result.segments.empty();
        if (!result.valid) result.message = "No window produced a path-consistent candidate";
        return result;
    }

    /** @brief One-shot convenience: push both whole buffers and align. */
    [[nodiscard]] static Result align(AudioBufferView<const T> reference,
                                      AudioBufferView<const T> delivery,
                                      double sampleRate, const Options& options)
    {
        OfflineAlignment<T> engine;
        engine.prepare(sampleRate, options);
        engine.push(reference, delivery);
        return engine.align();
    }

    /**
     * @brief Plans segments from already extracted per-window candidates.
     *
     * The outer vector is the fixed grid of windows: index is the window index
     * and an empty inner vector is a completely candidate-free window. This is
     * the deterministic heart of the segmentation rule and is also usable with
     * synthetic candidate maps.
     */
    [[nodiscard]] static std::vector<Segment>
    planSegments(const std::vector<std::vector<Candidate>>& windows, const Options& options)
    {
        const double drift = std::max(0.0, options.maxDriftSamples);

        std::vector<int> nonEmpty;
        nonEmpty.reserve(windows.size());
        for (int w = 0; w < static_cast<int>(windows.size()); ++w)
            if (!windows[static_cast<std::size_t>(w)].empty()) nonEmpty.push_back(w);
        if (nonEmpty.empty()) return {};

        struct Node
        {
            int windowGrid;
            int candidateIndex;
        };
        struct DpNode
        {
            Node node;
            double score = 0.0;
            std::vector<double> absDelaySequence;
            std::vector<int> orderSequence;
            int back = -1; // Index in the previous layer's DP vector.
        };

        auto edgeAllowed = [&](const Candidate& a, const Candidate& b, double cap) {
            if (!(std::abs(b.delaySamples - a.delaySamples) <= cap)) return false;
            return b.deliveryPosition > a.deliveryPosition; // Strictly increasing delivery coordinate.
        };

        // Prefix ranking shared by DP merging and final path choice: higher
        // confidence sum first, then lexicographically smaller |delay| sequence,
        // then lexicographically smaller generation-order sequence.
        auto betterPrefix = [](const DpNode& a, const DpNode& b) {
            if (a.score != b.score) return a.score > b.score;
            const std::size_t n = std::min(a.absDelaySequence.size(), b.absDelaySequence.size());
            for (std::size_t i = 0; i < n; ++i)
                if (a.absDelaySequence[i] != b.absDelaySequence[i])
                    return a.absDelaySequence[i] < b.absDelaySequence[i];
            if (a.absDelaySequence.size() != b.absDelaySequence.size())
                return a.absDelaySequence.size() < b.absDelaySequence.size();
            const std::size_t m = std::min(a.orderSequence.size(), b.orderSequence.size());
            for (std::size_t i = 0; i < m; ++i)
                if (a.orderSequence[i] != b.orderSequence[i])
                    return a.orderSequence[i] < b.orderSequence[i];
            return a.orderSequence.size() < b.orderSequence.size();
        };

        std::vector<Segment> segments;
        std::size_t p = 0; // Index into nonEmpty of the current segment's first window.
        while (p < nonEmpty.size())
        {
            std::vector<std::vector<DpNode>> dp;
            std::vector<std::size_t> layerNE; // Index into nonEmpty for each layer.
            std::vector<int> transitionGap;   // Grid gap into each layer (size dp.size()-1).

            const int startGrid = nonEmpty[p];
            layerNE.push_back(p);
            dp.emplace_back();
            for (int ci = 0; ci < static_cast<int>(windows[static_cast<std::size_t>(startGrid)].size()); ++ci)
            {
                const Candidate& c = windows[static_cast<std::size_t>(startGrid)][static_cast<std::size_t>(ci)];
                DpNode node;
                node.node = {startGrid, ci};
                node.score = c.confidence;
                node.absDelaySequence.push_back(std::abs(c.delaySamples));
                node.orderSequence.push_back(c.generationOrder);
                dp.back().push_back(std::move(node));
            }

            bool broke = false;
            std::size_t failQ = 0; // Index into nonEmpty of the window that could not be joined.
            std::size_t q = p + 1;
            while (q < nonEmpty.size())
            {
                const int prevGrid = nonEmpty[q - 1];
                const int curGrid = nonEmpty[q];
                const int gap = curGrid - prevGrid;
                double cap;
                if (gap == 1)
                {
                    cap = drift;                 // Adjacent windows: the per-window drift cap.
                }
                else if (gap == 2)
                {
                    cap = 2.0 * drift;           // Exactly one empty window jumped.
                }
                else
                {
                    broke = true;                // Two or more empty windows: long blank.
                    failQ = q;
                    break;
                }

                const auto& prevLayer = dp.back();
                const auto& curCandidates = windows[static_cast<std::size_t>(curGrid)];
                std::vector<DpNode> nextLayer;
                for (int ci = 0; ci < static_cast<int>(curCandidates.size()); ++ci)
                {
                    const Candidate& cur = curCandidates[static_cast<std::size_t>(ci)];
                    int bestPrev = -1;
                    DpNode bestPrefix;
                    bool have = false;
                    for (int pi = 0; pi < static_cast<int>(prevLayer.size()); ++pi)
                    {
                        const DpNode& prev = prevLayer[static_cast<std::size_t>(pi)];
                        const Candidate& prevCand =
                            windows[static_cast<std::size_t>(prev.node.windowGrid)]
                                   [static_cast<std::size_t>(prev.node.candidateIndex)];
                        if (!edgeAllowed(prevCand, cur, cap)) continue;
                        DpNode prefix;
                        prefix.node = {curGrid, ci};
                        prefix.score = prev.score + cur.confidence;
                        prefix.absDelaySequence = prev.absDelaySequence;
                        prefix.absDelaySequence.push_back(std::abs(cur.delaySamples));
                        prefix.orderSequence = prev.orderSequence;
                        prefix.orderSequence.push_back(cur.generationOrder);
                        prefix.back = pi;
                        if (!have || betterPrefix(prefix, bestPrefix))
                        {
                            bestPrefix = std::move(prefix);
                            bestPrev = pi;
                            have = true;
                        }
                    }
                    if (have)
                    {
                        bestPrefix.back = bestPrev;
                        nextLayer.push_back(std::move(bestPrefix));
                    }
                }

                if (nextLayer.empty())
                {
                    broke = true;
                    failQ = q;
                    break;
                }

                transitionGap.push_back(gap);
                layerNE.push_back(q);
                dp.push_back(std::move(nextLayer));
                ++q;
            }

            // Choose the best complete path ending at the last layer.
            int bestEnd = 0;
            for (int i = 1; i < static_cast<int>(dp.back().size()); ++i)
                if (betterPrefix(dp.back()[static_cast<std::size_t>(i)], dp.back()[static_cast<std::size_t>(bestEnd)]))
                    bestEnd = i;

            // Backtrack the chosen candidate index per layer.
            std::vector<int> chosenCandidate(dp.size(), -1);
            int idx = bestEnd;
            for (int t = static_cast<int>(dp.size()) - 1; t >= 0; --t)
            {
                chosenCandidate[static_cast<std::size_t>(t)] =
                    dp[static_cast<std::size_t>(t)][static_cast<std::size_t>(idx)].node.candidateIndex;
                idx = dp[static_cast<std::size_t>(t)][static_cast<std::size_t>(idx)].back;
            }

            Segment segment;
            segment.firstWindow = nonEmpty[p];
            segment.lastWindow = nonEmpty[layerNE.back()];
            segment.totalConfidence = dp.back()[static_cast<std::size_t>(bestEnd)].score;

            for (int t = 0; t < static_cast<int>(dp.size()); ++t)
            {
                const int grid = nonEmpty[layerNE[static_cast<std::size_t>(t)]];
                const Candidate& c =
                    windows[static_cast<std::size_t>(grid)]
                           [static_cast<std::size_t>(chosenCandidate[static_cast<std::size_t>(t)])];
                Anchor anchor;
                anchor.referencePosition = c.referencePosition;
                anchor.deliveryPosition = c.deliveryPosition;
                anchor.delaySamples = c.delaySamples;
                anchor.confidence = c.confidence;
                anchor.windowIndex = grid;
                anchor.candidateOrder = c.generationOrder;
                anchor.inferred = false;
                anchor.inverted = c.inverted;
                segment.anchors.push_back(anchor);

                // A bridged single empty window gets a linear midpoint anchor.
                if (t + 1 < static_cast<int>(dp.size()) &&
                    transitionGap[static_cast<std::size_t>(t)] == 2)
                {
                    const int nextGrid = nonEmpty[layerNE[static_cast<std::size_t>(t + 1)]];
                    const Candidate& next =
                        windows[static_cast<std::size_t>(nextGrid)]
                               [static_cast<std::size_t>(chosenCandidate[static_cast<std::size_t>(t + 1)])];
                    Anchor mid;
                    mid.referencePosition = (anchor.referencePosition + next.referencePosition) / 2.0;
                    mid.deliveryPosition = (anchor.deliveryPosition + next.deliveryPosition) / 2.0;
                    mid.delaySamples = mid.deliveryPosition - mid.referencePosition;
                    mid.confidence = 0.0;
                    mid.windowIndex = -1;
                    mid.candidateOrder = -1;
                    mid.inferred = true;
                    mid.inverted = false;
                    segment.anchors.push_back(mid);
                }
            }

            segments.push_back(std::move(segment));

            if (!broke) break; // Consumed every non-empty window.
            p = failQ;        // Start the next segment at the unconnected window.
        }

        return segments;
    }

    /**
     * @brief Renders reference-length corrected audio from segments.
     *
     * For every integer reference position the neighbouring anchors define the
     * linear fractional delivery coordinate; the four-point Catmull-Rom
     * stencil is i-1..i+2 around the floor-rounded i. Positions outside a
     * segment, gaps, the exact-only isolated anchor rule and stencils crossing
     * the delivery boundary produce zero and a zero validity byte.
     */
    template <typename U>
    static void renderCorrected(const std::vector<Segment>& segments,
                                const U* delivery, std::size_t deliveryLength,
                                std::size_t referenceLength,
                                std::vector<U>& corrected,
                                std::vector<std::uint8_t>& validMask)
    {
        corrected.assign(referenceLength, U(0));
        validMask.assign(referenceLength, 0);
        if (delivery == nullptr || deliveryLength == 0 || referenceLength == 0) return;

        auto sampleCr = [&](double x, double& out) -> bool {
            if (!std::isfinite(x)) return false;
            const long long i = static_cast<long long>(std::floor(x));
            // All four stencil points i-1, i, i+1, i+2 must be in bounds.
            if (i < 1 || i + 2 > static_cast<long long>(deliveryLength) - 1) return false;
            const double t = x - static_cast<double>(i);
            const double p0 = static_cast<double>(delivery[i - 1]);
            const double p1 = static_cast<double>(delivery[i]);
            const double p2 = static_cast<double>(delivery[i + 1]);
            const double p3 = static_cast<double>(delivery[i + 2]);
            out = 0.5 * ((2.0 * p1)
                         + (-p0 + p2) * t
                         + (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3) * t * t
                         + (-p0 + 3.0 * p1 - 3.0 * p2 + p3) * t * t * t);
            return true;
        };

        for (const Segment& segment : segments)
        {
            const std::vector<Anchor>& anchors = segment.anchors;
            if (anchors.empty()) continue;

            if (anchors.size() == 1)
            {
                // An isolated anchor is usable only at its exact reference position.
                const double r0 = anchors.front().referencePosition;
                for (std::size_t pos = 0; pos < referenceLength; ++pos)
                {
                    if (std::abs(static_cast<double>(pos) - r0) > 1e-9) continue;
                    double y = 0.0;
                    if (sampleCr(anchors.front().deliveryPosition, y))
                    {
                        corrected[pos] = static_cast<U>(y);
                        validMask[pos] = 1;
                    }
                }
                continue;
            }

            const long long firstPos = static_cast<long long>(std::floor(anchors.front().referencePosition));
            const long long lastPos = static_cast<long long>(std::ceil(anchors.back().referencePosition));
            const long long lo = std::max<long long>(0, firstPos);
            const long long hi = std::min<long long>(static_cast<long long>(referenceLength) - 1, lastPos);

            for (long long pos = lo; pos <= hi; ++pos)
            {
                const double r = static_cast<double>(pos);
                if (r < anchors.front().referencePosition - 1e-9 ||
                    r > anchors.back().referencePosition + 1e-9)
                    continue;

                auto it = std::upper_bound(
                    anchors.begin(), anchors.end(), r,
                    [](double value, const Anchor& a) { return value < a.referencePosition; });
                std::size_t j;
                if (it == anchors.end())
                    j = anchors.size() - 2;
                else
                {
                    const std::size_t idx = static_cast<std::size_t>(it - anchors.begin());
                    j = (idx == 0) ? 0 : idx - 1;
                    if (j + 1 >= anchors.size()) j = anchors.size() - 2;
                }

                const Anchor& a0 = anchors[j];
                const Anchor& a1 = anchors[j + 1];
                const double dr = a1.referencePosition - a0.referencePosition;
                if (!(dr > 0.0)) continue;
                const double x = a0.deliveryPosition +
                    (a1.deliveryPosition - a0.deliveryPosition) *
                    (r - a0.referencePosition) / dr;

                double y = 0.0;
                if (sampleCr(x, y))
                {
                    corrected[static_cast<std::size_t>(pos)] = static_cast<U>(y);
                    validMask[static_cast<std::size_t>(pos)] = 1;
                }
            }
        }
    }

    /** @brief The normalised options in effect. */
    [[nodiscard]] const Options& options() const noexcept { return options_; }

    /** @brief The sample rate in effect. */
    [[nodiscard]] double sampleRate() const noexcept { return sampleRate_; }

private:
    /** Clamps caller values into the domain the rules are defined on. */
    [[nodiscard]] static Options normaliseOptions(Options o)
    {
        o.windowSamples = std::max(1, o.windowSamples);
        o.stepSamples = std::max(1, o.stepSamples);
        o.maxAbsDelaySamples = std::max(1, o.maxAbsDelaySamples);
        if (!std::isfinite(o.maxDriftSamples) || o.maxDriftSamples < 0.0) o.maxDriftSamples = 0.0;
        if (!std::isfinite(o.minConfidence)) o.minConfidence = 0.5;
        o.minConfidence = std::clamp(o.minConfidence, 0.0, 1.0);
        if (!std::isfinite(o.minCandidateSpacing) || o.minCandidateSpacing < 0.0)
            o.minCandidateSpacing = 0.0;
        return o;
    }

    /**
     * @brief Analyses one complete reference window and returns its gated,
     *        separated candidates in peak-check (generation) order.
     */
    [[nodiscard]] std::vector<Candidate> analyseWindow(int gridIndex, int start, double centre)
    {
        (void)gridIndex;
        const int w = options_.windowSamples;
        const int l = options_.maxAbsDelaySamples;
        const int n = fftSize_;

        std::fill(frameA_.begin(), frameA_.end(), 0.0);
        std::fill(frameB_.begin(), frameB_.end(), 0.0);
        for (int i = 0; i < w; ++i)
        {
            const double win = 0.5 - 0.5 * std::cos(2.0 * pi<double> * static_cast<double>(i) /
                                                     static_cast<double>(w));
            const double rv = (start + i < static_cast<int>(reference_.size()))
                                  ? reference_[static_cast<std::size_t>(start + i)] : 0.0;
            const double dv = (start + i < static_cast<int>(delivery_.size()))
                                  ? delivery_[static_cast<std::size_t>(start + i)] : 0.0;
            frameA_[static_cast<std::size_t>(i)] = win * rv;
            frameB_[static_cast<std::size_t>(i)] = win * dv;
        }

        fft_->forward(frameA_.data(), frameA_.data());
        fft_->forward(frameB_.data(), frameB_.data());

        double peakCross = 0.0;
        for (int k = 0; k <= n / 2; ++k)
        {
            const std::complex<double> a(frameA_[static_cast<std::size_t>(2 * k)],
                                         frameA_[static_cast<std::size_t>(2 * k + 1)]);
            const std::complex<double> b(frameB_[static_cast<std::size_t>(2 * k)],
                                         frameB_[static_cast<std::size_t>(2 * k + 1)]);
            cross_[static_cast<std::size_t>(k)] = b * std::conj(a);
            peakCross = std::max(peakCross, std::abs(cross_[static_cast<std::size_t>(k)]));
        }
        if (!(peakCross > 0.0)) return {};

        // GCC-PHAT: unit-magnitude phase spectrum -> inverse correlation.
        const double floorMag = peakCross * 1e-9;
        std::fill(corr_.begin(), corr_.end(), 0.0);
        for (int k = 0; k <= n / 2; ++k)
        {
            const std::complex<double> s = cross_[static_cast<std::size_t>(k)];
            const double m = std::abs(s);
            if (m > floorMag)
            {
                corr_[static_cast<std::size_t>(2 * k)] = s.real() / m;
                corr_[static_cast<std::size_t>(2 * k + 1)] = s.imag() / m;
            }
        }
        fft_->inverse(corr_.data(), corr_.data());

        auto at = [&](int tau) -> double {
            const int m = ((tau % n) + n) % n;
            return corr_[static_cast<std::size_t>(m)];
        };

        struct Peak { int tau; double strength; };
        std::vector<Peak> peaks;
        peaks.reserve(static_cast<std::size_t>(2 * l + 1));
        for (int tau = -l; tau <= l; ++tau)
        {
            const double v = std::abs(at(tau));
            if (v > std::abs(at(tau - 1)) && v >= std::abs(at(tau + 1)))
                peaks.push_back({tau, v});
        }

        // Check order: strength strong->weak; tie: smaller |coarse delay|;
        // then smaller signed coarse delay.
        std::sort(peaks.begin(), peaks.end(), [](const Peak& x, const Peak& y) {
            if (x.strength != y.strength) return x.strength > y.strength;
            const double ax = std::abs(x.tau), ay = std::abs(y.tau);
            if (ax != ay) return ax < ay;
            return x.tau < y.tau;
        });

        std::vector<Candidate> kept;
        kept.reserve(3);
        for (const Peak& peak : peaks)
        {
            if (kept.size() >= 3) break;

            const int tau = peak.tau;
            const bool inverted = at(tau) < 0.0;
            const double sign = inverted ? -1.0 : 1.0;

            // Parabola through the polarity-corrected peak and its neighbours.
            const double ym = sign * at(tau - 1);
            const double y0 = sign * at(tau);
            const double yp = sign * at(tau + 1);
            const double den = ym - 2.0 * y0 + yp;
            const double frac = (den < 0.0)
                ? std::clamp(0.5 * (ym - yp) / den, -0.5, 0.5) : 0.0;
            double d = static_cast<double>(tau) + frac;

            // Phase-slope sub-sample refinement of the window cross-spectrum,
            // identical in spirit to DelayEstimator::estimate().
            for (int it = 0; it < 8; ++it)
            {
                double num = 0.0, denW = 0.0;
                for (int k = 1; k < n / 2; ++k)
                {
                    const double omega = 2.0 * pi<double> * static_cast<double>(k) /
                                          static_cast<double>(n);
                    const std::complex<double> s =
                        cross_[static_cast<std::size_t>(k)] * sign * std::polar(1.0, omega * d);
                    const double mag = std::abs(s);
                    if (!(mag > 0.0)) continue;
                    const double phi = std::arg(s);
                    num += mag * omega * phi;
                    denW += mag * omega * omega;
                }
                if (!(denW > 0.0)) break;
                const double step = -num / denW;
                d += step;
                if (std::abs(step) < 1e-9) break;
            }

            if (!std::isfinite(d)) continue;
            if (std::abs(d) > static_cast<double>(l)) continue;

            std::complex<double> agree {};
            double total = 0.0;
            for (int k = 1; k < n / 2; ++k)
            {
                const double omega = 2.0 * pi<double> * static_cast<double>(k) /
                                      static_cast<double>(n);
                const std::complex<double> s =
                    cross_[static_cast<std::size_t>(k)] * sign * std::polar(1.0, omega * d);
                agree += s;
                total += std::abs(s);
            }
            const double confidence = (total > 0.0)
                ? std::clamp(std::abs(agree) / total, 0.0, 1.0) : 0.0;
            if (confidence < options_.minConfidence) continue;

            // Separation is measured on the refined delays against kept candidates.
            bool tooClose = false;
            for (const Candidate& existing : kept)
            {
                if (std::abs(d - existing.delaySamples) < options_.minCandidateSpacing)
                {
                    tooClose = true;
                    break;
                }
            }
            if (tooClose) continue;

            Candidate candidate;
            candidate.referencePosition = centre;
            candidate.delaySamples = d;
            candidate.deliveryPosition = centre + d;
            candidate.confidence = confidence;
            candidate.coarseDelaySamples = static_cast<double>(tau);
            candidate.peakStrength = peak.strength;
            candidate.generationOrder = static_cast<int>(kept.size());
            candidate.inverted = inverted;
            kept.push_back(std::move(candidate));
        }
        return kept;
    }

    double sampleRate_ = 48000.0;
    Options options_;
    bool prepared_ = false;
    bool meterReady_ = false;
    int fftSize_ = 4096;
    std::unique_ptr<FFTReal<double>> fft_;
    std::vector<double> frameA_, frameB_, corr_;
    std::vector<std::complex<double>> cross_;
    std::vector<double> reference_, delivery_;
    DelayEstimator<T> wholeMeter_;
};

/** @brief Short alias for the segmented offline alignment component. */
template <FloatType T>
using OfflineAligner = OfflineAlignment<T>;

} // namespace dspark
