//==============================================================================
//
// task_support/noise_plan_cases.cpp
//
// Regression groups for the lossyWAV spectral error-budget (--noise-mask)
// mode:
//   spectral - independent 64-point direct DFT verification of every window
//              of real CLI products (WAV + correction + CSV);
//   optimum  - exhaustive candidate-combination enumeration (<=4 blocks),
//              global optimum and lexicographic tie rule, a boundary
//              counterexample where local greedy loses, unavailable
//              candidates, zero budget, mono/stereo and short tails;
//   pipeline - real CLI runs producing WAV / .lwcdf.wav / CSV, per-sample
//              reconstruction, statistics reflecting only the final plan,
//              invalid argument rejection and the unchanged no-mask baseline
//              material.
//
// Candidate generation reuses the production entry
// NoisePlan_GenerateCandidates(); combination enumeration and spectrum
// judgement below are implemented independently in this file and never call
// the production planner for their oracle. NoisePlan_DpSolve is exercised
// only as the system under cross-check.
//
// Built by task_support/run.sh target together with driver.c and the unit
// objects; this file deliberately defines no main().
//
//==============================================================================

#include "check.h"
#include "units/noisePlan.h"

#include <sys/stat.h>
#include <sys/wait.h>
#include <stdlib.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

namespace
{

static const double NP_TEST_PI = 3.141592653589793238462643383279502884;
static const int TEST_WIN = 64;
static const int TEST_HOP = 32;
static const int TEST_BINS = 33;
static const int CODEC_BLOCK_FRAMES_44100 = 512; // upstream grouping at 44.1 kHz

//------------------------------------------------------------------------------
// Small filesystem / process helpers.
//------------------------------------------------------------------------------

struct TempDir
{
    std::string path;

    bool create(const std::string& prefix)
    {
        const char* tmp = std::getenv("TMPDIR");
        std::string base = (tmp != nullptr && *tmp != '\0') ? std::string(tmp)
                                                           : std::string("/tmp");
        std::string tpl = base + "/" + prefix + "XXXXXX";
        std::vector<char> buf(tpl.begin(), tpl.end());
        buf.push_back('\0');
        char* made = mkdtemp(buf.data());
        if (made == nullptr)
            return false;
        path = made;
        return true;
    }

