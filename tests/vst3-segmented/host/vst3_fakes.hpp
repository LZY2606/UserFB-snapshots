/*
 * Minimal, in-process C++ fakes of the VST3 interfaces a host drives, built only on the travesty
 * C headers shipped inside DPF. They exist solely so the fake host can talk to the real exported
 * VST3 processor/component through its binary interface, exactly like a real host would.
 */

#ifndef VST3_SEGMENTED_FAKES_HPP_INCLUDED
#define VST3_SEGMENTED_FAKES_HPP_INCLUDED

#include "travesty/audio_processor.h"
#include "travesty/component.h"
#include "travesty/edit_controller.h"
#include "travesty/factory.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

// --------------------------------------------------------------------------------------------------------------------
// helpers shared by every fake interface

template <class T>
static inline T* fakeSelf(void* const handle)
{
    return *static_cast<T**>(handle);
}

// --------------------------------------------------------------------------------------------------------------------
// IParamValueQueue

struct FakeParamValueQueue {
    // v3_funknown
    v3_result (*query_interface)(void*, const v3_tuid, void**);
    uint32_t (*ref)(void*);
    uint32_t (*unref)(void*);
    // v3_param_value_queue
    v3_param_id (*get_param_id)(void*);
    int32_t (*get_point_count)(void*);
    v3_result (*get_point)(void*, int32_t, int32_t*, double*);
    v3_result (*add_point)(void*, int32_t, double, int32_t*);

    v3_param_id paramId;
    std::vector<std::pair<int32_t, double>> points;
    FakeParamValueQueue* selfPointer;

    explicit FakeParamValueQueue(const v3_param_id id) : paramId(id), selfPointer(this)
    {
        query_interface = qi;
        ref = doRef;
        unref = doUnref;
        get_param_id = doGetParamId;
        get_point_count = doGetPointCount;
        get_point = doGetPoint;
        add_point = doAddPoint;
    }

    v3_param_value_queue** handle()
    {
        return reinterpret_cast<v3_param_value_queue**>(&selfPointer);
    }

    static v3_result V3_API qi(void*, const v3_tuid, void** obj) { *obj = nullptr; return V3_NO_INTERFACE; }
    static uint32_t V3_API doRef(void*) { return 1; }
    static uint32_t V3_API doUnref(void*) { return 1; }
    static v3_param_id V3_API doGetParamId(void* self) { return fakeSelf<FakeParamValueQueue>(self)->paramId; }
    static int32_t V3_API doGetPointCount(void* self)
    {
        return static_cast<int32_t>(fakeSelf<FakeParamValueQueue>(self)->points.size());
    }
    static v3_result V3_API doGetPoint(void* self, int32_t idx, int32_t* offset, double* value)
    {
        FakeParamValueQueue* const q = fakeSelf<FakeParamValueQueue>(self);
        if (idx < 0 || idx >= static_cast<int32_t>(q->points.size()))
            return V3_INVALID_ARG;
        *offset = q->points[idx].first;
        *value = q->points[idx].second;
        return V3_OK;
    }
    static v3_result V3_API doAddPoint(void* self, int32_t offset, double value, int32_t* idx)
    {
        FakeParamValueQueue* const q = fakeSelf<FakeParamValueQueue>(self);
        if (idx != nullptr)
            *idx = static_cast<int32_t>(q->points.size());
        q->points.push_back(std::make_pair(offset, value));
        return V3_OK;
    }
};

// --------------------------------------------------------------------------------------------------------------------
// IParameterChanges (used both as host input and as plugin output sink)

struct FakeParamChanges {
    // v3_funknown
    v3_result (*query_interface)(void*, const v3_tuid, void**);
    uint32_t (*ref)(void*);
    uint32_t (*unref)(void*);
    // v3_param_changes
    int32_t (*get_param_count)(void*);
    v3_param_value_queue** (*get_param_data)(void*, int32_t);
    v3_param_value_queue** (*add_param_data)(void*, const v3_param_id*, int32_t*);

    std::vector<FakeParamValueQueue*> queues;
    FakeParamChanges* selfPointer;

    FakeParamChanges() : selfPointer(this)
    {
        query_interface = qi;
        ref = doRef;
        unref = doUnref;
        get_param_count = doGetParamCount;
        get_param_data = doGetParamData;
        add_param_data = doAddParamData;
    }

    v3_param_changes** handle()
    {
        return reinterpret_cast<v3_param_changes**>(&selfPointer);
    }

    FakeParamValueQueue* findOrCreate(const v3_param_id id)
    {
        for (FakeParamValueQueue* q : queues)
            if (q->paramId == id)
                return q;
        FakeParamValueQueue* const q = new FakeParamValueQueue(id);
        queues.push_back(q);
        return q;
    }

    void clear()
    {
        for (FakeParamValueQueue* q : queues)
            delete q;
        queues.clear();
    }

    ~FakeParamChanges() { clear(); }

    static v3_result V3_API qi(void*, const v3_tuid, void** obj) { *obj = nullptr; return V3_NO_INTERFACE; }
    static uint32_t V3_API doRef(void*) { return 1; }
    static uint32_t V3_API doUnref(void*) { return 1; }
    static int32_t V3_API doGetParamCount(void* self)
    {
        return static_cast<int32_t>(fakeSelf<FakeParamChanges>(self)->queues.size());
    }
    static v3_param_value_queue** V3_API doGetParamData(void* self, int32_t idx)
    {
        FakeParamChanges* const c = fakeSelf<FakeParamChanges>(self);
        if (idx < 0 || idx >= static_cast<int32_t>(c->queues.size()))
            return nullptr;
        return reinterpret_cast<v3_param_value_queue**>(&c->queues[idx]);
    }
    static v3_param_value_queue** V3_API doAddParamData(void* self, const v3_param_id* id, int32_t* idx)
    {
        FakeParamChanges* const c = fakeSelf<FakeParamChanges>(self);
        FakeParamValueQueue* const q = c->findOrCreate(*id);
        const auto it = std::find(c->queues.begin(), c->queues.end(), q);
        if (idx != nullptr)
            *idx = static_cast<int32_t>(it - c->queues.begin());
        return reinterpret_cast<v3_param_value_queue**>(&*it);
    }
};

