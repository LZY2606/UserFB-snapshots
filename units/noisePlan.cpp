//==============================================================================
//
//    lossyWAV - spectral error-budget (--noise-mask) mode implementation
//
//    Copyright (C) 2026
//
//    This program is free software: you can redistribute it and/or modify
//    it under the terms of the GNU General Public License as published by
//    the Free Software Foundation, either version 3 of the License, or
//    (at your option) any later version.
//
//    This program is distributed in the hope that it will be useful,
//    but WITHOUT ANY WARRANTY; without even the implied warranty of
//    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
//    GNU General Public License for more details.
//
//==============================================================================

#include "noisePlan.h"

#include "nCore.h"
#include "nParameter.h"
#include "nInitialise.h"
#include "nWav.h"
#include "nShiftBlocks.h"
#include "nProcess.h"
#include "nRemoveBits.h"
#include "nOutput.h"
#include "nSpreading.h"
#include "nFillFFT.h"
#include "nSGNS.h"
#include "nFFT.h"
#include "fftw_interface.h"
#include "nMaths.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace
{

//==============================================================================
// Mask file parsing: exactly 33 whitespace separated finite non-negative
// decimal numbers.
//==============================================================================

bool np_ParseDecimalToken(const std::string& tok, double& value)
{
    if (tok.empty())
        return false;

    size_t i = 0;
    bool anyDigit = false;

    if (tok[i] == '+')
        ++i;
    else if (tok[i] == '-')
        return false; // negative numbers are explicitly rejected

    if (i >= tok.size())
        return false;

    while (i < tok.size() && std::isdigit(static_cast<unsigned char>(tok[i])))
    {
        anyDigit = true;
        ++i;
    }

    if (i < tok.size() && tok[i] == '.')
    {
        ++i;
        while (i < tok.size() && std::isdigit(static_cast<unsigned char>(tok[i])))
        {
            anyDigit = true;
            ++i;
        }
    }

    if (!anyDigit)
        return false;

    if (i < tok.size() && (tok[i] == 'e' || tok[i] == 'E'))
    {
        ++i;
        if (i < tok.size() && (tok[i] == '+' || tok[i] == '-'))
            ++i;

        int exponentDigits = 0;
        while (i < tok.size() && std::isdigit(static_cast<unsigned char>(tok[i])))
        {
            ++exponentDigits;
            ++i;
        }
        if (exponentDigits == 0)
            return false;
    }

    if (i != tok.size())
        return false; // trailing garbage (covers "NaN", "Inf", "1.2.3", ...)

    errno = 0;
    char* endPtr = nullptr;
    double parsed = std::strtod(tok.c_str(), &endPtr);

    if (endPtr != tok.c_str() + tok.size())
        return false;
    if (errno == ERANGE)
        return false;
    if (!std::isfinite(parsed) || parsed < 0.0)
        return false;

    value = parsed;
    return true;
}

std::vector<std::string> np_SplitWhitespace(const std::string& text)
{
    std::vector<std::string> tokens;
    std::string current;

    for (size_t i = 0; i < text.size(); ++i)
    {
        unsigned char ch = static_cast<unsigned char>(text[i]);
        if (std::isspace(ch))
        {
            if (!current.empty())
            {
                tokens.push_back(current);
                current.clear();
            }
        }
        else
        {
            current.push_back(text[i]);
        }
    }

    if (!current.empty())
        tokens.push_back(current);

    return tokens;
}

//==============================================================================
// Independent (production copy of the) 64-point direct DFT spectrum check.
// The regression tests carry their own separate implementation.
//==============================================================================

struct NpTrigTables
{
    double window[NP_WINDOW_LENGTH];
    double cosTable[NP_BIN_COUNT][NP_WINDOW_LENGTH];
    double negSinTable[NP_BIN_COUNT][NP_WINDOW_LENGTH];

    NpTrigTables()
    {
        for (int j = 0; j < NP_WINDOW_LENGTH; ++j)
            window[j] = 0.5 - 0.5 * std::cos(TwoPi * j / static_cast<double>(NP_WINDOW_LENGTH));

        for (int k = 0; k < NP_BIN_COUNT; ++k)
        {
            for (int j = 0; j < NP_WINDOW_LENGTH; ++j)
            {
                double angle = TwoPi * k * j / static_cast<double>(NP_WINDOW_LENGTH);
                cosTable[k][j] = std::cos(angle);
                negSinTable[k][j] = -std::sin(angle); // exp(-2*pi*i*k*j/64)
            }
        }
    }
};

const NpTrigTables& np_Trig()
{
    static NpTrigTables tables;
    return tables;
}

// Comparison margin mandated by the task: absolute 1e-9 plus relative 1e-10.
bool np_MetricWithinMask(double metric, double maskValue)
{
    double tolerance = 1e-9 + 1e-10 * maskValue;
    return metric <= maskValue + tolerance;
}

// Check one 64-frame window. e points at `valid` real error samples; missing
// samples (window past end of sound) are treated as zero.
bool np_WindowPasses(const int32_t* error, int valid, const NoiseMask& mask)
{
    const NpTrigTables& trig = np_Trig();

    for (int k = 0; k < NP_BIN_COUNT; ++k)
    {
        double re = 0.0;
        double im = 0.0;

        for (int j = 0; j < NP_WINDOW_LENGTH; ++j)
        {
            double sample = (j < valid) ? static_cast<double>(error[j]) : 0.0;
            double weighted = trig.window[j] * sample;
            re += weighted * trig.cosTable[k][j];
            im += weighted * trig.negSinTable[k][j];
        }

        double metric = (re * re + im * im) /
                        static_cast<double>(NP_WINDOW_LENGTH * NP_WINDOW_LENGTH);

        if (!np_MetricWithinMask(metric, mask.value[k]))
            return false;
    }

    return true;
}

// All windows wholly owned by one block candidate (the single straddling
// window at a boundary is handled by the graph sink pair check).
bool np_BlockUnaryPasses(const int32_t* errors, int frames, bool lastBlock,
                         const NoiseMask& mask)
{
    if (lastBlock)
    {
        // Windows start on the global 32-frame grid inside the final block;
        // windows extending past the end of the sound are zero padded.
        for (int relativeStart = 0; relativeStart < frames;
             relativeStart += NP_WINDOW_HOP)
        {
            int valid = frames - relativeStart;
            if (valid > NP_WINDOW_LENGTH)
                valid = NP_WINDOW_LENGTH;

            if (!np_WindowPasses(errors + relativeStart, valid, mask))
                return false;
        }
    }
    else
    {
        // Full 64-frame windows contained in the block. The window starting
        // at frames-32 straddles the next boundary and is checked as a pair.
        for (int relativeStart = 0;
             relativeStart + NP_WINDOW_LENGTH <= frames;
             relativeStart += NP_WINDOW_HOP)
        {
            if (!np_WindowPasses(errors + relativeStart, NP_WINDOW_LENGTH, mask))
                return false;
        }
    }

    return true;
}

//==============================================================================
// Streaming candidate sink that builds the DP graph (production CLI path).
// Only O(block candidates * channels * 32) boundary state is retained; full
// candidate error vectors are consumed and discarded per candidate.
//==============================================================================

struct NpGraphBlock
{
    int64_t start;
    int frames;
    int upperBits;
    bool lastBlock;
    int channelCount;

    std::vector<char> available;   // [bits]
    std::vector<char> unaryOk;     // [bits] all channels / windows
    // head[bits][channel][0..31] = first 32 error samples of the candidate
    // tail[bits][channel][0..31] = last 32 error samples of the candidate
    std::vector< std::vector< std::array<int32_t, NP_WINDOW_HOP> > > head;
    std::vector< std::vector< std::array<int32_t, NP_WINDOW_HOP> > > tail;

    NpGraphBlock()
        : start(0), frames(0), upperBits(0), lastBlock(true), channelCount(0) {}
};

class NpGraphSink : public NpCandidateSink
{
public:
    explicit NpGraphSink(const NoiseMask& mask) : mask_(mask) {}

    void onBlock(int blockIndex, int64_t startFrame, int frames,
                 int upperBits, bool hasNext) override
    {
        (void)blockIndex;
        NpGraphBlock block;
        block.start = startFrame;
        block.frames = frames;
        block.upperBits = upperBits;
        block.lastBlock = !hasNext;
        // Availability is combined across all channels: a block candidate is
        // usable only when every real channel's protection pass is clean.
        block.available.assign(upperBits + 1, 1);
        block.unaryOk.assign(upperBits + 1, 1);
        blocks_.push_back(block);
    }

    void onCandidate(int blockIndex, int bits, bool available,
                    int channel, int channels, int frames,
                    const int32_t* errors) override
    {
        NpGraphBlock& block = blocks_[blockIndex];

        block.available[bits] = block.available[bits] && (available ? 1 : 0);

        if (block.channelCount == 0)
        {
            block.channelCount = channels;
            block.head.resize(block.upperBits + 1);
            block.tail.resize(block.upperBits + 1);
            for (int b = 0; b <= block.upperBits; ++b)
            {
                block.head[b].resize(channels);
                block.tail[b].resize(channels);
            }
        }

        // First 32 samples (right half of the window straddling the left
        // boundary); missing samples of a short final block stay zero.
        for (int j = 0; j < NP_WINDOW_HOP; ++j)
            block.head[bits][channel][j] = (j < frames) ? errors[j] : 0;

        // Last 32 samples (left half of the window straddling the right
        // boundary). Every non-final block is a full codec block; the clamp
        // also keeps the helper well defined for short materials.
        int tailOffset = frames - NP_WINDOW_HOP;
        if (tailOffset < 0)
            tailOffset = 0;
        for (int j = 0; j < NP_WINDOW_HOP; ++j)
        {
            int source = tailOffset + j;
            block.tail[bits][channel][j] =
                (source < frames) ? errors[source] : 0;
        }

        if (!np_BlockUnaryPasses(errors, frames, block.lastBlock, mask_))
            block.unaryOk[bits] = 0;
    }

    void onBlockEnd(int blockIndex) override
    {
        if (blockIndex == 0)
        {
            graph_.pair.push_back(std::vector< std::vector<char> >());
            return;
        }

        const NpGraphBlock& left = blocks_[blockIndex - 1];
        const NpGraphBlock& right = blocks_[blockIndex];
        int upperLeft = left.upperBits;
        int upperRight = right.upperBits;
        int channelCount = right.channelCount > 0 ? right.channelCount : Global.Channels;

        std::vector< std::vector<char> > pairMatrix(
            upperLeft + 1, std::vector<char>(upperRight + 1, 0));

        for (int a = 0; a <= upperLeft; ++a)
        {
            for (int b = 0; b <= upperRight; ++b)
            {
                bool ok = true;

                for (int ch = 0; ch < channelCount && ok; ++ch)
                {
                    int32_t combined[NP_WINDOW_LENGTH];

                    // The straddling window is checked as ONE 64-frame window
                    // assembled from the two adjacent candidates; the two
                    // half windows are never measured separately.
                    for (int j = 0; j < NP_WINDOW_HOP; ++j)
                        combined[j] = left.tail[a][ch][j];
                    for (int j = 0; j < NP_WINDOW_HOP; ++j)
                        combined[NP_WINDOW_HOP + j] = right.head[b][ch][j];

                    if (!np_WindowPasses(combined, NP_WINDOW_LENGTH, mask_))
                        ok = false;
                }

                pairMatrix[a][b] = ok ? 1 : 0;
            }
        }

        graph_.pair.push_back(pairMatrix);
    }

    void buildGraph()
    {
        graph_.blocks = static_cast<int>(blocks_.size());
        graph_.frames.resize(graph_.blocks);
        graph_.upperBits.resize(graph_.blocks);
        graph_.avail.resize(graph_.blocks);
        graph_.unary.resize(graph_.blocks);
        starts_.resize(graph_.blocks);
        frameCounts_.resize(graph_.blocks);

        for (int i = 0; i < graph_.blocks; ++i)
        {
            const NpGraphBlock& block = blocks_[i];
            graph_.frames[i] = block.frames;
            graph_.upperBits[i] = block.upperBits;
            graph_.avail[i] = block.available;
            graph_.unary[i] = block.unaryOk;
            starts_[i] = block.start;
            frameCounts_[i] = block.frames;
        }
    }

    NpDpGraph& graph() { return graph_; }
    const std::vector<int64_t>& starts() const { return starts_; }
    const std::vector<int>& frameCounts() const { return frameCounts_; }

private:
    const NoiseMask& mask_;
    std::vector<NpGraphBlock> blocks_;
    NpDpGraph graph_;
    std::vector<int64_t> starts_;
    std::vector<int> frameCounts_;
};

//==============================================================================
// Apply-mode override (fresh re-executed pipeline pass).
//==============================================================================

std::vector<int> g_applyBits;
bool g_applyActive = false;

//==============================================================================
// Small filesystem / process helpers.
//==============================================================================

std::string np_TmpDir()
{
    const char* tmp = std::getenv("TMPDIR");
    if (tmp != nullptr && *tmp != '\0')
        return std::string(tmp);
    return std::string("/tmp");
}

// Create a unique empty path via mkstemp (template must end in XXXXXX).
std::string np_UniqueTempPath(const std::string& prefix)
{
    std::string templ = np_TmpDir() + "/" + prefix + "XXXXXX";
    std::vector<char> buffer(templ.begin(), templ.end());
    buffer.push_back('\0');

    int fd = mkstemp(buffer.data());
    if (fd < 0)
        return std::string();

    close(fd);
    return std::string(buffer.data());
}

bool np_ValidateMaskMode(std::string& err)
{
    if (parameters.merging)
    {
        err = "--noise-mask cannot be combined with --merge";
        return false;
    }
    if (parameters.checking)
    {
        err = "--noise-mask cannot be combined with --check";
        return false;
    }
    if (parameters.STDINPUT)
    {
        err = "--noise-mask requires a seekable 16-bit PCM WAV file; piped input (-) is not supported";
        return false;
    }
    if (parameters.STDOUTPUT)
    {
        err = "--noise-mask cannot be combined with --stdout";
        return false;
    }
    if (parameters.midside)
    {
        err = "--noise-mask does not support --midside";
        return false;
    }
    if (parameters.linkchannels)
    {
        err = "--noise-mask plans one shared bit count per block itself; --linkchannels is not supported";
        return false;
    }
    if (parameters.scaling != -1)
    {
        err = "--noise-mask does not support --scale (scaling must stay at the default 1.0)";
        return false;
    }
    if (parameters.feedback.active)
    {
        err = "--noise-mask uses the default feedback/protection settings; --feedback adjustments are not supported";
        return false;
    }
    if (parameters.feedback.rclips_explicit)
    {
        err = "--noise-mask uses the default clip protection; --maxclips is not supported";
        return false;
    }

    if (parameters.shaping.active)
    {
        // Only the untouched default adaptive noise shaping is allowed.
        if (parameters.shaping.fixed ||
            parameters.shaping.altfilter ||
            parameters.shaping.interp_cubic ||
            parameters.shaping.interp_warp ||
            !parameters.shaping.warp ||
            parameters.shaping.scale != -99 ||
            parameters.shaping.taps != -1 ||
            parameters.shaping.extra != 0)
        {
            err = "--noise-mask supports only the default adaptive noise shaping or --shaping off";
            return false;
        }
    }

    return true;
}

} // namespace

