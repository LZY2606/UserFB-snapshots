// DSPark - Professional Audio DSP Framework
// Copyright (c) 2026 Cristian Moresi - MIT License

#pragma once

/**
 * @file OfflineAudioAligner.h
 * @brief Piecewise delay between two same-rate PCM recordings, with the
 *        reference-length corrected audio and the anchors a reviewer can audit.
 *
 * DelayEstimator answers one question for a whole programme: the single delay
 * that best explains everything pushed. Two devices recording the same audible
 * exhibition do not keep one delay. They start a few dozen samples apart, their
 * clocks drift slowly against each other, and a repeated drum hit in a quiet
 * passage lets a whole-sample correlation lock onto the wrong beat. This
 * component is the offline counterpart next to DelayEstimator: it fits a
 * piecewise, sub-sample delay map window by window, chains the window estimates
 * into anchored segments under a drift budget, and resamples the delivery onto
 * the reference timeline.
 *
 * Method, in three stages.
 *
 * 1. Window candidates. The reference is scanned in complete windows of a
 *    caller-set size, advanced by a caller-set step; only windows that fit the
 *    whole recording are analysed. Each window is Hann weighted on both tracks
 *    and its cross-spectrum delivery x conj(reference) is measured once, with
 *    the same GCC-PHAT search and the same two sub-sample refinements
 *    DelayEstimator uses: a parabola through the whole-sample correlation peak
 *    and its neighbours, then the phase-slope fit over the cross-spectrum.
 *    PHAT makes a level difference irrelevant. The correlation is read as a
 *    function of absolute lag, so its local maxima are inspected from the
 *    strongest peak down; ties prefer the smaller absolute coarse delay and,
 *    still tied, the signed coarse delay ascending. At most three candidates
 *    survive, and each must be separated from the ones already kept by the
 *    caller's minimum spacing measured on the REFINED delay. A refined delay
 *    past the absolute delay cap, or a confidence below the caller's gate, is
 *    discarded. Every candidate records the window centre as its reference
 *    coordinate and reference coordinate plus delay as its delivery coordinate
 *    (a positive delay still means the delivery is late).
 *
 * 2. Anchored segments. Starting at the first window that still has a
 *    candidate, every later window keeps exactly the candidates reachable from
 *    that segment's start: the delay may move by no more than the per-window
 *    drift budget and the delivery coordinate must stay strictly increasing.
 *    A window with no candidate may be jumped over once, at twice the drift
 *    budget; a jump that succeeds adds one inferred anchor at the skipped
 *    window's centre, on the linear midpoint between the two real anchors. Two
 *    empty windows in a row, or a non-empty window none of whose candidates is
 *    reachable, close the segment at the last reachable non-empty window, and
 *    the window that could not connect starts a segment of its own. Each
 *    segment keeps the complete path whose real anchors sum to the highest
 *    confidence; inferred anchors carry no score. Ties compare the real
 *    anchors' absolute-delay sequences lexicographically, and a remaining tie
 *    is resolved by candidate generation order.
 *
 * 3. Resampling. Between adjacent anchors the reference-to-delivery mapping is
 *    a straight line in fractional coordinates, read with a four-point
 *    Catmull-Rom (Hermite) stencil: for a rounded read position i the samples
 *    are i-1, i, i+1 and i+2. The two end anchors belong to their segment. An
 *    isolated anchor is available only at its exact reference position.
 *    Samples between segments, outside every segment, or whose four-point
 *    stencil would leave the delivery buffer come out zero and are marked
 *    invalid. Polarity is reported on the result, never corrected.
 *
 * The whole two tracks are retained: unlike the streaming DelayEstimator this
 * is an offline component, and the delivery must be held in full to be
 * resampled. Memory is linear in the longer programme plus the window count.
 *
 * Threading: owner-managed; prepare() allocates (setup thread), push() belongs
 * to the owning thread, finish() computes and allocates the result once after
 * the last block. DelayEstimator's streaming whole-programme API is unchanged.
 *
 * Dependencies: DspMath.h, AudioBuffer.h, FFT.h, Interpolation.h.
 */

