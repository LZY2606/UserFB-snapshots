// Phase-lock pitch shifter contract tests.
//
// This file is linked with task_support/driver.c (which provides main and the
// task_cases driver) and the production libopenal. The spectral/tracking groups
// call the real al::PhaseLock1024 kernel from core/phase_lock.cpp and compare
// against an independent double-precision per-bin reference implemented below
// (the reference never calls the production kernel). The render group drives
// the real AL_EFFECT_PITCH_SHIFTER through a 48 kHz stereo float loopback
// device and derives the expected wet PCM with a test-side DFT/STFT chain
// using the same 1024 window and 128 step as the production path.
#define AL_ALEXT_PROTOTYPES
#include "task_support/check.h"

#include "core/phase_lock.h"

#include <AL/al.h>
#include <AL/alc.h>
#include <AL/alext.h>
#include <AL/efx.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

namespace {

constexpr double kPi = 3.141592653589793238462643383279502884;
constexpr double kTwoPi = 2.0 * kPi;
constexpr int kN = 1024;
constexpr int kH = 128;
constexpr int kHalf = 512;

double wrapPiRef(double a)
{
    double w = std::fmod(a + kPi, kTwoPi);
    if(w < 0.0) w += kTwoPi;
    return w - kPi;
}

double complexDist(std::complex<float> got, std::complex<double> exp)
{
    return std::hypot(static_cast<double>(got.real()) - exp.real(),
                      static_cast<double>(got.imag()) - exp.imag());
}

/* ------------------------------------------------------------------ */
/* Independent double-precision reference for the phase-lock kernel.  */
/* Written directly from the contract specification; shares no code    */
/* with core/phase_lock.cpp.                                          */
/* ------------------------------------------------------------------ */

struct RefBin { double m, p, f; };

struct RefTrack { double phase, freq; int bin; };

struct RefLock {
    double prevMag[kHalf + 1];
    RefTrack tracks[al::PhaseLock1024::MaxPeaks];
    int count;

    RefLock() { reset(); }

    void reset()
    {
        std::memset(prevMag, 0, sizeof(prevMag));
        count = 0;
    }

    void process(const RefBin *bins, double ratio, double threshold,
        std::complex<double> *out)
    {
        for(int k = 0; k <= kHalf; ++k) out[k] = {0.0, 0.0};

        double M = 0.0, fluxPos = 0.0, prevSum = 0.0;
        for(int k = 1; k <= kHalf - 1; ++k)
        {
            M = std::max(M, bins[k].m);
            const double prev = prevMag[k];
            const double d = bins[k].m - prev;
            if(d > 0.0) fluxPos += d;
            prevSum += prev;
        }
        for(int k = 0; k <= kHalf; ++k) prevMag[k] = bins[k].m;

        if(M == 0.0) { count = 0; return; }

        const double floorMag = M * 1e-4;

        int peakBin[al::PhaseLock1024::MaxPeaks];
        double peakPhase[al::PhaseLock1024::MaxPeaks];
        double peakFreq[al::PhaseLock1024::MaxPeaks];
        int peakCount = 0;
        for(int k = 1; k <= kHalf - 1; ++k)
        {
            if(bins[k].m >= floorMag && bins[k].m > bins[k - 1].m
                && bins[k].m >= bins[k + 1].m)
            {
                peakBin[peakCount] = k;
                peakPhase[peakCount] = bins[k].p;
                peakFreq[peakCount] = bins[k].f;
                ++peakCount;
            }
        }
        if(peakCount == 0) { count = 0; return; }

        const bool transient = (threshold > 0.0)
            && (fluxPos / (prevSum + 1e-12) > threshold);

        int owner[kHalf + 1];
        for(int k = 0; k <= kHalf; ++k) owner[k] = -1;
        for(int k = 1; k <= kHalf - 1; ++k)
        {
            if(bins[k].m < floorMag) continue;
            int best = 0;
            double bestDist = std::abs(double(k) - double(peakBin[0]));
            for(int i = 1; i < peakCount; ++i)
            {
                const double d = std::abs(double(k) - double(peakBin[i]));
                if(d < bestDist) { bestDist = d; best = i; }
            }
            owner[k] = best;
        }

        bool used[al::PhaseLock1024::MaxPeaks] = {};
        int matched[al::PhaseLock1024::MaxPeaks];
        for(int i = 0; i < peakCount; ++i) matched[i] = -1;
        for(int i = 0; i < peakCount; ++i)
        {
            int bestT = -1;
            double bestFD = 0.0;
            for(int t = 0; t < count; ++t)
            {
                if(used[t]) continue;
                if(std::abs(peakBin[i] - tracks[t].bin) > 3) continue;
                const double fd = std::abs(peakFreq[i] - tracks[t].freq);
                if(fd > 1.5) continue;
                if(bestT < 0 || fd < bestFD) { bestT = t; bestFD = fd; }
            }
            if(bestT >= 0) { used[bestT] = true; matched[i] = bestT; }
        }

        double synth[al::PhaseLock1024::MaxPeaks];
        for(int i = 0; i < peakCount; ++i)
        {
            if(transient || matched[i] < 0)
                synth[i] = wrapPiRef(peakPhase[i]);
            else
                synth[i] = wrapPiRef(tracks[matched[i]].phase
                    + kTwoPi * double(kH) / double(kN) * peakFreq[i] * ratio);
        }

        std::complex<double> accum[kHalf + 1]{};
        for(int k = 1; k <= kHalf - 1; ++k)
        {
            const int pi = owner[k];
            if(pi < 0) continue;
            const double ang = synth[pi] + (bins[k].p - peakPhase[pi]);
            const double re = bins[k].m * std::cos(ang);
            const double im = bins[k].m * std::sin(ang);
            const int target = int(std::floor(double(k) * ratio + 0.5));
            if(target < 1 || target > kHalf - 1) continue;
            accum[target] += std::complex<double>{re, im};
        }
        for(int k = 0; k <= kHalf; ++k) out[k] = accum[k];

        count = peakCount;
        for(int i = 0; i < peakCount; ++i)
        {
            tracks[i].phase = synth[i];
            tracks[i].freq = peakFreq[i];
            tracks[i].bin = peakBin[i];
        }
    }
};

/* Drives one production kernel and one reference over a frame sequence and
 * enforces the contract complex-distance tolerance on every bin. */
struct KernelCheck {
    al::PhaseLock1024 pl;
    RefLock ref;
    std::complex<float> got[kHalf + 1];
    std::complex<double> exp[kHalf + 1];