//==============================================================================
// Public mask parsing / WAV probe.
//==============================================================================

bool NoiseMask_ParseText(const std::string& text, NoiseMask& mask, std::string& err)
{
    std::vector<std::string> tokens = np_SplitWhitespace(text);

    if (tokens.size() != static_cast<size_t>(NP_BIN_COUNT))
    {
        std::ostringstream oss;
        oss << "noise mask must contain exactly " << NP_BIN_COUNT
            << " whitespace-separated numbers (found " << tokens.size() << ")";
        err = oss.str();
        return false;
    }

    for (int k = 0; k < NP_BIN_COUNT; ++k)
    {
        double value = 0.0;
        if (!np_ParseDecimalToken(tokens[k], value))
        {
            std::ostringstream oss;
            oss << "invalid noise mask value for bin " << k << ": \""
                << tokens[k] << "\" (expected a finite non-negative decimal number)";
            err = oss.str();
            return false;
        }
        mask.value[k] = value;
    }

    return true;
}

bool NoiseMask_LoadFile(const std::string& path, NoiseMask& mask, std::string& err)
{
    std::ifstream file(path.c_str(), std::ios::in | std::ios::binary);
    if (!file.good())
    {
        err = std::string("cannot open noise mask file: ") + path;
        return false;
    }

    std::string text((std::istreambuf_iterator<char>(file)),
                     std::istreambuf_iterator<char>());
    file.close();

    return NoiseMask_ParseText(text, mask, err);
}