#include "../Core/DspMath.h"
#include "../Core/AudioBuffer.h"
#include "../Core/FFT.h"
#include "../Core/Interpolation.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace dspark {

/**
 * @class OfflineAudioAligner
 * @brief Piecewise offline delay alignment of a delivery onto a reference.
 *
 * @code
 *   dspark::OfflineAudioAligner<float> aligner;
 *   dspark::OfflineAudioAligner<float>::Options opt;
 *   opt.windowSamples = 4096;
 *   opt.hopSamples = 1024;
 *   opt.maxAbsDelaySamples = 200;
 *   opt.maxAnchorDriftSamples = 4.0;
 *   opt.minConfidence = 0.5;
 *   opt.minCandidateSpacingSamples = 8.0;
 *   aligner.prepare(48000.0, opt);
 *   for (each block) aligner.push(referenceBlock, deliveryBlock);
 *   const auto result = aligner.finish();
 * @endcode
 *
 * @tparam T Sample type (float or double).
 */
template <FloatType T>
class OfflineAudioAligner
{
public:
    /** @brief Caller-tuned analysis and chaining parameters. */
    struct Options
    {
        int windowSamples = 4096;              ///< Analysis window; rounded up to a power of two.
        int hopSamples = 1024;                 ///< Distance between consecutive window centres.
        int maxAbsDelaySamples = 256;          ///< Refined delays outside +-this are discarded.
        double maxAnchorDriftSamples = 4.0;    ///< Largest delay change between adjacent windows.
        double minConfidence = 0.5;            ///< Candidates below this confidence are discarded.
        double minCandidateSpacingSamples = 8.0; ///< Minimum refined-delay gap between kept candidates.
    };

    /** @brief One auditable point of the piecewise delay map. */
    struct Anchor
    {
        int64_t referenceSample = 0; ///< Window centre on the reference timeline.
        double deliverySample = 0.0; ///< Matching position on the delivery timeline.
        double delaySamples = 0.0;   ///< deliverySample - referenceSample; positive means late.
        double confidence = 0.0;     ///< Cross-spectrum agreement; zero on an inferred anchor.
        bool inferred = false;       ///< Midpoint inserted across one jumped-over empty window.
    };

    /** @brief One candidate a window offered, before reachable-path selection. */
    struct CandidateInfo
    {
        double delaySamples = 0.0;   ///< Refined signed delay; positive means the delivery is late.
        double deliverySample = 0.0; ///< Reference centre plus the delay.
        double confidence = 0.0;     ///< Cross-spectrum agreement in [0, 1].
        bool inverted = false;       ///< The peak reads polarity-inverted.
    };

    /** @brief Every candidate one complete window produced, for review. */
    struct WindowResult
    {
        int64_t center = 0;                          ///< Reference coordinate of the window centre.
        std::vector<CandidateInfo> candidates;       ///< Generation order; at most three, spaced.
        [[nodiscard]] bool empty() const noexcept { return candidates.empty(); }
    };

    /** @brief One continuously reachable run of anchors, real and inferred. */
    struct Segment
    {
        std::vector<Anchor> anchors; ///< Reference-ascending; end anchors are part of the segment.
    };

    /** @brief What finish() returns. */
    struct Result
    {
        bool valid = false;           ///< At least one complete window was analysed.
        bool inverted = false;        ///< The delivery reads polarity-inverted (reported, not fixed).
        std::vector<WindowResult> windows; ///< One entry per complete window, including empty ones.
        std::vector<Segment> segments;
        std::vector<T> corrected;     ///< Reference-length corrected delivery.
        std::vector<unsigned char> validSamples; ///< 1 where corrected holds a real sample, 0 elsewhere.
        int referenceLength = 0;      ///< Samples per track the result covers.
    };

