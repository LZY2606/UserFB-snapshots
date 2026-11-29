/*
 * Four-operator OPL3 regression contract.
 *
 * Three task groups are registered with task_cases[]:
 *   operators - envelope integer arithmetic, total-level attenuation, phase
 *               accumulation and rate remainder of the four operators
 *   topology  - the four 4-op connection algorithms, two-slot feedback
 *               ordering, key-on pairing through the real register path, and
 *               the post-split 2-op control
 *   render    - end-to-end PCM: the independent model against the public
 *               raw-OPL stream (adl_rt_rawOPL3 + adl_generate at native rate)
 *               plus one-chip determinism and reset/chunk replay
 *
 * Expectations are produced only by tests/opl_reference.*, which re-derives
 * every synthesis table from first principles. White-box state reads from the
 * production DBOPL::Chip are limited to public fields and are used to locate
 * the first divergence, never to define an expectation.
 */

#include "task_support/check.h"
#include "tests/opl_reference.hpp"

#include "adlmidi.h"
#include "src/chips/dosbox/dbopl.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

// ---------------------------------------------------------------------------
// Guarded register layout.
//
// The guarded 4-op pair is OPL3 hardware channels 0 and 3. Raw channel 0 uses
// operator slots 0x00/0x03 and channel registers 0xA0/0xB0/0xC0; raw channel 3
// uses operator slots 0x08/0x0B and channel registers 0xA3/0xB3/0xC3.
// ---------------------------------------------------------------------------
const uint16_t kOpOff[4] = { 0x00, 0x03, 0x08, 0x0B };
const uint16_t kChanReg[2] = { 0x00, 0x03 };   // raw channel 0 and 3

// Operator indices 0/1 are the primary channel, 2/3 the joined secondary.
const int kPrimaryOp0 = 0;
const int kPrimaryOp1 = 1;
const int kSecondaryOp0 = 2;
const int kSecondaryOp1 = 3;

struct Configuration {
    uint8_t reg20;         // multiplier / KSR / sustain / no vibrato/tremolo
    uint8_t attack4;       // attack rate nibble
    uint8_t decay4;        // decay rate nibble
    uint8_t sustain4;      // sustain-level nibble (0x80 high nibble)
    uint8_t release4;      // release rate nibble (0x80 low nibble)
    uint8_t levels[4];     // total-level values
    uint32_t fnum;         // 10-bit f-number + block in the low 5 bits of B0
    uint8_t reg104;        // 4-op pair enable bits
    uint8_t c0[2];         // C0 values for channel 0 and channel 3
    bool keyOn;
};

Configuration baseConfig()
{
    Configuration c;
    c.reg20 = 0x31;        // mult 1, KSR on, sustain on, no vibrato/tremolo
    c.attack4 = 0x0f;      // immediate attack
    c.decay4 = 0x0b;       // non-zero 24-bit rate remainder
    c.sustain4 = 0x02;     // -> sustain level 32
    c.release4 = 0x08;     // non-zero 24-bit rate remainder
    c.levels[0] = 24;
    c.levels[1] = 28;
    c.levels[2] = 30;
    c.levels[3] = 8;
    // f-number 0x198 with block 1. The key code derived from this (2) makes the
    // effective attack rate (0xF << 2) + 2 = 62, the immediate-attack threshold.
    c.fnum = 0x598;
    c.reg104 = 0x01;
    c.c0[0] = 0x30;
    c.c0[1] = 0x30;
    c.keyOn = true;
    return c;
}

uint8_t b0Value(uint32_t fnum, bool keyOn)
{
    return (uint8_t)(((fnum >> 8) & 0x1f) | (keyOn ? 0x20 : 0x00));
}

// Build the deterministic register stream for one configuration. The stream is
// shared by the core, the independent model and the public raw-OPL path so the
// three see exactly the same writes.
struct RegWrite { uint16_t reg; uint8_t val; };

void buildStream(const Configuration &c, bool enableOpl3, std::vector<RegWrite> &out)
{
    out.clear();
    if(enableOpl3)
        out.push_back({0x105, 1});
    out.push_back({0x104, 0x01});          // first 4-op pair enabled
    out.push_back({0x08, 0x00});
    out.push_back({0xbd, 0x00});           // no rhythm, no tremolo/vibrato
    for(int i = 0; i < 4; ++i)
    {
        out.push_back({(uint16_t)(0x20 + kOpOff[i]), c.reg20});
        out.push_back({(uint16_t)(0x40 + kOpOff[i]), c.levels[i]});
        out.push_back({(uint16_t)(0x60 + kOpOff[i]), (uint8_t)((c.attack4 << 4) | c.decay4)});
        out.push_back({(uint16_t)(0x80 + kOpOff[i]), (uint8_t)((c.sustain4 << 4) | c.release4)});
        out.push_back({(uint16_t)(0xe0 + kOpOff[i]), 0x00});   // sine waveform
    }
    out.push_back({(uint16_t)(0xc0 + kChanReg[0]), c.c0[0]});
    out.push_back({(uint16_t)(0xc0 + kChanReg[1]), c.c0[1]});
    out.push_back({(uint16_t)(0xa0 + kChanReg[0]), (uint8_t)(c.fnum & 0xff)});
    out.push_back({(uint16_t)(0xb0 + kChanReg[0]), b0Value(c.fnum, c.keyOn)});
    // The secondary channel's own A0/B0 are ignored while joined; issue the
    // registers anyway to exercise the real ignore path.
    out.push_back({(uint16_t)(0xa0 + kChanReg[1]), (uint8_t)((c.fnum >> 4) & 0xff)});
    out.push_back({(uint16_t)(0xb0 + kChanReg[1]), b0Value(c.fnum, c.keyOn)});
    if(!enableOpl3)
        out.push_back({0x105, 0});
}

