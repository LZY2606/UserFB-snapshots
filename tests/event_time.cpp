// Event-clock tests for the asynchronous-free state machine path.
//
// These cases are registered with the tiny C harness in task_support/driver.c:
// the file intentionally defines no `main` and uses TASK_CHECK for asserts.
// Three groups are registered:
//   boundaries - exact event boundaries and the original 0.5/5.3 reproduction
//   chains     - multi-transition chains, passed breakpoints, hard cuts, cycles
//   pipeline   - delayed parameters, rotation-rich blend/sum poses, sync path,
//                and independent players sharing one cooked project

#include "task_support/check.h"
#include "task_support/scenario.h"

#include <eely/anim_graph/anim_graph_node_and.h>
#include <eely/anim_graph/anim_graph_node_blend.h>
#include <eely/anim_graph/anim_graph_node_clip.h>
#include <eely/anim_graph/anim_graph_node_param.h>
#include <eely/anim_graph/anim_graph_node_param_comparison.h>
#include <eely/anim_graph/anim_graph_node_state.h>
#include <eely/anim_graph/anim_graph_node_state_condition.h>
#include <eely/anim_graph/anim_graph_node_state_machine.h>
#include <eely/anim_graph/anim_graph_node_state_transition.h>
#include <eely/anim_graph/anim_graph_node_sum.h>
#include <eely/anim_graph/anim_graph_player.h>
#include <eely/base/assert.h>
#include <eely/clip/clip_uncooked.h>
#include <eely/math/quaternion.h>
#include <eely/math/transform.h>
#include <eely/project/axis_system.h>
#include <eely/project/measurement_unit.h>
#include <eely/project/project.h>
#include <eely/project/project_uncooked.h>
#include <eely/skeleton/skeleton_pose.h>
#include <eely/skeleton/skeleton_uncooked.h>

#include <gsl/util>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace evt {

using namespace eely;

// Chunked-vs-one-shot agreement required by the task.
constexpr float kClockEps{1.0e-4F};
// Analytic numeric checks against quantized fixed clips.
constexpr float kAnalyticEps{2.0e-3F};

bool nearly(const float a, const float b, const float eps = kClockEps)
{
  return std::fabs(a - b) <= eps;
}

float quat_component_diff(const quaternion& a, const quaternion& b)
{
  const float same_sign{std::max({std::fabs(a.x - b.x), std::fabs(a.y - b.y),
                                  std::fabs(a.z - b.z), std::fabs(a.w - b.w)})};
  const float flipped_sign{std::max({std::fabs(a.x + b.x), std::fabs(a.y + b.y),
                                    std::fabs(a.z + b.z), std::fabs(a.w + b.w)})};
  return std::min(same_sign, flipped_sign);
}

float transform_max_diff(const transform& a, const transform& b)
{
  return std::max({std::fabs(a.translation.x - b.translation.x),
                   std::fabs(a.translation.y - b.translation.y),
                   std::fabs(a.translation.z - b.translation.z),
                   quat_component_diff(a.rotation, b.rotation),
                   std::fabs(a.scale.x - b.scale.x), std::fabs(a.scale.y - b.scale.y),
                   std::fabs(a.scale.z - b.scale.z)});
}

// Full local (joint-space) and object-space snapshot of a pose.
struct pose_snapshot final {
  std::vector<transform> local;
  std::vector<transform> object;

  explicit pose_snapshot(const skeleton_pose& pose)
  {
    const gsl::index count{pose.get_joints_count()};
    local.resize(static_cast<size_t>(count));
    object.resize(static_cast<size_t>(count));
    for (gsl::index i{0}; i < count; ++i) {
      local[static_cast<size_t>(i)] = pose.get_transform_joint_space(i);
      object[static_cast<size_t>(i)] = pose.get_transform_object_space(i);
    }
  }

  float max_local_diff(const pose_snapshot& other) const
  {
    float result{0.0F};
    for (size_t i{0}; i < local.size(); ++i) {
      result = std::max(result, transform_max_diff(local[i], other.local[i]));
    }
    return result;
  }

  float max_object_diff(const pose_snapshot& other) const
  {
    float result{0.0F};
    for (size_t i{0}; i < object.size(); ++i) {
      result = std::max(result, transform_max_diff(object[i], other.object[i]));
    }
    return result;
  }
};

project cook_project(const std::function<void(project_uncooked&)>& build)
{
  project_uncooked uncooked{measurement_unit::meters, axis_system::y_up_x_right_z_forward};
  build(uncooked);

  std::vector<std::byte> buffer(16u * 1024u * 1024u);
  std::span<std::byte> bytes{buffer};
  project::cook(uncooked, bytes);
  return project{bytes};
}

void add_rig(project_uncooked& uncooked, const std::string& id)
{
  auto& skeleton{uncooked.add_resource<skeleton_uncooked>(id)};
  skeleton.get_joints() = {
      skeleton_uncooked::joint{.id = "root",
                               .parent_index = std::nullopt,
                               .rest_pose_transform = transform{}},
      skeleton_uncooked::joint{.id = "child",
                               .parent_index = 0,
                               .rest_pose_transform = transform{.translation = float3{0.0F, 1.0F, 0.0F}}},
      skeleton_uncooked::joint{.id = "tip",
                               .parent_index = 1,
                               .rest_pose_transform = transform{.translation = float3{0.0F, 0.0F, 1.0F}}},
  };
}

// One one-second clip per state with optional non-commuting rotations:
// root rotates about Y while child rotates about X, so parent/child
// composition order is observable in object space.
struct clip_spec final {
  std::string id;
  float x_start{0.0F};
  float x_end{1.0F};
  float root_yaw_end_rad{0.0F};
  float child_pitch_end_rad{0.0F};
};