    /**
     * @brief Allocates for the analysis geometry.
     * @param sampleRate Sample rate of both signals.
     * @param options    Analysis window, step, delay cap and chaining gates.
     *
     * The analysis frame is the smallest power of two that holds the requested
     * window and the +-maxAbsDelaySamples search range (at least 64 samples).
     * An invalid or non-finite specification is ignored, leaving the instance
     * unprepared.
     */
    void prepare(double sampleRate, const Options& options)
    {
        if (!(sampleRate > 0.0) || !std::isfinite(sampleRate)) return;
        if ((options.windowSamples < 4) || (options.hopSamples < 1)
            || (options.maxAbsDelaySamples < 1)) return;
        if (!(std::isfinite(options.maxAnchorDriftSamples)
              && (options.maxAnchorDriftSamples > 0.0))) return;
        if (!(std::isfinite(options.minConfidence))
            || (options.minConfidence < 0.0) || (options.minConfidence > 1.0)) return;
        if (!(std::isfinite(options.minCandidateSpacingSamples))
            || (options.minCandidateSpacingSamples < 0.0)) return;

        options_ = options;
        maxDelay_ = options.maxAbsDelaySamples;
        int frame = std::max(options.windowSamples, 2 * maxDelay_ + 2);
        frame_ = 64;
        while (frame_ < frame && frame_ < (1 << 26)) frame_ <<= 1;
        fft_ = std::make_unique<FFTReal<double>>(static_cast<size_t>(frame_));
        window_.resize(static_cast<size_t>(frame_));
        for (int i = 0; i < frame_; ++i)
            window_[static_cast<size_t>(i)] = 0.5 - 0.5 * std::cos(2.0 * pi<double> * i / frame_);
        refFrame_.assign(static_cast<size_t>(frame_ + 2), 0.0);
        delFrame_.assign(static_cast<size_t>(frame_ + 2), 0.0);
        spectrum_.assign(static_cast<size_t>(frame_ / 2 + 1), std::complex<double> {});
        corr_.assign(static_cast<size_t>(frame_ + 2), 0.0);
        prepared_ = true;
        reset();
    }

    /** @brief Forgets every block pushed and every stored sample. */
    void reset() noexcept
    {
        reference_.clear();
        delivery_.clear();
        written_ = 0;
    }

    /**
     * @brief Feeds the next stretch of both tracks (same length; channels
     *        averaged to mono). Allocates only to grow the retained PCM.
     */
    void push(AudioBufferView<const T> reference, AudioBufferView<const T> delivery)
    {
        if (!prepared_) return;
        const int n = std::min(reference.getNumSamples(), delivery.getNumSamples());
        const int rc = reference.getNumChannels();
        const int dc = delivery.getNumChannels();
        if (n <= 0 || rc <= 0 || dc <= 0) return;
        reference_.reserve(reference_.size() + static_cast<size_t>(n));
        delivery_.reserve(delivery_.size() + static_cast<size_t>(n));
        for (int i = 0; i < n; ++i)
        {
            double r = 0.0, d = 0.0;
            for (int c = 0; c < rc; ++c) r += static_cast<double>(reference.getChannel(c)[i]);
            for (int c = 0; c < dc; ++c) d += static_cast<double>(delivery.getChannel(c)[i]);
            reference_.push_back(std::isfinite(r) ? r / rc : 0.0);
            delivery_.push_back(std::isfinite(d) ? d / dc : 0.0);
            ++written_;
        }
    }

    /**
     * @brief Fits the piecewise delay map over everything pushed and renders
     *        the corrected audio. The instance keeps the retained PCM, so the
     *        result can be taken more than once.
     */
    [[nodiscard]] Result finish()
    {
        Result out;
        if (!prepared_) return out;
        out.referenceLength = static_cast<int>(written_);
        out.corrected.assign(static_cast<size_t>(written_), T(0));
        out.validSamples.assign(static_cast<size_t>(written_), 0);
        // A programme shorter than one frame holds no complete window: every
        // sample stays zero and invalid, and the result is marked not valid.
        if (written_ < static_cast<int64_t>(frame_)) return out;

        const std::vector<Window> windows = analyseWindows();
        out.windows.reserve(windows.size());
        for (const Window& window : windows)
        {
            WindowResult published;
            published.center = window.center;
            for (const Candidate& c : window.candidates)
            {
                CandidateInfo info;
                info.delaySamples = c.delay;
                info.deliverySample = c.deliveryPosition();
                info.confidence = c.confidence;
                info.inverted = c.inverted;
                published.candidates.push_back(info);
            }
            out.windows.push_back(std::move(published));
        }
        out.segments = buildSegments(windows);
        for (const WindowResult& window : out.windows)
            if (!window.empty()) { out.inverted = window.candidates.front().inverted; break; }
        render(out);
        out.valid = true;
        return out;
    }