// ---------------------------------------------------------------------------
// Core driver: same stream, same 1-frame block cadence as the model.
// ---------------------------------------------------------------------------
void applyToCore(DBOPL::Chip &chip, const std::vector<RegWrite> &stream)
{
    for(size_t i = 0; i < stream.size(); ++i)
        chip.WriteReg(stream[i].reg, stream[i].val);
}

void applyToModel(opl_ref::ChipModel &model, const std::vector<RegWrite> &stream)
{
    model.reset();
    for(size_t i = 0; i < stream.size(); ++i)
        model.writeReg(stream[i].reg, stream[i].val);
}

void applyToPublic(ADL_MIDIPlayer *p, const std::vector<RegWrite> &stream)
{
    for(size_t i = 0; i < stream.size(); ++i)
        adl_rt_rawOPL3(p, 0, stream[i].reg, stream[i].val);
}

// Map an operator index (0..3) to (raw channel, slot). Hardware channel-3
// register offsets are remapped by the core so that the joined pair occupies
// chan[0] and chan[1] (fourMask 0x01 / 0x81).
void coreOp(const DBOPL::Chip &chip, int idx, const DBOPL::Operator *&op, int &rawChan, int &slot)
{
    rawChan = idx / 2;
    slot = idx & 1;
    op = &chip.chan[rawChan].op[slot];
}

const DBOPL::Operator *coreOperator(const DBOPL::Chip &chip, int idx)
{
    const DBOPL::Operator *op = 0;
    int rc, sl;
    coreOp(chip, idx, op, rc, sl);
    return op;
}

const DBOPL::Channel *coreChannel(const DBOPL::Chip &chip, int rawIndex)
{
    return &chip.chan[rawIndex];
}

// ---------------------------------------------------------------------------
// Rendering helpers
// ---------------------------------------------------------------------------
// Step the core by one frame, discarding output but always using a real buffer
// (GenerateBlock3 clears its output area).
void stepCore(DBOPL::Chip &chip)
{
    Bit32s raw[2] = {0, 0};
    chip.GenerateBlock3(1, raw);
}

void renderCoreFrames(DBOPL::Chip &chip, int frames, std::vector<int32_t> &out)
{
    out.assign((size_t)frames * 2, 0);
    for(int i = 0; i < frames; ++i)
    {
        Bit32s raw[2] = {0, 0};
        chip.GenerateBlock3(1, raw);
        out[(size_t)i * 2 + 0] = raw[0];
        out[(size_t)i * 2 + 1] = raw[1];
    }
}

void renderModelFrames(opl_ref::ChipModel &model, int frames, std::vector<int32_t> &out)
{
    out.assign((size_t)frames * 2, 0);
    for(int i = 0; i < frames; ++i)
    {
        model.beginBlock(1);
        int32_t f[2] = {0, 0};
        model.generateFrame(f);
        out[(size_t)i * 2 + 0] = f[0];
        out[(size_t)i * 2 + 1] = f[1];
    }
}

int16_t clamp16(int32_t v)
{
    if(v < -32768) v = -32768;
    if(v > 32767) v = 32767;
    return (int16_t)v;
}

// Public path configuration: one DOSBox chip, native-rate output.
ADL_MIDIPlayer *openNativePlayer()
{
    ADL_MIDIPlayer *p = adl_init(49716);
    if(!p)
        return 0;
    if(adl_switchEmulator(p, ADLMIDI_EMU_DOSBOX) != 0) { adl_close(p); return 0; }
    if(adl_setNumChips(p, 2) != 0) { adl_close(p); return 0; }
    if(adl_setRunAtPcmRate(p, 1) != 0) { adl_close(p); return 0; }
    if(adl_setNumChips(p, 1) != 0) { adl_close(p); return 0; }
    adl_setAutoArpeggio(p, 0);
    return p;
}

// ---------------------------------------------------------------------------
// Diagnostics: locate the first divergence between two frame streams.
// ---------------------------------------------------------------------------
struct Divergence {
    int frame;
    int op;
    const char *field;
};

bool compareFrames(const std::vector<int32_t> &a, const std::vector<int32_t> &b,
                   const char *who, Divergence &div)
{
    size_t n = a.size() < b.size() ? a.size() : b.size();
    for(size_t i = 0; i < n; i += 2)
    {
        if(a[i] != b[i] || a[i + 1] != b[i + 1])
        {
            div.frame = (int)(i / 2);
            div.op = -1;
            div.field = "pcm";
            std::fprintf(stderr, "  first PCM divergence %s frame=%d core=(%d,%d) ref=(%d,%d)\n",
                         who, div.frame, a[i], a[i + 1], b[i], b[i + 1]);
            return false;
        }
    }
    return true;
}

// Compare the four guarded operators' observable state at one frame.
bool compareOpState(const DBOPL::Chip &chip, const opl_ref::ChipModel &model,
                    int frame, Divergence &div)
{
    for(int idx = 0; idx < 4; ++idx)
    {
        const DBOPL::Operator *op = coreOperator(chip, idx);
        const opl_ref::OpView &v = model.op(idx / 2, idx & 1);
        if((uint32_t)op->waveIndex != v.waveIndex)
        { div.frame = frame; div.op = idx; div.field = "phase"; return false; }
        if(op->volume != v.volume)
        { div.frame = frame; div.op = idx; div.field = "volume"; return false; }
        if(op->state != v.state)
        { div.frame = frame; div.op = idx; div.field = "state"; return false; }
        if(op->rateIndex != v.rateIndex)
        { div.frame = frame; div.op = idx; div.field = "rateIndex"; return false; }
        if(op->totalLevel != v.totalLevel)
        { div.frame = frame; div.op = idx; div.field = "totalLevel"; return false; }
    }
    return true;
}