void add_rotation_clip(project_uncooked& uncooked, const std::string& skeleton_id,
                       const clip_spec& spec)
{
  auto& clip{uncooked.add_resource<clip_uncooked>(spec.id)};
  clip.set_target_skeleton_id(skeleton_id);
  clip.set_compression_scheme(clip_compression_scheme::fixed);

  const quaternion root_rotation_end{quaternion_from_axis_angle(0.0F, 1.0F, 0.0F,
                                                                spec.root_yaw_end_rad)};
  const quaternion child_rotation_end{quaternion_from_axis_angle(1.0F, 0.0F, 0.0F,
                                                                spec.child_pitch_end_rad)};
  const quaternion identity{0.0F, 0.0F, 0.0F, 1.0F};

  clip.set_tracks({
      clip_uncooked_track{
          .joint_id = "root",
          .keys = {
              {0.0F, clip_uncooked_key{.translation = float3{spec.x_start, 0.0F, 0.0F},
                                        .rotation = identity}},
              {1.0F, clip_uncooked_key{.translation = float3{spec.x_end, 0.0F, 0.0F},
                                       .rotation = root_rotation_end}},
          }},
      clip_uncooked_track{
          .joint_id = "child",
          .keys = {
              {0.0F, clip_uncooked_key{.translation = float3{0.0F, 1.0F, 0.0F},
                                        .rotation = identity}},
              {1.0F, clip_uncooked_key{.translation = float3{0.0F, 1.0F, 0.0F},
                                       .rotation = child_rotation_end}},
          }},
  });
}

struct transition_spec final {
  int from{0};
  int to{1};
  std::optional<float> phase;
  float duration_s{0.2F};
  std::optional<std::pair<std::string, float>> param_equal;
};

struct chain_spec final {
  std::string graph_id{"graph"};
  std::string skeleton_id{"rig"};
  std::vector<clip_spec> clips;
  std::vector<transition_spec> transitions;
};

// Build a linear/arbitrary chain of clip-backed states with frozen-fade
// transitions. Every transition is non-reversible as in the supported scope.
project build_chain_project(const chain_spec& spec)
{
  return cook_project([&](project_uncooked& uncooked) {
    add_rig(uncooked, spec.skeleton_id);

    for (const clip_spec& clip : spec.clips) {
      add_rotation_clip(uncooked, spec.skeleton_id, clip);
    }

    auto& graph{uncooked.add_resource<anim_graph_uncooked>(spec.graph_id)};
    graph.set_skeleton_id(spec.skeleton_id);

    std::vector<anim_graph_node_state*> state_nodes;
    state_nodes.reserve(spec.clips.size());

    for (size_t i{0}; i < spec.clips.size(); ++i) {
      auto& clip_node{graph.add_node<anim_graph_node_clip>()};
      clip_node.set_clip_id(spec.clips[i].id);

      auto& state_node{graph.add_node<anim_graph_node_state>()};
      state_node.set_name("state_" + std::to_string(i));
      state_node.set_pose_node(clip_node.get_id());
      state_nodes.push_back(&state_node);
    }

    for (const transition_spec& transition : spec.transitions) {
      std::optional<int> condition_id;

      if (transition.phase.has_value() && transition.param_equal.has_value()) {
        auto& phase_condition{graph.add_node<anim_graph_node_state_condition>()};
        phase_condition.set_phase(transition.phase.value());

        auto& param_condition{graph.add_node<anim_graph_node_param_comparison>()};
        param_condition.set_param_id(transition.param_equal->first);
        param_condition.set_value(param_value{transition.param_equal->second});
        param_condition.set_op(anim_graph_node_param_comparison::op::equal);

        auto& and_condition{graph.add_node<anim_graph_node_and>()};
        and_condition.get_children_nodes() = {phase_condition.get_id(), param_condition.get_id()};
        condition_id = and_condition.get_id();
      }
      else if (transition.phase.has_value()) {
        auto& phase_condition{graph.add_node<anim_graph_node_state_condition>()};
        phase_condition.set_phase(transition.phase.value());
        condition_id = phase_condition.get_id();
      }
      else if (transition.param_equal.has_value()) {
        auto& param_condition{graph.add_node<anim_graph_node_param_comparison>()};
        param_condition.set_param_id(transition.param_equal->first);
        param_condition.set_value(param_value{transition.param_equal->second});
        param_condition.set_op(anim_graph_node_param_comparison::op::equal);
        condition_id = param_condition.get_id();
      }

      auto& transition_node{graph.add_node<anim_graph_node_state_transition>()};
      transition_node.set_condition_node(condition_id);
      transition_node.set_destination_state_node(state_nodes[static_cast<size_t>(transition.to)]
                                                     ->get_id());
      transition_node.set_duration_s(transition.duration_s);
      transition_node.set_reversible(false);

      state_nodes[static_cast<size_t>(transition.from)]->get_out_transition_nodes().push_back(
          transition_node.get_id());
    }

    auto& state_machine{graph.add_node<anim_graph_node_state_machine>()};
    std::vector<int> state_ids;
    state_ids.reserve(state_nodes.size());
    for (const anim_graph_node_state* state : state_nodes) {
      state_ids.push_back(state->get_id());
    }
    state_machine.get_state_nodes() = std::move(state_ids);
    graph.set_root_node_id(state_machine.get_id());
  });
}

struct player_fixture final {
  std::unique_ptr<anim_graph_player> player;
  std::unique_ptr<skeleton_pose> pose;
  params parameters;

  player_fixture(const project& cooked_project, std::string graph_id = "graph",
                 std::string skeleton_id = "rig",
                 std::function<void(params&)> configure_parameters = {})
  {
    const auto* graph_resource{cooked_project.get_resource<anim_graph>(graph_id)};
    const auto* skeleton_resource{cooked_project.get_resource<skeleton>(skeleton_id)};
    EXPECTS(graph_resource != nullptr);
    EXPECTS(skeleton_resource != nullptr);

    player = std::make_unique<anim_graph_player>(*graph_resource);
    pose = std::make_unique<skeleton_pose>(*skeleton_resource);

    // Parameters that graph nodes read during the initialization play
    // (e.g. blend factors) must be present before the first play.
    if (configure_parameters) {
      configure_parameters(parameters);
    }

    // First play is the initialization and does not consume dt.
    player->play(0.0F, parameters, *pose);
  }

