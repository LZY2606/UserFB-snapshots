// DSPark - Professional Audio DSP Framework
// Copyright (c) 2026 Cristian Moresi - MIT License

#pragma once

/**
 * @file OfflineDelayAligner.h
 * @brief Piecewise delay alignment of a delivery against its reference.
 *
 * Two recordings of one event, made on two devices, share their material but
 * not their clock: they begin a few samples apart and drift slowly, and
 * repeated musical events (a looped drum pattern, an ostinato) make a single
 * whole-program delay a compromise. DelayEstimator answers "which one delay
 * describes the pair"; this component fits a piecewise time difference - a
 * list of reviewable anchors - and renders the delivery on the reference
 * timeline.
 *
 * Analysis. The reference is cut into complete WindowSamples-long windows
 * every HopSamples. Each window is analysed with the same cross-spectrum and
 * sub-sample refinement as DelayEstimator: a periodic Hann-windowed frame from
 * each recording, the cross-spectrum delivery x conj(reference) with every bin
 * normalised to unit magnitude (GCC-PHAT), integer lags searched over the
 * absolute delay limit, and a parabola through each peak followed by the
 * phase-slope fit of the same cross-spectrum. Up to three peaks are kept per
 * window, peaks separated in the refined delay. Peaks are examined from the
 * strongest absolute correlation down; equal peaks are ordered by smaller
 * absolute coarse delay first, then by smaller signed coarse delay. A peak is
 * dropped when its refined delay leaves the absolute limit or its confidence
 * falls below the gate, and one closer than the minimum candidate spacing to
 * an already kept candidate is dropped. Each kept candidate records the
 * reference coordinate of the window center and its delivery coordinate,
 * reference coordinate + delay.
 *
 * Anchors. Segments are grown one window at a time from the first non-empty
 * window. A candidate is reachable when a path from the segment's first
 * candidate satisfies both the per-window drift limit on delay and a strictly
 * increasing delivery coordinate. At most one entirely empty window may be
 * crossed, with twice the drift limit, and that crossing contributes an
 * implied anchor at the linear midpoint (it scores nothing); a longer blank
 * ends the segment. When the next non-empty window has no reachable candidate,
 * the segment closes at the last window that had one and the next segment
 * starts independently from that non-empty window. Within a segment the
 * complete reachable path with the largest sum of real-anchor confidences
 * wins; equal totals compare the sequences of absolute real delays
 * lexicographically (smaller first), then candidate generation order.
 *
 * Rendering. Between two adjacent anchors the delivery coordinate is mapped
 * linearly in the reference coordinate, and the delivery is read with a
 * four-point Catmull-Rom kernel: for integer position i the samples are
 * i - 1, i, i + 1 and i + 2. Both end anchors belong to their segment; an
 * isolated anchor is usable only at its exact reference position. Samples in
 * a segment gap, outside every segment, or whose four-point stencil leaves
 * the delivery are zero and marked invalid. Polarity is reported, never
 * flipped. Output has the delivery's channels and the reference's length.
 *
 * Threading: synchronous worker object. prepare() and push() allocate and
 * belong to the worker thread; finish() allocates the result. The whole
 * program is retained, as this is an offline component, not an audio callback.
 *
 * Dependencies: DspMath.h, AudioBuffer.h, FFT.h, Interpolation.h.
 */

#include "../Core/AudioBuffer.h"
#include "../Core/DspMath.h"
#include "../Core/FFT.h"
#include "../Core/Interpolation.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

namespace dspark {

/**
 * @class OfflineDelayAligner
 * @brief Whole-program piecewise delay estimate and reference-length render.
 *
 * @code
 *   dspark::OfflineDelayAligner<float> aligner;
 *   dspark::OfflineDelayAligner<float>::Options options;
 *   options.maxAbsDelaySamples = 4000;
 *   options.maxDriftSamples = 40;
 *   aligner.prepare(48000.0, options);
 *   for (each block) aligner.push(referenceBlock, deliveryBlock);
 *   const auto result = aligner.finish();
 *   for (const auto& segment : result.segments)
 *       for (const auto& anchor : segment.anchors)
 *           use(anchor.referenceSample, anchor.delaySamples, anchor.implied);
 * @endcode
 *
 * @tparam T Sample type (float or double).
 */
template <FloatType T>
class OfflineDelayAligner
{
public:
    /** @brief What the caller chooses. Frame and hop are in samples. */
    struct Options
    {
        int windowSamples = 4096;                   ///< Complete reference window length (>= 4).
        int hopSamples = 2048;                      ///< Window step (>= 1, <= windowSamples).
        double maxAbsDelaySamples = 4800;           ///< Absolute delay limit either way (>= 0).
        double maxDriftSamples = 64;                ///< Largest delay change between adjacent anchors (>= 0).
        double minimumConfidence = 0.5;             ///< Real-anchor confidence gate in [0, 1].
        double minimumCandidateSpacingSamples = 32; ///< Smallest refined-delay separation (>= 0).
    };

    /** @brief One retained peak of one window. */
    struct Candidate
    {
        double delaySamples = 0.0;       ///< Refined absolute delay; positive when the delivery is late.
        double deliverySample = 0.0;     ///< Same instant in the delivery: window center + delaySamples.
        double confidence = 0.0;         ///< Share of the cross-spectrum consistent with it, 0..1.
        bool inverted = false;           ///< The peak's polarity; reported only.
        std::size_t generationOrder = 0; ///< Where this candidate came in the analysis order.
    };

    /** @brief What one complete reference window offered. */
    struct WindowCandidates
    {
        double referenceSample = 0.0;      ///< Reference coordinate of the window center.
        std::vector<Candidate> candidates; ///< Up to three, strongest absolute peak first.
    };

