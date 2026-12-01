/**
 * Phase-locked spectral kernel for the OpenAL pitch shifter.
 *
 * Implements the local AL_PITCH_SHIFTER_PHASE_LOCK_SOFT extension contract.
 * The algorithm is intentionally specified bin-by-bin so the behaviour can be
 * checked against an independent double-precision reference:
 *
 *  - only source bins 1..511 are processed; DC and Nyquist outputs are zero;
 *  - valid peaks are above M*1e-4, strictly above their left neighbour and not
 *    below their right neighbour (leftmost end of a plateau wins);
 *  - every above-floor source bin is assigned to the nearest peak (ties go to
 *    the lower peak);
 *  - peaks are matched to unused tracks of the previous frame in ascending
 *    source-peak order using a source-distance gate of 3 bins and an
 *    instantaneous-frequency gate of 1.5 bins, choosing the smallest frequency
 *    distance and breaking ties towards the lower old peak number;
 *  - matched peak phases advance by 2*pi*(128/1024)*current peak frequency*ratio;
 *    newborn (and transient-reset) peaks start at the current input phase;
 *  - each source bin contributes its magnitude at its peak's synthesis phase
 *    plus the current-frame input phase difference, accumulated as a complex
 *    sum into round(k*ratio) target bins kept within 1..511.
 *
 * This file is part of the library build; the contract tests call this exact
 * production object rather than a test-side copy.
 */

#include "core/phase_lock.h"

#include <cmath>

