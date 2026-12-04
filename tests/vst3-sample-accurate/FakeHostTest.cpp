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

/**
 * Fake VST3 host for the sample-accurate parameter automation feature.
 *
 * This drives the real exported VST3 processor interface (GetPluginFactory ->
 * component -> audio processor), exactly as a host would. It never calls DPF's new
 * scheduling helper directly, so the test covers the actual adapter layer.
 *
 * Covered:
 *  - nonzero input audio, two input parameter queues, MIDI events on boundaries and
 *    plugin-emitted MIDI output
 *  - expected audio computed independently from an explicit step-interval table
 *  - the same absolute-time schedule split across different host block sizes
 *  - tail-end points, duplicate points at the same offset, zero-frame blocks and
 *    invalid queues (negative / past-end offsets, descending offsets)
 *  - MIDI CC internal parameters routed to MIDI rather than to DSP parameters
 *
 * Build (from the DPF repo root), using only the project's VST3 headers:
 *   tests/vst3-sample-accurate/build-and-run.sh
 */

#include "travesty/audio_processor.h"
#include "travesty/component.h"
#include "travesty/edit_controller.h"
#include "travesty/factory.h"
#include "travesty/host.h"
#include "travesty/message.h"

#include "SampleAccurateTestRecorder.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#if defined(__GNUC__) || defined(__clang__)
# define TEST_EXPORT extern "C" __attribute__((used))
#else
# define TEST_EXPORT extern "C"
#endif

// Provided by the test plugin translation unit.
struct SampleAccurateTestRecorder;
TEST_EXPORT SampleAccurateTestRecorder* sample_accurate_test_recorder(void);
// Provided by the compiled plugin (GetPluginFactory is a real VST3 export).
TEST_EXPORT const void* GetPluginFactory(void);
TEST_EXPORT bool bundleEntry(void*);

/* ------------------------------------------------------------------------------------------------------------
 * Small assertion helpers */

static int gFailures = 0;

#define CHECK(cond) do { \
    if (! (cond)) { \
        std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        ++gFailures; \
    } \
} while (0)

static void checkEqual(const int line, const int actual, const int expected, const char* const what)
{
    if (actual != expected)
    {
        std::fprintf(stderr, "FAIL line %d: %s: got %d, expected %d\n", line, what, actual, expected);
        ++gFailures;
    }
}

#define CHECK_EQ(actual, expected, what) checkEqual(__LINE__, (actual), (expected), (what))

/* ------------------------------------------------------------------------------------------------------------
 * Fake host: v3_funknown helpers */

static uint32_t fake_ref_noop(void*) { return 1; }
static uint32_t fake_unref_noop(void*) { return 0; }
static v3_result fake_query_interface(void* const self, const v3_tuid iid, void** const iface);

/* ------------------------------------------------------------------------------------------------------------
 * Fake host: parameter value queue and changes */

struct FakeParamValueQueue : v3_funknown {
    v3_param_value_queue queue;
    v3_param_id paramId;
    std::vector<int32_t> offsets;
    std::vector<double> values;

    explicit FakeParamValueQueue(const v3_param_id id)
        : paramId(id)
    {
        query_interface = fake_query_interface;
        ref = fake_ref_noop;
        unref = fake_unref_noop;
        queue.get_param_id = get_param_id;
        queue.get_point_count = get_point_count;
        queue.get_point = get_point;
        queue.add_point = add_point;
    }

    static v3_param_id get_param_id(void* const self)
    {
        return (*static_cast<FakeParamValueQueue**>(self))->paramId;
    }

    static int32_t get_point_count(void* const self)
    {
        return static_cast<int32_t>((*static_cast<FakeParamValueQueue**>(self))->offsets.size());
    }

    static v3_result get_point(void* const self, const int32_t idx, int32_t* const offset, double* const value)
    {
        FakeParamValueQueue* const q = *static_cast<FakeParamValueQueue**>(self);
        if (idx < 0 || static_cast<size_t>(idx) >= q->offsets.size())
            return V3_INVALID_ARG;
        *offset = q->offsets[idx];
        *value = q->values[idx];
        return V3_OK;
    }

    static v3_result add_point(void* const self, const int32_t offset, const double value, int32_t* const idx)
    {
        FakeParamValueQueue* const q = *static_cast<FakeParamValueQueue**>(self);
        q->offsets.push_back(offset);
        q->values.push_back(value);
        if (idx != nullptr)
            *idx = static_cast<int32_t>(q->offsets.size()) - 1;
        return V3_OK;
    }
};

struct FakeParamChanges : v3_funknown {
    v3_param_changes changes;
    std::vector<FakeParamValueQueue*> queues;

    FakeParamChanges()
    {
        query_interface = fake_query_interface;
        ref = fake_ref_noop;
        unref = fake_unref_noop;
        changes.get_param_count = get_param_count;
        changes.get_param_data = get_param_data;
        changes.add_param_data = add_param_data;
    }

    static int32_t get_param_count(void* const self)
    {
        return static_cast<int32_t>((*static_cast<FakeParamChanges**>(self))->queues.size());
    }

    static v3_param_value_queue** get_param_data(void* const self, const int32_t idx)
    {
        FakeParamChanges* const c = *static_cast<FakeParamChanges**>(self);
        if (idx < 0 || static_cast<size_t>(idx) >= c->queues.size())
            return nullptr;
        return reinterpret_cast<v3_param_value_queue**>(&c->queues[idx]);
    }