  float advance(float dt_s)
  {
    player->play(dt_s, parameters, *pose);
    return pose->get_transform_object_space(0).translation.x;
  }

  float root_x() const
  {
    return pose->get_transform_object_space(0).translation.x;
  }

  pose_snapshot snapshot() const
  {
    return pose_snapshot(*pose);
  }
};

// Run a fresh player through init and the given step sequence, return final
// root object-space x.
float run_steps(const project& cooked_project, const std::vector<float>& steps,
                const std::string& graph_id = "graph", const std::string& skeleton_id = "rig")
{
  player_fixture fixture{cooked_project, graph_id, skeleton_id};
  for (float dt : steps) {
    fixture.advance(dt);
  }
  return fixture.root_x();
}

bool snapshots_agree(const pose_snapshot& one_shot, const pose_snapshot& chunked,
                     float eps = kClockEps)
{
  return one_shot.max_local_diff(chunked) <= eps && one_shot.max_object_diff(chunked) <= eps;
}

// The exact graph from the task report: A root x 0->1, B root x 10->11,
// phase breakpoint 0.5 in A, 0.2s frozen-fade, non-reversible.
project make_reported_project()
{
  return witness::make_project();
}

// ---------------------------------------------------------------------------
// boundaries group
// ---------------------------------------------------------------------------

int case_boundaries_headline_numbers()
{
  const project cooked{make_reported_project()};

  const float coarse{run_steps(cooked, {0.6F})};
  const float split{run_steps(cooked, {0.5F, 0.1F})};
  const float normal{run_steps(cooked, {0.25F})};

  std::printf("  headline coarse=%.6f split=%.6f normal=%.6f\n", coarse, split, normal);

  // The fixed production consumer requires both chunkings to land on 5.3:
  // 0.5s to the breakpoint, then 0.1s of the 0.2s fade at weight 0.5.
  TASK_CHECK(nearly(coarse, 5.3F, kAnalyticEps));
  TASK_CHECK(nearly(split, 5.3F, kAnalyticEps));
  TASK_CHECK(nearly(normal, 0.25F, kAnalyticEps));

  // One advance and the split advance must agree at the normal scale.
  TASK_CHECK(nearly(coarse, split, kClockEps));

  // A third unequal split through the event gives the same answer.
  const float split_three{run_steps(cooked, {0.4F, 0.1F, 0.1F})};
  TASK_CHECK(nearly(split_three, 5.3F, kAnalyticEps));
  TASK_CHECK(nearly(split_three, coarse, kClockEps));

  return 0;
}

int case_boundaries_nonzero_phase_crossing()
{
  const project cooked{make_reported_project()};

  // One player reaches phase 0.3 before the call that crosses the 0.5
  // breakpoint, then covers the rest in a single 0.4s advance.
  player_fixture single{cooked};
  TASK_CHECK(nearly(single.advance(0.3F), 0.3F, kAnalyticEps));
  const float single_final{single.advance(0.4F)};
  TASK_CHECK(nearly(single_final, 10.2F, kAnalyticEps));  // fade completes, B at phase 0.2
  const pose_snapshot single_snapshot{single.snapshot()};

  // Another player reaches the same phase and crosses with four 0.1s steps.
  player_fixture chunked{cooked};
  TASK_CHECK(nearly(chunked.advance(0.3F), 0.3F, kAnalyticEps));
  TASK_CHECK(nearly(chunked.advance(0.1F), 0.4F, kAnalyticEps));  // A phase 0.4
  TASK_CHECK(nearly(chunked.advance(0.1F), 0.5F, kAnalyticEps));  // exactly the breakpoint
  TASK_CHECK(nearly(chunked.advance(0.1F), 5.3F, kAnalyticEps));  // half fade
  const float chunked_final{chunked.advance(0.1F)};
  TASK_CHECK(nearly(chunked_final, 10.2F, kAnalyticEps));

  TASK_CHECK(snapshots_agree(single_snapshot, chunked.snapshot()));

  // The same total timeline from phase zero in one advance is equivalent.
  const float from_zero{run_steps(cooked, {0.7F})};
  TASK_CHECK(nearly(from_zero, 10.2F, kAnalyticEps));
  TASK_CHECK(nearly(from_zero, chunked_final, kClockEps));

  return 0;
}

int case_boundaries_exact_completion()
{
  const project cooked{make_reported_project()};

  // 0.5s to the breakpoint + exactly 0.2s transition = 0.7s total.
  const float one_shot{run_steps(cooked, {0.7F})};
  TASK_CHECK(nearly(one_shot, 10.2F, kAnalyticEps));

  // Split so the second call completes the transition exactly at its end.
  player_fixture split{cooked};
  const float at_breakpoint{split.advance(0.5F)};
  TASK_CHECK(nearly(at_breakpoint, 0.5F, kAnalyticEps));  // frozen source, fade at weight 0
  const float at_completion{split.advance(0.2F)};
  TASK_CHECK(nearly(at_completion, 10.2F, kAnalyticEps));

  player_fixture one{cooked};
  TASK_CHECK(nearly(one.advance(0.7F), 10.2F, kAnalyticEps));
  TASK_CHECK(snapshots_agree(one.snapshot(), split.snapshot()));

  // Completing the transition with a chunk that slightly overshoots keeps
  // the tail time on the destination instead of losing it.
  const float overshoot{run_steps(cooked, {0.5F, 0.25F})};
  // 0.25s on the fade: 0.2 completes it (B -> phase 0.2), 0.05 stays on B.
  TASK_CHECK(nearly(overshoot, 10.25F, kAnalyticEps));

  return 0;
}