    /** @brief One fitted point of the time map. */
    struct Anchor
    {
        double referenceSample = 0.0; ///< Reference coordinate of the anchor.
        double deliverySample = 0.0;  ///< The same instant in the delivery: referenceSample + delaySamples.
        double delaySamples = 0.0;    ///< Positive when the delivery is late.
        double confidence = 0.0;      ///< Real anchors only; implied anchors score 0.
        bool implied = false;         ///< Interpolated across one empty window, not measured.
        bool inverted = false;        ///< The peak's polarity; reported only.
        std::size_t window = 0;       ///< Window index (the empty window for an implied anchor).
        std::size_t generationOrder = 0; ///< Candidate order in the analysis, for tie-breaks.
    };

    /** @brief A contiguous run of anchors with no blank longer than one window. */
    struct Segment
    {
        std::size_t beginWindow = 0; ///< First window index (the anchor at it is real).
        std::size_t endWindow = 0;   ///< Last window index (the anchor at it is real).
        std::vector<Anchor> anchors; ///< Real and implied anchors, in reference order.
    };

    /** @brief The whole-program result. */
    struct Result
    {
        std::vector<WindowCandidates> windows; ///< Every complete reference window, in order.
        std::vector<Segment> segments;         ///< In reference order, with real and implied anchors.
        std::vector<Anchor> anchors;           ///< The same anchors flattened across segments.
        std::vector<double> mappedDelivery;    ///< Delivery coordinate per reference sample (NaN if invalid).
        std::vector<std::uint8_t> outputValid; ///< 1 where output holds a mapped sample, 0 elsewhere.
        AudioBuffer<T> output;                 ///< Delivery channels, reference length; zeros where invalid.
        double sampleRate = 0.0;               ///< The rate both recordings were analysed at.
        bool valid = false;                    ///< At least one segment was fitted.
    };

    /**
     * @brief Sets the analysis geometry and delay limits.
     *
     * An invalid option (non-positive rate, window below 4, hop outside
     * [1, windowSamples], negative limits, confidence outside [0, 1]) leaves
     * the object unprepared; finish() then returns an empty invalid result.
     */
    void prepare(double sampleRate, Options options = {})
    {
        prepared_ = false;
        sampleRate_ = sampleRate;
        options_ = options;
        ref_.clear();
        del_.clear();
        const auto finite = [](double v) { return std::isfinite(v); };
        if (!(sampleRate > 0.0) || !finite(sampleRate) || options.windowSamples < 4 ||
            options.hopSamples < 1 || options.hopSamples > options.windowSamples ||
            !finite(options.maxAbsDelaySamples) || options.maxAbsDelaySamples < 0.0 ||
            !finite(options.maxDriftSamples) || options.maxDriftSamples < 0.0 ||
            !finite(options.minimumConfidence) || options.minimumConfidence < 0.0 ||
            options.minimumConfidence > 1.0 || !finite(options.minimumCandidateSpacingSamples) ||
            options.minimumCandidateSpacingSamples < 0.0)
            return;
        prepared_ = true;
    }

    /** @brief Forgets both recordings. */
    void reset() noexcept
    {
        ref_.clear();
        del_.clear();
    }

    /**
     * @brief Appends the next stretch of both recordings (channels averaged
     *        for analysis, the same number of samples taken from each). Allocates.
     */
    void push(AudioBufferView<const T> reference, AudioBufferView<const T> delivery)
    {
        if (!prepared_) return;
        const int n = std::min(reference.getNumSamples(), delivery.getNumSamples());
        const int rc = reference.getNumChannels();
        const int dc = delivery.getNumChannels();
        if (n <= 0 || rc <= 0 || dc <= 0) return;
        if (ref_.empty())
        {
            ref_.resize(static_cast<std::size_t>(rc));
            del_.resize(static_cast<std::size_t>(dc));
            for (auto& channel : ref_) channel.reserve(static_cast<std::size_t>(n));
            for (auto& channel : del_) channel.reserve(static_cast<std::size_t>(n));
        }
        const std::size_t use = std::min(ref_.size(), static_cast<std::size_t>(rc));
        for (std::size_t c = 0; c < use; ++c)
        {
            const T* src = reference.getChannel(static_cast<int>(c));
            ref_[c].insert(ref_[c].end(), src, src + n);
        }
        const std::size_t useD = std::min(del_.size(), static_cast<std::size_t>(dc));
        for (std::size_t c = 0; c < useD; ++c)
        {
            const T* src = delivery.getChannel(static_cast<int>(c));
            del_[c].insert(del_[c].end(), src, src + n);
        }
    }

    /** @brief True once prepare() accepted a usable configuration. */
    [[nodiscard]] bool isPrepared() const noexcept { return prepared_; }

    /** @brief The sample rate passed to prepare(). */
    [[nodiscard]] double getSampleRate() const noexcept { return sampleRate_; }

