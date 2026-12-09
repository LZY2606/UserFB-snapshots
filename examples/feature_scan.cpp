//=======================================================================
/** @file feature_scan.cpp
 *  @brief Runs the full per-frame feature set over a few synthetic clips
 *         at several input gains and reports summary values and CPU cost.
 *
 *  Usage: feature_scan [repeats]
 */
//=======================================================================
#include "Gist.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <vector>
#include <string>
#include <sys/resource.h>

static double cpuSeconds()
{
    struct rusage ru;
    getrusage (RUSAGE_SELF, &ru);
    return ru.ru_utime.tv_sec + ru.ru_utime.tv_usec * 1e-6 + ru.ru_stime.tv_sec + ru.ru_stime.tv_usec * 1e-6;
}

struct Rng
{
    uint64_t s;
    explicit Rng (uint64_t seed) : s (seed) {}
    double uniform() { s = s * 6364136223846793005ULL + 1442695040888963407ULL; return ((s >> 11) * (1.0 / 9007199254740992.0)); }
    double noise() { return 2.0 * uniform() - 1.0; }
};

static std::vector<double> makeClip (const std::string& kind, int fs, double seconds)
{
    const int n = (int) (fs * seconds);
    std::vector<double> x (n, 0.0);
    Rng rng (kind.size() * 7919 + 17);
    const double twoPi = 2.0 * M_PI;

    if (kind == "voice")
    {
        double phase = 0.0;
        for (int i = 0; i < n; i++)
        {
            double t = (double) i / fs;
            double f0 = 180.0 * (1.0 + 0.02 * sin (twoPi * 5.5 * t));
            phase += twoPi * f0 / fs;
            double v = 0.0;
            for (int k = 1; k <= 12; k++)
                v += sin (k * phase) / k;
            x[i] = 0.35 * v + 0.003 * rng.noise();
        }
    }
    else if (kind == "drums")
    {
        for (int i = 0; i < n; i++)
        {
            double t = (double) i / fs;
            double beat = fmod (t, 0.25);
            double env = exp (-beat * 30.0);
            x[i] = 0.6 * env * rng.noise() + 0.3 * sin (twoPi * 55.0 * t) * exp (-beat * 8.0);
        }
    }
    else // "pad"
    {
        const double freqs[5] = { 220.0, 221.3, 277.2, 329.6, 330.9 };
        double ph[5] = { 0, 0, 0, 0, 0 };
        for (int i = 0; i < n; i++)
        {
            double v = 0.0;
            for (int k = 0; k < 5; k++)
            {
                ph[k] += freqs[k] / fs;
                ph[k] -= floor (ph[k]);
                v += 2.0 * ph[k] - 1.0;
            }
            x[i] = 0.15 * v + 0.01 * rng.noise();
        }
    }
    return x;
}

struct Summary
{
    double centroid = 0, crest = 0, flatness = 0, rolloff = 0, kurtosis = 0, mfcc1 = 0, odf = 0;
    int frames = 0, nonFinite = 0;
};

static void accumulate (Summary& s, double v, double& slot)
{
    if (! std::isfinite (v))
        s.nonFinite++;
    else
        slot += v;
}

// runs the complete feature set on one frame; returns a checksum so nothing is optimised away
static double analyseFrame (Gist<float>& gist, Summary* s)
{
    double sink = 0.0;
    double rms = gist.rootMeanSquare();
    double peak = gist.peakEnergy();
    double zcr = gist.zeroCrossingRate();
    double centroid = gist.spectralCentroid();
    double crest = gist.spectralCrest();
    double flatness = gist.spectralFlatness();
    double rolloff = gist.spectralRolloff();
    double kurtosis = gist.spectralKurtosis();
    double ed = gist.energyDifference();
    double sd = gist.spectralDifference();
    double sdh = gist.spectralDifferenceHWR();
    double csd = gist.complexSpectralDifference();
    double hfc = gist.highFrequencyContent();
    const std::vector<float>& mfcc = gist.getMelFrequencyCepstralCoefficients();

    sink = rms + peak + zcr + centroid + crest + flatness + rolloff + kurtosis + ed + sd + sdh + csd + hfc + mfcc[1];

    if (s)
    {
        accumulate (*s, centroid, s->centroid);
        accumulate (*s, crest, s->crest);
        accumulate (*s, flatness, s->flatness);
        accumulate (*s, rolloff, s->rolloff);
        accumulate (*s, kurtosis, s->kurtosis);
        accumulate (*s, mfcc[1], s->mfcc1);
        accumulate (*s, csd / (hfc > 0 ? hfc : 1.0), s->odf);
        s->frames++;
    }
    return sink;
}

int main (int argc, char** argv)
{
    const int repeats = argc > 1 ? atoi (argv[1]) : 20;
    const int fs = 44100;
    const int frameSize = 1024;
    const int hop = 512;
    const char* clips[3] = { "voice", "drums", "pad" };
    const double gains[4] = { 0.01, 1.0, 32768.0, 2147483648.0 };
    const char* gainNames[4] = { "-40 dBFS float", "0 dBFS float", "int16 scale", "int32 scale" };

    std::printf ("%-6s %-15s %9s %9s %9s %9s %10s %9s %9s %5s\n", "clip", "gain", "centroid", "crest", "flatness", "rolloff", "kurtosis", "mfcc1", "csd/hfc", "nan");

    std::vector<float> frame (frameSize);
    for (const char* clip : clips)
    {
        std::vector<double> x = makeClip (clip, fs, 4.0);
        for (int g = 0; g < 4; g++)
        {
            Gist<float> gist (frameSize, fs);
            Summary s;
            for (size_t start = 0; start + frameSize <= x.size(); start += hop)
            {
                for (int i = 0; i < frameSize; i++)
                    frame[i] = (float) (x[start + i] * gains[g]);
                gist.processAudioFrame (frame);
                analyseFrame (gist, &s);
            }
            double n = s.frames > 0 ? s.frames : 1;
            std::printf ("%-6s %-15s %9.3f %9.3f %9.5f %9.5f %10.3f %9.3f %9.5f %5d\n", clip, gainNames[g],
                         s.centroid / n, s.crest / n, s.flatness / n, s.rolloff / n, s.kurtosis / n, s.mfcc1 / n, s.odf / n, s.nonFinite);
        }
    }

    // CPU cost of the full per-frame feature set
    std::vector<double> x = makeClip ("voice", fs, 4.0);
    Gist<float> gist (frameSize, fs);
    double sink = 0.0;
    long frames = 0;
    double t0 = cpuSeconds();
    for (int r = 0; r < repeats; r++)
    {
        for (size_t start = 0; start + frameSize <= x.size(); start += hop)
        {
            for (int i = 0; i < frameSize; i++)
                frame[i] = (float) x[start + i];
            gist.processAudioFrame (frame);
            sink += analyseFrame (gist, nullptr);
            frames++;
        }
    }
    double t1 = cpuSeconds();
    std::printf ("cpu per frame: %.2f us over %ld frames (checksum %.3g)\n", (t1 - t0) * 1e6 / frames, frames, sink);
    return 0;
}