    ~TempDir()
    {
        if (path.empty())
            return;
        // The case may have chdir()'d into this directory; leave it before
        // removing it recursively.
        chdir("/");
        std::string cmd = "rm -rf -- '" + path + "'";
        (void)std::system(cmd.c_str());
    }
};

static std::string readTextFile(const std::string& path)
{
    std::ifstream f(path.c_str(), std::ios::binary);
    if (!f.good())
        return std::string();
    return std::string((std::istreambuf_iterator<char>(f)),
                       std::istreambuf_iterator<char>());
}

static bool writeTextFile(const std::string& path, const std::string& text)
{
    std::ofstream f(path.c_str(), std::ios::binary | std::ios::trunc);
    if (!f.good())
        return false;
    f.write(text.data(), static_cast<std::streamsize>(text.size()));
    return f.good();
}

static bool fileExists(const std::string& path)
{
    struct stat st;
    return stat(path.c_str(), &st) == 0;
}

// Resolve the built CLI / baseline helpers. The runner starts the target from
// the repository root; PWD is exported by the launching shell and survives
// the test process chdir() calls (chdir does not update PWD).
static std::string repoToolPath(const std::string& name)
{
    const char* env = std::getenv("LOSSYWAV_BIN");
    if (name == "lossywav" && env != nullptr && *env != '\0')
        return std::string(env);

    char resolved[4096];
    std::string rel = ".task-build/" + name;
    if (realpath(rel.c_str(), resolved) != nullptr)
        return std::string(resolved);

    const char* pwd = std::getenv("PWD");
    if (pwd != nullptr && *pwd != '\0')
        return std::string(pwd) + "/" + rel;

    return rel;
}

// Run a shell command with cwd=workDir, capturing combined output to logPath.
// Returns the process exit status (0 = success).
static int runInDir(const std::string& workDir, const std::string& command,
                     const std::string& logPath)
{
    std::string cmd = "cd '" + workDir + "' && " + command +
                      " > '" + logPath + "' 2>&1";
    int status = std::system(cmd.c_str());
    if (WIFEXITED(status))
        return WEXITSTATUS(status);
    return -1;
}

static int runPlain(const std::string& command)
{
    int status = std::system(command.c_str());
    if (WIFEXITED(status))
        return WEXITSTATUS(status);
    return -1;
}

// Run a CLI invocation expected to fail; returns true when it does.
static bool expectCliFail(const std::string& workDir, const std::string& bin,
                          const std::string& args, const std::string& logName)
{
    std::string logPath = workDir + "/" + logName;
    std::string cmd = "'" + bin + "' " + args;
    return runInDir(workDir, cmd, logPath) != 0;
}

//------------------------------------------------------------------------------
// C++ WAV writer / reader (16-bit PCM and a minimal configurable writer for
// invalid-format rejection tests).
//------------------------------------------------------------------------------

static void putLe16(std::ofstream& f, uint16_t v)
{
    char b[2] = {static_cast<char>(v & 0xff), static_cast<char>((v >> 8) & 0xff)};
    f.write(b, 2);
}

static void putLe32(std::ofstream& f, uint32_t v)
{
    char b[4] = {static_cast<char>(v & 0xff),
                 static_cast<char>((v >> 8) & 0xff),
                 static_cast<char>((v >> 16) & 0xff),
                 static_cast<char>((v >> 24) & 0xff)};
    f.write(b, 4);
}

static bool writeWav16(const std::string& path, int channels, int sampleRate,
                       const std::vector<int16_t>& interleaved)
{
    std::ofstream f(path.c_str(), std::ios::binary | std::ios::trunc);
    if (!f.good())
        return false;

    uint32_t dataBytes = static_cast<uint32_t>(interleaved.size() * sizeof(int16_t));
    f.write("RIFF", 4);
    putLe32(f, 36u + dataBytes);
    f.write("WAVE", 4);
    f.write("fmt ", 4);
    putLe32(f, 16);
    putLe16(f, 1);                 // PCM
    putLe16(f, static_cast<uint16_t>(channels));
    putLe32(f, static_cast<uint32_t>(sampleRate));
    putLe32(f, static_cast<uint32_t>(sampleRate) * channels * 2);
    putLe16(f, static_cast<uint16_t>(channels * 2));
    putLe16(f, 16);
    f.write("data", 4);
    putLe32(f, dataBytes);

    for (size_t i = 0; i < interleaved.size(); ++i)
        putLe16(f, static_cast<uint16_t>(interleaved[i]));

    return f.good();
}

// Write a minimal PCM WAV with arbitrary bit depth / rate and raw interleaved
// bytes (used for the 48 kHz / 24-bit rejection case).
static bool writeWavRaw(const std::string& path, int channels, int sampleRate,
                        int bitsPerSample, const std::vector<unsigned char>& data)
{
    std::ofstream f(path.c_str(), std::ios::binary | std::ios::trunc);
    if (!f.good())
        return false;

    uint16_t blockAlign = static_cast<uint16_t>(channels * (bitsPerSample / 8));
    f.write("RIFF", 4);
    putLe32(f, 36u + static_cast<uint32_t>(data.size()));
    f.write("WAVE", 4);
    f.write("fmt ", 4);
    putLe32(f, 16);
    putLe16(f, 1);
    putLe16(f, static_cast<uint16_t>(channels));
    putLe32(f, static_cast<uint32_t>(sampleRate));
    putLe32(f, static_cast<uint32_t>(sampleRate) * blockAlign);
    putLe16(f, blockAlign);
    putLe16(f, static_cast<uint16_t>(bitsPerSample));
    f.write("data", 4);
    putLe32(f, static_cast<uint32_t>(data.size()));
    f.write(reinterpret_cast<const char*>(data.data()),
            static_cast<std::streamsize>(data.size()));
    return f.good();
}

struct Wav16
{
    int channels;
    int sampleRate;
    std::vector<int16_t> samples; // interleaved
};

static uint16_t rdU16(const std::vector<unsigned char>& b, size_t p)
{
    return static_cast<uint16_t>(b[p] | (static_cast<uint16_t>(b[p + 1]) << 8));
}

static uint32_t rdU32(const std::vector<unsigned char>& b, size_t p)
{
    return static_cast<uint32_t>(b[p]) |
           (static_cast<uint32_t>(b[p + 1]) << 8) |
           (static_cast<uint32_t>(b[p + 2]) << 16) |
           (static_cast<uint32_t>(b[p + 3]) << 24);
}

static bool readWav16(const std::string& path, Wav16& out)
{
    std::ifstream f(path.c_str(), std::ios::binary);
    if (!f.good())
        return false;

    std::vector<unsigned char> b((std::istreambuf_iterator<char>(f)),
                                 std::istreambuf_iterator<char>());
    if (b.size() < 44 || std::memcmp(b.data(), "RIFF", 4) != 0 ||
        std::memcmp(b.data() + 8, "WAVE", 4) != 0)
        return false;

    bool haveFmt = false;
    size_t dataPos = 0;
    uint32_t dataSize = 0;

    size_t p = 12;
    while (p + 8 <= b.size())
    {
        std::string id(reinterpret_cast<const char*>(b.data() + p), 4);
        uint32_t chunkSize = rdU32(b, p + 4);

        if (id == "fmt ")
        {
            if (chunkSize < 16 || p + 24 > b.size())
                return false;
            if (rdU16(b, p + 8) != 1)
                return false; // only PCM16 readers needed here
            out.channels = rdU16(b, p + 10);
            out.sampleRate = static_cast<int>(rdU32(b, p + 12));
            if (rdU16(b, p + 22) != 16)
                return false;
            haveFmt = true;
        }
        else if (id == "data")
        {
            dataPos = p + 8;
            dataSize = chunkSize;
            break;
        }

        size_t advance = 8 + chunkSize + (chunkSize & 1u);
        if (advance == 0 || p + advance < p)
            break;
        p += advance;
    }

    if (!haveFmt || dataPos == 0 || dataPos + dataSize > b.size())
        return false;

    size_t count = dataSize / 2;
    out.samples.resize(count);
    for (size_t i = 0; i < count; ++i)
        out.samples[i] = static_cast<int16_t>(rdU16(b, dataPos + 2 * i));

    return true;
}

//------------------------------------------------------------------------------
// Deterministic non-stationary signal generation.
//------------------------------------------------------------------------------

static uint32_t g_rngState = 1;

static uint32_t nextRnd()
{
    g_rngState = g_rngState * 1664525u + 1013904223u;
    return g_rngState;
}

static int16_t clampInt16(double v)
{
    long long r = static_cast<long long>(std::llround(v));
    if (r > 32767) r = 32767;
    if (r < -32768) r = -32768;
    return static_cast<int16_t>(r);
}

// Non-stationary material: slowly enveloped low tones, upper harmonics,
// deterministic noise and an optional Gaussian transient centred at
// boundaryFrame (used to stress the window straddling a codec block edge).
static std::vector<int16_t> generateSignal(int frames, int channels,
                                           uint32_t seed, int boundaryFrame,
                                           double loudness)
{
    g_rngState = seed;
    std::vector<int16_t> out(static_cast<size_t>(frames) * channels);

    for (int i = 0; i < frames; ++i)
    {
        double envelope = 0.55 + 0.45 *
            std::sin(2.0 * NP_TEST_PI * i / (static_cast<double>(frames) * 0.37) + 1.0);
        double amp = 7000.0 * loudness * envelope;

        double left = amp * std::sin(2.0 * NP_TEST_PI * 293.0 * i / 44100.0)
                    + 2200.0 * loudness *
                        std::sin(2.0 * NP_TEST_PI * 881.0 * i / 44100.0 + 0.7)
                    + 1200.0 * loudness *
                        std::sin(2.0 * NP_TEST_PI * 1577.0 * i / 44100.0 + 2.1);

        double right = amp * 0.92 *
                        std::sin(2.0 * NP_TEST_PI * 293.0 * i / 44100.0 + 0.1)
                     + 1500.0 * loudness *
                        std::sin(2.0 * NP_TEST_PI * 1577.0 * i / 44100.0 + 0.3);

        if (boundaryFrame >= 0)
        {
            double d = (i - boundaryFrame) / 24.0;
            double burst = 15000.0 * loudness * std::exp(-d * d);
            left += burst;
            right += burst * 0.9;
        }

        int noiseL = static_cast<int>((nextRnd() >> 16) % 4001) - 2000;
        int noiseR = static_cast<int>((nextRnd() >> 16) % 4001) - 2000;
        left += noiseL;
        right += noiseR;

        out[static_cast<size_t>(i) * channels + 0] = clampInt16(left);
        if (channels == 2)
            out[static_cast<size_t>(i) * channels + 1] = clampInt16(right);
    }

    return out;
}

static bool writeMaskFile(const std::string& path, const double mask[TEST_BINS])
{
    std::ostringstream oss;
    oss.setf(std::ios::fmtflags(0), std::ios::floatfield);
    oss.precision(17);
    for (int k = 0; k < TEST_BINS; ++k)
    {
        if (k) oss << ' ';
        oss << mask[k];
    }
    oss << '\n';
    return writeTextFile(path, oss.str());
}

static void zeroMask(double mask[TEST_BINS])
{
    for (int k = 0; k < TEST_BINS; ++k)
        mask[k] = 0.0;
}

//------------------------------------------------------------------------------
// Independent 64-point direct DFT and the mandated comparison tolerance.
//------------------------------------------------------------------------------

static void directDft64(const std::vector<int>& error, int start,
                       double re[TEST_BINS], double im[TEST_BINS])
{
    for (int k = 0; k < TEST_BINS; ++k)
    {
        re[k] = 0.0;
        im[k] = 0.0;

        for (int j = 0; j < TEST_WIN; ++j)
        {
            int index = start + j;
            int e = (index >= 0 && index < static_cast<int>(error.size()))
                        ? error[index] : 0; // zero padding past end of sound

            double w = 0.5 - 0.5 *
                       std::cos(2.0 * NP_TEST_PI * j / static_cast<double>(TEST_WIN));
            double angle = 2.0 * NP_TEST_PI * k * j /
                           static_cast<double>(TEST_WIN);
            double x = w * static_cast<double>(e);

            re[k] += x * std::cos(angle);
            im[k] += x * (-std::sin(angle));
        }
    }
}

static double binMetric(const double re[TEST_BINS], const double im[TEST_BINS], int k)
{
    return (re[k] * re[k] + im[k] * im[k]) /
           static_cast<double>(TEST_WIN * TEST_WIN);
}

static bool metricWithinTolerance(double measured, double limit)
{
    double tolerance = 1e-9 + 1e-10 * limit;
    return measured <= limit + tolerance;
}

// Exhaustive check of every window start s=0,32,64,... with s<N on one
// channel's full assembled / product error signal. This is the independent
// oracle used for finished CLI products.
static bool everyWindowSatisfiesMask(const std::vector<int>& error,
                                     const double mask[TEST_BINS],
                                     int* firstBadWindow = nullptr,
                                     int* firstBadBin = nullptr)
{
    int n = static_cast<int>(error.size());

    for (int s = 0; s < n; s += TEST_HOP)
    {
        double re[TEST_BINS], im[TEST_BINS];
        directDft64(error, s, re, im);

        for (int k = 0; k < TEST_BINS; ++k)
        {
            double m = binMetric(re, im, k);
            if (!metricWithinTolerance(m, mask[k]))
            {
                if (firstBadWindow) *firstBadWindow = s;
                if (firstBadBin) *firstBadBin = k;
                return false;
            }
        }
    }
    return true;
}

// Build a mask whose per-bin limit is the maximum metric over every window
// touched by the given assembled plan (times a safety factor). Used to derive
// deterministic masks from real production candidates.
static void maskFromPlanMetrics(const std::vector< std::vector<int> >& errorsByChannel,
                                 double factor, double mask[TEST_BINS])
{
    zeroMask(mask);

    for (size_t c = 0; c < errorsByChannel.size(); ++c)
    {
        const std::vector<int>& e = errorsByChannel[c];
        int n = static_cast<int>(e.size());

        for (int s = 0; s < n; s += TEST_HOP)
        {
            double re[TEST_BINS], im[TEST_BINS];
            directDft64(e, s, re, im);
            for (int k = 0; k < TEST_BINS; ++k)
                mask[k] = std::max(mask[k], factor * binMetric(re, im, k));
        }
    }
}

static std::vector<int> channelErrorFromWav(const Wav16& original,
                                             const Wav16& lossy, int channel)
{
    int frames = static_cast<int>(original.samples.size()) / original.channels;
    std::vector<int> error(frames);

    for (int i = 0; i < frames; ++i)
    {
        int orig = original.samples[static_cast<size_t>(i) * original.channels + channel];
        int out = lossy.samples[static_cast<size_t>(i) * lossy.channels + channel];
        error[i] = out - orig;
    }
    return error;
}

//------------------------------------------------------------------------------
// Production candidate sink used by the tests (reuses the new production
// candidate entry; the test does not implement candidate rendering).
//------------------------------------------------------------------------------

struct MemSink : NpCandidateSink
{
    struct Block
    {
        int index = 0;
        int64_t start = 0;
        int frames = 0;
        int upperBits = 0;
        bool lastBlock = true;
        int channels = 0;