    /** @brief One-shot convenience: aligns two whole buffers. Allocates. */
    static Result align(AudioBufferView<const T> reference,
                        AudioBufferView<const T> delivery,
                        double sampleRate, const Options& options)
    {
        OfflineAudioAligner self;
        self.prepare(sampleRate, options);
        self.push(reference, delivery);
        return self.finish();
    }

    /** @brief Analysis frame in samples (the power of two the window grew to). */
    [[nodiscard]] int getFrameSize() const noexcept { return frame_; }

private:
    struct Candidate
    {
        double delay = 0.0;       ///< Refined signed delay, positive when the delivery is late.
        double confidence = 0.0;
        int64_t center = 0;       ///< Reference coordinate of the window centre.
        int order = 0;            ///< Generation order within the window (final tie-break).
        bool inverted = false;
        [[nodiscard]] double deliveryPosition() const noexcept
        {
            return static_cast<double>(center) + delay;
        }
    };

    struct Window
    {
        int64_t center = 0;
        std::vector<Candidate> candidates;
        [[nodiscard]] bool empty() const noexcept { return candidates.empty(); }
    };

    /** A retained candidate and how it was reached inside one segment. */
    struct PathNode
    {
        int candidate = 0; ///< Index into the window's candidate list.
        int prev = -1;     ///< Index into the previous layer's node list.
        double score = 0.0; ///< Summed confidence of the real anchors on this path.
    };

    // -- Stage 1: per-window candidate extraction --------------------------------

    [[nodiscard]] std::vector<Window> analyseWindows()
    {
        std::vector<Window> windows;
        const int half = frame_ / 2;
        for (int64_t center = half; center + half <= written_;
             center += options_.hopSamples)
        {
            Window window;
            window.center = center;
            window.candidates = candidatesAt(center);
            windows.push_back(std::move(window));
        }
        return windows;
    }

