//==============================================================================
//
//    lossyWAV - spectral error-budget (--noise-mask) mode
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
//
// Spectral error budget planning for 16-bit / 44.1 kHz mono/stereo WAV.
//
// The mask file holds exactly 33 finite non-negative decimal numbers, one per
// bin k = 0..32 of the 64-point real DFT of the Hann-windowed error signal:
//
//   w[j] = 0.5 - 0.5*cos(2*pi*j/64)
//   E[k] = sum_{j=0..63} w[j] * error[s+j] * exp(-2*pi*i*k*j/64)
//   |E[k]|^2 / 64^2 <= mask[k]
//
// Mask units are squared error in original integer PCM sample units.
//
// The planner reuses the upstream block analysis and the real noise-shaping /
// rounding / clipping / protection passes to render every candidate bit count
// 0..u per codec block (u = min over the real channels of
// calc_bits_to_remove). Candidate trials are isolated single passes; a
// candidate whose pass would trigger the upstream lower-bit retry is marked
// unavailable. The global plan is a chain dynamic program over blocks with
// unary (inside-block windows) and pairwise (single straddling window at each
// block boundary) constraints, maximising sum(real frames * removed bits) and
// breaking ties by the lexicographically larger bit sequence.
//
// The CLI mask run plans in a short-lived planning process, writes the plan
// CSV / internal apply CSV and re-executes the ordinary pipeline with an
// apply override so that only the selected plan reaches the original WAV,
// correction and statistics output. The in-process candidate entry is also
// used by task_support/noise_plan_cases.cpp; those tests implement their own
// independent DFT and brute-force enumeration.
//
//==============================================================================

#ifndef NOISE_PLAN_H
#define NOISE_PLAN_H

#include <cstdint>
#include <string>
#include <vector>

#define NP_WINDOW_LENGTH 64
#define NP_WINDOW_HOP 32
#define NP_BIN_COUNT 33

struct NoiseMask
{
    double value[NP_BIN_COUNT];
};

// Parse mask text (33 whitespace separated finite non-negative decimal
// numbers). Returns false and fills err on any missing/extra/invalid token.
bool NoiseMask_ParseText(const std::string& text, NoiseMask& mask, std::string& err);

// Read and parse a mask file.
bool NoiseMask_LoadFile(const std::string& path, NoiseMask& mask, std::string& err);

// Strict header probe for the supported mask-mode input: a seekable regular
// RIFF/WAVE file, PCM format tag 1, 44100 Hz, 16 bits per sample and 1 or 2
// channels. On success frames is the number of frames per channel declared by
// the data chunk.
bool NoisePlan_ProbeWav(const std::string& path,
                         int& channels, int& sampleRate, int& bitsPerSample,
                         int64_t& frames, std::string& err);

//------------------------------------------------------------------------------
// Candidate generation sink.
//------------------------------------------------------------------------------

class NpCandidateSink
{
public:
    virtual ~NpCandidateSink() {}

    // Called once per real codec block before its candidates are delivered.
    // hasNext is true when another real block follows this one.
    virtual void onBlock(int blockIndex, int64_t startFrame, int frames,
                         int upperBits, bool hasNext) = 0;

    // Delivers one rendered candidate for one channel. errors[0..frames-1] is
    // the real candidate PCM minus the original PCM (integer sample units).
    // available is false when the candidate's protection pass would retry at
    // a lower bit count.
    virtual void onCandidate(int blockIndex, int bits, bool available,
                            int channel, int channels, int frames,
                            const int32_t* errors) = 0;

    // Called after every candidate/channel of a block has been delivered.
    virtual void onBlockEnd(int blockIndex) {}
};

// Run the upstream analysis block sequence and isolated candidate renders for
// the file already configured in the global `parameters` (the caller has run
// nParameter_Init()/nCheck_Switches() and the low-level unit initialisation).
// Performs openWavIO()/closeWavIO() and the standard processing-unit setup.
// Returns 0 on success, nonzero on failure (err filled).
int NoisePlan_Sweep(NpCandidateSink& sink, std::string& err);

// Test/convenience entry: build a synthetic argv for wavPath, initialise the
// low-level units once for the process and run the sweep with the supplied
// sink. extraArgs are appended to the argument vector (e.g. "--quality","0").
// shapingOff selects the `--shaping off` path instead of default adaptive ANS.
int NoisePlan_GenerateCandidates(const std::string& wavPath,
                                 bool shapingOff,
                                 const std::vector<std::string>& extraArgs,
                                 NpCandidateSink& sink,
                                 std::string& err);

//------------------------------------------------------------------------------
// Production chain dynamic program (used by the CLI and cross-checked by the
// regression tests against their independent brute-force enumeration).
//------------------------------------------------------------------------------

struct NpDpGraph
{
    int blocks;
    std::vector<int> frames;                 // real frame count per block (weight)
    std::vector<int> upperBits;              // u per block
    std::vector< std::vector<char> > avail;  // [block][bits] candidate usable
    std::vector< std::vector<char> > unary;   // [block][bits] all inside-block windows pass
    // pair[i] holds the crossing-window verdict for the boundary between
    // block i-1 (rows: bits a) and block i (columns: bits b); pair[0] empty.
    std::vector< std::vector< std::vector<char> > > pair;

    NpDpGraph() : blocks(0) {}
};

// Solve the global optimum. chosen[block] receives the selected bit count.
// Tie rule: equal total score -> lexicographically larger bit sequence when
// compared from block 0. Always succeeds for a well-formed graph because the
// all-zero plan is exact and legal for every non-negative mask.
bool NoisePlan_DpSolve(const NpDpGraph& graph,
                       std::vector<int>& chosen,
                       std::string& err);

// Write the final plan CSV: UTF-8, header "block,start,frames,bits", one row
// per real block in order.
bool NoisePlan_WriteCsv(const std::string& path,
                        const std::vector<int64_t>& starts,
                        const std::vector<int>& frames,
                        const std::vector<int>& bits,
                        std::string& err);

// Apply-mode override loaded from a plan CSV (the internal re-exec path).
bool NoisePlan_InstallApplyCsv(const std::string& csvPath, std::string& err);
bool NoisePlan_ApplyActive();
// Selected bits for the zero-based block index, or -1 when no override /
// index out of range.
int  NoisePlan_ApplyBits(int blockZeroBased);

// CLI entry for a `--noise-mask` invocation. On success this never returns:
// it plans, writes the CSV(s), cleans its probe temporaries and re-executes
// the ordinary pipeline in apply mode. Returns a process exit code on
// validation/planning failure.
int NoisePlan_RunMaskMode(int argc, char** argv);

#endif // NOISE_PLAN_H
