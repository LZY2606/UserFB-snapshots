//=======================================================================
/** @file CoreFrequencyDomainFeatures.cpp
 *  @brief Implementations of common frequency domain audio features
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

#include "CoreFrequencyDomainFeatures.h"

//===========================================================
template <class T>
CoreFrequencyDomainFeatures<T>::CoreFrequencyDomainFeatures()
{
}

//===========================================================
template <class T>
T CoreFrequencyDomainFeatures<T>::spectralCentroid (const std::vector<T>& magnitudeSpectrum)
{
    // Accumulate in double precision. The result is independent of the overall
    // scale of the spectrum (any common gain cancels in the ratio), but with
    // T == float the individual sums can be very large at high input gains and
    // a float accumulator would lose far too many significant bits.
    double sumAmplitudes = 0.0;

    // to hold sum of weighted amplitudes
    double sumWeightedAmplitudes = 0.0;

    // for each bin in the first half of the magnitude spectrum
    for (size_t i = 0; i < magnitudeSpectrum.size(); i++)
    {
        double amplitude = (double)magnitudeSpectrum[i];

        // sum amplitudes
        sumAmplitudes += amplitude;

        // sum amplitudes weighted by the bin number
        sumWeightedAmplitudes += amplitude * (double)i;
    }

    // if the sum of amplitudes is larger than zero (it should be if the buffer wasn't
    // all zeros)
    if (sumAmplitudes > 0)
    {
        // the spectral centroid is the sum of weighted amplitudes divided by the sum of amplitdues
        return (T)(sumWeightedAmplitudes / sumAmplitudes);
    }
    else // to be safe just return zero
    {
        return (T)0.0;
    }
}

//===========================================================
template <class T>
T CoreFrequencyDomainFeatures<T>::spectralFlatness (const std::vector<T>& magnitudeSpectrum)
{
    // Spectral flatness is the ratio of the geometric mean to the arithmetic
    // mean of the magnitude spectrum. That ratio does not depend on the overall
    // gain of the signal, but the previous implementation added one to every
    // bin before taking the logarithm, which made the result change completely
    // with the input gain.
    //
    // Bins that are exactly zero are left out of both means (they carry no
    // spectral shape information) so that an overall gain still cancels exactly.
    // For an all-zero (silent) frame there is nothing to average, and we keep
    // returning the flatness value for silence as before (1.0).

    double arithmeticSum = 0.0;
    double logSum = 0.0;
    size_t nonZeroBins = 0;

    for (size_t i = 0; i < magnitudeSpectrum.size(); i++)
    {
        double value = (double)magnitudeSpectrum[i];

        if (value > 0)
        {
            arithmeticSum += value;
            logSum += log (value);
            nonZeroBins++;
        }
    }

    if (nonZeroBins == 0)
    {
        // silent frame - no spectral content to average
        return (T)1.0;
    }

    double N = (double)nonZeroBins;
    double meanValue = arithmeticSum / N;

    if (meanValue > 0)
        return (T)(exp (logSum / N) / meanValue);
    else
        return (T)1.0;
}

//===========================================================
template <class T>
T CoreFrequencyDomainFeatures<T>::spectralCrest (const std::vector<T>& magnitudeSpectrum)
{
    // The crest factor is the ratio of the peak squared magnitude to the mean
    // squared magnitude. It is independent of the overall gain of the signal.
    // Accumulating in double precision keeps the intermediate squares from
    // overflowing when T == float and the input is at full 32-bit PCM scale.
    double sumVal = 0.0;
    double maxVal = 0.0;
    double N = (double)magnitudeSpectrum.size();

    for (size_t i = 0; i < magnitudeSpectrum.size(); i++)
    {
        double v = (double)magnitudeSpectrum[i];
        v = v * v;
        sumVal += v;

        if (v > maxVal)
            maxVal = v;
    }

    if (sumVal > 0)
    {
        double meanVal = sumVal / N;
        return (T)(maxVal / meanVal);
    }
    else
    {
        // this is a ratio so we return 1.0 if the buffer is just zeros
        return (T)1.0;
    }
}

//===========================================================
template <class T>
T CoreFrequencyDomainFeatures<T>::spectralRolloff (const std::vector<T>& magnitudeSpectrum, T percentile)
{
    // The rolloff bin index depends only on the relative shape of the spectrum,
    // so it must not change with the overall gain. Accumulating in double
    // precision also avoids the previous bug where the sum was accumulated into
    // an int-typed accumulator, which truncated everything at high input gains.
    double sumOfMagnitudeSpectrum = 0;

    for (size_t i = 0; i < magnitudeSpectrum.size(); i++)
        sumOfMagnitudeSpectrum += (double)magnitudeSpectrum[i];

    double threshold = sumOfMagnitudeSpectrum * (double)percentile;

    double cumulativeSum = 0;
    int index = 0;

    for (size_t i = 0; i < magnitudeSpectrum.size(); i++)
    {
        cumulativeSum += (double)magnitudeSpectrum[i];

        if (cumulativeSum > threshold)
        {
            index = static_cast<int> (i);
            break;
        }
    }

    T spectralRolloff = ((T)index) / ((T)magnitudeSpectrum.size());

    return spectralRolloff;
}

//===========================================================
template <class T>
T CoreFrequencyDomainFeatures<T>::spectralKurtosis (const std::vector<T>& magnitudeSpectrum)
{
    // https://en.wikipedia.org/wiki/Kurtosis#Sample_kurtosis

    // Compute everything in double precision. The fourth central moment grows
    // like the fourth power of the input amplitude; with T == float that
    // overflows (and produces NaN) for full-scale 32-bit PCM input, even though
    // the kurtosis ratio itself is independent of the overall gain.
    double sumOfMagnitudeSpectrum = 0;

    for (size_t i = 0; i < magnitudeSpectrum.size(); i++)
        sumOfMagnitudeSpectrum += (double)magnitudeSpectrum[i];

    double N = (double)magnitudeSpectrum.size();
    double mean = sumOfMagnitudeSpectrum / N;

    double moment2 = 0;
    double moment4 = 0;

    for (size_t i = 0; i < magnitudeSpectrum.size(); i++)
    {
        double difference = (double)magnitudeSpectrum[i] - mean;
        double squaredDifference = difference*difference;

        moment2 += squaredDifference;
        moment4 += squaredDifference*squaredDifference;
    }

    moment2 = moment2 / N;
    moment4 = moment4 / N;

    if (moment2 == 0)
    {
        return (T)-3.;
    }
    else
    {
        return (T)((moment4 / (moment2*moment2)) - 3.);
    }
}

//===========================================================
template class CoreFrequencyDomainFeatures<float>;
template class CoreFrequencyDomainFeatures<double>;
