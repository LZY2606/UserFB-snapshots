//=======================================================================
/** @file OnsetDetectionFunction.cpp
 *  @brief Implementations of onset detection functions
 *  @author Adam Stark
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

#include "OnsetDetectionFunction.h"

//===========================================================
template <class T>
OnsetDetectionFunction<T>::OnsetDetectionFunction (int frameSize)
{
    // initialise buffers with the frame size
    setFrameSize (frameSize);
}

//===========================================================
template <class T>
void OnsetDetectionFunction<T>::setFrameSize (int frameSize)
{
    // resize the prev magnitude spectrum vector
    prevMagnitudeSpectrum_spectralDifference.resize (frameSize);
    prevMagnitudeSpectrum_spectralDifferenceHWR.resize (frameSize);
    prevMagnitudeSpectrum_complexSpectralDifference.resize (frameSize);

    // cos/sin of the previous two phases (the phase values themselves are not
    // needed for the complex spectral difference - see below)
    prevCosPhase_complexSpectralDifference.assign (frameSize, (T)1.0);
    prevSinPhase_complexSpectralDifference.assign (frameSize, (T)0.0);
    prevCosPhase2_complexSpectralDifference.assign (frameSize, (T)1.0);
    prevSinPhase2_complexSpectralDifference.assign (frameSize, (T)0.0);

    // fill it with zeros
    for (size_t i = 0; i < prevMagnitudeSpectrum_spectralDifference.size(); i++)
    {
        prevMagnitudeSpectrum_spectralDifference[i] = 0.0;
        prevMagnitudeSpectrum_spectralDifferenceHWR[i] = 0.0;
        prevMagnitudeSpectrum_complexSpectralDifference[i] = 0.0;
    }

    prevEnergySum = 0;
}

//-----------------------------------------------------------
//-----------------------------------------------------------

//===========================================================
template <class T>
T OnsetDetectionFunction<T>::energyDifference (const std::vector<T>& buffer)
{
    T sum;
    T difference;

    sum = 0; // initialise sum

    // sum the squares of the samples
    for (size_t i = 0; i < buffer.size(); i++)
        sum = sum + (buffer[i] * buffer[i]);

    difference = sum - prevEnergySum; // sample is first order difference in energy

    prevEnergySum = sum; // store energy value for next calculation

    if (difference > 0)
        return difference;
    else
        return 0.0;
}

//===========================================================
template <class T>
T OnsetDetectionFunction<T>::spectralDifference (const std::vector<T>& magnitudeSpectrum)
{
    T sum = 0; // initialise sum to zero

    for (size_t i = 0; i < magnitudeSpectrum.size(); i++)
    {
        // calculate difference
        T diff = magnitudeSpectrum[i] - prevMagnitudeSpectrum_spectralDifference[i];

        // ensure all difference values are positive
        if (diff < 0)
        {
            diff = diff * -1;
        }

        // add difference to sum
        sum = sum + diff;

        // store the sample for next time
        prevMagnitudeSpectrum_spectralDifference[i] = magnitudeSpectrum[i];
    }

    return sum;
}

//===========================================================
template <class T>
T OnsetDetectionFunction<T>::spectralDifferenceHWR (const std::vector<T>& magnitudeSpectrum)
{
    T sum = 0; // initialise sum to zero

    for (size_t i = 0; i < magnitudeSpectrum.size(); i++)
    {
        // calculate difference
        T diff = magnitudeSpectrum[i] - prevMagnitudeSpectrum_spectralDifferenceHWR[i];

        // only for positive changes
        if (diff > 0)
        {
            // add difference to sum
            sum = sum + diff;
        }

        // store the sample for next time
        prevMagnitudeSpectrum_spectralDifferenceHWR[i] = magnitudeSpectrum[i];
    }

    return sum;
}

//===========================================================
template <class T>
T OnsetDetectionFunction<T>::complexSpectralDifference (const std::vector<T>& fftReal, const std::vector<T>& fftImag)
{
    double sum = 0; // initialise sum to zero (accumulated in double precision)

    // The phase deviation used below is
    //
    //     pdev = princarg (phase - 2 * prevPhase + prevPhase2)
    //
    // and only sin (pdev) is needed. Rather than evaluating atan2() and sin() for
    // every bin (which dominated the cost of this function), we track the cosine
    // and sine of the previous one and two phases. The sine and cosine of the
    // deviation are then obtained with angle-addition identities (both phases are
    // normalised, so no wrapping is required) and sin (pdev) follows as
    //
    //     sin (pdev) = sin (phase) * cos (dev) + cos (phase) * sin (dev)
    //
    // which holds even when "dev" falls outside the [-pi, pi] range, since sin is
    // periodic. This is mathematically identical to the original formulation and
    // requires only one square root per bin (the results agree to within
    // floating point round-off).
    //
    // The per-bin arithmetic is deliberately done in T (rather than promoting to
    // double) so that the inner loop stays vectorisable; the original code also
    // worked in T per bin. The "if" below is written as a branchless select for
    // the same reason - a data-dependent branch would stop the loop from being
    // vectorised and dominate the cost of the function.
    for (size_t i = 0; i < fftReal.size(); i++)
    {
        T realPart = fftReal[i];
        T imagPart = fftImag[i];

        // magnitude value (magnitude spectrum is computed the same way elsewhere)
        T magVal = sqrt ((realPart * realPart) + (imagPart * imagPart));

        // cosine and sine of the current phase. For a zero magnitude, phase 0 is
        // used (cos = 1, sin = 0), which is what atan2 (0, 0) = 0 gives in the
        // original code, so this reproduces the original result (up to the last
        // few bits of round-off, which the identities used below introduce anyway).
        T cosPhase = (magVal > 0) ? realPart / magVal : (T)1;
        T sinPhase = (magVal > 0) ? imagPart / magVal : (T)0;

        // sin and cos of (-2 * prevPhase + prevPhase2)
        T cosNeg2Prev = 2 * prevCosPhase_complexSpectralDifference[i] * prevCosPhase_complexSpectralDifference[i] - (T)1;
        T sinNeg2Prev = -2 * prevSinPhase_complexSpectralDifference[i] * prevCosPhase_complexSpectralDifference[i];

        T sinDeviation = prevSinPhase2_complexSpectralDifference[i] * cosNeg2Prev
                       + prevCosPhase2_complexSpectralDifference[i] * sinNeg2Prev;
        T cosDeviation = prevCosPhase2_complexSpectralDifference[i] * cosNeg2Prev
                       - prevSinPhase2_complexSpectralDifference[i] * sinNeg2Prev;

        // sin (phase + deviation)
        T sinPDDeviation = sinPhase * cosDeviation + cosPhase * sinDeviation;

        // calculate magnitude difference (real part of Euclidean distance between complex frames)
        T magDiff = magVal - prevMagnitudeSpectrum_complexSpectralDifference[i];

        // calculate phase difference (imaginary part of Euclidean distance between complex frames)
        T phaseDiff = -magVal * sinPDDeviation;

        // square real and imaginary parts, sum and take square root
        T value = sqrt ((magDiff * magDiff) + (phaseDiff * phaseDiff));

        // add to sum
        sum = sum + value;

        // store values for next calculation
        prevSinPhase2_complexSpectralDifference[i] = prevSinPhase_complexSpectralDifference[i];
        prevCosPhase2_complexSpectralDifference[i] = prevCosPhase_complexSpectralDifference[i];
        prevSinPhase_complexSpectralDifference[i] = sinPhase;
        prevCosPhase_complexSpectralDifference[i] = cosPhase;
        prevMagnitudeSpectrum_complexSpectralDifference[i] = magVal;
    }

    return (T)sum;
}

//===========================================================
template <class T>
T OnsetDetectionFunction<T>::highFrequencyContent (const std::vector<T>& magnitudeSpectrum)
{
    T sum = 0;

    for (size_t i = 0; i < magnitudeSpectrum.size(); i++)
        sum += (magnitudeSpectrum[i] * ((T)(i + 1)));

    return sum;
}

//===========================================================
template <class T>
T OnsetDetectionFunction<T>::princarg (T phaseVal)
{
    // if phase value is less than or equal to -pi then add 2*pi
    while (phaseVal <= (-M_PI))
        phaseVal = phaseVal + (2 * M_PI);

    // if phase value is larger than pi, then subtract 2*pi
    while (phaseVal > M_PI)
        phaseVal = phaseVal - (2 * M_PI);

    return phaseVal;
}

//===========================================================
template class OnsetDetectionFunction<float>;
template class OnsetDetectionFunction<double>;
