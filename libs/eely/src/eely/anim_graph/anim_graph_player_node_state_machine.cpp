#include "eely/anim_graph/anim_graph_player_node_state_machine.h"

#include "eely/anim_graph/anim_graph_node_base.h"
#include "eely/anim_graph/anim_graph_player_context.h"
#include "eely/anim_graph/anim_graph_player_node_base.h"
#include "eely/anim_graph/anim_graph_player_node_pose_base.h"
#include "eely/anim_graph/anim_graph_player_node_state.h"
#include "eely/anim_graph/anim_graph_player_node_state_transition.h"
#include "eely/base/base_utils.h"

#include <algorithm>
#include <any>
#include <cmath>
#include <limits>
#include <stack>
#include <vector>

namespace eely::internal {
// Disable warning on purpose.
// This seems to be the easiest way to give access to the current state machine.
std::stack<anim_graph_player_node_state_machine*>
    anim_graph_player_node_state_machine::active_state_machines_stack;  // NOLINT

const anim_graph_player_node_state_machine* anim_graph_player_node_state_machine::get_current()
{
  EXPECTS(!active_state_machines_stack.empty());
  return active_state_machines_stack.top();
}

anim_graph_player_node_state_machine::anim_graph_player_node_state_machine(const int id)
    : anim_graph_player_node_pose_base{anim_graph_node_type::state_machine, id}
{
  // State machine's phase is always equal to current state's phase.
  set_phase_rules(phase_rules::copy);
}

void anim_graph_player_node_state_machine::update_duration(const anim_graph_player_context& context)
{
  anim_graph_player_node_pose_base::update_duration(context);

  anim_graph_player_node_state_machine::active_state_machines_stack.push(this);

  if (is_first_play(context)) {
    // Reset state when state machine becomes active for the first time.
    _current_node = _state_nodes[0];
  }

  // Ideally, we would like to report duration of a state machine
  // after all transitions have been checked and we calculated which state the machine is in.
  // However, when a state machine is running in a synchronized mode,
  // some transitions cannot be checked here fully (the ones that start at a specific phase).
  // This is because the phase will only be known when `compute` is called.
  //
  // We will still check all conditions here,
  // but in sync mode we will use previous phase instead of a new one.
  // We will reevaluate in `compute` to make sure that all up-to-date transitions do happen on
  // this frame, while reporting duration as precise as possible.
  //
  // Unfortunately, this means that synchronized state machines take more time to update
  // (since we check all conditions twice).

  const bool predict_phase{_current_node->get_type() == anim_graph_node_type::state_transition ||
                           !context.sync_enabled};

  if (predict_phase) {
    _current_node->update_duration(context);

    const float next_phase{_current_node->get_next_phase_unwrapped(context)};

    if (update_state(context, next_phase)) {
      // If we switched to another state, we must update duration of it as well
      _current_node->update_duration(context);
    }
  }
  else {
    update_state(context, get_phase());
    _current_node->update_duration(context);
  }

  // Update state machine's duration

  if (_current_node->get_type() == anim_graph_node_type::state_transition) {
    // When we're in a transition, state machine's duration must be the same as a destination node.
    // Transitions are not revealed to the outside world.

    auto* current_transition{
        polymorphic_downcast<anim_graph_player_node_state_transition*>(_current_node)};

    const anim_graph_player_node_state* current_destination{
        current_transition->get_current_destination_state_node()};

    set_duration_s(current_destination->get_duration_s());
  }
  else {
    set_duration_s(_current_node->get_duration_s());
  }

  update_phase_copy_source();

  anim_graph_player_node_state_machine::active_state_machines_stack.pop();
}

void anim_graph_player_node_state_machine::collect_descendants(
    std::vector<const anim_graph_player_node_base*>& out_descendants) const
{
  for (const anim_graph_player_node_state* node : _state_nodes) {
    EXPECTS(node != nullptr);

    out_descendants.push_back(node);
    node->collect_descendants(out_descendants);
  }
}

void anim_graph_player_node_state_machine::set_state_nodes(
    std::vector<anim_graph_player_node_state*> state_nodes)
{
  EXPECTS(!state_nodes.empty());
  EXPECTS(std::all_of(state_nodes.begin(), state_nodes.end(),
                      [](const auto* n) { return n != nullptr; }));

  _state_nodes = std::move(state_nodes);
}

const anim_graph_player_node_state*
anim_graph_player_node_state_machine::get_transition_source_candidate() const
{
  return _transition_source_candidate;
}

float anim_graph_player_node_state_machine::get_transition_source_candidate_phase() const
{
  return _transition_source_candidate_phase;
}

anim_graph_player_node_state* anim_graph_player_node_state_machine::get_transition_source() const
{
  return _transition_source;
}

void anim_graph_player_node_state_machine::compute_impl(const anim_graph_player_context& context,
                                                        std::any& out_result)
{
  anim_graph_player_node_pose_base::compute_impl(context, out_result);

  anim_graph_player_node_state_machine::active_state_machines_stack.push(this);

  if (context.sync_enabled) {
    // See comment in `update_duration` on why state is updated here as well for synced mode.
    // We can actually do that only if we're in a state that has breakpoints
    // (i.e. this state has transitions happening at specific phases).
    // Otherwise phase does not affect transitions from this state
    // And we already did check for these in `update_duration`.
    if (_current_node->get_type() == anim_graph_node_type::state) {
      const auto* current_state =
          polymorphic_downcast<anim_graph_player_node_state*>(_current_node);

      if (!current_state->get_breakpoints().empty()) {
        update_state(context, get_phase());
      }
    }
  }

  out_result = _current_node->compute(context);

  update_phase_copy_source();
  apply_next_phase(context);

  anim_graph_player_node_state_machine::active_state_machines_stack.pop();
}

bool anim_graph_player_node_state_machine::update_state(const anim_graph_player_context& context,
                                                        const float pending_phase)
{
  if (_current_node->get_type() == anim_graph_node_type::state) {
    // If we're not transitioning, check if we can start one

    // TODO: if we finish at a breakpoint, it would be great to correct `dt`.
    // E.g. if we had dt to go from 0.48 to 0.52 phase, and we have a breakpoint at 0.5
    // at which we start a transition, only update transition for `dt` -
    // `dt_used_to_move_from_0.48_to_0.5`.

    auto* current_state{polymorphic_downcast<anim_graph_player_node_state*>(_current_node)};
    const auto& transitions{current_state->get_out_transitions()};

    _transition_source_candidate = current_state;

    // First check all breakpoints before current phase

    for (const float breakpoint : current_state->get_breakpoints()) {
      if (breakpoint >= pending_phase) {
        break;
      }

      _transition_source_candidate_phase = breakpoint;

      for (anim_graph_player_node_state_transition* transition : transitions) {
        if (!transition->conditions_are_satisfied(context)) {
          continue;
        }

        _transition_source = current_state;
        _current_node = transition;
        return true;
      }
    }

    // Then finally a pending phase check

    _transition_source_candidate_phase = pending_phase;

    for (anim_graph_player_node_state_transition* transition : transitions) {
      if (!transition->conditions_are_satisfied(context)) {
        continue;
      }

      _transition_source = current_state;
      _current_node = transition;
      return true;
    }
  }
  else {
    // If we're in a transition, check if it's finished and we can switch to destination state

    auto* current_transition{
        polymorphic_downcast<anim_graph_player_node_state_transition*>(_current_node)};
    if (current_transition->is_finished(pending_phase)) {
      _current_node = current_transition->get_current_destination_state_node();
      return true;
    }
  }

  return false;
}

void anim_graph_player_node_state_machine::update_phase_copy_source()
{
  if (_current_node->get_type() == anim_graph_node_type::state_transition) {
    auto* current_transition{
        polymorphic_downcast<anim_graph_player_node_state_transition*>(_current_node)};
    set_phase_copy_source(current_transition->get_current_destination_state_node());
  }
  else {
    set_phase_copy_source(_current_node);
  }
}

bool anim_graph_player_node_state_machine::select_transition_at_phase(
    const anim_graph_player_context& context,
    anim_graph_player_node_state* state,
    const float candidate_phase)
{
  EXPECTS(state != nullptr);

  _transition_source_candidate = state;
  _transition_source_candidate_phase = candidate_phase;

  // Edges are tested in the original array order; the first one whose
  // conditions are satisfied at this moment wins.
  for (anim_graph_player_node_state_transition* transition : state->get_out_transitions()) {
    EXPECTS(transition != nullptr);

    if (!transition->conditions_are_satisfied(context)) {
      continue;
    }

    _transition_source = state;
    _current_node = transition;

    // The source pose is the state's pose at the event phase and is frozen
    // by the transition. The destination action restarts from phase zero.
    transition->begin_event_forward(state, candidate_phase);
    transition->get_current_destination_state_node()->reset_phase_clock();

    return true;
  }

  return false;
}

void anim_graph_player_node_state_machine::run_clock_segment(
    const anim_graph_player_context& context,
    const float segment_dt_s,
    skeleton_pose& out_pose)
{
  EXPECTS(std::isfinite(segment_dt_s) && segment_dt_s >= 0.0F);

  anim_graph_player_context segment_context{context};
  segment_context.dt_s = segment_dt_s;
  segment_context.event_clock = true;

  // Refresh duration data for the active node with this segment context.
  _current_node->update_duration(segment_context);

  // Compute the segment's job graph and execute it immediately.
  // Flushing per segment is what makes save/restore jobs run on the pose
  // of the exact event and keeps reused mutable job objects from being
  // referenced several times by one deferred queue.
  (void)_current_node->compute(segment_context);

  context.job_queue.execute(out_pose);
}

bool anim_graph_player_node_state_machine::find_next_breakpoint(
    const anim_graph_player_node_state* state,
    float& out_phase,
    float& out_time_s) const
{
  const std::vector<float>& breakpoints{state->get_breakpoints()};
  if (breakpoints.empty()) {
    return false;
  }

  const float current_phase{state->get_phase()};
  const float duration_s{state->get_duration_s()};
  EXPECTS(duration_s > 0.0F);

  // Breakpoints are normalized phases in [0, 1] and recur once per clip
  // loop. Find the smallest occurrence strictly ahead of the current phase.
  constexpr float phase_ahead_epsilon{1.0e-7F};
  float best_target{std::numeric_limits<float>::infinity()};
  float best_breakpoint{0.0F};

  for (const float breakpoint : breakpoints) {
    const float target{
        (breakpoint > current_phase + phase_ahead_epsilon) ? breakpoint : breakpoint + 1.0F};

    if (target < best_target) {
      best_target = target;
      best_breakpoint = breakpoint;
    }
  }

  out_phase = best_breakpoint;
  out_time_s = (best_target - current_phase) * duration_s;

  return true;
}

void anim_graph_player_node_state_machine::advance_event_clock(
    const anim_graph_player_context& context,
    const float dt_s,
    skeleton_pose& out_pose)
{
  EXPECTS(std::isfinite(dt_s) && dt_s >= 0.0F);

  // Condition nodes and transition nodes query the current state machine
  // through this stack while the clock is running.
  active_state_machines_stack.push(this);

  struct stack_guard final {
    ~stack_guard() { anim_graph_player_node_state_machine::active_state_machines_stack.pop(); }
  } stack_guard;

  // If the legacy first-play initialization left the machine inside a
  // transition, adopt that transition into the event-clock lifecycle.
  if (_current_node->get_type() == anim_graph_node_type::state_transition) {
    auto* current_transition{
        polymorphic_downcast<anim_graph_player_node_state_transition*>(_current_node)};

    if (!current_transition->event_lifecycle_active()) {
      anim_graph_player_node_state* source{
          _transition_source != nullptr ? _transition_source : _state_nodes.front()};

      current_transition->begin_event_forward(source, _transition_source_candidate_phase);
      current_transition->get_current_destination_state_node()->reset_phase_clock();
    }
  }

  float remaining_s{dt_s};

  // Each iteration consumes a positive-length state interval or one
  // transition segment. Zero-length segments only happen at exact event
  // boundaries / dt == 0, and zero-duration edges are guaranteed not to
  // form cycles, so the loop always makes progress in consumed time.
  constexpr int max_segments_per_play{100000};
  int segment_count{0};

  while (true) {
    EXPECTS(++segment_count <= max_segments_per_play);

    if (_current_node->get_type() == anim_graph_node_type::state) {
      auto* current_state{polymorphic_downcast<anim_graph_player_node_state*>(_current_node)};

      // Opening check at the current phase. This runs at the start of every
      // play call and immediately after a transition lands in a state:
      // conditions already satisfied at the current phase (including
      // breakpoints the destination crossed while transitioning) start a
      // transition on the current pose, without jumping back to a past
      // breakpoint to capture the source.
      if (select_transition_at_phase(context, current_state, current_state->get_phase())) {
        continue;
      }

      float breakpoint_phase{0.0F};
      float time_to_breakpoint_s{0.0F};
      const bool has_breakpoint{
          find_next_breakpoint(current_state, breakpoint_phase, time_to_breakpoint_s)};

      float segment_dt_s;
      bool reaches_breakpoint{false};

      if (!has_breakpoint) {
        segment_dt_s = remaining_s;
      }
      else if (time_to_breakpoint_s <= remaining_s) {
        // The interval reaches the breakpoint within this call: split the
        // dt exactly at the event moment.
        segment_dt_s = time_to_breakpoint_s;
        reaches_breakpoint = true;
      }
      else {
        segment_dt_s = remaining_s;
      }

      run_clock_segment(context, segment_dt_s, out_pose);
      remaining_s = std::max(0.0F, remaining_s - segment_dt_s);

      if (reaches_breakpoint) {
        // Trigger at the real breakpoint moment; simultaneously satisfied
        // outgoing edges were already selected in array order inside
        // `select_transition_at_phase`.
        if (select_transition_at_phase(context, current_state, breakpoint_phase)) {
          continue;
        }
      }

      if (remaining_s <= 0.0F) {
        break;
      }
    }
    else {
      auto* current_transition{
          polymorphic_downcast<anim_graph_player_node_state_transition*>(_current_node)};

      const float transition_phase{current_transition->get_phase()};
      const float transition_duration_s{current_transition->get_duration_s()};

      const float time_left_s{transition_duration_s > 0.0F
                                   ? std::max(0.0F, (1.0F - transition_phase) * transition_duration_s)
                                   : 0.0F};

      const bool transition_completes{transition_duration_s <= 0.0F || time_left_s <= remaining_s};
      const float segment_dt_s{
          transition_duration_s <= 0.0F ? 0.0F : std::min(remaining_s, time_left_s)};

      run_clock_segment(context, segment_dt_s, out_pose);
      remaining_s = std::max(0.0F, remaining_s - segment_dt_s);

      if (transition_completes) {
        // Transition finished: the destination keeps the phase/time it
        // accumulated while playing as the blend destination. Move to it
        // and let the loop check its outgoing edges immediately.
        current_transition->set_phase(1.0F);
        _current_node = current_transition->get_current_destination_state_node();
        continue;
      }

      // Call budget exhausted somewhere inside the transition; its phase
      // and the frozen source slot persist for the next play call.
      break;
    }
  }
}
}  // namespace eely::internal