// --------------------------------------------------------------------------------------------------------------------
// IEventList (host input events and plugin output sink)

struct FakeEventList {
    // v3_funknown
    v3_result (*query_interface)(void*, const v3_tuid, void**);
    uint32_t (*ref)(void*);
    uint32_t (*unref)(void*);
    // v3_event_list
    uint32_t (*get_event_count)(void*);
    v3_result (*get_event)(void*, int32_t, v3_event*);
    v3_result (*add_event)(void*, v3_event*);

    std::vector<v3_event> events;
    FakeEventList* selfPointer;

    FakeEventList() : selfPointer(this)
    {
        query_interface = qi;
        ref = doRef;
        unref = doUnref;
        get_event_count = doGetEventCount;
        get_event = doGetEvent;
        add_event = doAddEvent;
    }

    v3_event_list** handle()
    {
        return reinterpret_cast<v3_event_list**>(&selfPointer);
    }

    static v3_result V3_API qi(void*, const v3_tuid, void** obj) { *obj = nullptr; return V3_NO_INTERFACE; }
    static uint32_t V3_API doRef(void*) { return 1; }
    static uint32_t V3_API doUnref(void*) { return 1; }
    static uint32_t V3_API doGetEventCount(void* self)
    {
        return static_cast<uint32_t>(fakeSelf<FakeEventList>(self)->events.size());
    }
    static v3_result V3_API doGetEvent(void* self, int32_t idx, v3_event* event)
    {
        FakeEventList* const l = fakeSelf<FakeEventList>(self);
        if (idx < 0 || idx >= static_cast<int32_t>(l->events.size()))
            return V3_INVALID_ARG;
        *event = l->events[idx];
        return V3_OK;
    }
    static v3_result V3_API doAddEvent(void* self, v3_event* event)
    {
        fakeSelf<FakeEventList>(self)->events.push_back(*event);
        return V3_OK;
    }
};

// --------------------------------------------------------------------------------------------------------------------
// IBStream (state read/write)

struct FakeBStream {
    // v3_funknown
    v3_result (*query_interface)(void*, const v3_tuid, void**);
    uint32_t (*ref)(void*);
    uint32_t (*unref)(void*);
    // v3_bstream
    v3_result (*read)(void*, void*, int32_t, int32_t*);
    v3_result (*write)(void*, void*, int32_t, int32_t*);
    v3_result (*seek)(void*, int64_t, int32_t, int64_t*);
    v3_result (*tell)(void*, int64_t*);

    std::vector<uint8_t> data;
    int64_t pos;
    FakeBStream* selfPointer;

    FakeBStream() : pos(0), selfPointer(this)
    {
        query_interface = qi;
        ref = doRef;
        unref = doUnref;
        read = doRead;
        write = doWrite;
        seek = doSeek;
        tell = doTell;
    }

    v3_bstream** handle()
    {
        return reinterpret_cast<v3_bstream**>(&selfPointer);
    }

    static v3_result V3_API qi(void*, const v3_tuid, void** obj) { *obj = nullptr; return V3_NO_INTERFACE; }
    static uint32_t V3_API doRef(void*) { return 1; }
    static uint32_t V3_API doUnref(void*) { return 1; }
    static v3_result V3_API doRead(void* self, void* buffer, int32_t numBytes, int32_t* bytesRead)
    {
        FakeBStream* const s = fakeSelf<FakeBStream>(self);
        const int32_t available = static_cast<int32_t>(s->data.size()) - static_cast<int32_t>(s->pos);
        if (available <= 0)
        {
            if (bytesRead != nullptr) *bytesRead = 0;
            return V3_OK;
        }
        const int32_t n = std::min(numBytes, available);
        std::memcpy(buffer, s->data.data() + s->pos, static_cast<size_t>(n));
        s->pos += n;
        if (bytesRead != nullptr) *bytesRead = n;
        return V3_OK;
    }
    static v3_result V3_API doWrite(void* self, void* buffer, int32_t numBytes, int32_t* bytesWritten)
    {
        FakeBStream* const s = fakeSelf<FakeBStream>(self);
        if (s->pos + numBytes > static_cast<int64_t>(s->data.size()))
            s->data.resize(static_cast<size_t>(s->pos + numBytes));
        std::memcpy(s->data.data() + s->pos, buffer, static_cast<size_t>(numBytes));
        s->pos += numBytes;
        if (bytesWritten != nullptr) *bytesWritten = numBytes;
        return V3_OK;
    }
    static v3_result V3_API doSeek(void* self, int64_t position, int32_t seekMode, int64_t* result)
    {
        FakeBStream* const s = fakeSelf<FakeBStream>(self);
        switch (seekMode)
        {
        case V3_SEEK_SET: s->pos = position; break;
        case V3_SEEK_CUR: s->pos += position; break;
        case V3_SEEK_END: s->pos = static_cast<int64_t>(s->data.size()) + position; break;
        default: return V3_INVALID_ARG;
        }
        if (result != nullptr) *result = s->pos;
        return V3_OK;
    }
    static v3_result V3_API doTell(void* self, int64_t* position)
    {
        *position = fakeSelf<FakeBStream>(self)->pos;
        return V3_OK;
    }
};

#endif // VST3_SEGMENTED_FAKES_HPP_INCLUDED