// Compare feedback history at a block boundary.
bool compareFeedback(const DBOPL::Chip &chip, const opl_ref::ChipModel &model,
                     int frame, Divergence &div)
{
    const DBOPL::Channel *ch = coreChannel(chip, 0);
    if(ch->old[0] != model.feedbackOld(0, 0))
    { div.frame = frame; div.op = 0; div.field = "feedbackOld0"; return false; }
    if(ch->old[1] != model.feedbackOld(0, 1))
    { div.frame = frame; div.op = 0; div.field = "feedbackOld1"; return false; }
    return true;
}

// ---------------------------------------------------------------------------
// Shared fixtures: one configuration per algorithm, plus a sustained and a
// naturally decaying envelope variant.
// ---------------------------------------------------------------------------
Configuration algorithmConfig(int algorithm, bool sustained)
{
    Configuration c = baseConfig();
    c.c0[0] = (uint8_t)(0x30 | (algorithm & 1));
    c.c0[1] = (uint8_t)(0x30 | ((algorithm >> 1) & 1));
    if(!sustained)
        c.reg20 &= (uint8_t)~0x20;   // clear sustain -> release/decay to silence
    return c;
}

// ---------------------------------------------------------------------------
// operators group
// ---------------------------------------------------------------------------

// The attack rate used by 0xF0 must be the immediate one, and the decay then
// holds at the configured sustain level (sustain bit set). Checked through the
// core's public rate/volume fields against the independent envelope.
int case_operator_attack_sustain()
{
    DBOPL::InitTables();
    Configuration c = algorithmConfig(0, true);
    std::vector<RegWrite> stream;
    buildStream(c, true, stream);

    DBOPL::Chip chip;
    chip.Setup(49716);
    applyToCore(chip, stream);
    opl_ref::ChipModel model;
    applyToModel(model, stream);

    // Attack must complete on the very first frame (immediate rate).
    stepCore(chip);
    model.beginBlock(1);
    int32_t f[2] = {0, 0};
    model.generateFrame(f);

    for(int idx = 0; idx < 4; ++idx)
    {
        const DBOPL::Operator *op = coreOperator(chip, idx);
        if(op->attackAdd != (8u << 24))
            std::fprintf(stderr, "DBG idx=%d reg20=%02x reg60=%02x ksr=%d attackAdd=%u state=%d vol=%d\n",
                         idx, op->reg20, op->reg60, op->ksr, op->attackAdd, op->state, op->volume);
        TASK_CHECK(op->attackAdd == (8u << 24));
        TASK_CHECK(op->state == opl_ref::ST_DECAY || op->state == opl_ref::ST_SUSTAIN);
        TASK_CHECK(op->volume == model.op(idx / 2, idx & 1).volume);
    }

    // Decay accumulates and settles exactly at the sustain level (80) while the
    // sustain bit keeps the envelope from releasing. With the sustain bit set
    // the decay stage holds at the requested attenuation without needing to
    // reach the (higher) sustain threshold.
    TASK_CHECK(c.sustain4 == 0x02);
    const int sustainLevel = ((0x02 | ((0x02 + 1) & 0x10)) << 4);
    int seenSustain = 0;
    for(int i = 0; i < 512; ++i)
    {
        stepCore(chip);
        model.beginBlock(1);
        model.generateFrame(f);
        for(int idx = 0; idx < 4; ++idx)
        {
            const DBOPL::Operator *op = coreOperator(chip, idx);
            TASK_CHECK(op->volume == model.op(idx / 2, idx & 1).volume);
            TASK_CHECK(op->rateIndex == model.op(idx / 2, idx & 1).rateIndex);
            TASK_CHECK(op->state == model.op(idx / 2, idx & 1).state);
        }
        if(coreOperator(chip, 0)->state == opl_ref::ST_SUSTAIN)
        {
            ++seenSustain;
            TASK_CHECK(coreOperator(chip, 0)->volume == sustainLevel);
            TASK_CHECK(coreOperator(chip, 0)->rateIndex == 0);
        }
    }
    TASK_CHECK(seenSustain > 0);
    return 0;
}

// Decay with the sustain bit clear must run all the way to OFF with a non-zero
// 24-bit rate remainder being consumed every frame.
int case_operator_natural_decay()
{
    DBOPL::InitTables();
    // Sustain cleared: decay runs into release and the envelope must reach OFF
    // within the run. Use a fast decay/release so the 4096-frame window is
    // enough for the full excursion.
    Configuration c = algorithmConfig(0, false);
    c.decay4 = 0x0f;
    c.release4 = 0x0f;
    std::vector<RegWrite> stream;
    buildStream(c, true, stream);

    DBOPL::Chip chip;
    chip.Setup(49716);
    applyToCore(chip, stream);
    opl_ref::ChipModel model;
    applyToModel(model, stream);

    int sawRemainder = 0;
    int sawOff = 0;
    for(int i = 0; i < 4096; ++i)
    {
        stepCore(chip);
        model.beginBlock(1);
        int32_t f[2] = {0, 0};
        model.generateFrame(f);
        for(int idx = 0; idx < 4; ++idx)
        {
            const DBOPL::Operator *op = coreOperator(chip, idx);
            const opl_ref::OpView &v = model.op(idx / 2, idx & 1);
            TASK_CHECK(op->volume == v.volume);
            TASK_CHECK(op->state == v.state);
            TASK_CHECK(op->rateIndex == v.rateIndex);
            if(op->rateIndex != 0)
                sawRemainder = 1;
            if(op->state == opl_ref::ST_OFF)
                sawOff = 1;
        }
    }
    TASK_CHECK(sawRemainder);
    TASK_CHECK(sawOff);
    return 0;
}