    int step(const std::array<al::PhaseLockBin, kHalf + 1> &bins,
        float ratio, float threshold, const char *tag, int frame)
    {
        RefBin rb[kHalf + 1];
        for(int k = 0; k <= kHalf; ++k)
        {
            rb[k].m = double(bins[k].magnitude);
            rb[k].p = double(bins[k].phase);
            rb[k].f = double(bins[k].frequency);
        }
        pl.process(bins.data(), ratio, threshold, got);
        ref.process(rb, double(ratio), double(threshold), exp);

        double worst = 0.0;
        int worstBin = -1;
        for(int k = 0; k <= kHalf; ++k)
        {
            const double d = complexDist(got[k], exp[k]);
            const double tol = 2e-4 + 2e-5 * std::abs(exp[k]);
            if(d > worst) { worst = d; worstBin = k; }
            TASK_CHECK(d <= tol);
        }
        if(worst > 1e-5)
            std::fprintf(stderr, "KERNEL_MATCH %s frame=%d worst=%.3e bin=%d\n",
                tag, frame, worst, worstBin);
        return 0;
    }
};

std::array<al::PhaseLockBin, kHalf + 1> emptyBins()
{
    std::array<al::PhaseLockBin, kHalf + 1> b{};
    for(auto &x : b) x = al::PhaseLockBin{0.0f, 0.0f, 0.0f};
    return b;
}

void setBin(std::array<al::PhaseLockBin, kHalf + 1> &b, int k,
    float mag, float phase, float freq)
{ b[k] = al::PhaseLockBin{mag, phase, freq}; }

double argF(std::complex<float> z) { return double(std::arg(z)); }

/* ------------------------------------------------------------------ */
/* spectral group                                                     */
/* ------------------------------------------------------------------ */

int case_spectral_neighborhood_cancel()
{
    /* Frame A: one isolated peak at bin 10 with two phase-bearing neighbours,
     * ratio 1. On the first (newborn) frame the peak phase seeds from the input
     * and each bin reconstructs its own input phase, so the output must keep
     * the neighbourhood phase relationship exactly. */
    {
        KernelCheck kc;
        auto b = emptyBins();
        setBin(b, 9,  0.5f,  1.2f, 9.0f);
        setBin(b, 10, 1.0f,  0.0f, 10.0f);
        setBin(b, 11, 0.5f, -1.2f, 11.0f);
        TASK_CHECK(kc.step(b, 1.0f, 0.0f, "neighborhood", 0) == 0);

        TASK_CHECK(std::abs(kc.got[0]) == 0.0f);
        TASK_CHECK(std::abs(kc.got[kHalf]) == 0.0f);
        TASK_CHECK(std::abs(kc.got[10] - std::complex<float>{1.0f, 0.0f}) < 1e-5f);
        TASK_CHECK(std::abs(wrapPiRef(argF(kc.got[9]) - 1.2)) < 1e-4);
        TASK_CHECK(std::abs(std::abs(kc.got[9]) - 0.5f) < 1e-5f);
        TASK_CHECK(std::abs(wrapPiRef(argF(kc.got[11]) - (-1.2))) < 1e-4);
        TASK_CHECK(std::abs(std::abs(kc.got[11]) - 0.5f) < 1e-5f);
    }

    /* Frame B: ratio 0.75 maps source bins 2 and 3 onto target bin 2. The left
     * plateau edge (bin 2) is the valid peak; giving bin 3 the opposite phase
     * makes the two complex contributions cancel. A magnitude-summing collision
     * would yield magnitude 2 and a strongest-bin polar path magnitude 1; the
     * contract requires complex cancellation to ~0. */
    {
        KernelCheck kc;
        auto b = emptyBins();
        setBin(b, 2, 1.0f, 0.0f, 2.0f);
        setBin(b, 3, 1.0f, float(kPi), 3.0f);
        /* A second collision pair (bins 10/11 -> target 8) with unequal phases
         * checks genuine complex addition against a hand-computed sum. */
        setBin(b, 10, 0.8f, 0.4f, 10.0f);
        setBin(b, 11, 0.3f, -0.7f, 11.0f);
        TASK_CHECK(kc.step(b, 0.75f, 0.0f, "cancel-collision", 0) == 0);

        TASK_CHECK(std::abs(kc.got[2]) < 1e-4f);
        const std::complex<double> expect8{
            0.8 * std::cos(0.4) + 0.3 * std::cos(-0.7),
            0.8 * std::sin(0.4) + 0.3 * std::sin(-0.7)};
        TASK_CHECK(complexDist(kc.got[8], expect8) < 1e-5);
        /* The complex sum magnitude (~0.973) is neither the magnitude sum 1.1
         * nor the dominant magnitude 0.8. */
        TASK_CHECK(std::abs(std::abs(kc.got[8]) - 0.9731) < 2e-3);
        TASK_CHECK(std::abs(std::abs(kc.got[8]) - 1.1) > 0.05);
    }

    /* M == 0 over interior bins (only DC/Nyquist carry energy): all outputs
     * zero and the trajectory is cleared. */
    {
        al::PhaseLock1024 pl;
        auto b = emptyBins();
        setBin(b, 0, 5.0f, 0.0f, 0.0f);
        setBin(b, kHalf, 5.0f, 0.0f, kHalf);
        std::complex<float> out[kHalf + 1];
        pl.process(b.data(), 1.0f, 0.5f, out);
        double energy = 0.0;
        for(int k = 0; k <= kHalf; ++k) energy += double(std::abs(out[k]));
        TASK_CHECK(energy == 0.0);
    }
    return 0;
}

int case_spectral_reset_equivalence()
{
    /* A short moving-peak sequence used to exercise history. */
    auto frame = [](int p, double ph, double f) {
        auto b = emptyBins();
        setBin(b, p, 1.0f, float(ph), float(f));
        return b;
    };
    std::array<std::array<al::PhaseLockBin, kHalf + 1>, 3> seq{{
        frame(10, 0.30, 10.0),
        frame(11, 1.70, 10.2),
        frame(12, 2.10, 10.4),
    }};

    al::PhaseLock1024 plFresh;
    al::PhaseLock1024 plReset;
    std::complex<float> outNew[kHalf + 1], outReset[kHalf + 1];
    /* Warm up the reset object, then reset it: it must behave exactly like a
     * brand-new object on the same sequence. */
    for(int f = 0; f < 3; ++f)
        plReset.process(seq[f].data(), 1.0f, 0.0f, outReset);
    plReset.reset();

    RefLock ref;
    for(int f = 0; f < 3; ++f)
    {
        plFresh.process(seq[f].data(), 1.0f, 0.0f, outNew);
        plReset.process(seq[f].data(), 1.0f, 0.0f, outReset);
        for(int k = 0; k <= kHalf; ++k)
            TASK_CHECK(outReset[k] == outNew[k]);

        std::complex<double> exp[kHalf + 1];
        RefBin rb[kHalf + 1];
        for(int k = 0; k <= kHalf; ++k)
            rb[k] = {double(seq[f][k].magnitude), double(seq[f][k].phase),
                     double(seq[f][k].frequency)};
        ref.process(rb, 1.0, 0.0, exp);
        for(int k = 0; k <= kHalf; ++k)
            TASK_CHECK(complexDist(outReset[k], exp[k]) <= 2e-4 + 2e-5 * std::abs(exp[k]));
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* tracking group                                                     */
/* ------------------------------------------------------------------ */

int case_tracking_peak_inheritance()
{
    KernelCheck kc;
    const int p[5] = {10, 11, 12, 13, 14};
    const double ph[5] = {0.30, 1.70, 2.10, -2.00, 0.90};
    const double fq[5] = {10.0, 10.2, 10.4, 10.6, 10.8};

    double carried = wrapPiRef(ph[0]);
    for(int fr = 0; fr < 5; ++fr)
    {
        auto b = emptyBins();
        setBin(b, p[fr], 1.0f, float(ph[fr]), float(fq[fr]));
        TASK_CHECK(kc.step(b, 1.0f, 0.0f, "inherit", fr) == 0);

        if(fr > 0)
        {
            carried = wrapPiRef(carried + kTwoPi * double(kH) / double(kN)
                * fq[fr] * 1.0);
            const double gotPhase = argF(kc.got[p[fr]]);
            TASK_CHECK(std::abs(wrapPiRef(gotPhase - carried)) < 1e-4);
            /* Identity is carried by the track, not by the current bin index:
             * the propagated phase must not equal this frame's raw input
             * phase (which a per-index/stored-by-bin implementation would use
             * as a newborn seed). */
            TASK_CHECK(std::abs(wrapPiRef(gotPhase - ph[fr])) > 0.1);
        }
        else
        {
            TASK_CHECK(std::abs(wrapPiRef(argF(kc.got[p[0]]) - ph[0])) < 1e-5);
        }
    }
    return 0;
}

int case_tracking_two_peaks_and_tie()
{
    /* Two moving peaks with unambiguous one-to-one inheritance over three
     * frames. The carried phases are computed here with the same contract
     * formula as an independent hand oracle. */
    {
        KernelCheck kc;
        struct FramePeak { int k; double p, f; };
        const FramePeak frames[3][2] = {
            {{20, 0.10, 20.0}, {40, 0.20, 40.0}},
            {{22, 0.50, 20.3}, {38, 0.60, 39.7}},
            {{25, 0.90, 20.8}, {35, 1.30, 39.2}},
        };
        double carried[2] = {frames[0][0].p, frames[0][1].p};
        for(int fr = 0; fr < 3; ++fr)
        {
            auto b = emptyBins();
            for(int i = 0; i < 2; ++i)
                setBin(b, frames[fr][i].k, 1.0f, float(frames[fr][i].p),
                    float(frames[fr][i].f));
            TASK_CHECK(kc.step(b, 1.0f, 0.0f, "two-peak", fr) == 0);
            if(fr > 0)
            {
                for(int i = 0; i < 2; ++i)
                    carried[i] = wrapPiRef(carried[i]
                        + kTwoPi * double(kH) / double(kN) * frames[fr][i].f);
            }
        }
        TASK_CHECK(std::abs(wrapPiRef(argF(kc.got[25]) - carried[0])) < 1e-4);
        TASK_CHECK(std::abs(wrapPiRef(argF(kc.got[35]) - carried[1])) < 1e-4);
        /* The carried phases differ from this frame's raw input seeds. */
        TASK_CHECK(std::abs(wrapPiRef(argF(kc.got[25]) - 0.90)) > 0.05);
        TASK_CHECK(std::abs(wrapPiRef(argF(kc.got[35]) - 1.30)) > 0.05);
    }

    /* Tie-breaking: one current peak at bin 25 is equidistant (source and
     * frequency) from two previous tracks at bins 24 and 26; the lower old
     * peak number (ordinal 0, bin 24, phase 0.0) must win. Seeding the two old
     * tracks with different phases makes the choice observable. */
    {
        KernelCheck kc;
        auto f0 = emptyBins();
        setBin(f0, 24, 1.0f, 0.0f, 24.0f);
        setBin(f0, 26, 1.0f, 2.0f, 26.0f);
        TASK_CHECK(kc.step(f0, 1.0f, 0.0f, "tie-f0", 0) == 0);

        auto f1 = emptyBins();
        setBin(f1, 25, 1.0f, 1.0f, 25.0f);
        TASK_CHECK(kc.step(f1, 1.0f, 0.0f, "tie-f1", 1) == 0);

        const double chosen = wrapPiRef(0.0 + kTwoPi * double(kH) / double(kN) * 25.0);
        const double rejected = wrapPiRef(2.0 + kTwoPi * double(kH) / double(kN) * 25.0);
        const double gotPhase = argF(kc.got[25]);
        TASK_CHECK(std::abs(wrapPiRef(gotPhase - chosen)) < 1e-4);
        TASK_CHECK(std::abs(wrapPiRef(gotPhase - rejected)) > 0.5);
    }
    return 0;
}

int case_tracking_flux_reset()
{
    /* Steady peak for three frames, then a strong broadband magnitude jump that
     * trips the 0.5 flux threshold. With the threshold active every peak restarts
     * from the current input phase; with threshold 0 the reset is disabled and
     * the tracked phase keeps advancing. */
    std::array<std::array<al::PhaseLockBin, kHalf + 1>, 5> frames{};
    for(int fr = 0; fr < 3; ++fr)
    {
        auto b = emptyBins();
        setBin(b, 16, 1.0f, 0.2f, 16.0f);
        frames[fr] = b;
    }
    {
        auto jump = emptyBins();
        for(int k = 1; k <= kHalf - 1; ++k)
            setBin(jump, k, 0.5f, 0.0f, float(k));
        setBin(jump, 16, 10.0f, 1.1f, 16.0f);
        frames[3] = jump;
    }
    {
        auto after = emptyBins();
        setBin(after, 16, 1.0f, 0.2f, 16.0f);
        frames[4] = after;
    }

    {
        KernelCheck kc; /* threshold 0.5: resets on the jump frame */
        for(int fr = 0; fr <= 3; ++fr)
            TASK_CHECK(kc.step(frames[fr], 1.0f, 0.5f, "flux-on", fr) == 0);
        /* kc.got now holds the jump frame (frame 3): peak 16 restarts at the
         * current input phase 1.1 instead of the ~0.2 continuation. */
        const double jumpPhase = argF(kc.got[16]);
        TASK_CHECK(std::abs(wrapPiRef(jumpPhase - 1.1)) < 1e-4);
        TASK_CHECK(std::abs(wrapPiRef(jumpPhase - 0.2)) > 0.5);

        TASK_CHECK(kc.step(frames[4], 1.0f, 0.5f, "flux-on-after", 4) == 0);
        /* Frame 4 inherits the reset phase (its 4*pi advance is identity). */
        const double afterPhase = argF(kc.got[16]);
        TASK_CHECK(std::abs(wrapPiRef(afterPhase - 1.1)) < 1e-3);
        TASK_CHECK(std::abs(wrapPiRef(afterPhase - 0.2)) > 0.5);
    }
    {
        /* threshold 0 disables transient reset: drive a dedicated kernel up to
         * the jump and inspect frame 3 directly. */
        al::PhaseLock1024 pl;
        std::complex<float> out[kHalf + 1];
        for(int fr = 0; fr <= 3; ++fr)
            pl.process(frames[fr].data(), 1.0f, 0.0f, out);
        const double jumpPhase = argF(out[16]);
        TASK_CHECK(std::abs(wrapPiRef(jumpPhase - 0.2)) < 1e-3);
        TASK_CHECK(std::abs(wrapPiRef(jumpPhase - 1.1)) > 0.5);
    }
    return 0;
}

int case_tracking_silence_rebirth()
{
    KernelCheck kc;
    auto f0 = emptyBins();
    setBin(f0, 20, 1.0f, 0.7f, 20.0f);
    TASK_CHECK(kc.step(f0, 1.0f, 0.0f, "silence-f0", 0) == 0);

    auto silent = emptyBins();
    TASK_CHECK(kc.step(silent, 1.0f, 0.0f, "silence-gap", 1) == 0);
    double energy = 0.0;
    for(int k = 0; k <= kHalf; ++k) energy += double(std::abs(kc.got[k]));
    TASK_CHECK(energy == 0.0);

    auto reborn = emptyBins();
    setBin(reborn, 20, 1.0f, 2.3f, 20.0f);
    TASK_CHECK(kc.step(reborn, 1.0f, 0.0f, "silence-reborn", 2) == 0);
    TASK_CHECK(std::abs(wrapPiRef(argF(kc.got[20]) - 2.3)) < 1e-4);
    /* Had the old track survived, the advanced phase would not equal the new
     * input seed. */
    TASK_CHECK(std::abs(wrapPiRef(argF(kc.got[20]) - 0.7)) > 0.5);
    return 0;
}

/* ------------------------------------------------------------------ */
/* render group: real AL loopback chain + test-side STFT reference    */
/* ------------------------------------------------------------------ */

struct LoopbackEnv {
    ALCdevice *dev = nullptr;
    ALCcontext *ctx = nullptr;

    bool openStereo48k()
    {
        dev = alcLoopbackOpenDeviceSOFT(nullptr);
        if(!dev) return false;
        const ALCint attrs[] = {
            ALC_FREQUENCY, 48000,
            ALC_FORMAT_CHANNELS_SOFT, ALC_STEREO_SOFT,
            ALC_FORMAT_TYPE_SOFT, ALC_FLOAT_SOFT,
            ALC_OUTPUT_LIMITER_SOFT, ALC_FALSE,
            ALC_HRTF_SOFT, ALC_FALSE,
            0};
        ctx = alcCreateContext(dev, attrs);
        if(!ctx) return false;
        if(alcMakeContextCurrent(ctx) != ALC_TRUE) return false;
        alDistanceModel(AL_NONE);
        return alGetError() == AL_NO_ERROR;
    }

    ~LoopbackEnv()
    {
        if(ctx) { alcMakeContextCurrent(nullptr); alcDestroyContext(ctx); }
        if(dev) alcCloseDevice(dev);
    }
};

void renderFrames(ALCdevice *dev, std::vector<float> &out, size_t offsetFrames,
    size_t frames, const int *chunkSizes, size_t chunkCount)
{
    size_t off = 0;
    size_t idx = 0;
    while(off < frames)
    {
        size_t count = frames - off;
        if(chunkSizes && chunkCount)
            count = std::min<size_t>(chunkSizes[idx++ % chunkCount], frames - off);
        alcRenderSamplesSOFT(dev, out.data() + 2 * (offsetFrames + off),
            static_cast<ALsizei>(count));
        off += count;
    }
}

/* Quantized ratio exactly as PshifterState::update derives it. */
float quantizedRatio(int coarse, int fine)
{
    const int tune = coarse * 100 + fine;
    const float pitch = std::pow(2.0f, static_cast<float>(tune) / 1200.0f);
    unsigned qi = static_cast<unsigned>(static_cast<int>(pitch * 65536.0f));
    if(qi < 32768u) qi = 32768u;
    if(qi > 131072u) qi = 131072u;
    return static_cast<float>(qi) * (1.0f / 65536.0f);
}

/* Generated test signal: non-integer-bin harmonics, a glissando and short
 * pulses separated by silence gaps. All amplitudes stay well below clipping. */
std::vector<float> makeRenderSignal(size_t N)
{
    std::vector<float> x(N, 0.0f);
    const double sr = 48000.0;

    struct Harm { double f, a, ph; };
    const Harm harms[] = {
        {220.7, 0.55, 0.30}, {441.9, 0.28, 1.10},
        {663.1, 0.16, 2.00}, {884.3, 0.09, 0.70}};
    const size_t harmEnd = 9000;
    for(size_t n = 0; n < harmEnd && n < N; ++n)
    {
        const double t = double(n) / sr;
        double s = 0.0;
        for(const Harm &h : harms)
            s += h.a * std::sin(kTwoPi * h.f * t + h.ph);
        x[n] = static_cast<float>(0.05 * s);
    }

    const size_t glStart = 9000, glEnd = 16000;
    double phase = 0.0;
    for(size_t n = glStart; n < glEnd && n < N; ++n)
    {
        const double u = double(n - glStart) / double(glEnd - glStart);
        const double f = 280.0 + (980.0 - 280.0) * u;
        phase += kTwoPi * f / sr;
        x[n] = static_cast<float>(0.06 * std::sin(phase));
    }

    /* Three short loud bursts with silence gaps (new-transient regions). */
    const size_t pulses[3][2] = {{16800, 96}, {18200, 96}, {19600, 96}};
    for(auto &p : pulses)
    {
        for(size_t i = 0; i < p[1] && p[0] + i < N; ++i)
        {
            const double t = double(p[0] + i) / sr;
            /* Short envelope to keep the burst localized but broadband. */
            const double env = std::sin(kPi * double(i + 0.5) / double(p[1]));
            x[p[0] + i] = static_cast<float>(0.14 * env * std::sin(kTwoPi * 1320.0 * t));
        }
    }
    return x;
}

/* Radix-2 FFT with the same sign/normalization convention as
 * common/alcomplex.cpp (forward sign -1, inverse sign +1, no 1/N). Templated
 * so the render reference can run the analysis in the same float precision as
 * the production analysis path. */
template <class T>
void refFftT(std::complex<T> *a, int n, int sign)
{
    for(int i = 1, j = 0; i < n; ++i)
    {
        int bit = n >> 1;
        for(; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if(i < j) std::swap(a[i], a[j]);
    }
    for(int len = 2; len <= n; len <<= 1)
    {
        const T ang = T(kPi) * T(sign) / T(len / 2);
        const std::complex<T> wlen(std::cos(ang), std::sin(ang));
        for(int i = 0; i < n; i += len)
        {
            std::complex<T> w(T(1), T(0));
            for(int j = 0; j < len / 2; ++j)
            {
                const std::complex<T> u = a[i + j];
                const std::complex<T> v = a[i + j + len / 2] * w;
                a[i + j] = u + v;
                a[i + j + len / 2] = u - v;
                w *= wlen;
            }
        }
    }
}

void refFft(std::complex<double> *a, int n, int sign) { refFftT<double>(a, n, sign); }

/* Line-by-line double reference port of the PshifterState STFT loop, with the
 * per-hop frame processor selectable between the independent lock reference
 * and a port of the legacy Bernsee spectrum. Mirrors the FIFO rotation, hop
 * schedule, Hann window (using the same float-rounded table values), OLA
 * accumulation/clear and output block timing exactly. */
struct RefStftChain {
    static constexpr float kPiF = 3.14159265358979323846f;
    static constexpr float kInvPiF = 0.31830988618379067154f;

    double win[kN];
    double fifo[kN];
    double accum[kN];
    double lastPhase[kHalf + 1];
    double sumPhase[kHalf + 1];
    float lastPhaseF[kHalf + 1];
    RefLock lock;
    int mPos = kN - kH;
    int mCount = 0;
    std::vector<double> wet;

    RefStftChain()
    {
        for(int i = 0; i < kHalf; ++i)
        {
            const double val = std::sin((double(i) + 0.5) * kPi / double(kN));
            const float wf = static_cast<float>(val * val);
            win[i] = win[kN - 1 - i] = double(wf);
        }
        reset();
    }

    void reset()
    {
        std::fill(fifo, fifo + kN, 0.0);
        std::fill(accum, accum + kN, 0.0);
        std::fill(lastPhase, lastPhase + kHalf + 1, 0.0);
        std::fill(sumPhase, sumPhase + kHalf + 1, 0.0);
        std::fill(lastPhaseF, lastPhaseF + kHalf + 1, 0.0f);
        lock.reset();
        mPos = kN - kH;
        mCount = 0;
        wet.clear();
    }

    void processChunk(const float *x, size_t n, bool useLock,
        float ratioF, unsigned ratioI, float thresholdF)
    {
        const double ratio = double(ratioF);
        const double threshold = double(thresholdF);
        const double expectedCycles = kTwoPi / double(8);
        size_t base = 0;
        while(base < n)
        {
            size_t todo = std::min<size_t>(size_t(kH - mCount), n - base);
            for(size_t j = 0; j < todo; ++j)
                wet.push_back(fifo[mPos + mCount + int(j)]);
            for(size_t j = 0; j < todo; ++j)
                fifo[mPos + mCount + int(j)] = double(x[base + j]);
            mCount += int(todo);
            base += todo;
            if(mCount < kH) break;
            mCount = 0;
            mPos = (mPos + kH) & (kN - 1);

            /* Analysis in the same float precision as alc/effects/pshifter.cpp:
             * float-windowed float FFT, float phase-difference unwrap and the
             * same instantaneous-frequency deviation. The kernel reference then
             * consumes these exact float bin values promoted to double. */
            std::complex<float> fftF[kN];
            for(int src = mPos, k = 0; src < kN; ++src, ++k)
                fftF[k] = std::complex<float>{
                    float(fifo[src]) * float(win[k]), 0.0f};
            for(int src = 0, k = kN - mPos; src < mPos; ++src, ++k)
                fftF[k] = std::complex<float>{
                    float(fifo[src]) * float(win[k]), 0.0f};
            refFftT<float>(fftF, kN, -1);

            const float expectedCyclesF = kPiF * 2.0f / 8.0f;
            double mag[kHalf + 1], phase[kHalf + 1], freq[kHalf + 1];
            for(int k = 0; k <= kHalf; ++k)
            {
                const float magnitude = std::abs(fftF[k]);
                const float ph = std::arg(fftF[k]);
                const float binOffset = float(k % 8);
                float tmp = (ph - lastPhaseF[k]) - binOffset * expectedCyclesF;
                lastPhaseF[k] = ph;
                tmp *= kInvPiF;
                const int qpd = static_cast<int>(tmp); /* float2int truncation */
                tmp -= static_cast<float>(qpd + (qpd % 2));
                tmp *= 0.5f * 8.0f;
                const float freqBin = static_cast<float>(k) + tmp;
                mag[k] = double(magnitude);
                phase[k] = double(ph);
                freq[k] = double(freqBin);
            }

            std::complex<double> fft[kN];

            if(useLock)
            {
                RefBin rb[kHalf + 1];
                for(int k = 0; k <= kHalf; ++k)
                    rb[k] = {mag[k], phase[k], freq[k]};
                std::complex<double> y[kHalf + 1];
                lock.process(rb, ratio, threshold, y);
                for(int k = 0; k <= kHalf; ++k) fft[k] = y[k];
            }
            else
            {
                /* Port of the legacy magnitude-accumulation / dominant-freq
                 * mapping and mSumPhase accumulation (only needed to keep the
                 * shared OLA/history schedule realistic across a switch). */
                double synMag[kHalf + 1]{};
                double synFreq[kHalf + 1]{};
                constexpr size_t binLimit = (size_t(kHalf + 1) << 16) - 32768u - 1u;
                const size_t binCount = std::min<size_t>(kHalf + 1,
                    binLimit / ratioI + 1);
                for(size_t k = 0; k < binCount; ++k)
                {
                    const size_t j = (k * ratioI + 32768u) >> 16;
                    if(mag[k] > synMag[j]) synFreq[j] = freq[k] * ratio;
                    synMag[j] += mag[k];
                }
                for(int k = 0; k <= kHalf; ++k)
                {
                    double tmp = sumPhase[k] + synFreq[k] * expectedCycles;
                    tmp *= 1.0 / kPi;
                    const int qpd = static_cast<int>(tmp);
                    tmp -= double(qpd + (qpd % 2));
                    sumPhase[k] = tmp * kPi;
                    fft[k] = std::polar(synMag[k], sumPhase[k]);
                }
            }

            for(int k = kHalf + 1; k < kN; ++k)
                fft[k] = std::conj(fft[kN - k]);
            refFft(fft, kN, +1);

            const double scale = 3.0 / 8.0 / double(kN);
            for(int dst = mPos, k = 0; dst < kN; ++dst, ++k)
                accum[dst] += win[k] * fft[k].real() * scale;
            for(int dst = 0, k = kN - mPos; dst < mPos; ++dst, ++k)
                accum[dst] += win[k] * fft[k].real() * scale;
            for(int t = 0; t < kH; ++t)
            {
                fifo[mPos + t] = accum[mPos + t];
                accum[mPos + t] = 0.0;
            }
        }
    }
};

struct PitchChain {
    LoopbackEnv env;
    ALuint buf = 0, src = 0, eff = 0, slot = 0, filt = 0;
    bool ready = false;

    bool setup(const std::vector<float> &signal, int coarse, int fine,
        int lock, float threshold)
    {
        if(!env.openStereo48k()) return false;
        alGenBuffers(1, &buf);
        alGenSources(1, &src);
        alGenEffects(1, &eff);
        alGenAuxiliaryEffectSlots(1, &slot);
        alGenFilters(1, &filt);
        if(alGetError() != AL_NO_ERROR) return false;

        alEffecti(eff, AL_EFFECT_TYPE, AL_EFFECT_PITCH_SHIFTER);
        alEffecti(eff, AL_PITCH_SHIFTER_COARSE_TUNE, coarse);
        alEffecti(eff, AL_PITCH_SHIFTER_FINE_TUNE, fine);
        alEffecti(eff, AL_PITCH_SHIFTER_PHASE_LOCK_SOFT, lock);
        alEffectf(eff, AL_PITCH_SHIFTER_TRANSIENT_THRESHOLD_SOFT, threshold);
        if(alGetError() != AL_NO_ERROR) return false;

        alAuxiliaryEffectSloti(slot, AL_EFFECTSLOT_EFFECT, eff);
        if(alGetError() != AL_NO_ERROR) return false;

        alFilteri(filt, AL_FILTER_TYPE, AL_FILTER_LOWPASS);
        alFilterf(filt, AL_LOWPASS_GAIN, 0.0f);
        alFilterf(filt, AL_LOWPASS_GAINHF, 1.0f);

        alBufferData(buf, AL_FORMAT_MONO_FLOAT32, signal.data(),
            static_cast<ALsizei>(signal.size() * sizeof(float)), 48000);
        alSourcei(src, AL_BUFFER, static_cast<ALint>(buf));
        alSourcei(src, AL_SOURCE_RELATIVE, AL_TRUE);
        alSource3f(src, AL_POSITION, 0.0f, 0.0f, 0.0f);
        alSourcei(src, AL_DIRECT_FILTER, static_cast<ALint>(filt));
        alSource3i(src, AL_AUXILIARY_SEND_FILTER, static_cast<ALint>(slot),
            0, AL_FILTER_NULL);
        alSourcePlay(src);
        if(alGetError() != AL_NO_ERROR) return false;
        ready = true;
        return true;
    }

    void applySettings(int coarse, int fine, int lock, float threshold)
    {
        alEffecti(eff, AL_PITCH_SHIFTER_COARSE_TUNE, coarse);
        alEffecti(eff, AL_PITCH_SHIFTER_FINE_TUNE, fine);
        alEffecti(eff, AL_PITCH_SHIFTER_PHASE_LOCK_SOFT, lock);
        alEffectf(eff, AL_PITCH_SHIFTER_TRANSIENT_THRESHOLD_SOFT, threshold);
        alAuxiliaryEffectSloti(slot, AL_EFFECTSLOT_EFFECT, eff);
    }

    void destroy()
    {
        if(src) alDeleteSources(1, &src);
        if(buf) alDeleteBuffers(1, &buf);
        if(slot) alDeleteAuxiliaryEffectSlots(1, &slot);
        if(eff) alDeleteEffects(1, &eff);
        if(filt) alDeleteFilters(1, &filt);
        src = buf = eff = slot = filt = 0;
    }

    ~PitchChain() { destroy(); }
};

/* Least-squares scalar gain per channel, then sample-wise complex... (real PCM)
 * comparison against the reference wet stream. Returns 1 on a failed check so
 * the calling case can propagate TASK_CHECK-style failure. */
int checkRenderMatch(const std::vector<float> &out, const std::vector<double> &wet,
    size_t N, size_t cmp0, size_t cmp1, const char *tag, double limit)
{
    double K[2] = {0.0, 0.0};
    for(int c = 0; c < 2; ++c)
    {
        double num = 0.0, den = 0.0;
        for(size_t n = cmp0; n < cmp1; ++n)
        {
            const double o = double(out[2 * n + c]);
            const double w = wet[n];
            num += o * w;
            den += w * w;
        }
        K[c] = (den > 1e-12) ? num / den : 0.0;
        std::fprintf(stderr, "RENDER_MATCH %s ch=%d gain=%.9g\n", tag, c, K[c]);
        TASK_CHECK(K[c] > 0.2 && K[c] < 2.0);
    }
    TASK_CHECK(std::abs(K[0] - K[1]) < 1e-3 * std::max(1.0, K[0]));

    double worst[2] = {0.0, 0.0};
    size_t worstN[2] = {0, 0};
    double rms[2] = {0.0, 0.0};
    /* Diagnostic stats pass (does not abort) so a mismatch can be located. */
    for(int c = 0; c < 2; ++c)
    {
        for(size_t n = cmp0; n < cmp1; ++n)
        {
            const double pred = K[c] * wet[n];
            const double d = std::abs(double(out[2 * n + c]) - pred);
            if(d > worst[c]) { worst[c] = d; worstN[c] = n; }
            rms[c] += d * d;
        }
        rms[c] /= double(cmp1 - cmp0);
        std::fprintf(stderr, "RENDER_STATS %s ch=%d worst=%.6g at n=%zu "
            "(section %s) rms=%.6g\n", tag, c, worst[c], worstN[c],
            worstN[c] < 9000 ? "harmonics" : (worstN[c] < 16000 ? "gliss" : "pulses"),
            std::sqrt(rms[c]));
        /* Print the neighbourhood of the worst sample. */
        for(long dn = -4; dn <= 4; ++dn)
        {
            const long nn = long(worstN[c]) + dn;
            if(nn < 0 || size_t(nn) >= N) continue;
            std::fprintf(stderr, "  n=%ld out=%.8g ref=%.8g wet=%.8g\n", nn,
                double(out[2 * nn + c]), K[c] * wet[size_t(nn)], wet[size_t(nn)]);
        }
    }

    /* Diagnostic integer-delay scan (informational; the schedule already fixes
     * alignment). Best shift must be 0, otherwise the reference timing is wrong. */
    for(int c = 0; c < 2; ++c)
    {
        int bestShift = 0; double bestErr = -1.0;
        for(int shift = -8; shift <= 8; ++shift)
        {
            double err = 0.0, cnt = 0.0;
            for(size_t n = cmp0; n < cmp1; ++n)
            {
                const long m = long(n) + shift;
                if(m < 0 || size_t(m) >= N) continue;
                err += std::abs(double(out[2 * n + c]) - K[c] * wet[size_t(m)]);
                cnt += 1.0;
            }
            err /= std::max(1.0, cnt);
            if(bestErr < 0.0 || err < bestErr) { bestErr = err; bestShift = shift; }
        }
        std::fprintf(stderr, "RENDER_DELAY %s ch=%d best_shift=%d mean_err=%.3g\n",
            tag, c, bestShift, bestErr);
        TASK_CHECK(bestShift == 0);
    }

    for(int c = 0; c < 2; ++c)
    {
        for(size_t n = cmp0; n < cmp1; ++n)
        {
            const double pred = K[c] * wet[n];
            const double d = std::abs(double(out[2 * n + c]) - pred);
            TASK_CHECK(d <= limit);
        }
        std::fprintf(stderr, "RENDER_MATCH %s ch=%d worst=%.6g at n=%zu "
            "(limit %.0e)\n", tag, c, worst[c], worstN[c], limit);
    }
    TASK_CHECK(worst[0] <= limit && worst[1] <= limit);
    return 0;
}

/* DFT peak frequency over a frame range of one channel (simple bin scan with
 * parabolic-free argmax over the requested Hz window). */
double dftPeakHz(const std::vector<float> &out, int channel, size_t n0, size_t n1,
    double fLo, double fHi, double sr)
{
    double bestF = fLo, bestMag = -1.0;
    for(double f = fLo; f <= fHi; f += 1.0)
    {
        double re = 0.0, im = 0.0;
        for(size_t n = n0; n < n1; ++n)
        {
            const double a = kTwoPi * f * double(n) / sr;
            const double s = double(out[2 * n + channel]);
            re += s * std::cos(a);
            im -= s * std::sin(a);
        }
        const double mag = std::hypot(re, im) / double(n1 - n0);
        if(mag > bestMag) { bestMag = mag; bestF = f; }
    }
    std::fprintf(stderr, "DFT_PEAK ch=%d f=%.2f mag=%.5g\n", channel, bestF, bestMag);
    return bestF;
}

int case_render_parameter_contract()
{
    LoopbackEnv env;
    TASK_CHECK(env.openStereo48k());

    ALuint eff = 0;
    alGenEffects(1, &eff);
    TASK_CHECK(alGetError() == AL_NO_ERROR);
    alEffecti(eff, AL_EFFECT_TYPE, AL_EFFECT_PITCH_SHIFTER);
    TASK_CHECK(alGetError() == AL_NO_ERROR);

    /* Enum names resolve to the mandated local values. */
    TASK_CHECK(alGetEnumValue("AL_PITCH_SHIFTER_PHASE_LOCK_SOFT") == 0x0003);
    TASK_CHECK(alGetEnumValue("AL_PITCH_SHIFTER_TRANSIENT_THRESHOLD_SOFT") == 0x0004);

    /* Defaults. */
    ALint iv = -1;
    ALfloat fv = -1.0f;
    alGetEffecti(eff, AL_PITCH_SHIFTER_PHASE_LOCK_SOFT, &iv);
    TASK_CHECK(alGetError() == AL_NO_ERROR);
    TASK_CHECK(iv == 0);
    alGetEffectiv(eff, AL_PITCH_SHIFTER_PHASE_LOCK_SOFT, &iv);
    TASK_CHECK(iv == 0);
    alGetEffectf(eff, AL_PITCH_SHIFTER_TRANSIENT_THRESHOLD_SOFT, &fv);
    TASK_CHECK(alGetError() == AL_NO_ERROR);
    TASK_CHECK(std::abs(fv - 0.5f) < 1e-7f);
    alGetEffectfv(eff, AL_PITCH_SHIFTER_TRANSIENT_THRESHOLD_SOFT, &fv);
    TASK_CHECK(std::abs(fv - 0.5f) < 1e-7f);

    /* Valid scalar and vector sets. */
    alEffecti(eff, AL_PITCH_SHIFTER_PHASE_LOCK_SOFT, 1);
    TASK_CHECK(alGetError() == AL_NO_ERROR);
    alGetEffecti(eff, AL_PITCH_SHIFTER_PHASE_LOCK_SOFT, &iv);
    TASK_CHECK(iv == 1);
    const ALint one = 1;
    alEffectiv(eff, AL_PITCH_SHIFTER_PHASE_LOCK_SOFT, &one);
    TASK_CHECK(alGetError() == AL_NO_ERROR);
    alGetEffectiv(eff, AL_PITCH_SHIFTER_PHASE_LOCK_SOFT, &iv);
    TASK_CHECK(iv == 1);

    alEffectf(eff, AL_PITCH_SHIFTER_TRANSIENT_THRESHOLD_SOFT, 0.75f);
    TASK_CHECK(alGetError() == AL_NO_ERROR);
    alGetEffectf(eff, AL_PITCH_SHIFTER_TRANSIENT_THRESHOLD_SOFT, &fv);
    TASK_CHECK(std::abs(fv - 0.75f) < 1e-7f);
    const ALfloat q = 1.25f;
    alEffectfv(eff, AL_PITCH_SHIFTER_TRANSIENT_THRESHOLD_SOFT, &q);
    alGetEffectfv(eff, AL_PITCH_SHIFTER_TRANSIENT_THRESHOLD_SOFT, &fv);
    TASK_CHECK(std::abs(fv - 1.25f) < 1e-7f);
    /* Boundary values are legal. */
    alEffectf(eff, AL_PITCH_SHIFTER_TRANSIENT_THRESHOLD_SOFT, 0.0f);
    TASK_CHECK(alGetError() == AL_NO_ERROR);
    alEffectf(eff, AL_PITCH_SHIFTER_TRANSIENT_THRESHOLD_SOFT, 2.0f);
    TASK_CHECK(alGetError() == AL_NO_ERROR);
    alEffectf(eff, AL_PITCH_SHIFTER_TRANSIENT_THRESHOLD_SOFT, 0.5f);

    /* Illegal integer values -> AL_INVALID_VALUE, last legal value retained. */
    alEffecti(eff, AL_PITCH_SHIFTER_PHASE_LOCK_SOFT, 2);
    TASK_CHECK(alGetError() == AL_INVALID_VALUE);
    alEffecti(eff, AL_PITCH_SHIFTER_PHASE_LOCK_SOFT, -1);
    TASK_CHECK(alGetError() == AL_INVALID_VALUE);
    alGetEffecti(eff, AL_PITCH_SHIFTER_PHASE_LOCK_SOFT, &iv);
    TASK_CHECK(iv == 1);

    /* Illegal float values (range and non-finite) -> AL_INVALID_VALUE. */
    alEffectf(eff, AL_PITCH_SHIFTER_TRANSIENT_THRESHOLD_SOFT, -0.1f);
    TASK_CHECK(alGetError() == AL_INVALID_VALUE);
    alEffectf(eff, AL_PITCH_SHIFTER_TRANSIENT_THRESHOLD_SOFT, 2.1f);
    TASK_CHECK(alGetError() == AL_INVALID_VALUE);
    alEffectf(eff, AL_PITCH_SHIFTER_TRANSIENT_THRESHOLD_SOFT,
        std::numeric_limits<float>::infinity());
    TASK_CHECK(alGetError() == AL_INVALID_VALUE);
    alEffectf(eff, AL_PITCH_SHIFTER_TRANSIENT_THRESHOLD_SOFT,
        std::numeric_limits<float>::quiet_NaN());
    TASK_CHECK(alGetError() == AL_INVALID_VALUE);
    alGetEffectf(eff, AL_PITCH_SHIFTER_TRANSIENT_THRESHOLD_SOFT, &fv);
    TASK_CHECK(std::abs(fv - 0.5f) < 1e-7f);

    /* Wrong type on the corresponding getter/setter family -> AL_INVALID_ENUM,
     * and the stored legal values stay unchanged. */
    alEffectf(eff, AL_PITCH_SHIFTER_PHASE_LOCK_SOFT, 1.0f);
    TASK_CHECK(alGetError() == AL_INVALID_ENUM);
    alEffectfv(eff, AL_PITCH_SHIFTER_PHASE_LOCK_SOFT, &q);
    TASK_CHECK(alGetError() == AL_INVALID_ENUM);
    alEffecti(eff, AL_PITCH_SHIFTER_TRANSIENT_THRESHOLD_SOFT, 1);
    TASK_CHECK(alGetError() == AL_INVALID_ENUM);
    alEffectiv(eff, AL_PITCH_SHIFTER_TRANSIENT_THRESHOLD_SOFT, &one);
    TASK_CHECK(alGetError() == AL_INVALID_ENUM);
    alGetEffecti(eff, AL_PITCH_SHIFTER_PHASE_LOCK_SOFT, &iv);
    TASK_CHECK(iv == 1);
    alGetEffectf(eff, AL_PITCH_SHIFTER_TRANSIENT_THRESHOLD_SOFT, &fv);
    TASK_CHECK(std::abs(fv - 0.5f) < 1e-7f);
    /* Getters with the wrong scalar type also report AL_INVALID_ENUM. */
    alGetEffectf(eff, AL_PITCH_SHIFTER_PHASE_LOCK_SOFT, &fv);
    TASK_CHECK(alGetError() == AL_INVALID_ENUM);
    alGetEffecti(eff, AL_PITCH_SHIFTER_TRANSIENT_THRESHOLD_SOFT, &iv);
    TASK_CHECK(alGetError() == AL_INVALID_ENUM);

    alDeleteEffects(1, &eff);
    return 0;
}

int case_render_pcm_reference()
{
    const size_t N = 24576;
    const int coarse = 7, fine = 0;
    const float threshold = 0.5f;
    const float ratioF = quantizedRatio(coarse, fine);
    const unsigned ratioI = static_cast<unsigned>(static_cast<int>(
        std::pow(2.0f, float(coarse * 100 + fine) / 1200.0f) * 65536.0f));

    std::vector<float> signal = makeRenderSignal(N);
    std::vector<float> out(N * 2, 0.0f);
    std::vector<float> outLegacy(N * 2, 0.0f);

    /* Legacy render first, in its own scope so its device/context are fully
     * closed before the phase-locked chain opens another loopback device. */
    {
        PitchChain legacy;
        TASK_CHECK(legacy.setup(signal, coarse, fine, 0 /* lock off */, threshold));
        renderFrames(legacy.env.dev, outLegacy, 0, N, nullptr, 0);
        TASK_CHECK(alcGetError(legacy.env.dev) == ALC_NO_ERROR);
    }
    {
        PitchChain chain;
        TASK_CHECK(chain.setup(signal, coarse, fine, 1 /* phase lock on */, threshold));
        renderFrames(chain.env.dev, out, 0, N, nullptr, 0);
        TASK_CHECK(alcGetError(chain.env.dev) == ALC_NO_ERROR);
        for(float x : out) TASK_CHECK(std::isfinite(x));
    }

    RefStftChain ref;
    ref.processChunk(signal.data(), N, true, ratioF, ratioI, threshold);
    TASK_CHECK(ref.wet.size() == N);

    const size_t cmp0 = 2048, cmp1 = N - 512;
    TASK_CHECK(checkRenderMatch(out, ref.wet, N, cmp0, cmp1, "lock-full", 3e-4) == 0);

    /* The rendered wet PCM carries the shifted non-integer harmonic: the
     * 220.7 Hz source partial maps near 220.7*ratio (~330.6 Hz). */
    const double peakF = dftPeakHz(out, 0, 1200, 8800, 280.0, 420.0, 48000.0);
    TASK_CHECK(std::abs(peakF - 220.7 * double(ratioF)) < 30.0);

    /* The phase-locked path must actually change the PCM versus the legacy
     * spectrum selection (same settings, lock off). */
    double crossDiff = 0.0;
    for(size_t n = cmp0; n < 12000; ++n)
        for(int c = 0; c < 2; ++c)
            crossDiff = std::max(crossDiff,
                std::abs(double(out[2 * n + c]) - double(outLegacy[2 * n + c])));
    std::fprintf(stderr, "RENDER_LOCK_VS_LEGACY max_diff=%.6g\n", crossDiff);
    TASK_CHECK(crossDiff > 5e-4);
    return 0;
}

int case_render_chunk_continuity()
{
    const size_t N = 24576;
    std::vector<float> signal = makeRenderSignal(N);
    const int sizes[] = {1, 7, 257, 1025};

    std::vector<float> outWhole(N * 2, 0.0f);
    std::vector<float> outChunk(N * 2, 0.0f);
    {
        PitchChain whole;
        TASK_CHECK(whole.setup(signal, 7, 0, 1, 0.5f));
        renderFrames(whole.env.dev, outWhole, 0, N, nullptr, 0);
        TASK_CHECK(alcGetError(whole.env.dev) == ALC_NO_ERROR);
    }
    {
        PitchChain chunked;
        TASK_CHECK(chunked.setup(signal, 7, 0, 1, 0.5f));
        renderFrames(chunked.env.dev, outChunk, 0, N, sizes, 4);
        TASK_CHECK(alcGetError(chunked.env.dev) == ALC_NO_ERROR);
    }

    double worst = 0.0;
    size_t worstN = 0; int worstC = 0;
    for(size_t n = 4096; n < N - 512; ++n)
    {
        for(int c = 0; c < 2; ++c)
        {
            const double d = std::abs(double(outWhole[2 * n + c])
                - double(outChunk[2 * n + c]));
            if(d > worst) { worst = d; worstN = n; worstC = c; }
            TASK_CHECK(d <= 2e-5);
        }
    }
    std::fprintf(stderr, "RENDER_CHUNK_CONTINUITY worst=%.6g at n=%zu ch=%d\n",
        worst, worstN, worstC);
    TASK_CHECK(worst <= 2e-5);
    return 0;
}

int case_render_switch_nonhop()
{
    const size_t N = 24576;
    const size_t switchFrame = 1000; /* 1000 mod 128 == 104: mid-hop boundary */
    TASK_CHECK(switchFrame % kH != 0);
    std::vector<float> signal = makeRenderSignal(N);
    const float ratioF = quantizedRatio(7, 0);
    const unsigned ratioI = static_cast<unsigned>(static_cast<int>(
        std::pow(2.0f, 700.0f / 1200.0f) * 65536.0f));
    const int sizes[] = {1, 7, 257, 1025};

    PitchChain chain;
    /* Start with the legacy spectrum path (phase lock off). */
    TASK_CHECK(chain.setup(signal, 7, 0, 0, 0.5f));
    std::vector<float> out(N * 2, 0.0f);
    renderFrames(chain.env.dev, out, 0, switchFrame, nullptr, 0);

    /* Re-assign the same effect to the same auxiliary slot at a non-hop point;
     * the new setting must latch at the next completed hop (hop 7 completes at
     * sample 1024) without clearing FIFO/accum or restarting the source. */
    chain.applySettings(7, 0, 1, 0.5f);
    renderFrames(chain.env.dev, out, switchFrame, N - switchFrame, sizes, 4);
    TASK_CHECK(alcGetError(chain.env.dev) == ALC_NO_ERROR);
    for(float x : out) TASK_CHECK(std::isfinite(x));

    /* Reference: legacy schedule for the first 1000 samples (hops 0..6), then
     * the fresh lock kernel from hop 7 onward with the shared OLA history. */
    RefStftChain ref;
    ref.processChunk(signal.data(), switchFrame, false, ratioF, ratioI, 0.5f);
    size_t off = switchFrame, idx = 0;
    while(off < N)
    {
        size_t count = std::min<size_t>(sizes[idx++ % 4], N - off);
        ref.processChunk(signal.data() + off, count, true, ratioF, ratioI, 0.5f);
        off += count;
    }
    TASK_CHECK(ref.wet.size() == N);

    const size_t cmp0 = 4096, cmp1 = N - 512;
    TASK_CHECK(checkRenderMatch(out, ref.wet, N, cmp0, cmp1, "switch-off-on", 3e-4) == 0);
    return 0;
}

} // namespace

const struct task_case task_cases[] = {
    {"spectral", "neighborhood_phase_and_complex_cancel", case_spectral_neighborhood_cancel},
    {"spectral", "reset_matches_fresh_object",             case_spectral_reset_equivalence},
    {"tracking", "moving_peak_one_to_one_inheritance",     case_tracking_peak_inheritance},
    {"tracking", "two_peaks_and_tie_break",                case_tracking_two_peaks_and_tie},
    {"tracking", "spectral_flux_reset",                    case_tracking_flux_reset},
    {"tracking", "silence_clear_and_rebirth",              case_tracking_silence_rebirth},
    {"render",   "parameter_get_set_enum_contract",        case_render_parameter_contract},
    {"render",   "pcm_phase_lock_reference",               case_render_pcm_reference},
    {"render",   "whole_vs_chunked_continuity",            case_render_chunk_continuity},
    {"render",   "switch_at_non_hop_boundary",             case_render_switch_nonhop},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