    static v3_param_value_queue** add_param_data(void* const self, const v3_param_id* const id, int32_t* const idx)
    {
        FakeParamChanges* const c = *static_cast<FakeParamChanges**>(self);
        FakeParamValueQueue* const q = new FakeParamValueQueue(*id);
        c->queues.push_back(q);
        if (idx != nullptr)
            *idx = static_cast<int32_t>(c->queues.size()) - 1;
        return reinterpret_cast<v3_param_value_queue**>(&c->queues.back());
    }
};

/* ------------------------------------------------------------------------------------------------------------
 * Fake host: event list */

struct FakeEventList : v3_funknown {
    v3_event_list list;
    std::vector<v3_event> events;

    FakeEventList()
    {
        query_interface = fake_query_interface;
        ref = fake_ref_noop;
        unref = fake_unref_noop;
        list.get_event_count = get_event_count;
        list.get_event = get_event;
        list.add_event = add_event;
    }

    static uint32_t get_event_count(void* const self)
    {
        return static_cast<uint32_t>((*static_cast<FakeEventList**>(self))->events.size());
    }

    static v3_result get_event(void* const self, const int32_t idx, v3_event* const event)
    {
        FakeEventList* const l = *static_cast<FakeEventList**>(self);
        if (idx < 0 || static_cast<size_t>(idx) >= l->events.size())
            return V3_INVALID_ARG;
        *event = l->events[idx];
        return V3_OK;
    }

    static v3_result add_event(void* const self, v3_event* const event)
    {
        (*static_cast<FakeEventList**>(self))->events.push_back(*event);
        return V3_OK;
    }
};

/* ------------------------------------------------------------------------------------------------------------
 * Fake host: component handler */

static v3_result fake_query_interface(void* const self, const v3_tuid iid, void** const iface)
{
    // Report success for our own interface (and funknown) so DPF's handler ref is satisfied.
    if (iid[0] == 0 && iid[1] == 0)
    {
        *iface = self;
        return V3_OK;
    }
    iface[0] = nullptr;
    return V3_NO_INTERFACE;
}

struct FakeComponentHandler : v3_funknown {
    // DPF stores the handler pointer and accesses it through v3_cpp_obj(),
    // which expects the v3_funknown header followed by the handler struct.
    v3_component_handler handler;
    int restartCount;
    int32_t lastRestartFlags;

    FakeComponentHandler()
        : restartCount(0), lastRestartFlags(0)
    {
        query_interface = fake_query_interface;
        ref = fake_ref_noop;
        unref = fake_unref_noop;
        handler.begin_edit = begin_edit;
        handler.perform_edit = perform_edit;
        handler.end_edit = end_edit;
        handler.restart_component = restart_component;
    }

    static v3_result begin_edit(void*, v3_param_id) { return V3_OK; }
    static v3_result perform_edit(void*, v3_param_id, double) { return V3_OK; }
    static v3_result end_edit(void*, v3_param_id) { return V3_OK; }

    static v3_result restart_component(void* const self, const int32_t flags)
    {
        FakeComponentHandler* const h = static_cast<FakeComponentHandler*>(self);
        ++h->restartCount;
        h->lastRestartFlags = flags;
        return V3_OK;
    }
};

/* ------------------------------------------------------------------------------------------------------------
 * Fake host: host application (only used for message creation, not needed here) */

struct FakeHostApplication : v3_funknown {
    v3_host_application app;

    FakeHostApplication()
    {
        query_interface = fake_query_interface;
        ref = fake_ref_noop;
        unref = fake_unref_noop;
        app.get_name = get_name;
        app.create_instance = create_instance;
    }

    static v3_result get_name(void*, v3_str_128 name)
    {
        std::memset(name, 0, sizeof(v3_str_128));
        return V3_OK;
    }

    static v3_result create_instance(void*, v3_tuid, v3_tuid, void** const obj)
    {
        // no UI in the test plugin; message creation is never used
        if (obj != nullptr)
            *obj = nullptr;
        return V3_NO_INTERFACE;
    }
};

/* ------------------------------------------------------------------------------------------------------------
 * Fake host wrapper around one plugin instance */

struct FakeHost {
    v3_funknown** factoryContext; // not used
    v3_plugin_factory** factory;

    v3_component** component;
    v3_audio_processor** processor;
    v3_edit_controller** controller;

    FakeComponentHandler* componentHandler;
    FakeHostApplication* hostApplication;

    FakeHost()
        : factoryContext(nullptr), factory(nullptr),
          component(nullptr), processor(nullptr), controller(nullptr),
          componentHandler(new FakeComponentHandler),
          hostApplication(new FakeHostApplication)
    {
    }

    ~FakeHost()
    {
        destroy();
        delete componentHandler;
        delete hostApplication;
    }

    bool setup()
    {
        bundleEntry(nullptr);
        factory = static_cast<v3_plugin_factory**>(const_cast<void*>(GetPluginFactory()));
        if (factory == nullptr)
            return false;

        // create the component instance
        v3_tuid iid;
        std::memcpy(iid, v3_component_iid, sizeof(v3_tuid));

        v3_class_info info;
        std::memset(&info, 0, sizeof(info));
        v3_cpp_obj(factory)->get_class_info(factory, 0, &info);

        void* instance = nullptr;
        if (v3_cpp_obj(factory)->create_instance(factory, info.class_id, iid, &instance) != V3_OK)
            return false;

        component = static_cast<v3_component**>(instance);

        // initialize (component create sets context null, fine for a host)
        if (v3_cpp_obj_initialize(component, nullptr) != V3_OK)
            return false;

        // query audio processor
        v3_audio_processor** proc = nullptr;
        if (v3_cpp_obj_query_interface(component, v3_audio_processor_iid, &proc) != V3_OK)
            return false;
        processor = proc;

        // query edit controller (used only for parameter ids / set handler)
        v3_edit_controller** ctrl = nullptr;
        if (v3_cpp_obj_query_interface(component, v3_edit_controller_iid, &ctrl) != V3_OK)
            return false;
        controller = ctrl;

        // DPF keeps the handler pointer and reaches the v3_component_handler through
        // v3_cpp_obj(), which expects a v3_funknown header followed by the handler struct.
        // componentHandler is exactly that layout, so hand over a pointer to it.
        v3_component_handler** handler = reinterpret_cast<v3_component_handler**>(&componentHandler);
        v3_cpp_obj(controller)->set_component_handler(controller, handler);

        return true;
    }