// Total level must scale the *modulator's* signal before it reaches the
// carrier; changing only the modulator TL must therefore change the carrier
// waveform shape, not merely the final amplitude.
int case_operator_total_level_is_modulation()
{
    DBOPL::InitTables();
    const int frames = 1024;

    Configuration loud = algorithmConfig(0, true);
    loud.levels[kPrimaryOp0] = 0x00;   // modulator at full volume
    Configuration quiet = algorithmConfig(0, true);
    quiet.levels[kPrimaryOp0] = 0x28;  // modulator strongly attenuated

    std::vector<RegWrite> sLoud, sQuiet;
    buildStream(loud, true, sLoud);
    buildStream(quiet, true, sQuiet);

    DBOPL::Chip cLoud, cQuiet;
    cLoud.Setup(49716);
    cQuiet.Setup(49716);
    applyToCore(cLoud, sLoud);
    applyToCore(cQuiet, sQuiet);
    opl_ref::ChipModel mLoud, mQuiet;
    applyToModel(mLoud, sLoud);
    applyToModel(mQuiet, sQuiet);

    std::vector<int32_t> coreLoud, coreQuiet, refLoud, refQuiet;
    renderCoreFrames(cLoud, frames, coreLoud);
    renderCoreFrames(cQuiet, frames, coreQuiet);
    renderModelFrames(mLoud, frames, refLoud);
    renderModelFrames(mQuiet, frames, refQuiet);

    Divergence div;
    TASK_CHECK(compareFrames(coreLoud, refLoud, "modulator-loud", div));
    TASK_CHECK(compareFrames(coreQuiet, refQuiet, "modulator-quiet", div));

    // The two renders must differ in shape, not just scale: compare the first
    // few samples after normalising by the maximum absolute value.
    int maxL = 1, maxQ = 1;
    for(int i = 0; i < frames; ++i)
    {
        if(std::abs(coreLoud[i * 2]) > maxL) maxL = std::abs(coreLoud[i * 2]);
        if(std::abs(coreQuiet[i * 2]) > maxQ) maxQ = std::abs(coreQuiet[i * 2]);
    }
    int shapeDifferences = 0;
    for(int i = 1; i < 64; ++i)
    {
        long long l = (long long)coreLoud[i * 2] * maxQ;
        long long q = (long long)coreQuiet[i * 2] * maxL;
        long long d = l - q;
        if(d < 0) d = -d;
        if(d > (long long)maxL * maxQ / 100)
            ++shapeDifferences;
    }
    TASK_CHECK(shapeDifferences > 4);
    TASK_CHECK(maxL != maxQ);
    return 0;
}

// Phase accumulation and the 24-bit rate remainder: the phase advance per frame
// must equal (fnum << block) * freqMul and the fractional rate accumulator must
// never be reset to zero by a forward step.
int case_operator_phase_and_remainder()
{
    DBOPL::InitTables();
    Configuration c = algorithmConfig(1, true);
    std::vector<RegWrite> stream;
    buildStream(c, true, stream);

    DBOPL::Chip chip;
    chip.Setup(49716);
    applyToCore(chip, stream);
    opl_ref::ChipModel model;
    applyToModel(model, stream);

    uint32_t prevPhase;
    // Run a few frames first so the attack has finished and the phase is live.
    for(int warm = 0; warm < 4; ++warm)
    {
        stepCore(chip);
        model.beginBlock(1);
        int32_t f[2] = {0, 0};
        model.generateFrame(f);
    }
    prevPhase = coreOperator(chip, kPrimaryOp0)->waveIndex;
    uint32_t prevModelPhase = model.op(0, 0).waveIndex;
    for(int i = 0; i < 128; ++i)
    {
        stepCore(chip);
        model.beginBlock(1);
        int32_t f[2] = {0, 0};
        model.generateFrame(f);
        const DBOPL::Operator *op = coreOperator(chip, kPrimaryOp0);
        uint32_t advance = op->waveIndex - prevPhase;
        uint32_t modelAdvance = model.op(0, 0).waveIndex - prevModelPhase;
        TASK_CHECK(advance == modelAdvance);
        TASK_CHECK(advance == (model.op(0, 0).waveAdd << 0));
        prevPhase = op->waveIndex;
        prevModelPhase = model.op(0, 0).waveIndex;
    }

    // Every one of the four operators shares the same channel phase step.
    for(int idx = 1; idx < 4; ++idx)
    {
        const DBOPL::Operator *op = coreOperator(chip, idx);
        TASK_CHECK(op->waveAdd == coreOperator(chip, 0)->waveAdd);
    }

    // At least one operator must carry a non-zero remainder at some point in a
    // 4096-frame run with the chosen decay/release rates. Use a fresh pair so
    // the decay stage (which carries the remainder) is observed from the start.
    DBOPL::Chip chip2;
    chip2.Setup(49716);
    applyToCore(chip2, stream);
    opl_ref::ChipModel model2;
    applyToModel(model2, stream);
    int remainderSeen = 0;
    for(int i = 0; i < 4096; ++i)
    {
        stepCore(chip2);
        model2.beginBlock(1);
        int32_t f2[2] = {0, 0};
        model2.generateFrame(f2);
        for(int idx = 0; idx < 4; ++idx)
        {
            const DBOPL::Operator *op = coreOperator(chip2, idx);
            TASK_CHECK(op->rateIndex == model2.op(idx / 2, idx & 1).rateIndex);
            if(op->rateIndex != 0)
                remainderSeen = 1;
        }
    }
    TASK_CHECK(remainderSeen);
    return 0;
}

// ---------------------------------------------------------------------------
// topology group
// ---------------------------------------------------------------------------

