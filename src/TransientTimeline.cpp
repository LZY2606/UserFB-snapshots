//=======================================================================
/** @file TransientTimeline.cpp
 *  @brief Streaming PCM entry point: fixed-window, fixed-hop complex
 *         spectral difference analysis with segment-aware transient markers
 *  @copyright Copyright (C) 2013 Adam Stark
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

#include "Gist.h"
#include "kiss_fft.h"

#include <vector>
#include <deque>
#include <cmath>
#include <cassert>
#include <algorithm>

//=======================================================================
// all streaming state lives here so that the frame-based Gist API keeps
// its own FFT buffers and onset-detection history completely untouched
template <class T>
struct Gist<T>::TransientTimelineState
{
    // -------- configuration --------
    int windowSize = 0;                 /**< analysis window length in samples */
    int hop = 0;                        /**< samples between successive windows */
    T threshold = T (0);                /**< strict score threshold for markers */
    WindowType windowType = HanningWindow;
    bool configured = false;            /**< set once configureTransientTimeline() ran */

    // -------- independent FFT machinery (Kiss FFT, bundled) --------
    kiss_fft_cfg fftConfig = nullptr;
    int fftSize = 0;
    std::vector<T> windowFunction;
    std::vector<kiss_fft_cpx> fftIn;
    std::vector<kiss_fft_cpx> fftOut;
    std::vector<T> fftReal;
    std::vector<T> fftImag;

    // -------- complex spectral difference phase history (per segment) --------
    std::vector<T> prevPhase;
    std::vector<T> prevPhase2;
    std::vector<T> prevMagnitude;

    // -------- unconsumed samples of the current segment --------
    std::deque<T> pending;
    long long pendingStartSample = 0;   /**< absolute source sample of pending.front() */
    bool hasPending = false;

    // -------- segment bookkeeping --------
    int segmentCount = 0;               /**< number of contiguous segments seen */
    long long windowsInSegment = 0;     /**< completed windows in the current segment */
    std::size_t segmentFirstPoint = 0;  /**< timeline index of this segment's first point */
    std::size_t candidateIndex = 0;     /**< timeline index awaiting its right neighbour */
    bool hasCandidate = false;

    // -------- published, repeatably readable results --------
    std::vector<TransientPoint> timeline;
    std::vector<TransientPoint> markers;

    //-----------------------------------------------------------
    /** (re)build the FFT and windowing buffers when the Gist frame size
     *  or window type changes; discards every streaming result */
    void prepare (int frameSize, WindowType type)
    {
        if (fftConfig != nullptr && fftSize == frameSize && windowType == type)
            return;

        if (fftConfig != nullptr)
        {
            free (fftConfig);
            fftConfig = nullptr;
        }

        windowSize = frameSize;
        windowType = type;
        fftSize = frameSize;
        fftConfig = kiss_fft_alloc (fftSize, 0, nullptr, nullptr);

        windowFunction = WindowFunctions<T>::createWindow (windowSize, windowType);
        fftIn.resize (windowSize);
        fftOut.resize (windowSize);
        fftReal.resize (windowSize);
        fftImag.resize (windowSize);

        resetStreaming();
    }

    //-----------------------------------------------------------
    /** clear pending samples, phase history, candidates and results */
    void resetStreaming()
    {
        pending.clear();
        hasPending = false;
        pendingStartSample = 0;

        prevPhase.assign (windowSize, T (0));
        prevPhase2.assign (windowSize, T (0));
        prevMagnitude.assign (windowSize, T (0));

        segmentCount = 0;
        windowsInSegment = 0;
        segmentFirstPoint = 0;
        hasCandidate = false;
        candidateIndex = 0;

        timeline.clear();
        markers.clear();
    }

    //-----------------------------------------------------------
    /** a gap was detected: drop the unfinished window, the phase history
     *  and any unconfirmed candidate, then begin a fresh segment */
    void beginSegment()
    {
        pending.clear();
        hasPending = false;

        std::fill (prevPhase.begin(), prevPhase.end(), T (0));
        std::fill (prevPhase2.begin(), prevPhase2.end(), T (0));
        std::fill (prevMagnitude.begin(), prevMagnitude.end(), T (0));

        windowsInSegment = 0;
        hasCandidate = false;
        segmentFirstPoint = timeline.size();
        ++segmentCount;
    }

    //-----------------------------------------------------------
    /** map a phase value into the [-pi, pi] range, exactly as the
     *  frame-based OnsetDetectionFunction does */
    T princarg (T phaseVal) const
    {
        const T pi = T (M_PI);
        while (phaseVal <= -pi)
            phaseVal += T (2) * pi;
        while (phaseVal > pi)
            phaseVal -= T (2) * pi;
        return phaseVal;
    }
};

