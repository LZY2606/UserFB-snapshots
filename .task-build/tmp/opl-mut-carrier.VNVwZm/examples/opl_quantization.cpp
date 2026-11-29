/*
 * libADLMIDI OPL quantisation example.
 *
 * Renders a short non-silent four-operator OPL3 tone through the public raw
 * register API at the native 49716 Hz rate, then writes the 16-bit output as
 * little-endian stereo float32 raw PCM:
 *
 *     float32(L) float32(R) float32(L) float32(R) ...
 *
 * Each float is (int16 sample) / 32768, matching the library's 16-bit delivery
 * relationship. At least 256 frames are produced. The output path is taken
 * from argv[1]; the entry point removes any stale file first and fails with a
 * non-zero exit status if the render or the file write does not succeed.
 *
 * Usage: opl_quantization <output.f32>
 */

#include "adlmidi.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

const int kRate = 49716;
const int kFrames = 512;   // >= 256 as required by the contract

// Same guarded pair as the regression reference: hardware channels 0 and 3.
const uint16_t kOpOff[4] = { 0x00, 0x03, 0x08, 0x0B };
const uint16_t kChanReg[2] = { 0x00, 0x03 };

bool writeFloatLE(std::FILE *f, float v)
{
    uint32_t bits;
    std::memcpy(&bits, &v, sizeof(bits));
    unsigned char b[4];
    b[0] = (unsigned char)(bits & 0xff);
    b[1] = (unsigned char)((bits >> 8) & 0xff);
    b[2] = (unsigned char)((bits >> 16) & 0xff);
    b[3] = (unsigned char)((bits >> 24) & 0xff);
    return std::fwrite(b, 1, 4, f) == 4;
}

void put(ADL_MIDIPlayer *p, uint16_t reg, uint8_t val)
{
    adl_rt_rawOPL3(p, 0, reg, val);
}

ADL_MIDIPlayer *openPlayer()
{
    ADL_MIDIPlayer *p = adl_init(kRate);
    if(!p)
        return 0;
    if(adl_switchEmulator(p, ADLMIDI_EMU_DOSBOX) != 0 ||
       adl_setNumChips(p, 2) != 0 ||
       adl_setRunAtPcmRate(p, 1) != 0 ||
       adl_setNumChips(p, 1) != 0)
    {
        adl_close(p);
        return 0;
    }
    adl_setAutoArpeggio(p, 0);
    return p;
}

void configure(ADL_MIDIPlayer *p)
{
    put(p, 0x105, 1);      // OPL3 extensions on
    put(p, 0x104, 0x01);   // join the first four-operator pair
    put(p, 0x08, 0x00);
    put(p, 0xbd, 0x00);    // no rhythm, no tremolo/vibrato

    // All four operators: multiplier 1, KSR + sustain on, immediate attack,
    // moving decay/release, sine waveform.
    for(int i = 0; i < 4; ++i)
    {
        put(p, (uint16_t)(0x20 + kOpOff[i]), 0x31);
        put(p, (uint16_t)(0x40 + kOpOff[i]), (uint8_t)(0x18 + i * 4));
        put(p, (uint16_t)(0x60 + kOpOff[i]), 0xfb);   // attack 15, decay 11
        put(p, (uint16_t)(0x80 + kOpOff[i]), 0x28);   // sustain 2, release 8
        put(p, (uint16_t)(0xe0 + kOpOff[i]), 0x00);   // sine
    }

    // FMFM connection with a little feedback on the primary channel, both
    // output channels enabled.
    put(p, (uint16_t)(0xc0 + kChanReg[0]), 0x34);
    put(p, (uint16_t)(0xc0 + kChanReg[1]), 0x30);

    // Block 1, f-number 0x198: the effective attack rate reaches the immediate
    // threshold and the tone is clearly audible.
    put(p, (uint16_t)(0xa0 + kChanReg[0]), 0x98);
    put(p, (uint16_t)(0xb0 + kChanReg[0]), 0x71);   // key on
}

} // namespace

int main(int argc, char **argv)
{
    if(argc != 2)
    {
        std::fputs("usage: opl_quantization <output.f32>\n", stderr);
        return 2;
    }

    const char *path = argv[1];

    // Remove any stale output first; a failure here is reported below when the
    // fresh file is opened.
    std::remove(path);

    ADL_MIDIPlayer *p = openPlayer();
    if(!p)
    {
        std::fputs("OPL_QUANTIZATION: failed to open native-rate player\n", stderr);
        return 3;
    }
    configure(p);

    std::vector<short> pcm((size_t)kFrames * 2, 0);
    int got = adl_generate(p, kFrames * 2, pcm.data());
    if(got != kFrames * 2)
    {
        std::fprintf(stderr, "OPL_QUANTIZATION: adl_generate returned %d\n", got);
        adl_close(p);
        return 4;
    }

    std::FILE *f = std::fopen(path, "wb");
    if(!f)
    {
        std::fprintf(stderr, "OPL_QUANTIZATION: cannot open %s\n", path);
        adl_close(p);
        return 5;
    }

    double energy = 0.0;
    bool ok = true;
    for(int i = 0; i < kFrames && ok; ++i)
    {
        for(int c = 0; c < 2; ++c)
        {
            float v = (float)pcm[(size_t)i * 2 + c] / 32768.0f;
            if(!std::isfinite(v))
                ok = false;
            energy += std::fabs((double)v);
            if(ok && !writeFloatLE(f, v))
                ok = false;
        }
    }

    if(std::fclose(f) != 0)
        ok = false;

    adl_close(p);

    if(!ok)
    {
        std::remove(path);
        std::fputs("OPL_QUANTIZATION: failed while writing output\n", stderr);
        return 6;
    }
    if(energy <= 1e-6)
    {
        std::remove(path);
        std::fputs("OPL_QUANTIZATION: output is silent\n", stderr);
        return 7;
    }

    std::printf("OPL_QUANTIZATION_OK frames=%d energy=%.6f\n", kFrames, energy);
    return 0;
}