    /** @brief Fits the anchors and renders the whole program. Allocates. */
    [[nodiscard]] Result finish() const
    {
        Result result;
        result.sampleRate = sampleRate_;
        if (!prepared_ || ref_.empty() || del_.empty())
            return result;
        std::size_t referenceFrames = 0;
        for (const auto& channel : ref_) referenceFrames = std::max(referenceFrames, channel.size());
        if (referenceFrames == 0) return result;
        std::size_t deliveryFrames = 0;
        for (const auto& channel : del_) deliveryFrames = std::max(deliveryFrames, channel.size());

        const std::int64_t window = options_.windowSamples;
        const std::int64_t hop = options_.hopSamples;
        const std::int64_t count =
            static_cast<std::int64_t>(referenceFrames) >= window
                ? (static_cast<std::int64_t>(referenceFrames) - window) / hop + 1
                : 0;

        if (count > 0)
        {
            const int fftSize = chooseFftSize(options_.windowSamples, options_.maxAbsDelaySamples);
            if (fftSize > 0 && deliveryFrames > 0)
            {
                const auto refMono = mono(ref_);
                const auto delMono = mono(del_);
                WindowAnalysis analysis(fftSize, options_.windowSamples, options_.maxAbsDelaySamples);
                result.windows.reserve(static_cast<std::size_t>(count));
                std::size_t generation = 0;
                // The delivery is framed at a whole-sample offset before each
                // window is analysed, so a delay near the absolute limit
                // still leaves the two frames on the same material. The
                // offset starts from one whole-program coarse estimate and
                // follows the last non-empty window, which tracks slow drift.
                // The coarse estimate must reach the delay itself; a window
                // frame of WindowSamples cannot show a lag beyond its own
                // length, and the first windows have nothing else to go on.
                std::int64_t coarse = estimateGlobalCoarse(refMono, delMono, fftSize);
                for (std::int64_t w = 0; w < count; ++w)
                {
                    WindowCandidates entry;
                    entry.referenceSample = static_cast<double>(w * hop) + 0.5 * static_cast<double>(window);
                    const std::size_t start = static_cast<std::size_t>(w * hop);
                    entry.candidates = extractCandidates(analysis, refMono, delMono, start,
                                                         static_cast<std::size_t>(window),
                                                         static_cast<int>(coarse),
                                                         entry.referenceSample, generation);
                    if (entry.candidates.empty() && coarse != 0)
                    {
                        // A jump the previous window could not follow: retry
                        // against the whole-program coarse offset.
                        entry.candidates = extractCandidates(analysis, refMono, delMono, start,
                                                             static_cast<std::size_t>(window), 0,
                                                             entry.referenceSample, generation);
                    }
                    if (!entry.candidates.empty())
                        // Track the strongest candidate's whole-sample delay
                        // for the next frame; the offset only moves when the
                        // evidence moves it, as in DelayEstimator.
                        coarse = static_cast<std::int64_t>(
                            std::lround(entry.candidates.front().delaySamples));
                    result.windows.push_back(std::move(entry));
                }
                result.segments = buildSegments(result.windows, options_);
            }
        }
        for (const auto& segment : result.segments)
            result.anchors.insert(result.anchors.end(), segment.anchors.begin(), segment.anchors.end());
        result.valid = !result.segments.empty();
        renderResult(result, referenceFrames, deliveryFrames);
        return result;
    }

    /** @brief Whole-signal convenience over two buffers. Allocates. */
    static Result align(AudioBufferView<const T> reference, AudioBufferView<const T> delivery,
                        double sampleRate, Options options = {})
    {
        OfflineDelayAligner<T> aligner;
        aligner.prepare(sampleRate, options);
        aligner.push(reference, delivery);
        return aligner.finish();
    }

    /**
     * @brief The anchor graph on an explicit window list.
     *
     * finish() uses this over its analysis output; it is public so a caller
     * can review the reachability rules on candidates it controls. Each
     * window's referenceSample is its anchor coordinate, and each candidate's
     * delaySamples is the delivery's absolute delay at that window.
     */
    [[nodiscard]] static std::vector<Segment> buildSegments(const std::vector<WindowCandidates>& windows,
                                                            const Options& options)
    {
        const std::size_t n = windows.size();
        std::vector<Segment> segments;
        std::size_t i = 0;
        while (i < n)
        {
            if (windows[i].candidates.empty())
            {
                ++i;
                continue;
            }
            const std::size_t firstWindow = i;
            std::size_t lastWindow = i;
            std::size_t resumeAt = n;
            std::vector<std::vector<Node>> states(n);
            states[i] = startNodes(windows[i]);

            std::size_t j = i + 1;
            bool closed = false;
            while (j < n)
            {
                if (windows[j].candidates.empty())
                {
                    if (j + 1 >= n || windows[j + 1].candidates.empty())
                    {
                        // A trailing blank or a blank longer than one window.
                        resumeAt = nextNonEmpty(windows, j + 1);
                        closed = true;
                        break;
                    }
                    // One blank may be bridged with twice the drift limit.
                    auto crossed = extend(windows, states, lastWindow, j + 1,
                                          std::max(0.0, options.maxDriftSamples) * 2.0);
                    if (!anyReachable(crossed))
                    {
                        resumeAt = j + 1;
                        closed = true;
                        break;
                    }
                    states[j + 1] = std::move(crossed);
                    lastWindow = j + 1;
                    j += 2;
                    continue;
                }
                auto next = extend(windows, states, lastWindow, j,
                                   std::max(0.0, options.maxDriftSamples));
                if (!anyReachable(next))
                {
                    // Nothing here continues the segment: close at the last
                    // reachable non-empty window and restart from this one.
                    resumeAt = j;
                    closed = true;
                    break;
                }
                states[j] = std::move(next);
                lastWindow = j;
                ++j;
            }
            if (!closed) resumeAt = n;

            const Path best = bestPath(windows, states, lastWindow);
            if (!best.anchors.empty())
            {
                Segment segment;
                segment.beginWindow = firstWindow;
                segment.endWindow = lastWindow;
                segment.anchors = best.anchors;
                segments.push_back(std::move(segment));
            }
            i = resumeAt;
        }
        return segments;
    }

private:
    static constexpr std::size_t kNone = std::numeric_limits<std::size_t>::max();

    /** Cumulative state of one reachable candidate chain at a window. */
    struct Node
    {
        bool reachable = false;
        double score = 0.0;             ///< Sum of real confidences; implied anchors add nothing.
        std::size_t prevWindow = kNone; ///< Window of the predecessor node.
        std::size_t prevCandidate = 0;  ///< Its index in that window.
    };