static uint16_t np_ReadU16(const std::vector<unsigned char>& b, size_t p)
{
    return static_cast<uint16_t>(b[p] | (static_cast<uint16_t>(b[p + 1]) << 8));
}

static uint32_t np_ReadU32(const std::vector<unsigned char>& b, size_t p)
{
    return static_cast<uint32_t>(b[p]) |
           (static_cast<uint32_t>(b[p + 1]) << 8) |
           (static_cast<uint32_t>(b[p + 2]) << 16) |
           (static_cast<uint32_t>(b[p + 3]) << 24);
}

bool NoisePlan_ProbeWav(const std::string& path,
                        int& channels, int& sampleRate, int& bitsPerSample,
                        int64_t& frames, std::string& err)
{
    struct stat st;
    if (stat(path.c_str(), &st) != 0)
    {
        err = std::string("cannot stat input WAV: ") + path;
        return false;
    }
    if (!S_ISREG(st.st_mode))
    {
        err = "--noise-mask requires a seekable regular WAV file (pipes and devices are not supported)";
        return false;
    }

    // Only the header prefix is needed; audio data is streamed later by the
    // upstream WAV unit and must not be loaded into memory here.
    std::ifstream file(path.c_str(), std::ios::in | std::ios::binary);
    if (!file.good())
    {
        err = std::string("cannot open input WAV: ") + path;
        return false;
    }

    const size_t PROBE_PREFIX = 1u << 16;
    std::vector<unsigned char> bytes(PROBE_PREFIX);
    file.read(reinterpret_cast<char*>(bytes.data()),
              static_cast<std::streamsize>(PROBE_PREFIX));
    size_t available = static_cast<size_t>(file.gcount());
    file.close();

    if (available < 12 ||
        std::memcmp(bytes.data(), "RIFF", 4) != 0 ||
        std::memcmp(bytes.data() + 8, "WAVE", 4) != 0)
    {
        err = "input is not a RIFF/WAVE file";
        return false;
    }

    bool haveFmt = false;
    bool haveData = false;
    uint16_t formatTag = 0;
    uint32_t dataSize = 0;

    size_t p = 12;
    while (p + 8 <= available)
    {
        std::string id(reinterpret_cast<const char*>(bytes.data() + p), 4);
        uint32_t chunkSize = np_ReadU32(bytes, p + 4);

        if (id == "fmt ")
        {
            if (chunkSize < 16 || p + 8 + 16 > available)
            {
                err = "malformed WAV fmt chunk";
                return false;
            }

            formatTag = np_ReadU16(bytes, p + 8);
            channels = np_ReadU16(bytes, p + 10);
            sampleRate = static_cast<int>(np_ReadU32(bytes, p + 12));
            bitsPerSample = np_ReadU16(bytes, p + 22);
            haveFmt = true;
        }
        else if (id == "data")
        {
            dataSize = chunkSize;
            haveData = true;
        }

        // fmt and data headers are normally the first two chunks; once both
        // are known the probe is complete regardless of trailing chunks.
        if (haveFmt && haveData)
            break;

        size_t advance = 8 + chunkSize + (chunkSize & 1u);
        if (advance == 0 || p + advance < p)
            break;
        p += advance;
        if (p > available)
            break;
    }

    if (!haveFmt)
    {
        err = "WAV has no fmt chunk";
        return false;
    }
    if (!haveData)
    {
        err = "WAV has no data chunk";
        return false;
    }
    if (formatTag != 1)
    {
        err = "--noise-mask supports only uncompressed PCM WAV (format tag 1)";
        return false;
    }
    if (channels != 1 && channels != 2)
    {
        err = "--noise-mask supports only mono or stereo WAV";
        return false;
    }
    if (sampleRate != 44100)
    {
        err = "--noise-mask supports only 44.1 kHz WAV";
        return false;
    }
    if (bitsPerSample != 16)
    {
        err = "--noise-mask supports only 16-bit PCM WAV";
        return false;
    }

    uint32_t blockAlign = static_cast<uint32_t>(channels) *
                          static_cast<uint32_t>(bitsPerSample) / 8u;
    if (blockAlign == 0 || dataSize < blockAlign)
    {
        err = "WAV data chunk is too small";
        return false;
    }

    frames = static_cast<int64_t>(dataSize) / static_cast<int64_t>(blockAlign);
    if (frames <= 0)
    {
        err = "WAV contains no audio frames";
        return false;
    }

    return true;
}

