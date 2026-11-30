#pragma once

#include <complex>
#include <cstddef>
#include <memory>
#include <span>
#include <vector>

#include <StftPitchShift/FFT.h>
#include <StftPitchShift/STFT.h>
#include <StftPitchShift/Vocoder.h>

namespace stftpitchshift
{
  /**
   * Anchor point of the time warping curve, mapping a source frame
   * position to an output frame position. The curve starts at (0, 0)
   * and ends at the exact total input/output frame counts.
   */
  struct TimeAnchor
  {
    size_t source;
    size_t output;
  };

  /**
   * STFT based time warping (pitch preserving time stretching) of a
   * mono double precision signal along a piecewise linear anchor curve.
   *
   * Window centers advance along the source axis in analysisHop steps
   * and are mapped to the output axis by the anchor curve (linear
   * interpolation between adjacent anchors, llround rounding, end
   * segment extrapolation for the head/tail preroll). The phase
   * unwrapping reuses the production Vocoder with the true source
   * center distance, the synthesis phase of the first frame is
   * anchored to its analysis phase and all further frames advance by
   * the actual output center distances. The variable distance
   * overlap-add is normalized by the sum of the true window products.
   *
   * The processing is fully streaming: working memory only grows with
   * the window length and the number of anchors, never with the signal
   * length. Identical input and curve always produce bit identical
   * output, regardless of the input/output chunk scheduling.
   */
  class TimeWarp
  {

  public:

    struct Result
    {
      size_t consumed;
      size_t produced;
      bool done;
    };

    /**
     * @param fftSize The STFT frame size in samples (512 or 1024).
     * @param analysisHop The source axis window center distance
     *                    (fftSize/8 or fftSize/4).
     * @param sampleRate The sample rate of the signal in hertz
     *                   (44100 or 48000).
     * @param anchors The time warping curve: at least two points from
     *                (0, 0) to the exact total input/output frames,
     *                strictly increasing on both axes, segment slopes
     *                (output/source) within [0.5, 2]. Corner source
     *                coordinates must be multiples of analysisHop,
     *                except the final point.
     */
    TimeWarp(
      const size_t fftSize,
      const size_t analysisHop,
      const double sampleRate,
      const std::vector<TimeAnchor>& anchors);

    /**
     * Consumes some or all of the given input and produces as many
     * output frames as currently possible. Only the already received
     * data is processed; the unconsumed input suffix remains with the
     * caller. Passing an empty output performs no progress at all,
     * passing an empty input only drains already queued results.
     *
     * @param input The next input chunk. The total input must exactly
     *              match the final anchor source; overlong, non-finite
     *              or (after completion) any further non-empty input
     *              is rejected before any state is modified.
     * @param output The buffer receiving the next output frames.
     * @param end Latched once this input chunk has been received
     *            completely, marking the input stream as complete.
     */
    Result process(
      const std::span<const double> input,
      const std::span<double> output,
      const bool end);

    /**
     * The actual number of received (consumed) input frames.
     */
    size_t inputFrames() const;

    /**
     * The actual number of delivered (produced) output frames.
     */
    size_t outputFrames() const;

    /**
     * Clears the complete processing history but keeps the curve.
     */
    void reset();

  private:

    const size_t fftSize;
    const size_t hop;
    const double sampleRate;
    const std::vector<TimeAnchor> anchors;
    const size_t totalIn;
    const size_t totalOut;
    const size_t halfSize;

    std::shared_ptr<FFT> fft;

    // shared production analysis/synthesis and phase vocoder blocks
    STFT<double> stft;
    Vocoder<double> vocoder;

    std::vector<double> window;

    std::vector<double> ring; // last fftSize received input samples
    std::vector<double> acc;  // pending overlap-add output
    std::vector<double> norm; // pending window product sums

    std::vector<double> frameIn;
    std::vector<double> frameOut;
    std::vector<std::complex<double>> dft;

    size_t received = 0;
    size_t delivered = 0;
    size_t nextFrame = 0;
    long prevOut = 0;
    bool endLatched = false;
    bool framesComplete = false;

    double mapOutput(const double source) const;
    long outputCenter(const size_t frame) const;
    bool tryProcessFrame();

  };
}