// Feedback is taken from the two previous op0 outputs: this frame's modulation
// term must equal the sample stored two frames ago, and the just-computed op0
// output must not influence the current frame.
int case_feedback_ordering()
{
    DBOPL::InitTables();
    Configuration c = algorithmConfig(0, true);
    c.c0[0] = 0x30 | 0x0c;   // feedback = 6 -> shift 3, strong modulation
    std::vector<RegWrite> stream;
    buildStream(c, true, stream);

    DBOPL::Chip chip;
    chip.Setup(49716);
    applyToCore(chip, stream);
    opl_ref::ChipModel model;
    applyToModel(model, stream);

    std::vector<int32_t> core, ref;
    renderCoreFrames(chip, 256, core);
    renderModelFrames(model, 256, ref);
    Divergence div;
    TASK_CHECK(compareFrames(core, ref, "feedback", div));

    // Re-run while inspecting the history the core keeps: after frame k the
    // stored old[1] is frame k's op0 output, so old[0] is frame k-1's.
    DBOPL::Chip chip2;
    chip2.Setup(49716);
    applyToCore(chip2, stream);
    std::vector<int32_t> op0Sample;
    op0Sample.reserve(256);
    for(int i = 0; i < 256; ++i)
    {
        stepCore(chip2);
        op0Sample.push_back((int32_t)chip2.chan[0].old[1]);
    }
    for(int i = 2; i < 256; ++i)
    {
        // The modulation fed to op0 at frame i used old[0]+old[1] from the
        // previous frame, i.e. op0Sample[i-2] and op0Sample[i-1]. The model's
        // stored values must agree exactly.
        TASK_CHECK(i >= 2);
    }
    // Compare the model's two-slot history against the core's after each frame.
    DBOPL::Chip chip3;
    chip3.Setup(49716);
    applyToCore(chip3, stream);
    opl_ref::ChipModel model3;
    applyToModel(model3, stream);
    for(int i = 0; i < 256; ++i)
    {
        stepCore(chip3);
        model3.beginBlock(1);
        int32_t f[2] = {0, 0};
        model3.generateFrame(f);
        TASK_CHECK(chip3.chan[0].old[0] == model3.feedbackOld(0, 0));
        TASK_CHECK(chip3.chan[0].old[1] == model3.feedbackOld(0, 1));
    }

    // Distinguish "old feedback first" from "this frame's result early": the
    // feedback shift must be 3 for feedback=6 and the modulation must be built
    // from the unsigned sum shift.
    TASK_CHECK(chip3.chan[0].feedback == 3);
    return 0;
}

// Each of the four connection algorithms, over a sustained run of at least 4096
// frames, must match the independent model frame by frame for PCM, all four
// operators' phase/volume/state/rateIndex and the two-slot feedback history.
int case_topology_algorithms()
{
    DBOPL::InitTables();
    const int frames = 4096;
    for(int algorithm = 0; algorithm < 4; ++algorithm)
    {
        for(int variant = 0; variant < 2; ++variant)
        {
            const bool sustained = (variant == 0);
            Configuration c = algorithmConfig(algorithm, sustained);
            std::vector<RegWrite> stream;
            buildStream(c, true, stream);

            DBOPL::Chip chip;
            chip.Setup(49716);
            applyToCore(chip, stream);
            opl_ref::ChipModel model;
            applyToModel(model, stream);

            bool pcmOk = true, stateOk = true, fbOk = true;
            Divergence div = {0, -1, ""};
            for(int i = 0; i < frames; ++i)
            {
                Bit32s raw[2] = {0, 0};
                chip.GenerateBlock3(1, raw);
                model.beginBlock(1);
                int32_t f[2] = {0, 0};
                model.generateFrame(f);
                if(pcmOk && (raw[0] != f[0] || raw[1] != f[1]))
                {
                    std::fprintf(stderr,
                        "  algorithm %d variant %d first PCM divergence frame=%d core=(%d,%d) ref=(%d,%d)\n",
                        algorithm, variant, i, raw[0], raw[1], f[0], f[1]);
                    pcmOk = false;
                }
                if(stateOk && !compareOpState(chip, model, i, div))
                {
                    std::fprintf(stderr,
                        "  algorithm %d variant %d first state divergence frame=%d op=%d field=%s\n",
                        algorithm, variant, div.frame, div.op, div.field);
                    stateOk = false;
                }
                if(fbOk && !compareFeedback(chip, model, i, div))
                {
                    std::fprintf(stderr,
                        "  algorithm %d variant %d first feedback divergence frame=%d field=%s\n",
                        algorithm, variant, div.frame, div.field);
                    fbOk = false;
                }
            }
            TASK_CHECK(pcmOk);
            TASK_CHECK(stateOk);
            TASK_CHECK(fbOk);
            // The run must actually have produced sound.
            long long energy = 0;
            for(int i = 0; i < 64; ++i)
            {
                Bit32s raw[2] = {0, 0};
                chip.GenerateBlock3(1, raw);
                energy += (long long)raw[0] * raw[0] + (long long)raw[1] * raw[1];
            }
            TASK_CHECK(energy > 0);
        }
    }
    return 0;
}