//==============================================================================
// Candidate sweep: drive the exact upstream block sequence and render every
// candidate in isolation through the real removal passes.
//==============================================================================

// Restore the mutable pipeline globals to the same state a fresh process
// starts from. The CLI mask flow performs a single sweep before re-executing
// the apply pass; the regression harness reuses the in-process entry several
// times in one process, so each sweep must be hermetic with respect to
// cross-block / cross-file analysis carry state.
static void np_ResetSweepGlobals()
{
    nCore_Init(); // ring pointers/sizes, PowersOf tables, core result arrays, Stats

    for (int i = 0; i < MAX_FFT_LENGTH; ++i)
    {
        FFT_last_unity_result[i] = 0.0;
        FFT_last_root_result[i] = 0.0;
        FFT_skew_result[i] = 0.0;
    }
    std::memset(&FFT_Array, 0, sizeof(FFT_Array));

    // Analysis carry / spreading history and per-channel working state.
    std::memset(&process, 0, sizeof(process));
    std::memset(&results, 0, sizeof(results));
    std::memset(&SGNSFFT, 0, sizeof(SGNSFFT));

    spreading.old_minimum = 0.0;
    spreading.new_minimum = 0.0;
    spreading.alt_average = 0.0;
}

int NoisePlan_Sweep(NpCandidateSink& sink, std::string& err)
{
    try
    {
        np_ResetSweepGlobals();

        if (!openWavIO())
        {
            err = "Error initialising wavIO unit for noise plan sweep";
            return 1;
        }

        if (Global.Codec_Block.Size == 0)
        {
            err = "Error initialising wavIO unit (zero codec block size)";
            return 1;
        }

        // Same setup order as lossyWAV main.
        nInitial_Setup();
        nProcess_Init();
        nSpreading_Init();
        nFillFFT_Init();
        nRemoveBits_Init();
        nOutput_Init();

        if (!readNextNextCodecBlock())
        {
            err = "Error reading from input file";
            return 1;
        }

        Global.blocks_processed = 0;

        int blockIndex = 0;
        int64_t startFrame = 0;

        while (AudioData.Size.Next > 0)
        {
            Shift_Codec_Blocks();
            readNextNextCodecBlock();

            int frames = AudioData.Size.This;
            if (frames <= 0)
                break;

            // Process_This_Codec_Block publishes these limits before analysis.
            process.limits.minstart = -(AudioData.Size.Prev + AudioData.Size.Last);
            process.limits.maxend = (AudioData.Size.This + AudioData.Size.Next);

            // Existing input analysis for every real channel; u is the minimum
            // calc_bits_to_remove across channels.
            int upperBits = Global.bits_per_sample + 1;
            for (int ch = 0; ch < Global.Channels; ++ch)
            {
                Analyze_Codec_Block_Channel(ch);
                upperBits = std::min(upperBits,
                                     process.Channel_Data[ch].calc_bits_to_remove);
            }
            if (upperBits < 0)
                upperBits = 0;

            bool hasNext = (AudioData.Size.Next > 0);
            sink.onBlock(blockIndex, startFrame, frames, upperBits, hasNext);

            // Same bit count for every channel of the block. Each candidate
            // starts from the block's analysis-generated coefficients and
            // the fresh per-pass filter initialisation; trials only touch the
            // current block buffers and the per-channel filter runtime state
            // (reset by every pass), never the analysis results or history.
            for (int ch = 0; ch < Global.Channels; ++ch)
            {
                Global.Channel = ch;

                for (int bits = 0; bits <= upperBits; ++bits)
                {
                    bool retry = Remove_Bits_SinglePass(bits);
                    bool available = !retry;

                    std::vector<int32_t> errors(static_cast<size_t>(frames));
                    for (int i = 0; i < frames; ++i)
                    {
                        int32_t candidatePcm =
                            AudioData.BTRDPTR[THIS_CODEC_BLOCK][ch][i].Integers[0];
                        int32_t originalPcm =
                            AudioData.WAVEPTR[THIS_CODEC_BLOCK][ch][i].Integers[0];

                        // Real achieved error of the candidate PCM against the
                        // original integer PCM (never ideal rounding noise).
                        errors[i] = static_cast<int32_t>(
                            static_cast<int64_t>(candidatePcm) -
                            static_cast<int64_t>(originalPcm));
                    }

                    sink.onCandidate(blockIndex, bits, available,
                                     ch, Global.Channels, frames,
                                     errors.data());
                }
            }

            sink.onBlockEnd(blockIndex);

            startFrame += frames;
            ++blockIndex;
        }

        if (!closeWavIO())
        {
            err = "Error closing wavIO unit after noise plan sweep";
            return 1;
        }

        return 0;
    }
    catch (int code)
    {
        std::ostringstream oss;
        oss << "upstream processing aborted during noise plan sweep (code "
            << code << ")";
        err = oss.str();
        return 2;
    }
    catch (...)
    {
        err = "unknown exception during noise plan sweep";
        return 3;
    }
}