    /** A reconstructed path, for the segment-level tie-breaks. */
    struct Path
    {
        std::vector<Anchor> anchors;
        std::vector<double> absDelays;        ///< Absolute delay of each real anchor.
        std::vector<std::size_t> generations; ///< Its candidate generation order.
        double score = 0.0;
    };

    static bool anyReachable(const std::vector<Node>& nodes) noexcept
    {
        for (const Node& node : nodes)
            if (node.reachable) return true;
        return false;
    }

    static std::vector<Node> startNodes(const WindowCandidates& window)
    {
        std::vector<Node> nodes(window.candidates.size());
        for (std::size_t c = 0; c < nodes.size(); ++c)
        {
            nodes[c].reachable = true;
            nodes[c].score = window.candidates[c].confidence;
        }
        return nodes;
    }

    /** Index of the next non-empty window at or after `from`, or `n`. */
    static std::size_t nextNonEmpty(const std::vector<WindowCandidates>& windows, std::size_t from)
    {
        for (std::size_t k = from; k < windows.size(); ++k)
            if (!windows[k].candidates.empty()) return k;
        return windows.size();
    }

    /**
     * One reachability step from the nodes at `from` to the candidates at
     * `to`. A successor must satisfy |delay - delay| <= drift and its delivery
     * coordinate must be strictly larger than the predecessor's. Only paths
     * that start at the segment's first window are represented.
     */
    static std::vector<Node> extend(const std::vector<WindowCandidates>& windows,
                                    const std::vector<std::vector<Node>>& states,
                                    std::size_t from, std::size_t to, double drift)
    {
        const std::vector<Node>& previous = states[from];
        const std::vector<Candidate>& target = windows[to].candidates;
        std::vector<Node> out(target.size());
        for (std::size_t c = 0; c < target.size(); ++c)
        {
            const double delayC = target[c].delaySamples;
            const double deliveryC = windows[to].referenceSample + delayC;
            bool has = false;
            double bestScore = 0.0;
            std::size_t bestPrev = 0;
            for (std::size_t p = 0; p < previous.size(); ++p)
            {
                if (!previous[p].reachable) continue;
                const double delayP = windows[from].candidates[p].delaySamples;
                if (std::abs(delayC - delayP) > drift) continue;
                const double deliveryP = windows[from].referenceSample + delayP;
                if (!(deliveryC > deliveryP)) continue;
                const double score = previous[p].score + target[c].confidence;
                const bool better = !has || score > bestScore ||
                                    (score == bestScore &&
                                     chainKeyLess(windows, states, from, p, bestPrev));
                if (better)
                {
                    has = true;
                    bestScore = score;
                    bestPrev = p;
                }
            }
            if (has)
            {
                out[c].reachable = true;
                out[c].score = bestScore;
                out[c].prevWindow = from;
                out[c].prevCandidate = bestPrev;
            }
        }
        return out;
    }

    /** Absolute delay and generation sequences of a chain ending at (window, candidate), from the segment start. */
    static void pathKey(const std::vector<WindowCandidates>& windows,
                        const std::vector<std::vector<Node>>& states,
                        std::size_t window, std::size_t candidate,
                        std::vector<double>& absDelays, std::vector<std::size_t>& generations)
    {
        absDelays.clear();
        generations.clear();
        while (true)
        {
            absDelays.push_back(std::abs(windows[window].candidates[candidate].delaySamples));
            generations.push_back(windows[window].candidates[candidate].generationOrder);
            const Node& node = states[window][candidate];
            if (node.prevWindow == kNone) break;
            window = node.prevWindow;
            candidate = node.prevCandidate;
        }
        // Walked back from the last window; the tie-break reads the
        // sequence from the segment start, so restore that order.
        std::reverse(absDelays.begin(), absDelays.end());
        std::reverse(generations.begin(), generations.end());
    }

    /**
     * Order of two chains ending at the same window, by absolute delay from
     * the segment start and then generation order. Both sides have the same
     * length here (same first window, same last one), so this is exactly the
     * lexicographic prefix order.
     */
    static bool chainKeyLess(const std::vector<WindowCandidates>& windows,
                             const std::vector<std::vector<Node>>& states,
                             std::size_t window, std::size_t candidateA,
                             std::size_t candidateB)
    {
        std::vector<double> da, db;
        std::vector<std::size_t> ga, gb;
        pathKey(windows, states, window, candidateA, da, ga);
        pathKey(windows, states, window, candidateB, db, gb);
        const std::size_t common = std::min(da.size(), db.size());
        for (std::size_t k = 0; k < common; ++k)
            if (da[k] != db[k]) return da[k] < db[k];
        if (da.size() != db.size()) return da.size() < db.size();
        const std::size_t commonGen = std::min(ga.size(), gb.size());
        for (std::size_t k = 0; k < commonGen; ++k)
            if (ga[k] != gb[k]) return ga[k] < gb[k];
        return ga.size() < gb.size();
    }

    /** Reconstruct the highest-scoring complete path ending at `lastWindow`. */
    static Path bestPath(const std::vector<WindowCandidates>& windows,
                         const std::vector<std::vector<Node>>& states, std::size_t lastWindow)
    {
        Path best;
        bool have = false;
        for (std::size_t c = 0; c < states[lastWindow].size(); ++c)
        {
            if (!states[lastWindow][c].reachable) continue;
            Path candidate = materialize(windows, states, lastWindow, c);
            if (!have || betterPath(candidate, best))
            {
                best = std::move(candidate);
                have = true;
            }
        }
        return best;
    }

