//=======================================================================
/** @file TransientTimeline.cpp
 *  @brief Implementation of the streaming transient timeline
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

#include "TransientTimeline.h"

#include <cstddef>

//=======================================================================
template <class T>
TransientTimeline<T>::TransientTimeline()
 :  winSize (0),
    hop (0),
    thresh (0),
    pendingOrigin (0),
    nextWindowStart (0),
    segmentActive (false),
    framesInSegment (0),
    segmentScoreStart (0),
    onsetDetectionFunction (1)
#ifdef USE_KISS_FFT
    , kissCfg (nullptr),
    fftIn (nullptr),
    fftOut (nullptr)
#endif
{
}

//=======================================================================
template <class T>
TransientTimeline<T>::~TransientTimeline()
{
#ifdef USE_KISS_FFT
    if (kissCfg != nullptr)
    {
        free (kissCfg);
        delete[] fftIn;
        delete[] fftOut;
    }
#endif
}

//=======================================================================
template <class T>
void TransientTimeline<T>::configure (int windowSize, int hopSize, T threshold)
{
    // a reconfiguration starts analysis from scratch
    winSize = windowSize;
    hop = hopSize;
    thresh = threshold;

    windowFunction = WindowFunctions<T>::createWindow (winSize, HanningWindow);
    fftReal.resize (winSize);
    fftImag.resize (winSize);

    onsetDetectionFunction.setFrameSize (winSize);

#ifdef USE_KISS_FFT
    if (kissCfg != nullptr)
    {
        free (kissCfg);
        delete[] fftIn;
        delete[] fftOut;
    }

    fftIn = new kiss_fft_cpx[winSize];
    fftOut = new kiss_fft_cpx[winSize];
    kissCfg = kiss_fft_alloc (winSize, 0, 0, 0);
#endif

    pending.clear();
    pendingOrigin = 0;
    nextWindowStart = 0;
    segmentActive = false;
    framesInSegment = 0;
    segmentScoreStart = 0;

    positions.clear();
    scoreValues.clear();
    markers.clear();
}

//=======================================================================
template <class T>
void TransientTimeline<T>::resetSegment (long long origin)
{
    // discard the window the previous segment had not finished filling
    pending.clear();
    pendingOrigin = origin;
    nextWindowStart = origin;
    framesInSegment = 0;

    // the next published score will be the first one of the new segment
    segmentScoreStart = scoreValues.size();

    // clear phase and magnitude history so phase second differences are
    // never computed across the recording gap
    onsetDetectionFunction.setFrameSize (winSize);
}

//=======================================================================
template <class T>
void TransientTimeline<T>::analyzeWindow (long long windowStart)
{
    ++framesInSegment;

    ptrdiff_t offset = static_cast<ptrdiff_t> (windowStart - pendingOrigin);

#ifdef USE_KISS_FFT
    for (int i = 0; i < winSize; i++)
    {
        fftIn[i].r = static_cast<double> (pending[offset + i] * windowFunction[i]);
        fftIn[i].i = 0.0;
    }

    kiss_fft (kissCfg, fftIn, fftOut);

    for (int i = 0; i < winSize; i++)
    {
        fftReal[i] = static_cast<T> (fftOut[i].r);
        fftImag[i] = static_cast<T> (fftOut[i].i);
    }
#endif

    // the first two real windows only prime the phase history; a complex
    // spectral difference needs the phase second difference, so the first
    // published score belongs to the third window of the segment
    if (framesInSegment >= 3)
    {
        T value = onsetDetectionFunction.complexSpectralDifference (fftReal, fftImag);
        publishScore (windowStart, value);
    }
}

//=======================================================================
template <class T>
void TransientTimeline<T>::publishScore (long long windowStart, T value)
{
    positions.push_back (windowStart + (winSize / 2));
    scoreValues.push_back (value);

    size_t index = scoreValues.size() - 1;

    // the previous score now has its right neighbour, so it can finally be
    // tested; a score at the segment start has no left neighbour and the
    // last score received so far has no right neighbour, hence both wait
    if (index >= 1 && (index - 1) > segmentScoreStart)
    {
        size_t candidate = index - 1;

        if (scoreValues[candidate] > thresh &&
            scoreValues[candidate] > scoreValues[candidate - 1] &&
            scoreValues[candidate] >= scoreValues[candidate + 1])
        {
            markers.push_back (positions[candidate]);
        }
    }
}

//=======================================================================
template <class T>
void TransientTimeline<T>::processBlock (const T* samples, int numSamples, long long startSample)
{
    if (winSize <= 0 || numSamples <= 0)
    {
        return;
    }

    long long expectedNext = pendingOrigin + static_cast<long long> (pending.size());

    if (!segmentActive || startSample != expectedNext)
    {
        resetSegment (startSample);
        segmentActive = true;
    }

    pending.insert (pending.end(), samples, samples + numSamples);

    // reassemble fixed, hop-spaced windows regardless of block boundaries
    while (static_cast<long long> (pending.size()) >=
           (nextWindowStart - pendingOrigin) + winSize)
    {
        long long windowStart = nextWindowStart;
        analyzeWindow (windowStart);
        nextWindowStart += hop;
    }

    // drop samples that can never belong to a future window; when the hop
    // exceeds the window length the next window may start beyond the data
    // currently held, in which case everything held is discarded but the
    // origin must not jump past it (it anchors the continuity check)
    long long consumed = nextWindowStart - pendingOrigin;
    long long held = static_cast<long long> (pending.size());

    if (consumed > held)
    {
        consumed = held;
    }

    if (consumed > 0)
    {
        pending.erase (pending.begin(), pending.begin() + static_cast<ptrdiff_t> (consumed));
        pendingOrigin += consumed;
    }
}

//=======================================================================
template <class T>
const std::vector<long long>& TransientTimeline<T>::scorePositions() const
{
    return positions;
}

//=======================================================================
template <class T>
const std::vector<T>& TransientTimeline<T>::scores() const
{
    return scoreValues;
}

//=======================================================================
template <class T>
const std::vector<long long>& TransientTimeline<T>::markerPositions() const
{
    return markers;
}

//=======================================================================
template <class T>
int TransientTimeline<T>::windowSize() const
{
    return winSize;
}

//=======================================================================
template <class T>
int TransientTimeline<T>::hopSize() const
{
    return hop;
}

//=======================================================================
template <class T>
T TransientTimeline<T>::threshold() const
{
    return thresh;
}

//===========================================================
template class TransientTimeline<float>;
template class TransientTimeline<double>;
