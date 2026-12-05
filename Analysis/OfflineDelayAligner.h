// DSPark - Professional Audio DSP Framework
// Copyright (c) 2026 Cristian Moresi - MIT License

#pragma once

/**
 * @file OfflineDelayAligner.h
 * @brief Piecewise delay between a complete reference and delivery, with
 *        reviewable anchors and a reference-length corrected render.
 *
 * OFFLINE ONLY. DelayEstimator answers "one delay for the whole programme".
 * Two devices recording the same event do not keep one delay: the start can
 * differ by tens of samples, the clocks then drift, and a percussive bed makes
 * several correlation peaks equally plausible. This component fits the delay
 * piecewise, keeps up to three separated candidates per complete reference
 * window, links them into segments by drift and delivery-coordinate order, and
 * renders the delivery onto the reference timeline.
 *
 * Candidates. Every window uses the DelayEstimator method: the cross-spectrum
 * delivery x conj(reference), GCC-PHAT (every bin normalised to unit magnitude)
 * for the coarse peak search, a parabola through the peak for a first
 * fraction, and the weighted phase-slope fit over the cross-spectrum for the
 * sub-sample residual and confidence. Coarse peaks are examined strongest
 * first; equal peaks prefer the smaller absolute coarse delay, then the
 * smaller signed coarse delay. After refinement a candidate is dropped when
 * its delay exceeds the absolute limit or its confidence is below the gate,
 * and candidates closer than the minimum spacing (measured on the refined
 * delays) are dropped. At most three survive. A candidate records the
 * reference coordinate of its window centre and its delivery coordinate,
 * which is the reference coordinate plus the delay.
 *
 * Segments. Starting from the first window with candidates, reachable
 * candidates are kept window by window. Consecutive candidates must obey the
 * per-window drift limit on their delays and their delivery coordinates must
 * strictly increase. When a later window has no reachable successor, the
 * segment ends at the last window that was still reachable and a new
 * independent segment starts at that unsuccessful window. One completely
 * empty window may be crossed, using twice the drift limit and still
 * requiring increasing delivery coordinates; a longer blank ends the segment.
 * A crossed empty window gains an extrapolated anchor at the linear midpoint
 * of the enclosing real anchors; it scores zero confidence.
 *
 * Each segment selects, among its reachable complete paths (one real anchor
 * per window of the segment), the path with the highest total confidence of
 * its real anchors. Ties compare the sequences of absolute delays
 * lexicographically (smaller first); if still equal, the order in which the
 * candidates were generated decides. Returned anchors carry an extrapolated
 * flag, so a reviewer can tell measured anchors from inferred ones.
 *
 * Rendering. The output has the reference length. Adjacent anchors define a
 * linear fractional-coordinate map: output reference r between anchors A and B
 * reads the delivery at dA + (r - rA)(dB - dA)/(rB - rA). With integer read
 * position i, the four samples i-1, i, i+1, i+2 go through Catmull-Rom
 * (Hermite form). Both endpoint anchors are inside the segment; an isolated
 * anchor is usable only at its exact reference position. Samples between
 * segments, outside a segment, or whose four delivery samples cross the
 * delivery boundary are zero and marked invalid. Polarity is reported per
 * anchor, never applied.
 *
 * Streaming: prepare() once, push() matching blocks of both tracks, then
 * finish(). Only the average of each input's channels drives the fit; the
 * delivery channels are rendered independently.
 *
 * Threading: worker-thread API. prepare() and push() allocate; finish() is
 * const and allocates the result. No audio-callback use.
 *
 * Dependencies: DelayEstimator.h, AudioBuffer.h, Interpolation.h.
 */

#include "DelayEstimator.h"
#include "../Core/AudioBuffer.h"
#include "../Core/Interpolation.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <utility>
#include <vector>