int NoisePlan_GenerateCandidates(const std::string& wavPath,
                                 bool shapingOff,
                                 const std::vector<std::string>& extraArgs,
                                 NpCandidateSink& sink,
                                 std::string& err)
{
    // The regression binary does not link lossyWAV.cpp's Init guard, so the
    // low-level units are initialised once for the whole test process.
    static bool lowLevelInitialised = false;
    if (!lowLevelInitialised)
    {
        nCore_Init();
        nWAV_Init();
        FFTW_Initialise();
        if (!FFTW_Initialised())
            nFFT_Init(MAX_FFT_BIT_LENGTH);
        lowLevelInitialised = true;
    }

    std::vector<std::string> args;
    args.push_back("lossywav");
    args.push_back(wavPath);
    args.push_back("--silent");
    if (shapingOff)
    {
        args.push_back("--shaping");
        args.push_back("off");
    }
    for (size_t i = 0; i < extraArgs.size(); ++i)
        args.push_back(extraArgs[i]);

    std::vector<char*> argv;
    for (size_t i = 0; i < args.size(); ++i)
        argv.push_back(const_cast<char*>(args[i].c_str()));
    argv.push_back(nullptr);

    try
    {
        nParameter_Init(static_cast<int>(args.size()), argv.data());
        nCheck_Switches();
    }
    catch (int code)
    {
        std::ostringstream oss;
        oss << "test candidate entry parameter setup failed (code " << code << ")";
        err = oss.str();
        return 100 + code;
    }
    catch (...)
    {
        err = "test candidate entry parameter setup exception";
        return 101;
    }

    // The sweep's openWavIO() would otherwise create the derived
    // <input>.lossy.wav placeholder next to the input (or in the process CWD).
    // Candidate generation only needs the analysis and rendered errors, so
    // point the WAV outputs at a clearly named probe file; the caller's
    // temporary directory is removed by the test harness.
    parameters.WavOutDir = "";
    parameters.lossyName = "np-candidate-probe.lossy.wav";
    parameters.lwcdfName = "np-candidate-probe.lwcdf.wav";
    parameters.correction = false;

    return NoisePlan_Sweep(sink, err);
}