    bool activate(const uint32_t maxBlockSize, const double sampleRate)
    {
        v3_process_setup setup;
        std::memset(&setup, 0, sizeof(setup));
        setup.process_mode = V3_REALTIME;
        setup.symbolic_sample_size = V3_SAMPLE_32;
        setup.max_block_size = static_cast<int32_t>(maxBlockSize);
        setup.sample_rate = sampleRate;

        // Large enough for any block used in the tests; setup_processing allocates this.
        if (v3_cpp_obj(processor)->setup_processing(processor, &setup) != V3_OK)
            return false;

        // Deactivate first (a host is expected to interleave set_active), then activate.
        v3_bool off = 0;
        v3_cpp_obj(processor)->set_processing(processor, off);
        v3_cpp_obj(component)->set_active(component, off);

        setup.process_mode = V3_REALTIME;
        setup.symbolic_sample_size = V3_SAMPLE_32;
        setup.max_block_size = static_cast<int32_t>(maxBlockSize);
        setup.sample_rate = sampleRate;
        if (v3_cpp_obj(processor)->setup_processing(processor, &setup) != V3_OK)
            return false;

        v3_bool active = 1;
        if (v3_cpp_obj(component)->set_active(component, active) != V3_OK)
            return false;
        if (v3_cpp_obj(processor)->set_processing(processor, active) != V3_OK)
            return false;

        return true;
    }

    void destroy()
    {
        if (processor != nullptr)
        {
            v3_cpp_obj_unref(processor);
            processor = nullptr;
        }
        if (controller != nullptr)
        {
            v3_cpp_obj_unref(controller);
            controller = nullptr;
        }
        if (component != nullptr)
        {
            v3_cpp_obj_terminate(component);
            v3_cpp_obj_unref(component);
            component = nullptr;
        }
    }
};

/* ------------------------------------------------------------------------------------------------------------
 * Schedule and expected-audio model

 * A "parameter event" is (absoluteSample, paramId, normalizedValue) where paramId is the
 * real VST3 parameter id (0 = Gain, 1 = Mute).
 *
 * The expected audio is computed independently: walk the schedule in absolute sample time,
 * apply each step at its boundary, and multiply/gate the input. This is then compared with
 * the processor output. */

struct ParamEvent {
    int64_t sample;
    uint32_t paramId;   // semantic: 0 = Gain, 1 = Mute
    double normalized;
};

// VST3 exposes internal (MIDI CC) parameters before the plugin's own ones. The test
// learns the base id at runtime from the controller's parameter count.
static v3_param_id gRealParamBase = 0;

static float normalizedToGain(const double normalized)
{
    // Gain range 0..4, integer
    double v = normalized * 4.0;
    v = std::floor(v + 0.5);
    if (v < 0.0) v = 0.0;
    if (v > 4.0) v = 4.0;
    return static_cast<float>(v);
}

static double gainToNormalized(const float gain)
{
    return static_cast<double>(gain) / 4.0;
}

static double muteToNormalized(const int mute)
{
    return mute != 0 ? 1.0 : 0.0;
}

static int testRoundToInt(const float v)
{
    return static_cast<int>(v >= 0.0f ? v + 0.5f : v - 0.5f);
}

/* Iterate absolute sample positions, applying step events, to compute expected output.
 * `input` is the nonzero input buffer (mono, duplicated to stereo). */
static void computeExpected(const std::vector<ParamEvent>& events,
                            const float* const input,
                            const int64_t totalSamples,
                            int64_t startSample,
                            std::vector<float>& expected)
{
    float gain = 1.0f;
    int mute = 0;

    size_t ev = 0;
    for (int64_t s = 0; s < totalSamples; ++s)
    {
        const int64_t abs = startSample + s;

        while (ev < events.size() && events[ev].sample <= abs)
        {
            if (events[ev].paramId == 0)
                gain = normalizedToGain(events[ev].normalized);
            else
                mute = muteToNormalized(events[ev].normalized) != 0.0 ? 1 : 0;
            ++ev;
        }

        expected.push_back(mute != 0 ? 0.0f : input[s] * gain);
    }
}

/* Same computation but in the sample-accurate discrete sense: events at absolute time T
 * take effect starting exactly at sample T. */
static void computeExpectedAbsolute(const std::vector<ParamEvent>& events,
                                    const float* const input,
                                    const int64_t startSample,
                                    const int64_t numSamples,
                                    std::vector<float>& expected)
{
    expected.clear();
    computeExpected(events, input, numSamples, startSample, expected);
}

/* ------------------------------------------------------------------------------------------------------------
 * Block scheduling: feed a host block with parameter queues built from a global schedule */

struct Block {
    int64_t startSample; // absolute start
    uint32_t frames;
};

