#include "eely/anim_graph/anim_graph_player_node_state_machine.h"

#include "eely/anim_graph/anim_graph_node_base.h"
#include "eely/anim_graph/anim_graph_player_context.h"
#include "eely/anim_graph/anim_graph_player_node_base.h"
#include "eely/anim_graph/anim_graph_player_node_pose_base.h"
#include "eely/anim_graph/anim_graph_player_node_state.h"
#include "eely/anim_graph/anim_graph_player_node_state_transition.h"
#include "eely/base/base_utils.h"
#include "eely/job/job_queue.h"
#include "eely/job/job_restore.h"

#include <algorithm>
#include <any>
#include <cmath>
#include <stack>
#include <vector>

namespace eely::internal {
// Disable warning on purpose.
// This seems to be the easiest way to give access to the current state machine.
std::stack<anim_graph_player_node_state_machine*>
    anim_graph_player_node_state_machine::active_state_machines_stack;  // NOLINT

// Snap value used when splitting one play into event segments.
// It removes floating point remainders that do not change any pose visibly.
static constexpr float event_time_snap_s{1.0e-7F};

// Safety limit on how many events a single event-driven play may process.
static constexpr int event_driven_max_iterations{100000};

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

  if (context.event_driven) {
    // Event-driven mode resolves all transitions itself in `compute_event_driven`.
    // Here we only make sure durations of the currently active node are up to date.
    if (_current_node->get_type() == anim_graph_node_type::state_transition) {
      auto* current_transition{
          polymorphic_downcast<anim_graph_player_node_state_transition*>(_current_node)};
      current_transition->get_current_destination_state_node()->update_duration(context);
      set_duration_s(
          current_transition->get_current_destination_state_node()->get_duration_s());
    }
    else {
      _current_node->update_duration(context);
      set_duration_s(_current_node->get_duration_s());
    }

    update_phase_copy_source();
    anim_graph_player_node_state_machine::active_state_machines_stack.pop();
    return;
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

  if (context.event_driven) {
    out_result = compute_event_driven(context);
    update_phase_copy_source();
    apply_next_phase(context);
    anim_graph_player_node_state_machine::active_state_machines_stack.pop();
    return;
  }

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

void anim_graph_player_node_state_machine::prepare_condition_check(
    anim_graph_player_node_state* const candidate_state,
    const float candidate_phase)
{
  _transition_source_candidate = candidate_state;
  _transition_source_candidate_phase = candidate_phase;
}

gsl::index anim_graph_player_node_state_machine::restore_segment_pose(
    const anim_graph_player_context& context)
{
  _segment_restore_job.set_saved_pose_index(context.event_driven_pose_slot);
  return context.job_queue.add_job(_segment_restore_job);
}

void anim_graph_player_node_state_machine::play_state_segment(
    anim_graph_player_node_state* const state,
    float& dt_s,
    const anim_graph_player_context& context,
    gsl::index& out_segment_job,
    anim_graph_player_node_state_transition*& out_started_transition)
{
  out_started_transition = nullptr;

  job_queue& job_queue{context.job_queue};
  const auto& transitions{state->get_out_transitions()};

  anim_graph_player_context segment_context{context};

  // Conditions are first checked against the phase at which this call starts.
  // A condition that becomes satisfied here starts a transition on the current pose.
  prepare_condition_check(state, state->get_phase());

  for (anim_graph_player_node_state_transition* transition : transitions) {
    if (!transition->conditions_are_satisfied(context)) {
      continue;
    }

    // Freeze the source state's pose at the current, already reached phase.
    segment_context.dt_s = 0.0F;
    const gsl::index source_job{
        std::any_cast<gsl::index>(state->compute(segment_context))};
    const gsl::index frozen_pose_slot{transition->begin_event_driven(state, job_queue)};
    job_queue.flush(source_job, frozen_pose_slot);

    out_started_transition = transition;
    return;
  }

  if (dt_s == 0.0F) {
    // Zero delta does not advance time.
    segment_context.dt_s = 0.0F;
    out_segment_job = std::any_cast<gsl::index>(state->compute(segment_context));
    return;
  }

  const float state_duration_s{state->get_duration_s()};
  const float current_phase{state->get_phase()};
  const float end_phase_unwrapped{
      state_duration_s == 0.0F ? current_phase + 1.0F
                               : current_phase + dt_s / state_duration_s};

  // Collect all breakpoints reached within this segment, in unwrapped time order.
  // Breakpoints at or before the current phase belong to the past and are skipped:
  // they can only be reached again on the next loop iteration.
  struct breakpoint_candidate final {
    float phase_unwrapped;
    float phase;
  };

  std::vector<breakpoint_candidate> candidates;
  for (const float breakpoint : state->get_breakpoints()) {
    float phase_unwrapped{breakpoint};
    if (phase_unwrapped <= current_phase) {
      phase_unwrapped += 1.0F;
    }

    if (phase_unwrapped <= end_phase_unwrapped) {
      candidates.push_back({.phase_unwrapped = phase_unwrapped, .phase = breakpoint});
    }
  }

  std::sort(candidates.begin(), candidates.end(),
            [](const breakpoint_candidate& lhs, const breakpoint_candidate& rhs) {
              return lhs.phase_unwrapped < rhs.phase_unwrapped;
            });

  for (const breakpoint_candidate& candidate : candidates) {
    prepare_condition_check(state, candidate.phase);

    for (anim_graph_player_node_state_transition* transition : transitions) {
      if (!transition->conditions_are_satisfied(context)) {
        continue;
      }

      // The breakpoint is reached at this exact moment:
      // move the state only up to it and freeze its pose there.
      const float dt_to_event_s{
          (candidate.phase_unwrapped - current_phase) * state_duration_s};

      segment_context.dt_s = dt_to_event_s;
      const gsl::index source_job{
          std::any_cast<gsl::index>(state->compute(segment_context))};
      const gsl::index frozen_pose_slot{transition->begin_event_driven(state, job_queue)};
      job_queue.flush(source_job, frozen_pose_slot);

      out_started_transition = transition;

      dt_s -= dt_to_event_s;
      if (dt_s < event_time_snap_s) {
        dt_s = 0.0F;
      }
      return;
    }
  }

  // No transition was triggered: consume the whole segment's time in this state.
  segment_context.dt_s = dt_s;
  out_segment_job = std::any_cast<gsl::index>(state->compute(segment_context));
  dt_s = 0.0F;
}

void anim_graph_player_node_state_machine::play_transition_segment(
    anim_graph_player_node_state_transition* const transition,
    float& dt_s,
    const anim_graph_player_context& context,
    gsl::index& out_segment_job,
    anim_graph_player_node_state*& out_finished_destination)
{
  out_finished_destination = nullptr;

  const float transition_duration_s{transition->get_duration_s()};
  const float remaining_transition_s{transition_duration_s - transition->get_elapsed_s()};

  float segment_dt_s;
  bool finishes{false};

  if (transition_duration_s == 0.0F) {
    // Zero duration transition is a hard cut.
    segment_dt_s = 0.0F;
    finishes = true;
  }
  else if (dt_s >= remaining_transition_s - event_time_snap_s) {
    segment_dt_s = std::max(remaining_transition_s, 0.0F);
    finishes = true;
  }
  else {
    segment_dt_s = dt_s;
  }

  out_segment_job = transition->compute_event_driven_segment(context, segment_dt_s);

  dt_s -= segment_dt_s;
  if (dt_s < event_time_snap_s) {
    dt_s = 0.0F;
  }

  if (finishes) {
    out_finished_destination = transition->get_current_destination_state_node();
  }
}

gsl::index anim_graph_player_node_state_machine::compute_event_driven(
    const anim_graph_player_context& context)
{
  EXPECTS(_current_node != nullptr);
  EXPECTS(context.event_driven_pose_slot >= 0);

  job_queue& job_queue{context.job_queue};
  float remaining_dt_s{context.dt_s};

  int iterations{0};

  while (true) {
    EXPECTS(iterations < event_driven_max_iterations);
    ++iterations;

    if (_current_node->get_type() == anim_graph_node_type::state) {
      auto* state{polymorphic_downcast<anim_graph_player_node_state*>(_current_node)};
      gsl::index segment_job{-1};
      anim_graph_player_node_state_transition* started_transition{nullptr};

      play_state_segment(state, remaining_dt_s, context, segment_job, started_transition);

      if (started_transition != nullptr) {
        // The source pose was already flushed into the transition's frozen-pose slot.
        _transition_source = state;
        _current_node = started_transition;
        continue;
      }

      job_queue.flush(segment_job, context.event_driven_pose_slot);
      break;
    }

    auto* transition{
        polymorphic_downcast<anim_graph_player_node_state_transition*>(_current_node)};
    gsl::index segment_job{-1};
    anim_graph_player_node_state* finished_destination{nullptr};

    play_transition_segment(transition, remaining_dt_s, context, segment_job,
                            finished_destination);
    job_queue.flush(segment_job, context.event_driven_pose_slot);

    if (finished_destination != nullptr) {
      // The destination keeps the time it has already accumulated,
      // and its out edges are checked immediately with the remaining delta.
      _current_node = finished_destination;
      continue;
    }

    // The transition is still in progress and consumed all remaining time.
    break;
  }

  return restore_segment_pose(context);
}
}  // namespace eely::internal
