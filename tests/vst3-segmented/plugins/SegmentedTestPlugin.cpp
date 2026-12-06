/*
 * DPF sample-accurate VST3 parameter test plugin.
 *
 * This plugin is deliberately small and has no UI. It opts into
 * DISTRHO_PLUGIN_VST3_SAMPLE_ACCURATE_PARAMETERS so the VST3 layer splits the host
 * block at every parameter event boundary and calls run() once per sub-block.
 *
 * The same source is built twice (with the option enabled and disabled) by pairing it
 * with different DistrhoPluginInfo.h headers, see the nearby Makefile.
 */

#include "DistrhoPlugin.hpp"

#include <cstdio>
#include <cstring>

START_NAMESPACE_DISTRHO

// -----------------------------------------------------------------------------------------------------------

class SegmentedTestPlugin : public Plugin
{
public:
    static constexpr const uint32_t kParamGain  = 0;
    static constexpr const uint32_t kParamGate  = 1;
    static constexpr const uint32_t kParamTrig  = 2;
    static constexpr const uint32_t kParamPeak  = 3;
    static constexpr const uint32_t kParamCount = 4;

    SegmentedTestPlugin()
        : Plugin(kParamCount, 0, 1), // 4 parameters, 0 programs, 1 state
          fGain(1.0f),
          fGate(1.0f),
          fTrig(0.0f),
          fPeak(0.0f) {}

protected:
    const char* getLabel() const override
    {
        return "SegmentedTest";
    }

    const char* getDescription() const override
    {
        return "Sample-accurate VST3 parameter segmentation test plugin.";
    }

    const char* getMaker() const override
    {
        return "DPF";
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

    void initParameter(const uint32_t index, Parameter& parameter) override
    {
        switch (index)
        {
        case kParamGain:
            parameter.hints      = kParameterIsAutomatable | kParameterIsInteger;
            parameter.name       = "Gain";
            parameter.symbol     = "gain";
            parameter.ranges.min = 0.0f;
            parameter.ranges.max = 3.0f;
            parameter.ranges.def = 1.0f;
            break;
        case kParamGate:
            parameter.hints      = kParameterIsAutomatable | kParameterIsBoolean;
            parameter.name       = "Gate";
            parameter.symbol     = "gate";
            parameter.ranges.min = 0.0f;
            parameter.ranges.max = 1.0f;
            parameter.ranges.def = 1.0f;
            break;
        case kParamTrig:
            parameter.hints      = kParameterIsAutomatable | kParameterIsTrigger;
            parameter.name       = "Trigger";
            parameter.symbol     = "trigger";
            parameter.ranges.min = 0.0f;
            parameter.ranges.max = 1.0f;
            parameter.ranges.def = 0.0f;
            break;
        case kParamPeak:
            parameter.hints      = kParameterIsAutomatable | kParameterIsOutput;
            parameter.name       = "Peak";
            parameter.symbol     = "peak";
            parameter.ranges.min = 0.0f;
            parameter.ranges.max = 1.0f;
            parameter.ranges.def = 0.0f;
            break;
        }
    }

    void initState(const uint32_t index, String& key, String& defaultValue) override
    {
        if (index != 0)
            return;

        key = "log";
        defaultValue = "";
    }

    float getParameterValue(const uint32_t index) const override
    {
        switch (index)
        {
        case kParamGain: return fGain;
        case kParamGate: return fGate;
        case kParamTrig: return fTrig;
        case kParamPeak: return fPeak;
        default:         return 0.0f;
        }
    }

    void setParameterValue(const uint32_t index, const float value) override
    {
        switch (index)
        {
        case kParamGain:
            fGain = value;
            break;
        case kParamGate:
            fGate = value;
            break;
        case kParamTrig:
            fTrig = value;
            break;
        default:
            break;
        }
    }

    String getState(const char* const key) const override
    {
        if (std::strcmp(key, "log") == 0)
            return fLog;

        return String();
    }

    void setState(const char* const key, const char* const value) override
    {
        if (std::strcmp(key, "log") == 0)
            fLog = value;
    }

    void run(const float** inputs, float** outputs, const uint32_t frames,
             const MidiEvent* const midiEvents, const uint32_t midiEventCount) override
    {
        // Record everything the framework presents to this (sub-)block run. The fake host reads this
        // back through the real VST3 state interface and compares it against an independent expectation.
        char line[256];
        std::snprintf(line, sizeof(line),
                      "RUN frames=%u gain=%.0f gate=%.0f trig=%.0f time=%llu playing=%d midi=%u\n",
                      frames,
                      fGain,
                      fGate,
                      fTrig,
                      static_cast<unsigned long long>(getTimePosition().frame),
                      getTimePosition().playing ? 1 : 0,
                      midiEventCount);
        fLog += line;

        const float* const input  = inputs[0];
        /* */ float* const output = outputs[0];

        const float gain = fGain * (fGate > 0.5f ? 1.0f : 0.0f);

        float peak = fPeak;
        for (uint32_t i = 0; i < frames; ++i)
        {
            const float sample = input[i] * gain;
            output[i] = sample;

            const float absSample = sample < 0.0f ? -sample : sample;
            if (absSample > peak)
                peak = absSample;
        }
        fPeak = peak;

        // Echo every input MIDI event back out, unchanged apart from the framework rebasing its frame.
        for (uint32_t i = 0; i < midiEventCount; ++i)
        {
            const MidiEvent& event(midiEvents[i]);

            std::snprintf(line, sizeof(line),
                          " MIDI frame=%u size=%u data=%02x %02x %02x\n",
                          event.frame, event.size, event.data[0], event.data[1], event.data[2]);
            fLog += line;

            writeMidiEvent(event);
        }
    }

private:
    float fGain, fGate, fTrig, fPeak;
    String fLog;

    DISTRHO_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SegmentedTestPlugin)
};

Plugin* createPlugin()
{
    return new SegmentedTestPlugin();
}

END_NAMESPACE_DISTRHO