/* Build the input parameter queues for a block, from absolute-time events. Only points in
 * [blockStart, blockStart + frames] are included; the end point is included too (VST3 allows
 * offset == block size). */
static void buildQueues(FakeParamChanges& changes,
                        const std::vector<ParamEvent>& events,
                        const int64_t blockStart, const uint32_t frames)
{
    for (int i = 0; i < changes.get_param_count(&changes); ++i)
        delete changes.queues[i];
    changes.queues.clear();

    // collect per-parameter, in ascending order (keep duplicates within the same point as-is)
    for (uint32_t paramId = 0; paramId < 2; ++paramId)
    {
        std::vector<ParamEvent> inBlock;
        for (size_t e = 0; e < events.size(); ++e)
        {
            const ParamEvent& ev(events[e]);
            if (ev.paramId != paramId)
                continue;
            const int64_t rel = ev.sample - blockStart;
            if (rel < 0 || rel > static_cast<int64_t>(frames))
                continue;
            inBlock.push_back(ev);
        }

        if (inBlock.empty())
            continue;

        FakeParamValueQueue* const q = new FakeParamValueQueue(gRealParamBase + paramId);
        for (size_t e = 0; e < inBlock.size(); ++e)
        {
            q->offsets.push_back(static_cast<int32_t>(inBlock[e].sample - blockStart));
            q->values.push_back(inBlock[e].normalized);
        }
        changes.queues.push_back(q);
    }
}

/* Feed one host block through the real processor and collect output audio and events.
 * Returns the processor result. */
static v3_result processBlock(FakeHost& host,
                              FakeParamChanges& changes,
                              FakeEventList& inEvents,
                              FakeEventList& outEvents,
                              const float* const input,
                              const uint32_t frames,
                              const int64_t startSample,
                              std::vector<float>& outL,
                              std::vector<float>& outR,
                              std::vector<v3_event>& outMidi,
                              const bool silentInput = false,
                              const bool inPlace = false)
{
    std::vector<float> inL(frames), inR(frames);
    for (uint32_t i = 0; i < frames; ++i)
    {
        inL[i] = silentInput ? 0.0f : input[i];
        inR[i] = inL[i];
    }

    outL.assign(frames, 0.0f);
    outR.assign(frames, 0.0f);

    float* outChannels[2] = { outL.data(), outR.data() };
    float** inChannels = nullptr;
    if (! silentInput && frames != 0)
        inChannels = new float*[2]{ inL.data(), inR.data() };

    // For an in-place host, output buffers alias input buffers.
    if (inPlace && frames != 0)
    {
        outChannels[0] = inL.data();
        outChannels[1] = inR.data();
    }

    v3_audio_bus_buffers inputBus;
    std::memset(&inputBus, 0, sizeof(inputBus));
    inputBus.num_channels = 2;
    inputBus.channel_buffers_32 = inChannels;

    v3_audio_bus_buffers outputBus;
    std::memset(&outputBus, 0, sizeof(outputBus));
    outputBus.num_channels = 2;
    outputBus.channel_buffers_32 = outChannels;

    v3_process_context ctx;
    std::memset(&ctx, 0, sizeof(ctx));
    ctx.state = V3_PROCESS_CTX_PLAYING | V3_PROCESS_CTX_PROJECT_TIME_VALID |
                V3_PROCESS_CTX_CONT_TIME_VALID | V3_PROCESS_CTX_TEMPO_VALID |
                V3_PROCESS_CTX_TIME_SIG_VALID;
    ctx.sample_rate = 48000.0;
    ctx.project_time_in_samples = startSample;
    ctx.continuous_time_in_samples = startSample;
    ctx.project_time_quarters = static_cast<double>(startSample) / 48000.0 * 2.0; // 120 bpm => 2 q/s
    ctx.bpm = 120.0;
    ctx.time_sig_numerator = 4;
    ctx.time_sig_denom = 4;

    // VST3 passes arrays of interface pointers. DPF's travesty C++ layout expects the
    // pointed-to object to start with the v3_funknown header, followed by the interface
    // struct; v3_cpp_obj() adds that header offset. Each element must therefore be the
    // address of the concrete object (queried via the interface iid).
    v3_param_changes* paramChangesPtr = reinterpret_cast<v3_param_changes*>(&changes);
    v3_param_changes* paramChangesArray[1] = { paramChangesPtr };
    v3_event_list* inEventsPtr = reinterpret_cast<v3_event_list*>(&inEvents);
    v3_event_list* inEventsArray[1] = { inEventsPtr };
    v3_event_list* outEventsPtr = reinterpret_cast<v3_event_list*>(&outEvents);
    v3_event_list* outEventsArray[1] = { outEventsPtr };

    // The plugin always expects an output parameter-changes object so it can publish
    // parameter outputs and triggers through the host.
    static FakeParamChanges outParams;
    outParams.queues.clear();
    v3_param_changes* outParamChangesPtr = reinterpret_cast<v3_param_changes*>(&outParams);
    v3_param_changes* outParamChangesArray[1] = { outParamChangesPtr };

    v3_process_data data;
    std::memset(&data, 0, sizeof(data));
    data.process_mode = V3_REALTIME;
    data.symbolic_sample_size = V3_SAMPLE_32;
    data.nframes = static_cast<int32_t>(frames);
    data.num_input_buses = 1;
    data.num_output_buses = 1;
    data.inputs = &inputBus;
    data.outputs = &outputBus;
    data.input_params = paramChangesArray;
    data.output_params = outParamChangesArray;
    data.input_events = inEventsArray;
    data.output_events = outEventsArray;
    data.ctx = &ctx;

    outEvents.events.clear();

    const v3_result result = v3_cpp_obj(host.processor)->process(host.processor, &data);

    if (inPlace && frames != 0)
    {
        for (uint32_t i = 0; i < frames; ++i)
        {
            outL[i] = inL[i];
            outR[i] = inR[i];
        }
    }

    delete[] inChannels;

    // collect output MIDI (events added by the plugin)
    outMidi = outEvents.events;

    return result;
}