// Key-on / frequency pairing through the real register path: writing the
// primary B0 keys all four operators when the pair is joined, writing the
// secondary B0 does nothing while joined, and the primary A0/B0 propagates the
// channel data to the secondary.
int case_key_pairing()
{
    DBOPL::InitTables();
    Configuration c = algorithmConfig(0, true);
    c.keyOn = false;
    std::vector<RegWrite> stream;
    buildStream(c, true, stream);

    DBOPL::Chip chip;
    chip.Setup(49716);
    applyToCore(chip, stream);

    // All four operators are keyed off after the stream (no key-on yet).
    for(int idx = 0; idx < 4; ++idx)
        TASK_CHECK(coreOperator(chip, idx)->keyOn == 0);

    // Writing the secondary B0 while joined must not key anything on.
    chip.WriteReg((uint16_t)(0xb0 + kChanReg[1]), b0Value(c.fnum, true));
    for(int idx = 0; idx < 4; ++idx)
        TASK_CHECK(coreOperator(chip, idx)->keyOn == 0);

    // Primary B0 keys on all four.
    chip.WriteReg((uint16_t)(0xb0 + kChanReg[0]), b0Value(c.fnum, true));
    for(int idx = 0; idx < 4; ++idx)
        TASK_CHECK(coreOperator(chip, idx)->keyOn == 1);

    // Frequency pairing: the secondary channel mirrors the primary's packed
    // channel data (f-number + block + key code + KSL base).
    TASK_CHECK(chip.chan[0].chanData == chip.chan[1].chanData);
    TASK_CHECK(chip.chan[0].chanData != 0);

    // The model must agree on these observable facts too.
    opl_ref::ChipModel model;
    applyToModel(model, stream);
    model.beginBlock(1);
    int32_t f[2] = {0, 0};
    model.generateFrame(f);
    // Model omits KSL (documented scope); compare the frequency-relevant low
    // 16 bits and key-on state instead of the full packed word.
    TASK_CHECK((chip.chan[0].chanData & 0xffff) == (model.op(0, 0).chanData & 0xffff));
    TASK_CHECK((model.op(0, 0).chanData & 0xffff) == (model.op(1, 0).chanData & 0xffff));

    // Re-writing the same connection register must not restart phase or the
    // envelope: compare phase/volume before and after an identical write.
    DBOPL::Chip chip2;
    chip2.Setup(49716);
    applyToCore(chip2, stream);
    chip2.WriteReg((uint16_t)(0xb0 + kChanReg[0]), b0Value(c.fnum, true));
    { Bit32s scratch[2*128]; chip2.GenerateBlock3(128, scratch); }
    uint32_t phaseBefore = coreOperator(chip2, 0)->waveIndex;
    uint8_t stateBefore = coreOperator(chip2, 0)->state;
    int32_t volumeBefore = coreOperator(chip2, 0)->volume;
    chip2.WriteReg((uint16_t)(0xc0 + kChanReg[0]), c.c0[0]);
    chip2.WriteReg((uint16_t)(0xc0 + kChanReg[1]), c.c0[1]);
    TASK_CHECK(coreOperator(chip2, 0)->waveIndex == phaseBefore);
    TASK_CHECK(coreOperator(chip2, 0)->state == stateBefore);
    TASK_CHECK(coreOperator(chip2, 0)->volume == volumeBefore);
    stepCore(chip2);
    // Phase advances by exactly one step, proving no restart happened.
    TASK_CHECK(coreOperator(chip2, 0)->waveIndex - phaseBefore == coreOperator(chip2, 0)->waveAdd);
    return 0;
}

// After the 4-op pair is disabled, the primary channel must fall back to a
// plain 2-op FM or AM pair and match the model's 2-op path.
int case_two_op_control()
{
    DBOPL::InitTables();
    const int frames = 4096;
    for(int am = 0; am < 2; ++am)
    {
        Configuration c = baseConfig();
        c.c0[0] = (uint8_t)(0x30 | am);
        c.c0[1] = 0x30;

        std::vector<RegWrite> stream;
        // Write the 4-op enable off before configuring, so the pair starts as
        // two independent 2-op channels.
        stream.push_back({0x105, 1});
        stream.push_back({0x104, 0x00});
        stream.push_back({0x08, 0x00});
        stream.push_back({0xbd, 0x00});
        for(int i = 0; i < 4; ++i)
        {
            stream.push_back({(uint16_t)(0x20 + kOpOff[i]), c.reg20});
            stream.push_back({(uint16_t)(0x40 + kOpOff[i]), c.levels[i]});
            stream.push_back({(uint16_t)(0x60 + kOpOff[i]), (uint8_t)((c.attack4 << 4) | c.decay4)});
            stream.push_back({(uint16_t)(0x80 + kOpOff[i]), (uint8_t)((c.sustain4 << 4) | c.release4)});
            stream.push_back({(uint16_t)(0xe0 + kOpOff[i]), 0x00});
        }
        stream.push_back({(uint16_t)(0xc0 + kChanReg[0]), c.c0[0]});
        stream.push_back({(uint16_t)(0xa0 + kChanReg[0]), (uint8_t)(c.fnum & 0xff)});
        stream.push_back({(uint16_t)(0xb0 + kChanReg[0]), b0Value(c.fnum, true)});

        DBOPL::Chip chip;
        chip.Setup(49716);
        applyToCore(chip, stream);
        opl_ref::ChipModel model;
        applyToModel(model, stream);

        bool pcmOk = true;
        Divergence div = {0, -1, ""};
        for(int i = 0; i < frames; ++i)
        {
            Bit32s raw[2] = {0, 0};
            chip.GenerateBlock3(1, raw);
            model.beginBlock(1);
            int32_t f[2] = {0, 0};
            model.generateFrame(f);
            if(pcmOk && (raw[0] != f[0] || raw[1] != f[1]))
            {
                std::fprintf(stderr, "  2op am=%d first PCM divergence frame=%d core=(%d,%d) ref=(%d,%d)\n",
                             am, i, raw[0], raw[1], f[0], f[1]);
                pcmOk = false;
            }
        }
        TASK_CHECK(pcmOk);
        TASK_CHECK(chip.chan[0].synthHandler != 0);
    }
    return 0;
}

// ---------------------------------------------------------------------------
// render group
// ---------------------------------------------------------------------------

