/*
 * C++ fake host for the DPF sample-accurate VST3 parameter work.
 *
 * It dlopen()s a real built VST3 plugin and drives it exclusively through the exported VST3 binary
 * interfaces (factory -> component -> audio processor / edit controller), never calling any DPF
 * internal helper directly. Audio, parameter queues and MIDI events are pushed through v3_process_data,
 * and results are compared against an independently computed staircase expectation.
 *
 * The same absolute-time schedule is replayed through several host block sizes to prove that block
 * boundaries do not change the resulting sound or events. Tail points, same-offset duplicates, zero
 * frame blocks and invalid queues are covered as well.
 */

#include "vst3_fakes.hpp"

#include <dlfcn.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

// --------------------------------------------------------------------------------------------------------------------

namespace {

int gFailures = 0;
int gChecks = 0;
bool gSegmented = true;

void check(const bool condition, const char* const expression, const char* const file, const int line)
{
    ++gChecks;
    if (condition)
        return;

    ++gFailures;
    std::fprintf(stderr, "FAIL %s:%d: %s\n", file, line, expression);
}

#define CHECK(cond) check((cond), #cond, __FILE__, __LINE__)

bool nearlyEqual(const float a, const float b)
{
    return std::fabs(a - b) <= 1e-5f * (1.0f + std::fabs(a) + std::fabs(b));
}

// --------------------------------------------------------------------------------------------------------------------
// one absolute-time parameter point, expressed against the whole timeline

struct TimedPoint {
    uint32_t absoluteFrame;
    double normalized;
};

// one absolute-time MIDI input event

struct TimedMidi {
    uint32_t absoluteFrame;
    uint8_t status, data1, data2;
};

// --------------------------------------------------------------------------------------------------------------------
// thin wrapper around a loaded VST3 plugin, talking only through its real interfaces

struct LoadedPlugin {
    void* handle = nullptr;
    using FactoryFn = const void* (*)();
    using EntryFn = bool (*)(void*);
    FactoryFn getFactory = nullptr;

    v3_plugin_factory** factory = nullptr;
    v3_component** component = nullptr;
    v3_audio_processor** processor = nullptr;
    v3_edit_controller** controller = nullptr;

    // discovered real VST3 parameter ids, keyed by DPF parameter index
    std::map<uint32_t, v3_param_id> paramId;
    // id of the hidden internal "MIDI Ch. 1 CC 1" parameter, used to prove MIDI-CC routing
    v3_param_id midiCcParamId = 0;
    bool hasMidiCcParam = false;

    bool load(const char* const path)
    {
        handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        if (handle == nullptr)
        {
            std::fprintf(stderr, "dlopen failed: %s\n", dlerror());
            return false;
        }

#ifdef DISTRHO_OS_MAC
        const char* entryName = "bundleEntry";
#else
        const char* entryName = "ModuleEntry";
#endif
        if (EntryFn entry = reinterpret_cast<EntryFn>(dlsym(handle, entryName)))
            entry(nullptr);

        getFactory = reinterpret_cast<FactoryFn>(dlsym(handle, "GetPluginFactory"));
        if (getFactory == nullptr)
        {
            std::fprintf(stderr, "GetPluginFactory symbol missing\n");
            return false;
        }

        factory = reinterpret_cast<v3_plugin_factory**>(const_cast<void*>(getFactory()));

        v3_class_info classInfo;
        if (v3_cpp_obj(factory)->get_class_info(factory, 0, &classInfo) != V3_OK)
            return false;

        void* instance = nullptr;
        if (v3_cpp_obj(factory)->create_instance(factory, classInfo.class_id, v3_component_iid, &instance) != V3_OK)
            return false;

        component = static_cast<v3_component**>(instance);

        if (v3_cpp_obj_initialize(component, nullptr) != V3_OK)
            return false;

        void* procIface = nullptr;
        if (static_cast<v3_funknown*>(static_cast<void*>(*component))
                ->query_interface(component, v3_audio_processor_iid, &procIface) != V3_OK)
            return false;
        processor = static_cast<v3_audio_processor**>(procIface);

        void* ctrlIface = nullptr;
        if (static_cast<v3_funknown*>(static_cast<void*>(*component))
                ->query_interface(component, v3_edit_controller_iid, &ctrlIface) == V3_OK)
        {
            controller = static_cast<v3_edit_controller**>(ctrlIface);
            discoverParameters();
        }

        return true;
    }