    /** GCC-PHAT candidates of one complete reference window. */
    [[nodiscard]] std::vector<Candidate> candidatesAt(int64_t center)
    {
        const int half = frame_ / 2;
        const int64_t start = center - half;
        for (int i = 0; i < frame_; ++i)
        {
            const double w = window_[static_cast<size_t>(i)];
            refFrame_[static_cast<size_t>(i)] = w * reference_[static_cast<size_t>(start + i)];
            delFrame_[static_cast<size_t>(i)] = w * delivery_[static_cast<size_t>(start + i)];
        }
        fft_->forward(refFrame_.data(), refFrame_.data());
        fft_->forward(delFrame_.data(), delFrame_.data());
        for (int k = 0; k <= half; ++k)
        {
            const std::complex<double> a(refFrame_[static_cast<size_t>(2 * k)],
                                         refFrame_[static_cast<size_t>(2 * k + 1)]);
            const std::complex<double> b(delFrame_[static_cast<size_t>(2 * k)],
                                         delFrame_[static_cast<size_t>(2 * k + 1)]);
            spectrum_[static_cast<size_t>(k)] = b * std::conj(a);
        }

        double peakMag = 0.0;
        for (const auto& s : spectrum_) peakMag = std::max(peakMag, std::abs(s));
        if (!(peakMag > 0.0)) return {};

        const double floor = peakMag * 1e-9;
        for (int k = 0; k <= half; ++k)
        {
            std::complex<double> s = spectrum_[static_cast<size_t>(k)];
            const double m = std::abs(s);
            s = (m > floor) ? s / m : std::complex<double> {};
            corr_[static_cast<size_t>(2 * k)] = s.real();
            corr_[static_cast<size_t>(2 * k + 1)] = s.imag();
        }
        fft_->inverse(corr_.data(), corr_.data());
        auto correlationAt = [&](int tau) -> double {
            const int m = ((tau % frame_) + frame_) % frame_;
            return corr_[static_cast<size_t>(m)];
        };

        struct Peak { int lag; double magnitude; };
        std::vector<Peak> peaks;
        for (int tau = -maxDelay_; tau <= maxDelay_; ++tau)
        {
            const double here = std::abs(correlationAt(tau));
            const bool aboveLeft = (tau == -maxDelay_)
                || (here > std::abs(correlationAt(tau - 1)));
            const bool aboveRight = (tau == maxDelay_)
                || (here >= std::abs(correlationAt(tau + 1)));
            if (aboveLeft && aboveRight) peaks.push_back({ tau, here });
        }
        // Strongest absolute correlation first; equal strength prefers the
        // smaller absolute coarse lag, then the signed coarse lag ascending.
        std::sort(peaks.begin(), peaks.end(), [](const Peak& a, const Peak& b) {
            if (a.magnitude != b.magnitude) return a.magnitude > b.magnitude;
            if (std::abs(a.lag) != std::abs(b.lag))
                return std::abs(a.lag) < std::abs(b.lag);
            return a.lag < b.lag;
        });

        std::vector<Candidate> kept;
        int order = 0;
        for (const Peak& peak : peaks)
        {
            if (static_cast<int>(kept.size()) >= 3) break;
            const bool inverted = correlationAt(peak.lag) < 0.0;
            const double sign = inverted ? -1.0 : 1.0;
            const double ym = sign * correlationAt(peak.lag - 1);
            const double y0 = sign * correlationAt(peak.lag);
            const double yp = sign * correlationAt(peak.lag + 1);
            const double den = ym - 2.0 * y0 + yp;
            const double frac = (den < 0.0)
                ? std::clamp(0.5 * (ym - yp) / den, -0.5, 0.5) : 0.0;

            Candidate c;
            c.center = center;
            c.inverted = inverted;
            c.delay = refineDelay(peak.lag + frac, sign);
            c.confidence = confidenceAt(c.delay, sign);

            if (std::abs(c.delay) > static_cast<double>(maxDelay_)) continue;
            if (c.confidence < options_.minConfidence) continue;
            bool separated = true;
            for (const Candidate& other : kept)
            {
                if (std::abs(c.delay - other.delay)
                    < options_.minCandidateSpacingSamples) { separated = false; break; }
            }
            if (!separated) continue;
            c.order = order++;
            kept.push_back(std::move(c));
        }
        return kept;
    }

    /** Phase-slope refinement of the cross-spectrum around a first delay. */
    [[nodiscard]] double refineDelay(double start, double sign) const noexcept
    {
        double d = start;
        for (int it = 0; it < 8; ++it)
        {
            double num = 0.0, den = 0.0;
            for (int k = 1; k < frame_ / 2; ++k)
            {
                const double w = 2.0 * pi<double> * k / frame_;
                const std::complex<double> s = spectrum_[static_cast<size_t>(k)] * sign
                    * std::polar(1.0, w * d);
                const double mag = std::abs(s);
                if (!(mag > 0.0)) continue;
                const double phi = std::arg(s); // ~ -w * (delay - d)
                num += mag * w * phi;
                den += mag * w * w;
            }
            if (!(den > 0.0)) break;
            const double step = -num / den;
            d += step;
            if (std::abs(step) < 1e-9) break;
        }
        return d;
    }

    /** Share of the cross-spectrum consistent with one delay, in [0, 1]. */
    [[nodiscard]] double confidenceAt(double delay, double sign) const noexcept
    {
        std::complex<double> agree {};
        double total = 0.0;
        for (int k = 1; k < frame_ / 2; ++k)
        {
            const double w = 2.0 * pi<double> * k / frame_;
            const std::complex<double> s = spectrum_[static_cast<size_t>(k)] * sign;
            agree += s * std::polar(1.0, w * delay);
            total += std::abs(s);
        }
        return (total > 0.0) ? std::clamp(std::abs(agree) / total, 0.0, 1.0) : 0.0;
    }

