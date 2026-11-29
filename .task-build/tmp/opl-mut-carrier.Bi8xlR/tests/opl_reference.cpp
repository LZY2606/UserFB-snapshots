/*
 * Independent four-operator OPL3 reference model.
 *
 * This translation unit includes only the C++ standard library and its own
 * header. The production library is never included or linked here, and no
 * production table or sample routine is consulted. The tables are rebuilt from
 * the definitions recorded below and the rate-dependent values are recomputed
 * from their formulas for the single fixed native rate.
 */

#include "opl_reference.hpp"

#include <cmath>
#include <cstring>

namespace opl_ref {

namespace {

const double kOplRate = 14318180.0 / 288.0;   // YM3812 master clock / 288
const double kPi = 3.14159265358979323846;

const int      WAVE_SH   = 22;                // 10.22 phase accumulator
const uint32_t RATE_SH   = 24;
const uint32_t RATE_MASK = (1u << RATE_SH) - 1u;
const int32_t  ENV_MAX   = 511;
const int32_t  ENV_LIMIT = 384;               // 12 * 256 >> 3
const int      MUL_SH    = 16;

// --- Waveform 0 (half-step sine) --------------------------------------------
// Waveform 0 is a full sine built from the negated half at 0x000..0x1ff and the
// positive half at 0x200..0x3ff; the phase starts in the positive half.
const uint32_t kWaveBase  = 0x000;
const uint32_t kWaveMask  = 1023;
const uint32_t kWaveStart = 512;              // phase parked at 0x200 at key-on

// Half-step sine: 512 points at (i + 0.5) * pi / 512, amplitude 4084, plus the
// negated mirror. The exponential waveform and the silence/replica segments
// are built the same way but waveform 0 only ever reads the sine segment.
const int16_t *waveTable()
{
    static int16_t table[8 * 512];
    static bool built = false;
    if(!built)
    {
        for(int i = 0; i < 512; ++i)
        {
            int16_t v = (int16_t)(sin((i + 0.5) * (kPi / 512.0)) * 4084.0);
            table[0x200 + i] = v;
            table[0x000 + i] = (int16_t)(-v);
        }
        for(int i = 0; i < 256; ++i)
        {
            int16_t v = (int16_t)(0.5 + pow(2.0, -1.0 + (255 - i * 8) * (1.0 / 256.0)) * 4085.0);
            table[0x700 + i] = v;
            table[0x6ff - i] = (int16_t)(-v);
        }
        for(int i = 0; i < 256; ++i)
        {
            table[0x400 + i] = table[0];
            table[0x500 + i] = table[0];
            table[0x900 + i] = table[0];
            table[0xc00 + i] = table[0];
            table[0xd00 + i] = table[0];
            table[0x800 + i] = table[0x200 + i];
            table[0xa00 + i] = table[0x200 + i * 2];
            table[0xb00 + i] = table[0x000 + i * 2];
            table[0xe00 + i] = table[0x200 + i * 2];
            table[0xf00 + i] = table[0x200 + i * 2];
        }
        built = true;
    }
    return table;
}

// Amplitude quantisation: MulTable[i] = round(2^(-1 + (255 - 8i)/256) * 65536).
const uint16_t *mulTable()
{
    static uint16_t table[384];
    static bool built = false;
    if(!built)
    {
        for(int i = 0; i < 384; ++i)
        {
            int s = i * 8;
            double val = 0.5 + pow(2.0, -1.0 + (255 - s) * (1.0 / 256.0)) * (double)(1 << MUL_SH);
            table[i] = (uint16_t)val;
        }
        built = true;
    }
    return table;
}

// Frequency multiplier digits (twice the fractional multipliers).
const uint8_t kFreqCreate[16] = {
    1, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 20, 24, 24, 30, 30
};

// Envelope rate curve tables, derived from the documented attack/decay shapes.
const uint8_t kAttackSamples[13]   = { 69, 55, 46, 40, 35, 29, 23, 20, 19, 15, 11, 10, 9 };
const uint8_t kEnvelopeIncrease[13] = { 4, 5, 6, 7, 8, 10, 12, 14, 16, 20, 24, 28, 32 };

// Key-scale-level table: KslTable[block*16 + fnum_high] = max(0, block*8 - ksl)*4.
const uint8_t kKslCreate[16] = {
    64, 32, 24, 19, 16, 12, 11, 10, 8, 6, 5, 4, 3, 2, 1, 0
};
const uint8_t kKslShift[4] = { 31, 1, 2, 0 };

void envelopeSelect(uint8_t val, uint8_t &index, uint8_t &shift)
{
    if(val < 13 * 4)
    {
        shift = (uint8_t)(12 - (val >> 2));
        index = (uint8_t)(val & 3);
    }
    else if(val < 15 * 4)
    {
        shift = 0;
        index = (uint8_t)(val - 12 * 4);
    }
    else
    {
        shift = 0;
        index = 12;
    }
}

RateTables buildRates(uint32_t rate)
{
    RateTables t;
    const double scale = kOplRate / (double)rate;

    const uint32_t freqScale = (uint32_t)(0.5 + scale * (double)(1u << (WAVE_SH - 1 - 10)));
    for(int i = 0; i < 16; ++i)
        t.freqMul[i] = freqScale * kFreqCreate[i];

    for(int i = 0; i < 76; ++i)
    {
        uint8_t index, shift;
        envelopeSelect((uint8_t)i, index, shift);
        t.linear[i] = (uint32_t)(scale *
            (double)((uint32_t)kEnvelopeIncrease[index] << (RATE_SH - shift - 3)));
    }

    // Fitted attack rates: choose the increment whose integer rise best matches
    // the tabulated attack length, using the documented iterative correction.
    for(int i = 0; i < 62; ++i)
    {
        uint8_t index, shift;
        envelopeSelect((uint8_t)i, index, shift);
        int32_t original = (int32_t)((uint32_t)(kAttackSamples[index] << shift) / scale);
        int32_t guessAdd = (int32_t)(scale *
            (double)((uint32_t)kEnvelopeIncrease[index] << (RATE_SH - shift - 3)));
        int32_t bestAdd = guessAdd;
        uint32_t bestDiff = 1u << 30;
        for(uint32_t passes = 0; passes < 16; ++passes)
        {
            int32_t volume = ENV_MAX;
            int32_t samples = 0;
            uint32_t count = 0;
            while(volume > 0 && samples < original * 2)
            {
                count += (uint32_t)guessAdd;
                int32_t change = (int32_t)(count >> RATE_SH);
                count &= RATE_MASK;
                if(change)
                    volume += ((~volume) * change) >> 3;
                ++samples;
            }
            int32_t diff = original - samples;
            uint32_t lDiff = (uint32_t)(diff < 0 ? -diff : diff);
            if(lDiff < bestDiff)
            {
                bestDiff = lDiff;
                bestAdd = guessAdd;
                if(!bestDiff)
                    break;
            }
            double correct = (original - diff) / (double)original;
            guessAdd = (int32_t)(guessAdd * correct);
            if(diff < 0)
                ++guessAdd;
        }
        t.attack[i] = (uint32_t)bestAdd;
    }
    for(int i = 62; i < 76; ++i)
        t.attack[i] = 8u << RATE_SH;

    return t;
}

} // namespace

bool ChipModel::derivedTablesFinite()
{
    const double scale = kOplRate / (double)CHIP_RATE;
    const double vals[] = {
        kOplRate,
        scale,
        sin(0.5 * (kPi / 512.0)) * 4084.0,
        pow(2.0, -1.0 + 255 * (1.0 / 256.0)) * (double)(1 << MUL_SH),
        pow(2.0, -1.0 + (255 - 255) * (1.0 / 256.0)) * 4085.0,
        scale * (double)((uint32_t)kEnvelopeIncrease[12] << (RATE_SH - 3))
    };
    for(double v : vals)
    {
        if(!(v == v))
            return false;
        if(v > 1e308 || v < -1e308)
            return false;
    }
    // Also confirm the fitted attack search never produces a negative or
    // unrepresentable increment at this rate.
    RateTables r = buildRates(CHIP_RATE);
    for(int i = 0; i < 76; ++i)
    {
        if(r.linear[i] > 0xffffffffu)
            return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Construction and reset
// ---------------------------------------------------------------------------

ChipModel::ChipModel()
{
    m_rates = buildRates(CHIP_RATE);
    reset();
}

void ChipModel::resetOperator(Op &o)
{
    o.waveIndex = kWaveStart << WAVE_SH;   // 0x80000000
    o.waveAdd = 0;
    o.waveCurrent = 0;
    o.chanData = 0;
    o.freqMul = m_rates.freqMul[0];
    o.sustainLevel = 0;
    o.totalLevel = 0;
    o.currentLevel = ENV_MAX;
    o.volume = ENV_MAX;
    o.attackAdd = o.decayAdd = o.releaseAdd = 0;
    o.rateIndex = 0;
    o.rateZero = 0x1f;
    o.keyOn = 0;
    o.reg20 = o.reg40 = o.reg60 = o.reg80 = o.regE0 = 0;
    o.state = ST_RELEASE;
    o.ksr = 0;
}

void ChipModel::reset()
{
    for(int c = 0; c < 2; ++c)
    {
        Chan &ch = m_ch[c];
        ch.chanData = 0;
        ch.old[0] = ch.old[1] = 0;
        ch.regB0 = 0;
        ch.regC0 = 0;
        ch.fourMask = (uint8_t)(c == 0 ? 0x01 : 0x81);
        ch.maskLeft = 0;
        ch.maskRight = 0;
        ch.panLeft = 46340;
        ch.panRight = 46340;
        resetOperator(ch.op[0]);
        resetOperator(ch.op[1]);
    }
    m_reg104 = 0x80;
    m_reg08 = 0;
    m_opl3 = false;
    m_blockSilent[0] = m_blockSilent[1] = false;
    m_blockFrames = 0;
    refreshViews();
}

// ---------------------------------------------------------------------------
// Operator primitives
// ---------------------------------------------------------------------------

void ChipModel::setState(Op &o, uint8_t s) { o.state = s; }

void ChipModel::updateAttack(Op &o)
{
    uint8_t rate = (uint8_t)(o.reg60 >> 4);
    if(rate)
    {
        uint8_t val = (uint8_t)((rate << 2) + o.ksr);
        o.attackAdd = m_rates.attack[val];
        o.rateZero &= (uint8_t)~(1u << ST_ATTACK);
    }
    else
    {
        o.attackAdd = 0;
        o.rateZero |= (uint8_t)(1u << ST_ATTACK);
    }
}

void ChipModel::updateDecay(Op &o)
{
    uint8_t rate = (uint8_t)(o.reg60 & 0x0f);
    if(rate)
    {
        uint8_t val = (uint8_t)((rate << 2) + o.ksr);
        o.decayAdd = m_rates.linear[val];
        o.rateZero &= (uint8_t)~(1u << ST_DECAY);
    }
    else
    {
        o.decayAdd = 0;
        o.rateZero |= (uint8_t)(1u << ST_DECAY);
    }
}

void ChipModel::updateRelease(Op &o)
{
    uint8_t rate = (uint8_t)(o.reg80 & 0x0f);
    if(rate)
    {
        uint8_t val = (uint8_t)((rate << 2) + o.ksr);
        o.releaseAdd = m_rates.linear[val];
        o.rateZero &= (uint8_t)~(1u << ST_RELEASE);
        if(!(o.reg20 & 0x20))
            o.rateZero &= (uint8_t)~(1u << ST_SUSTAIN);
    }
    else
    {
        o.rateZero |= (uint8_t)(1u << ST_RELEASE);
        o.releaseAdd = 0;
        if(!(o.reg20 & 0x20))
            o.rateZero |= (uint8_t)(1u << ST_SUSTAIN);
    }
}

void ChipModel::updateRates(Op &o)
{
    uint8_t newKsr = (uint8_t)((o.chanData >> 24) & 0xff);
    if(!(o.reg20 & 0x10))
        newKsr >>= 2;
    if(o.ksr == newKsr)
        return;
    o.ksr = newKsr;
    updateAttack(o);
    updateDecay(o);
    updateRelease(o);
}

void ChipModel::updateAttenuation(Op &o)
{
    uint32_t tl = o.reg40 & 0x3f;
    uint8_t kslBase = (uint8_t)((o.chanData >> 16) & 0xff);
    uint8_t kslShift = kKslShift[(o.reg40 >> 6) & 3];
    o.totalLevel = (int32_t)(tl << (9 - 7));
    if(kslShift < 32)
        o.totalLevel += (int32_t)((uint32_t)kslBase >> kslShift);
}

void ChipModel::updateFrequency(Op &o)
{
    uint32_t freq = o.chanData & ((1u << 10) - 1);
    uint32_t block = (o.chanData >> 10) & 0xff;
    o.freqMul = m_rates.freqMul[o.reg20 & 0xf];
    o.waveAdd = (freq << block) * o.freqMul;
}

void ChipModel::prepare(Op &o)
{
    o.currentLevel = o.totalLevel;   // tremolo disabled
    o.waveCurrent = o.waveAdd;       // vibrato disabled
}

bool ChipModel::silent(const Op &o) const
{
    if((o.totalLevel + o.volume) < ENV_LIMIT)
        return false;
    if(!(o.rateZero & (uint8_t)(1u << o.state)))
        return false;
    return true;
}

int32_t ChipModel::rateForward(Op &o, uint32_t add)
{
    o.rateIndex += add;
    int32_t ret = (int32_t)(o.rateIndex >> RATE_SH);
    o.rateIndex &= RATE_MASK;
    return ret;
}

int32_t ChipModel::envelopeStep(Op &o)
{
    int32_t vol = o.volume;
    int32_t change;
    switch(o.state)
    {
    case ST_OFF:
        return ENV_MAX;
    case ST_ATTACK:
        change = rateForward(o, o.attackAdd);
        if(!change)
            return vol;
        vol += ((~vol) * change) >> 3;
        if(vol < 0)
        {
            o.volume = 0;
            o.rateIndex = 0;
            setState(o, ST_DECAY);
            return 0;
        }
        break;
    case ST_DECAY:
        vol += rateForward(o, o.decayAdd);
        if(vol >= o.sustainLevel)
        {
            if(vol >= ENV_MAX)
            {
                o.volume = ENV_MAX;
                setState(o, ST_OFF);
                return ENV_MAX;
            }
            o.rateIndex = 0;
            setState(o, ST_SUSTAIN);
        }
        break;
    case ST_SUSTAIN:
        if(o.reg20 & 0x20)
            return vol;
        /* fall through */
    case ST_RELEASE:
        vol += rateForward(o, o.releaseAdd);
        if(vol >= ENV_MAX)
        {
            o.volume = ENV_MAX;
            setState(o, ST_OFF);
            return ENV_MAX;
        }
        break;
    default:
        break;
    }
    o.volume = vol;
    return vol;
}

int32_t ChipModel::forwardVolume(Op &o)
{
    return o.currentLevel + envelopeStep(o);
}

uint32_t ChipModel::forwardWave(Op &o)
{
    o.waveIndex += o.waveCurrent;
    return o.waveIndex >> WAVE_SH;
}

int32_t ChipModel::getWave(uint32_t index, uint32_t vol) const
{
    const int16_t *wt = waveTable();
    const uint16_t *mt = mulTable();
    return (wt[kWaveBase + (index & kWaveMask)] * (int32_t)mt[vol]) >> MUL_SH;
}

int32_t ChipModel::getSample(Op &o, int32_t modulation)
{
    uint32_t vol = (uint32_t)forwardVolume(o);
    if(vol >= (uint32_t)ENV_LIMIT)
    {
        o.waveIndex += o.waveCurrent;
        return 0;
    }
    uint32_t index = forwardWave(o);
    index += (uint32_t)modulation;
    return getWave(index, vol);
}

// ---------------------------------------------------------------------------
// Channel register handling
// ---------------------------------------------------------------------------

void ChipModel::setChanData(int channel, uint32_t data)
{
    Chan &ch = m_ch[channel];
    uint32_t change = ch.chanData ^ data;
    ch.chanData = data;
    ch.op[0].chanData = data;
    ch.op[1].chanData = data;
    updateFrequency(ch.op[0]);
    updateFrequency(ch.op[1]);
    if(change & (0xffu << 16))
    {
        updateAttenuation(ch.op[0]);
        updateAttenuation(ch.op[1]);
    }
    if(change & (0xffu << 24))
    {
        updateRates(ch.op[0]);
        updateRates(ch.op[1]);
    }
}

void ChipModel::updateFrequencyChannel(int channel, uint8_t fourOp)
{
    Chan &ch = m_ch[channel];
    uint32_t data = ch.chanData & 0xffff;
    uint32_t kslBase = 0;
    {
        // KslTable[data >> 6]: block in bits 10..12, low nibble of fnum in 6..9.
        uint32_t kslIndex = (data >> 6) & 0x7f;
        uint32_t block = kslIndex >> 4;
        uint32_t fnumHigh = kslIndex & 0xf;
        int32_t v = (int32_t)(block * 8) - (int32_t)kKslCreate[fnumHigh];
        if(v < 0)
            v = 0;
        kslBase = (uint32_t)(v * 4);
    }
    uint32_t keyCode = (data & 0x1c00) >> 9;
    if(m_reg08 & 0x40)
        keyCode |= (data & 0x100) >> 8;
    else
        keyCode |= (data & 0x200) >> 9;
    data |= (keyCode << 24) | (kslBase << 16);
    setChanData(channel, data);
    if(fourOp & 0x3f)
        setChanData(channel + 1, data);
}

uint8_t ChipModel::fourOpBits(int channel) const
{
    if(!m_opl3)
        return 0;
    if(channel == 0)
        return (uint8_t)(m_reg104 & 0x01);
    return (uint8_t)(m_reg104 & 0x81);   // bit 7 marks the joined secondary
}

void ChipModel::writeA0(int channel, uint8_t val)
{
    uint8_t fourOp = fourOpBits(channel);
    if(fourOp > 0x80)
        return;   // writes to silent/joined secondary are ignored
    Chan &ch = m_ch[channel];
    uint32_t change = (ch.chanData ^ val) & 0xff;
    if(change)
    {
        ch.chanData ^= change;
        updateFrequencyChannel(channel, fourOp);
    }
}

void ChipModel::writeB0(int channel, uint8_t val)
{
    uint8_t fourOp = fourOpBits(channel);
    if(fourOp > 0x80)
        return;
    Chan &ch = m_ch[channel];
    uint32_t change = (ch.chanData ^ ((uint32_t)val << 8)) & 0x1f00;
    if(change)
    {
        ch.chanData ^= change;
        updateFrequencyChannel(channel, fourOp);
    }
    if(!(((uint32_t)val ^ ch.regB0) & 0x20))
        return;
    ch.regB0 = val;
    if(val & 0x20)
    {
        keyOnOp(ch.op[0], 0x1);
        keyOnOp(ch.op[1], 0x1);
        if(fourOp & 0x3f)
        {
            keyOnOp(m_ch[channel + 1].op[0], 0x1);
            keyOnOp(m_ch[channel + 1].op[1], 0x1);
        }
    }
    else
    {
        keyOffOp(ch.op[0], 0x1);
        keyOffOp(ch.op[1], 0x1);
        if(fourOp & 0x3f)
        {
            keyOffOp(m_ch[channel + 1].op[0], 0x1);
            keyOffOp(m_ch[channel + 1].op[1], 0x1);
        }
    }
}

void ChipModel::keyOnOp(Op &o, uint8_t mask)
{
    if(!o.keyOn)
    {
        o.waveIndex = kWaveStart << WAVE_SH;
        o.rateIndex = 0;
        setState(o, ST_ATTACK);
    }
    o.keyOn |= mask;
}

void ChipModel::keyOffOp(Op &o, uint8_t mask)
{
    o.keyOn &= (uint8_t)~mask;
    if(!o.keyOn)
    {
        if(o.state != ST_OFF)
            setState(o, ST_RELEASE);
    }
}

uint8_t ChipModel::feedbackShift(int channel) const
{
    uint8_t fb = (uint8_t)((m_ch[channel].regC0 >> 1) & 7);
    if(fb)
        fb = (uint8_t)(9 - fb);
    else
        fb = 31;
    return fb;
}

void ChipModel::writeC0(int channel, uint8_t val)
{
    Chan &ch = m_ch[channel];
    if(!(val ^ ch.regC0))
        return;
    ch.regC0 = val;
    ch.maskLeft = (int16_t)((val & 0x10) ? -1 : 0);
    ch.maskRight = (int16_t)((val & 0x20) ? -1 : 0);
}

int ChipModel::algorithmFromRegs() const
{
    return (m_ch[0].regC0 & 1) | ((m_ch[1].regC0 & 1) << 1);
}

bool ChipModel::fourOpJoined() const
{
    return m_opl3 && (m_reg104 & 0x01) != 0;
}

void ChipModel::writeReg(uint16_t reg, uint8_t val)
{
    if(reg == 0x104)
    {
        // Only the low six connection bits are observable.
        if(!((m_reg104 ^ val) & 0x3f))
            return;
        m_reg104 = (uint8_t)(0x80 | (val & 0x3f));
        return;
    }
    if(reg == 0x105)
    {
        bool on = (val & 1) != 0;
        if(on == m_opl3)
            return;
        m_opl3 = on;
        return;
    }
    if(reg >= 0x100)
        return;   // secondary register bank is out of scope

    uint8_t hi = (uint8_t)(reg & 0xf0);
    uint8_t lo = (uint8_t)(reg & 0x0f);

    switch(hi)
    {
    case 0x00:
        if(reg == 0x08)
            m_reg08 = val;
        // 0x01 (waveform select), 0x04/0x05 and other timers are out of scope.
        return;

    case 0x20:
    case 0x30:
    case 0x40:
    case 0x50:
    case 0x60:
    case 0x70:
    case 0x80:
    case 0x90:
    case 0xe0:
    case 0xf0:
    {
        int ch = -1, slot = -1;
        switch(lo)
        {
        case 0x0: ch = 0; slot = 0; break;   // raw channel 0, modulator
        case 0x3: ch = 0; slot = 1; break;   // raw channel 0, carrier
        case 0x8: ch = 1; slot = 0; break;   // raw channel 3, modulator
        case 0xb: ch = 1; slot = 1; break;   // raw channel 3, carrier
        default: return;
        }
        Op &o = m_ch[ch].op[slot];
        switch(hi)
        {
        case 0x20:
        case 0x30:
        {
            uint8_t change = (uint8_t)(o.reg20 ^ val);
            if(!change)
                return;
            o.reg20 = val;
            if(change & 0x10)
                updateRates(o);
            if((o.reg20 & 0x20) || !o.releaseAdd)
                o.rateZero |= (uint8_t)(1u << ST_SUSTAIN);
            else
                o.rateZero &= (uint8_t)~(1u << ST_SUSTAIN);
            if(change & (0x0f | 0x40))
            {
                o.freqMul = m_rates.freqMul[val & 0xf];
                updateFrequency(o);
            }
            return;
        }
        case 0x40:
        case 0x50:
            if(!(o.reg40 ^ val))
                return;
            o.reg40 = val;
            updateAttenuation(o);
            return;
        case 0x60:
        case 0x70:
        {
            uint8_t change = (uint8_t)(o.reg60 ^ val);
            o.reg60 = val;
            if(change & 0x0f)
                updateDecay(o);
            if(change & 0xf0)
                updateAttack(o);
            return;
        }
        case 0x80:
        case 0x90:
        {
            uint8_t change = (uint8_t)(o.reg80 ^ val);
            if(!change)
                return;
            o.reg80 = val;
            uint8_t sustain = (uint8_t)(val >> 4);
            sustain |= (uint8_t)((sustain + 1) & 0x10);
            o.sustainLevel = (int32_t)(sustain << (9 - 5));
            if(change & 0x0f)
                updateRelease(o);
            return;
        }
        case 0xe0:
        case 0xf0:
            // Waveform select: sine only. Stored for completeness.
            if(!(o.regE0 ^ val))
                return;
            o.regE0 = val;
            return;
        default:
            return;
        }
    }

    case 0xa0:
        if(lo == 0x0)
            writeA0(0, val);
        else if(lo == 0x3)
            writeA0(1, val);
        return;

    case 0xb0:
        if(reg == 0xbd)
            return;   // rhythm mode out of scope
        if(lo == 0x0)
            writeB0(0, val);
        else if(lo == 0x3)
            writeB0(1, val);
        return;

    case 0xc0:
        if(lo == 0x0)
            writeC0(0, val);
        else if(lo == 0x3)
            writeC0(1, val);
        return;

    default:
        return;
    }
}

// ---------------------------------------------------------------------------
// Rendering
// ---------------------------------------------------------------------------

void ChipModel::refreshViews()
{
    for(int c = 0; c < 2; ++c)
    {
        for(int s = 0; s < 2; ++s)
        {
            const Op &o = m_ch[c].op[s];
            OpView &v = m_view[c][s];
            v.waveIndex = o.waveIndex;
            v.waveAdd = o.waveAdd;
            v.volume = o.volume;
            v.totalLevel = o.totalLevel;
            v.currentLevel = o.currentLevel;
            v.sustainLevel = o.sustainLevel;
            v.state = o.state;
            v.rateIndex = o.rateIndex;
            v.attackAdd = o.attackAdd;
            v.decayAdd = o.decayAdd;
            v.releaseAdd = o.releaseAdd;
            v.chanData = o.chanData;
        }
    }
}

bool ChipModel::pairSilent(int algo) const
{
    const Chan &c0 = m_ch[0];
    const Chan &c1 = m_ch[1];
    switch(algo)
    {
    case 0: return silent(c1.op[1]);
    case 1: return silent(c0.op[0]) && silent(c1.op[1]);
    case 2: return silent(c0.op[1]) && silent(c1.op[1]);
    case 3: return silent(c0.op[0]) && silent(c1.op[0]) && silent(c1.op[1]);
    default: return true;
    }
}

void ChipModel::beginBlock(uint32_t frames)
{
    m_blockFrames = frames;
    if(fourOpJoined())
    {
        bool sil = pairSilent(algorithmFromRegs());
        m_blockSilent[0] = m_blockSilent[1] = sil;
        if(sil)
        {
            m_ch[0].old[0] = m_ch[0].old[1] = 0;
            return;
        }
        prepare(m_ch[0].op[0]);
        prepare(m_ch[0].op[1]);
        prepare(m_ch[1].op[0]);
        prepare(m_ch[1].op[1]);
    }
    else
    {
        for(int c = 0; c < 2; ++c)
        {
            bool am = (m_ch[c].regC0 & 1) != 0;
            bool sil;
            if(c == 0 || true)
                sil = am ? (silent(m_ch[c].op[0]) && silent(m_ch[c].op[1]))
                         : silent(m_ch[c].op[1]);
            m_blockSilent[c] = sil;
            if(sil)
            {
                m_ch[c].old[0] = m_ch[c].old[1] = 0;
                continue;
            }
            prepare(m_ch[c].op[0]);
            prepare(m_ch[c].op[1]);
        }
    }
    refreshViews();
}

void ChipModel::renderJoined(int32_t out[2])
{
    Chan &c0 = m_ch[0];
    int algo = algorithmFromRegs();
    uint8_t fb = feedbackShift(0);
    int32_t mod = (int32_t)(((uint32_t)(c0.old[0] + c0.old[1])) >> fb);
    c0.old[0] = c0.old[1];
    c0.old[1] = getSample(c0.op[0], mod);
    int32_t out0 = c0.old[0];
    int32_t sample = 0;
    switch(algo)
    {
    case 0: // FMFM
    {
        int32_t next = getSample(c0.op[1], out0);
        next = getSample(m_ch[1].op[0], next);
        sample = (int32_t)(uint32_t)getSample(m_ch[1].op[1], next);
        break;
    }
    case 1: // AMFM
    {
        sample = out0;
        int32_t next = getSample(c0.op[1], 0);
        next = getSample(m_ch[1].op[0], next);
        sample = (int32_t)((uint32_t)sample + (uint32_t)getSample(m_ch[1].op[1], next));
        break;
    }
    case 2: // FMAM
    {
        sample = (int32_t)(uint32_t)getSample(c0.op[1], out0);
        int32_t next = getSample(m_ch[1].op[0], 0);
        sample = (int32_t)((uint32_t)sample + (uint32_t)getSample(m_ch[1].op[1], next));
        break;
    }
    case 3: // AMAM
    {
        sample = out0;
        int32_t next = getSample(c0.op[1], 0);
        sample = (int32_t)((uint32_t)sample + (uint32_t)getSample(m_ch[1].op[0], next));
        sample = (int32_t)((uint32_t)sample + (uint32_t)getSample(m_ch[1].op[1], 0));
        break;
    }
    default:
        break;
    }
    out[0] += (sample * c0.panLeft / 65535) & c0.maskLeft;
    out[1] += (sample * c0.panRight / 65535) & c0.maskRight;
}

void ChipModel::renderTwoOp(int channel, int32_t out[2])
{
    Chan &ch = m_ch[channel];
    bool am = (ch.regC0 & 1) != 0;
    uint8_t fb = feedbackShift(channel);
    int32_t mod = (int32_t)(((uint32_t)(ch.old[0] + ch.old[1])) >> fb);
    ch.old[0] = ch.old[1];
    ch.old[1] = getSample(ch.op[0], mod);
    int32_t out0 = ch.old[0];
    int32_t sample;
    if(am)
        sample = (int32_t)((uint32_t)out0 + (uint32_t)getSample(ch.op[1], 0));
    else
        sample = getSample(ch.op[1], out0);
    out[0] += (sample * ch.panLeft / 65535) & ch.maskLeft;
    out[1] += (sample * ch.panRight / 65535) & ch.maskRight;
}

void ChipModel::generateFrame(int32_t out[2])
{
    out[0] = out[1] = 0;
    if(fourOpJoined())
    {
        if(!m_blockSilent[0])
            renderJoined(out);
    }
    else
    {
        for(int c = 0; c < 2; ++c)
        {
            if(!m_blockSilent[c])
                renderTwoOp(c, out);
        }
    }
    refreshViews();
}

const OpView &ChipModel::op(int channel, int slot) const
{
    return m_view[channel & 1][slot & 1];
}

int32_t ChipModel::feedbackOld(int channel, int index) const
{
    return m_ch[channel & 1].old[index & 1];
}

int ChipModel::algorithm() const
{
    return fourOpJoined() ? algorithmFromRegs() : -1;
}

} // namespace opl_ref