//==============================================================================
// Dynamic program over the block chain.
//==============================================================================

bool NoisePlan_DpSolve(const NpDpGraph& graph,
                       std::vector<int>& chosen,
                       std::string& err)
{
    const int blocks = graph.blocks;

    if (blocks <= 0)
    {
        err = "noise plan graph has no blocks";
        return false;
    }

    for (int i = 0; i < blocks; ++i)
    {
        if (graph.upperBits[i] < 0 ||
            static_cast<int>(graph.avail[i].size()) < graph.upperBits[i] + 1 ||
            static_cast<int>(graph.unary[i].size()) < graph.upperBits[i] + 1)
        {
            err = "noise plan graph is malformed";
            return false;
        }
        if (i > 0)
        {
            if (static_cast<int>(graph.pair[i].size()) != graph.upperBits[i - 1] + 1)
            {
                err = "noise plan pair matrix row count mismatch";
                return false;
            }
            for (int a = 0; a <= graph.upperBits[i - 1]; ++a)
            {
                if (static_cast<int>(graph.pair[i][a].size()) != graph.upperBits[i] + 1)
                {
                    err = "noise plan pair matrix column count mismatch";
                    return false;
                }
            }
        }
    }

    const long long NEG_INF = -(1LL << 60);
    std::vector< std::vector<long long> > backward(blocks);

    // backward[i][b] = maximum objective contribution of blocks i..end when
    // block i uses bit count b.
    for (int i = blocks - 1; i >= 0; --i)
    {
        int upper = graph.upperBits[i];
        backward[i].assign(upper + 1, NEG_INF);

        for (int b = 0; b <= upper; ++b)
        {
            if (!graph.avail[i][b] || !graph.unary[i][b])
                continue;

            long long ownScore = 1LL * graph.frames[i] * b;

            if (i == blocks - 1)
            {
                backward[i][b] = ownScore;
                continue;
            }

            long long bestSuffix = NEG_INF;
            const std::vector<char>& pairRow = graph.pair[i + 1][b];

            for (int c = 0; c <= graph.upperBits[i + 1]; ++c)
            {
                if (!graph.avail[i + 1][c] || !graph.unary[i + 1][c])
                    continue;
                if (!pairRow[c])
                    continue;
                if (backward[i + 1][c] != NEG_INF)
                    bestSuffix = std::max(bestSuffix, backward[i + 1][c]);
            }

            if (bestSuffix != NEG_INF)
                backward[i][b] = ownScore + bestSuffix;
        }
    }

    long long bestTotal = NEG_INF;
    for (int b = 0; b <= graph.upperBits[0]; ++b)
        bestTotal = std::max(bestTotal, backward[0][b]);

    if (bestTotal == NEG_INF)
    {
        err = "no legal whole-file noise plan exists";
        return false;
    }

    // Reconstruct with the lexicographic tie rule: at each block choose the
    // largest bit count that still reaches the optimal remaining score.
    chosen.assign(blocks, 0);
    long long accumulated = 0;
    int previousBits = -1;

    for (int i = 0; i < blocks; ++i)
    {
        long long required = bestTotal - accumulated;
        int picked = -1;

        for (int b = graph.upperBits[i]; b >= 0; --b)
        {
            if (!graph.avail[i][b] || !graph.unary[i][b])
                continue;
            if (backward[i][b] != required)
                continue;
            if (i > 0 && !graph.pair[i][previousBits][b])
                continue;

            picked = b;
            break; // largest candidate first -> lexicographically largest
        }

        if (picked < 0)
        {
            err = "noise plan reconstruction failed";
            return false;
        }

        chosen[i] = picked;
        accumulated += 1LL * graph.frames[i] * picked;
        previousBits = picked;
    }

    return true;
}