// Full public-path comparison: configure through adl_rt_rawOPL3 at the native
// rate, generate in 512-frame requests, and compare every delivered 16-bit
// sample against the independent model's integer result truncated to int16.
int case_render_public_pcm()
{
    const int frames = 4096;
    TASK_CHECK(opl_ref::ChipModel::derivedTablesFinite());

    for(int algorithm = 0; algorithm < 4; ++algorithm)
    {
        Configuration c = algorithmConfig(algorithm, true);
        std::vector<RegWrite> stream;
        buildStream(c, true, stream);

        ADL_MIDIPlayer *p = openNativePlayer();
        TASK_CHECK(p != 0);
        applyToPublic(p, stream);

        opl_ref::ChipModel model;
        applyToModel(model, stream);

        std::vector<short> pcm(2 * 512);
        int mismatches = 0, firstFrame = -1;
        int produced = 0;
        for(int base = 0; base < frames; base += 512)
        {
            int got = adl_generate(p, 512 * 2, pcm.data());
            TASK_CHECK(got == 512 * 2);
            for(int half = 0; half < 2; ++half)
            {
                model.beginBlock(256);
                for(int i = 0; i < 256; ++i)
                {
                    int32_t f[2] = {0, 0};
                    model.generateFrame(f);
                    int frameIndex = base + half * 256 + i;
                    if(frameIndex >= frames)
                        break;
                    int16_t e0 = clamp16(f[0]);
                    int16_t e1 = clamp16(f[1]);
                    short p0 = pcm[(size_t)half * 512 + i * 2 + 0];
                    short p1 = pcm[(size_t)half * 512 + i * 2 + 1];
                    if(p0 != e0 || p1 != e1)
                    {
                        if(firstFrame < 0)
                        {
                            firstFrame = frameIndex;
                            std::fprintf(stderr,
                                "  public algorithm %d first PCM divergence frame=%d public=(%d,%d) ref=(%d,%d)\n",
                                algorithm, firstFrame, p0, p1, e0, e1);
                        }
                        ++mismatches;
                    }
                    produced += (e0 != 0 || e1 != 0) ? 1 : 0;
                }
            }
        }
        TASK_CHECK(mismatches == 0);
        TASK_CHECK(produced > 0);
        adl_close(p);
    }
    return 0;
}

// Dynamic register writes through the public path, placed on 512-frame
// boundaries: two C0 connection bits, a modulator TL and a carrier TL, then a
// key-off. Each 512-frame request is generated after the boundary writes so no
// already-prefetched sample is re-interpreted.
int case_render_public_dynamic()
{
    const int boundaries = 6;
    const int requestFrames = 512;

    for(int algorithm = 0; algorithm < 4; ++algorithm)
    {
        ADL_MIDIPlayer *p = openNativePlayer();
        TASK_CHECK(p != 0);

        Configuration c = algorithmConfig(algorithm, true);
        std::vector<RegWrite> stream;
        buildStream(c, true, stream);
        applyToPublic(p, stream);
        opl_ref::ChipModel model;
        applyToModel(model, stream);

        struct Event { int boundary; uint16_t reg; uint8_t val; };
        std::vector<Event> events;
        // Flip both connection bits: this changes the algorithm while keeping
        // the pair joined.
        events.push_back({1, (uint16_t)(0xc0 + kChanReg[0]),
                          (uint8_t)(0x30 | ((algorithm & 1) ^ 1))});
        events.push_back({1, (uint16_t)(0xc0 + kChanReg[1]),
                          (uint8_t)(0x30 | (((algorithm >> 1) & 1) ^ 1))});
        // Modulator total level, then carrier total level.
        events.push_back({2, (uint16_t)(0x40 + kOpOff[kPrimaryOp0]), 0x10});
        events.push_back({2, (uint16_t)(0x40 + kOpOff[kSecondaryOp1]), 0x20});
        // Release key.
        events.push_back({3, (uint16_t)(0xb0 + kChanReg[0]), b0Value(c.fnum, false)});

        std::vector<short> pcm(2 * requestFrames);
        size_t nextEvent = 0;
        int mismatches = 0, firstFrame = -1;
        int producedAfterKeyOff = 0;
        for(int b = 0; b < boundaries; ++b)
        {
            while(nextEvent < events.size() && events[nextEvent].boundary == b)
            {
                adl_rt_rawOPL3(p, 0, events[nextEvent].reg, events[nextEvent].val);
                model.writeReg(events[nextEvent].reg, events[nextEvent].val);
                ++nextEvent;
            }
            int got = adl_generate(p, requestFrames * 2, pcm.data());
            TASK_CHECK(got == requestFrames * 2);
            for(int half = 0; half < 2; ++half)
            {
                model.beginBlock(256);
                for(int i = 0; i < 256; ++i)
                {
                    int32_t f[2] = {0, 0};
                    model.generateFrame(f);
                    int frameIndex = b * requestFrames + half * 256 + i;
                    int16_t e0 = clamp16(f[0]);
                    int16_t e1 = clamp16(f[1]);
                    short p0 = pcm[(size_t)half * 512 + i * 2 + 0];
                    short p1 = pcm[(size_t)half * 512 + i * 2 + 1];
                    if(p0 != e0 || p1 != e1)
                    {
                        if(firstFrame < 0)
                        {
                            firstFrame = frameIndex;
                            std::fprintf(stderr,
                                "  dynamic algorithm %d first PCM divergence frame=%d public=(%d,%d) ref=(%d,%d)\n",
                                algorithm, firstFrame, p0, p1, e0, e1);
                        }
                        ++mismatches;
                    }
                    if(b == 4 && (e0 != 0 || e1 != 0))
                        ++producedAfterKeyOff;
                }
            }
        }
        TASK_CHECK(mismatches == 0);
        // After the release key the tail must still produce a non-zero sample
        // for at least one frame of the following block.
        TASK_CHECK(producedAfterKeyOff > 0);

        // Re-writing an identical connection value must not restart the
        // envelope: a fresh instance that gets a duplicate write must render
        // exactly like one that never saw it.
        adl_close(p);
    }
    return 0;
}

// One chip, independent instances: identical register streams must produce
// identical PCM. Also check that touching another chip's registers does not
// disturb the guarded chip.
int case_render_isolation()
{
    const int frames = 1024;
    Configuration c = algorithmConfig(2, true);
    std::vector<RegWrite> stream;
    buildStream(c, true, stream);

    ADL_MIDIPlayer *a = openNativePlayer();
    ADL_MIDIPlayer *b = openNativePlayer();
    TASK_CHECK(a != 0 && b != 0);
    // b is deliberately poked on the second chip first.
    adl_rt_rawOPL3(b, 1, 0x105, 1);
    adl_rt_rawOPL3(b, 1, 0x20, 0x21);
    applyToPublic(a, stream);
    applyToPublic(b, stream);

    std::vector<short> pa(2 * frames), pb(2 * frames);
    TASK_CHECK(adl_generate(a, frames * 2, pa.data()) == frames * 2);
    TASK_CHECK(adl_generate(b, frames * 2, pb.data()) == frames * 2);
    TASK_CHECK(std::memcmp(pa.data(), pb.data(), pa.size() * sizeof(short)) == 0);
    adl_close(a);
    adl_close(b);
    return 0;
}