    void discoverParameters()
    {
        static const char* const names[] = { "Gain", "Gate", "Trigger", "Peak" };
        const int32_t count = v3_cpp_obj(controller)->get_parameter_count(controller);

        for (int32_t i = 0; i < count; ++i)
        {
            v3_param_info info;
            if (v3_cpp_obj(controller)->get_parameter_info(controller, i, &info) != V3_OK)
                continue;

            for (uint32_t p = 0; p < 4; ++p)
            {
                const size_t nameLen = std::strlen(names[p]);
                bool match = true;
                for (size_t c = 0; c < nameLen; ++c)
                {
                    if (info.title[c] != static_cast<int16_t>(names[p][c]))
                    {
                        match = false;
                        break;
                    }
                }
                if (match)
                    paramId[p] = info.param_id;
            }

            // discover the hidden internal MIDI-CC parameter for channel 1, controller 1.
            // match the full title (up to the utf-16 terminator) so "CC 1" does not match "CC 129".
            static const char* const midiCcTitle = "MIDI Ch. 1 CC 1";
            const size_t ccLen = std::strlen(midiCcTitle);
            bool ccMatch = true;
            for (size_t c = 0; c < ccLen; ++c)
            {
                if (info.title[c] != static_cast<int16_t>(midiCcTitle[c]))
                {
                    ccMatch = false;
                    break;
                }
            }
            if (ccMatch && info.title[ccLen] == 0)
            {
                midiCcParamId = info.param_id;
                hasMidiCcParam = true;
            }
        }
    }

    void setup(const int32_t maxBlockSize, const double sampleRate)
    {
        v3_process_setup setup;
        setup.process_mode = V3_REALTIME;
        setup.symbolic_sample_size = V3_SAMPLE_32;
        setup.max_block_size = maxBlockSize;
        setup.sample_rate = sampleRate;
        v3_cpp_obj(processor)->setup_processing(processor, &setup);

        v3_cpp_obj(component)->activate_bus(component, V3_AUDIO, V3_INPUT, 0, true);
        v3_cpp_obj(component)->activate_bus(component, V3_AUDIO, V3_OUTPUT, 0, true);
        v3_cpp_obj(component)->set_active(component, true);
    }

    void unload()
    {
        // release interfaces acquired through query_interface before terminating the component
        if (controller != nullptr)
        {
            static_cast<v3_funknown*>(static_cast<void*>(*controller))->unref(controller);
            controller = nullptr;
        }
        if (processor != nullptr)
        {
            static_cast<v3_funknown*>(static_cast<void*>(*processor))->unref(processor);
            processor = nullptr;
        }

        if (component != nullptr)
        {
            v3_cpp_obj(component)->set_active(component, false);
            v3_cpp_obj_terminate(component);
            static_cast<v3_funknown*>(static_cast<void*>(*component))->unref(component);
            component = nullptr;
        }
        if (handle != nullptr)
        {
#ifdef DISTRHO_OS_MAC
            if (EntryFn exit = reinterpret_cast<EntryFn>(dlsym(handle, "bundleExit")))
                exit(nullptr);
#else
            if (EntryFn exit = reinterpret_cast<EntryFn>(dlsym(handle, "ModuleExit")))
                exit(nullptr);
#endif
            dlclose(handle);
        }
    }
};

// --------------------------------------------------------------------------------------------------------------------
// independent staircase model of the plugin, computed straight from the absolute schedule

struct StaircaseModel {
    // plain integer/boolean value implied by a normalized automation value
    static float plainGain(const double normalized)
    {
        return static_cast<float>(std::lround(normalized * 3.0)); // range 0..3, integer
    }
    static float plainGate(const double normalized)
    {
        return normalized > 0.5 ? 1.0f : 0.0f; // boolean
    }

