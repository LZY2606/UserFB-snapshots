#pragma once

#include "eely/anim_graph/anim_graph_player_context.h"
#include "eely/anim_graph/anim_graph_player_node_base.h"
#include "eely/anim_graph/anim_graph_player_node_pose_base.h"
#include "eely/anim_graph/anim_graph_player_node_state.h"
#include "eely/job/job_restore.h"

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

protected:
  void compute_impl(const anim_graph_player_context& context, std::any& out_result) override;

private:
  // Update current state: start new transitions, handle finished ones etc.
  // Return `true` if state has changed.
  bool update_state(const anim_graph_player_context& context, float pending_phase);

  void update_phase_copy_source();

  // Evaluate one graph play in the event-driven mode.
  // Time is consumed segment by segment across states and transitions,
  // and the job queue is flushed after every segment,
  // so poses are saved and restored at the exact event times.
  gsl::index compute_event_driven(const anim_graph_player_context& context);

  // Play a single state until either `dt_s` is consumed or one of its breakpoints
  // is reached. On return `dt_s` holds the time that was not consumed,
  // and `out_segment_job` is the index of the job producing the segment's final pose.
  // If a breakpoint transition was triggered, `out_started_transition` is set to it.
  void play_state_segment(anim_graph_player_node_state* state,
                          float& dt_s,
                          const anim_graph_player_context& context,
                          gsl::index& out_segment_job,
                          anim_graph_player_node_state_transition*& out_started_transition);

  // Play a transition until either `dt_s` is consumed or the transition finishes.
  // On return `dt_s` holds the time that was not consumed,
  // and `out_segment_job` is the index of the job producing the segment's final pose.
  // If the transition finished, `out_finished_destination` is set to its destination state.
  void play_transition_segment(
      anim_graph_player_node_state_transition* transition,
      float& dt_s,
      const anim_graph_player_context& context,
      gsl::index& out_segment_job,
      anim_graph_player_node_state*& out_finished_destination);

  // Restore the pose kept in the protected slot as this segment's output.
  gsl::index restore_segment_pose(const anim_graph_player_context& context);

  // Set transition source/candidate data used by condition nodes during this check.
  void prepare_condition_check(anim_graph_player_node_state* candidate_state,
                               float candidate_phase);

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

  // Reusable jobs for flushing/restoring segment poses within one event-driven play.
  job_restore _segment_restore_job;
};
}  // namespace eely::internal
