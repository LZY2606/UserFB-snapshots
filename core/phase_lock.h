#ifndef CORE_PHASE_LOCK_H
#define CORE_PHASE_LOCK_H

#include <complex>

namespace al {

/**
 * One analysis bin handed to PhaseLock1024.
 *
 * The three fields are produced by the same 1024-point windowed analysis the
 * legacy pitch shifter uses: the raw FFT magnitude, the raw FFT phase in
 * radians, and the instantaneous frequency estimate expressed in FFT-bin units
 * (integer bin plus the sub-bin deviation from the phase-difference tracker).
 */
struct PhaseLockBin {
    float magnitude;
    float phase;
    float frequency;
};

/**
 * Phase-locked spectral synthesis for the AL_EFFECT_PITCH_SHIFTER path.
 *
 * The kernel works on 513 real-valued FFT bins (DC .. Nyquist) for a 1024
 * point transform with a 128 sample hop. It tracks valid spectral peaks across
 * hops, keeps each tracked peak's synthesis phase continuous by advancing it
 * with the peak's instantaneous frequency times the pitch ratio, and rebuilds
 * every source bin's phase from its owning peak's phase plus the current-frame
 * input phase offset. Target bins are summed with complex addition so colliding
 * source bins preserve their phase relationship.
 *
 * All workspace is fixed-size storage inside the object. process() and reset()
 * never allocate or free heap memory and never throw.
 */
class PhaseLock1024 {
public:
    static constexpr int TransformSize{1024};
    static constexpr int HopSize{128};
    static constexpr int BinCount{TransformSize / 2 + 1}; /* 513 */
    static constexpr int FirstProcessedBin{1};
    static constexpr int LastProcessedBin{TransformSize / 2 - 1}; /* 511 */
    static constexpr int MaxPeaks{LastProcessedBin - FirstProcessedBin + 1};

    PhaseLock1024() noexcept;

    /**
     * Clear peak tracks and the previous-frame magnitude history. A freshly
     * constructed object and an object after reset() behave identically:
     * the next frame is treated as the first audible frame (newborn peaks).
     */
    void reset() noexcept;

    /**
     * Process one completed analysis frame.
     *
     * @param bins      513 finite analysis bins, indices 0..512
     * @param ratio     quantized pitch ratio in [0.5, 2] (coarse/fine tune)
     * @param threshold spectral-flux transient threshold in [0, 2]; 0 disables
     *                  the transient phase reset
     * @param output    513 complex synthesis bins; bins 0 (DC) and 512
     *                  (Nyquist) are always zero
     */
    void process(const PhaseLockBin *bins, float ratio, float threshold,
        std::complex<float> *output) noexcept;

private:
    struct PeakTrack {
        double phase;      /* Carried synthesis peak phase, wrapped to [-pi, pi) */
        double frequency; /* Previous frame peak instantaneous frequency (bins) */
        int bin;           /* Previous frame peak source bin index */
    };

    float mPrevMagnitude[BinCount];
    PeakTrack mTracks[MaxPeaks];
    int mTrackCount;
};

} // namespace al

#endif /* CORE_PHASE_LOCK_H */