int case_boundaries_dt_zero()
{
  const project cooked{make_reported_project()};

  // A dt == 0 call after initialization must not move time.
  player_fixture fresh{cooked};
  const float after_init_zero{fresh.advance(0.0F)};
  TASK_CHECK(nearly(after_init_zero, 0.0F, kAnalyticEps));
  const pose_snapshot zero_snapshot{fresh.snapshot()};
  TASK_CHECK(fresh.advance(0.0F) == after_init_zero);
  TASK_CHECK(snapshots_agree(zero_snapshot, fresh.snapshot(), 1.0e-6F));

  // Normal playback still works after zero calls.
  TASK_CHECK(nearly(fresh.advance(0.25F), 0.25F, kAnalyticEps));

  // A dt == 0 call while sitting at a freshly started transition holds the
  // frozen source pose and does not advance the fade.
  player_fixture mid{cooked};
  TASK_CHECK(nearly(mid.advance(0.5F), 0.5F, kAnalyticEps));
  const pose_snapshot event_snapshot{mid.snapshot()};
  TASK_CHECK(nearly(mid.advance(0.0F), 0.5F, kAnalyticEps));
  TASK_CHECK(nearly(mid.advance(0.0F), 0.5F, kAnalyticEps));
  TASK_CHECK(snapshots_agree(event_snapshot, mid.snapshot(), 1.0e-6F));

  // Time still flows afterwards.
  TASK_CHECK(nearly(mid.advance(0.1F), 5.3F, kAnalyticEps));

  return 0;
}

// ---------------------------------------------------------------------------
// chains group
// ---------------------------------------------------------------------------

// A --phase .5, fade .2--> B (breakpoint .1) --phase .1, fade .2--> C.
// During T1 the destination B plays for 0.2s and reaches phase 0.2, already
// past its own 0.1 breakpoint; T2 must start immediately at B's current pose.
chain_spec passed_breakpoint_chain_spec()
{
  chain_spec spec;
  spec.clips = {
      clip_spec{.id = "cA", .x_start = 0.0F, .x_end = 1.0F},
      clip_spec{.id = "cB", .x_start = 10.0F, .x_end = 11.0F},
      clip_spec{.id = "cC", .x_start = 20.0F, .x_end = 21.0F},
  };
  spec.transitions = {
      transition_spec{.from = 0, .to = 1, .phase = 0.5F, .duration_s = 0.2F},
      transition_spec{.from = 1, .to = 2, .phase = 0.1F, .duration_s = 0.2F},
  };
  return spec;
}

int case_chains_multiple_positive_transitions()
{
  const project cooked{build_chain_project(passed_breakpoint_chain_spec())};

  const float one_shot{run_steps(cooked, {1.0F})};
  TASK_CHECK(nearly(one_shot, 20.3F, kAnalyticEps));  // C at phase 0.3

  const float chunks_a{run_steps(cooked, {0.37F, 0.23F, 0.11F, 0.29F})};
  TASK_CHECK(nearly(chunks_a, 20.3F, kAnalyticEps));

  const float chunks_b{run_steps(cooked, {0.5F, 0.5F})};
  TASK_CHECK(nearly(chunks_b, 20.3F, kAnalyticEps));

  // Full pose comparison for the unequal chunking against the one advance.
  player_fixture one{cooked};
  one.advance(1.0F);
  const pose_snapshot one_snapshot{one.snapshot()};

  player_fixture chunked{cooked};
  for (float dt : {0.37F, 0.23F, 0.11F, 0.29F}) {
    chunked.advance(dt);
  }
  TASK_CHECK(snapshots_agree(one_snapshot, chunked.snapshot()));

  player_fixture halves{cooked};
  halves.advance(0.5F);
  halves.advance(0.5F);
  TASK_CHECK(snapshots_agree(one_snapshot, halves.snapshot()));

  return 0;
}

int case_chains_destination_breakpoint_already_passed()
{
  const project cooked{build_chain_project(passed_breakpoint_chain_spec())};

  player_fixture chunked{cooked};

  // 0.4s: A moves to phase 0.4.
  TASK_CHECK(nearly(chunked.advance(0.4F), 0.4F, kAnalyticEps));

  // 0.2s: 0.1s reaches A's 0.5 breakpoint, then 0.1s of T1 at weight 0.5
  // between frozen A@0.5 (x=0.5) and B@0.1 (x=10.1) -> 5.3.
  TASK_CHECK(nearly(chunked.advance(0.2F), 5.3F, kAnalyticEps));

  // 0.15s: T1's remaining 0.1 completes (B reaches phase 0.2, past its 0.1
  // breakpoint), T2 starts at B@0.2 and consumes 0.05s at weight 0.25:
  // blend B@0.2 (x=10.2) with C@0.05 (x=20.05) -> 12.6625.
  const float mid{chunked.advance(0.15F)};
  std::printf("  passed-bp mid=%.6f expected~12.6625\n", mid);
  TASK_CHECK(nearly(mid, 12.6625F, 5.0e-3F));

  // Final 0.25s completes T2 and leaves 0.1s on C (phase 0.3 -> x=20.3).
  const float final_x{chunked.advance(0.25F)};
  TASK_CHECK(nearly(final_x, 20.3F, kAnalyticEps));

  // The single-advance reference reaches the same final pose.
  const float reference{run_steps(cooked, {1.0F})};
  TASK_CHECK(nearly(final_x, reference, kClockEps));

  return 0;
}

