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

  // `True` when the graph is driven by the state machine's event clock:
  // the player splits a play call into exact segments at phase breakpoints
  // and transition boundaries and drives every segment with its own dt.
  // In this mode a node that is played for the first time still consumes
  // the segment dt from phase zero, instead of being pinned to phase zero.
  // The legacy one-shot update (including the very first initialization
  // play and graphs whose root is not a state machine) leaves this false.
  bool event_clock = false;
};
}  // namespace eely::internal