    // -- Stage 2: reachable-path segments ---------------------------------------

    [[nodiscard]] std::vector<Segment> buildSegments(const std::vector<Window>& windows) const
    {
        std::vector<Segment> segments;
        const int count = static_cast<int>(windows.size());
        int w = firstNonEmpty(windows, 0);
        while (w < count)
        {
            // One layer per non-empty window reached from this segment's start.
            std::vector<std::vector<PathNode>> layers;
            std::vector<int> layerWindow;
            std::vector<bool> layerGap;
            layers.push_back(rootLayer(windows[static_cast<size_t>(w)]));
            layerWindow.push_back(w);
            layerGap.push_back(false);

            int probe = w + 1;
            while (probe < count)
            {
                if (windows[static_cast<size_t>(probe)].empty()) { ++probe; continue; }
                const int previousWindow = layerWindow.back();
                const int span = probe - previousWindow;
                if (span > 2) break; // Two or more empty windows: long blank, split.
                const bool gap = (span == 2);
                const double driftLimit = gap
                    ? 2.0 * options_.maxAnchorDriftSamples
                    : options_.maxAnchorDriftSamples;
                std::vector<PathNode> next = extendLayer(
                    windows, layers, layerWindow,
                    static_cast<int>(layers.size()) - 1,
                    windows[static_cast<size_t>(probe)], driftLimit);
                if (next.empty()) break; // No reachable successor: close here.
                layers.push_back(std::move(next));
                layerWindow.push_back(probe);
                layerGap.push_back(gap);
                ++probe;
            }

            segments.push_back(extractSegment(windows, layers, layerWindow, layerGap));
            w = firstNonEmpty(windows, probe);
        }
        return segments;
    }

    [[nodiscard]] static int firstNonEmpty(const std::vector<Window>& windows, int from) noexcept
    {
        for (int i = std::max(0, from); i < static_cast<int>(windows.size()); ++i)
            if (!windows[static_cast<size_t>(i)].empty()) return i;
        return static_cast<int>(windows.size());
    }

    [[nodiscard]] static std::vector<PathNode> rootLayer(const Window& window)
    {
        std::vector<PathNode> roots;
        roots.reserve(window.candidates.size());
        for (int i = 0; i < static_cast<int>(window.candidates.size()); ++i)
            roots.push_back({ i, -1, window.candidates[static_cast<size_t>(i)].confidence });
        return roots;
    }

    /** Reachable nodes of one more non-empty window from the previous layer. */
    [[nodiscard]] std::vector<PathNode> extendLayer(const std::vector<Window>& windows,
                                                    const std::vector<std::vector<PathNode>>& layers,
                                                    const std::vector<int>& layerWindow,
                                                    int previousLayer,
                                                    const Window& current,
                                                    double driftLimit) const
    {
        const Window& previous = windows[static_cast<size_t>(layerWindow[static_cast<size_t>(previousLayer)])];
        const auto& prior = layers[static_cast<size_t>(previousLayer)];
        std::vector<PathNode> nodes;
        for (int ci = 0; ci < static_cast<int>(current.candidates.size()); ++ci)
        {
            const Candidate& cand = current.candidates[static_cast<size_t>(ci)];
            int bestPrev = -1;
            for (int pi = 0; pi < static_cast<int>(prior.size()); ++pi)
            {
                const Candidate& pred
                    = previous.candidates[static_cast<size_t>(prior[static_cast<size_t>(pi)].candidate)];
                if (!(cand.deliveryPosition() > pred.deliveryPosition())) continue;
                if (!(std::abs(cand.delay - pred.delay) <= driftLimit)) continue;
                if (bestPrev < 0
                    || preferNode(windows, layers, layerWindow, previousLayer, pi, bestPrev))
                    bestPrev = pi;
            }
            if (bestPrev >= 0)
            {
                nodes.push_back({ ci, bestPrev,
                                  prior[static_cast<size_t>(bestPrev)].score + cand.confidence });
            }
        }
        return nodes;
    }