namespace dspark
{

/**
 * @class OfflineDelayAligner
 * @brief Offline piecewise delay fit and reference-length correction render.
 *
 * @code
 *   dspark::OfflineDelayAligner<float> fitter;
 *   fitter.prepare(48000.0, {});
 *   for (each block) fitter.push(referenceBlock, deliveryBlock);
 *   const auto result = fitter.finish();
 *   if (result.succeeded()) review(result.anchorSpan(), result.corrected);
 * @endcode
 *
 * @tparam T Sample type (float or double).
 */
template <FloatType T> class OfflineDelayAligner final
{
  public:
    /** @brief Window geometry, gates and the two drift bounds. */
    struct Options
    {
        int windowFrames = 16384;          ///< Complete reference window length (>= 1).
        int hopFrames = 4096;              ///< Window start step (>= 1).
        double maxDelaySamples = 4800.0;   ///< Absolute delay limit either way (> 0).
        double maxDriftSamples = 128.0;    ///< Most delay change between consecutive anchors (>= 0).
        double minConfidence = 0.5;        ///< Candidate confidence gate in [0,1].
        double minCandidateSpacing = 16.0; ///< Least refined-delay separation between kept candidates (>= 0).
        static constexpr int maxCandidates = 3; ///< Kept candidates per window.

        [[nodiscard]] bool isValid() const noexcept
        {
            return windowFrames >= 1 && hopFrames >= 1 && std::isfinite(maxDelaySamples) &&
                   maxDelaySamples > 0.0 && maxDelaySamples <= 16777216.0 &&
                   std::isfinite(maxDriftSamples) && maxDriftSamples >= 0.0 &&
                   std::isfinite(minConfidence) && minConfidence >= 0.0 &&
                   minConfidence <= 1.0 && std::isfinite(minCandidateSpacing) &&
                   minCandidateSpacing >= 0.0;
        }
    };

    /** @brief One reviewed anchor; extrapolated anchors have zero confidence. */
    struct Anchor
    {
        std::int64_t referenceFrame = 0; ///< Reference coordinate (window centre, or its midpoint).
        double delaySamples = 0.0;       ///< Positive: the delivery is late.
        double deliveryFrame = 0.0;      ///< referenceFrame + delaySamples.
        double confidence = 0.0;         ///< Candidate confidence; zero if extrapolated.
        bool extrapolated = false;       ///< Inferred across one empty window.
        bool inverted = false;           ///< Candidate polarity; reported, never applied.
    };

    /** @brief One kept candidate in one complete reference window. */
    struct Candidate
    {
        std::int64_t window = 0;         ///< Window index, by start frame / hop.
        std::int64_t referenceFrame = 0; ///< Reference coordinate of the window centre.
        double delaySamples = 0.0;       ///< Refined delay; positive means the delivery is late.
        double deliveryFrame = 0.0;      ///< referenceFrame + delaySamples.
        double confidence = 0.0;         ///< 0..1 phase-consistency share.
        bool inverted = false;           ///< Coarse-peak polarity; reported, never applied.
        int generation = 0;              ///< Global candidate generation order.
    };

    /** @brief A run of anchors sharing one reachable path. */
    struct Segment
    {
        std::size_t firstAnchor = 0; ///< Index into Result::anchors.
        std::size_t anchorCount = 0; ///< Includes extrapolated anchors.
        std::size_t realAnchorCount = 0;
        std::int64_t firstWindow = 0; ///< Window index of the first real anchor.
        std::int64_t lastWindow = 0;  ///< Window index of the last real anchor.
        double confidenceSum = 0.0;   ///< Real anchors only.
    };

    /** @brief Complete fit and render; a failed result owns no audio. */
    struct Result
    {
        bool valid = false;
        std::vector<Anchor> anchors;
        std::vector<Segment> segments;
        std::vector<Candidate> candidates; ///< Every kept candidate, in generation order.
        AudioBuffer<T> corrected;              ///< Reference-length delivery render.
        std::vector<std::uint8_t> validFrames; ///< One flag per corrected frame.
        std::int64_t referenceFrames = 0;
        std::int64_t deliveryFrames = 0;
        int channels = 0;
        std::int64_t validFramesCount = 0;
        std::int64_t realAnchors = 0;
        std::int64_t extrapolatedAnchors = 0;
        std::int64_t invertedAnchors = 0;

        [[nodiscard]] bool succeeded() const noexcept { return valid; }
        [[nodiscard]] std::span<const Anchor> anchorSpan() const noexcept
        {
            return std::span<const Anchor>(anchors.data(), anchors.size());
        }
        [[nodiscard]] std::span<const Segment> segmentSpan() const noexcept
        {
            return std::span<const Segment>(segments.data(), segments.size());
        }
        [[nodiscard]] std::span<const Candidate> candidateSpan() const noexcept
        {
            return std::span<const Candidate>(candidates.data(), candidates.size());
        }
        [[nodiscard]] bool isValidFrame(std::int64_t frame) const noexcept
        {
            return frame >= 0 && frame < referenceFrames &&
                   frame < static_cast<std::int64_t>(validFrames.size()) &&
                   validFrames[static_cast<std::size_t>(frame)] != 0;
        }
    };

    /** @brief Resets and validates the configuration. */
    void prepare(double sampleRate, Options options = {})
    {
        sampleRate_ = sampleRate;
        options_ = options;
        failed_ = !(sampleRate > 0.0) || !std::isfinite(sampleRate) || !options.isValid();
        referenceMono_.clear();
        deliveryMono_.clear();
        deliveryPcm_.clear();
        referenceChannelCount_ = 0;
        deliveryChannelCount_ = 0;
    }

    /** @brief The configuration in force. */
    [[nodiscard]] Options getOptions() const noexcept { return options_; }

    /**
     * @brief Appends matching blocks of both tracks. Both are averaged to one
     *        channel for the fit; delivery channels are retained for the
     *        render. A failed push leaves the instance invalid.
     */
    void push(AudioBufferView<const T> reference, AudioBufferView<const T> delivery) noexcept
    {
        if (failed_) return;
        const int n = std::min(reference.getNumSamples(), delivery.getNumSamples());
        const int rc = reference.getNumChannels(), dc = delivery.getNumChannels();
        if (n <= 0 || rc <= 0 || dc <= 0) return;
        if (deliveryChannelCount_ != 0 &&
            (dc != deliveryChannelCount_ || rc != referenceChannelCount_))
        {
            failed_ = true;
            return;
        }
        if (dc > 16)
        {
            failed_ = true;
            return;
        }
        try
        {
            if (deliveryChannelCount_ == 0)
            {
                deliveryChannelCount_ = dc;
                referenceChannelCount_ = rc;
                deliveryPcm_.resize(static_cast<std::size_t>(dc));
            }
            const std::size_t old = referenceMono_.size();
            referenceMono_.resize(old + static_cast<std::size_t>(n));
            deliveryMono_.resize(old + static_cast<std::size_t>(n));
            for (auto &channel : deliveryPcm_)
                channel.resize(old + static_cast<std::size_t>(n));
            for (int i = 0; i < n; ++i)
            {
                double r = 0.0;
                for (int c = 0; c < rc; ++c)
                {
                    const double v = static_cast<double>(reference.getChannel(c)[i]);
                    r += std::isfinite(v) ? v : 0.0;
                }
                referenceMono_[old + static_cast<std::size_t>(i)] = r / rc;
                double d = 0.0;
                for (int c = 0; c < dc; ++c)
                {
                    const double v = static_cast<double>(delivery.getChannel(c)[i]);
                    d += std::isfinite(v) ? v : 0.0;
                    deliveryPcm_[static_cast<std::size_t>(c)]
                                [old + static_cast<std::size_t>(i)] =
                        std::isfinite(v) ? delivery.getChannel(c)[i] : T(0);
                }
                deliveryMono_[old + static_cast<std::size_t>(i)] = d / dc;
            }
        }
        catch (...)
        {
            failed_ = true;
        }
    }

    /** @brief The fit and render over everything pushed. Idempotent. */
    [[nodiscard]] Result finish() const
    {
        Result result;
        if (failed_ || referenceMono_.empty() || deliveryMono_.empty()) return result;
        try
        {
            build(result);
        }
        catch (...)
        {
            result = Result{};
        }
        return result;
    }

    /** @brief One-call convenience: pushes both complete buffers and finishes. */
    [[nodiscard]] static Result align(AudioBufferView<const T> reference,
                                      AudioBufferView<const T> delivery, double sampleRate,
                                      Options options = {})
    {
        OfflineDelayAligner fitter;
        fitter.prepare(sampleRate, options);
        fitter.push(reference, delivery);
        return fitter.finish();
    }

  private:
    /** @brief One surviving candidate in one window (internal). */
    struct WindowCandidate
    {
        std::int64_t window = 0;
        std::int64_t referenceFrame = 0;
        double delay = 0.0;
        double deliveryFrame = 0.0;
        double confidence = 0.0;
        bool inverted = false;
        int generation = 0;
    };

    /** @brief One non-empty window, in window order. */
    struct Layer
    {
        std::int64_t window = 0;
        std::vector<WindowCandidate> candidates;
    };

    /** @brief Best path ending at one candidate of one layer. */
    struct PathState
    {
        bool reachable = false;
        double score = 0.0;     ///< Sum of real-anchor confidences on the path.
        int previous = -1;      ///< WindowCandidate index in the previous layer.
        int rank = 0;           ///< Ordering within its layer; smaller is better.
    };

    void build(Result &result) const
    {
        const Options &o = options_;
        const std::int64_t referenceFrames = static_cast<std::int64_t>(referenceMono_.size());
        const std::int64_t deliveryFrames = static_cast<std::int64_t>(deliveryMono_.size());
        if (referenceFrames > std::numeric_limits<int>::max() ||
            deliveryFrames > std::numeric_limits<int>::max())
            return;
        const std::int64_t windowFrames = o.windowFrames;
        const std::int64_t hopFrames = o.hopFrames;
        const std::int64_t maxDelay = static_cast<std::int64_t>(std::ceil(o.maxDelaySamples));

        result.valid = true;
        result.referenceFrames = referenceFrames;
        result.deliveryFrames = deliveryFrames;
        result.channels = deliveryChannelCount_;
        result.corrected.resize(deliveryChannelCount_, static_cast<int>(referenceFrames));
        result.validFrames.assign(static_cast<std::size_t>(referenceFrames), 0);

        if (referenceFrames < windowFrames || deliveryChannelCount_ == 0) return;

        const std::int64_t windows = (referenceFrames - windowFrames) / hopFrames + 1;
        const double delayedLength = 2.0 * static_cast<double>(windowFrames) +
                                     4.0 * static_cast<double>(maxDelay);
        if (!(delayedLength > 0.0) || delayedLength > static_cast<double>(1 << 26))
            return;
        std::size_t fftSize = 4;
        while (static_cast<double>(fftSize) < delayedLength) fftSize <<= 1;
        if (fftSize > (std::size_t{1} << 26)) return;

        FFTReal<double> fft(fftSize);
        const std::size_t bins = fftSize / 2 + 1;
        std::vector<double> hann(static_cast<std::size_t>(windowFrames));
        for (std::int64_t i = 0; i < windowFrames; ++i)
            hann[static_cast<std::size_t>(i)] =
                0.5 - 0.5 * std::cos(2.0 * pi<double> * static_cast<double>(i) /
                                     static_cast<double>(windowFrames));

        std::vector<double> refTime(fftSize, 0.0), deliveryTime(fftSize, 0.0);
        std::vector<double> spectrumA(fftSize + 2, 0.0), spectrumB(fftSize + 2, 0.0);
        std::vector<double> spectrumC(fftSize + 2, 0.0), product(fftSize + 2, 0.0);
        std::vector<double> correlation(fftSize, 0.0), candidateTime(fftSize, 0.0);
        std::vector<std::complex<double>> cross(bins);

        std::vector<Layer> layers;
        int generation = 0;

        for (std::int64_t w = 0; w < windows; ++w)
        {
            const std::int64_t start = w * hopFrames;
            const std::int64_t centre = start + windowFrames / 2;
            std::fill(refTime.begin(), refTime.end(), 0.0);
            std::fill(deliveryTime.begin(), deliveryTime.end(), 0.0);
            double energy = 0.0;
            for (std::int64_t i = 0; i < windowFrames; ++i)
            {
                const double h = hann[static_cast<std::size_t>(i)];
                const double v = h * referenceMono_[static_cast<std::size_t>(start + i)];
                refTime[static_cast<std::size_t>(i)] = v;
                energy += v * v;
            }
            if (!(energy > 0.0)) continue;
            // Delivery segment [start - maxDelay, start + windowFrames + maxDelay):
            // the whole span any coarse delay in the search range can read.
            const std::int64_t deliverySegmentLength = windowFrames + 2 * maxDelay;
            for (std::int64_t m = 0; m < deliverySegmentLength; ++m)
            {
                const std::int64_t d = start - maxDelay + m;
                if (d >= 0 && d < deliveryFrames)
                    deliveryTime[static_cast<std::size_t>(m)] =
                        deliveryMono_[static_cast<std::size_t>(d)];
            }
            fft.forward(refTime.data(), spectrumA.data());
            fft.forward(deliveryTime.data(), spectrumB.data());

            // GCC-PHAT coarse correlation. Linear cross-correlation of the
            // windowed reference with the delivery segment has its peak at
            // index (delay + maxDelay).
            double peakMag = 0.0;
            for (std::size_t k = 0; k < bins; ++k)
            {
                const std::complex<double> a(spectrumA[2 * k], spectrumA[2 * k + 1]);
                const std::complex<double> b(spectrumB[2 * k], spectrumB[2 * k + 1]);
                peakMag = std::max(peakMag, std::abs(b * std::conj(a)));
            }
            if (!(peakMag > 0.0)) continue;
            const double floor = peakMag * 1e-9;
            for (std::size_t k = 0; k < bins; ++k)
            {
                const std::complex<double> a(spectrumA[2 * k], spectrumA[2 * k + 1]);
                const std::complex<double> b(spectrumB[2 * k], spectrumB[2 * k + 1]);
                std::complex<double> s = b * std::conj(a);
                const double m = std::abs(s);
                s = (m > floor) ? s / m : std::complex<double>{};
                product[2 * k] = s.real();
                product[2 * k + 1] = s.imag();
            }
            fft.inverse(product.data(), correlation.data());

            double strongest = 0.0;
            for (std::int64_t n = 0; n <= 2 * maxDelay; ++n)
                strongest = std::max(strongest, std::abs(correlation[static_cast<std::size_t>(n)]));
            if (!(strongest > 1e-12)) continue;

            std::vector<std::pair<double, std::int64_t>> peaks;
            for (std::int64_t n = 0; n <= 2 * maxDelay; ++n)
            {
                const double v = std::abs(correlation[static_cast<std::size_t>(n)]);
                const bool left = n > 0 ? v >= std::abs(correlation[static_cast<std::size_t>(n - 1)])
                                        : true;
                const bool right = n < 2 * maxDelay
                                       ? v > std::abs(correlation[static_cast<std::size_t>(n + 1)])
                                       : true;
                if (left && right) peaks.emplace_back(v, n);
            }
            std::sort(peaks.begin(), peaks.end(), [&](const auto &x, const auto &y) {
                if (x.first != y.first) return x.first > y.first;
                const std::int64_t cx = x.second - maxDelay, cy = y.second - maxDelay;
                if (std::abs(cx) != std::abs(cy)) return std::abs(cx) < std::abs(cy);
                return cx < cy;
            });
            // The peak height of the unit-magnitude correlation is very nearly
            // the confidence the refinement reaches there: 2c - 1 of the
            // normalised correlation equals the phase-consistency share. A
            // peak below the gate with a small margin therefore cannot produce
            // a candidate. This bounds the refinements on noisy material (one
            // FFT per examined peak) without discarding a viable one.
            const double peakGate = 0.5 * o.minConfidence;
            constexpr int maxExaminedPeaks = 32;

            std::vector<WindowCandidate> kept;
            int examinedPeaks = 0;
            for (const auto &[peak, n] : peaks)
            {
                if (peak < peakGate) break;
                if (examinedPeaks >= maxExaminedPeaks) break;
                ++examinedPeaks;
                const std::int64_t coarse = n - maxDelay;
                const double sign = correlation[static_cast<std::size_t>(n)] < 0.0 ? -1.0 : 1.0;
                const bool inverted = sign < 0.0;
                double fraction = 0.0;
                if (n > 0 && n < 2 * maxDelay)
                {
                    const double ym = sign * correlation[static_cast<std::size_t>(n - 1)];
                    const double y0 = sign * correlation[static_cast<std::size_t>(n)];
                    const double yp = sign * correlation[static_cast<std::size_t>(n + 1)];
                    const double den = ym - 2.0 * y0 + yp;
                    fraction = den < 0.0 ? std::clamp(0.5 * (ym - yp) / den, -0.5, 0.5) : 0.0;
                }

                // Precise cross-spectrum: the delivery framed at the coarse
                // delay under the same Hann window. The phase slope then holds
                // (delay - coarse).
                std::fill(candidateTime.begin(), candidateTime.end(), 0.0);
                const std::int64_t dstart = start + coarse;
                for (std::int64_t i = 0; i < windowFrames; ++i)
                {
                    const std::int64_t d = dstart + i;
                    if (d >= 0 && d < deliveryFrames)
                        candidateTime[static_cast<std::size_t>(i)] =
                            hann[static_cast<std::size_t>(i)] *
                            deliveryMono_[static_cast<std::size_t>(d)];
                }
                fft.forward(candidateTime.data(), spectrumC.data());
                for (std::size_t k = 0; k < bins; ++k)
                {
                    const std::complex<double> a(spectrumA[2 * k], spectrumA[2 * k + 1]);
                    const std::complex<double> b(spectrumC[2 * k], spectrumC[2 * k + 1]);
                    cross[k] = b * std::conj(a) * sign;
                }

                double residual = fraction;
                for (int iteration = 0; iteration < 8; ++iteration)
                {
                    double num = 0.0, den = 0.0;
                    for (std::size_t k = 1; k < bins - 1; ++k)
                    {
                        const double w = 2.0 * pi<double> * static_cast<double>(k) /
                                         static_cast<double>(fftSize);
                        const std::complex<double> s = cross[k] * std::polar(1.0, w * residual);
                        const double m = std::abs(s);
                        if (!(m > 0.0)) continue;
                        num += m * w * std::arg(s);
                        den += m * w * w;
                    }
                    if (!(den > 0.0)) break;
                    const double step = -num / den;
                    residual += step;
                    if (std::abs(step) < 1e-9) break;
                }
                std::complex<double> agree {};
                double total = 0.0;
                for (std::size_t k = 1; k < bins - 1; ++k)
                {
                    const double w = 2.0 * pi<double> * static_cast<double>(k) /
                                     static_cast<double>(fftSize);
                    agree += cross[k] * std::polar(1.0, w * residual);
                    total += std::abs(cross[k]);
                }
                if (!(total > 0.0)) continue;
                const double confidence = std::clamp(std::abs(agree) / total, 0.0, 1.0);
                const double delay = static_cast<double>(coarse) + residual;
                if (!std::isfinite(delay) || !std::isfinite(confidence)) continue;
                if (std::abs(delay) > o.maxDelaySamples) continue;
                if (confidence < o.minConfidence) continue;
                bool separated = true;
                for (const auto &c : kept)
                    if (std::abs(c.delay - delay) < o.minCandidateSpacing) separated = false;
                if (!separated) continue;
                WindowCandidate candidate;
                candidate.window = w;
                candidate.referenceFrame = centre;
                candidate.delay = delay;
                candidate.deliveryFrame = static_cast<double>(centre) + delay;
                candidate.confidence = confidence;
                candidate.inverted = inverted;
                candidate.generation = generation++;
                kept.push_back(candidate);
                if (static_cast<int>(kept.size()) >= Options::maxCandidates) break;
            }
            if (!kept.empty()) layers.push_back(Layer{w, std::move(kept)});
        }

        for (const auto &layer : layers)
            for (const auto &c : layer.candidates)
            {
                Candidate out;
                out.window = c.window;
                out.referenceFrame = c.referenceFrame;
                out.delaySamples = c.delay;
                out.deliveryFrame = c.deliveryFrame;
                out.confidence = c.confidence;
                out.inverted = c.inverted;
                out.generation = c.generation;
                result.candidates.push_back(out);
            }
        std::vector<std::vector<WindowCandidate>> paths;
        buildSegments(layers, paths);
        for (const auto &path : paths)
            appendSegment(path, result);
        render(result);
    }

    /** @brief Links the layers into reachable segments and picks each segment's path. */
    void buildSegments(const std::vector<Layer> &layers,
                       std::vector<std::vector<WindowCandidate>> &paths) const
    {
        const Options &o = options_;
        paths.clear();
        if (layers.empty()) return;
        std::vector<std::vector<PathState>> states(layers.size());
        std::vector<double> delayPrefix;
        std::vector<int> generationPrefix;

        auto rankLayer = [&](std::size_t layerIndex) {
            // At most maxWindowCandidates entries; a total order by score, then the
            // absolute-delay sequence, then the candidate-generation sequence.
            std::vector<int> reachable;
            for (std::size_t i = 0; i < states[layerIndex].size(); ++i)
                if (states[layerIndex][i].reachable) reachable.push_back(static_cast<int>(i));
            std::vector<std::vector<double>> delays;
            std::vector<std::vector<int>> generations;
            for (std::size_t i = 0; i < reachable.size(); ++i)
            {
                delayPrefix.clear();
                generationPrefix.clear();
                int index = reachable[i];
                std::size_t l = layerIndex;
                while (true)
                {
                    delayPrefix.push_back(
                        std::abs(layers[l].candidates[static_cast<std::size_t>(index)].delay));
                    generationPrefix.push_back(
                        layers[l].candidates[static_cast<std::size_t>(index)].generation);
                    if (l == 0) break;
                    index = states[l][static_cast<std::size_t>(index)].previous;
                    if (index < 0) break;
                    --l;
                }
                std::reverse(delayPrefix.begin(), delayPrefix.end());
                std::reverse(generationPrefix.begin(), generationPrefix.end());
                delays.push_back(delayPrefix);
                generations.push_back(generationPrefix);
            }
            std::vector<size_t> order(reachable.size());
            for (size_t i = 0; i < order.size(); ++i) order[i] = i;
            std::sort(order.begin(), order.end(), [&](size_t x, size_t y) {
                const PathState &sx = states[layerIndex][static_cast<size_t>(reachable[x])];
                const PathState &sy = states[layerIndex][static_cast<size_t>(reachable[y])];
                if (sx.score != sy.score) return sx.score > sy.score;
                if (delays[x] != delays[y])
                    return std::lexicographical_compare(delays[x].begin(), delays[x].end(),
                                                        delays[y].begin(), delays[y].end());
                if (generations[x] != generations[y])
                    return std::lexicographical_compare(generations[x].begin(), generations[x].end(),
                                                        generations[y].begin(), generations[y].end());
                return reachable[x] < reachable[y];
            });
            for (size_t r = 0; r < order.size(); ++r)
                states[layerIndex][static_cast<size_t>(reachable[order[r]])].rank = static_cast<int>(r);
        };
        auto startSegment = [&](std::size_t layerIndex) {
            states[layerIndex].assign(layers[layerIndex].candidates.size(), PathState{});
            for (std::size_t i = 0; i < states[layerIndex].size(); ++i)
            {
                states[layerIndex][i].reachable = true;
                states[layerIndex][i].score = layers[layerIndex].candidates[i].confidence;
                states[layerIndex][i].previous = -1;
            }
            rankLayer(layerIndex);
        };
        auto closeSegment = [&](std::size_t first, std::size_t last) {
            // The complete path is the best-ranked reachable state of `last`;
            // its rank already accounts for score and both tie-breaks.
            int bestIndex = -1;
            for (std::size_t i = 0; i < states[last].size(); ++i)
            {
                if (!states[last][i].reachable) continue;
                if (bestIndex < 0 ||
                    states[last][i].rank < states[last][static_cast<std::size_t>(bestIndex)].rank)
                    bestIndex = static_cast<int>(i);
            }
            // The best-ranked state is the highest-confidence path, ties on the
            // absolute-delay sequence, then on candidate generation order.
            if (bestIndex < 0) return;
            std::vector<WindowCandidate> path;
            std::size_t layer = last;
            int index = bestIndex;
            while (true)
            {
                path.push_back(layers[layer].candidates[static_cast<std::size_t>(index)]);
                if (layer == first) break;
                index = states[layer][static_cast<std::size_t>(index)].previous;
                if (index < 0) break;
                --layer;
            }
            std::reverse(path.begin(), path.end());
            paths.push_back(std::move(path));
        };

        std::size_t segmentStart = 0;
        std::size_t current = 0;
        startSegment(0);
        while (current + 1 < layers.size())
        {
            const std::size_t next = current + 1;
            const std::int64_t gap = layers[next].window - layers[current].window;
            if (gap > 2)
            {
                closeSegment(segmentStart, current);
                segmentStart = next;
                current = next;
                startSegment(current);
                continue;
            }
            const double limit = (gap == 2 ? 2.0 : 1.0) * o.maxDriftSamples;
            std::vector<PathState> successor(layers[next].candidates.size(), PathState{});
            bool any = false;
            for (std::size_t b = 0; b < successor.size(); ++b)
            {
                const WindowCandidate &cb = layers[next].candidates[b];
                int best = -1;
                for (std::size_t a = 0; a < states[current].size(); ++a)
                {
                    const PathState &sa = states[current][a];
                    if (!sa.reachable) continue;
                    const WindowCandidate &ca = layers[current].candidates[a];
                    if (std::abs(cb.delay - ca.delay) > limit) continue;
                    if (!(cb.deliveryFrame > ca.deliveryFrame)) continue;
                    if (best < 0 ||
                        sa.rank < states[current][static_cast<std::size_t>(best)].rank)
                        best = static_cast<int>(a);
                }
                if (best >= 0)
                {
                    successor[b].reachable = true;
                    successor[b].score =
                        states[current][static_cast<std::size_t>(best)].score + cb.confidence;
                    successor[b].previous = best;
                    any = true;
                }
            }
            if (any)
            {
                states[next] = std::move(successor);
                rankLayer(next);
                current = next;
            }
            else
            {
                closeSegment(segmentStart, current);
                segmentStart = next;
                current = next;
                startSegment(current);
            }
        }
        closeSegment(segmentStart, current);
    }

    /** @brief Records one segment's real and extrapolated anchors. */
    static void appendSegment(const std::vector<WindowCandidate> &path, Result &result)
    {
        if (path.empty()) return;
        Segment segment;
        segment.firstAnchor = result.anchors.size();
        segment.firstWindow = path.front().window;
        segment.lastWindow = path.back().window;
        for (std::size_t i = 0; i < path.size(); ++i)
        {
            if (i != 0)
            {
                const WindowCandidate &a = path[i - 1];
                const WindowCandidate &b = path[i];
                if (b.window - a.window == 2)
                {
                    Anchor inferred;
                    inferred.referenceFrame =
                        (a.referenceFrame + b.referenceFrame) / 2;
                    inferred.delaySamples = (a.delay + b.delay) * 0.5;
                    inferred.deliveryFrame = (a.deliveryFrame + b.deliveryFrame) * 0.5;
                    inferred.confidence = 0.0;
                    inferred.extrapolated = true;
                    inferred.inverted = false;
                    result.anchors.push_back(inferred);
                    ++segment.anchorCount;
                    ++result.extrapolatedAnchors;
                }
            }
            Anchor anchor;
            anchor.referenceFrame = path[i].referenceFrame;
            anchor.delaySamples = path[i].delay;
            anchor.deliveryFrame = path[i].deliveryFrame;
            anchor.confidence = path[i].confidence;
            anchor.extrapolated = false;
            anchor.inverted = path[i].inverted;
            result.anchors.push_back(anchor);
            ++segment.anchorCount;
            ++segment.realAnchorCount;
            ++result.realAnchors;
            if (path[i].inverted) ++result.invertedAnchors;
            segment.confidenceSum += path[i].confidence;
        }
        result.segments.push_back(segment);
    }

    /** @brief Piecewise linear map, Catmull-Rom reads, invalid elsewhere. */
    void render(Result &result) const
    {
        const int64_t deliveryFrames = static_cast<int64_t>(deliveryPcm_.empty()
                                                                ? 0
                                                                : deliveryPcm_[0].size());
        for (const Segment &segment : result.segments)
        {
            const Anchor *anchors = result.anchors.data() + segment.firstAnchor;
            const size_t count = segment.anchorCount;
            if (count == 1)
            {
                // An isolated anchor is usable only at its exact reference
                // position, where the delivery coordinate it measured holds.
                paintFrame(result, anchors[0].referenceFrame, anchors[0].deliveryFrame,
                           deliveryFrames);
                continue;
            }
            for (size_t k = 0; k + 1 < count; ++k)
            {
                const Anchor &a = anchors[k];
                const Anchor &b = anchors[k + 1];
                const std::int64_t span = b.referenceFrame - a.referenceFrame;
                if (span <= 0) continue;
                // The delivery coordinate is a signed time map (the reference
                // at r lives at delivery r + delay), so the map interpolates
                // between the anchors' delivery coordinates. Verify the
                // direction with deliveryFrame - referenceFrame = delay and a
                // positive delay meaning the delivery is late.
                const double slope =
                    (b.deliveryFrame - a.deliveryFrame) / static_cast<double>(span);
                for (std::int64_t r = a.referenceFrame; r <= b.referenceFrame; ++r)
                {
                    const double position =
                        a.deliveryFrame + static_cast<double>(r - a.referenceFrame) * slope;
                    paintFrame(result, r, position, deliveryFrames);
                }
            }
        }
        result.validFramesCount = 0;
        for (const auto flag : result.validFrames)
            result.validFramesCount += flag ? 1 : 0;
    }

    /** @brief Catmull-Rom at one reference frame; zero outside delivery bounds. */
    void paintFrame(Result &result, std::int64_t referenceFrame, double position,
                    std::int64_t deliveryFrames) const
    {
        if (referenceFrame < 0 || referenceFrame >= result.referenceFrames) return;
        if (!std::isfinite(position) || position < 0.0 ||
            position > static_cast<double>(deliveryFrames - 1))
            return;
        const std::int64_t i = static_cast<std::int64_t>(std::floor(position));
        const double fraction = position - static_cast<double>(i);
        if (i - 1 < 0 || i + 2 >= deliveryFrames) return;
        for (int c = 0; c < deliveryChannelCount_; ++c)
        {
            const auto &channel = deliveryPcm_[static_cast<std::size_t>(c)];
            const T y0 = channel[static_cast<std::size_t>(i - 1)];
            const T y1 = channel[static_cast<std::size_t>(i)];
            const T y2 = channel[static_cast<std::size_t>(i + 1)];
            const T y3 = channel[static_cast<std::size_t>(i + 2)];
            result.corrected.getChannel(c)[static_cast<std::size_t>(referenceFrame)] =
                interpolateHermite(y0, y1, y2, y3, static_cast<T>(fraction));
        }
        result.validFrames[static_cast<std::size_t>(referenceFrame)] = 1;
    }

    double sampleRate_ = 48000.0;
    Options options_;
    bool failed_ = true;
    std::vector<double> referenceMono_, deliveryMono_;
    std::vector<std::vector<T>> deliveryPcm_;
    int referenceChannelCount_ = 0;
    int deliveryChannelCount_ = 0;
};

} // namespace dspark