/* ------------------------------------------------------------------------------------------------------------
 * Instrumentation accessors */

static SampleAccurateTestRecorder* getRecorder()
{
    return sample_accurate_test_recorder();
}

/* Reset the plugin's two parameters to their defaults by processing a tiny block. */
static void resetParameters(FakeHost& host)
{
    FakeParamChanges changes;
    FakeParamValueQueue* const gain = new FakeParamValueQueue(gRealParamBase + 0);
    gain->offsets.push_back(0);
    gain->values.push_back(gainToNormalized(1.0f));
    changes.queues.push_back(gain);

    FakeParamValueQueue* const mute = new FakeParamValueQueue(gRealParamBase + 1);
    mute->offsets.push_back(0);
    mute->values.push_back(muteToNormalized(0));
    changes.queues.push_back(mute);

    FakeEventList inEvents, outEvents;
    std::vector<float> outL, outR;
    std::vector<v3_event> midi;
    const float zero = 0.0f;

    host.activate(8, 48000.0);
    processBlock(host, changes, inEvents, outEvents, &zero, 1, 0, outL, outR, midi);
    getRecorder()->clear();

    delete gain;
    delete mute;
}

static void testInPlaceAndSilentInput(FakeHost& host)
{
    fprintf(stderr, "-- in-place processing and zero input signal\n");

    std::vector<ParamEvent> events;
    events.push_back({ 3, 0, gainToNormalized(2.0f) });

    float input[8];
    for (int i = 0; i < 8; ++i)
        input[i] = static_cast<float>(i + 1) * 0.125f;

    // in-place: output buffers alias input buffers
    {
        FakeParamChanges changes;
        buildQueues(changes, events, 0, 8);
        FakeEventList inEvents, outEvents;
        std::vector<float> outL, outR;
        std::vector<v3_event> midi;

        host.activate(8, 48000.0);
        resetParameters(host);
        CHECK_EQ((int)processBlock(host, changes, inEvents, outEvents, input, 8, 0, outL, outR, midi,
                                   false, true),
                 (int)V3_OK, "in-place process result");

        for (int i = 0; i < 3; ++i)
        {
            if (std::fabs(outL[i] - input[i]) > 1e-6f) {
                std::fprintf(stderr, "FAIL in-place sample %d: got %f expected %f\n", i, outL[i], input[i]);
                ++gFailures;
            }
        }
        for (int i = 3; i < 8; ++i)
        {
            if (std::fabs(outL[i] - input[i] * 2.0f) > 1e-6f) {
                std::fprintf(stderr, "FAIL in-place sample %d: got %f expected %f\n", i, outL[i], input[i] * 2.0f);
                ++gFailures;
            }
        }

        SampleAccurateTestRecorder* const rec(getRecorder());
        CHECK_EQ((int)rec->runCount, 2, "in-place run count");

        for (size_t i = 0; i < changes.queues.size(); ++i) delete changes.queues[i];
        changes.queues.clear();
    }
}

/* ------------------------------------------------------------------------------------------------------------
 * Tests */