namespace al {

namespace {

constexpr double kPi{3.141592653589793238462643383279502884};
constexpr double kTwoPi{2.0 * kPi};

/* 128 sample hop over the 1024 sample analysis window. */
constexpr double kHopFraction{static_cast<double>(PhaseLock1024::HopSize) /
    static_cast<double>(PhaseLock1024::TransformSize)};

constexpr double kPeakFloorRelative{1.0e-4};
constexpr double kFluxEpsilon{1.0e-12};
constexpr int kMaxSourceDistance{3};
constexpr double kMaxFrequencyDistance{1.5};

/* Wrap an angle into the half-open interval [-pi, pi). */
inline double wrapPi(double angle) noexcept
{
    double wrapped{std::fmod(angle + kPi, kTwoPi)};
    if(wrapped < 0.0)
        wrapped += kTwoPi;
    return wrapped - kPi;
}

} // namespace

PhaseLock1024::PhaseLock1024() noexcept
{
    reset();
}

void PhaseLock1024::reset() noexcept
{
    for(int k{0}; k < BinCount; ++k)
        mPrevMagnitude[k] = 0.0f;
    mTrackCount = 0;
    for(PeakTrack &track : mTracks)
        track = PeakTrack{0.0, 0.0, 0};
}

void PhaseLock1024::process(const PhaseLockBin *bins, const float ratioIn,
    const float thresholdIn, std::complex<float> *output) noexcept
{
    const double ratio{static_cast<double>(ratioIn)};
    const double threshold{static_cast<double>(thresholdIn)};

    /* The caller owns the 1024-bin FFT buffer; the kernel only defines 0..512.
     * Start from a zeroed half spectrum so DC/Nyquist and untouched targets
     * are exactly zero. */
    for(int k{0}; k < BinCount; ++k)
        output[k] = std::complex<float>{0.0f, 0.0f};

    /* Maximum magnitude over the processed interior source bins, plus the
     * positive spectral-flux numerator and the previous-frame magnitude sum
     * used by the transient detector. */
    double maxMagnitude{0.0};
    double fluxPositive{0.0};
    double previousSum{0.0};
    for(int k{FirstProcessedBin}; k <= LastProcessedBin; ++k)
    {
        const double magnitude{static_cast<double>(bins[k].magnitude)};
        if(magnitude > maxMagnitude)
            maxMagnitude = magnitude;

        const double previous{static_cast<double>(mPrevMagnitude[k])};
        const double increment{magnitude - previous};
        if(increment > 0.0)
            fluxPositive += increment;
        previousSum += previous;
    }

    /* Previous-frame magnitudes are refreshed on every frame, including
     * silence, so the first audible frame after a gap is a fresh start. */
    for(int k{0}; k < BinCount; ++k)
        mPrevMagnitude[k] = bins[k].magnitude;

    /* Silence (or an all-zero interior spectrum): no output and no tracks. */
    if(maxMagnitude == 0.0)
    {
        mTrackCount = 0;
        return;
    }

    const double peakFloor{maxMagnitude * kPeakFloorRelative};

    /* Valid peaks, collected in ascending source-bin order. */
    int peakBin[MaxPeaks];
    double peakMagnitude[MaxPeaks];
    double peakPhase[MaxPeaks];
    double peakFrequency[MaxPeaks];
    int peakCount{0};
    for(int k{FirstProcessedBin}; k <= LastProcessedBin; ++k)
    {
        const double magnitude{static_cast<double>(bins[k].magnitude)};
        const double leftMagnitude{static_cast<double>(bins[k - 1].magnitude)};
        const double rightMagnitude{static_cast<double>(bins[k + 1].magnitude)};

        if(magnitude >= peakFloor && magnitude > leftMagnitude &&
            magnitude >= rightMagnitude)
        {
            peakBin[peakCount] = k;
            peakMagnitude[peakCount] = magnitude;
            peakPhase[peakCount] = static_cast<double>(bins[k].phase);
            peakFrequency[peakCount] = static_cast<double>(bins[k].frequency);
            ++peakCount;
        }
    }

    /* No valid peak: output stays zero and the peak trajectory is cleared. */
    if(peakCount == 0)
    {
        mTrackCount = 0;
        return;
    }

    /* Transient detection runs before mapping and synthesis and shares this
     * frame's matching pass. A zero threshold explicitly disables the reset. */
    const double fluxRatio{fluxPositive / (previousSum + kFluxEpsilon)};
    const bool transientReset{(threshold > 0.0) && (fluxRatio > threshold)};

    /* Assign every above-floor source bin to its nearest valid peak. Peaks are
     * ascending, so a strict-distance update keeps the lower peak on ties. */
    int ownerPeak[BinCount];
    for(int k{0}; k < BinCount; ++k)
        ownerPeak[k] = -1;
    for(int k{FirstProcessedBin}; k <= LastProcessedBin; ++k)
    {
        if(static_cast<double>(bins[k].magnitude) < peakFloor)
            continue;

        int bestPeak{0};
        double bestDistance{std::abs(static_cast<double>(k) -
            static_cast<double>(peakBin[0]))};
        for(int i{1}; i < peakCount; ++i)
        {
            const double distance{std::abs(static_cast<double>(k) -
                static_cast<double>(peakBin[i]))};
            if(distance < bestDistance)
            {
                bestDistance = distance;
                bestPeak = i;
            }
        }
        ownerPeak[k] = bestPeak;
    }

    /* Greedy one-to-one matching of current peaks (ascending source order) to
     * unused tracks of the previous frame. */
    bool trackUsed[MaxPeaks]{};
    int matchedTrack[MaxPeaks];
    for(int i{0}; i < peakCount; ++i)
        matchedTrack[i] = -1;

    for(int i{0}; i < peakCount; ++i)
    {
        int bestTrack{-1};
        double bestFrequencyDistance{0.0};

        for(int t{0}; t < mTrackCount; ++t)
        {
            if(trackUsed[t])
                continue;

            const int sourceDistance{std::abs(peakBin[i] - mTracks[t].bin)};
            if(sourceDistance > kMaxSourceDistance)
                continue;

            const double frequencyDistance{
                std::abs(peakFrequency[i] - mTracks[t].frequency)};
            if(frequencyDistance > kMaxFrequencyDistance)
                continue;

            /* Iterating old track numbers ascending and replacing only on a
             * strictly smaller distance makes equal-frequency ties pick the
             * lower old peak number. */
            if(bestTrack < 0 || frequencyDistance < bestFrequencyDistance)
            {
                bestTrack = t;
                bestFrequencyDistance = frequencyDistance;
            }
        }

        if(bestTrack >= 0)
        {
            trackUsed[bestTrack] = true;
            matchedTrack[i] = bestTrack;
        }
    }

    /* Derive each current peak's carried synthesis phase. */
    double synthesisPhase[MaxPeaks];
    for(int i{0}; i < peakCount; ++i)
    {
        if(transientReset || matchedTrack[i] < 0)
        {
            /* Newborn peak, or every peak after a detected transient: seed
             * from this frame's raw input phase at the peak bin. */
            synthesisPhase[i] = wrapPi(peakPhase[i]);
        }
        else
        {
            const PeakTrack &oldTrack{mTracks[matchedTrack[i]]};
            const double advance{kTwoPi * kHopFraction * peakFrequency[i] *
                ratio};
            synthesisPhase[i] = wrapPi(oldTrack.phase + advance);
        }
    }

    /* Complex-add every assigned source bin into its rounded target bin. */
    std::complex<double> targetAccumulator[BinCount]{};
    for(int k{FirstProcessedBin}; k <= LastProcessedBin; ++k)
    {
        const int peakIndex{ownerPeak[k]};
        if(peakIndex < 0)
            continue;

        const double magnitude{static_cast<double>(bins[k].magnitude)};
        const double inputPhaseOffset{
            static_cast<double>(bins[k].phase) - peakPhase[peakIndex]};
        const double contributionPhase{synthesisPhase[peakIndex] +
            inputPhaseOffset};

        const double real{magnitude * std::cos(contributionPhase)};
        const double imag{magnitude * std::sin(contributionPhase)};

        const int target{static_cast<int>(
            std::floor(static_cast<double>(k) * ratio + 0.5))};
        if(target < FirstProcessedBin || target > LastProcessedBin)
            continue;

        targetAccumulator[target] += std::complex<double>{real, imag};
    }

    for(int k{0}; k < BinCount; ++k)
    {
        output[k] = std::complex<float>{
            static_cast<float>(targetAccumulator[k].real()),
            static_cast<float>(targetAccumulator[k].imag())};
    }

    /* Publish this frame's peaks as the tracks for the next matching pass.
     * The source index is refreshed every frame; the current ordinal is never
     * treated as a permanent identity (matching re-establishes inheritance). */
    mTrackCount = peakCount;
    for(int i{0}; i < peakCount; ++i)
    {
        mTracks[i].phase = synthesisPhase[i];
        mTracks[i].frequency = peakFrequency[i];
        mTracks[i].bin = peakBin[i];
    }
}

} // namespace al
