// SPDX-License-Identifier: Apache-2.0
// Copyright Contributors to the OpenTimelineIO project
//
// Builds the concrete multi-camera example from the task description:
// at 24fps, camera A holds source [100,112) and camera B holds
// source [200,208); the switch table is (0,A),(4,B),(10,A) and the
// whole SwitchStack is trimmed to [3,11).  After a JSON round-trip the
// stack is flattened and the resulting segment ranges are verified:
// A[103,104), B[204,208), a 2 frame gap, A[110,111) -- 8 frames total.

#include <opentimelineio/clip.h>
#include <opentimelineio/gap.h>
#include <opentimelineio/serializableObject.h>
#include <opentimelineio/stackAlgorithm.h>
#include <opentimelineio/switchStack.h>
#include <opentimelineio/track.h>

#include <iostream>

namespace o = opentimelineio::OPENTIMELINEIO_VERSION_NS;

using o::RationalTime;
using o::TimeRange;

#define CHECK(x)                                                               \
    do                                                                         \
    {                                                                          \
        if (!(x))                                                              \
        {                                                                      \
            std::cerr << "SWITCH_EXAMPLE_FAIL line=" << __LINE__ << "\n";      \
            return 1;                                                          \
        }                                                                      \
    } while (0)

static o::Track*
make_camera(char const* name, double start, double dur)
{
    o::ErrorStatus e;
    o::Track*      track = new o::Track(name);
    track->append_child(
        new o::Clip(
            name,
            nullptr,
            TimeRange(RationalTime(start, 24), RationalTime(dur, 24))),
        &e);
    return track;
}

int
main()
{
    o::ErrorStatus e;

    o::SerializableObject::Retainer<o::SwitchStack> scene(
        new o::SwitchStack("cameras"));
    o::Track* a = make_camera("A", 100, 12);
    o::Track* b = make_camera("B", 200, 8);
    scene->append_child(a, &e);
    scene->append_child(b, &e);
    CHECK(!o::is_error(e));

    CHECK(scene->set_switches(
        { { RationalTime(0, 24), 0 },
          { RationalTime(4, 24), 1 },
          { RationalTime(10, 24), 0 } },
        &e));
    CHECK(!o::is_error(e));

    // trim the whole object to [3,11)
    scene->set_source_range(
        TimeRange(RationalTime(3, 24), RationalTime(8, 24)));

    // JSON round-trip; the dynamic type, table and tracks must survive.
    std::string json = scene->to_json_string(&e);
    CHECK(!o::is_error(e));
    o::SerializableObject::Retainer<o::SerializableObject> back(
        o::SerializableObject::from_json_string(json, &e));
    CHECK(back && !o::is_error(e));
    auto* round_tripped = dynamic_cast<o::SwitchStack*>(back.value);
    CHECK(round_tripped);
    CHECK(round_tripped->switches().size() == 3);

    o::SerializableObject::Retainer<o::Track> flat(
        o::flatten_stack(round_tripped, &e));
    CHECK(flat && !o::is_error(e));
    CHECK(flat->duration(&e) == RationalTime(8, 24));
    CHECK(flat->children().size() == 4);

    auto seg0 = dynamic_cast<o::Clip*>(flat->children()[0].value);
    auto seg1 = dynamic_cast<o::Clip*>(flat->children()[1].value);
    auto seg2 = dynamic_cast<o::Gap*>(flat->children()[2].value);
    auto seg3 = dynamic_cast<o::Clip*>(flat->children()[3].value);
    CHECK(seg0 && seg1 && seg2 && seg3);

    CHECK(seg0->name() == "A");
    CHECK(seg0->source_range()->start_time() == RationalTime(103, 24));
    CHECK(seg0->source_range()->duration() == RationalTime(1, 24));

    CHECK(seg1->name() == "B");
    CHECK(seg1->source_range()->start_time() == RationalTime(204, 24));
    CHECK(seg1->source_range()->duration() == RationalTime(4, 24));

    CHECK(seg2->duration(&e) == RationalTime(2, 24));

    CHECK(seg3->name() == "A");
    CHECK(seg3->source_range()->start_time() == RationalTime(110, 24));
    CHECK(seg3->source_range()->duration() == RationalTime(1, 24));

    std::cout << "SWITCH_EXAMPLE_OK\n";
    return 0;
}