    /** Full ordering of two nodes of one layer: the higher confidence sum,
     *  then the lexicographically smaller absolute-delay vector from the
     *  segment start, then the smaller candidate generation order. */
    [[nodiscard]] bool preferNode(const std::vector<Window>& windows,
                                  const std::vector<std::vector<PathNode>>& layers,
                                  const std::vector<int>& layerWindow,
                                  int layer, int lhsNode, int rhsNode) const
    {
        const PathNode& lhs = layers[static_cast<size_t>(layer)][static_cast<size_t>(lhsNode)];
        const PathNode& rhs = layers[static_cast<size_t>(layer)][static_cast<size_t>(rhsNode)];
        if (lhs.score != rhs.score) return lhs.score > rhs.score;
        // Reconstruct both prefixes from the segment start forward.
        std::vector<int> leftChain, rightChain;
        for (int node = lhsNode, l = layer; l >= 0;
             node = layers[static_cast<size_t>(l)][static_cast<size_t>(node)].prev, --l)
            leftChain.push_back(node);
        for (int node = rhsNode, l = layer; l >= 0;
             node = layers[static_cast<size_t>(l)][static_cast<size_t>(node)].prev, --l)
            rightChain.push_back(node);
        std::reverse(leftChain.begin(), leftChain.end());
        std::reverse(rightChain.begin(), rightChain.end());
        auto candidateAt = [&](int l, int node) -> const Candidate& {
            const Window& win = windows[static_cast<size_t>(layerWindow[static_cast<size_t>(l)])];
            return win.candidates[static_cast<size_t>(
                layers[static_cast<size_t>(l)][static_cast<size_t>(node)].candidate)];
        };
        for (std::size_t p = 0; p < leftChain.size(); ++p)
        {
            const double ld = std::abs(candidateAt(static_cast<int>(p), leftChain[p]).delay);
            const double rd = std::abs(candidateAt(static_cast<int>(p), rightChain[p]).delay);
            if (ld != rd) return ld < rd;
        }
        for (std::size_t p = 0; p < leftChain.size(); ++p)
        {
            const int lo = candidateAt(static_cast<int>(p), leftChain[p]).order;
            const int ro = candidateAt(static_cast<int>(p), rightChain[p]).order;
            if (lo != ro) return lo < ro;
        }
        return false;
    }

    /** Backtracks the best end node and splices in midpoint inferred anchors. */
    [[nodiscard]] Segment extractSegment(const std::vector<Window>& windows,
                                         const std::vector<std::vector<PathNode>>& layers,
                                         const std::vector<int>& layerWindow,
                                         const std::vector<bool>& layerGap) const
    {
        int bestNode = 0;
        const int lastLayer = static_cast<int>(layers.size()) - 1;
        const auto& lastLayerNodes = layers.back();
        for (int i = 1; i < static_cast<int>(lastLayerNodes.size()); ++i)
            if (preferNode(windows, layers, layerWindow, lastLayer, i, bestNode)) bestNode = i;

        struct RealPoint { int window; int candidate; };
        std::vector<RealPoint> chain;
        int node = bestNode;
        for (int layer = static_cast<int>(layers.size()) - 1; layer >= 0; --layer)
        {
            chain.push_back({ layerWindow[static_cast<size_t>(layer)],
                              layers[static_cast<size_t>(layer)][static_cast<size_t>(node)].candidate });
            node = layers[static_cast<size_t>(layer)][static_cast<size_t>(node)].prev;
        }
        std::reverse(chain.begin(), chain.end());

        Segment segment;
        for (std::size_t p = 0; p < chain.size(); ++p)
        {
            if (p > 0 && layerGap[static_cast<size_t>(p)])
            {
                const Candidate& before = windows[static_cast<size_t>(chain[p - 1].window)]
                                              .candidates[static_cast<size_t>(chain[p - 1].candidate)];
                const Candidate& after = windows[static_cast<size_t>(chain[p].window)]
                                             .candidates[static_cast<size_t>(chain[p].candidate)];
                Anchor mid;
                mid.referenceSample = (before.center + after.center) / 2;
                mid.deliverySample = (before.deliveryPosition() + after.deliveryPosition()) * 0.5;
                mid.delaySamples = mid.deliverySample - static_cast<double>(mid.referenceSample);
                mid.confidence = 0.0;
                mid.inferred = true;
                segment.anchors.push_back(mid);
            }
            const Candidate& c = windows[static_cast<size_t>(chain[p].window)]
                                     .candidates[static_cast<size_t>(chain[p].candidate)];
            Anchor anchor;
            anchor.referenceSample = c.center;
            anchor.deliverySample = c.deliveryPosition();
            anchor.delaySamples = c.delay;
            anchor.confidence = c.confidence;
            anchor.inferred = false;
            segment.anchors.push_back(anchor);
        }
        return segment;
    }

