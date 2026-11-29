#ifndef OPL_REFERENCE_HPP
#define OPL_REFERENCE_HPP
/*
 * Independent, integer-exact reference model for the four-operator OPL3
 * synthesis path in libADLMIDI's DOSBox-derived core.
 *
 * This header depends on nothing from the production library. Every synthesis
 * table (half-step sine, exponential amplitude quantisation, frequency
 * multipliers, envelope rate increments and fitted attack rates) is rebuilt in
 * opl_reference.cpp from the underlying mathematical definitions. No
 * production table is read and no production sample routine is called to
 * produce an expectation.
 *
 * Scope of the model:
 *   - sine waveform only (waveform-select value 0)
 *   - no LFO (tremolo and vibrato left disabled by the fixtures), no rhythm
 *     mode, no key-scale-level attenuation (0x40 bits 6-7 kept clear)
 *   - one chip at the 49716 Hz native rate
 *   - the four OPL3 connection algorithms FMFM / AMFM / FMAM / AMAM
 *   - the plain two-operator FM and AM modes used by the post-split control
 *
 * The guarded register pair is OPL3 four-operator channels 0 and 3 (the first
 * hardware 4-op pair). "channel 0" below is raw channel 0 (operator registers
 * 0x00/0x03, channel registers 0xA0/0xB0/0xC0); "channel 1" is raw channel 3
 * (operator registers 0x08/0x0B, channel registers 0xA3/0xB3/0xC3).
 *
 * The model is driven one block at a time to mirror the core's generation
 * loop. beginBlock() applies the core's per-block prepare (refresh
 * currentLevel and waveCurrent, decide the channel's Silent() early-out);
 * generateFrame() then advances exactly one stereo frame without re-preparing,
 * which is what the production block loop does. Callers that compare against a
 * core driven with GenerateBlock3(1) call beginBlock() before every frame;
 * callers comparing against the 256-frame public block call beginBlock() at
 * the start of each 256-frame window.
 *
 * Feedback ordering matches the core:
 *
 *     mod    = (uint32)(old[0] + old[1]) >> feedback
 *     old[0] = old[1]
 *     old[1] = op0.GetSample(mod)      // this frame's op0 result
 *     am     = old[0]                   // op0's *previous* result
 *
 * so the AM / first modulation term is the older stored sample and this
 * frame's op0 output is only seen on the following frame. Envelope arithmetic
 * (attack / decay / release with its 24-bit rate remainder) and total-level
 * attenuation are evaluated inside each operator before its waveform lookup,
 * so they modulate the signal instead of being applied as a final gain.
 */

#include <stdint.h>
#include <stddef.h>

namespace opl_ref {

enum { CHIP_RATE = 49716 };

// Numerically identical to the core's operator state enumeration.
enum State { ST_OFF = 0, ST_RELEASE = 1, ST_SUSTAIN = 2, ST_DECAY = 3, ST_ATTACK = 4 };

// Rate-dependent tables for the fixed native rate.
struct RateTables {
    uint32_t freqMul[16];
    uint32_t linear[76];
    uint32_t attack[76];
};

// Per-operator externally visible state after a frame.
struct OpView {
    uint32_t waveIndex;     // phase accumulator after the frame
    uint32_t waveAdd;
    int32_t  volume;        // envelope volume, 0..511 (total level excluded)
    int32_t  totalLevel;
    int32_t  currentLevel;
    int32_t  sustainLevel;
    uint8_t  state;
    uint32_t rateIndex;     // 24-bit rate remainder
    uint32_t attackAdd, decayAdd, releaseAdd;
    uint32_t chanData;
};

class ChipModel {
public:
    ChipModel();

    // Power-on state of a freshly reset guarded chip: operators in release
    // with full attenuation, phase parked at the sine start, no key-on.
    void reset();

    // Raw OPL register write. Only the guarded pair's registers are modelled;
    // all other addresses are ignored (the fixtures never touch them).
    void writeReg(uint16_t reg, uint8_t val);