    static Path materialize(const std::vector<WindowCandidates>& windows,
                            const std::vector<std::vector<Node>>& states,
                            std::size_t lastWindow, std::size_t candidate)
    {
        Path path;
        std::size_t window = lastWindow;
        std::size_t index = candidate;
        while (true)
        {
            const Candidate& peak = windows[window].candidates[index];
            const Node& node = states[window][index];
            Anchor anchor;
            anchor.referenceSample = windows[window].referenceSample;
            anchor.delaySamples = peak.delaySamples;
            anchor.deliverySample = anchor.referenceSample + anchor.delaySamples;
            anchor.confidence = peak.confidence;
            anchor.implied = false;
            anchor.inverted = peak.inverted;
            anchor.window = window;
            anchor.generationOrder = peak.generationOrder;
            path.anchors.push_back(anchor);
            path.score += anchor.confidence;
            if (node.prevWindow == kNone) break;
            if (node.prevWindow + 1 < window)
            {
                // One window was blank: the path crossed it at the linear
                // midpoint of the two real anchors around it.
                const std::size_t gap = window - 1;
                const Candidate& previousPeak = windows[node.prevWindow].candidates[node.prevCandidate];
                Anchor implied;
                implied.referenceSample =
                    0.5 * (windows[node.prevWindow].referenceSample + windows[window].referenceSample);
                implied.delaySamples = 0.5 * (previousPeak.delaySamples + peak.delaySamples);
                implied.deliverySample = implied.referenceSample + implied.delaySamples;
                implied.confidence = 0.0;
                implied.implied = true;
                implied.window = gap;
                path.anchors.push_back(implied);
            }
            window = node.prevWindow;
            index = node.prevCandidate;
        }
        std::reverse(path.anchors.begin(), path.anchors.end());
        path.absDelays.clear();
        path.generations.clear();
        for (const Anchor& anchor : path.anchors)
        {
            if (anchor.implied) continue;
            path.absDelays.push_back(std::abs(anchor.delaySamples));
            path.generations.push_back(anchor.generationOrder);
        }
        return path;
    }

    static bool betterPath(const Path& a, const Path& b)
    {
        if (a.score != b.score) return a.score > b.score;
        const std::size_t common = std::min(a.absDelays.size(), b.absDelays.size());
        for (std::size_t k = 0; k < common; ++k)
            if (a.absDelays[k] != b.absDelays[k]) return a.absDelays[k] < b.absDelays[k];
        if (a.absDelays.size() != b.absDelays.size()) return a.absDelays.size() < b.absDelays.size();
        const std::size_t commonGen = std::min(a.generations.size(), b.generations.size());
        for (std::size_t k = 0; k < commonGen; ++k)
            if (a.generations[k] != b.generations[k]) return a.generations[k] < b.generations[k];
        return a.generations.size() < b.generations.size();
    }

    /** One GCC-PHAT correlation for the initial framing offset. It uses the
     *  longest frame the chosen transform can hold without wraparound (at
     *  least WindowSamples), because a frame cannot show a lag longer than
     *  its own span: with the caller's window alone a delay close to the
     *  absolute limit would leave nothing of the two frames overlapping.
     *  Only the first frame is read; later windows track the drift. */
    [[nodiscard]] std::int64_t estimateGlobalCoarse(const std::vector<double>& reference,
                                                   const std::vector<double>& delivery,
                                                   int fftSize) const
    {
        if (reference.empty() || delivery.empty() || fftSize <= 0) return 0;
        const std::size_t span = std::min(reference.size(), delivery.size());
        const std::int64_t reach = static_cast<std::int64_t>(std::ceil(options_.maxAbsDelaySamples));
        std::size_t frame = std::max<std::size_t>(static_cast<std::size_t>(options_.windowSamples),
                                                 static_cast<std::size_t>(fftSize) / 2);
        frame = std::min(frame, span);
        // The frame must fit the transform with every lag it searches.
        const std::size_t limit = static_cast<std::size_t>(
            std::max<std::int64_t>(4, static_cast<std::int64_t>(fftSize) - 2 * reach - 2));
        frame = std::min(frame, limit);
        if (frame < 4) return 0;
        WindowAnalysis analysis(fftSize, static_cast<int>(frame), options_.maxAbsDelaySamples);
        analysis.clearSpectrum();
        // Average over the programme: one long frame can lock onto a repeated
        // beat, and the drift between distant frames resolves it.
        const std::size_t hop = std::max<std::size_t>(1, frame / 2);
        std::size_t used = 0;
        for (std::size_t start = 0; start + frame <= span; start += hop)
        {
            analysis.accumulate(reference, delivery, start, static_cast<int>(frame), 0, true);
            ++used;
        }
        if (used == 0) analysis.accumulate(reference, delivery, 0, static_cast<int>(frame), 0, true);
        const auto& corr = analysis.correlation();
        int best = 0;
        double bestValue = -1.0;
        const int search = static_cast<int>(
            std::min<std::int64_t>(reach, static_cast<std::int64_t>(fftSize) / 2 - 1));
        for (int tau = -search; tau <= search; ++tau)
        {
            const double v = std::abs(corr[static_cast<std::size_t>(((tau % fftSize) + fftSize) % fftSize)]);
            if (v > bestValue) { bestValue = v; best = tau; }
        }
        if (!(bestValue > 0.0)) return 0;
        const bool inverted = corr[static_cast<std::size_t>(((best % fftSize) + fftSize) % fftSize)] < 0.0;
        const double sign = inverted ? -1.0 : 1.0;
        const auto at = [&](int tau) {
            return sign * corr[static_cast<std::size_t>(((tau % fftSize) + fftSize) % fftSize)];
        };
        const double ym = at(best - 1), y0 = at(best), yp = at(best + 1);
        const double den = ym - 2.0 * y0 + yp;
        const double frac = (den < 0.0) ? std::clamp(0.5 * (ym - yp) / den, -0.5, 0.5) : 0.0;
        const auto refined = analysis.refine(static_cast<double>(best) + frac, inverted);
        return std::llround(refined.first);
    }