    // -- Stage 3: fractional-coordinate resampling ------------------------------

    void render(Result& out) const
    {
        const int64_t deliveryLength = static_cast<int64_t>(delivery_.size());
        for (const Segment& segment : out.segments)
        {
            const auto& anchors = segment.anchors;
            if (anchors.empty()) continue;
            const int64_t first = anchors.front().referenceSample;
            const int64_t last = anchors.back().referenceSample;
            if (anchors.size() == 1)
            {
                // An isolated anchor is available only at its exact position.
                if (first < 0 || first >= written_) continue;
                const int64_t q = std::llround(anchors.front().deliverySample);
                if (q >= 0 && q < deliveryLength)
                {
                    out.corrected[static_cast<size_t>(first)] =
                        static_cast<T>(delivery_[static_cast<size_t>(q)]);
                    out.validSamples[static_cast<size_t>(first)] = 1;
                }
                continue;
            }
            int interval = 0; // Index of the left anchor of the active interval.
            for (int64_t i = std::max<int64_t>(first, 0); i <= last && i < written_; ++i)
            {
                while (interval + 1 < static_cast<int>(anchors.size())
                       && anchors[static_cast<size_t>(interval + 1)].referenceSample < i)
                    ++interval;
                const Anchor& a = anchors[static_cast<size_t>(interval)];
                const Anchor& b = (interval + 1 < static_cast<int>(anchors.size()))
                    ? anchors[static_cast<size_t>(interval + 1)]
                    : anchors.back();
                const double span = static_cast<double>(b.referenceSample - a.referenceSample);
                const double t = (span > 0.0)
                    ? static_cast<double>(i - a.referenceSample) / span : 0.0;
                const double position = a.deliverySample
                    + t * (b.deliverySample - a.deliverySample);
                if (!std::isfinite(position) || position < 0.0) continue;
                const int64_t p = static_cast<int64_t>(std::floor(position));
                // The four-point stencil i-1, i, i+1, i+2 must stay in bounds.
                if (p - 1 < 0 || p + 2 >= deliveryLength) continue;
                const T y0 = static_cast<T>(delivery_[static_cast<size_t>(p - 1)]);
                const T y1 = static_cast<T>(delivery_[static_cast<size_t>(p)]);
                const T y2 = static_cast<T>(delivery_[static_cast<size_t>(p + 1)]);
                const T y3 = static_cast<T>(delivery_[static_cast<size_t>(p + 2)]);
                const T frac = static_cast<T>(position - static_cast<double>(p));
                out.corrected[static_cast<size_t>(i)] =
                    interpolateHermite(y0, y1, y2, y3, frac);
                out.validSamples[static_cast<size_t>(i)] = 1;
            }
        }
    }

    Options options_;
    int maxDelay_ = 1;
    int frame_ = 64;
    bool prepared_ = false;
    std::unique_ptr<FFTReal<double>> fft_;
    std::vector<double> window_, refFrame_, delFrame_, corr_, reference_, delivery_;
    std::vector<std::complex<double>> spectrum_;
    int64_t written_ = 0;
};

} // namespace dspark