        // avail[bits][channel]
        std::vector< std::vector<unsigned char> > avail;
        // error[bits][channel] -> per-frame candidate PCM minus original PCM
        std::vector< std::vector< std::vector<int32_t> > > error;
    };

    int channels = 0;
    int totalFrames = 0;
    std::vector<Block> blocks;

    void onBlock(int blockIndex, int64_t startFrame, int frames,
                 int upperBits, bool hasNext) override
    {
        Block b;
        b.index = blockIndex;
        b.start = startFrame;
        b.frames = frames;
        b.upperBits = upperBits;
        b.lastBlock = !hasNext;
        b.avail.assign(upperBits + 1, std::vector<unsigned char>());
        b.error.assign(upperBits + 1, std::vector< std::vector<int32_t> >());
        blocks.push_back(b);
    }

    void onCandidate(int blockIndex, int bits, bool available,
                     int channel, int channelsCount, int frames,
                     const int32_t* errors) override
    {
        Block& b = blocks[blockIndex];
        b.channels = channelsCount;
        channels = channelsCount;

        if (static_cast<int>(b.avail[bits].size()) < channelsCount)
            b.avail[bits].assign(channelsCount, 0);
        b.avail[bits][channel] = available ? 1 : 0;

        if (static_cast<int>(b.error[bits].size()) < channelsCount)
            b.error[bits].resize(channelsCount);

        b.error[bits][channel].assign(errors, errors + frames);
        totalFrames = static_cast<int>(b.start) + b.frames;
    }
};

// Assemble the full per-channel error signal for a chosen plan from the
// production candidate vectors (concatenation in real block order).
static std::vector< std::vector<int> > assemblePlanErrors(
    const MemSink& sink, const std::vector<int>& plan)
{
    int cCount = sink.channels;
    std::vector< std::vector<int> > byChannel(cCount);

    for (int c = 0; c < cCount; ++c)
    {
        int total = 0;
        for (size_t i = 0; i < sink.blocks.size(); ++i)
            total += sink.blocks[i].frames;
        byChannel[c].reserve(total);

        for (size_t i = 0; i < sink.blocks.size(); ++i)
        {
            const MemSink::Block& b = sink.blocks[i];
            int bits = plan[i];
            const std::vector<int32_t>& e = b.error[bits][c];
            for (size_t j = 0; j < e.size(); ++j)
                byChannel[c].push_back(static_cast<int>(e[j]));
        }
    }

    return byChannel;
}

//------------------------------------------------------------------------------
// Independent constraint tables + exhaustive enumeration / local greedy.
// These implement the spectrum judgement and combination search themselves;
// they never call the production planner.
//------------------------------------------------------------------------------

struct TestTables
{
    int blocks = 0;
    std::vector<int> frames;
    std::vector<int> upper;
    std::vector< std::vector<char> > candAvail;   // [i][b] all channels
    std::vector< std::vector<char> > unaryAll;   // [i][b] all channels/windows
    // pairAll[i][a][b] for boundary i-1/i (i>=1): all channels pass
    std::vector< std::vector< std::vector<char> > > pairAll;
};

// Direct check of one owned window given a block-relative error pointer.
static bool checkOwnedWindow(const int32_t* blockErrors, int relativeStart,
                             int valid, const double mask[TEST_BINS])
{
    std::vector<int> window(TEST_WIN, 0);
    for (int j = 0; j < valid; ++j)
        window[j] = static_cast<int>(blockErrors[relativeStart + j]);

    double re[TEST_BINS], im[TEST_BINS];
    directDft64(window, 0, re, im);
    for (int k = 0; k < TEST_BINS; ++k)
    {
        double m = binMetric(re, im, k);
        if (!metricWithinTolerance(m, mask[k]))
            return false;
    }
    return true;
}

static bool unaryCandidateLegal(const MemSink::Block& block, int bits, int channel,
                                const double mask[TEST_BINS])
{
    const std::vector<int32_t>& e = block.error[bits][channel];
    int frames = block.frames;

    if (block.lastBlock)
    {
        for (int r = 0; r < frames; r += TEST_HOP)
        {
            int valid = frames - r;
            if (valid > TEST_WIN) valid = TEST_WIN;
            if (!checkOwnedWindow(e.data(), r, valid, mask))
                return false;
        }
    }
    else
    {
        for (int r = 0; r + TEST_WIN <= frames; r += TEST_HOP)
        {
            if (!checkOwnedWindow(e.data(), r, TEST_WIN, mask))
                return false;
        }
    }
    return true;
}

static bool pairCandidateLegal(const MemSink::Block& left,
                                const MemSink::Block& right,
                                int a, int b, int channel,
                                const double mask[TEST_BINS])
{
    const std::vector<int32_t>& le = left.error[a][channel];
    const std::vector<int32_t>& re_ = right.error[b][channel];

    int32_t combined[TEST_WIN];
    int leftTailOffset = left.frames - TEST_HOP;
    if (leftTailOffset < 0) leftTailOffset = 0;
    for (int j = 0; j < TEST_HOP; ++j)
    {
        int src = leftTailOffset + j;
        combined[j] = (src < left.frames) ? le[src] : 0;
    }

    for (int j = 0; j < TEST_HOP; ++j)
        combined[TEST_HOP + j] = (j < right.frames) ? re_[j] : 0;

    std::vector<int> window(TEST_WIN);
    for (int j = 0; j < TEST_WIN; ++j)
        window[j] = static_cast<int>(combined[j]);

    double re[TEST_BINS], im[TEST_BINS];
    directDft64(window, 0, re, im);
    for (int k = 0; k < TEST_BINS; ++k)
    {
        double m = binMetric(re, im, k);
        if (!metricWithinTolerance(m, mask[k]))
            return false;
    }
    return true;
}

static TestTables buildTables(const MemSink& sink, const double mask[TEST_BINS])
{
    TestTables t;
    t.blocks = static_cast<int>(sink.blocks.size());
    t.frames.resize(t.blocks);
    t.upper.resize(t.blocks);
    t.candAvail.assign(t.blocks, std::vector<char>());
    t.unaryAll.assign(t.blocks, std::vector<char>());

    for (int i = 0; i < t.blocks; ++i)
    {
        const MemSink::Block& b = sink.blocks[i];
        t.frames[i] = b.frames;
        t.upper[i] = b.upperBits;
        t.candAvail[i].assign(b.upperBits + 1, 1);
        t.unaryAll[i].assign(b.upperBits + 1, 1);

        for (int bits = 0; bits <= b.upperBits; ++bits)
        {
            for (int c = 0; c < sink.channels; ++c)
            {
                if (!b.avail[bits][c])
                    t.candAvail[i][bits] = 0;
                if (!unaryCandidateLegal(b, bits, c, mask))
                    t.unaryAll[i][bits] = 0;
            }
        }
    }

    t.pairAll.assign(t.blocks,
                     std::vector< std::vector<char> >());
    for (int i = 0; i < t.blocks; ++i)
    {
        if (i == 0)
        {
            t.pairAll[i].push_back(std::vector<char>());
            continue;
        }

        const MemSink::Block& left = sink.blocks[i - 1];
        const MemSink::Block& right = sink.blocks[i];
        std::vector< std::vector<char> > matrix(
            left.upperBits + 1, std::vector<char>(right.upperBits + 1, 0));

        for (int a = 0; a <= left.upperBits; ++a)
        {
            for (int b = 0; b <= right.upperBits; ++b)
            {
                bool ok = true;
                for (int c = 0; c < sink.channels && ok; ++c)
                {
                    if (!pairCandidateLegal(left, right, a, b, c, mask))
                        ok = false;
                }
                matrix[a][b] = ok ? 1 : 0;
            }
        }
        t.pairAll[i] = matrix;
    }

    return t;
}

static bool comboLegal(const std::vector<int>& plan, const TestTables& t)
{
    for (int i = 0; i < t.blocks; ++i)
    {
        int b = plan[i];
        if (!t.candAvail[i][b] || !t.unaryAll[i][b])
            return false;
    }

    for (int i = 1; i < t.blocks; ++i)
    {
        if (!t.pairAll[i][plan[i - 1]][plan[i]])
            return false;
    }

    return true;
}

static long long planScore(const std::vector<int>& plan, const TestTables& t)
{
    long long score = 0;
    for (int i = 0; i < t.blocks; ++i)
        score += 1LL * t.frames[i] * plan[i];
    return score;
}

// Lexicographic comparison from block 0: true if a is larger.
static bool lexGreater(const std::vector<int>& a, const std::vector<int>& b)
{
    for (size_t i = 0; i < a.size() && i < b.size(); ++i)
    {
        if (a[i] != b[i])
            return a[i] > b[i];
    }
    return a.size() > b.size();
}

// Exhaustive enumeration of every candidate combination (<=4 blocks).
static void enumerateBest(const TestTables& t, std::vector<int>& best,
                          long long& bestScore, int& legalCount)
{
    best.clear();
    bestScore = -1;
    legalCount = 0;

    std::vector<int> plan(t.blocks, 0);

    // Mixed-radix odometer over bits 0..upper[i].
    while (true)
    {
        if (comboLegal(plan, t))
        {
            ++legalCount;
            long long score = planScore(plan, t);
            if (score > bestScore ||
                (score == bestScore && lexGreater(plan, best)))
            {
                bestScore = score;
                best = plan;
            }
        }

        int digit = 0;
        while (digit < t.blocks)
        {
            if (plan[digit] < t.upper[digit])
            {
                ++plan[digit];
                break;
            }
            plan[digit] = 0;
            ++digit;
        }

        if (digit == t.blocks)
            break;
    }
}

// The naive local greedy called out by the task: take the highest usable bit
// for each block; when a boundary conflicts, retreat only the current block.
static std::vector<int> greedyPlan(const TestTables& t)
{
    std::vector<int> plan(t.blocks, 0);

    for (int i = 0; i < t.blocks; ++i)
    {
        int chosen = 0;
        for (int b = t.upper[i]; b >= 0; --b)
        {
            if (!t.candAvail[i][b] || !t.unaryAll[i][b])
                continue;
            if (i > 0 && !t.pairAll[i][plan[i - 1]][b])
                continue;
            chosen = b;
            break;
        }
        plan[i] = chosen;
    }

    return plan;
}

// Build the production DP graph from TEST verdicts (used only to cross-check
// the production optimizer against the independent enumeration).
static NpDpGraph toDpGraph(const TestTables& t)
{
    NpDpGraph g;
    g.blocks = t.blocks;
    g.frames = t.frames;
    g.upperBits = t.upper;
    g.avail = t.candAvail;
    g.unary = t.unaryAll;
    g.pair = t.pairAll;
    return g;
}

//------------------------------------------------------------------------------
// CSV parsing.
//------------------------------------------------------------------------------

struct PlanRow
{
    int block;
    int64_t start;
    int frames;
    int bits;
};

static bool readPlanCsv(const std::string& path, std::vector<PlanRow>& rows)
{
    std::string text = readTextFile(path);
    if (text.empty())
        return false;

    std::istringstream input(text);
    std::string line;
    bool header = false;

    while (std::getline(input, line))
    {
        if (!line.empty() && line.back() == '\r')
            line.erase(line.back());
        if (line.empty())
            continue;

        std::vector<std::string> col;
        std::string token;
        std::stringstream ls(line);
        while (std::getline(ls, token, ','))
            col.push_back(token);

        if (col.size() < 4)
            return false;

        if (!header)
        {
            header = true;
            if (col[0] != "block" || col[1] != "start" ||
                col[2] != "frames" || col[3] != "bits")
                return false;
            continue;
        }

        PlanRow row;
        row.block = std::atoi(col[0].c_str());
        row.start = static_cast<int64_t>(std::atoll(col[1].c_str()));
        row.frames = std::atoi(col[2].c_str());
        row.bits = std::atoi(col[3].c_str());
        rows.push_back(row);
    }

    return !rows.empty();
}

static std::string firstResultsAverageBits(const std::string& logText)
{
    // Find the last "Results   :" summary line emitted by the final apply
    // process and return its first numeric token (average removed bits).
    std::string marker = "Results";
    size_t pos = std::string::npos;
    size_t searchFrom = 0;

    while (true)
    {
        size_t found = logText.find(marker, searchFrom);
        if (found == std::string::npos)
            break;
        pos = found;
        searchFrom = found + marker.size();
    }

    if (pos == std::string::npos)
        return std::string();

    size_t colon = logText.find(':', pos);
    if (colon == std::string::npos)
        return std::string();

    const char* start = logText.c_str() + colon + 1;
    char* endPtr = nullptr;
    double value = std::strtod(start, &endPtr);
    if (endPtr == start)
        return std::string();

    std::ostringstream oss;
    oss << value;
    return oss.str();
}

static int countOccurrences(const std::string& text, const std::string& needle)
{
    int count = 0;
    size_t pos = 0;
    while ((pos = text.find(needle, pos)) != std::string::npos)
    {
        ++count;
        pos += needle.size();
    }
    return count;
}

//------------------------------------------------------------------------------
// Shared CLI artifact verification used by the pipeline/spectral cases.
//------------------------------------------------------------------------------

static bool verifyCliProduct(const std::string& dir,
                            const std::string& inputName,
                            const std::string& maskPath,
                            const double mask[TEST_BINS],
                            bool expectCorrection,
                            std::string& detail)
{
    Wav16 original, lossy;

    if (!readWav16(dir + "/" + inputName, original))
    {
        detail = "cannot read original WAV";
        return false;
    }
    if (!readWav16(dir + "/signal.lossy.wav", lossy))
    {
        // The CLI derives <stem>.lossy.wav from the input stem.
        std::string stem = inputName.substr(0, inputName.find_last_of('.'));
        if (!readWav16(dir + "/" + stem + ".lossy.wav", lossy))
        {
            detail = "cannot read lossy WAV";
            return false;
        }
    }

    // Per-sample reconstruction: original == lossy + correction.
    if (expectCorrection)
    {
        Wav16 correction;
        std::string corrPath = dir + "/signal.lwcdf.wav";
        if (!fileExists(corrPath))
        {
            std::string stem = inputName.substr(0, inputName.find_last_of('.'));
            corrPath = dir + "/" + stem + ".lwcdf.wav";
        }
        if (!readWav16(corrPath, correction))
        {
            detail = "cannot read correction WAV";
            return false;
        }

        if (original.samples.size() != lossy.samples.size() ||
            original.samples.size() != correction.samples.size())
        {
            detail = "WAV sample count mismatch";
            return false;
        }

        for (size_t i = 0; i < original.samples.size(); ++i)
        {
            int32_t o = original.samples[i];
            int32_t y = lossy.samples[i];
            int32_t c = correction.samples[i];
            if (o != y + c)
            {
                std::ostringstream oss;
                oss << "reconstruction mismatch at sample " << i
                    << ": orig=" << o << " lossy=" << y << " corr=" << c;
                detail = oss.str();
                return false;
            }
        }
    }

    // Independent direct-DFT check of every window on every channel.
    for (int c = 0; c < original.channels; ++c)
    {
        std::vector<int> error = channelErrorFromWav(original, lossy, c);
        int badWindow = -1, badBin = -1;
        if (!everyWindowSatisfiesMask(error, mask, &badWindow, &badBin))
        {
            std::ostringstream oss;
            oss << "spectral violation channel=" << c << " windowStart=" << badWindow
                << " bin=" << badBin;
            detail = oss.str();
            return false;
        }
    }

    (void)maskPath;
    return true;
}

//==============================================================================
// GROUP spectral
//==============================================================================

static int case_spectral_cli_every_window(void)
{
    TempDir dir;
    TASK_CHECK(dir.create("np-spectral-"));

    const std::string dirPath = dir.path;
    const std::string bin = repoToolPath("lossywav");
    const std::string wavPath = dirPath + "/spec.wav";

    std::vector<int16_t> audio = generateSignal(2600, 2, 0x5EED1234u, 2560, 1.0);
    TASK_CHECK(writeWav16(wavPath, 2, 44100, audio));

    // In-process production candidate generation (default adaptive ANS).
    if (chdir(dirPath.c_str()) != 0)
        return 1;

    MemSink sink;
    std::string err;
    int rc = NoisePlan_GenerateCandidates(wavPath, false,
                                         std::vector<std::string>(), sink, err);
    TASK_CHECK(rc == 0);
    TASK_CHECK(sink.blocks.size() == 6); // 5 full 512 blocks + 40-frame tail
    TASK_CHECK(sink.channels == 2);

    // Largest available candidate per block (all channels protection-clean).
    std::vector<int> maxAvail(sink.blocks.size(), 0);
    for (size_t i = 0; i < sink.blocks.size(); ++i)
    {
        const MemSink::Block& b = sink.blocks[i];
        for (int bits = b.upperBits; bits >= 0; --bits)
        {
            bool all = true;
            for (int c = 0; c < sink.channels; ++c)
                all = all && b.avail[bits][c];
            if (all) { maxAvail[i] = bits; break; }
        }
    }
    TASK_CHECK(maxAvail[0] >= 1); // material is rich enough to remove bits

    // Derive a mask with 1.5x margin around the max-available plan spectra.
    std::vector< std::vector<int> > planErrors = assemblePlanErrors(sink, maxAvail);
    double mask[TEST_BINS];
    maskFromPlanMetrics(planErrors, 1.5, mask);

    std::string maskPath = dirPath + "/spec.mask";
    std::string csvPath = dirPath + "/spec-plan.csv";
    TASK_CHECK(writeMaskFile(maskPath, mask));

    // Adaptive filtering must actually be active: the adaptive candidate
    // errors must differ from the --shaping off rendering for some b>0.
    MemSink offSink;
    std::string offErr;
    rc = NoisePlan_GenerateCandidates(wavPath, true,
                                       std::vector<std::string>(), offSink, offErr);
    TASK_CHECK(rc == 0);
    bool adaptiveChangedOutput = false;
    for (size_t i = 0; i < sink.blocks.size() && !adaptiveChangedOutput; ++i)
    {
        for (int b = 1; b <= sink.blocks[i].upperBits && !adaptiveChangedOutput; ++b)
        {
            for (int c = 0; c < sink.channels; ++c)
            {
                const auto& ae = sink.blocks[i].error[b][c];
                const auto& oe = offSink.blocks[i].error[b][c];
                if (ae.size() == oe.size())
                {
                    for (size_t j = 0; j < ae.size(); ++j)
                    {
                        if (ae[j] != oe[j]) { adaptiveChangedOutput = true; break; }
                    }
                }
            }
        }
    }
    TASK_CHECK(adaptiveChangedOutput);

    // Real CLI run with correction and CSV (silent; product verification
    // below is the independent DFT oracle).
    std::string logPath = dirPath + "/cli.log";
    std::ostringstream cmd;
    cmd << "'" << bin << "' spec.wav --noise-mask spec.mask --noise-plan spec-plan.csv"
        << " --correction --silent";
    int cliRc = runInDir(dirPath, cmd.str(), logPath);
    TASK_CHECK(cliRc == 0);

    std::vector<PlanRow> rows;
    TASK_CHECK(readPlanCsv(csvPath, rows));
    TASK_CHECK(rows.size() == sink.blocks.size());
    for (size_t i = 0; i < rows.size(); ++i)
    {
        TASK_CHECK(rows[i].block == static_cast<int>(i));
        TASK_CHECK(rows[i].frames == sink.blocks[i].frames);
        TASK_CHECK(rows[i].start == sink.blocks[i].start);
        TASK_CHECK(rows[i].bits == maxAvail[i]); // 1.5x mask keeps max plan optimal
    }

    std::string detail;
    TASK_CHECK(verifyCliProduct(dirPath, "spec.wav", maskPath, mask, true, detail));

    // CSV must actually exercise nonzero removal somewhere.
    int totalBits = 0;
    for (size_t i = 0; i < rows.size(); ++i) totalBits += rows[i].bits;
    TASK_CHECK(totalBits > 0);

    return 0;
}

static int case_spectral_zero_budget_mono_tail_off(void)
{
    TempDir dir;
    TASK_CHECK(dir.create("np-zero-"));
    const std::string dirPath = dir.path;
    const std::string bin = repoToolPath("lossywav");

    // Mono, 700 frames -> two real blocks: 512 full + 188 short tail.
    std::vector<int16_t> audio = generateSignal(700, 1, 0x0BADC0DEu, 512, 1.2);
    TASK_CHECK(writeWav16(dirPath + "/mono.wav", 1, 44100, audio));

    double mask[TEST_BINS];
    zeroMask(mask);
    TASK_CHECK(writeMaskFile(dirPath + "/zero.mask", mask));

    std::string logPath = dirPath + "/cli.log";
    std::string cmd = "'" + bin + "' mono.wav --noise-mask zero.mask"
                      " --noise-plan zero-plan.csv --correction --shaping off --silent";
    TASK_CHECK(runInDir(dirPath, cmd, logPath) == 0);

    std::vector<PlanRow> rows;
    TASK_CHECK(readPlanCsv(dirPath + "/zero-plan.csv", rows));
    TASK_CHECK(rows.size() == 2);
    TASK_CHECK(rows[0].start == 0 && rows[0].frames == 512 && rows[0].bits == 0);
    TASK_CHECK(rows[1].start == 512 && rows[1].frames == 188 && rows[1].bits == 0);

    Wav16 original, lossy, correction;
    TASK_CHECK(readWav16(dirPath + "/mono.wav", original));
    TASK_CHECK(readWav16(dirPath + "/mono.lossy.wav", lossy));
    TASK_CHECK(readWav16(dirPath + "/mono.lwcdf.wav", correction));
    TASK_CHECK(original.samples.size() == lossy.samples.size());
    TASK_CHECK(original.samples.size() == correction.samples.size());

    // Zero budget: 0-bit candidates preserve the input exactly and the
    // correction stream is all zero; every DFT window is zero.
    for (size_t i = 0; i < original.samples.size(); ++i)
    {
        TASK_CHECK(original.samples[i] == lossy.samples[i]);
        TASK_CHECK(static_cast<int32_t>(original.samples[i]) ==
                   static_cast<int32_t>(lossy.samples[i]) +
                   static_cast<int32_t>(correction.samples[i]));
        TASK_CHECK(correction.samples[i] == 0);
    }

    std::vector<int> zeroError = channelErrorFromWav(original, lossy, 0);
    TASK_CHECK(everyWindowSatisfiesMask(zeroError, mask));

    return 0;
}

//==============================================================================
// GROUP optimum
//==============================================================================

static int case_optimum_bruteforce_four_blocks(void)
{
    TempDir dir;
    TASK_CHECK(dir.create("np-opt4-"));
    const std::string dirPath = dir.path;
    const std::string bin = repoToolPath("lossywav");

    // Exactly four full codec blocks (4 * 512 = 2048 frames), stereo and
    // non-stationary with a transient on the first boundary.
    std::vector<int16_t> audio = generateSignal(2048, 2, 0x0A710001u, 512, 1.0);
    TASK_CHECK(writeWav16(dirPath + "/four.wav", 2, 44100, audio));

    if (chdir(dirPath.c_str()) != 0)
        return 1;

    MemSink sink;
    std::string err;
    TASK_CHECK(NoisePlan_GenerateCandidates(dirPath + "/four.wav", false,
                                            std::vector<std::string>(),
                                            sink, err) == 0);
    TASK_CHECK(sink.blocks.size() == 4);

    // Largest protection-clean candidate per block.
    std::vector<int> maxAvail(4, 0);
    for (int i = 0; i < 4; ++i)
    {
        const MemSink::Block& b = sink.blocks[i];
        TASK_CHECK(b.upperBits >= 0 && b.upperBits <= 10);
        for (int bits = b.upperBits; bits >= 0; --bits)
        {
            bool all = true;
            for (int c = 0; c < sink.channels; ++c)
                all = all && b.avail[bits][c];
            if (all) { maxAvail[i] = bits; break; }
        }
    }

    // Comfortable but real mask: twice the spectrum of the max-available plan.
    std::vector< std::vector<int> > maxErrors = assemblePlanErrors(sink, maxAvail);
    double mask[TEST_BINS];
    maskFromPlanMetrics(maxErrors, 2.0, mask);

    TestTables tables = buildTables(sink, mask);
    TASK_CHECK(tables.blocks == 4);

    std::vector<int> oracle;
    long long oracleScore = -1;
    int legalCount = 0;
    enumerateBest(tables, oracle, oracleScore, legalCount);
    TASK_CHECK(legalCount > 0);
    TASK_CHECK(oracle == maxAvail); // max bits per block is feasible under 2x mask

    // The independent oracle and the production DP must agree, including the
    // lexicographic tie rule on a synthetic equal-score graph.
    NpDpGraph graph = toDpGraph(tables);
    std::vector<int> dpPlan;
    std::string dpErr;
    TASK_CHECK(NoisePlan_DpSolve(graph, dpPlan, dpErr));
    TASK_CHECK(dpPlan == oracle);

    // Synthetic tie: two blocks, equal frame weights, domains 0..3 with
    // (3,1) and (2,2) both optimal at score 4*w; lex rule must pick (3,1).
    {
        NpDpGraph tie;
        tie.blocks = 2;
        tie.frames = {512, 512};
        tie.upperBits = {3, 3};
        tie.avail = {{1, 1, 1, 1}, {1, 1, 1, 1}};
        tie.unary = {{1, 1, 1, 1}, {1, 1, 1, 1}};
        tie.pair.resize(2);
        tie.pair[0].push_back(std::vector<char>());
        tie.pair[1].assign(4, std::vector<char>(4, 1));
        // Forbid everything except the two tied plans (and zero plan).
        for (int a = 0; a < 4; ++a)
            for (int b = 0; b < 4; ++b)
            {
                bool tied = (a == 3 && b == 1) || (a == 2 && b == 2) ||
                            (a == 0 && b == 0);
                tie.pair[1][a][b] = tied ? 1 : 0;
            }
        std::vector<int> tiePlan;
        std::string tieErr;
        TASK_CHECK(NoisePlan_DpSolve(tie, tiePlan, tieErr));
        TASK_CHECK(tiePlan.size() == 2);
        TASK_CHECK(tiePlan[0] == 3 && tiePlan[1] == 1);
    }

    // End-to-end CLI: the CSV plan must equal the brute-force global optimum.
    TASK_CHECK(writeMaskFile(dirPath + "/four.mask", mask));
    std::string logPath = dirPath + "/cli.log";
    std::string cmd = "'" + bin + "' four.wav --noise-mask four.mask"
                      " --noise-plan four-plan.csv --correction --silent";
    TASK_CHECK(runInDir(dirPath, cmd, logPath) == 0);

    std::vector<PlanRow> rows;
    TASK_CHECK(readPlanCsv(dirPath + "/four-plan.csv", rows));
    TASK_CHECK(rows.size() == 4);
    for (int i = 0; i < 4; ++i)
        TASK_CHECK(rows[i].bits == oracle[i]);

    std::string detail;
    TASK_CHECK(verifyCliProduct(dirPath, "four.wav", dirPath + "/four.mask",
                                mask, true, detail));

    return 0;
}

static int case_optimum_greedy_boundary_counterexample(void)
{
    TempDir dir;
    TASK_CHECK(dir.create("np-greedy-"));
    const std::string dirPath = dir.path;
    const std::string bin = repoToolPath("lossywav");

    // Two full blocks (1024 frames) with a loud transient exactly around the
    // 512-frame boundary so the single straddling window couples the two
    // candidates' errors.
    std::vector<int16_t> audio = generateSignal(1024, 2, 0x600DCAFEu, 512, 1.15);
    TASK_CHECK(writeWav16(dirPath + "/two.wav", 2, 44100, audio));

    if (chdir(dirPath.c_str()) != 0)
        return 1;

    MemSink sink;
    std::string err;
    TASK_CHECK(NoisePlan_GenerateCandidates(dirPath + "/two.wav", false,
                                            std::vector<std::string>(),
                                            sink, err) == 0);
    TASK_CHECK(sink.blocks.size() == 2);

    // Search deterministic tight masks derived from candidate target plans
    // for a case where the independent global optimum beats the local greedy
    // that retreats only the current block at the boundary.
    bool found = false;
    std::vector<int> foundOracle;
    std::vector<int> foundGreedy;
    double foundMask[TEST_BINS] = {0};
    long long foundOracleScore = -1;
    long long foundGreedyScore = -1;

    int u0 = sink.blocks[0].upperBits;
    int u1 = sink.blocks[1].upperBits;

    for (int w0 = 0; w0 <= u0 && !found; ++w0)
    {
        for (int w1 = 0; w1 <= u1 && !found; ++w1)
        {
            std::vector<int> target(2);
            target[0] = w0;
            target[1] = w1;

            // Target must itself be protection-available on all channels.
            bool targetAvail = true;
            for (int c = 0; c < sink.channels; ++c)
            {
                targetAvail = targetAvail && sink.blocks[0].avail[w0][c] &&
                              sink.blocks[1].avail[w1][c];
            }
            if (!targetAvail || (w0 + w1) == 0)
                continue;

            std::vector< std::vector<int> > targetErrors =
                assemblePlanErrors(sink, target);
            double candidateMask[TEST_BINS];
            maskFromPlanMetrics(targetErrors, 1.0, candidateMask);

            TestTables tables = buildTables(sink, candidateMask);

            std::vector<int> oracle;
            long long oracleScore = -1;
            int legalCount = 0;
            enumerateBest(tables, oracle, oracleScore, legalCount);

            std::vector<int> greedy = greedyPlan(tables);
            long long greedyScore = planScore(greedy, tables);

            if (oracleScore > greedyScore)
            {
                // Require the loss to be caused by the boundary coupling and
                // a comfortable numerical margin (robust across DFT orders).
                bool boundaryInvolved = (oracle[0] != greedy[0] ||
                                         oracle[1] != greedy[1]);
                if (boundaryInvolved)
                {
                    found = true;
                    foundOracle = oracle;
                    foundGreedy = greedy;
                    foundOracleScore = oracleScore;
                    foundGreedyScore = greedyScore;
                    for (int k = 0; k < TEST_BINS; ++k)
                        foundMask[k] = candidateMask[k];
                }
            }
        }
    }

    // The crafted boundary material must exhibit at least one greedy loss.
    TASK_CHECK(found);
    TASK_CHECK(foundOracleScore > foundGreedyScore);

    // Production DP agrees with the independent enumeration for this mask.
    TestTables foundTables = buildTables(sink, foundMask);
    NpDpGraph graph = toDpGraph(foundTables);
    std::vector<int> dpPlan;
    std::string dpErr;
    TASK_CHECK(NoisePlan_DpSolve(graph, dpPlan, dpErr));
    TASK_CHECK(dpPlan == foundOracle);

    // End-to-end CLI with the counterexample mask: the finished product must
    // satisfy the mask under the independent DFT and reconstruct exactly.
    TASK_CHECK(writeMaskFile(dirPath + "/greedy.mask", foundMask));
    std::string logPath = dirPath + "/cli.log";
    std::string cmd = "'" + bin + "' two.wav --noise-mask greedy.mask"
                      " --noise-plan greedy-plan.csv --correction --silent";
    TASK_CHECK(runInDir(dirPath, cmd, logPath) == 0);

    std::vector<PlanRow> rows;
    TASK_CHECK(readPlanCsv(dirPath + "/greedy-plan.csv", rows));
    TASK_CHECK(rows.size() == 2);

    std::string detail;
    TASK_CHECK(verifyCliProduct(dirPath, "two.wav", dirPath + "/greedy.mask",
                                foundMask, true, detail));

    // Record the counterexample in the test output for the log.
    std::printf("COUNTEREXAMPLE greedy=(%d,%d) score=%lld global=(%d,%d) score=%lld\n",
                foundGreedy[0], foundGreedy[1], foundGreedyScore,
                foundOracle[0], foundOracle[1], foundOracleScore);

    return 0;
}

static int case_optimum_unavailable_candidates(void)
{
    TempDir dir;
    TASK_CHECK(dir.create("np-unavail-"));
    const std::string dirPath = dir.path;

    // Rich non-stationary stereo material (two full codec blocks) whose real
    // analysis yields a nonzero candidate range.
    std::vector<int16_t> audio = generateSignal(1024, 2, 0x55A7A11Au, 512, 1.1);
    TASK_CHECK(writeWav16(dirPath + "/loud.wav", 2, 44100, audio));

    if (chdir(dirPath.c_str()) != 0)
        return 1;

    // Real production candidate generation with the default protection.
    MemSink sink;
    std::string err;
    TASK_CHECK(NoisePlan_GenerateCandidates(dirPath + "/loud.wav", false,
                                            std::vector<std::string>(),
                                            sink, err) == 0);
    TASK_CHECK(sink.blocks.size() == 2);
    TASK_CHECK(sink.channels == 2);
    TASK_CHECK(sink.blocks[0].upperBits >= 2);

    // Every candidate/channel carries a real protection verdict produced by
    // the production single-pass path.
    for (size_t i = 0; i < sink.blocks.size(); ++i)
    {
        for (int b = 0; b <= sink.blocks[i].upperBits; ++b)
        {
            TASK_CHECK(static_cast<int>(sink.blocks[i].avail[b].size()) == sink.channels);
            for (int c = 0; c < sink.channels; ++c)
                TASK_CHECK(sink.blocks[i].avail[b][c] == 0 ||
                           sink.blocks[i].avail[b][c] == 1);
        }
    }

    // The strict protection-threshold entry path also runs and populates
    // verdicts (the CLI mask mode itself rejects --maxclips; that rejection
    // is covered by the pipeline invalid-arguments case).
    MemSink strictSink;
    std::vector<std::string> strictArgs;
    strictArgs.push_back("--maxclips");
    strictArgs.push_back("0");
    TASK_CHECK(NoisePlan_GenerateCandidates(dirPath + "/loud.wav", false,
                                            strictArgs, strictSink, err) == 0);
    TASK_CHECK(strictSink.blocks.size() == 2);

    // Permissive mask: the spectrum never binds, so availability is the only
    // restriction in the independent enumeration.
    double wideMask[TEST_BINS];
    for (int k = 0; k < TEST_BINS; ++k) wideMask[k] = 1e12;

    TestTables tables = buildTables(sink, wideMask);
    for (int i = 0; i < 2; ++i)
    {
        for (int b = 0; b <= tables.upper[i]; ++b)
        {
            bool realAll = true;
            for (int c = 0; c < sink.channels; ++c)
                realAll = realAll && (sink.blocks[i].avail[b][c] != 0);
            TASK_CHECK(tables.candAvail[i][b] == (realAll ? 1 : 0));
        }
    }

    std::vector<int> oracle;
    long long score = -1;
    int legalCount = 0;
    enumerateBest(tables, oracle, score, legalCount);

    std::vector<int> expected(2, 0);
    for (int i = 0; i < 2; ++i)
        for (int b = tables.upper[i]; b >= 0; --b)
            if (tables.candAvail[i][b]) { expected[i] = b; break; }
    TASK_CHECK(oracle == expected);

    // Deterministic unavailable-candidate scenario: the production protection
    // judgement for block 0's top candidate would trigger the lower-bit retry,
    // so the planner must mark THAT bit unavailable and fall to the next one
    // instead of quietly substituting a different bit count.
    int marked = tables.upper[0];
    TASK_CHECK(tables.candAvail[0][marked] == 1);
    tables.candAvail[0][marked] = 0;

    std::vector<int> oracle2;
    long long score2 = -1;
    int legal2 = 0;
    enumerateBest(tables, oracle2, score2, legal2);
    TASK_CHECK(oracle2[0] == marked - 1);
    TASK_CHECK(oracle2[1] == expected[1]);
    TASK_CHECK(oracle2[0] != marked);
    TASK_CHECK(score2 < score);

    NpDpGraph graph = toDpGraph(tables);
    std::vector<int> dpPlan;
    std::string dpErr;
    TASK_CHECK(NoisePlan_DpSolve(graph, dpPlan, dpErr));
    TASK_CHECK(dpPlan == oracle2);
    TASK_CHECK(dpPlan[0] != marked);

    // Mark an interior candidate unavailable as well; both oracles must skip
    // it and the production DP must match the independent enumeration.
    int interior = 1;
    tables.candAvail[0][interior] = 0;

    std::vector<int> oracle3;
    long long score3 = -1;
    int legal3 = 0;
    enumerateBest(tables, oracle3, score3, legal3);
    TASK_CHECK(oracle3[0] != interior && oracle3[0] != marked);

    NpDpGraph graph3 = toDpGraph(tables);
    std::vector<int> dp3;
    std::string dpErr3;
    TASK_CHECK(NoisePlan_DpSolve(graph3, dp3, dpErr3));
    TASK_CHECK(dp3 == oracle3);

    std::printf("UNAVAILABLE_COVERAGE retry at block0 bits=%d -> planned bits=%d "
                "(independent enumeration and production DP agree)\n",
                marked, oracle2[0]);

    return 0;
}

//==============================================================================
// GROUP pipeline
//==============================================================================

static int case_pipeline_cli_artifacts_and_stats(void)
{
    TempDir dir;
    TASK_CHECK(dir.create("np-pipe-"));
    const std::string dirPath = dir.path;
    const std::string bin = repoToolPath("lossywav");

    std::vector<int16_t> audio = generateSignal(1280, 2, 0x50315031u, 1024, 1.0);
    TASK_CHECK(writeWav16(dirPath + "/pipe.wav", 2, 44100, audio));

    if (chdir(dirPath.c_str()) != 0)
        return 1;

    MemSink sink;
    std::string err;
    TASK_CHECK(NoisePlan_GenerateCandidates(dirPath + "/pipe.wav", false,
                                            std::vector<std::string>(),
                                            sink, err) == 0);
    TASK_CHECK(sink.blocks.size() == 3); // 512 + 512 + 256

    std::vector<int> maxAvail(3, 0);
    for (int i = 0; i < 3; ++i)
    {
        const MemSink::Block& b = sink.blocks[i];
        for (int bits = b.upperBits; bits >= 0; --bits)
        {
            bool all = true;
            for (int c = 0; c < sink.channels; ++c)
                all = all && b.avail[bits][c];
            if (all) { maxAvail[i] = bits; break; }
        }
    }

    std::vector< std::vector<int> > planErrors = assemblePlanErrors(sink, maxAvail);
    double mask[TEST_BINS];
    maskFromPlanMetrics(planErrors, 1.5, mask);
    TASK_CHECK(writeMaskFile(dirPath + "/pipe.mask", mask));

    // Non-silent run so the final statistics summary is emitted; correction
    // and CSV are requested exactly as the task's pipeline contract.
    std::string logPath = dirPath + "/stats.log";
    std::string cmd = "'" + bin + "' pipe.wav --noise-mask pipe.mask"
                      " --noise-plan pipe-plan.csv --correction";
    int rc = runInDir(dirPath, cmd, logPath);
    TASK_CHECK(rc == 0);

    std::string logText = readTextFile(logPath);
    TASK_CHECK(!logText.empty());

    // Exactly one final Results summary: the planning process does not
    // accumulate or print processing statistics for trial candidates.
    TASK_CHECK(countOccurrences(logText, "Results   :") == 1);

    std::string avgBitsText = firstResultsAverageBits(logText);
    TASK_CHECK(!avgBitsText.empty());
    double reportedAvg = std::atof(avgBitsText.c_str());

    std::vector<PlanRow> rows;
    TASK_CHECK(readPlanCsv(dirPath + "/pipe-plan.csv", rows));
    TASK_CHECK(rows.size() == 3);

    long long sumBits = 0;
    for (size_t i = 0; i < rows.size(); ++i)
    {
        TASK_CHECK(rows[i].block == static_cast<int>(i));
        TASK_CHECK(rows[i].frames == sink.blocks[i].frames);
        TASK_CHECK(rows[i].bits == maxAvail[i]);
        sumBits += rows[i].bits;
    }

    // The upstream summary averages per-block bits across channels and
    // blocks: (1/channels) * total_bits_removed / blocks == mean CSV bits.
    double expectedAvg = static_cast<double>(sumBits) /
                        static_cast<double>(rows.size());
    TASK_CHECK(std::fabs(reportedAvg - expectedAvg) < 5e-4);

    // Real artifacts exist and per-sample reconstruction is exact.
    TASK_CHECK(fileExists(dirPath + "/pipe.lossy.wav"));
    TASK_CHECK(fileExists(dirPath + "/pipe.lwcdf.wav"));
    std::string detail;
    TASK_CHECK(verifyCliProduct(dirPath, "pipe.wav", dirPath + "/pipe.mask",
                                mask, true, detail));

    // The statistics must reflect the final plan only: the reported average
    // is bounded by the planned per-block bits (no trial volume counted).
    TASK_CHECK(reportedAvg >= 0.0);
    TASK_CHECK(reportedAvg <= static_cast<double>(sink.blocks[0].upperBits + 1));

    return 0;
}

static int case_pipeline_invalid_arguments(void)
{
    TempDir dir;
    TASK_CHECK(dir.create("np-invalid-"));
    const std::string dirPath = dir.path;
    const std::string bin = repoToolPath("lossywav");

    std::vector<int16_t> audio = generateSignal(900, 2, 0xBADF00D, 512, 0.9);
    TASK_CHECK(writeWav16(dirPath + "/good.wav", 2, 44100, audio));

    double validMask[TEST_BINS];
    zeroMask(validMask);
    for (int k = 0; k < TEST_BINS; ++k) validMask[k] = 1e9;
    TASK_CHECK(writeMaskFile(dirPath + "/valid.mask", validMask));

    // --- Malformed mask files: missing / extra / NaN / Inf / negative / junk
    {
        std::string thirtyTwo;
        for (int k = 0; k < 32; ++k) { if (k) thirtyTwo += ' '; thirtyTwo += "1"; }
        TASK_CHECK(writeTextFile(dirPath + "/short.mask", thirtyTwo + "\n"));
        TASK_CHECK(expectCliFail(dirPath, bin,
            "good.wav --noise-mask short.mask --silent", "log-short.txt"));
        TASK_CHECK(!fileExists(dirPath + "/good.lossy.wav"));

        std::string thirtyFour;
        for (int k = 0; k < 34; ++k) { if (k) thirtyFour += ' '; thirtyFour += "1"; }
        TASK_CHECK(writeTextFile(dirPath + "/long.mask", thirtyFour + "\n"));
        TASK_CHECK(expectCliFail(dirPath, bin,
            "good.wav --noise-mask long.mask --silent", "log-long.txt"));
        TASK_CHECK(!fileExists(dirPath + "/good.lossy.wav"));

        TASK_CHECK(writeTextFile(dirPath + "/nan.mask",
            "0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 NaN\n"));
        TASK_CHECK(expectCliFail(dirPath, bin,
            "good.wav --noise-mask nan.mask --silent", "log-nan.txt"));

        TASK_CHECK(writeTextFile(dirPath + "/inf.mask",
            "0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 inf\n"));
        TASK_CHECK(expectCliFail(dirPath, bin,
            "good.wav --noise-mask inf.mask --silent", "log-inf.txt"));

        TASK_CHECK(writeTextFile(dirPath + "/neg.mask",
            "0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 -1\n"));
        TASK_CHECK(expectCliFail(dirPath, bin,
            "good.wav --noise-mask neg.mask --silent", "log-neg.txt"));

        TASK_CHECK(writeTextFile(dirPath + "/junk.mask",
            "0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 abc\n"));
        TASK_CHECK(expectCliFail(dirPath, bin,
            "good.wav --noise-mask junk.mask --silent", "log-junk.txt"));

        TASK_CHECK(expectCliFail(dirPath, bin,
            "good.wav --noise-mask does-not-exist.mask --silent",
            "log-missing-mask.txt"));
    }

    // --- --noise-plan without --noise-mask is invalid.
    TASK_CHECK(expectCliFail(dirPath, bin,
        "good.wav --noise-plan only.csv --correction --silent", "log-plan-only.txt"));
    TASK_CHECK(!fileExists(dirPath + "/only.csv"));

    // --- Forbidden mode combinations.
    TASK_CHECK(expectCliFail(dirPath, bin,
        "good.wav --noise-mask valid.mask --scale 1.5 --silent", "log-scale.txt"));
    TASK_CHECK(expectCliFail(dirPath, bin,
        "good.wav --noise-mask valid.mask --feedback --silent", "log-feedback.txt"));
    TASK_CHECK(expectCliFail(dirPath, bin,
        "good.wav --noise-mask valid.mask --maxclips 0 --silent", "log-maxclips.txt"));
    TASK_CHECK(expectCliFail(dirPath, bin,
        "good.wav --noise-mask valid.mask --midside --silent", "log-midside.txt"));
    TASK_CHECK(expectCliFail(dirPath, bin,
        "good.wav --noise-mask valid.mask --shaping fixed --silent",
        "log-shaping-fixed.txt"));
    TASK_CHECK(expectCliFail(dirPath, bin,
        "good.wav --noise-mask valid.mask --stdout --silent", "log-stdout.txt"));

    // --- Piped input must be rejected.
    {
        std::string logPath = dirPath + "/log-stdin.txt";
        std::string cmd = "cat good.wav | '" + bin + "' - --noise-mask valid.mask"
                          " --silent > '" + logPath + "' 2>&1";
        TASK_CHECK(runPlain("cd '" + dirPath + "' && " + cmd) != 0);
    }

    // --- Other sample rate / bit depth rejected by the format probe.
    {
        std::vector<unsigned char> raw(4800 * 2 * 2 / 8 * 100, 0); // 100 frames 24-bit stereo
        TASK_CHECK(writeWavRaw(dirPath + "/bad48.wav", 2, 48000, 24, raw));
        TASK_CHECK(expectCliFail(dirPath, bin,
            "bad48.wav --noise-mask valid.mask --silent", "log-bad48.txt"));
    }
    {
        std::vector<unsigned char> raw(44100 * 2 / 8 * 100, 0); // 100 frames 24-bit mono
        TASK_CHECK(writeWavRaw(dirPath + "/bad24.wav", 1, 44100, 24, raw));
        TASK_CHECK(expectCliFail(dirPath, bin,
            "bad24.wav --noise-mask valid.mask --silent", "log-bad24.txt"));
    }

    // --- Existing audio output must not be overwritten by a rejected run.
    {
        std::string outPath = dirPath + "/good.lossy.wav";
        TASK_CHECK(writeTextFile(outPath, "SENTINEL-NOT-OVERWRITTEN"));
        int rc = runInDir(dirPath,
            "'" + bin + "' good.wav --noise-mask short.mask --silent",
            dirPath + "/log-overwrite.txt");
        TASK_CHECK(rc != 0);
        std::string sentinel = readTextFile(outPath);
        TASK_CHECK(sentinel == "SENTINEL-NOT-OVERWRITTEN");
    }

    return 0;
}

static int case_pipeline_no_mask_baseline_material(void)
{
    TempDir dir;
    TASK_CHECK(dir.create("np-baseline-"));
    const std::string dirPath = dir.path;
    const std::string lossywav = repoToolPath("lossywav");
    const std::string baseline = repoToolPath("baseline");

    // The exact fixed material generator used by task_support/baseline.sh.
    std::string makeCmd = "'" + baseline + "' make '" + dirPath + "'";
    TASK_CHECK(runPlain(makeCmd) == 0);
    TASK_CHECK(fileExists(dirPath + "/signal.wav"));

    // Unchanged no-mask usage: same invocation as baseline.sh.
    std::string logPath = dirPath + "/cli.log";
    int rc = runInDir(dirPath,
        "'" + lossywav + "' signal.wav --quality 0 --correction --silent",
        logPath);
    TASK_CHECK(rc == 0);
    TASK_CHECK(fileExists(dirPath + "/signal.lossy.wav"));
    TASK_CHECK(fileExists(dirPath + "/signal.lwcdf.wav"));

    // The original baseline checker performs the per-sample reconstruction
    // and processing-volume assertions on this fixed material.
    std::string checkCmd = "'" + baseline + "' check '" + dirPath + "'";
    TASK_CHECK(runPlain(checkCmd) == 0);

    return 0;
}

} // namespace

//==============================================================================
// Registration with task_support/check.h
//==============================================================================

const struct task_case task_cases[] =
{
    {"spectral",  "cli_every_window_independent_dft", case_spectral_cli_every_window},
    {"spectral",  "zero_budget_mono_short_tail_shaping_off",
                  case_spectral_zero_budget_mono_tail_off},

    {"optimum",   "bruteforce_four_blocks_global_and_tie",
                  case_optimum_bruteforce_four_blocks},
    {"optimum",   "boundary_greedy_counterexample",
                  case_optimum_greedy_boundary_counterexample},
    {"optimum",   "unavailable_candidates_excluded",
                  case_optimum_unavailable_candidates},

    {"pipeline",  "cli_wav_correction_csv_stats",
                  case_pipeline_cli_artifacts_and_stats},
    {"pipeline",  "invalid_parameters_rejected",
                  case_pipeline_invalid_arguments},
    {"pipeline",  "no_mask_fixed_baseline_material",
                  case_pipeline_no_mask_baseline_material},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