//=======================================================================
template <class T>
typename Gist<T>::TransientTimelineState& Gist<T>::ensureTransientState()
{
    if (transientState == nullptr)
    {
        // the state type is complete in this translation unit; the
        // type-erased deleter keeps Gist.cpp independent of it
        TransientTimelineState* raw = new TransientTimelineState();
        raw->windowSize = frameSize;
        raw->windowType = windowType;
        transientState = std::shared_ptr<TransientTimelineState> (
            raw, [] (TransientTimelineState* p)
        {
            if (p->fftConfig != nullptr)
                free (p->fftConfig);
            delete p;
        });
    }
    return *transientState;
}

//=======================================================================
template <class T>
void Gist<T>::configureTransientTimeline (int hopSize_, T transientThreshold_)
{
    assert (hopSize_ > 0);

    TransientTimelineState& s = ensureTransientState();

    s.hop = hopSize_;
    s.threshold = transientThreshold_;
    s.configured = true;

    // configuration starts a clean analysis run
    s.resetStreaming();
}

//=======================================================================
template <class T>
void Gist<T>::resetTransientTimeline()
{
    ensureTransientState().resetStreaming();
}

//=======================================================================
template <class T>
void Gist<T>::processAudioBlock (long long blockStartSample, const std::vector<T>& samples)
{
    processAudioBlock (blockStartSample, samples.data(), static_cast<int> (samples.size()));
}