int case_chains_hardcut_zero_duration_chain()
{
  chain_spec spec;
  spec.clips = {
      clip_spec{.id = "h0", .x_start = 0.0F, .x_end = 1.0F},
      clip_spec{.id = "h1", .x_start = 100.0F, .x_end = 101.0F},
      clip_spec{.id = "h2", .x_start = 200.0F, .x_end = 201.0F},
      clip_spec{.id = "h3", .x_start = 300.0F, .x_end = 301.0F},
  };
  // Zero-duration edges are hard cuts; the input guarantees these edges
  // do not form a cycle (this is a linear chain).
  for (int i{0}; i < 3; ++i) {
    spec.transitions.push_back(
        transition_spec{.from = i, .to = i + 1, .phase = 0.5F, .duration_s = 0.0F});
  }

  const project cooked{build_chain_project(spec)};

  // One big advance crosses all three breakpoints/cuts and leaves 1.5s on
  // the last looping clip: phase 0.5 -> x = 300.5.
  const float one_shot{run_steps(cooked, {3.0F})};
  TASK_CHECK(nearly(one_shot, 300.5F, kAnalyticEps));

  // Five unequal-ish 0.6s chunks: each crosses one 0.5 breakpoint and keeps
  // 0.1s on the new state.
  player_fixture chunked{cooked};
  const float first{chunked.advance(0.6F)};
  // First chunk: A to 0.5, hard cut to state 1, 0.1s on clip h1 -> 100.1.
  TASK_CHECK(nearly(first, 100.1F, kAnalyticEps));
  chunked.advance(0.6F);  // -> state 2 at phase 0.2 (x=200.2)
  chunked.advance(0.6F);  // -> state 3 at phase 0.3 (x=300.3)
  TASK_CHECK(nearly(chunked.advance(0.6F), 300.9F, kAnalyticEps));
  const float final_x{chunked.advance(0.6F)};  // wrap to phase 0.5
  TASK_CHECK(nearly(final_x, 300.5F, kAnalyticEps));

  player_fixture one{cooked};
  one.advance(3.0F);
  TASK_CHECK(snapshots_agree(one.snapshot(), chunked.snapshot()));

  return 0;
}

int case_chains_cycles_and_loops()
{
  // State machine cycle A <-> B with two positive-duration transitions.
  chain_spec cycle;
  cycle.clips = {
      clip_spec{.id = "cyA", .x_start = 0.0F, .x_end = 1.0F},
      clip_spec{.id = "cyB", .x_start = 10.0F, .x_end = 11.0F},
  };
  cycle.transitions = {
      transition_spec{.from = 0, .to = 1, .phase = 0.5F, .duration_s = 0.1F},
      transition_spec{.from = 1, .to = 0, .phase = 0.5F, .duration_s = 0.1F},
  };
  const project cycle_project{build_chain_project(cycle)};

  // Clean short timeline: 0.5 to A breakpoint + 0.1 fade + 0.1 on B
  // (B phase 0.2) -> x = 10.2.
  TASK_CHECK(nearly(run_steps(cycle_project, {0.7F}), 10.2F, kAnalyticEps));
  TASK_CHECK(nearly(run_steps(cycle_project, {0.5F, 0.2F}), 10.2F, kAnalyticEps));

  // A large dt crosses the cycle multiple times inside one call; chunking
  // with unequal steps must produce the same full local/object pose.
  player_fixture big_one{cycle_project};
  big_one.advance(3.0F);
  const pose_snapshot big_one_snapshot{big_one.snapshot()};
  TASK_CHECK(std::isfinite(big_one.root_x()));

  player_fixture big_chunked{cycle_project};
  for (float dt : {0.7F, 0.7F, 0.7F, 0.9F}) {
    big_chunked.advance(dt);
  }
  TASK_CHECK(std::isfinite(big_chunked.root_x()));
  TASK_CHECK(snapshots_agree(big_one_snapshot, big_chunked.snapshot()));

  player_fixture big_fine{cycle_project};
  for (float dt : {0.33F, 0.34F, 0.33F, 0.34F, 0.33F, 0.33F}) {
    big_fine.advance(dt);  // sums to 2.0
  }
  // Same total time as a one-shot 2.0 advance.
  player_fixture two_seconds{cycle_project};
  two_seconds.advance(2.0F);
  TASK_CHECK(snapshots_agree(two_seconds.snapshot(), big_fine.snapshot()));

  // Clip wrapping inside a single terminal state: 2.7s on a 1s clip is
  // phase 0.7 -> root x = 0.7, independent of chunking across wrap points.
  chain_spec looping;
  looping.clips = {clip_spec{.id = "loopClip", .x_start = 0.0F, .x_end = 1.0F,
                             .root_yaw_end_rad = 0.8F, .child_pitch_end_rad = -0.4F}};
  const project loop_project{build_chain_project(looping)};

  TASK_CHECK(nearly(run_steps(loop_project, {2.7F}), 0.7F, kAnalyticEps));
  TASK_CHECK(nearly(run_steps(loop_project, {0.7F, 0.7F, 0.7F, 0.6F}), 0.7F, kAnalyticEps));
  TASK_CHECK(nearly(run_steps(loop_project, {1.0F, 1.0F, 0.7F}), 0.7F, kAnalyticEps));

  player_fixture loop_one{loop_project};
  loop_one.advance(2.7F);
  player_fixture loop_chunk{loop_project};
  for (float dt : {0.7F, 0.7F, 0.7F, 0.6F}) {
    loop_chunk.advance(dt);
  }
  TASK_CHECK(snapshots_agree(loop_one.snapshot(), loop_chunk.snapshot()));

  return 0;
}

// ---------------------------------------------------------------------------
// pipeline group
// ---------------------------------------------------------------------------

