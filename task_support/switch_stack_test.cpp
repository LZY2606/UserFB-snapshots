// Regression tests for the SwitchStack production type.  Built and run
// via task_support/run.sh target; the driver in driver.c executes every
// case registered in task_cases and requires each to perform at least
// one TASK_CHECK.

#include "task_support/check.h"

#include <opentimelineio/clip.h>
#include <opentimelineio/effect.h>
#include <opentimelineio/externalReference.h>
#include <opentimelineio/gap.h>
#include <opentimelineio/linearTimeWarp.h>
#include <opentimelineio/serializableObject.h>
#include <opentimelineio/stack.h>
#include <opentimelineio/stackAlgorithm.h>
#include <opentimelineio/switchStack.h>
#include <opentimelineio/track.h>
#include <opentimelineio/trackAlgorithm.h>
#include <opentimelineio/transition.h>

#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace o = opentimelineio::OPENTIMELINEIO_VERSION_NS;

using o::RationalTime;
using o::TimeRange;

namespace {

o::Track*
cam(char const* name, double start, double dur, double rate = 24)
{
    o::ErrorStatus e;
    o::Track*      track = new o::Track(name);
    track->append_child(
        new o::Clip(
            name,
            nullptr,
            TimeRange(RationalTime(start, rate), RationalTime(dur, rate))),
        &e);
    return track;
}

// The canonical example: A holds [100,112), B holds [200,208),
// switches (0,A),(4,B),(10,A).
o::SwitchStack*
make_example(o::Track** out_a = nullptr, o::Track** out_b = nullptr)
{
    o::ErrorStatus e;
    o::SwitchStack* ss = new o::SwitchStack("cameras");
    o::Track*       a  = cam("A", 100, 12);
    o::Track*       b  = cam("B", 200, 8);
    ss->append_child(a, &e);
    ss->append_child(b, &e);
    ss->set_switches(
        { { RationalTime(0, 24), 0 },
          { RationalTime(4, 24), 1 },
          { RationalTime(10, 24), 0 } },
        &e);
    if (out_a) *out_a = a;
    if (out_b) *out_b = b;
    return ss;
}

// Verify the flattened example trimmed to [3,11): A[103,104),
// B[204,208), 2 frame gap, A[110,111).
bool
check_flattened_example(o::Track* flat)
{
    o::ErrorStatus e;
    if (!flat || flat->children().size() != 4
        || flat->duration(&e) != RationalTime(8, 24))
    {
        return false;
    }
    auto s0 = dynamic_cast<o::Clip*>(flat->children()[0].value);
    auto s1 = dynamic_cast<o::Clip*>(flat->children()[1].value);
    auto s2 = dynamic_cast<o::Gap*>(flat->children()[2].value);
    auto s3 = dynamic_cast<o::Clip*>(flat->children()[3].value);
    if (!s0 || !s1 || !s2 || !s3)
    {
        return false;
    }
    return s0->name() == "A"
           && s0->source_range()->start_time() == RationalTime(103, 24)
           && s0->source_range()->duration() == RationalTime(1, 24)
           && s1->name() == "B"
           && s1->source_range()->start_time() == RationalTime(204, 24)
           && s1->source_range()->duration() == RationalTime(4, 24)
           && s2->duration(&e) == RationalTime(2, 24)
           && s3->name() == "A"
           && s3->source_range()->start_time() == RationalTime(110, 24)
           && s3->source_range()->duration() == RationalTime(1, 24);
}

// A rejected set_switches call must keep the previously set table
// {(0,0),(4,1)} and report an error.
bool
reject_keeps_table(
    o::SwitchStack*                            ss,
    std::vector<o::SwitchStack::Switch> const& bad)
{
    o::ErrorStatus e;
    if (ss->set_switches(bad, &e) || !o::is_error(e))
    {
        return false;
    }
    auto const& cur = ss->switches();
    return cur.size() == 2 && cur[0].child == 0 && cur[1].child == 1
           && cur[0].time == RationalTime(0, 24)
           && cur[1].time == RationalTime(4, 24);
}

int
selection_example(void)
{
    o::ErrorStatus                              e;
    o::Track *                                  a, *b;
    o::SerializableObject::Retainer<o::SwitchStack> ss(make_example(&a, &b));

    // half-open segments on the untrimmed source clock: the new camera
    // takes effect exactly at its switch time.
    TASK_CHECK(ss->active_child_at_time(RationalTime(0, 24), &e) == a);
    TASK_CHECK(ss->active_child_at_time(RationalTime(3, 24), &e) == a);
    TASK_CHECK(ss->active_child_at_time(RationalTime(4, 24), &e) == b);
    TASK_CHECK(ss->active_child_at_time(RationalTime(9, 24), &e) == b);
    TASK_CHECK(ss->active_child_at_time(RationalTime(10, 24), &e) == a);
    TASK_CHECK(ss->active_child_at_time(RationalTime(11, 24), &e) == a);
    // outside the legal range: nullptr without an error
    TASK_CHECK(ss->active_child_at_time(RationalTime(12, 24), &e) == nullptr);
    TASK_CHECK(!o::is_error(e));
    TASK_CHECK(ss->active_child_at_time(RationalTime(-1, 24), &e) == nullptr);
    TASK_CHECK(!o::is_error(e));
    TASK_CHECK(ss->active_child_at_time(RationalTime(100, 24), &e) == nullptr);
    TASK_CHECK(!o::is_error(e));

    // trim the whole object to [3,11) and flatten
    ss->set_source_range(TimeRange(RationalTime(3, 24), RationalTime(8, 24)));
    o::SerializableObject::Retainer<o::Track> flat(o::flatten_stack(ss, &e));
    TASK_CHECK(flat && !o::is_error(e));
    TASK_CHECK(check_flattened_example(flat));

    // the input is untouched by flattening
    TASK_CHECK(ss->children().size() == 2);
    TASK_CHECK(a->children().size() == 1 && b->children().size() == 1);
    auto* clip_a = static_cast<o::Clip*>(a->children()[0].value);
    TASK_CHECK(clip_a->source_range()->start_time() == RationalTime(100, 24));
    return 0;
}

int
selection_mixed_timebases(void)
{
    o::ErrorStatus e;
    o::SerializableObject::Retainer<o::SwitchStack> ss(new o::SwitchStack);
    o::Track* a = cam("A", 0, 48);    // [0,48) @24 = 2s
    o::Track* b = cam("B", 100, 48);  // [100,148) @24
    ss->append_child(a, &e);
    ss->append_child(b, &e);

    // switches expressed at 24, 25 and 48000: 0s, 0.08s and 1.5s
    TASK_CHECK(ss->set_switches(
        { { RationalTime(0, 24), 0 },
          { RationalTime(2, 25), 1 },
          { RationalTime(72000, 48000), 0 } },
        &e));
    TASK_CHECK(!o::is_error(e));

    TASK_CHECK(ss->active_child_at_time(RationalTime(1, 25), &e) == a);
    TASK_CHECK(ss->active_child_at_time(RationalTime(2, 25), &e) == b);
    TASK_CHECK(ss->active_child_at_time(RationalTime(3, 25), &e) == b);
    TASK_CHECK(ss->active_child_at_time(RationalTime(71999, 48000), &e) == b);
    TASK_CHECK(ss->active_child_at_time(RationalTime(72000, 48000), &e) == a);
    TASK_CHECK(!o::is_error(e));

    // fractional times are preserved, never pre-rounded to frames
    o::SerializableObject::Retainer<o::Track> flat(o::flatten_stack(ss, &e));
    TASK_CHECK(flat && !o::is_error(e));
    TASK_CHECK(flat->children().size() == 3);
    TASK_CHECK(flat->duration(&e) == RationalTime(48, 24));

    auto c0 = dynamic_cast<o::Clip*>(flat->children()[0].value);
    auto c1 = dynamic_cast<o::Clip*>(flat->children()[1].value);
    auto c2 = dynamic_cast<o::Clip*>(flat->children()[2].value);
    TASK_CHECK(c0 && c1 && c2);
    // [0s, 0.08s) of A: exactly 2/25 s, not a whole 24fps frame
    TASK_CHECK(c0->source_range()->duration() == RationalTime(2, 25));
    TASK_CHECK(c0->source_range()->start_time() == RationalTime(0, 24));
    // [0.08s, 1.5s) of B
    TASK_CHECK(c1->source_range()->duration() == RationalTime(68160, 48000));
    TASK_CHECK(
        c1->source_range()->start_time()
        == RationalTime(100, 24) + RationalTime(2, 25));
    // [1.5s, 2s) of A
    TASK_CHECK(c2->source_range()->duration() == RationalTime(24000, 48000));
    TASK_CHECK(c2->source_range()->start_time() == RationalTime(72000, 48000));

    // the table itself keeps the original rates
    TASK_CHECK(ss->switches()[2].time == RationalTime(72000, 48000));
    TASK_CHECK(ss->switches()[2].time.rate() == 48000);
    return 0;
}

int
selection_base_class_queries(void)
{
    o::ErrorStatus e;
    o::Track *                                  a, *b;
    o::SerializableObject::Retainer<o::SwitchStack> ss(make_example(&a, &b));

    o::Composition* as_composition = ss.value;
    o::Item*        as_item        = ss.value;

    // duration is still the longest camera track
    TASK_CHECK(as_item->duration(&e) == RationalTime(12, 24));
    TASK_CHECK(!o::is_error(e));

    auto range = [](double s, double d) {
        return TimeRange(RationalTime(s, 24), RationalTime(d, 24));
    };

    // deduplicated in first-appearance order
    auto all = as_composition->children_in_range(range(0, 12), &e);
    TASK_CHECK(!o::is_error(e));
    TASK_CHECK(all.size() == 2);
    TASK_CHECK(all[0].value == a && all[1].value == b);

    auto mid = as_composition->children_in_range(range(5, 2), &e);
    TASK_CHECK(mid.size() == 1 && mid[0].value == b);

    // [8,10) selects B even though B's content ends at 8 (blank tail)
    auto tail = as_composition->children_in_range(range(8, 2), &e);
    TASK_CHECK(tail.size() == 1 && tail[0].value == b);

    // with a trim of [3,11), only segments covered by both the query
    // and the trim count
    ss->set_source_range(TimeRange(RationalTime(3, 24), RationalTime(8, 24)));
    auto t1 = as_composition->children_in_range(range(0, 12), &e);
    TASK_CHECK(t1.size() == 2 && t1[0].value == a && t1[1].value == b);
    auto t2 = as_composition->children_in_range(range(0, 3), &e);
    TASK_CHECK(t2.empty());
    TASK_CHECK(!o::is_error(e));
    auto t3 = as_composition->children_in_range(range(10, 1), &e);
    TASK_CHECK(t3.size() == 1 && t3[0].value == a);
    auto t4 = as_composition->children_in_range(range(11, 1), &e);
    TASK_CHECK(t4.empty());
    return 0;
}

int
selection_short_track_and_gap(void)
{
    o::ErrorStatus e;

    // a short selected track stays transparent blank past its end:
    // no fallback to other cameras, no shortening of the program
    o::SerializableObject::Retainer<o::SwitchStack> ss(new o::SwitchStack);
    ss->append_child(cam("A", 100, 12), &e);
    ss->append_child(cam("B", 200, 8), &e);
    TASK_CHECK(ss->set_switches({ { RationalTime(0, 24), 1 } }, &e));
    o::SerializableObject::Retainer<o::Track> flat(o::flatten_stack(ss, &e));
    TASK_CHECK(flat && !o::is_error(e));
    TASK_CHECK(flat->duration(&e) == RationalTime(12, 24));
    TASK_CHECK(flat->children().size() == 2);
    auto lead = dynamic_cast<o::Clip*>(flat->children()[0].value);
    auto pad  = dynamic_cast<o::Gap*>(flat->children()[1].value);
    TASK_CHECK(lead && pad);
    TASK_CHECK(lead->name() == "B");
    TASK_CHECK(lead->source_range()->start_time() == RationalTime(200, 24));
    TASK_CHECK(lead->source_range()->duration() == RationalTime(8, 24));
    TASK_CHECK(pad->duration(&e) == RationalTime(4, 24));

    // a camera track containing an explicit Gap keeps that gap
    o::SerializableObject::Retainer<o::SwitchStack> ss2(new o::SwitchStack);
    o::Track* c = new o::Track("C");
    c->append_child(
        new o::Clip(
            "C1",
            nullptr,
            TimeRange(RationalTime(300, 24), RationalTime(4, 24))),
        &e);
    o::Gap* inner_gap = new o::Gap(RationalTime(4, 24));
    c->append_child(inner_gap, &e);
    c->append_child(
        new o::Clip(
            "C2",
            nullptr,
            TimeRange(RationalTime(400, 24), RationalTime(4, 24))),
        &e);
    ss2->append_child(cam("A", 100, 12), &e);
    ss2->append_child(c, &e);
    TASK_CHECK(ss2->set_switches({ { RationalTime(0, 24), 1 } }, &e));
    o::SerializableObject::Retainer<o::Track> flat2(o::flatten_stack(ss2, &e));
    TASK_CHECK(flat2 && !o::is_error(e));
    TASK_CHECK(flat2->children().size() == 3);
    auto g1 = dynamic_cast<o::Clip*>(flat2->children()[0].value);
    auto g2 = dynamic_cast<o::Gap*>(flat2->children()[1].value);
    auto g3 = dynamic_cast<o::Clip*>(flat2->children()[2].value);
    TASK_CHECK(g1 && g2 && g3);
    TASK_CHECK(g1->source_range()->start_time() == RationalTime(300, 24));
    TASK_CHECK(g2->duration(&e) == RationalTime(4, 24));
    TASK_CHECK(g3->source_range()->start_time() == RationalTime(400, 24));
    // output items are independent copies
    TASK_CHECK(g2 != inner_gap);
    TASK_CHECK(g1 != c->children()[0].value);
    return 0;
}

int
selection_empty_container(void)
{
    o::ErrorStatus e;
    o::SerializableObject::Retainer<o::SwitchStack> ss(new o::SwitchStack);

    // an empty container only accepts an empty table
    TASK_CHECK(ss->set_switches({}, &e));
    TASK_CHECK(!o::is_error(e));
    TASK_CHECK(!ss->set_switches({ { RationalTime(0, 24), 0 } }, &e));
    TASK_CHECK(o::is_error(e));
    e = o::ErrorStatus();
    TASK_CHECK(ss->switches().empty());

    // empty table defaults to track 0; with no tracks that is nullptr
    TASK_CHECK(ss->active_child_at_time(RationalTime(0, 24), &e) == nullptr);
    TASK_CHECK(!o::is_error(e));

    o::SerializableObject::Retainer<o::Track> flat(o::flatten_stack(ss, &e));
    TASK_CHECK(flat && !o::is_error(e));
    TASK_CHECK(flat->children().empty());

    auto in_range = ss->children_in_range(
        TimeRange(RationalTime(0, 24), RationalTime(1, 24)), &e);
    TASK_CHECK(in_range.empty());
    TASK_CHECK(!o::is_error(e));

    TASK_CHECK(std::string(ss->schema_name()) == "SwitchStack");
    TASK_CHECK(ss->schema_version() == 1);
    return 0;
}

int
editing_insert_remove_reorder(void)
{
    o::ErrorStatus e;
    o::Track *                                  a, *b;
    o::SerializableObject::Retainer<o::SwitchStack> ss(make_example(&a, &b));
    o::Composition* base = ss.value;

    // insert a new track through the base Composition interface: the
    // table is renumbered but keeps pointing at the same cameras
    o::Track*                               c = cam("C", 500, 12);
    o::SerializableObject::Retainer<o::Track> keep_c(c);
    TASK_CHECK(base->insert_child(0, c, &e));
    TASK_CHECK(!o::is_error(e));
    TASK_CHECK(ss->switches().size() == 3);
    TASK_CHECK(ss->switches()[0].child == 1);
    TASK_CHECK(ss->switches()[1].child == 2);
    TASK_CHECK(ss->switches()[2].child == 1);
    TASK_CHECK(ss->active_child_at_time(RationalTime(0, 24), &e) == a);
    TASK_CHECK(ss->active_child_at_time(RationalTime(5, 24), &e) == b);

    // remove an unreferenced track through the base interface
    TASK_CHECK(base->remove_child(0, &e));
    TASK_CHECK(c->parent() == nullptr);
    TASK_CHECK(ss->switches()[0].child == 0);
    TASK_CHECK(ss->switches()[1].child == 1);
    TASK_CHECK(ss->switches()[2].child == 0);
    TASK_CHECK(ss->active_child_at_time(RationalTime(0, 24), &e) == a);

    // reorder existing tracks and mix in a new unparented one
    o::Track* d = cam("D", 600, 12);
    TASK_CHECK(base->set_children({ b, a, d }, &e));
    TASK_CHECK(!o::is_error(e));
    TASK_CHECK(ss->switches()[0].child == 1);
    TASK_CHECK(ss->switches()[1].child == 0);
    TASK_CHECK(ss->switches()[2].child == 1);
    TASK_CHECK(ss->active_child_at_time(RationalTime(0, 24), &e) == a);
    TASK_CHECK(ss->active_child_at_time(RationalTime(5, 24), &e) == b);
    TASK_CHECK(d->parent() == ss.value);
    TASK_CHECK(a->parent() == ss.value && b->parent() == ss.value);

    // switches() reflects the new indices immediately
    TASK_CHECK(ss->switches().size() == 3);

    // delete the unreferenced new track
    TASK_CHECK(base->remove_child(2, &e));
    TASK_CHECK(ss->children().size() == 2);
    TASK_CHECK(ss->switches()[0].child == 1);
    TASK_CHECK(ss->switches()[1].child == 0);
    TASK_CHECK(ss->active_child_at_time(RationalTime(10, 24), &e) == a);
    return 0;
}

int
editing_remove_referenced_atomic(void)
{
    o::ErrorStatus e;
    o::Track *                                  a, *b;
    o::SerializableObject::Retainer<o::SwitchStack> ss(make_example(&a, &b));
    o::Composition* base = ss.value;

    // removing a referenced track is rejected atomically
    TASK_CHECK(!base->remove_child(1, &e));
    TASK_CHECK(o::is_error(e));
    e = o::ErrorStatus();
    TASK_CHECK(ss->children().size() == 2);
    TASK_CHECK(ss->children()[0].value == a && ss->children()[1].value == b);
    TASK_CHECK(a->parent() == ss.value && b->parent() == ss.value);
    TASK_CHECK(ss->switches().size() == 3 && ss->switches()[1].child == 1);

    // replacing a referenced track is rejected atomically
    o::Track* c = cam("C", 500, 12);
    TASK_CHECK(!base->set_child(1, c, &e));
    TASK_CHECK(o::is_error(e));
    e = o::ErrorStatus();
    TASK_CHECK(ss->children()[1].value == b);
    TASK_CHECK(c->parent() == nullptr);
    c->possibly_delete();

    // set_children dropping a referenced track is rejected
    TASK_CHECK(!base->set_children({ a }, &e));
    TASK_CHECK(o::is_error(e));
    e = o::ErrorStatus();
    TASK_CHECK(ss->children().size() == 2 && b->parent() == ss.value);

    // set_children with an externally parented track is rejected
    o::SerializableObject::Retainer<o::Stack> other(new o::Stack);
    o::Track* ext = cam("X", 0, 4);
    other->append_child(ext, &e);
    TASK_CHECK(!base->set_children({ a, b, ext }, &e));
    TASK_CHECK(o::is_error(e));
    e = o::ErrorStatus();
    TASK_CHECK(ext->parent() == other.value);
    TASK_CHECK(ss->children().size() == 2);

    // set_children with a duplicate track is rejected
    TASK_CHECK(!base->set_children({ a, b, a }, &e));
    TASK_CHECK(o::is_error(e));
    e = o::ErrorStatus();
    TASK_CHECK(ss->children().size() == 2);

    // unsupported structures are rejected
    o::SerializableObject::Retainer<o::Stack> nested(new o::Stack);
    TASK_CHECK(!base->set_children({ a, b, nested.value }, &e));
    TASK_CHECK(o::is_error(e));
    e = o::ErrorStatus();
    TASK_CHECK(!base->insert_child(0, nested.value, &e));
    TASK_CHECK(o::is_error(e));
    e = o::ErrorStatus();

    o::Track* with_transition = cam("T", 0, 8);
    with_transition->append_child(new o::Transition(), &e);
    TASK_CHECK(!base->insert_child(2, with_transition, &e));
    TASK_CHECK(o::is_error(e));
    e = o::ErrorStatus();
    with_transition->possibly_delete();

    // everything is exactly as before
    TASK_CHECK(ss->children().size() == 2);
    TASK_CHECK(ss->children()[0].value == a && ss->children()[1].value == b);
    TASK_CHECK(ss->switches().size() == 3);
    TASK_CHECK(ss->switches()[0].child == 0);
    TASK_CHECK(ss->switches()[1].child == 1);
    TASK_CHECK(ss->switches()[2].child == 0);
    TASK_CHECK(ss->active_child_at_time(RationalTime(5, 24), &e) == b);
    return 0;
}

int
editing_replace_unreferenced(void)
{
    o::ErrorStatus e;
    o::SerializableObject::Retainer<o::SwitchStack> ss(new o::SwitchStack);
    o::Track* a = cam("A", 100, 12);
    o::Track* b = cam("B", 200, 12);
    ss->append_child(a, &e);
    ss->append_child(b, &e);
    TASK_CHECK(ss->set_switches({ { RationalTime(0, 24), 0 } }, &e));
    o::Composition* base = ss.value;

    // replacing a track the table does not reference is fine
    o::Track*                                 c = cam("C", 500, 12);
    o::SerializableObject::Retainer<o::Track> keep_b(b);
    o::SerializableObject::Retainer<o::Track> keep_c(c);
    TASK_CHECK(base->set_child(1, c, &e));
    TASK_CHECK(!o::is_error(e));
    TASK_CHECK(b->parent() == nullptr);
    TASK_CHECK(c->parent() == ss.value);
    TASK_CHECK(ss->switches().size() == 1 && ss->switches()[0].child == 0);
    TASK_CHECK(ss->active_child_at_time(RationalTime(2, 24), &e) == a);

    // removing an unreferenced track is fine
    TASK_CHECK(base->remove_child(1, &e));
    TASK_CHECK(ss->children().size() == 1);
    TASK_CHECK(c->parent() == nullptr);
    TASK_CHECK(ss->switches()[0].child == 0);
    TASK_CHECK(ss->active_child_at_time(RationalTime(2, 24), &e) == a);
    return 0;
}

int
editing_clear_and_reuse(void)
{
    o::ErrorStatus e;
    o::Track *                                  a, *b;
    o::SerializableObject::Retainer<o::SwitchStack> ss(make_example(&a, &b));
    o::Composition* base = ss.value;
    // keep the cameras alive past the clear so we can inspect them
    o::SerializableObject::Retainer<o::Track> keep_a(a);
    o::SerializableObject::Retainer<o::Track> keep_b(b);

    // clear_children is an explicit clear: children and table both go
    base->clear_children();
    TASK_CHECK(ss->children().empty());
    TASK_CHECK(ss->switches().empty());
    TASK_CHECK(a->parent() == nullptr && b->parent() == nullptr);

    // the object can be reused afterwards
    o::Track* c = cam("C", 500, 12);
    o::Track* d = cam("D", 700, 12);
    TASK_CHECK(base->append_child(c, &e));
    TASK_CHECK(base->append_child(d, &e));
    TASK_CHECK(ss->set_switches({ { RationalTime(0, 24), 1 } }, &e));
    TASK_CHECK(ss->active_child_at_time(RationalTime(3, 24), &e) == d);

    o::SerializableObject::Retainer<o::Track> flat(o::flatten_stack(ss, &e));
    TASK_CHECK(flat && !o::is_error(e));
    TASK_CHECK(flat->duration(&e) == RationalTime(12, 24));
    auto* lead = dynamic_cast<o::Clip*>(flat->children()[0].value);
    TASK_CHECK(lead && lead->name() == "D");
    TASK_CHECK(lead->source_range()->start_time() == RationalTime(700, 24));
    return 0;
}

int
editing_internal_edit_invalidates(void)
{
    o::ErrorStatus e;
    o::Track *                                  a, *b;
    o::SerializableObject::Retainer<o::SwitchStack> ss(make_example(&a, &b));
    (void) b;

    // shortening a camera track through the old interface can shrink
    // the available range below a switch time: the table is now
    // invalid and every query/flatten reports an error
    auto* clip_a = static_cast<o::Clip*>(a->children()[0].value);
    clip_a->set_source_range(
        TimeRange(RationalTime(100, 24), RationalTime(9, 24)));
    TASK_CHECK(ss->active_child_at_time(RationalTime(0, 24), &e) == nullptr);
    TASK_CHECK(o::is_error(e));
    e = o::ErrorStatus();
    TASK_CHECK(o::flatten_stack(ss, &e) == nullptr);
    TASK_CHECK(o::is_error(e));
    e = o::ErrorStatus();
    auto in_range = ss->children_in_range(
        TimeRange(RationalTime(0, 24), RationalTime(1, 24)), &e);
    TASK_CHECK(in_range.empty());
    TASK_CHECK(o::is_error(e));
    e = o::ErrorStatus();

    // restoring the duration makes the table valid again
    clip_a->set_source_range(
        TimeRange(RationalTime(100, 24), RationalTime(12, 24)));
    TASK_CHECK(ss->active_child_at_time(RationalTime(0, 24), &e) == a);
    TASK_CHECK(!o::is_error(e));

    // a Transition slipped into a camera track via the old interface
    // is caught at query time
    TASK_CHECK(a->append_child(new o::Transition(), &e));
    TASK_CHECK(ss->active_child_at_time(RationalTime(0, 24), &e) == nullptr);
    TASK_CHECK(o::is_error(e));
    e = o::ErrorStatus();
    TASK_CHECK(o::flatten_stack(ss, &e) == nullptr);
    TASK_CHECK(o::is_error(e));
    e = o::ErrorStatus();
    TASK_CHECK(a->remove_child(1, &e));
    TASK_CHECK(ss->active_child_at_time(RationalTime(0, 24), &e) == a);

    // same for a TimeEffect on an item inside a camera track
    clip_a->effects().push_back(new o::LinearTimeWarp());
    TASK_CHECK(ss->active_child_at_time(RationalTime(0, 24), &e) == nullptr);
    TASK_CHECK(o::is_error(e));
    e = o::ErrorStatus();
    clip_a->effects().clear();
    TASK_CHECK(ss->active_child_at_time(RationalTime(0, 24), &e) == a);
    TASK_CHECK(!o::is_error(e));
    return 0;
}

int
editing_invalid_table_atomic(void)
{
    o::ErrorStatus e;
    o::SerializableObject::Retainer<o::SwitchStack> ss(new o::SwitchStack);
    ss->append_child(cam("A", 100, 12), &e);
    ss->append_child(cam("B", 200, 12), &e);

    TASK_CHECK(ss->set_switches(
        { { RationalTime(0, 24), 0 }, { RationalTime(4, 24), 1 } }, &e));
    TASK_CHECK(!o::is_error(e));

    // first switch not at zero
    TASK_CHECK(reject_keeps_table(
        ss, { { RationalTime(1, 24), 0 }, { RationalTime(4, 24), 1 } }));
    // not strictly increasing
    TASK_CHECK(reject_keeps_table(
        ss,
        { { RationalTime(0, 24), 0 },
          { RationalTime(4, 24), 1 },
          { RationalTime(3, 24), 0 } }));
    // equal times
    TASK_CHECK(reject_keeps_table(
        ss,
        { { RationalTime(0, 24), 0 },
          { RationalTime(4, 24), 1 },
          { RationalTime(4, 24), 0 } }));
    // negative time
    TASK_CHECK(reject_keeps_table(
        ss, { { RationalTime(0, 24), 0 }, { RationalTime(-2, 24), 1 } }));
    // negative child index
    TASK_CHECK(reject_keeps_table(ss, { { RationalTime(0, 24), -1 } }));
    // child index out of range
    TASK_CHECK(reject_keeps_table(ss, { { RationalTime(0, 24), 2 } }));
    // switch at/past the end of the available range
    TASK_CHECK(reject_keeps_table(
        ss, { { RationalTime(0, 24), 0 }, { RationalTime(12, 24), 1 } }));
    TASK_CHECK(reject_keeps_table(
        ss, { { RationalTime(0, 24), 0 }, { RationalTime(13, 24), 1 } }));
    // NaN / infinite times and non-positive rates
    TASK_CHECK(reject_keeps_table(
        ss,
        { { RationalTime(0, 24), 0 },
          { RationalTime(std::nan(""), 24), 1 } }));
    TASK_CHECK(reject_keeps_table(
        ss,
        { { RationalTime(0, 24), 0 },
          { RationalTime(INFINITY, 24), 1 } }));
    TASK_CHECK(reject_keeps_table(
        ss,
        { { RationalTime(0, 24), 0 }, { RationalTime(4, 0), 1 } }));
    TASK_CHECK(reject_keeps_table(
        ss,
        { { RationalTime(0, 24), 0 }, { RationalTime(4, -24), 1 } }));

    // a valid replacement still works afterwards
    TASK_CHECK(ss->set_switches({ { RationalTime(0, 24), 1 } }, &e));
    TASK_CHECK(ss->switches().size() == 1 && ss->switches()[0].child == 1);
    TASK_CHECK(ss->active_child_at_time(RationalTime(2, 24), &e)
               == ss->children()[1].value);
    return 0;
}

int
persistence_json_roundtrip(void)
{
    o::ErrorStatus e;
    o::SerializableObject::Retainer<o::SwitchStack> ss(make_example());
    ss->metadata()["shot"] = std::string("s01");
    ss->set_source_range(TimeRange(RationalTime(3, 24), RationalTime(8, 24)));
    auto* track_a = static_cast<o::Track*>(ss->children()[0].value);
    auto* clip_a  = static_cast<o::Clip*>(track_a->children()[0].value);
    clip_a->metadata()["roll"] = std::string("A001");
    clip_a->effects().push_back(new o::Effect("grade", "lut"));

    std::string json = ss->to_json_string(&e);
    TASK_CHECK(!o::is_error(e));
    TASK_CHECK(json.find("SwitchStack.1") != std::string::npos);

    o::SerializableObject::Retainer<o::SerializableObject> back(
        o::SerializableObject::from_json_string(json, &e));
    TASK_CHECK(back && !o::is_error(e));
    auto* rt = dynamic_cast<o::SwitchStack*>(back.value);
    TASK_CHECK(rt != nullptr);

    // table, tracks, effects and metadata all survive
    TASK_CHECK(rt->name() == "cameras");
    TASK_CHECK(rt->switches().size() == 3);
    TASK_CHECK(rt->switches()[0].time == RationalTime(0, 24));
    TASK_CHECK(rt->switches()[1].time == RationalTime(4, 24));
    TASK_CHECK(rt->switches()[1].child == 1);
    TASK_CHECK(rt->switches()[2].child == 0);
    TASK_CHECK(
        rt->source_range()
        == TimeRange(RationalTime(3, 24), RationalTime(8, 24)));
    TASK_CHECK(rt->children().size() == 2);
    auto* rt_track_a = dynamic_cast<o::Track*>(rt->children()[0].value);
    TASK_CHECK(rt_track_a && rt_track_a->name() == "A");
    auto* rt_clip_a =
        dynamic_cast<o::Clip*>(rt_track_a->children()[0].value);
    TASK_CHECK(rt_clip_a != nullptr);
    TASK_CHECK(rt_clip_a->effects().size() == 1);
    TASK_CHECK(
        std::any_cast<std::string>(rt->metadata()["shot"]) == "s01");
    TASK_CHECK(
        std::any_cast<std::string>(rt_clip_a->metadata()["roll"]) == "A001");

    // selection and flatten behave identically after the round-trip
    TASK_CHECK(
        rt->active_child_at_time(RationalTime(5, 24), &e)
        == rt->children()[1].value);
    o::SerializableObject::Retainer<o::Track> flat(o::flatten_stack(rt, &e));
    TASK_CHECK(flat && !o::is_error(e));
    TASK_CHECK(check_flattened_example(flat));
    return 0;
}

int
persistence_clone(void)
{
    o::ErrorStatus e;
    o::SerializableObject::Retainer<o::SwitchStack> ss(make_example());
    ss->set_source_range(TimeRange(RationalTime(3, 24), RationalTime(8, 24)));
    // give the clips real media references so independence is visible
    for (size_t i = 0; i < ss->children().size(); ++i)
    {
        auto* track = static_cast<o::Track*>(ss->children()[i].value);
        auto* clip  = static_cast<o::Clip*>(track->children()[0].value);
        clip->set_media_reference(new o::ExternalReference(
            std::string("file:///cam") + (i == 0 ? "A" : "B")));
    }

    o::SerializableObject::Retainer<o::SerializableObject> cloned(
        ss->clone(&e));
    TASK_CHECK(cloned && !o::is_error(e));
    auto* copy = dynamic_cast<o::SwitchStack*>(cloned.value);
    TASK_CHECK(copy != nullptr);
    TASK_CHECK(copy != ss.value);

    // dynamic type, table and content survive the clone
    TASK_CHECK(copy->switches().size() == 3);
    TASK_CHECK(copy->switches()[1].time == RationalTime(4, 24));
    TASK_CHECK(copy->switches()[1].child == 1);
    o::SerializableObject::Retainer<o::Track> flat(o::flatten_stack(copy, &e));
    TASK_CHECK(flat && !o::is_error(e));
    TASK_CHECK(check_flattened_example(flat));

    // the clone is a deep, independent copy
    auto* copy_track_a = static_cast<o::Track*>(copy->children()[0].value);
    auto* orig_track_a = static_cast<o::Track*>(ss->children()[0].value);
    TASK_CHECK(copy_track_a != orig_track_a);
    auto* copy_clip = static_cast<o::Clip*>(copy_track_a->children()[0].value);
    auto* orig_clip = static_cast<o::Clip*>(orig_track_a->children()[0].value);
    TASK_CHECK(copy_clip != orig_clip);
    TASK_CHECK(copy_clip->media_reference() != nullptr);
    TASK_CHECK(copy_clip->media_reference() != orig_clip->media_reference());

    // mutating the clone leaves the original alone
    TASK_CHECK(copy->set_switches({ { RationalTime(0, 24), 1 } }, &e));
    TASK_CHECK(ss->switches().size() == 3);
    TASK_CHECK(ss->switches()[1].child == 1);
    copy_clip->set_source_range(
        TimeRange(RationalTime(0, 24), RationalTime(1, 24)));
    TASK_CHECK(orig_clip->source_range()->start_time() == RationalTime(100, 24));
    TASK_CHECK(orig_clip->source_range()->duration() == RationalTime(12, 24));
    return 0;
}

int
persistence_bad_json_rejected(void)
{
    o::ErrorStatus e;
    o::SerializableObject::Retainer<o::SwitchStack> ss(make_example());
    std::string json = ss->to_json_string(&e);
    TASK_CHECK(!o::is_error(e));

    // control: the valid document parses
    o::SerializableObject::Retainer<o::SerializableObject> ok(
        o::SerializableObject::from_json_string(json, &e));
    TASK_CHECK(ok && !o::is_error(e));

    auto expect_rejected = [&json](
                               std::string const& from,
                               std::string const& to) -> bool {
        auto pos = json.find(from);
        if (pos == std::string::npos)
        {
            return false;
        }
        std::string bad = json;
        bad.replace(pos, from.size(), to);
        o::ErrorStatus err;
        o::SerializableObject::Retainer<o::SerializableObject> result(
            o::SerializableObject::from_json_string(bad, &err));
        return !result && o::is_error(err);
    };

    // child index out of range
    TASK_CHECK(expect_rejected("\"child\": 1", "\"child\": 9"));
    // first switch moved away from zero
    TASK_CHECK(expect_rejected("\"value\": 0.0", "\"value\": 1.0"));
    // switch times no longer strictly increasing (0,4,10) -> (0,0,10)
    TASK_CHECK(expect_rejected("\"value\": 4.0", "\"value\": 0.0"));
    // malformed switch entry
    TASK_CHECK(expect_rejected("\"child\": 0", "\"child\": \"zero\""));

    // A switch past the end of the available range cannot be checked
    // at parse time (children may not have been read yet), but every
    // query and flatten of the resulting object must fail.
    auto pos = json.find("\"value\": 10.0");
    TASK_CHECK(pos != std::string::npos);
    std::string beyond = json;
    beyond.replace(pos, strlen("\"value\": 10.0"), "\"value\": 24.0");
    o::SerializableObject::Retainer<o::SerializableObject> late(
        o::SerializableObject::from_json_string(beyond, &e));
    TASK_CHECK(late && !o::is_error(e));
    auto* late_ss = dynamic_cast<o::SwitchStack*>(late.value);
    TASK_CHECK(late_ss != nullptr);
    TASK_CHECK(late_ss->active_child_at_time(RationalTime(0, 24), &e) == nullptr);
    TASK_CHECK(o::is_error(e));
    e = o::ErrorStatus();
    TASK_CHECK(o::flatten_stack(late_ss, &e) == nullptr);
    TASK_CHECK(o::is_error(e));
    e = o::ErrorStatus();
    return 0;
}

int
persistence_trim_phase(void)
{
    o::ErrorStatus e;
    o::SerializableObject::Retainer<o::SwitchStack> ss(make_example());

    // put the SwitchStack into a parent track and trim with the
    // existing track_trimmed_to_range
    o::SerializableObject::Retainer<o::Track> parent(new o::Track);
    parent->append_child(ss, &e);
    TASK_CHECK(!o::is_error(e));
    o::SerializableObject::Retainer<o::Track> cut(o::track_trimmed_to_range(
        parent, TimeRange(RationalTime(3, 24), RationalTime(8, 24)), &e));
    TASK_CHECK(cut && !o::is_error(e));

    auto* child = dynamic_cast<o::SwitchStack*>(cut->children()[0].value);
    TASK_CHECK(child != nullptr);
    TASK_CHECK(
        child->source_range()
        == TimeRange(RationalTime(3, 24), RationalTime(8, 24)));
    // the switch table keeps its untrimmed phase
    TASK_CHECK(child->switches().size() == 3);
    TASK_CHECK(child->switches()[1].time == RationalTime(4, 24));

    // flattening the extracted child preserves the switch phase
    o::SerializableObject::Retainer<o::Track> flat(
        o::flatten_stack(child, &e));
    TASK_CHECK(flat && !o::is_error(e));
    TASK_CHECK(check_flattened_example(flat));

    // the trimmed hierarchy survives a JSON round-trip with its
    // dynamic type intact
    std::string json = cut->to_json_string(&e);
    TASK_CHECK(!o::is_error(e));
    o::SerializableObject::Retainer<o::SerializableObject> back(
        o::SerializableObject::from_json_string(json, &e));
    TASK_CHECK(back && !o::is_error(e));
    auto* track2 = dynamic_cast<o::Track*>(back.value);
    TASK_CHECK(track2 != nullptr);
    auto* ss2 = dynamic_cast<o::SwitchStack*>(track2->children()[0].value);
    TASK_CHECK(ss2 != nullptr);
    TASK_CHECK(ss2->switches().size() == 3);
    o::SerializableObject::Retainer<o::Track> flat2(o::flatten_stack(ss2, &e));
    TASK_CHECK(flat2 && !o::is_error(e));
    TASK_CHECK(check_flattened_example(flat2));
    return 0;
}

int
persistence_repeated_trim(void)
{
    o::ErrorStatus e;
    o::SerializableObject::Retainer<o::SwitchStack> ss(make_example());

    // first trim: [3,11)
    o::SerializableObject::Retainer<o::Track> parent1(new o::Track);
    parent1->append_child(ss, &e);
    o::SerializableObject::Retainer<o::Track> cut1(o::track_trimmed_to_range(
        parent1, TimeRange(RationalTime(3, 24), RationalTime(8, 24)), &e));
    TASK_CHECK(cut1 && !o::is_error(e));

    // second trim: [2,6) of the first trim -> source [5,9)
    o::SerializableObject::Retainer<o::Track> cut2(o::track_trimmed_to_range(
        cut1, TimeRange(RationalTime(2, 24), RationalTime(4, 24)), &e));
    TASK_CHECK(cut2 && !o::is_error(e));
    auto* child2 = dynamic_cast<o::SwitchStack*>(cut2->children()[0].value);
    TASK_CHECK(child2 != nullptr);
    TASK_CHECK(
        child2->source_range()
        == TimeRange(RationalTime(5, 24), RationalTime(4, 24)));

    // [5,9) of the untrimmed clock: B[205,208) then 1 frame of blank
    o::SerializableObject::Retainer<o::Track> flat2(
        o::flatten_stack(child2, &e));
    TASK_CHECK(flat2 && !o::is_error(e));
    TASK_CHECK(flat2->children().size() == 2);
    TASK_CHECK(flat2->duration(&e) == RationalTime(4, 24));
    auto* lead = dynamic_cast<o::Clip*>(flat2->children()[0].value);
    auto* pad  = dynamic_cast<o::Gap*>(flat2->children()[1].value);
    TASK_CHECK(lead && pad);
    TASK_CHECK(lead->name() == "B");
    TASK_CHECK(lead->source_range()->start_time() == RationalTime(205, 24));
    TASK_CHECK(lead->source_range()->duration() == RationalTime(3, 24));
    TASK_CHECK(pad->duration(&e) == RationalTime(1, 24));

    // third trim: [1,3) of the second -> source [6,8)
    o::SerializableObject::Retainer<o::Track> cut3(o::track_trimmed_to_range(
        cut2, TimeRange(RationalTime(1, 24), RationalTime(2, 24)), &e));
    TASK_CHECK(cut3 && !o::is_error(e));
    auto* child3 = dynamic_cast<o::SwitchStack*>(cut3->children()[0].value);
    TASK_CHECK(child3 != nullptr);
    TASK_CHECK(
        child3->source_range()
        == TimeRange(RationalTime(6, 24), RationalTime(2, 24)));
    o::SerializableObject::Retainer<o::Track> flat3(
        o::flatten_stack(child3, &e));
    TASK_CHECK(flat3 && !o::is_error(e));
    TASK_CHECK(flat3->children().size() == 1);
    auto* only = dynamic_cast<o::Clip*>(flat3->children()[0].value);
    TASK_CHECK(only && only->name() == "B");
    TASK_CHECK(only->source_range()->start_time() == RationalTime(206, 24));
    TASK_CHECK(only->source_range()->duration() == RationalTime(2, 24));
    return 0;
}

} // namespace

const task_case task_cases[] = {
    { "selection", "example", &selection_example },
    { "selection", "mixed_timebases", &selection_mixed_timebases },
    { "selection", "base_class_queries", &selection_base_class_queries },
    { "selection", "short_track_and_gap", &selection_short_track_and_gap },
    { "selection", "empty_container", &selection_empty_container },
    { "editing", "insert_remove_reorder", &editing_insert_remove_reorder },
    { "editing", "remove_referenced_atomic", &editing_remove_referenced_atomic },
    { "editing", "replace_unreferenced", &editing_replace_unreferenced },
    { "editing", "clear_and_reuse", &editing_clear_and_reuse },
    { "editing", "internal_edit_invalidates", &editing_internal_edit_invalidates },
    { "editing", "invalid_table_atomic", &editing_invalid_table_atomic },
    { "persistence", "json_roundtrip", &persistence_json_roundtrip },
    { "persistence", "clone", &persistence_clone },
    { "persistence", "bad_json_rejected", &persistence_bad_json_rejected },
    { "persistence", "trim_phase", &persistence_trim_phase },
    { "persistence", "repeated_trim", &persistence_repeated_trim },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