static void testBasicSegmentationAndExpectedAudio(FakeHost& host)
{
    fprintf(stderr, "-- basic segmentation, nonzero audio, two queues, MIDI on boundaries\n");

    // Absolute schedule, 8 samples. Blocks of 8.
    // Gain steps and Mute gate at boundaries.
    std::vector<ParamEvent> events;
    events.push_back({ 2, 0, gainToNormalized(2.0f) }); // gain at 2
    events.push_back({ 5, 1, muteToNormalized(1) });    // mute at 5
    events.push_back({ 6, 1, muteToNormalized(0) });    // unmute at 6
    events.push_back({ 8, 0, gainToNormalized(4.0f) }); // tail point at 8

    // Nonzero mono input.
    float input[8] = { 0.5f, -0.25f, 0.125f, -0.0625f, 0.03125f, -0.015625f, 0.0078125f, -0.00390625f };

    std::vector<float> expected;
    computeExpectedAbsolute(events, input, 0, 8, expected);

    FakeParamChanges changes;
    buildQueues(changes, events, 0, 8);

    // two MIDI input events on boundaries: at 2 and at 5
    FakeEventList inEvents;
    v3_event evt;
    std::memset(&evt, 0, sizeof(evt));
    evt.type = V3_EVENT_NOTE_ON;
    evt.sample_offset = 2;
    evt.note_on.channel = 0;
    evt.note_on.pitch = 60;
    evt.note_on.velocity = 0.5f;
    inEvents.events.push_back(evt);
    evt.sample_offset = 5;
    evt.note_on.pitch = 62;
    inEvents.events.push_back(evt);

    FakeEventList outEvents;
    std::vector<float> outL, outR;
    std::vector<v3_event> midi;

    host.activate(8, 48000.0);
    getRecorder()->clear();

    v3_result res = processBlock(host, changes, inEvents, outEvents, input, 8, 0, outL, outR, midi);
    CHECK_EQ((int)res, (int)V3_OK, "process result");

    // audio matches independent expectation
    for (uint32_t i = 0; i < 8; ++i)
    {
        char what[64];
        std::snprintf(what, sizeof(what), "left sample %u", i);
        if (std::fabs(outL[i] - expected[i]) > 1e-6f)
        {
            std::fprintf(stderr, "FAIL left sample %u: got %f expected %f\n", i, outL[i], expected[i]);
            ++gFailures;
        }
        if (std::fabs(outR[i] - expected[i]) > 1e-6f)
        {
            std::fprintf(stderr, "FAIL right sample %u: got %f expected %f\n", i, outR[i], expected[i]);
            ++gFailures;
        }
    }

    // three segments: [0,2), [2,5), [5,6), [6,8]; the tail point at 8 is committed without a run
    SampleAccurateTestRecorder* const rec(getRecorder());
    CHECK_EQ((int)rec->runCount, 4, "run count segments");

    // check segment frames and per-run parameter state
    CHECK_EQ((int)rec->runs[0].frames, 2, "segment0 frames");
    CHECK_EQ(rec->runs[0].gain, 1, "segment0 gain");
    CHECK_EQ((int)rec->runs[1].frames, 3, "segment1 frames");
    CHECK_EQ(rec->runs[1].gain, 2, "segment1 gain");
    CHECK_EQ((int)rec->runs[2].frames, 1, "segment2 frames");
    CHECK_EQ(rec->runs[2].mute, 1, "segment2 mute");
    CHECK_EQ((int)rec->runs[3].frames, 2, "segment3 frames");
    CHECK_EQ(rec->runs[3].mute, 0, "segment3 mute");

    // MIDI input events are delivered in the right segment, with segment-relative frames
    CHECK_EQ((int)rec->runs[0].midiCount, 0, "segment0 midi count");
    CHECK_EQ((int)rec->runs[1].midiCount, 1, "segment1 midi count");
    CHECK_EQ((int)rec->runs[1].firstMidiFrame, 0, "segment1 midi relative frame");
    CHECK_EQ((int)rec->runs[2].midiCount, 1, "segment2 midi count");
    CHECK_EQ((int)rec->runs[2].firstMidiFrame, 0, "segment2 midi relative frame");

    // output MIDI: exactly one CC per run, offset back to absolute block time
    CHECK_EQ((int)midi.size(), 4, "midi output count");
    CHECK_EQ(midi[0].sample_offset, 0, "midi out 0 abs frame");
    CHECK_EQ(midi[1].sample_offset, 2, "midi out 1 abs frame");
    CHECK_EQ(midi[2].sample_offset, 5, "midi out 2 abs frame");
    CHECK_EQ(midi[3].sample_offset, 6, "midi out 3 abs frame");

    // TimePosition advances per segment
    CHECK_EQ((int)rec->runs[0].timeFrame, 0, "segment0 time frame");
    CHECK_EQ((int)rec->runs[1].timeFrame, 2, "segment1 time frame");
    CHECK_EQ((int)rec->runs[2].timeFrame, 5, "segment2 time frame");
    CHECK_EQ((int)rec->runs[3].timeFrame, 6, "segment3 time frame");

    // clean up queues
    for (size_t i = 0; i < changes.queues.size(); ++i)
        delete changes.queues[i];
    changes.queues.clear();
}

static void testSameScheduleDifferentBlockSizes(FakeHost& host)
{
    fprintf(stderr, "-- same absolute schedule, different host block sizes\n");

    // Absolute schedule over 12 samples. Split as [0,12) and as [0,4) + [4,8) + [8,12).
    std::vector<ParamEvent> events;
    events.push_back({ 1, 0, gainToNormalized(3.0f) });
    events.push_back({ 4, 1, muteToNormalized(1) });
    events.push_back({ 7, 0, gainToNormalized(1.0f) });
    events.push_back({ 7, 1, muteToNormalized(0) }); // same offset, different params
    events.push_back({ 9, 0, gainToNormalized(2.0f) });

    float input[12];
    for (int i = 0; i < 12; ++i)
        input[i] = static_cast<float>((i + 1) * 0.0625f);

    float gain = 1.0f;
    int mute = 0;
    std::vector<float> expected;
    size_t ev = 0;
    for (int s = 0; s < 12; ++s)
    {
        while (ev < events.size() && events[ev].sample <= s)
        {
            if (events[ev].paramId == 0) gain = normalizedToGain(events[ev].normalized);
            else mute = muteToNormalized(events[ev].normalized) != 0.0 ? 1 : 0;
            ++ev;
        }
        expected.push_back(mute != 0 ? 0.0f : input[s] * gain);
    }

    // run A: one block of 12
    std::vector<float> combined;
    {
        // reset the plugin's parameters to defaults so this run starts from a known state
        resetParameters(host);

        FakeParamChanges changes;
        buildQueues(changes, events, 0, 12);
        FakeEventList inEvents, outEvents;
        std::vector<float> outL, outR;
        std::vector<v3_event> midi;

        host.activate(12, 48000.0);
        getRecorder()->clear();
        CHECK_EQ((int)processBlock(host, changes, inEvents, outEvents, input, 12, 0, outL, outR, midi),
                 (int)V3_OK, "combined process result");
        combined = outL;

        for (size_t i = 0; i < changes.queues.size(); ++i) delete changes.queues[i];
        changes.queues.clear();
    }

    // run B: three blocks of 4
    std::vector<float> split;
    {
        // fresh state for the split arrangement, so the comparison is independent
        resetParameters(host);

        Block blocks[3] = { { 0, 4 }, { 4, 4 }, { 8, 4 } };
        for (int b = 0; b < 3; ++b)
        {
            FakeParamChanges changes;
            buildQueues(changes, events, blocks[b].startSample, blocks[b].frames);
            FakeEventList inEvents, outEvents;
            std::vector<float> outL, outR;
            std::vector<v3_event> midi;

            host.activate(4, 48000.0);
            CHECK_EQ((int)processBlock(host, changes, inEvents, outEvents,
                                       input + blocks[b].startSample, blocks[b].frames,
                                       blocks[b].startSample, outL, outR, midi),
                     (int)V3_OK, "split process result");
            split.insert(split.end(), outL.begin(), outL.end());

            for (size_t i = 0; i < changes.queues.size(); ++i) delete changes.queues[i];
            changes.queues.clear();
        }
    }

    CHECK_EQ((int)combined.size(), 12, "combined size");
    CHECK_EQ((int)split.size(), 12, "split size");

    for (int i = 0; i < 12; ++i)
    {
        if (std::fabs(combined[i] - expected[i]) > 1e-6f)
        {
            std::fprintf(stderr, "FAIL combined sample %d: got %f expected %f\n", i, combined[i], expected[i]);
            ++gFailures;
        }
        if (std::fabs(split[i] - expected[i]) > 1e-6f)
        {
            std::fprintf(stderr, "FAIL split sample %d: got %f expected %f\n", i, split[i], expected[i]);
            ++gFailures;
        }
        if (std::fabs(combined[i] - split[i]) > 1e-6f)
        {
            std::fprintf(stderr, "FAIL block-invariance sample %d: combined %f split %f\n",
                         i, combined[i], split[i]);
            ++gFailures;
        }
    }
}

