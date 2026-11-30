//=======================================================================
/** @file TransientTimeline.h
 *  @brief Streaming transient timeline built from PCM blocks carrying
 *         absolute source sample positions
 *  @copyright Copyright (C) 2013  Adam Stark
 *
 * This file is part of the 'Gist' audio analysis library
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */
//=======================================================================

#ifndef __GIST__TRANSIENTTIMELINE__
#define __GIST__TRANSIENTTIMELINE__

#include "OnsetDetectionFunction.h"
#include "WindowFunctions.h"

#include <vector>

#ifdef USE_KISS_FFT
#include "kiss_fft.h"
#endif

//=======================================================================
/** Streaming onset/transient analysis over PCM blocks tagged with their
 *  absolute position in the source recording.
 *
 *  Blocks are reassembled into fixed-length analysis windows advanced by
 *  a fixed hop, so the set of windows covered is independent of how the
 *  PCM is split into blocks. Each window is scored with the same complex
 *  spectral difference analysis as Gist::complexSpectralDifference().
 *
 *  A block whose start sample does not continue the previous block opens
 *  a new segment: the partially accumulated window and the onset
 *  detection function's phase history are discarded, so phase second
 *  differences are never computed across a recording gap. A new segment
 *  first accumulates the real windows needed to prime the phase second
 *  difference; scores are only published from the third window onwards.
 *
 *  Published scores and markers are never modified by the read-only
 *  getters: analysis only advances when new PCM arrives.
 */
template <class T>
class TransientTimeline
{
public:
    /** Constructor */
    TransientTimeline();

    /** Destructor */
    ~TransientTimeline();

    //=======================================================================
    /** Configure the analysis window and marker threshold.
     * @param windowSize the fixed analysis window length in samples
     * @param hopSize the hop between successive windows in samples
     * @param threshold a score must be strictly above this to become a marker
     */
    void configure (int windowSize, int hopSize, T threshold);

    //=======================================================================
    /** Process a block of PCM samples.
     * @param samples pointer to the block samples
     * @param numSamples number of samples in the block
     * @param startSample absolute source sample index of the first sample
     */
    void processBlock (const T* samples, int numSamples, long long startSample);

    //=======================================================================
    /** @returns the source sample index at the centre of every published
     *  score window, in analysis order */
    const std::vector<long long>& scorePositions() const;

    /** @returns the published complex spectral difference scores */
    const std::vector<T>& scores() const;

    /** @returns the source sample indices of the detected transient markers */
    const std::vector<long long>& markerPositions() const;

    /** @returns the configured analysis window length */
    int windowSize() const;

    /** @returns the configured hop size */
    int hopSize() const;

    /** @returns the configured marker threshold */
    T threshold() const;

private:
    //=======================================================================

    /** Discard the current segment's partial window, phase history and
     *  unconfirmed candidate and start a fresh segment at @p origin */
    void resetSegment (long long origin);

    /** Run the FFT and complex spectral difference for one full window */
    void analyzeWindow (long long windowStart);

    /** Publish a score and, once its right neighbour is known, decide
     *  whether the previous score becomes a marker */
    void publishScore (long long windowStart, T value);

    int winSize;     /**< fixed analysis window length */
    int hop;         /**< fixed hop between windows */
    T thresh;        /**< strict marker threshold */

    std::vector<T> pending;    /**< samples received for the active segment */
    long long pendingOrigin;   /**< source sample index of pending[0] */
    long long nextWindowStart; /**< source sample index of the next window */
    bool segmentActive;        /**< whether any block has been seen */

    int framesInSegment;       /**< full windows analysed in this segment */
    size_t segmentScoreStart;  /**< score index where this segment begins */

    /** complex spectral difference state, reset at every segment boundary */
    OnsetDetectionFunction<T> onsetDetectionFunction;

    std::vector<T> windowFunction; /**< window applied before the FFT */
    std::vector<T> fftReal;        /**< real part of the current FFT */
    std::vector<T> fftImag;        /**< imaginary part of the current FFT */

#ifdef USE_KISS_FFT
    kiss_fft_cfg kissCfg;     /**< Kiss FFT configuration */
    kiss_fft_cpx* fftIn;      /**< FFT input samples, in complex form */
    kiss_fft_cpx* fftOut;     /**< FFT output samples, in complex form */
#endif

    std::vector<long long> positions;  /**< centre sample of each score window */
    std::vector<T> scoreValues;        /**< published scores */
    std::vector<long long> markers;    /**< confirmed transient markers */
};

#endif