int case_pipeline_param_delayed_satisfaction()
{
  chain_spec spec;
  spec.clips = {
      clip_spec{.id = "pA", .x_start = 0.0F, .x_end = 1.0F},
      clip_spec{.id = "pB", .x_start = 10.0F, .x_end = 11.0F},
  };
  // No phase breakpoint: the transition exists only once the "go" parameter
  // becomes 1.0. Parameters are fixed within a play call; the parameter is
  // delayed until a later call.
  spec.transitions = {
      transition_spec{.from = 0,
                      .to = 1,
                      .phase = std::nullopt,
                      .duration_s = 0.2F,
                      .param_equal = std::make_pair(std::string{"go"}, 1.0F)},
  };
  const project cooked{build_chain_project(spec)};

  player_fixture split{cooked};
  split.parameters.get_value<float>("go") = 0.0F;

  TASK_CHECK(nearly(split.advance(0.3F), 0.3F, kAnalyticEps));  // A at phase 0.3

  split.parameters.get_value<float>("go") = 1.0F;

  // The call opening check sees the satisfied parameter at the current
  // phase 0.3 and starts the fade on the current pose (no breakpoint
  // capture jump). 0.1s of the 0.2s fade: blend A@0.3 with B@0.1 at 0.5.
  const float mid{split.advance(0.1F)};
  std::printf("  param-delayed mid=%.6f expected~5.2\n", mid);
  TASK_CHECK(nearly(mid, 5.2F, 5.0e-3F));

  // Second 0.1s completes the fade; B retains phase 0.2.
  const float final_x{split.advance(0.1F)};
  TASK_CHECK(nearly(final_x, 10.2F, kAnalyticEps));

  // One-advance counterpart with the same parameter timeline.
  player_fixture one{cooked};
  one.parameters.get_value<float>("go") = 0.0F;
  one.advance(0.3F);
  one.parameters.get_value<float>("go") = 1.0F;
  TASK_CHECK(nearly(one.advance(0.2F), 10.2F, kAnalyticEps));
  TASK_CHECK(snapshots_agree(one.snapshot(), split.snapshot()));

  return 0;
}

// Same parameter-delayed graph, but the parameter is already satisfied
// before the initialization play, so the legacy init starts the transition
// and the event clock must adopt that active transition correctly.
int case_pipeline_param_satisfied_at_init()
{
  chain_spec spec;
  spec.clips = {
      clip_spec{.id = "qA", .x_start = 0.0F, .x_end = 1.0F},
      clip_spec{.id = "qB", .x_start = 10.0F, .x_end = 11.0F},
  };
  spec.transitions = {
      transition_spec{.from = 0,
                      .to = 1,
                      .phase = std::nullopt,
                      .duration_s = 0.2F,
                      .param_equal = std::make_pair(std::string{"go"}, 1.0F)},
  };
  const project cooked{build_chain_project(spec)};

  // Parameter present before the first play: initialization starts the fade
  // at phase 0 with the source pose A@0.
  player_fixture one{cooked, "graph", "rig", [](params& p) {
                      p.get_value<float>("go") = 1.0F;
                    }};
  TASK_CHECK(nearly(one.root_x(), 0.0F, kAnalyticEps));
  // One 0.2s advance exactly completes the fade: B at phase 0.2 -> 10.2.
  TASK_CHECK(nearly(one.advance(0.2F), 10.2F, kAnalyticEps));

  // Chunked over the same 0.2s: 0.1 (half fade between frozen A@0 x=0
  // and B@0.1 x=10.1 -> 5.05), then 0.1 completes -> B@0.2 x=10.2.
  player_fixture chunked{cooked, "graph", "rig", [](params& p) {
                          p.get_value<float>("go") = 1.0F;
                        }};
  TASK_CHECK(nearly(chunked.advance(0.1F), 5.05F, 5.0e-3F));
  TASK_CHECK(nearly(chunked.advance(0.1F), 10.2F, kAnalyticEps));
  TASK_CHECK(snapshots_agree(one.snapshot(), chunked.snapshot()));

  // dt == 0 after adoption holds the current completed destination pose.
  TASK_CHECK(nearly(chunked.advance(0.0F), 10.2F, kAnalyticEps));

  return 0;
}

// Three-state pipeline where state poses are a plain clip, a synchronized
// two-clip blend tree and a two-clip sum tree, all with non-commutative
// parent/child rotations.
project build_rotation_pipeline_project()
{
  return cook_project([&](project_uncooked& uncooked) {
    add_rig(uncooked, "rig");

    add_rotation_clip(uncooked, "rig",
                      clip_spec{.id = "rA", .x_start = 0.0F, .x_end = 1.0F,
                                .root_yaw_end_rad = 0.60F, .child_pitch_end_rad = 0.50F});
    add_rotation_clip(uncooked, "rig",
                      clip_spec{.id = "rB0", .x_start = 10.0F, .x_end = 11.0F,
                                .root_yaw_end_rad = -0.40F, .child_pitch_end_rad = 0.30F});
    add_rotation_clip(uncooked, "rig",
                      clip_spec{.id = "rB1", .x_start = 10.0F, .x_end = 11.0F,
                                .root_yaw_end_rad = 0.90F, .child_pitch_end_rad = -0.70F});
    add_rotation_clip(uncooked, "rig",
                      clip_spec{.id = "rC1", .x_start = 20.0F, .x_end = 21.0F,
                                .root_yaw_end_rad = 0.30F, .child_pitch_end_rad = 0.20F});
    add_rotation_clip(uncooked, "rig",
                      clip_spec{.id = "rC2", .x_start = 0.0F, .x_end = 0.5F,
                                .root_yaw_end_rad = -0.25F, .child_pitch_end_rad = 0.45F});

    auto& graph{uncooked.add_resource<anim_graph_uncooked>("graph")};
    graph.set_skeleton_id("rig");

    auto& clip_a{graph.add_node<anim_graph_node_clip>()};
    clip_a.set_clip_id("rA");
    auto& state_a{graph.add_node<anim_graph_node_state>()};
    state_a.set_name("A");
    state_a.set_pose_node(clip_a.get_id());

    // State B pose: blend(rB0 @ factor 0, rB1 @ factor 1), factor param bf.
    auto& clip_b0{graph.add_node<anim_graph_node_clip>()};
    clip_b0.set_clip_id("rB0");
    auto& clip_b1{graph.add_node<anim_graph_node_clip>()};
    clip_b1.set_clip_id("rB1");
    auto& blend_b{graph.add_node<anim_graph_node_blend>()};
    blend_b.get_pose_nodes() = {
        anim_graph_node_blend::pose_node_data{.id = clip_b0.get_id(), .factor = 0.0F},
        anim_graph_node_blend::pose_node_data{.id = clip_b1.get_id(), .factor = 1.0F},
    };
    auto& factor_b{graph.add_node<anim_graph_node_param>()};
    factor_b.set_param_id("bf");
    blend_b.set_factor_node_id(factor_b.get_id());
    auto& state_b{graph.add_node<anim_graph_node_state>()};
    state_b.set_name("B");
    state_b.set_pose_node(blend_b.get_id());

    // State C pose: sum(rC1, rC2).
    auto& clip_c1{graph.add_node<anim_graph_node_clip>()};
    clip_c1.set_clip_id("rC1");
    auto& clip_c2{graph.add_node<anim_graph_node_clip>()};
    clip_c2.set_clip_id("rC2");
    auto& sum_c{graph.add_node<anim_graph_node_sum>()};
    sum_c.set_first_node_id(clip_c1.get_id());
    sum_c.set_second_node_id(clip_c2.get_id());
    auto& state_c{graph.add_node<anim_graph_node_state>()};
    state_c.set_name("C");
    state_c.set_pose_node(sum_c.get_id());

    auto& cond_ab{graph.add_node<anim_graph_node_state_condition>()};
    cond_ab.set_phase(0.5F);
    auto& trans_ab{graph.add_node<anim_graph_node_state_transition>()};
    trans_ab.set_condition_node(cond_ab.get_id());
    trans_ab.set_destination_state_node(state_b.get_id());
    trans_ab.set_duration_s(0.15F);
    trans_ab.set_reversible(false);
    state_a.get_out_transition_nodes().push_back(trans_ab.get_id());

    auto& cond_bc{graph.add_node<anim_graph_node_state_condition>()};
    cond_bc.set_phase(0.3F);
    auto& trans_bc{graph.add_node<anim_graph_node_state_transition>()};
    trans_bc.set_condition_node(cond_bc.get_id());
    trans_bc.set_destination_state_node(state_c.get_id());
    trans_bc.set_duration_s(0.15F);
    trans_bc.set_reversible(false);
    state_b.get_out_transition_nodes().push_back(trans_bc.get_id());

    auto& machine{graph.add_node<anim_graph_node_state_machine>()};
    machine.get_state_nodes() = {state_a.get_id(), state_b.get_id(), state_c.get_id()};
    graph.set_root_node_id(machine.get_id());
  });
}