    // value of a parameter at absolute frame t, given its points and the value before the first point
    static double valueAt(const std::vector<TimedPoint>& points, const uint32_t t, const double before)
    {
        double value = before;
        for (const TimedPoint& point : points)
        {
            if (point.absoluteFrame <= t)
                value = point.normalized;
            else
                break;
        }
        return value;
    }
};

// --------------------------------------------------------------------------------------------------------------------
// per-block process helper

struct BlockResult {
    std::vector<float> output;
    std::vector<v3_event> midiOut;
};

BlockResult runBlock(LoadedPlugin& plugin,
                     const uint32_t blockStart,
                     const uint32_t blockFrames,
                     const std::vector<float>& timelineInput,
                     const std::map<uint32_t, std::vector<TimedPoint>>& schedule,
                     const std::vector<TimedMidi>& midiSchedule,
                     FakeParamChanges& inChanges,
                     FakeParamChanges& outChanges,
                     FakeEventList& inEvents,
                     FakeEventList& outEvents,
                     v3_process_context* const ctx)
{
    BlockResult result;
    result.output.assign(blockFrames, -999.0f);

    inChanges.clear();
    outChanges.clear();
    inEvents.events.clear();
    outEvents.events.clear();

    // parameter points belonging to this block, offsets rebased to block-local positions
    for (std::map<uint32_t, std::vector<TimedPoint>>::const_iterator it = schedule.begin(); it != schedule.end(); ++it)
    {
        const uint32_t pluginIndex = it->first;
        const std::map<uint32_t, v3_param_id>::const_iterator idIt = plugin.paramId.find(pluginIndex);
        if (idIt == plugin.paramId.end())
            continue;

        FakeParamValueQueue* const queue = inChanges.findOrCreate(idIt->second);
        for (const TimedPoint& point : it->second)
        {
            if (point.absoluteFrame < blockStart || point.absoluteFrame > blockStart + blockFrames)
                continue;
            const int32_t localOffset = static_cast<int32_t>(point.absoluteFrame - blockStart);
            int32_t idx = 0;
            queue->add_point(queue->handle(), localOffset, point.normalized, &idx);
        }
    }

    // MIDI events belonging to this block
    for (const TimedMidi& midi : midiSchedule)
    {
        if (midi.absoluteFrame < blockStart || midi.absoluteFrame >= blockStart + blockFrames)
            continue;

        v3_event event;
        std::memset(&event, 0, sizeof(event));
        event.bus_index = 0;
        event.sample_offset = static_cast<int32_t>(midi.absoluteFrame - blockStart);
        event.type = V3_EVENT_NOTE_ON;
        event.note_on.channel = 0;
        event.note_on.pitch = midi.data1;
        event.note_on.velocity = static_cast<float>(midi.data2) / 127.0f;
        inEvents.events.push_back(event);
    }

    std::vector<float> inBlock(blockFrames);
    for (uint32_t i = 0; i < blockFrames; ++i)
        inBlock[i] = timelineInput[blockStart + i];

    float* inPtr = inBlock.data();
    float* outPtr = result.output.data();

    v3_audio_bus_buffers inBus;
    std::memset(&inBus, 0, sizeof(inBus));
    inBus.num_channels = 1;
    inBus.channel_buffers_32 = &inPtr;

    v3_audio_bus_buffers outBus;
    std::memset(&outBus, 0, sizeof(outBus));
    outBus.num_channels = 1;
    outBus.channel_buffers_32 = &outPtr;

    v3_param_changes** inChangesPtr = inChanges.handle();
    v3_param_changes** outChangesPtr = outChanges.handle();
    v3_event_list** inEventsPtr = inEvents.handle();
    v3_event_list** outEventsPtr = outEvents.handle();

    v3_process_data data;
    std::memset(&data, 0, sizeof(data));
    data.process_mode = V3_REALTIME;
    data.symbolic_sample_size = V3_SAMPLE_32;
    data.nframes = static_cast<int32_t>(blockFrames);
    data.num_input_buses = 1;
    data.num_output_buses = 1;
    data.inputs = &inBus;
    data.outputs = &outBus;
    data.input_params = inChangesPtr;
    data.output_params = outChangesPtr;
    data.input_events = inEventsPtr;
    data.output_events = outEventsPtr;
    data.ctx = ctx;

    const v3_result res = v3_cpp_obj(plugin.processor)->process(plugin.processor, &data);
    CHECK(res == V3_OK);

    result.midiOut = outEvents.events;
    return result;
}

// --------------------------------------------------------------------------------------------------------------------
// read back the plugin's run() log through the real component state interface

std::string readPluginLog(LoadedPlugin& plugin, FakeBStream& stream)
{
    stream.data.clear();
    stream.pos = 0;
    v3_bstream** streamPtr = stream.handle();
    const v3_result res = v3_cpp_obj(plugin.component)->get_state(plugin.component, streamPtr);
    CHECK(res == V3_OK);

    const std::string raw(reinterpret_cast<const char*>(stream.data.data()), stream.data.size());
    const std::string key = "log";
    const std::size_t keyPos = raw.find(key);
    if (keyPos == std::string::npos)
        return std::string();

    std::size_t valueStart = keyPos + key.size();
    if (valueStart < raw.size() && raw[valueStart] == '\0')
        ++valueStart;

    const std::size_t valueEnd = raw.find('\0', valueStart);
    return raw.substr(valueStart, valueEnd == std::string::npos ? std::string::npos : valueEnd - valueStart);
}

// count how many RUN lines the plugin emitted (one per sub-block run)
int countRunLines(const std::string& log)
{
    int count = 0;
    std::size_t pos = 0;
    while ((pos = log.find("RUN ", pos)) != std::string::npos)
    {
        ++count;
        ++pos;
    }
    return count;
}

// --------------------------------------------------------------------------------------------------------------------

void testStaircaseAcrossBlockSizes(const char* const pluginPath)
{
    const uint32_t totalFrames = 60;

    // deterministic, non-zero input
    std::vector<float> input(totalFrames);
    for (uint32_t i = 0; i < totalFrames; ++i)
        input[i] = 0.01f * static_cast<float>(i + 1) - 0.3f;

    // two (plus a trigger) parameter queues with interleaved boundaries
    std::map<uint32_t, std::vector<TimedPoint>> schedule;
    schedule[0].push_back({ 10, 0.6666667 }); // gain -> 2 at frame 10
    schedule[0].push_back({ 40, 1.0 });       // gain -> 3 at frame 40
    schedule[1].push_back({ 5, 0.0 });        // gate closed at frame 5
    schedule[1].push_back({ 25, 1.0 });       // gate open at frame 25
    schedule[1].push_back({ 25, 0.0 });       // duplicate same offset: last one wins (stays closed)
    schedule[1].push_back({ 30, 1.0 });       // gate open at frame 30
    schedule[2].push_back({ 10, 1.0 });       // trigger at frame 10, same time as the gain change
    schedule[2].push_back({ 45, 1.0 });       // trigger at frame 45

    std::vector<TimedMidi> midi;
    midi.push_back({ 5, 0x90, 60, 100 });
    midi.push_back({ 25, 0x90, 64, 110 });
    midi.push_back({ 59, 0x80, 60, 0 });

    // distinct boundary offsets over the whole timeline (same offset merges, duplicates collapse)
    std::vector<uint32_t> distinctBoundaries;
    for (const auto& kv : schedule)
        for (const TimedPoint& p : kv.second)
            if (std::find(distinctBoundaries.begin(), distinctBoundaries.end(), p.absoluteFrame)
                == distinctBoundaries.end())
                distinctBoundaries.push_back(p.absoluteFrame);

    // independent expectation over the whole timeline, always computed from a clean default state
    std::vector<float> expected(totalFrames);
    for (uint32_t t = 0; t < totalFrames; ++t)
    {
        const float gain = StaircaseModel::plainGain(StaircaseModel::valueAt(schedule.at(0), t, 1.0 / 3.0));
        const float gate = StaircaseModel::plainGate(StaircaseModel::valueAt(schedule.at(1), t, 1.0));
        expected[t] = input[t] * gain * gate;
    }

    const uint32_t blockSizes[] = { 60, 16, 13, 7 };

    for (const uint32_t blockSize : blockSizes)
    {
        // fresh plugin instance per block size, so every replay starts from the same clean default state
        LoadedPlugin plugin;
        CHECK(plugin.load(pluginPath));
        plugin.setup(1024, 48000.0);
        CHECK(plugin.paramId.size() == 4);

        FakeParamChanges inChanges, outChanges;
        FakeEventList inEvents, outEvents;
        std::vector<float> got(totalFrames, 0.0f);
        std::vector<v3_event> gotMidi;
        int observedRuns = 0;
        int expectedRuns = 0;
        int blockCount = 0;

        for (uint32_t start = 0; start < totalFrames; start += blockSize)
        {
            const uint32_t frames = std::min(blockSize, totalFrames - start);
            const uint32_t end = start + frames;
            ++blockCount;

            v3_process_context ctx;
            std::memset(&ctx, 0, sizeof(ctx));
            ctx.state = V3_PROCESS_CTX_PLAYING | V3_PROCESS_CTX_PROJECT_TIME_VALID;
            ctx.project_time_in_samples = static_cast<int64_t>(start);

            const int runsBefore = observedRuns;
            BlockResult block = runBlock(plugin, start, frames, input, schedule, midi,
                                         inChanges, outChanges, inEvents, outEvents, &ctx);
            for (uint32_t i = 0; i < frames; ++i)
                got[start + i] = block.output[i];
            for (const v3_event& event : block.midiOut)
            {
                v3_event absoluteEvent = event;
                absoluteEvent.sample_offset += static_cast<int32_t>(start);
                gotMidi.push_back(absoluteEvent);
            }

            // the run log accumulates across blocks; count how many RUN lines this block added
            FakeBStream runStream;
            observedRuns = countRunLines(readPluginLog(plugin, runStream));

            if (gSegmented)
            {
                // count the distinct boundary offsets strictly inside this half-open block
                int boundaries = 0;
                for (const uint32_t boundary : distinctBoundaries)
                    if (boundary > start && boundary < end)
                        ++boundaries;

                expectedRuns += boundaries + 1;
                CHECK(observedRuns - runsBefore == boundaries + 1);
            }
            else
            {
                // legacy path: the whole block is a single run no matter how many boundaries it contains
                CHECK(observedRuns - runsBefore == 1);
            }
        }

        if (gSegmented)
        {
            CHECK(observedRuns == expectedRuns);

            // 1. audio matches the independent staircase sample by sample
            for (uint32_t t = 0; t < totalFrames; ++t)
                CHECK(nearlyEqual(got[t], expected[t]));
        }
        else
        {
            // legacy path never splits, one run per host block
            CHECK(observedRuns == blockCount);
        }

        // 2. every input MIDI event is echoed exactly once at its absolute position in both modes
        CHECK(gotMidi.size() == midi.size());
        for (size_t i = 0; i < midi.size() && i < gotMidi.size(); ++i)
            CHECK(gotMidi[i].sample_offset == static_cast<int32_t>(midi[i].absoluteFrame));

        plugin.unload();
    }
}

// --------------------------------------------------------------------------------------------------------------------

// An inactive input bus is routed by the framework onto its internal silence buffer; segmented pointer offsets must
// stay valid and the block must still run in the expected number of sub-blocks.
void testInactiveBus(const char* const pluginPath)
{
    LoadedPlugin plugin;
    CHECK(plugin.load(pluginPath));
    plugin.setup(1024, 48000.0);
    CHECK(plugin.paramId.size() == 4);

    // deactivate the input bus after setup; the framework must substitute its zero-filled dummy buffer
    v3_cpp_obj(plugin.component)->activate_bus(plugin.component, V3_AUDIO, V3_INPUT, 0, false);

    const uint32_t blockFrames = 16;
    std::vector<float> output(blockFrames, 9.0f);

    FakeParamChanges inChanges, outChanges;
    FakeEventList inEvents, outEvents;

    FakeParamValueQueue* const queue = inChanges.findOrCreate(plugin.paramId.at(0));
    int32_t idx = 0;
    queue->add_point(queue->handle(), 6, 1.0, &idx); // one interior boundary

    float* outPtr = output.data();
    v3_audio_bus_buffers outBus = { 1, 0, { &outPtr } };

    v3_process_data data;
    std::memset(&data, 0, sizeof(data));
    data.symbolic_sample_size = V3_SAMPLE_32;
    data.nframes = static_cast<int32_t>(blockFrames);
    data.num_input_buses = 0; // no active input bus provided by the host
    data.num_output_buses = 1;
    data.inputs = nullptr;
    data.outputs = &outBus;
    data.input_params = inChanges.handle();
    data.output_params = outChanges.handle();
    data.input_events = inEvents.handle();
    data.output_events = outEvents.handle();

    CHECK(v3_cpp_obj(plugin.processor)->process(plugin.processor, &data) == V3_OK);

    // input was the framework silence buffer, so every produced sample is zero
    for (uint32_t t = 0; t < blockFrames; ++t)
        CHECK(nearlyEqual(output[t], 0.0f));

    FakeBStream stream;
    const std::string log = readPluginLog(plugin, stream);
    if (gSegmented)
        CHECK(countRunLines(log) == 2); // split at frame 6 even with an inactive input bus
    else
        CHECK(countRunLines(log) == 1);

    plugin.unload();
}

// --------------------------------------------------------------------------------------------------------------------

// In-place processing: host hands the same buffer as input and output bus. The segmented pointer offsets must keep
// working and the staircase result must still match the independent model.
void testInPlace(const char* const pluginPath)
{
    LoadedPlugin plugin;
    CHECK(plugin.load(pluginPath));
    plugin.setup(1024, 48000.0);
    CHECK(plugin.paramId.size() == 4);

    const uint32_t blockFrames = 20;
    std::vector<float> io(blockFrames);
    std::vector<float> input(blockFrames);
    for (uint32_t i = 0; i < blockFrames; ++i)
    {
        input[i] = 0.1f * static_cast<float>(i + 1) - 1.0f;
        io[i] = input[i];
    }

    FakeParamChanges inChanges, outChanges;
    FakeEventList inEvents, outEvents;

    // gain steps 1 -> 2 at frame 5, then 3 at frame 12
    FakeParamValueQueue* const queue = inChanges.findOrCreate(plugin.paramId.at(0));
    int32_t idx = 0;
    queue->add_point(queue->handle(), 5, 2.0 / 3.0, &idx);
    queue->add_point(queue->handle(), 12, 1.0, &idx);

    float* ioPtr = io.data();
    v3_audio_bus_buffers bus = { 1, 0, { &ioPtr } };

    v3_process_data data;
    std::memset(&data, 0, sizeof(data));
    data.symbolic_sample_size = V3_SAMPLE_32;
    data.nframes = static_cast<int32_t>(blockFrames);
    data.num_input_buses = 1;
    data.num_output_buses = 1;
    data.inputs = &bus;
    data.outputs = &bus; // same buffer for input and output
    data.input_params = inChanges.handle();
    data.output_params = outChanges.handle();
    data.input_events = inEvents.handle();
    data.output_events = outEvents.handle();

    CHECK(v3_cpp_obj(plugin.processor)->process(plugin.processor, &data) == V3_OK);

    for (uint32_t t = 0; t < blockFrames; ++t)
    {
        float gain;
        if (gSegmented)
        {
            // block-internal points are applied at their exact frame
            gain = t < 5 ? 1.0f : (t < 12 ? 2.0f : 3.0f);
        }
        else
        {
            // legacy path: the whole block runs with the default gain before any queued change is applied
            gain = 1.0f;
        }
        CHECK(nearlyEqual(io[t], input[t] * gain));
    }

    plugin.unload();
}

// --------------------------------------------------------------------------------------------------------------------

// Internal MIDI-CC parameters must keep flowing through the existing MIDI mapping (arriving as a MIDI input event),
// and every sub-block run must see a TimePosition advanced by the frames already processed inside this host block.
void testMidiCcRoutingAndTimePosition(const char* const pluginPath)
{
    LoadedPlugin plugin;
    CHECK(plugin.load(pluginPath));
    plugin.setup(1024, 48000.0);
    CHECK(plugin.paramId.size() == 4);
    CHECK(plugin.hasMidiCcParam);

    const uint32_t blockFrames = 24;
    std::vector<float> input(blockFrames);
    for (uint32_t i = 0; i < blockFrames; ++i)
        input[i] = 0.25f;
    std::vector<float> output(blockFrames, 0.0f);

    FakeParamChanges inChanges, outChanges;
    FakeEventList inEvents, outEvents;

    // one real DSP boundary at frame 8 (splits the block), plus an internal MIDI-CC point at frame 16
    FakeParamValueQueue* const gateQueue = inChanges.findOrCreate(plugin.paramId.at(1));
    int32_t idx = 0;
    gateQueue->add_point(gateQueue->handle(), 8, 0.0, &idx);

    FakeParamValueQueue* const ccQueue = inChanges.findOrCreate(plugin.midiCcParamId);
    ccQueue->add_point(ccQueue->handle(), 16, 1.0, &idx);

    float* inPtr = input.data();
    float* outPtr = output.data();
    v3_audio_bus_buffers inBus = { 1, 0, { &inPtr } };
    v3_audio_bus_buffers outBus = { 1, 0, { &outPtr } };

    const int64_t blockProjectTime = 1000;
    v3_process_context ctx;
    std::memset(&ctx, 0, sizeof(ctx));
    ctx.state = V3_PROCESS_CTX_PLAYING | V3_PROCESS_CTX_PROJECT_TIME_VALID;
    ctx.project_time_in_samples = blockProjectTime;

    v3_process_data data;
    std::memset(&data, 0, sizeof(data));
    data.symbolic_sample_size = V3_SAMPLE_32;
    data.nframes = static_cast<int32_t>(blockFrames);
    data.num_input_buses = 1;
    data.num_output_buses = 1;
    data.inputs = &inBus;
    data.outputs = &outBus;
    data.input_params = inChanges.handle();
    data.output_params = outChanges.handle();
    data.input_events = inEvents.handle();
    data.output_events = outEvents.handle();
    data.ctx = &ctx;

    CHECK(v3_cpp_obj(plugin.processor)->process(plugin.processor, &data) == V3_OK);

    FakeBStream stream;
    const std::string log = readPluginLog(plugin, stream);

    if (gSegmented)
    {
        // the single real DSP boundary yields exactly 2 runs; the MIDI-CC point does not add a DSP boundary
        CHECK(countRunLines(log) == 2);

        // the two runs must see the block context advanced by 0 and then by 8 processed frames
        CHECK(log.find("time=1000 ") != std::string::npos);
        CHECK(log.find("time=1008 ") != std::string::npos);
    }
    else
    {
        // legacy path runs the whole block once, still at the original block start time
        CHECK(countRunLines(log) == 1);
        CHECK(log.find("time=1000 ") != std::string::npos);
    }

    // the internal MIDI-CC parameter reached the plugin as a MIDI CC input event and was echoed back,
    // proving it never went through the regular DSP parameter path
    bool sawCc = false;
    for (const v3_event& event : outEvents.events)
    {
        if (event.type == V3_EVENT_LEGACY_MIDI_CC_OUT &&
            event.sample_offset == 16 &&
            event.midi_cc_out.cc_number == 1)
        {
            sawCc = true;
        }
    }
    CHECK(sawCc);

    plugin.unload();
}

// --------------------------------------------------------------------------------------------------------------------

void testTailAndZeroAndInvalid(LoadedPlugin& plugin)
{
    const uint32_t blockFrames = 32;
    std::vector<float> input(blockFrames);
    for (uint32_t i = 0; i < blockFrames; ++i)
        input[i] = 0.5f;

    FakeParamChanges inChanges, outChanges;
    FakeEventList inEvents, outEvents;

    // tail point: offset exactly equal to block length must not create a zero-length run
    {
        inChanges.clear();
        outChanges.clear();
        inEvents.events.clear();
        outEvents.events.clear();

        const v3_param_id gainId = plugin.paramId.at(0);
        FakeParamValueQueue* const queue = inChanges.findOrCreate(gainId);
        int32_t idx = 0;
        queue->add_point(queue->handle(), static_cast<int32_t>(blockFrames), 1.0, &idx);

        std::vector<float> out(blockFrames, -7.0f);
        float* inPtr = input.data();
        float* outPtr = out.data();
        v3_audio_bus_buffers inBus = { 1, 0, { &inPtr } };
        v3_audio_bus_buffers outBus = { 1, 0, { &outPtr } };
        v3_process_data data;
        std::memset(&data, 0, sizeof(data));
        data.symbolic_sample_size = V3_SAMPLE_32;
        data.nframes = static_cast<int32_t>(blockFrames);
        data.num_input_buses = 1;
        data.num_output_buses = 1;
        data.inputs = &inBus;
        data.outputs = &outBus;
        data.input_params = inChanges.handle();
        data.output_params = outChanges.handle();
        data.input_events = inEvents.handle();
        data.output_events = outEvents.handle();

        CHECK(v3_cpp_obj(plugin.processor)->process(plugin.processor, &data) == V3_OK);

        FakeBStream stream;
        const std::string log = readPluginLog(plugin, stream);
        CHECK(countRunLines(log) == 1); // first run on this instance: one full run, no zero-length one
    }

    // zero frame block: no run, but the call is accepted and output params settle
    {
        inChanges.clear();
        outChanges.clear();
        inEvents.events.clear();
        outEvents.events.clear();

        v3_process_data data;
        std::memset(&data, 0, sizeof(data));
        data.symbolic_sample_size = V3_SAMPLE_32;
        data.nframes = 0;
        data.input_params = inChanges.handle();
        data.output_params = outChanges.handle();
        data.input_events = inEvents.handle();
        data.output_events = outEvents.handle();

        CHECK(v3_cpp_obj(plugin.processor)->process(plugin.processor, &data) == V3_OK);
    }

    if (gSegmented)
    {
        // invalid queues must be rejected before any audio of the block is touched
        const struct InvalidCase { int32_t firstOffset; int32_t secondOffset; } cases[] = {
            { -1, 0 },
            { static_cast<int32_t>(blockFrames) + 1, 0 },
            { 10, 5 },
        };

        for (const InvalidCase& invalid : cases)
        {
            inChanges.clear();
            outChanges.clear();
            inEvents.events.clear();
            outEvents.events.clear();

            const v3_param_id gainId = plugin.paramId.at(0);
            FakeParamValueQueue* const queue = inChanges.findOrCreate(gainId);
            int32_t idx = 0;
            queue->add_point(queue->handle(), invalid.firstOffset, 0.5, &idx);
            queue->add_point(queue->handle(), invalid.secondOffset, 0.8, &idx);

            std::vector<float> out(blockFrames, 3.5f);
            const float sentinel = out[0];
            float* inPtr = input.data();
            float* outPtr = out.data();
            v3_audio_bus_buffers inBus = { 1, 0, { &inPtr } };
            v3_audio_bus_buffers outBus = { 1, 0, { &outPtr } };
            v3_process_data data;
            std::memset(&data, 0, sizeof(data));
            data.symbolic_sample_size = V3_SAMPLE_32;
            data.nframes = static_cast<int32_t>(blockFrames);
            data.num_input_buses = 1;
            data.num_output_buses = 1;
            data.inputs = &inBus;
            data.outputs = &outBus;
            data.input_params = inChanges.handle();
            data.output_params = outChanges.handle();
            data.input_events = inEvents.handle();
            data.output_events = outEvents.handle();

            const v3_result res = v3_cpp_obj(plugin.processor)->process(plugin.processor, &data);
            CHECK(res == V3_INVALID_ARG);
            CHECK(out[0] == sentinel); // untouched, no audio processed before rejection
        }
    }
    else
    {
        // legacy behaviour: the same malformed queue is not rejected, the block still runs exactly once
        inChanges.clear();
        outChanges.clear();
        inEvents.events.clear();
        outEvents.events.clear();

        const v3_param_id gainId = plugin.paramId.at(0);
        FakeParamValueQueue* const queue = inChanges.findOrCreate(gainId);
        int32_t idx = 0;
        queue->add_point(queue->handle(), 10, 0.5, &idx);
        queue->add_point(queue->handle(), 5, 0.8, &idx); // out of order, tolerated historically

        std::vector<float> out(blockFrames, 1.25f);
        float* inPtr = input.data();
        float* outPtr = out.data();
        v3_audio_bus_buffers inBus = { 1, 0, { &inPtr } };
        v3_audio_bus_buffers outBus = { 1, 0, { &outPtr } };
        v3_process_data data;
        std::memset(&data, 0, sizeof(data));
        data.symbolic_sample_size = V3_SAMPLE_32;
        data.nframes = static_cast<int32_t>(blockFrames);
        data.num_input_buses = 1;
        data.num_output_buses = 1;
        data.inputs = &inBus;
        data.outputs = &outBus;
        data.input_params = inChanges.handle();
        data.output_params = outChanges.handle();
        data.input_events = inEvents.handle();
        data.output_events = outEvents.handle();

        FakeBStream beforeStream;
        const int runsBefore = countRunLines(readPluginLog(plugin, beforeStream));

        CHECK(v3_cpp_obj(plugin.processor)->process(plugin.processor, &data) == V3_OK);

        FakeBStream stream;
        CHECK(countRunLines(readPluginLog(plugin, stream)) - runsBefore == 1); // never segmented
    }
}

// --------------------------------------------------------------------------------------------------------------------

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        std::fprintf(stderr, "usage: %s <plugin-vst3-binary> [on|off]\n", argv[0]);
        return 2;
    }

    if (argc >= 3)
        gSegmented = std::strcmp(argv[2], "off") != 0;

    // the staircase test loads its own fresh plugin instance per block size
    testStaircaseAcrossBlockSizes(argv[1]);

    // in-place input/output buffer handling
    testInPlace(argv[1]);

    // inactive input bus handling
    testInactiveBus(argv[1]);

    // MIDI-CC routing and per-segment TimePosition, on its own fresh instance
    testMidiCcRoutingAndTimePosition(argv[1]);

    // separate fresh instance for the tail / zero-frame / invalid-queue checks
    {
        LoadedPlugin plugin;
        if (! plugin.load(argv[1]))
        {
            std::fprintf(stderr, "could not load plugin %s\n", argv[1]);
            return 2;
        }

        plugin.setup(1024, 48000.0);
        CHECK(plugin.paramId.size() == 4);

        testTailAndZeroAndInvalid(plugin);

        plugin.unload();
    }

    std::printf("segmented VST3 host (%s): %d checks, %d failures\n",
                gSegmented ? "on" : "off", gChecks, gFailures);
    return gFailures == 0 ? 0 : 1;
}
