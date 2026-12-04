/*
 * DISTRHO Plugin Framework (DPF)
 * Copyright (C) 2012-2025 Filipe Coelho <falktx@falktx.com>
 *
 * Permission to use, copy, modify, and/or distribute this software for any purpose with
 * or without fee is hereby granted, provided that the above copyright notice and this
 * permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES WITH REGARD
 * TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS. IN
 * NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL
 * DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER
 * IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN
 * CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#include "DistrhoPlugin.hpp"
#include "SampleAccurateTestRecorder.h"

START_NAMESPACE_DISTRHO

/* ------------------------------------------------------------------------------------------------------------
 * A small, UI-less plugin used by the VST3 sample-accurate automation test.
 *
 * The plugin itself is completely unaware of the sample-accurate option: it only implements
 * the existing Plugin API (setParameterValue + run). The wrapper is what splits the block.
 *
 * Two integer parameters:
 *   Gain - multiplies the input by a discrete factor
 *   Mute - gates the input (0 = pass, 1 = mute)
 *
 * Every run() call writes one MIDI CC out event at frame 0 carrying the gain it used.
 * Because the wrapper adds the segment start back to output events, the resulting host event
 * offsets reveal where each segment began, and each run() emits exactly one event.
 */

static SampleAccurateTestRecorder gRecorder;

class SampleAccurateTestPlugin : public Plugin
{
public:
    SampleAccurateTestPlugin()
        : Plugin(2, 0, 0),
          fGain(1.0f),
          fMute(0.0f)
    {
    }

protected:
    /* --------------------------------------------------------------------------------------------------------
     * Information */

    const char* getLabel() const override
    {
        return "Vst3SampleAccurateTest";
    }

    const char* getDescription() const override
    {
        return "UI-less plugin used to test sample-accurate VST3 parameter automation.";
    }

    const char* getMaker() const override
    {
        return "DISTRHO";
    }

    const char* getHomePage() const override
    {
        return "https://github.com/DISTRHO/DPF";
    }

    const char* getLicense() const override
    {
        return "ISC";
    }

    uint32_t getVersion() const override
    {
        return d_version(1, 0, 0);
    }

    int64_t getUniqueId() const override
    {
        return d_cconst('d', 'S', 'a', 'T');
    }

    /* --------------------------------------------------------------------------------------------------------
     * Init */

    void initParameter(const uint32_t index, Parameter& parameter) override
    {
        parameter.hints = kParameterIsAutomatable | kParameterIsInteger;

        switch (index)
        {
        case 0:
            parameter.name = "Gain";
            parameter.shortName = "Gain";
            parameter.symbol = "gain";
            parameter.ranges.def = 1.0f;
            parameter.ranges.min = 0.0f;
            parameter.ranges.max = 4.0f;
            break;
        case 1:
            parameter.name = "Mute";
            parameter.shortName = "Mute";
            parameter.symbol = "mute";
            parameter.ranges.def = 0.0f;
            parameter.ranges.min = 0.0f;
            parameter.ranges.max = 1.0f;
            break;
        }
    }

    /* --------------------------------------------------------------------------------------------------------
     * Internal data */

    float getParameterValue(const uint32_t index) const override
    {
        return index == 0 ? fGain : fMute;
    }

    void setParameterValue(const uint32_t index, const float value) override
    {
        if (gRecorder.appliedCount < 64)
        {
            gRecorder.appliedValues[gRecorder.appliedCount] = value;
            gRecorder.appliedIndices[gRecorder.appliedCount] = index;
            ++gRecorder.appliedCount;
        }

        if (index == 0)
            fGain = value;
        else
            fMute = value;
    }

    /* --------------------------------------------------------------------------------------------------------
     * Audio/MIDI Processing */

    void activate() override
    {
        gRecorder.clear();
    }

    void run(const float** const inputs, float** const outputs, const uint32_t frames,
             const MidiEvent* const midiEvents, const uint32_t midiEventCount) override
    {
        if (gRecorder.runCount < 64)
        {
            SampleAccurateTestRecorder::Run& run(gRecorder.runs[gRecorder.runCount++]);
            run.frames = frames;
            run.midiCount = midiEventCount;
            run.firstMidiFrame = midiEventCount != 0 ? midiEvents[0].frame : 0;
            run.timeFrame = getTimePosition().frame;
            run.gain = d_roundToInt(fGain);
            run.mute = d_roundToInt(fMute);
        }

        const bool muted = d_roundToInt(fMute) != 0;

        for (uint32_t c = 0; c < 2; ++c)
        {
            for (uint32_t i = 0; i < frames; ++i)
                outputs[c][i] = muted ? 0.0f : inputs[c][i] * fGain;
        }

        // exactly one output MIDI event per run() call, at the start of the segment
        MidiEvent out;
        out.frame = 0;
        out.size = 3;
        out.data[0] = 0xB0;
        out.data[1] = 0x20;
        out.data[2] = static_cast<uint8_t>(d_roundToInt(fGain) & 0x7f);
        out.data[3] = 0;
        out.dataExt = nullptr;
        writeMidiEvent(out);
    }

    DISTRHO_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SampleAccurateTestPlugin)

private:
    float fGain;
    float fMute;
};

/* ------------------------------------------------------------------------------------------------------------
 * Plugin entry point, called by DPF to create a new plugin instance. */

Plugin* createPlugin()
{
    return new SampleAccurateTestPlugin();
}

// -----------------------------------------------------------------------------------------------------------

END_NAMESPACE_DISTRHO

/* Accessors used by the fake host test, kept out of the plugin namespace and class. */
extern "C" {
SampleAccurateTestRecorder* sample_accurate_test_recorder(void)
{
    return &DISTRHO::gRecorder;
}
}