int case_pipeline_rotation_blend_sum()
{
  const project cooked{build_rotation_pipeline_project()};

  auto make_rotation_player = [&](std::vector<float> steps) {
    player_fixture fixture{cooked, "graph", "rig", [](params& p) {
                            p.get_value<float>("bf") = 0.5F;
                          }};
    for (float dt : steps) {
      fixture.advance(dt);
    }
    return fixture.snapshot();
  };

  const pose_snapshot one_shot{make_rotation_player({1.2F})};
  const pose_snapshot chunks_a{make_rotation_player({0.37F, 0.23F, 0.11F, 0.29F, 0.20F})};
  const pose_snapshot chunks_b{make_rotation_player({0.5F, 0.15F, 0.15F, 0.4F})};
  const pose_snapshot chunks_c{make_rotation_player({0.13F, 0.47F, 0.09F, 0.31F, 0.20F})};

  const float local_a{one_shot.max_local_diff(chunks_a)};
  const float object_a{one_shot.max_object_diff(chunks_a)};
  const float local_b{one_shot.max_local_diff(chunks_b)};
  const float object_b{one_shot.max_object_diff(chunks_b)};
  const float local_c{chunks_a.max_local_diff(chunks_c)};
  const float object_c{chunks_a.max_object_diff(chunks_c)};

  std::printf("  rotation pipeline diffs local=%.2e/%.2e/%.2e object=%.2e/%.2e/%.2e\n", local_a,
              local_b, local_c, object_a, object_b, object_c);

  TASK_CHECK(local_a <= kClockEps);
  TASK_CHECK(object_a <= kClockEps);
  TASK_CHECK(local_b <= kClockEps);
  TASK_CHECK(object_b <= kClockEps);
  TASK_CHECK(local_c <= kClockEps);
  TASK_CHECK(object_c <= kClockEps);

  // The non-commuting rotations must actually be present in the object-space
  // endpoint (tip is a child of child with a rest Z offset).
  const transform tip_object{one_shot.object[2]};
  const float tip_rotation_magnitude{std::sqrt(tip_object.rotation.x * tip_object.rotation.x +
                                              tip_object.rotation.y * tip_object.rotation.y +
                                              tip_object.rotation.z * tip_object.rotation.z)};
  TASK_CHECK(tip_rotation_magnitude > 0.05F);

  // All produced values stay finite.
  for (const transform& t : one_shot.object) {
    TASK_CHECK(std::isfinite(t.translation.x) && std::isfinite(t.rotation.w));
  }

  return 0;
}

// Root is a plain synchronized blend tree (no state machine): the legacy
// one-shot path must keep working and stay chunk-independent.
project build_sync_blend_root_project()
{
  return cook_project([&](project_uncooked& uncooked) {
    add_rig(uncooked, "rig");
    add_rotation_clip(uncooked, "rig",
                      clip_spec{.id = "sync0", .x_start = 0.0F, .x_end = 1.0F,
                                .root_yaw_end_rad = 0.7F, .child_pitch_end_rad = 0.2F});
    add_rotation_clip(uncooked, "rig",
                      clip_spec{.id = "sync1", .x_start = 0.0F, .x_end = 1.0F,
                                .root_yaw_end_rad = -0.3F, .child_pitch_end_rad = 0.6F});

    auto& graph{uncooked.add_resource<anim_graph_uncooked>("graph")};
    graph.set_skeleton_id("rig");

    auto& clip0{graph.add_node<anim_graph_node_clip>()};
    clip0.set_clip_id("sync0");
    auto& clip1{graph.add_node<anim_graph_node_clip>()};
    clip1.set_clip_id("sync1");
    auto& blend{graph.add_node<anim_graph_node_blend>()};
    blend.get_pose_nodes() = {
        anim_graph_node_blend::pose_node_data{.id = clip0.get_id(), .factor = 0.0F},
        anim_graph_node_blend::pose_node_data{.id = clip1.get_id(), .factor = 1.0F},
    };
    auto& factor{graph.add_node<anim_graph_node_param>()};
    factor.set_param_id("sf");
    blend.set_factor_node_id(factor.get_id());
    graph.set_root_node_id(blend.get_id());
  });
}