    // Block boundary: mirror the core's per-channel prepare and Silent()
    // decision. Must be called once before the first generateFrame() of a
    // block of the given length.
    void beginBlock(uint32_t frames);
    uint32_t blockLength() const { return m_blockFrames; }

    // Emit one stereo frame; valid only after beginBlock().
    void generateFrame(int32_t out[2]);

    // Informational: the current block length, and whether the last beginBlock
    // found the guarded pair silent (used by the diagnostics only).
    bool blockSilent() const { return m_blockSilent[0]; }

    const OpView &op(int channel, int slot) const;      // channel 0/1, slot 0/1
    int32_t feedbackOld(int channel, int index) const;  // index 0/1

    int  algorithm() const;       // 0..3 when joined, -1 otherwise
    bool fourOpJoined() const;
    bool opl3Active() const { return m_opl3; }
    uint8_t regC0(int channel) const { return m_ch[channel].regC0; }

    // True when every floating intermediate used to build the derived tables
    // is finite. Checked by the tests before any floating comparison.
    static bool derivedTablesFinite();

private:
    struct Op {
        uint32_t waveIndex = 0;
        uint32_t waveAdd = 0;
        uint32_t waveCurrent = 0;
        uint32_t chanData = 0;
        uint32_t freqMul = 0;
        int32_t  sustainLevel = 0;
        int32_t  totalLevel = 0;
        int32_t  currentLevel = 511;
        int32_t  volume = 511;
        uint32_t attackAdd = 0, decayAdd = 0, releaseAdd = 0;
        uint32_t rateIndex = 0;
        uint8_t  rateZero = 0x1f;
        uint8_t  keyOn = 0;
        uint8_t  reg20 = 0, reg40 = 0, reg60 = 0, reg80 = 0, regE0 = 0;
        uint8_t  state = ST_RELEASE;
        uint8_t  ksr = 0;
    };
    struct Chan {
        Op op[2];
        uint32_t chanData = 0;
        int32_t  old[2] = {0, 0};
        uint8_t  regB0 = 0;
        uint8_t  regC0 = 0;
        int16_t  maskLeft = 0;
        int16_t  maskRight = 0;
        int32_t  panLeft = 46340;
        int32_t  panRight = 46340;
    };

    Chan m_ch[2];
    OpView m_view[2][2];
    uint8_t m_reg104 = 0;
    uint8_t m_reg08 = 0;
    bool m_opl3 = false;
    bool m_blockSilent[2] = {false, false};
    uint32_t m_blockFrames = 0;

    // Rate tables are rate-dependent but this model is fixed at CHIP_RATE, so
    // they are derived once per instance from the formulas.
    RateTables m_rates;

    void updateAttenuation(Op &o);
    void updateFrequency(Op &o);
    void updateRates(Op &o);
    void updateAttack(Op &o);
    void updateDecay(Op &o);
    void updateRelease(Op &o);
    void setState(Op &o, uint8_t s);
    void prepare(Op &o);
    void keyOnOp(Op &o, uint8_t mask);
    void keyOffOp(Op &o, uint8_t mask);
    bool silent(const Op &o) const;
    int32_t forwardVolume(Op &o);
    uint32_t forwardWave(Op &o);
    int32_t rateForward(Op &o, uint32_t add);
    int32_t envelopeStep(Op &o);
    int32_t getSample(Op &o, int32_t modulation);
    int32_t getWave(uint32_t index, uint32_t vol) const;

    void writeA0(int channel, uint8_t val);
    void writeB0(int channel, uint8_t val);
    void writeC0(int channel, uint8_t val);
    void updateFrequencyChannel(int channel, uint8_t fourOp);
    void setChanData(int channel, uint32_t data);
    uint8_t fourOpBits(int channel) const;
    uint8_t feedbackShift(int channel) const;
    int algorithmFromRegs() const;

    bool pairSilent(int algo) const;
    void renderJoined(int32_t out[2]);
    void renderTwoOp(int channel, int32_t out[2]);
    void refreshViews();
    void resetOperator(Op &o);
};

} // namespace opl_ref
#endif