    /** Smallest power of two holding a complete window plus every lag it may
     *  need, so the correlation never wraps around the frame. */
    static int chooseFftSize(int windowSamples, double maxAbsDelay) noexcept
    {
        if (windowSamples < 4) return 0;
        const double needed = static_cast<double>(windowSamples) + 2.0 * maxAbsDelay + 2.0;
        if (!(needed < static_cast<double>(1 << 30))) return 0;
        int size = 4;
        while (static_cast<double>(size) < needed && size < (1 << 30)) size <<= 1;
        return size;
    }

    /** Cross-spectrum, correlation and refinement for one window at a time;
     *  the buffers are reused, so a program of any length costs one frame. */
    class WindowAnalysis
    {
    public:
        WindowAnalysis(int fftSize, int windowSamples, double maxAbsDelay)
            : fftSize_(fftSize)
            , windowSamples_(windowSamples)
            , maxAbsDelay_(std::max(0.0, maxAbsDelay))
        {
            fft_ = std::make_unique<FFTReal<double>>(static_cast<std::size_t>(fftSize));
            window_.resize(static_cast<std::size_t>(windowSamples));
            for (int i = 0; i < windowSamples; ++i)
                window_[static_cast<std::size_t>(i)] =
                    0.5 - 0.5 * std::cos(2.0 * pi<double> * i / windowSamples);
            // In-place use needs the frequency-domain size: N + 2 elements,
            // not N (see FFTReal's contract).
            bufA_.assign(static_cast<std::size_t>(fftSize) + 2, 0.0);
            bufB_.assign(static_cast<std::size_t>(fftSize) + 2, 0.0);
            corr_.assign(static_cast<std::size_t>(fftSize) + 2, 0.0);
            cross_.assign(static_cast<std::size_t>(fftSize / 2 + 1), std::complex<double>{});
        }

        [[nodiscard]] int fftSize() const noexcept { return fftSize_; }
        [[nodiscard]] int windowSamples() const noexcept { return windowSamples_; }
        [[nodiscard]] double maxAbsoluteLag() const noexcept { return maxAbsDelay_; }

        /** Zero the accumulated cross-spectrum for a multi-frame average. */
        void clearSpectrum() noexcept
        {
            std::fill(cross_.begin(), cross_.end(), std::complex<double>{});
        }

        /**
         * Cross-spectrum of the reference span [start, start + windowSamples)
         * against the delivery at the same coordinates, framed at the given
         * whole-sample lag. Samples past either recording's end are zeros;
         * both signals stop on the same sample in a real pair, so the shared
         * edge cannot outvote the true delay.
         */
        void accumulate(const std::vector<double>& reference, const std::vector<double>& delivery,
                        std::size_t start, int spanSamples, int coarseLag,
                        bool addToSpectrum = false) noexcept
        {
            const int ws = windowSamples_;
            const int used = std::clamp(spanSamples, 0, ws);
            std::fill(bufA_.begin(), bufA_.end(), 0.0);
            std::fill(bufB_.begin(), bufB_.end(), 0.0);
            const std::int64_t refEnd = static_cast<std::int64_t>(reference.size());
            const std::int64_t delEnd = static_cast<std::int64_t>(delivery.size());
            const std::int64_t base = static_cast<std::int64_t>(start) + coarseLag;
            for (int i = 0; i < used; ++i)
            {
                const std::int64_t ri = static_cast<std::int64_t>(start) + i;
                const double r = (ri >= 0 && ri < refEnd) ? reference[static_cast<std::size_t>(ri)] : 0.0;
                const double w = window_[static_cast<std::size_t>(i)];
                bufA_[static_cast<std::size_t>(i)] = std::isfinite(r) ? w * r : 0.0;
                const std::int64_t di = base + i;
                const double d = (di >= 0 && di < delEnd) ? delivery[static_cast<std::size_t>(di)] : 0.0;
                bufB_[static_cast<std::size_t>(i)] = std::isfinite(d) ? w * d : 0.0;
            }
            fft_->forward(bufA_.data(), bufA_.data());
            fft_->forward(bufB_.data(), bufB_.data());
            for (int k = 0; k <= fftSize_ / 2; ++k)
            {
                const std::complex<double> a(bufA_[static_cast<std::size_t>(2 * k)],
                                             bufA_[static_cast<std::size_t>(2 * k + 1)]);
                const std::complex<double> b(bufB_[static_cast<std::size_t>(2 * k)],
                                             bufB_[static_cast<std::size_t>(2 * k + 1)]);
                const std::complex<double> bin = b * std::conj(a);
                cross_[static_cast<std::size_t>(k)] =
                    addToSpectrum ? cross_[static_cast<std::size_t>(k)] + bin : bin;
            }
            coarseLag_ = coarseLag;
        }

        /** GCC-PHAT correlation in the frame's own lag, rotated back to absolute lag. */
        [[nodiscard]] const std::vector<double>& correlation() noexcept
        {
            double peakMag = 0.0;
            for (const auto& bin : cross_) peakMag = std::max(peakMag, std::abs(bin));
            const double floor = peakMag * 1e-9;
            for (int k = 0; k <= fftSize_ / 2; ++k)
            {
                const double w = 2.0 * pi<double> * k / fftSize_;
                std::complex<double> bin = cross_[static_cast<std::size_t>(k)]
                    * std::polar(1.0, -w * static_cast<double>(coarseLag_));
                const double m = std::abs(bin);
                bin = (m > floor) ? bin / m : std::complex<double>{};
                corr_[static_cast<std::size_t>(2 * k)] = bin.real();
                corr_[static_cast<std::size_t>(2 * k + 1)] = bin.imag();
            }
            fft_->inverse(corr_.data(), corr_.data());
            return corr_;
        }

