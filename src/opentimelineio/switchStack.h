// SPDX-License-Identifier: Apache-2.0
// Copyright Contributors to the OpenTimelineIO project

#pragma once

#include "opentimelineio/stack.h"
#include "opentimelineio/version.h"

namespace opentimelineio { namespace OPENTIMELINEIO_VERSION_NS {

class Track;

/// @brief A stack of camera tracks with an explicit switch table.
///
/// Unlike a plain Stack (where occlusion priority decides what is
/// visible), a SwitchStack selects exactly one child track at any
/// moment according to a table of (time, child index) switches.  The
/// switch times are expressed on the untrimmed source clock of the
/// SwitchStack (i.e. before its own source_range trim is applied).
///
/// Children may only be Tracks composed of plain Clip/Gap items.
/// All structural edits must go through the regular Composition child
/// interfaces; the switch table tracks the identity of the track
/// objects and is renumbered immediately whenever the child list
/// changes.
class OTIO_API_TYPE SwitchStack : public Stack
{
public:
    /// @brief This struct provides the SwitchStack schema.
    struct Schema
    {
        static auto constexpr name   = "SwitchStack";
        static int constexpr version = 1;
    };

    using Parent = Stack;

    /// @brief A single switch: at @p time (untrimmed source clock),
    /// the child track at index @p child becomes active.
    struct Switch
    {
        RationalTime time;
        int          child;
    };

    /// @brief Create a new switch stack.
    OTIO_API SwitchStack(
        std::string const&              name         = std::string(),
        std::optional<TimeRange> const& source_range = std::nullopt,
        AnyDictionary const&            metadata     = AnyDictionary(),
        std::vector<Effect*> const&     effects      = std::vector<Effect*>(),
        std::vector<Marker*> const&     markers      = std::vector<Marker*>());

    /// @brief Replace the switch table.
    ///
    /// The first switch must be at time zero, times must be strictly
    /// increasing and below the end of available_range, and every child
    /// index must be a valid non-negative index at this moment.  An
    /// empty table (the default) selects track 0; an empty container
    /// only accepts an empty table.  On invalid input the old table is
    /// kept, false is returned and the error is reported.
    OTIO_API bool set_switches(
        std::vector<Switch> const& switches,
        ErrorStatus*               error_status = nullptr);

    /// @brief Return the current switch table (indices always current).
    std::vector<Switch> const& switches() const noexcept
    {
        return _switches;
    }

    /// @brief Return the track active at the given untrimmed source
    /// clock time, or nullptr (without error) outside the legal range.
    OTIO_API Track* active_child_at_time(
        RationalTime const& time,
        ErrorStatus*        error_status = nullptr) const;

    /// @brief Return the tracks selected by the switch segments covered
    /// by both @p search_range (untrimmed source clock) and this
    /// object's own trim, deduplicated in first-appearance order.
    std::vector<Retainer<Composable>> children_in_range(
        TimeRange const& search_range,
        ErrorStatus*     error_status = nullptr) const override;

    void clear_children() override;
    bool set_children(
        std::vector<Composable*> const& children,
        ErrorStatus*                    error_status = nullptr) override;
    bool insert_child(
        int          index,
        Composable*  child,
        ErrorStatus* error_status = nullptr) override;
    bool set_child(
        int          index,
        Composable*  child,
        ErrorStatus* error_status = nullptr) override;
    bool remove_child(int index, ErrorStatus* error_status = nullptr) override;

protected:
    virtual ~SwitchStack();

    std::string composition_kind() const override;

    bool read_from(Reader&) override;
    void write_to(Writer&) const override;

private:
    friend Track* flatten_stack(Stack*, ErrorStatus*);

    bool _validate(ErrorStatus* error_status) const;
    bool _check_track(Composable* child, ErrorStatus* error_status) const;
    bool _assign_switches(
        std::vector<Switch> const& new_switches,
        bool                       check_available_end,
        ErrorStatus*               error_status);
    bool _is_referenced(Composable const* child) const;
    void _renumber();
    Track* _flatten(ErrorStatus* error_status) const;

    std::vector<Switch> _switches;
    // The track identities the switch table is bound to; kept in sync
    // with _switches so indices can be renumbered after structural
    // edits without losing the binding.
    std::vector<Track*> _switch_refs;
};

}} // namespace opentimelineio::OPENTIMELINEIO_VERSION_NS
