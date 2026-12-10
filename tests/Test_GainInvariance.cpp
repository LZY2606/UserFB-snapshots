#include "doctest.h"
#include <Gist.h>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

//=============================================================
//=================== GAIN INVARIANCE ==========================
//=============================================================
// These tests check that features which describe the shape of the
// magnitude spectrum do not depend on the overall gain of the input
// signal. The reference values are taken at 0 dBFS (float samples in
// [-1, 1]); the same frame is then presented at a range of gains
// (from -60 dBFS up to full scale 32-bit integer PCM).

static std::vector<double> makeTestClip (int fs, int numSamples)
{
    // A small synthetic "voice-like" signal: a few harmonic partials with
    // slowly moving pitch plus a little broadband noise. It is deliberately
    // asymmetric (no mirror symmetry), which would expose sign or ordering
    // mistakes in the spectral computations.
    std::vector<double> x (numSamples, 0.0);

    uint64_t state = 881726454633215ULL;

    double phase = 0.0;

    for (int i = 0; i < numSamples; i++)
    {
        double t = (double)i / (double)fs;
        double f0 = 185.0 + 25.0 * sin (2.0 * M_PI * 3.1 * t);

        phase += 2.0 * M_PI * f0 / (double)fs;

        double v = 0.0;

        for (int k = 1; k <= 9; k++)
            v += sin (k * phase + 0.3 * k) / (double)k;

        // deterministic noise
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        double noise = ((state >> 11) * (1.0 / 9007199254740992.0)) * 2.0 - 1.0;

        x[i] = 0.27 * v + 0.01 * noise;
    }

    return x;
}

template <class T>
static void checkGainInvariance (double tolerance, double rolloffBinTolerance, const char* what)
{
    const int fs = 44100;
    const int frameSize = 1024;
    const int hop = 512;

    const std::vector<double> clip = makeTestClip (fs, 44100);

    // Input gains: -60 dBFS float, -40 dBFS float, unity, int16, int24 and
    // full scale int32.
    const double gains[] = { 1.0 / 1000.0, 1.0 / 100.0, 1.0,
                             32768.0, 8388608.0, 2147483648.0 };
    const int numGains = sizeof (gains) / sizeof (gains[0]);

    std::vector<T> frame (frameSize);

    // per-frame baseline values at unity gain
    struct Features
    {
        double centroid, crest, flatness, rolloff, kurtosis, mfcc1;
    };

    std::vector<Features> baseline;
    std::vector<float> asFloat (frameSize);

    for (size_t start = 0; start + frameSize <= clip.size(); start += hop)
    {
        for (int i = 0; i < frameSize; i++)
            asFloat[i] = (float)clip[start + i];

        Gist<float> g (frameSize, fs);
        g.processAudioFrame (asFloat);

        Features f;
        f.centroid = g.spectralCentroid();
        f.crest = g.spectralCrest();
        f.flatness = g.spectralFlatness();
        f.rolloff = g.spectralRolloff();
        f.kurtosis = g.spectralKurtosis();
        f.mfcc1 = g.getMelFrequencyCepstralCoefficients()[1];
        baseline.push_back (f);
    }

    for (int gi = 0; gi < numGains; gi++)
    {
        size_t frameIndex = 0;

        for (size_t start = 0; start + frameSize <= clip.size(); start += hop, frameIndex++)
        {
            for (int i = 0; i < frameSize; i++)
                frame[i] = (T)(clip[start + i] * gains[gi]);

            Gist<T> g (frameSize, fs);
            g.processAudioFrame (frame);

            double centroid = g.spectralCentroid();
            double crest = g.spectralCrest();
            double flatness = g.spectralFlatness();
            double rolloff = g.spectralRolloff();
            double kurtosis = g.spectralKurtosis();
            double mfcc1 = g.getMelFrequencyCepstralCoefficients()[1];

            // No feature may become NaN or infinite at any gain.
            REQUIRE (std::isfinite (centroid));
            REQUIRE (std::isfinite (crest));
            REQUIRE (std::isfinite (flatness));
            REQUIRE (std::isfinite (rolloff));
            REQUIRE (std::isfinite (kurtosis));
            REQUIRE (std::isfinite (mfcc1));

            const Features& b = baseline[frameIndex];

            CHECK (std::abs (centroid - b.centroid) <= tolerance * std::max (std::abs (b.centroid), 1e-9));
            CHECK (std::abs (crest - b.crest) <= tolerance * std::max (std::abs (b.crest), 1e-9));
            CHECK (std::abs (flatness - b.flatness) <= tolerance * std::max (std::abs (b.flatness), 1e-9));
            CHECK (std::abs (kurtosis - b.kurtosis) <= tolerance * (std::abs (b.kurtosis) + 3.0));
            CHECK (std::abs (mfcc1 - b.mfcc1) <= tolerance * std::max (std::abs (b.mfcc1), 1.0));

            // The rolloff is an index divided by the number of bins; allow a
            // difference of at most the requested number of bins.
            double rolloffBins = std::abs (rolloff - b.rolloff) * (double)(frameSize / 2);
            CHECK (rolloffBins <= rolloffBinTolerance + 1e-9);

            (void)what;
        }
    }
}

TEST_SUITE ("GainInvariance")
{
    TEST_CASE ("Float")
    {
        checkGainInvariance<float> (2e-3, 1.0, "Gist<float>");
    }

    TEST_CASE ("Double")
    {
        checkGainInvariance<double> (2e-3, 1.0, "Gist<double>");
    }
}