//=======================================================================
template <class T>
void Gist<T>::processAudioBlock (long long blockStartSample, const T* samples, int numSamples)
{
    assert (samples != nullptr || numSamples == 0);
    if (numSamples <= 0)
        return;

    TransientTimelineState& s = ensureTransientState();
    assert (s.configured);

    // lazily (re)build the streaming FFT if the Gist frame size changed
    s.prepare (frameSize, windowType);

    if (!s.hasPending)
    {
        // very first block of the run: open the first segment
        s.hasPending = true;
        s.pendingStartSample = blockStartSample;
        s.segmentFirstPoint = s.timeline.size();
        ++s.segmentCount;
    }
    else if (blockStartSample != s.pendingStartSample + static_cast<long long> (s.pending.size()))
    {
        // discontinuity: recording card skipped time. Discard the partial
        // window and all phase state, then start a new segment at this block
        s.beginSegment();
        s.hasPending = true;
        s.pendingStartSample = blockStartSample;
    }

    s.pending.insert (s.pending.end(), samples, samples + numSamples);

    // extract every fully-covered, absolutely-aligned analysis window
    while (static_cast<int> (s.pending.size()) >= s.windowSize)
    {
        const long long windowStart = s.pendingStartSample;

        // ---- copy and window the frame ----
        for (int i = 0; i < s.windowSize; i++)
        {
            s.fftIn[i].r = static_cast<kiss_fft_scalar> (s.pending[i] * s.windowFunction[i]);
            s.fftIn[i].i = static_cast<kiss_fft_scalar> (0);
        }

        kiss_fft (s.fftConfig, s.fftIn.data(), s.fftOut.data());

        for (int i = 0; i < s.windowSize; i++)
        {
            s.fftReal[i] = static_cast<T> (s.fftOut[i].r);
            s.fftImag[i] = static_cast<T> (s.fftOut[i].i);
        }

        // The complex spectral difference needs two real predecessor windows
        // for its phase second difference. The first two windows of a fresh
        // segment therefore only accumulate phase/magnitude history.
        if (s.windowsInSegment >= 2)
        {
            T sum = T (0);

            for (int i = 0; i < s.windowSize; i++)
            {
                const T phaseVal = std::atan2 (s.fftImag[i], s.fftReal[i]);
                const T magVal = std::sqrt ((s.fftReal[i] * s.fftReal[i]) +
                                             (s.fftImag[i] * s.fftImag[i]));

                const T dev = phaseVal -
                              (T (2) * s.prevPhase[i]) +
                              s.prevPhase2[i];
                const T pdev = s.princarg (dev);

                const T magDiff = magVal - s.prevMagnitude[i];
                const T phaseDiff = -magVal * std::sin (pdev);

                sum += std::sqrt ((magDiff * magDiff) + (phaseDiff * phaseDiff));
            }

            TransientPoint point;
            point.sourceSample = windowStart + (s.windowSize / 2);
            point.score = sum;
            point.isTransient = false;
            s.timeline.push_back (point);

            // confirm the previous window now that its right neighbour exists;
            // neighbours are guaranteed to belong to this same segment
            if (s.hasCandidate)
            {
                const std::size_t ci = s.candidateIndex;
                const T candidateScore = s.timeline[ci].score;
                const T leftScore = s.timeline[ci - 1].score;
                const T rightScore = s.timeline.back().score;

                const bool hasLeftNeighbour = ci > s.segmentFirstPoint;
                const bool overThreshold = candidateScore > s.threshold;
                const bool localPeak = hasLeftNeighbour &&
                                       (candidateScore > leftScore) &&
                                       (candidateScore >= rightScore);

                if (overThreshold && localPeak)
                {
                    s.timeline[ci].isTransient = true;
                    s.markers.push_back (s.timeline[ci]);
                }
                s.hasCandidate = false;
            }

            // this window is itself a candidate that needs a right neighbour
            s.hasCandidate = true;
            s.candidateIndex = s.timeline.size() - 1;
        }

        // roll the phase/magnitude history, mirroring OnsetDetectionFunction
        for (int i = 0; i < s.windowSize; i++)
        {
            const T phaseVal = std::atan2 (s.fftImag[i], s.fftReal[i]);
            const T magVal = std::sqrt ((s.fftReal[i] * s.fftReal[i]) +
                                        (s.fftImag[i] * s.fftImag[i]));

            s.prevPhase2[i] = s.prevPhase[i];
            s.prevPhase[i] = phaseVal;
            s.prevMagnitude[i] = magVal;
        }

        ++s.windowsInSegment;

        // advance the sliding grid by one hop; the grid is anchored to
        // absolute source positions, so chunk boundaries cannot shift it
        s.pending.erase (s.pending.begin(), s.pending.begin() + s.hop);
        s.pendingStartSample += s.hop;
    }
}

//=======================================================================
template <class T>
const std::vector<typename Gist<T>::TransientPoint>&
Gist<T>::getTransientTimeline() const
{
    static const std::vector<TransientPoint> empty;
    return transientState == nullptr ? empty : transientState->timeline;
}

//=======================================================================
template <class T>
std::vector<typename Gist<T>::TransientPoint>
Gist<T>::getTransientMarkers() const
{
    // a pure read: analysis is never advanced from an observation call
    if (transientState == nullptr)
        return std::vector<TransientPoint>();
    return transientState->markers;
}

//=======================================================================
template <class T>
int Gist<T>::getTransientSegmentCount() const
{
    return transientState == nullptr ? 0 : transientState->segmentCount;
}

//===========================================================
template class Gist<float>;
template class Gist<double>;