//==============================================================================
// CSV output / apply override.
//==============================================================================

bool NoisePlan_WriteCsv(const std::string& path,
                        const std::vector<int64_t>& starts,
                        const std::vector<int>& frames,
                        const std::vector<int>& bits,
                        std::string& err)
{
    std::ofstream file(path.c_str(), std::ios::out | std::ios::trunc);
    if (!file.good())
    {
        err = std::string("cannot write noise plan CSV: ") + path;
        return false;
    }

    file << "block,start,frames,bits\n";

    size_t count = std::min(starts.size(), std::min(frames.size(), bits.size()));
    for (size_t i = 0; i < count; ++i)
    {
        file << i << ',' << starts[i] << ',' << frames[i] << ',' << bits[i] << '\n';
    }

    if (!file.good())
    {
        err = std::string("failed while writing noise plan CSV: ") + path;
        return false;
    }

    file.close();
    return true;
}

bool NoisePlan_InstallApplyCsv(const std::string& csvPath, std::string& err)
{
    std::ifstream file(csvPath.c_str(), std::ios::in | std::ios::binary);
    if (!file.good())
    {
        err = std::string("cannot open apply plan CSV: ") + csvPath;
        return false;
    }

    g_applyBits.clear();
    std::string line;
    bool headerSkipped = false;

    while (std::getline(file, line))
    {
        if (!line.empty() && line[line.size() - 1] == '\r')
            line.erase(line.size() - 1);
        if (line.empty())
            continue;

        std::vector<std::string> columns;
        std::string token;
        std::stringstream lineStream(line);
        while (std::getline(lineStream, token, ','))
            columns.push_back(token);

        if (columns.size() < 4)
            continue;

        if (!headerSkipped)
        {
            headerSkipped = true;
            if (columns[0] == "block")
                continue;
        }

        int blockIndex = std::atoi(columns[0].c_str());
        int bits = std::atoi(columns[3].c_str());

        if (blockIndex < 0 || bits < 0)
            continue;

        if (static_cast<int>(g_applyBits.size()) <= blockIndex)
            g_applyBits.resize(blockIndex + 1, -1);
        g_applyBits[blockIndex] = bits;
    }

    file.close();

    if (g_applyBits.empty())
    {
        err = "apply plan CSV contains no block rows";
        return false;
    }

    g_applyActive = true;

    // The apply CSV is an internal temporary file produced by the mask-mode
    // planning process; remove it once its contents are loaded.
    std::remove(csvPath.c_str());

    return true;
}

bool NoisePlan_ApplyActive()
{
    return g_applyActive;
}

int NoisePlan_ApplyBits(int blockZeroBased)
{
    if (!g_applyActive || blockZeroBased < 0 ||
        blockZeroBased >= static_cast<int>(g_applyBits.size()))
    {
        return -1;
    }
    return g_applyBits[blockZeroBased];
}

//==============================================================================
// CLI mask mode entry: validate -> parse mask -> probe WAV -> plan -> CSV ->
// re-execute the ordinary pipeline with the apply override.
//==============================================================================