        /** Refine a parabola-refined lag on the phase slope of the same
         *  spectrum. Returns (absolute delay, confidence). */
        [[nodiscard]] std::pair<double, double> refine(double lag, bool inverted) noexcept
        {
            const double sign = inverted ? -1.0 : 1.0;
            double d = lag - static_cast<double>(coarseLag_);
            for (int it = 0; it < 8; ++it)
            {
                double num = 0.0, den = 0.0;
                for (int k = 1; k < fftSize_ / 2; ++k)
                {
                    const double w = 2.0 * pi<double> * k / fftSize_;
                    const std::complex<double> s = cross_[static_cast<std::size_t>(k)] * sign
                        * std::polar(1.0, w * d);
                    const double mag = std::abs(s);
                    if (!(mag > 0.0)) continue;
                    const double phi = std::arg(s);
                    num += mag * w * phi;
                    den += mag * w * w;
                }
                if (!(den > 0.0)) break;
                const double step = -num / den;
                d += step;
                if (std::abs(step) < 1e-9) break;
            }
            std::complex<double> agree{};
            double total = 0.0;
            for (int k = 1; k < fftSize_ / 2; ++k)
            {
                const double w = 2.0 * pi<double> * k / fftSize_;
                const std::complex<double> s = cross_[static_cast<std::size_t>(k)] * sign;
                agree += s * std::polar(1.0, w * d);
                total += std::abs(s);
            }
            const double confidence =
                (total > 0.0) ? std::clamp(std::abs(agree) / total, 0.0, 1.0) : 0.0;
            return {d + static_cast<double>(coarseLag_), confidence};
        }

    private:
        int fftSize_ = 0;
        int windowSamples_ = 0;
        double maxAbsDelay_ = 0.0;
        int coarseLag_ = 0;
        std::unique_ptr<FFTReal<double>> fft_;
        std::vector<double> window_, bufA_, bufB_, corr_;
        std::vector<std::complex<double>> cross_;
    };

    /**
     * The candidates of one reference window: up to three GCC-PHAT peaks
     * separated in the refined delay, strongest absolute correlation first.
     */
    [[nodiscard]] std::vector<Candidate> extractCandidates(WindowAnalysis& analysis,
                                                           const std::vector<double>& reference,
                                                           const std::vector<double>& delivery,
                                                           std::size_t start,
                                                           std::size_t windowSamples,
                                                           int coarseLag,
                                                           double referenceCenter,
                                                           std::size_t& generation) const
    {
        std::vector<Candidate> out;
        analysis.accumulate(reference, delivery, start, static_cast<int>(windowSamples), coarseLag);
        const std::vector<double>& corr = analysis.correlation();
        const int fftSize = analysis.fftSize();
        const int reach = static_cast<int>(std::ceil(analysis.maxAbsoluteLag()));

        struct Peak
        {
            double absCorrelation;
            int lag;
        };
        std::vector<Peak> peaks;
        // A frame holds its span plus every lag it may need; a lag past the
        // frame's own non-wrapping range would come back as another lag and
        // must not be searched. The absolute limit is applied to the refined
        // delay immediately afterwards.
        const std::size_t span = std::min(windowSamples, static_cast<std::size_t>(fftSize));
        const int safe = static_cast<int>(std::max<std::size_t>(1, static_cast<std::size_t>(fftSize) - span));
        const int search = std::min(reach, safe);
        peaks.reserve(2 * static_cast<std::size_t>(search) + 1);
        for (int tau = -search; tau <= search; ++tau)
        {
            const int m = ((tau % fftSize) + fftSize) % fftSize;
            const double v = std::abs(corr[static_cast<std::size_t>(m)]);
            bool isPeak = true;
            for (int d = -1; d <= 1; d += 2)
            {
                const int om = ((tau + d) % fftSize + fftSize) % fftSize;
                if (std::abs(corr[static_cast<std::size_t>(om)]) > v) isPeak = false;
            }
            if (isPeak) peaks.push_back({v, tau});
        }
        // Strongest absolute peak first; ties by smaller |lag|, then signed lag.
        std::stable_sort(peaks.begin(), peaks.end(), [](const Peak& a, const Peak& b) {
            if (a.absCorrelation != b.absCorrelation) return a.absCorrelation > b.absCorrelation;
            if (std::abs(a.lag) != std::abs(b.lag)) return std::abs(a.lag) < std::abs(b.lag);
            return a.lag < b.lag;
        });
        // Refining every local maximum of a long search would cost more than
        // the answer can use; three separated candidates never need more than
        // this many distinct peaks.
        const std::size_t limit = std::min(peaks.size(), kMaxRefinedPeaks);
        for (std::size_t k = 0; k < limit && out.size() < static_cast<std::size_t>(kMaxCandidates); ++k)
        {
            const Peak& peak = peaks[k];
            const int m = ((peak.lag % fftSize) + fftSize) % fftSize;
            const bool inverted = corr[static_cast<std::size_t>(m)] < 0.0;
            const double sign = inverted ? -1.0 : 1.0;
            const auto at = [&](int tau) {
                return sign * corr[static_cast<std::size_t>(((tau % fftSize) + fftSize) % fftSize)];
            };
            const double ym = at(peak.lag - 1), y0 = at(peak.lag), yp = at(peak.lag + 1);
            const double den = ym - 2.0 * y0 + yp;
            const double frac = (den < 0.0) ? std::clamp(0.5 * (ym - yp) / den, -0.5, 0.5) : 0.0;
            const auto refined = analysis.refine(static_cast<double>(peak.lag) + frac, inverted);
            Candidate candidate;
            candidate.delaySamples = refined.first;
            candidate.deliverySample = referenceCenter + refined.first;
            candidate.confidence = refined.second;
            candidate.inverted = inverted;
            candidate.generationOrder = generation++;
            if (acceptCandidate(candidate, out)) out.push_back(candidate);
        }
        return out;
    }

