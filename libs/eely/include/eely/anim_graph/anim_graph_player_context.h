#pragma once

#include "eely/job/job_queue.h"
#include "eely/params/params.h"

#include <optional>

namespace eely::internal {
// Context for animation graph update.
struct anim_graph_player_context final {
  // Queue to feed jobs into by pose nodes.
  job_queue& job_queue;

  // External parameters that control the graph.
  const params& params;

  // Index of a graph play.
  // Incremented every time a graph is computed.
  int play_counter{0};

  // Time passed since last update.
  float dt_s{0.0F};

  // `True` = node that received this context is in a sync mode,
  // i.e. its phase is given by its parent node.
  // Used to synchronize animations based on their normalized phase.
  // This is a separate flag from `sync_phase` because there are cases
  // when we don't know exact phase yet but we do know that it will be synced,
  // e.g. in `update_duration` method of a pose node.
  bool sync_enabled = false;

  // Phase given by a parent node to be used in sync mode.
  std::optional<float> sync_phase;

  // `True` while a state machine consumes a play in its event-driven mode.
  // In this mode time is advanced segment by segment (up to every transition event),
  // phases are accumulated from the segment's delta time instead of being reset
  // on a node's first play, and the state machine flushes the job queue between segments.
  bool event_driven = false;

  // Saved-pose slot in which a state machine keeps the pose of the segment
  // that was processed most recently. Valid only when `event_driven` is `true`.
  gsl::index event_driven_pose_slot{-1};
};
}  // namespace eely::internal