int case_pipeline_sync_blend_regression()
{
  const project cooked{build_sync_blend_root_project()};

  auto run_blend = [&](std::vector<float> steps) {
    player_fixture fixture{cooked, "graph", "rig", [](params& p) {
                            p.get_value<float>("sf") = 0.25F;
                          }};
    for (float dt : steps) {
      fixture.advance(dt);
    }
    return fixture.snapshot();
  };

  const pose_snapshot one_shot{run_blend({0.8F})};
  const pose_snapshot chunked{run_blend({0.3F, 0.5F})};
  const pose_snapshot fine{run_blend({0.13F, 0.17F, 0.22F, 0.28F})};

  const float object_diff{one_shot.max_object_diff(chunked)};
  const float local_diff{one_shot.max_local_diff(fine)};
  std::printf("  sync blend diffs object=%.2e local=%.2e\n", object_diff, local_diff);

  TASK_CHECK(object_diff <= kClockEps);
  TASK_CHECK(local_diff <= kClockEps);
  TASK_CHECK(one_shot.max_object_diff(fine) <= kClockEps);

  for (const transform& t : one_shot.object) {
    TASK_CHECK(std::isfinite(t.translation.x) && std::isfinite(t.rotation.w));
  }

  return 0;
}

int case_pipeline_shared_project_independent_players()
{
  const project cooked{build_chain_project(passed_breakpoint_chain_spec())};

  const auto* graph_resource{cooked.get_resource<anim_graph>("graph")};
  const auto* skeleton_resource{cooked.get_resource<skeleton>("rig")};
  TASK_CHECK(graph_resource != nullptr && skeleton_resource != nullptr);

  // Reference: a single player advances the whole 1.0s in one call.
  anim_graph_player reference{*graph_resource};
  skeleton_pose reference_pose{*skeleton_resource};
  params reference_params;
  reference.play(0.0F, reference_params, reference_pose);
  reference.play(1.0F, reference_params, reference_pose);
  const pose_snapshot reference_snapshot{reference_pose};
  TASK_CHECK(nearly(reference_pose.get_transform_object_space(0).translation.x, 20.3F,
                    kAnalyticEps));

  // Two players share the cooked project but have independent runtime state.
  anim_graph_player player_a{*graph_resource};
  anim_graph_player player_b{*graph_resource};
  skeleton_pose pose_a{*skeleton_resource};
  skeleton_pose pose_b{*skeleton_resource};
  params params_a;
  params params_b;

  player_a.play(0.0F, params_a, pose_a);
  player_b.play(0.0F, params_b, pose_b);

  // Interleave calls to exercise the shared static state-machine stack.
  player_a.play(0.4F, params_a, pose_a);
  player_b.play(0.5F, params_b, pose_b);
  player_a.play(0.2F, params_a, pose_a);
  player_b.play(0.5F, params_b, pose_b);
  player_a.play(0.15F, params_a, pose_a);
  player_a.play(0.25F, params_a, pose_a);

  const pose_snapshot snapshot_a{pose_a};
  const pose_snapshot snapshot_b{pose_b};

  // Player A used {0.4,0.2,0.15,0.25} (total 1.0) -> 20.3.
  TASK_CHECK(nearly(pose_a.get_transform_object_space(0).translation.x, 20.3F, kAnalyticEps));
  TASK_CHECK(snapshots_agree(reference_snapshot, snapshot_a));

  // Player B used {0.5,0.5} (total 1.0) -> 20.3 as well.
  TASK_CHECK(nearly(pose_b.get_transform_object_space(0).translation.x, 20.3F, kAnalyticEps));
  TASK_CHECK(snapshots_agree(reference_snapshot, snapshot_b));
  TASK_CHECK(snapshot_a.max_object_diff(snapshot_b) <= kClockEps);

  // Each player still works after the other has run to completion.
  player_a.play(0.0F, params_a, pose_a);
  player_b.play(0.0F, params_b, pose_b);
  TASK_CHECK(nearly(pose_a.get_transform_object_space(0).translation.x, 20.3F, kAnalyticEps));
  TASK_CHECK(nearly(pose_b.get_transform_object_space(0).translation.x, 20.3F, kAnalyticEps));

  return 0;
}

}  // namespace evt

// Registration table consumed by task_support/driver.c (compiled as C++ by
// the task build). No `main` is defined here.
const struct task_case task_cases[] = {
    {"boundaries", "headline_numbers", &evt::case_boundaries_headline_numbers},
    {"boundaries", "nonzero_phase_crossing", &evt::case_boundaries_nonzero_phase_crossing},
    {"boundaries", "exact_completion", &evt::case_boundaries_exact_completion},
    {"boundaries", "dt_zero_holds_clock", &evt::case_boundaries_dt_zero},
    {"chains", "multiple_positive_transitions", &evt::case_chains_multiple_positive_transitions},
    {"chains", "destination_breakpoint_passed",
     &evt::case_chains_destination_breakpoint_already_passed},
    {"chains", "hardcut_zero_duration_chain", &evt::case_chains_hardcut_zero_duration_chain},
    {"chains", "cycles_and_loops", &evt::case_chains_cycles_and_loops},
    {"pipeline", "param_delayed_satisfaction", &evt::case_pipeline_param_delayed_satisfaction},
    {"pipeline", "param_satisfied_at_init", &evt::case_pipeline_param_satisfied_at_init},
    {"pipeline", "rotation_blend_sum_pipeline", &evt::case_pipeline_rotation_blend_sum},
    {"pipeline", "sync_blend_regression", &evt::case_pipeline_sync_blend_regression},
    {"pipeline", "shared_project_independent_players",
     &evt::case_pipeline_shared_project_independent_players},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