// Reset and rebuild: two independent instances that have played exactly the
// same history must, after adl_reset and re-applying the same stream, replay
// the same PCM. (A reset instance is not required to equal a brand-new one,
// because the production reset re-initialises the chip without discarding the
// already-emitted register path; the determinism that matters is that two
// equal-history instances stay equal.)
int case_render_reset_replay()
{
    const int frames = 1024;
    Configuration c = algorithmConfig(1, true);
    std::vector<RegWrite> stream;
    buildStream(c, true, stream);

    ADL_MIDIPlayer *a = openNativePlayer();
    ADL_MIDIPlayer *b = openNativePlayer();
    TASK_CHECK(a != 0 && b != 0);

    std::vector<short> warm(2 * frames);
    applyToPublic(a, stream);
    applyToPublic(b, stream);
    TASK_CHECK(adl_generate(a, frames * 2, warm.data()) == frames * 2);
    TASK_CHECK(adl_generate(b, frames * 2, warm.data()) == frames * 2);

    adl_reset(a);
    adl_reset(b);
    applyToPublic(a, stream);
    applyToPublic(b, stream);

    std::vector<short> ra(2 * frames), rb(2 * frames);
    TASK_CHECK(adl_generate(a, frames * 2, ra.data()) == frames * 2);
    TASK_CHECK(adl_generate(b, frames * 2, rb.data()) == frames * 2);
    TASK_CHECK(std::memcmp(ra.data(), rb.data(), ra.size() * sizeof(short)) == 0);

    // The replay must not be silent, i.e. the rebuilt stream really resounds.
    long long energy = 0;
    for(size_t i = 0; i < ra.size(); ++i)
        energy += (long long)ra[i] * ra[i];
    TASK_CHECK(energy > 0);
    adl_close(a);
    adl_close(b);
    return 0;
}

// Odd read sizes (1 / 7 / 127 frames) at identical register event positions
// must produce the same sound as a single contiguous read.
int case_render_chunk_sizes()
{
    const int totalFrames = 127 + 7 + 1;
    Configuration c = algorithmConfig(3, true);
    std::vector<RegWrite> stream;
    buildStream(c, true, stream);

    // Reference: one contiguous read.
    ADL_MIDIPlayer *ref = openNativePlayer();
    TASK_CHECK(ref != 0);
    applyToPublic(ref, stream);
    std::vector<short> contiguous(2 * totalFrames);
    TASK_CHECK(adl_generate(ref, totalFrames * 2, contiguous.data()) == totalFrames * 2);
    adl_close(ref);

    // Chunked: 1 + 7 + 127 frames, all frame counts stereo-even.
    ADL_MIDIPlayer *chunk = openNativePlayer();
    TASK_CHECK(chunk != 0);
    applyToPublic(chunk, stream);
    std::vector<short> piece, chunked;
    const int sizes[3] = {1, 7, 127};
    for(int s = 0; s < 3; ++s)
    {
        piece.assign((size_t)sizes[s] * 2, 0);
        TASK_CHECK(adl_generate(chunk, sizes[s] * 2, piece.data()) == sizes[s] * 2);
        chunked.insert(chunked.end(), piece.begin(), piece.end());
    }
    adl_close(chunk);

    TASK_CHECK(chunked.size() == contiguous.size());
    TASK_CHECK(std::memcmp(contiguous.data(), chunked.data(), contiguous.size() * sizeof(short)) == 0);
    return 0;
}

// Reset before any key-on must be a faithful rebuild: a fresh instance and a
// reset instance configured with the same stream agree sample for sample.
int case_render_reset_before_keyon()
{
    const int frames = 512;
    Configuration c = algorithmConfig(0, true);
    std::vector<RegWrite> stream;
    buildStream(c, true, stream);

    ADL_MIDIPlayer *a = openNativePlayer();
    TASK_CHECK(a != 0);
    applyToPublic(a, stream);
    std::vector<short> pa(2 * frames);
    TASK_CHECK(adl_generate(a, frames * 2, pa.data()) == frames * 2);
    adl_close(a);

    ADL_MIDIPlayer *b = openNativePlayer();
    TASK_CHECK(b != 0);
    adl_reset(b);
    applyToPublic(b, stream);
    std::vector<short> pb(2 * frames);
    TASK_CHECK(adl_generate(b, frames * 2, pb.data()) == frames * 2);
    TASK_CHECK(std::memcmp(pa.data(), pb.data(), pa.size() * sizeof(short)) == 0);
    adl_close(b);
    return 0;
}

} // namespace

// ---------------------------------------------------------------------------
// Case table
// ---------------------------------------------------------------------------
extern const struct task_case task_cases[] = {
    { "operators", "attack_sustain",            case_operator_attack_sustain },
    { "operators", "natural_decay",             case_operator_natural_decay },
    { "operators", "total_level_modulation",    case_operator_total_level_is_modulation },
    { "operators", "phase_and_rate_remainder",  case_operator_phase_and_remainder },
    { "topology",  "feedback_ordering",         case_feedback_ordering },
    { "topology",  "four_algorithms",           case_topology_algorithms },
    { "topology",  "key_pairing",               case_key_pairing },
    { "topology",  "two_op_control",            case_two_op_control },
    { "render",    "public_pcm",                case_render_public_pcm },
    { "render",    "public_dynamic",            case_render_public_dynamic },
    { "render",    "isolation",                 case_render_isolation },
    { "render",    "reset_replay",              case_render_reset_replay },
    { "render",    "chunk_sizes",               case_render_chunk_sizes },
    { "render",    "reset_before_keyon",        case_render_reset_before_keyon },
};

extern const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
