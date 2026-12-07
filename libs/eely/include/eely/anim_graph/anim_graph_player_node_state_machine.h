#pragma once

#include "eely/anim_graph/anim_graph_player_context.h"
#include "eely/anim_graph/anim_graph_player_node_base.h"
#include "eely/anim_graph/anim_graph_player_node_pose_base.h"
#include "eely/anim_graph/anim_graph_player_node_state.h"
#include "eely/skeleton/skeleton_pose.h"

#include <any>
#include <stack>
#include <vector>

namespace eely::internal {
// Runtime version of `anim_graph_node_state_machine`.
class anim_graph_player_node_state_machine final : public anim_graph_player_node_pose_base {
public:
  // Return currently running state machine.
  // Can be used by children nodes during their updates
  // to query information about current states etc.
  static const anim_graph_player_node_state_machine* get_current();

  // Construct empty node.
  // Data must be filled via setters instead of ctor params,
  // because of the possible circular dependencies in a graph.
  explicit anim_graph_player_node_state_machine(int id);

  void update_duration(const anim_graph_player_context& context) override;

  void collect_descendants(
      std::vector<const anim_graph_player_node_base*>& out_descendants) const override;

  // Set list of state nodes.
  void set_state_nodes(std::vector<anim_graph_player_node_state*> state_nodes);

  // Return state which is currently being tested as a transition source.
  [[nodiscard]] const anim_graph_player_node_state* get_transition_source_candidate() const;

  // Return phase of a current candidate state that is being tested as a transition source.
  [[nodiscard]] float get_transition_source_candidate_phase() const;

  // Return state from which a transition is happening right now.
  // This is needed because there can be multiple sources for a transition.
  [[nodiscard]] anim_graph_player_node_state* get_transition_source() const;

  // Advance the state machine through one `play` call using the event clock:
  // the remaining dt is split into exact segments at phase breakpoints and
  // transition boundaries; every segment is computed and its job queue is
  // executed immediately so that frozen poses are captured at the right
  // event and reused mutable jobs are never queued twice.
  // Supported scope: forward playback, non-reversible transitions,
  // finite non-negative dt, parameters fixed for the call.
  void advance_event_clock(const anim_graph_player_context& context, float dt_s,
                           skeleton_pose& out_pose);

protected:
  void compute_impl(const anim_graph_player_context& context, std::any& out_result) override;

private:
  // Update current state: start new transitions, handle finished ones etc.
  // Return `true` if state has changed.
  bool update_state(const anim_graph_player_context& context, float pending_phase);

  void update_phase_copy_source();

  // Evaluate outgoing transitions of `state` in original array order with
  // the candidate phase set to `candidate_phase`; start the first one whose
  // conditions are satisfied. Return `true` if a transition was started.
  bool select_transition_at_phase(const anim_graph_player_context& context,
                                  anim_graph_player_node_state* state, float candidate_phase);

  // Run one clock segment: give the active node the exact segment dt,
  // compute its jobs and execute the queue into `out_pose`.
  void run_clock_segment(const anim_graph_player_context& context, float segment_dt_s,
                         skeleton_pose& out_pose);

  // Find the next breakpoint occurrence strictly ahead of `state`'s current
  // phase and return the normalized breakpoint phase and the seconds needed
  // to reach it. Return `false` if the state has no breakpoints.
  bool find_next_breakpoint(const anim_graph_player_node_state* state, float& out_phase,
                            float& out_time_s) const;

  // Contains pointer to a state machine being updated.
  // Stack is needed because state machines can be nested.
  //
  // Disable warning on purpose.
  // This seems to be the easiest way to give access to the current state machine.
  // NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
  static std::stack<anim_graph_player_node_state_machine*> active_state_machines_stack;

  std::vector<anim_graph_player_node_state*> _state_nodes;

  anim_graph_player_node_pose_base* _current_node{nullptr};
  const anim_graph_player_node_state* _transition_source_candidate{nullptr};
  float _transition_source_candidate_phase{0.0F};
  anim_graph_player_node_state* _transition_source{nullptr};
};
}  // namespace eely::internal