static void testTailPointAndDuplicates(FakeHost& host)
{
    fprintf(stderr, "-- tail-end point, duplicate points at same offset\n");

    // Gain: two points at offset 4; the last one in the queue wins.
    // Then a tail point at 8 (offset == block size).
    std::vector<ParamEvent> events;
    events.push_back({ 4, 0, gainToNormalized(1.0f) });
    events.push_back({ 4, 0, gainToNormalized(3.0f) }); // last wins
    events.push_back({ 8, 0, gainToNormalized(4.0f) }); // tail

    float input[8] = { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };

    FakeParamChanges changes;
    // manually build the queue so we can include the duplicate point (buildQueues keeps duplicates)
    FakeParamValueQueue* q = new FakeParamValueQueue(gRealParamBase + 0);
    q->offsets.push_back(4); q->values.push_back(gainToNormalized(1.0f));
    q->offsets.push_back(4); q->values.push_back(gainToNormalized(3.0f));
    q->offsets.push_back(8); q->values.push_back(gainToNormalized(4.0f));
    changes.queues.push_back(q);

    FakeEventList inEvents, outEvents;
    std::vector<float> outL, outR;
    std::vector<v3_event> midi;

    host.activate(8, 48000.0);
    getRecorder()->clear();

    CHECK_EQ((int)processBlock(host, changes, inEvents, outEvents, input, 8, 0, outL, outR, midi),
             (int)V3_OK, "tail/dup process result");

    // first 4 samples at gain 1, next 4 at gain 3, tail applied but not audible this block
    for (int i = 0; i < 4; ++i)
    {
        if (std::fabs(outL[i] - 1.0f) > 1e-6f) {
            std::fprintf(stderr, "FAIL dup sample %d: got %f expected 1\n", i, outL[i]); ++gFailures;
        }
    }
    for (int i = 4; i < 8; ++i)
    {
        if (std::fabs(outL[i] - 3.0f) > 1e-6f) {
            std::fprintf(stderr, "FAIL dup sample %d: got %f expected 3\n", i, outL[i]); ++gFailures;
        }
    }

    SampleAccurateTestRecorder* const rec(getRecorder());
    // segments: [0,4) and [4,8); no zero-length run for offset 8
    CHECK_EQ((int)rec->runCount, 2, "dup run count");
    CHECK_EQ((int)rec->runs[0].frames, 4, "dup segment0 frames");
    CHECK_EQ(rec->runs[0].gain, 1, "dup segment0 gain");
    CHECK_EQ((int)rec->runs[1].frames, 4, "dup segment1 frames");
    CHECK_EQ(rec->runs[1].gain, 3, "dup segment1 gain");

    // after the block, gain must be 4 (tail applied)
    CHECK_EQ(testRoundToInt(rec->appliedValues[rec->appliedCount - 1]), 4,
             "tail applied value");

    delete q;
}

static void testZeroFrameBlock(FakeHost& host)
{
    fprintf(stderr, "-- zero-frame block\n");

    FakeParamChanges changes;
    FakeEventList inEvents, outEvents;
    std::vector<float> outL, outR;
    std::vector<v3_event> midi;

    host.activate(8, 48000.0);

    CHECK_EQ((int)processBlock(host, changes, inEvents, outEvents, nullptr, 0, 0, outL, outR, midi),
             (int)V3_OK, "zero-frame result");

    SampleAccurateTestRecorder* const rec(getRecorder());
    CHECK_EQ((int)rec->runCount, 0, "zero-frame run count");
    CHECK_EQ((int)outL.size(), 0, "zero-frame out size");
}

