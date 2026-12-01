// SPDX-License-Identifier: Apache-2.0
// Copyright Contributors to the OpenTimelineIO project

#include "opentimelineio/switchStack.h"

#include "opentimelineio/clip.h"
#include "opentimelineio/gap.h"
#include "opentimelineio/timeEffect.h"
#include "opentimelineio/track.h"
#include "opentimelineio/vectorIndexing.h"

#include <algorithm>
#include <cmath>
#include <set>

namespace opentimelineio { namespace OPENTIMELINEIO_VERSION_NS {

namespace {

bool
_time_ok(RationalTime const& t) noexcept
{
    return !t.is_invalid_time() && std::isfinite(t.value())
           && std::isfinite(t.rate());
}

ErrorStatus
_err(ErrorStatus::Outcome outcome, std::string const& details)
{
    return ErrorStatus(outcome, details);
}

} // namespace

SwitchStack::SwitchStack(
    std::string const&              name,
    std::optional<TimeRange> const& source_range,
    AnyDictionary const&            metadata,
    std::vector<Effect*> const&     effects,
    std::vector<Marker*> const&     markers)
    : Parent(name, source_range, metadata, effects, markers)
{}

SwitchStack::~SwitchStack()
{}

std::string
SwitchStack::composition_kind() const
{
    static std::string kind = "SwitchStack";
    return kind;
}

bool
SwitchStack::_check_track(Composable* child, ErrorStatus* error_status) const
{
    if (!child)
    {
        if (error_status)
        {
            *error_status = _err(
                ErrorStatus::TYPE_MISMATCH,
                "SwitchStack children must be Track objects (got null)");
        }
        return false;
    }

    Track* track = dynamic_cast<Track*>(child);
    if (!track)
    {
        if (error_status)
        {
            *error_status = ErrorStatus(
                ErrorStatus::TYPE_MISMATCH,
                "SwitchStack children must be Track objects",
                child);
        }
        return false;
    }

    for (auto const& effect: track->effects())
    {
        if (dynamic_cast<TimeEffect*>(effect.value))
        {
            if (error_status)
            {
                *error_status = _err(
                    ErrorStatus::NOT_IMPLEMENTED,
                    "TimeEffect is not supported inside a SwitchStack");
            }
            return false;
        }
    }

    for (auto const& grandchild: track->children())
    {
        Composable* g = grandchild.value;
        if (!dynamic_cast<Clip*>(g) && !dynamic_cast<Gap*>(g))
        {
            if (error_status)
            {
                *error_status = ErrorStatus(
                    ErrorStatus::TYPE_MISMATCH,
                    "SwitchStack tracks may only contain Clip and Gap items",
                    g);
            }
            return false;
        }
        for (auto const& effect: static_cast<Item*>(g)->effects())
        {
            if (dynamic_cast<TimeEffect*>(effect.value))
            {
                if (error_status)
                {
                    *error_status = _err(
                        ErrorStatus::NOT_IMPLEMENTED,
                        "TimeEffect is not supported inside a SwitchStack");
                }
                return false;
            }
        }
    }

    return true;
}

bool
SwitchStack::_validate(ErrorStatus* error_status) const
{
    for (auto const& effect: effects())
    {
        if (dynamic_cast<TimeEffect*>(effect.value))
        {
            if (error_status)
            {
                *error_status = _err(
                    ErrorStatus::NOT_IMPLEMENTED,
                    "TimeEffect is not supported on a SwitchStack");
            }
            return false;
        }
    }

    if (source_range())
    {
        const TimeRange sr = *source_range();
        if (!_time_ok(sr.start_time()) || !_time_ok(sr.duration())
            || sr.duration().value() < 0)
        {
            if (error_status)
            {
                *error_status = _err(
                    ErrorStatus::INVALID_TIME_RANGE,
                    "SwitchStack has an invalid source_range");
            }
            return false;
        }
    }

    for (auto const& child: children())
    {
        if (!_check_track(child.value, error_status))
        {
            return false;
        }
    }

    RationalTime available_end;
    if (!children().empty())
    {
        TimeRange available = available_range(error_status);
        if (is_error(error_status))
        {
            return false;
        }
        if (!_time_ok(available.start_time())
            || !_time_ok(available.duration())
            || available.duration().value() < 0)
        {
            if (error_status)
            {
                *error_status = _err(
                    ErrorStatus::INVALID_TIME_RANGE,
                    "SwitchStack has an invalid available range");
            }
            return false;
        }
        available_end = available.end_time_exclusive();
    }

    if (_switches.empty())
    {
        return true;
    }

    if (children().empty() || _switch_refs.size() != _switches.size())
    {
        if (error_status)
        {
            *error_status = _err(
                ErrorStatus::INTERNAL_ERROR,
                "SwitchStack switch table is inconsistent with its tracks");
        }
        return false;
    }

    RationalTime previous;
    for (size_t i = 0; i < _switches.size(); ++i)
    {
        Switch const& sw = _switches[i];
        if (!_time_ok(sw.time) || sw.time.value() < 0)
        {
            if (error_status)
            {
                *error_status = _err(
                    ErrorStatus::INVALID_TIME_RANGE,
                    "switch table contains an invalid time");
            }
            return false;
        }
        if (i == 0 && sw.time.value() != 0)
        {
            if (error_status)
            {
                *error_status = _err(
                    ErrorStatus::INVALID_TIME_RANGE,
                    "first switch must be at time zero");
            }
            return false;
        }
        if (i > 0 && !(sw.time > previous))
        {
            if (error_status)
            {
                *error_status = _err(
                    ErrorStatus::INVALID_TIME_RANGE,
                    "switch times must be strictly increasing");
            }
            return false;
        }
        previous = sw.time;

        if (!(sw.time < available_end))
        {
            if (error_status)
            {
                *error_status = _err(
                    ErrorStatus::INVALID_TIME_RANGE,
                    "switch time is beyond the end of the available range");
            }
            return false;
        }

        if (sw.child < 0 || sw.child >= int(children().size())
            || !_switch_refs[i]
            || children()[sw.child].value != _switch_refs[i])
        {
            if (error_status)
            {
                *error_status = _err(
                    ErrorStatus::INTERNAL_ERROR,
                    "switch table no longer matches the track list");
            }
            return false;
        }
    }

    return true;
}

bool
SwitchStack::set_switches(
    std::vector<Switch> const& new_switches,
    ErrorStatus*               error_status)
{
    return _assign_switches(
        new_switches, /*check_available_end*/ true, error_status);
}

bool
SwitchStack::_assign_switches(
    std::vector<Switch> const& new_switches,
    bool                       check_available_end,
    ErrorStatus*               error_status)
{
    if (new_switches.empty())
    {
        _switches.clear();
        _switch_refs.clear();
        return true;
    }

    for (auto const& child: children())
    {
        if (!_check_track(child.value, error_status))
        {
            return false;
        }
    }

    if (children().empty())
    {
        if (error_status)
        {
            *error_status = _err(
                ErrorStatus::ILLEGAL_INDEX,
                "an empty SwitchStack only accepts an empty switch table");
        }
        return false;
    }

    // While deserializing, children may not have been read yet, so the
    // available range cannot be computed reliably; in that case the
    // end-of-range check is deferred to query/flatten time, where it
    // is always performed.
    RationalTime available_end;
    if (check_available_end)
    {
        TimeRange available = available_range(error_status);
        if (is_error(error_status))
        {
            return false;
        }
        available_end = available.end_time_exclusive();
    }

    std::vector<Track*> refs;
    refs.reserve(new_switches.size());

    RationalTime previous;
    for (size_t i = 0; i < new_switches.size(); ++i)
    {
        Switch const& sw = new_switches[i];
        if (!_time_ok(sw.time) || sw.time.value() < 0)
        {
            if (error_status)
            {
                *error_status = _err(
                    ErrorStatus::INVALID_TIME_RANGE,
                    "switch table contains an invalid time");
            }
            return false;
        }
        if (i == 0 && sw.time.value() != 0)
        {
            if (error_status)
            {
                *error_status = _err(
                    ErrorStatus::INVALID_TIME_RANGE,
                    "first switch must be at time zero");
            }
            return false;
        }
        if (i > 0 && !(sw.time > previous))
        {
            if (error_status)
            {
                *error_status = _err(
                    ErrorStatus::INVALID_TIME_RANGE,
                    "switch times must be strictly increasing");
            }
            return false;
        }
        previous = sw.time;

        if (check_available_end && !(sw.time < available_end))
        {
            if (error_status)
            {
                *error_status = _err(
                    ErrorStatus::INVALID_TIME_RANGE,
                    "switch time is beyond the end of the available range");
            }
            return false;
        }

        if (sw.child < 0 || sw.child >= int(children().size()))
        {
            if (error_status)
            {
                *error_status = _err(
                    ErrorStatus::ILLEGAL_INDEX,
                    "switch table child index out of range");
            }
            return false;
        }

        refs.push_back(static_cast<Track*>(children()[sw.child].value));
    }

    _switches    = new_switches;
    _switch_refs = refs;
    return true;
}

Track*
SwitchStack::active_child_at_time(
    RationalTime const& time,
    ErrorStatus*        error_status) const
{
    if (!_time_ok(time))
    {
        if (error_status)
        {
            *error_status = _err(
                ErrorStatus::INVALID_TIME_RANGE,
                "invalid time passed to active_child_at_time");
        }
        return nullptr;
    }

    if (!_validate(error_status))
    {
        return nullptr;
    }

    if (children().empty())
    {
        return nullptr;
    }

    TimeRange available = available_range(error_status);
    if (is_error(error_status))
    {
        return nullptr;
    }

    if (time.value() < 0 || !(time < available.end_time_exclusive()))
    {
        // outside the legal range: nullptr without an error
        return nullptr;
    }

    if (_switches.empty())
    {
        return static_cast<Track*>(children()[0].value);
    }

    size_t index = 0;
    for (size_t i = 0; i < _switches.size(); ++i)
    {
        if (_switches[i].time <= time)
        {
            index = i;
        }
        else
        {
            break;
        }
    }
    return _switch_refs[index];
}

std::vector<SerializableObject::Retainer<Composable>>
SwitchStack::children_in_range(
    TimeRange const& search_range,
    ErrorStatus*     error_status) const
{
    std::vector<Retainer<Composable>> result;

    if (!_time_ok(search_range.start_time())
        || !_time_ok(search_range.duration())
        || search_range.duration().value() < 0)
    {
        if (error_status)
        {
            *error_status = _err(
                ErrorStatus::INVALID_TIME_RANGE,
                "invalid search range passed to children_in_range");
        }
        return result;
    }

    if (!_validate(error_status))
    {
        return result;
    }

    if (children().empty())
    {
        return result;
    }

    RationalTime covered_start = search_range.start_time();
    RationalTime covered_end   = search_range.end_time_exclusive();
    if (source_range())
    {
        covered_start = std::max(covered_start, source_range()->start_time());
        covered_end =
            std::min(covered_end, source_range()->end_time_exclusive());
    }
    if (!(covered_start < covered_end))
    {
        return result;
    }

    TimeRange available = available_range(error_status);
    if (is_error(error_status))
    {
        return result;
    }
    const RationalTime available_end = available.end_time_exclusive();

    std::vector<Track*> seen;
    auto                add_track = [&result, &seen](Track* track) {
        if (track
            && std::find(seen.begin(), seen.end(), track) == seen.end())
        {
            seen.push_back(track);
            result.push_back(Retainer<Composable>(track));
        }
    };

    if (_switches.empty())
    {
        if (available.start_time() < covered_end
            && covered_start < available_end)
        {
            add_track(static_cast<Track*>(children()[0].value));
        }
        return result;
    }

    for (size_t i = 0; i < _switches.size(); ++i)
    {
        const RationalTime segment_start = _switches[i].time;
        const RationalTime segment_end   = (i + 1 < _switches.size())
                                               ? _switches[i + 1].time
                                               : available_end;
        if (segment_start < covered_end && covered_start < segment_end)
        {
            add_track(_switch_refs[i]);
        }
    }
    return result;
}

bool
SwitchStack::_is_referenced(Composable const* child) const
{
    return std::find(_switch_refs.begin(), _switch_refs.end(), child)
           != _switch_refs.end();
}

void
SwitchStack::_renumber()
{
    for (size_t i = 0; i < _switches.size(); ++i)
    {
        for (size_t j = 0; j < children().size(); ++j)
        {
            if (children()[j].value == _switch_refs[i])
            {
                _switches[i].child = int(j);
                break;
            }
        }
    }
}

void
SwitchStack::clear_children()
{
    Parent::clear_children();
    _switches.clear();
    _switch_refs.clear();
}

bool
SwitchStack::insert_child(
    int          index,
    Composable*  child,
    ErrorStatus* error_status)
{
    if (!_check_track(child, error_status))
    {
        return false;
    }
    if (!Composition::insert_child(index, child, error_status))
    {
        return false;
    }
    _renumber();
    return true;
}

bool
SwitchStack::remove_child(int index, ErrorStatus* error_status)
{
    if (!children().empty())
    {
        int adjusted = adjusted_vector_index(index, children());
        int effective =
            adjusted >= int(children().size())
                ? int(children().size()) - 1
                : std::max(adjusted, 0);
        if (_is_referenced(children()[effective].value))
        {
            if (error_status)
            {
                *error_status = _err(
                    ErrorStatus::ILLEGAL_INDEX,
                    "cannot remove a track referenced by the switch table");
            }
            return false;
        }
    }

    if (!Composition::remove_child(index, error_status))
    {
        return false;
    }
    _renumber();
    return true;
}

bool
SwitchStack::set_child(
    int          index,
    Composable*  child,
    ErrorStatus* error_status)
{
    int adjusted = adjusted_vector_index(index, children());
    if (adjusted >= 0 && adjusted < int(children().size()))
    {
        Composable* old = children()[adjusted].value;
        if (old == child)
        {
            return true;
        }
        if (_is_referenced(old))
        {
            if (error_status)
            {
                *error_status = _err(
                    ErrorStatus::ILLEGAL_INDEX,
                    "cannot replace a track referenced by the switch table");
            }
            return false;
        }
    }

    if (!_check_track(child, error_status))
    {
        return false;
    }
    if (!Composition::set_child(index, child, error_status))
    {
        return false;
    }
    _renumber();
    return true;
}

bool
SwitchStack::set_children(
    std::vector<Composable*> const& new_children,
    ErrorStatus*                    error_status)
{
    // Validate everything before touching any state, so that a
    // rejected call leaves children, parents and the switch table
    // exactly as they were.
    std::set<Composable*> seen;
    for (Composable* child: new_children)
    {
        if (!child)
        {
            if (error_status)
            {
                *error_status = _err(
                    ErrorStatus::TYPE_MISMATCH,
                    "SwitchStack children must be Track objects (got null)");
            }
            return false;
        }
        if (!seen.insert(child).second)
        {
            if (error_status)
            {
                *error_status = _err(
                    ErrorStatus::DUPLICATE_OBJECT_REFERENCE,
                    "duplicate track in child list");
            }
            return false;
        }
        if (child->parent() && child->parent() != this)
        {
            if (error_status)
            {
                *error_status = ErrorStatus::CHILD_ALREADY_PARENTED;
            }
            return false;
        }
        if (!_check_track(child, error_status))
        {
            return false;
        }
    }

    for (Track* ref: _switch_refs)
    {
        if (!seen.count(ref))
        {
            if (error_status)
            {
                *error_status = _err(
                    ErrorStatus::ILLEGAL_INDEX,
                    "cannot remove a track referenced by the switch table");
            }
            return false;
        }
    }

    // Commit: detach dropped children, adopt the rest, renumber.
    for (auto const& old: children())
    {
        if (!seen.count(old.value))
        {
            _assign_parent(old.value, nullptr);
        }
    }
    for (Composable* child: new_children)
    {
        _assign_parent(child, this);
    }
    _mutable_children() = std::vector<Retainer<Composable>>(
        new_children.begin(), new_children.end());
    _reset_child_set();
    _renumber();
    return true;
}

Track*
SwitchStack::_flatten(ErrorStatus* error_status) const
{
    if (!_validate(error_status))
    {
        return nullptr;
    }

    Retainer<Track> flat_retainer(new Track);
    Track*          flat = flat_retainer.value;
    flat->set_name("Flattened");

    if (children().empty())
    {
        return flat_retainer.take_value();
    }

    TimeRange available = available_range(error_status);
    if (is_error(error_status))
    {
        return nullptr;
    }
    const RationalTime available_end = available.end_time_exclusive();

    RationalTime trim_start = available.start_time();
    RationalTime trim_end   = available_end;
    if (source_range())
    {
        trim_start = source_range()->start_time();
        trim_end   = source_range()->end_time_exclusive();
    }
    if (!(trim_start < trim_end))
    {
        return flat_retainer.take_value();
    }

    auto emit_gap = [flat, error_status](
                        RationalTime const& from,
                        RationalTime const& to) -> bool {
        RationalTime length = to - from;
        if (!(length.value() > 0))
        {
            return true;
        }
        return flat->append_child(
            new Gap(TimeRange(RationalTime(0, length.rate()), length)),
            error_status);
    };

    // Emit the content of one camera track over the camera-time
    // interval [from, to).  The track's own source_range start maps to
    // camera zero; short tracks and gaps stay transparent blank.
    auto emit_track_piece =
        [flat, error_status](
            Track*              track,
            RationalTime const& from,
            RationalTime const& to,
            decltype(emit_gap)& gap_fn) -> bool {
        const RationalTime offset = track->source_range()
                                        ? track->source_range()->start_time()
                                        : RationalTime(0, from.rate());

        auto child_ranges = track->range_of_all_children(error_status);
        if (is_error(error_status))
        {
            return false;
        }

        RationalTime pos = from;
        while (pos < to)
        {
            Composable* found       = nullptr;
            TimeRange   found_range;
            RationalTime next_start = to;
            for (auto const& grandchild: track->children())
            {
                TimeRange const& r = child_ranges[grandchild.value];
                // shift child-space range into camera space
                const RationalTime start = r.start_time() - offset;
                const RationalTime end   = r.end_time_exclusive() - offset;
                if (start <= pos && pos < end)
                {
                    found       = grandchild.value;
                    found_range = TimeRange(start, end - start);
                    break;
                }
                if (pos < start && start < next_start)
                {
                    next_start = start;
                }
            }

            if (!found)
            {
                // transparent blank: no fallback to other cameras
                if (!gap_fn(pos, next_start))
                {
                    return false;
                }
                pos = next_start;
                continue;
            }

            const RationalTime piece_end = std::min(
                found_range.end_time_exclusive(), to);
            const RationalTime length = piece_end - pos;
            const RationalTime into   = pos - found_range.start_time();

            if (Gap* gap = dynamic_cast<Gap*>(found))
            {
                Gap* copy = static_cast<Gap*>(gap->clone(error_status));
                if (is_error(error_status) || !copy)
                {
                    return false;
                }
                copy->set_source_range(
                    TimeRange(RationalTime(0, length.rate()), length));
                if (!flat->append_child(copy, error_status))
                {
                    copy->possibly_delete();
                    return false;
                }
            }
            else
            {
                Clip* clip = static_cast<Clip*>(found);
                TimeRange trimmed = clip->trimmed_range(error_status);
                if (is_error(error_status))
                {
                    return false;
                }
                Clip* copy = static_cast<Clip*>(clip->clone(error_status));
                if (is_error(error_status) || !copy)
                {
                    return false;
                }
                copy->set_source_range(TimeRange(
                    trimmed.start_time() + into, length));
                if (!flat->append_child(copy, error_status))
                {
                    copy->possibly_delete();
                    return false;
                }
            }
            pos = piece_end;
        }
        return true;
    };

    struct Segment
    {
        RationalTime start;
        RationalTime end;
        Track*       track;
    };
    std::vector<Segment> segments;
    if (_switches.empty())
    {
        segments.push_back(
            { available.start_time(),
              available_end,
              static_cast<Track*>(children()[0].value) });
    }
    else
    {
        for (size_t i = 0; i < _switches.size(); ++i)
        {
            segments.push_back(
                { _switches[i].time,
                  (i + 1 < _switches.size()) ? _switches[i + 1].time
                                             : available_end,
                  _switch_refs[i] });
        }
    }

    RationalTime cursor = trim_start;
    for (Segment const& segment: segments)
    {
        if (!(cursor < trim_end))
        {
            break;
        }
        const RationalTime piece_start = std::max(segment.start, cursor);
        const RationalTime piece_end   = std::min(segment.end, trim_end);
        if (!(piece_start < piece_end))
        {
            continue;
        }
        if (cursor < piece_start && !emit_gap(cursor, piece_start))
        {
            return nullptr;
        }
        if (!emit_track_piece(
                segment.track, piece_start, piece_end, emit_gap))
        {
            return nullptr;
        }
        cursor = piece_end;
    }
    if (cursor < trim_end && !emit_gap(cursor, trim_end))
    {
        return nullptr;
    }

    if (is_error(error_status))
    {
        return nullptr;
    }
    return flat_retainer.take_value();
}

bool
SwitchStack::read_from(Reader& reader)
{
    // Read our own key first: the base SerializableObject::read_from
    // sweeps all unrecognized keys into the dynamic fields.
    std::vector<Switch> new_switches;
    if (reader.has_key("switches"))
    {
        AnyVector raw;
        if (!reader.read("switches", &raw))
        {
            return false;
        }
        for (auto const& entry: raw)
        {
            if (entry.type() != typeid(AnyDictionary))
            {
                reader.error(_err(
                    ErrorStatus::TYPE_MISMATCH,
                    "switch table entries must be objects"));
                return false;
            }
            AnyDictionary const& dict =
                std::any_cast<AnyDictionary const&>(entry);
            auto time_it  = dict.find("time");
            auto child_it = dict.find("child");
            if (time_it == dict.end() || child_it == dict.end()
                || time_it->second.type() != typeid(RationalTime)
                || child_it->second.type() != typeid(int64_t))
            {
                reader.error(_err(
                    ErrorStatus::TYPE_MISMATCH,
                    "malformed switch table entry"));
                return false;
            }
            new_switches.push_back(
                { std::any_cast<RationalTime>(time_it->second),
                  int(std::any_cast<int64_t>(child_it->second)) });
        }
    }

    if (!Parent::read_from(reader))
    {
        return false;
    }

    // Note: during deserialization the children may not have been
    // read yet (the resolver finalizes objects in no guaranteed
    // order), so only order-independent properties are checked here.
    // The full time/reference/type validation runs on every query
    // and flatten.
    ErrorStatus status;
    if (!_assign_switches(
            new_switches, /*check_available_end*/ false, &status))
    {
        reader.error(status);
        return false;
    }
    for (auto const& child: children())
    {
        if (!dynamic_cast<Track*>(child.value))
        {
            reader.error(ErrorStatus(
                ErrorStatus::TYPE_MISMATCH,
                "SwitchStack children must be Track objects",
                child.value));
            return false;
        }
    }
    return true;
}

void
SwitchStack::write_to(Writer& writer) const
{
    Parent::write_to(writer);
    AnyVector raw;
    raw.reserve(_switches.size());
    for (Switch const& sw: _switches)
    {
        AnyDictionary entry;
        entry["time"]  = sw.time;
        entry["child"] = int64_t(sw.child);
        raw.emplace_back(std::move(entry));
    }
    writer.write("switches", raw);
}

}} // namespace opentimelineio::OPENTIMELINEIO_VERSION_NS