    /** Within all gates, and clear of every candidate already kept. */
    [[nodiscard]] bool acceptCandidate(const Candidate& candidate,
                                       const std::vector<Candidate>& kept) const
    {
        if (!std::isfinite(candidate.delaySamples)) return false;
        if (std::abs(candidate.delaySamples) > options_.maxAbsDelaySamples) return false;
        if (candidate.confidence < options_.minimumConfidence || candidate.confidence <= 0.0) return false;
        for (const Candidate& other : kept)
            if (std::abs(other.delaySamples - candidate.delaySamples) <
                options_.minimumCandidateSpacingSamples)
                return false;
        return true;
    }

    /** Average both recordings' channels to the mono signal the analysis uses. */
    [[nodiscard]] static std::vector<double> mono(const std::vector<std::vector<T>>& channels)
    {
        std::vector<double> out;
        if (channels.empty()) return out;
        std::size_t frames = 0;
        for (const auto& channel : channels) frames = std::max(frames, channel.size());
        out.assign(frames, 0.0);
        for (const auto& channel : channels)
            for (std::size_t i = 0; i < channel.size(); ++i)
                out[i] += static_cast<double>(channel[i]);
        const double gain = 1.0 / static_cast<double>(channels.size());
        for (double& v : out) v = std::isfinite(v) ? v * gain : 0.0;
        return out;
    }

    /** Render every reference sample through the fitted anchors. */
    void renderResult(Result& result, std::size_t referenceFrames, std::size_t deliveryFrames) const
    {
        const double invalid = std::numeric_limits<double>::quiet_NaN();
        result.mappedDelivery.assign(referenceFrames, invalid);
        result.outputValid.assign(referenceFrames, 0);
        const int channels = static_cast<int>(del_.size());
        if (channels <= 0 || referenceFrames == 0) return;
        result.output.resize(channels, static_cast<int>(referenceFrames));

        for (const Segment& segment : result.segments)
        {
            const auto& anchors = segment.anchors;
            if (anchors.empty()) continue;
            if (anchors.size() == 1)
            {
                // An isolated anchor is usable only at its exact reference position.
                placeAnchor(result, anchors.front(), deliveryFrames);
                continue;
            }
            for (std::size_t a = 0; a + 1 < anchors.size(); ++a)
            {
                const Anchor& left = anchors[a];
                const Anchor& right = anchors[a + 1];
                const double span = right.referenceSample - left.referenceSample;
                if (!(span > 0.0)) continue;
                const bool closesSegment = a + 2 == anchors.size();
                const std::size_t first = static_cast<std::size_t>(
                    std::max(0.0, std::ceil(left.referenceSample)));
                // [left, right) belongs to this interval; the last interval of
                // a segment also keeps the sample under its final anchor.
                const std::size_t last = static_cast<std::size_t>(
                    std::max(0.0, std::floor(right.referenceSample)
                                      - (closesSegment ? 0.0 : 1.0)));
                for (std::size_t i = first; i <= last && i < referenceFrames; ++i)
                {
                    if (result.outputValid[i]) continue;
                    const double fraction = (static_cast<double>(i) - left.referenceSample) / span;
                    const double position =
                        left.deliverySample + fraction * (right.deliverySample - left.deliverySample);
                    result.mappedDelivery[i] = position;
                    fourPoint(result, i, position, deliveryFrames);
                }
            }
        }
    }

    /** Map the single reference sample under an isolated anchor's coordinate. */
    void placeAnchor(Result& result, const Anchor& anchor, std::size_t deliveryFrames) const
    {
        if (!std::isfinite(anchor.referenceSample)) return;
        const double whole = std::floor(anchor.referenceSample);
        if (!(whole >= 0.0) || whole >= static_cast<double>(result.outputValid.size())) return;
        const auto i = static_cast<std::size_t>(whole);
        if (result.outputValid[i]) return;
        result.mappedDelivery[i] = anchor.deliverySample;
        fourPoint(result, i, anchor.deliverySample, deliveryFrames);
    }

    /**
     * Four-point Catmull-Rom at reference sample i. The delivery position is
     * split into its whole part k and fraction f, and the four samples are
     * delivery[k - 1], [k], [k + 1], [k + 2]. When any of them is outside the
     * delivery the sample stays zero and invalid.
     */
    void fourPoint(Result& result, std::size_t i, double position, std::size_t deliveryFrames) const
    {
        if (!std::isfinite(position)) return;
        const double base = std::floor(position);
        const double frac = position - base;
        if (!(frac >= 0.0 && frac <= 1.0) || !(base >= 1.0)) return;
        const double last = base + 2.0;
        if (!(last < static_cast<double>(deliveryFrames))) return;
        const auto k = static_cast<std::size_t>(base);
        for (std::size_t c = 0; c < del_.size(); ++c)
        {
            const auto& channel = del_[c];
            if (k - 1 >= channel.size() || k + 2 >= channel.size()) return;
            const double y0 = static_cast<double>(channel[k - 1]);
            const double y1 = static_cast<double>(channel[k]);
            const double y2 = static_cast<double>(channel[k + 1]);
            const double y3 = static_cast<double>(channel[k + 2]);
            result.output.getChannel(static_cast<int>(c))[i] =
                static_cast<T>(interpolateHermite(y0, y1, y2, y3, frac));
        }
        result.outputValid[i] = 1;
    }

    static constexpr int kMaxCandidates = 3;
    static constexpr std::size_t kMaxRefinedPeaks = 16;

    std::vector<std::vector<T>> ref_, del_;
    double sampleRate_ = 0.0;
    Options options_{};
    bool prepared_ = false;
};

} // namespace dspark