int NoisePlan_RunMaskMode(int argc, char** argv)
{
    std::string err;

    if (!np_ValidateMaskMode(err))
    {
        std::cerr << "%noise-mask Error%: " << err << std::endl;
        return 1;
    }

    NoiseMask mask;
    if (!NoiseMask_LoadFile(parameters.noiseMaskFile, mask, err))
    {
        std::cerr << "%noise-mask Error%: " << err << std::endl;
        return 1;
    }

    std::string wavPath = parameters.WavInpDir + parameters.wavName;
    int channels = 0;
    int sampleRate = 0;
    int bitsPerSample = 0;
    int64_t totalFrames = 0;

    if (!NoisePlan_ProbeWav(wavPath, channels, sampleRate, bitsPerSample,
                            totalFrames, err))
    {
        std::cerr << "%noise-mask Error%: " << err << std::endl;
        return 1;
    }

    // Temporary paths for the planning-only probe WAV output and the internal
    // apply plan CSV. Both live under $TMPDIR (or /tmp).
    std::string probeWavPath = np_UniqueTempPath("lossywav-np-probe-");
    std::string applyCsvPath = np_UniqueTempPath("lossywav-np-plan-");

    if (probeWavPath.empty() || applyCsvPath.empty())
    {
        std::cerr << "%noise-mask Error%: cannot create temporary files in "
                  << np_TmpDir() << std::endl;
        return 1;
    }

    // The planning sweep drives openWavIO(), which would otherwise create the
    // real .lossy.wav / .lwcdf.wav outputs. Redirect its outputs to the
    // temporary probe path; the real outputs are produced by the re-executed
    // apply pass after the plan is fixed.
    std::string savedOutDir = parameters.WavOutDir;
    std::string savedLossyName = parameters.lossyName;
    std::string savedLwcdfName = parameters.lwcdfName;
    bool savedCorrection = parameters.correction;

    parameters.WavOutDir = "";
    parameters.lossyName = probeWavPath;
    parameters.lwcdfName = probeWavPath + ".corr.wav";
    parameters.correction = false;

    NpGraphSink sink(mask);
    int sweepRc = NoisePlan_Sweep(sink, err);

    parameters.WavOutDir = savedOutDir;
    parameters.lossyName = savedLossyName;
    parameters.lwcdfName = savedLwcdfName;
    parameters.correction = savedCorrection;

    // The probe WAV only carried header-only placeholder output; remove it
    // now (the sweep already closed the file).
    std::remove(probeWavPath.c_str());
    std::remove((probeWavPath + ".corr.wav").c_str());

    if (sweepRc != 0)
    {
        std::remove(applyCsvPath.c_str());
        std::cerr << "%noise-mask Error%: " << err << std::endl;
        return 1;
    }

    sink.buildGraph();

    std::vector<int> chosen;
    if (!NoisePlan_DpSolve(sink.graph(), chosen, err))
    {
        std::remove(applyCsvPath.c_str());
        std::cerr << "%noise-mask Error%: " << err << std::endl;
        return 1;
    }

    if (!NoisePlan_WriteCsv(applyCsvPath, sink.starts(), sink.frameCounts(),
                            chosen, err))
    {
        std::remove(applyCsvPath.c_str());
        std::cerr << "%noise-mask Error%: " << err << std::endl;
        return 1;
    }

    // User-facing plan CSV (optional, --noise-plan).
    if (parameters.noisePlanFile != "")
    {
        if (!NoisePlan_WriteCsv(parameters.noisePlanFile,
                                 sink.starts(), sink.frameCounts(),
                                 chosen, err))
        {
            std::remove(applyCsvPath.c_str());
            std::cerr << "%noise-mask Error%: " << err << std::endl;
            return 1;
        }
    }

    // Re-execute the same binary in apply mode: the fresh process runs the
    // untouched WAV / correction / statistics pipeline with the selected block
    // bits injected through the single-pass override. Replace the
    // --noise-mask <file> pair with --noise-apply-plan <internal CSV>.
    std::vector<std::string> childArgs;
    childArgs.push_back(argv[0] != nullptr ? argv[0] : "lossywav");

    for (int i = 1; i < argc; ++i)
    {
        std::string arg = argv[i] != nullptr ? argv[i] : "";

        if (arg == "--noise-mask")
        {
            childArgs.push_back("--noise-apply-plan");
            childArgs.push_back(applyCsvPath);

            // Skip the mask file value (validated to exist by argument parsing).
            if (i + 1 < argc)
                ++i;
            continue;
        }

        childArgs.push_back(arg);
    }

    std::vector<char*> childArgv;
    for (size_t i = 0; i < childArgs.size(); ++i)
        childArgv.push_back(const_cast<char*>(childArgs[i].c_str()));
    childArgv.push_back(nullptr);

    execvp(argv[0], childArgv.data());

    // execvp only returns on failure.
    std::cerr << "%noise-mask Error%: failed to re-execute " << argv[0]
              << ": " << std::strerror(errno) << std::endl;
    std::remove(applyCsvPath.c_str());
    return 127;
}