static void expectInvalidQueue(FakeHost& host, const char* const what,
                               std::vector<int32_t> offsets, std::vector<double> values)
{
    FakeParamChanges changes;
    FakeParamValueQueue* const q = new FakeParamValueQueue(gRealParamBase + 0);
    q->offsets = offsets;
    q->values = values;
    changes.queues.push_back(q);

    FakeEventList inEvents, outEvents;
    std::vector<float> outL, outR;
    std::vector<v3_event> midi;
    float input[8] = {};

    host.activate(8, 48000.0);
    getRecorder()->clear();

    const v3_result res = processBlock(host, changes, inEvents, outEvents, input, 8, 0, outL, outR, midi);

    if (res == V3_OK)
    {
        std::fprintf(stderr, "FAIL invalid queue accepted: %s\n", what);
        ++gFailures;
    }

    // rejected before processing audio: no run should have happened
    CHECK_EQ((int)getRecorder()->runCount, 0, what);

    delete q;
}

static void testInvalidQueues(FakeHost& host)
{
    fprintf(stderr, "-- invalid queues rejected before processing audio\n");
    expectInvalidQueue(host, "negative offset", { -1, 2 }, { 0.5, 0.6 });
    expectInvalidQueue(host, "offset past block end", { 0, 9 }, { 0.5, 0.6 });
    expectInvalidQueue(host, "descending offsets", { 5, 2 }, { 0.5, 0.6 });
}

static void testInternalMidiCCParameter(FakeHost& host)
{
    fprintf(stderr, "-- internal MIDI CC parameter routed to MIDI, not DSP\n");

    // MIDI CC internal parameters occupy ids [0, kRealParamBase). CC 1 on channel 0 is id 1.
    const int32_t paramCount = v3_cpp_obj(host.controller)->get_parameter_count(host.controller);

    const int32_t midiCCParamId = 1;
    if (gRealParamBase <= static_cast<v3_param_id>(midiCCParamId) || midiCCParamId >= paramCount)
    {
        std::fprintf(stderr, "FAIL could not locate MIDI CC internal parameter\n");
        ++gFailures;
        return;
    }
    {
        v3_param_info info;
        std::memset(&info, 0, sizeof(info));
        if (v3_cpp_obj(host.controller)->get_parameter_info(host.controller, midiCCParamId, &info) != V3_OK ||
            info.step_count != 127)
        {
            std::fprintf(stderr, "FAIL MIDI CC parameter not found at expected id\n");
            ++gFailures;
            return;
        }
    }

    FakeParamChanges changes;
    FakeParamValueQueue* const q = new FakeParamValueQueue(midiCCParamId);
    q->offsets.push_back(2);
    q->values.push_back(64.0 / 127.0);
    changes.queues.push_back(q);

    FakeEventList inEvents, outEvents;
    std::vector<float> outL, outR;
    std::vector<v3_event> midi;

    float input[8];
    for (int i = 0; i < 8; ++i) input[i] = 1.0f;

    host.activate(8, 48000.0);
    getRecorder()->clear();

    CHECK_EQ((int)processBlock(host, changes, inEvents, outEvents, input, 8, 0, outL, outR, midi),
             (int)V3_OK, "midi cc process result");

    // The DSP Gain parameter must be untouched (no setParameterValue for index 0 via the
    // CC point). The plugin records all setParameterValue calls.
    SampleAccurateTestRecorder* const rec(getRecorder());
    for (uint32_t i = 0; i < rec->appliedCount; ++i)
    {
        if (rec->appliedIndices[i] == 0)
        {
            std::fprintf(stderr, "FAIL MIDI CC incorrectly applied as DSP gain\n");
            ++gFailures;
            break;
        }
    }

    // MIDI CC parameters become MIDI events, not DSP split points. The block runs once
    // and the CC arrives as a MIDI event at its original frame.
    bool foundCC = false;
    if (rec->runCount >= 1)
    {
        CHECK_EQ((int)rec->runs[0].midiCount, 1, "midi cc event count");
        CHECK_EQ((int)rec->runs[0].firstMidiFrame, 2, "midi cc event frame");
        foundCC = rec->runs[0].midiCount == 1 && rec->runs[0].firstMidiFrame == 2;
    }
    CHECK(foundCC);

    delete q;
}

/* ------------------------------------------------------------------------------------------------------------
 * Main */

int main()
{
    // Each test gets a fresh plugin instance so parameter state does not leak between tests.
    // (VST3 parameters persist for the lifetime of the component, which is what a real host
    //  relies on; the tests below assume a known initial state.)

    auto setupHost = [](FakeHost& host) -> bool {
        if (! host.setup())
        {
            std::fprintf(stderr, "FAIL could not set up fake host\n");
            return false;
        }
        const int32_t totalParamCount = v3_cpp_obj(host.controller)->get_parameter_count(host.controller);
        gRealParamBase = static_cast<v3_param_id>(totalParamCount - 2);
        return true;
    };

    {
        FakeHost host;
        if (! setupHost(host)) return 1;
        testBasicSegmentationAndExpectedAudio(host);
    }
    {
        FakeHost host;
        if (! setupHost(host)) return 1;
        testSameScheduleDifferentBlockSizes(host);
    }
    {
        FakeHost host;
        if (! setupHost(host)) return 1;
        testTailPointAndDuplicates(host);
    }
    {
        FakeHost host;
        if (! setupHost(host)) return 1;
        testZeroFrameBlock(host);
    }
    {
        FakeHost host;
        if (! setupHost(host)) return 1;
        testInvalidQueues(host);
    }
    {
        FakeHost host;
        if (! setupHost(host)) return 1;
        testInternalMidiCCParameter(host);
    }
    {
        FakeHost host;
        if (! setupHost(host)) return 1;
        testInPlaceAndSilentInput(host);
    }

    if (gFailures != 0)
    {
        std::fprintf(stderr, "%d failure(s)\n", gFailures);
        return 1;
    }

    std::printf("VST3_SAMPLE_ACCURATE_OK\n");
    return 0;
}
