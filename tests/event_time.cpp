#include "task_support/check.h"

#include <eely/anim_graph/anim_graph.h>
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
#include <eely/anim_graph/anim_graph_uncooked.h>
#include <eely/clip/clip_uncooked.h>
#include <eely/math/quaternion.h>
#include <eely/params/params.h>
#include <eely/project/axis_system.h>
#include <eely/project/measurement_unit.h>
#include <eely/project/project.h>
#include <eely/project/project_uncooked.h>
#include <eely/skeleton/skeleton_pose.h>
#include <eely/skeleton/skeleton_uncooked.h>

#include <cmath>
#include <memory>
#include <optional>
#include <vector>

using namespace eely;

namespace {
constexpr float pose_eps = 1.0e-4F;

// Keeps the cooked buffer alive together with the project deserialized from it.
struct cooked_project final {
  std::vector<std::byte> bytes;
  std::unique_ptr<project> project_ptr;
};

struct clip_spec final {
  string_id id;
  float root_x_from;
  float root_x_to;
  bool rotate;
};

skeleton_uncooked& add_rig(project_uncooked& input, const bool two_joints)
{
  auto& skeleton = input.add_resource<skeleton_uncooked>("rig");
  if (two_joints) {
    skeleton.get_joints() = {
        {.id = "root", .parent_index = std::nullopt, .rest_pose_transform = {}},
        {.id = "child",
         .parent_index = 0,
         .rest_pose_transform = {.translation = float3{0.0F, 1.0F, 0.0F}}}};
  }
  else {
    skeleton.get_joints() = {
        {.id = "root", .parent_index = std::nullopt, .rest_pose_transform = {}}};
  }
  return skeleton;
}

void add_linear_clip(project_uncooked& input,
                     const string_id& id,
                     const float root_x_from,
                     const float root_x_to,
                     const bool rotate,
                     const bool two_joints)
{
  auto& clip = input.add_resource<clip_uncooked>(id);
  clip.set_target_skeleton_id("rig");
  clip.set_compression_scheme(clip_compression_scheme::fixed);

  quaternion root_r0{quaternion::identity};
  quaternion root_r1{quaternion::identity};
  if (rotate) {
    // Root rotates around Y, child rotates around Z:
    // parent/child rotations do not commute, so object-space results are meaningful.
    root_r0 = quaternion_from_axis_angle(0.0F, 1.0F, 0.0F, 0.3F);
    root_r1 = quaternion_from_axis_angle(0.0F, 1.0F, 0.0F, 1.0F);
  }

  std::vector<clip_uncooked_track> tracks{
      {.joint_id = "root",
       .keys = {{0.0F, {.translation = float3{root_x_from, 0.0F, 0.0F}, .rotation = root_r0}},
                {1.0F,
                 {.translation = float3{root_x_to, 0.0F, 0.0F}, .rotation = root_r1}}}}};

  if (two_joints) {
    const quaternion child_r0 =
        rotate ? quaternion_from_axis_angle(0.0F, 0.0F, 1.0F, 0.2F) : quaternion::identity;
    const quaternion child_r1 =
        rotate ? quaternion_from_axis_angle(0.0F, 0.0F, 1.0F, 1.2F) : quaternion::identity;
    tracks.push_back(
        {.joint_id = "child",
         .keys = {{0.0F, {.translation = float3{0.0F, 1.0F, 0.0F}, .rotation = child_r0}},
                  {1.0F, {.translation = float3{0.0F, 2.0F, 0.0F}, .rotation = child_r1}}}});
  }

  clip.set_tracks(std::move(tracks));
}

struct transition_spec final {
  float breakpoint;
  float duration_s;
  bool use_param;
};

// Builds a chain of states A -> B -> C (C clip is optional),
// every state playing a single clip.
cooked_project build_chain_project(const std::vector<clip_spec>& clips,
                                   const std::vector<transition_spec>& transitions,
                                   const bool rotate)
{
  project_uncooked input{measurement_unit::meters, axis_system::y_up_x_right_z_forward};
  const bool two_joints = rotate;
  add_rig(input, two_joints);

  for (const clip_spec& spec : clips) {
    add_linear_clip(input, spec.id, spec.root_x_from, spec.root_x_to, rotate, two_joints);
  }

  auto& graph = input.add_resource<anim_graph_uncooked>("graph");
  graph.set_skeleton_id("rig");

  std::vector<int> state_ids;
  std::vector<anim_graph_node_state*> state_nodes;
  for (const clip_spec& spec : clips) {
    auto& clip_node = graph.add_node<anim_graph_node_clip>();
    clip_node.set_clip_id(spec.id);
    auto& state = graph.add_node<anim_graph_node_state>();
    state.set_name(spec.id);
    state.set_pose_node(clip_node.get_id());
    state_ids.push_back(state.get_id());
    state_nodes.push_back(&state);
  }

  for (gsl::index i{0}; i < std::ssize(transitions); ++i) {
    const transition_spec& spec = transitions[static_cast<size_t>(i)];

    auto& transition = graph.add_node<anim_graph_node_state_transition>();
    transition.set_destination_state_node(state_ids[static_cast<size_t>(i) + 1]);
    transition.set_duration_s(spec.duration_s);
    transition.set_reversible(false);

    if (spec.use_param) {
      auto& condition = graph.add_node<anim_graph_node_param_comparison>();
      condition.set_param_id("go");
      condition.set_value(true);
      condition.set_op(anim_graph_node_param_comparison::op::equal);
      transition.set_condition_node(condition.get_id());
    }
    else {
      auto& condition = graph.add_node<anim_graph_node_state_condition>();
      condition.set_phase(spec.breakpoint);
      transition.set_condition_node(condition.get_id());
    }

    state_nodes[static_cast<size_t>(i)]->get_out_transition_nodes().push_back(
        transition.get_id());
  }

  auto& state_machine = graph.add_node<anim_graph_node_state_machine>();
  state_machine.get_state_nodes() = state_ids;
  graph.set_root_node_id(state_machine.get_id());

  cooked_project result;
  result.bytes.resize(4 * 1024 * 1024);
  std::span<std::byte> bytes{result.bytes};
  project::cook(input, bytes);
  result.project_ptr = std::make_unique<project>(bytes);
  return result;
}

// State A plays a blend tree feeding a sum, state B plays a plain clip.
cooked_project build_blend_sum_project()
{
  project_uncooked input{measurement_unit::meters, axis_system::y_up_x_right_z_forward};
  add_rig(input, true);
  add_linear_clip(input, "a0", 0.0F, 1.0F, true, true);
  add_linear_clip(input, "a1", 0.0F, 1.0F, true, true);
  add_linear_clip(input, "b", 10.0F, 11.0F, false, true);

  auto& graph = input.add_resource<anim_graph_uncooked>("graph");
  graph.set_skeleton_id("rig");

  auto& clip0 = graph.add_node<anim_graph_node_clip>();
  clip0.set_clip_id("a0");
  auto& clip1 = graph.add_node<anim_graph_node_clip>();
  clip1.set_clip_id("a1");
  auto& factor = graph.add_node<anim_graph_node_param>();
  factor.set_param_id("f");

  auto& blend = graph.add_node<anim_graph_node_blend>();
  blend.get_pose_nodes() = {
      anim_graph_node_blend::pose_node_data{.id = clip0.get_id(), .factor = 0.0F},
      anim_graph_node_blend::pose_node_data{.id = clip1.get_id(), .factor = 1.0F}};
  blend.set_factor_node_id(factor.get_id());

  auto& clip_b = graph.add_node<anim_graph_node_clip>();
  clip_b.set_clip_id("b");
  auto& sum = graph.add_node<anim_graph_node_sum>();
  sum.set_first_node_id(blend.get_id());
  sum.set_second_node_id(clip_b.get_id());

  auto& state_a = graph.add_node<anim_graph_node_state>();
  state_a.set_name("A");
  state_a.set_pose_node(sum.get_id());
  auto& state_b = graph.add_node<anim_graph_node_state>();
  state_b.set_name("B");
  state_b.set_pose_node(clip_b.get_id());

  auto& condition = graph.add_node<anim_graph_node_state_condition>();
  condition.set_phase(0.5F);
  auto& transition = graph.add_node<anim_graph_node_state_transition>();
  transition.set_condition_node(condition.get_id());
  transition.set_destination_state_node(state_b.get_id());
  transition.set_duration_s(0.2F);
  transition.set_reversible(false);
  state_a.get_out_transition_nodes().push_back(transition.get_id());

  auto& state_machine = graph.add_node<anim_graph_node_state_machine>();
  state_machine.get_state_nodes() = {state_a.get_id(), state_b.get_id()};
  graph.set_root_node_id(state_machine.get_id());

  cooked_project result;
  result.bytes.resize(4 * 1024 * 1024);
  std::span<std::byte> bytes{result.bytes};
  project::cook(input, bytes);
  result.project_ptr = std::make_unique<project>(bytes);
  return result;
}

// A synchronized graph: a blend node at the root forces sync onto its state machine child.
cooked_project build_synced_project()
{
  project_uncooked input{measurement_unit::meters, axis_system::y_up_x_right_z_forward};
  add_rig(input, false);
  add_linear_clip(input, "a", 0.0F, 1.0F, false, false);
  add_linear_clip(input, "b", 10.0F, 11.0F, false, false);
  add_linear_clip(input, "base", 20.0F, 21.0F, false, false);

  auto& graph = input.add_resource<anim_graph_uncooked>("graph");
  graph.set_skeleton_id("rig");

  auto& clip_a = graph.add_node<anim_graph_node_clip>();
  clip_a.set_clip_id("a");
  auto& clip_b = graph.add_node<anim_graph_node_clip>();
  clip_b.set_clip_id("b");
  auto& state_a = graph.add_node<anim_graph_node_state>();
  state_a.set_name("A");
  state_a.set_pose_node(clip_a.get_id());
  auto& state_b = graph.add_node<anim_graph_node_state>();
  state_b.set_name("B");
  state_b.set_pose_node(clip_b.get_id());

  auto& condition = graph.add_node<anim_graph_node_state_condition>();
  condition.set_phase(0.5F);
  auto& transition = graph.add_node<anim_graph_node_state_transition>();
  transition.set_condition_node(condition.get_id());
  transition.set_destination_state_node(state_b.get_id());
  transition.set_duration_s(0.2F);
  transition.set_reversible(false);
  state_a.get_out_transition_nodes().push_back(transition.get_id());

  auto& state_machine = graph.add_node<anim_graph_node_state_machine>();
  state_machine.get_state_nodes() = {state_a.get_id(), state_b.get_id()};

  auto& clip_base = graph.add_node<anim_graph_node_clip>();
  clip_base.set_clip_id("base");
  auto& factor = graph.add_node<anim_graph_node_param>();
  factor.set_param_id("f");
  auto& blend = graph.add_node<anim_graph_node_blend>();
  blend.get_pose_nodes() = {
      anim_graph_node_blend::pose_node_data{.id = state_machine.get_id(), .factor = 0.0F},
      anim_graph_node_blend::pose_node_data{.id = clip_base.get_id(), .factor = 1.0F}};
  blend.set_factor_node_id(factor.get_id());
  graph.set_root_node_id(blend.get_id());

  cooked_project result;
  result.bytes.resize(4 * 1024 * 1024);
  std::span<std::byte> bytes{result.bytes};
  project::cook(input, bytes);
  result.project_ptr = std::make_unique<project>(bytes);
  return result;
}

skeleton_pose play_steps(const project& cooked,
                         const std::vector<float>& steps,
                         const std::optional<bool>& go = std::nullopt)
{
  const auto* graph = cooked.get_resource<anim_graph>("graph");
  const eely::skeleton* rig = cooked.get_resource<skeleton>("rig");
  anim_graph_player player{*graph};
  skeleton_pose pose{*rig};
  params parameters;
  if (go.has_value()) {
    parameters.get_value<bool>("go") = go.value();
  }
  parameters.get_value<float>("f") = 0.3F;

  // First play is initialization and never consumes delta time.
  player.play(0.0F, parameters, pose);
  for (const float dt : steps) {
    player.play(dt, parameters, pose);
  }
  return pose;
}

float root_x(const skeleton_pose& pose)
{
  return pose.get_transform_object_space(0).translation.x;
}

bool float_near_check(const float a, const float b, const float eps = pose_eps)
{
  return std::fabs(a - b) <= eps;
}

bool pose_near_check(const skeleton_pose& a, const skeleton_pose& b)
{
  if (a.get_joints_count() != b.get_joints_count()) {
    return false;
  }

  for (gsl::index joint{0}; joint < a.get_joints_count(); ++joint) {
    const transform& local_a = a.get_transform_joint_space(joint);
    const transform& local_b = b.get_transform_joint_space(joint);
    const transform& object_a = a.get_transform_object_space(joint);
    const transform& object_b = b.get_transform_object_space(joint);

    if (!float_near_check(local_a.translation.x, local_b.translation.x) ||
        !float_near_check(local_a.translation.y, local_b.translation.y) ||
        !float_near_check(local_a.translation.z, local_b.translation.z) ||
        !float_near_check(local_a.scale.x, local_b.scale.x) ||
        !float_near_check(local_a.scale.y, local_b.scale.y) ||
        !float_near_check(local_a.scale.z, local_b.scale.z) ||
        !float_near_check(local_a.rotation.x, local_b.rotation.x) ||
        !float_near_check(local_a.rotation.y, local_b.rotation.y) ||
        !float_near_check(local_a.rotation.z, local_b.rotation.z) ||
        !float_near_check(local_a.rotation.w, local_b.rotation.w) ||
        !float_near_check(object_a.translation.x, object_b.translation.x) ||
        !float_near_check(object_a.translation.y, object_b.translation.y) ||
        !float_near_check(object_a.translation.z, object_b.translation.z) ||
        !float_near_check(object_a.rotation.x, object_b.rotation.x) ||
        !float_near_check(object_a.rotation.y, object_b.rotation.y) ||
        !float_near_check(object_a.rotation.z, object_b.rotation.z) ||
        !float_near_check(object_a.rotation.w, object_b.rotation.w)) {
      return false;
    }
  }

  return true;
}

// ---------------------------------------------------------------------------
// boundaries
// ---------------------------------------------------------------------------

int case_reported_numerical_gap()
{
  // Two one-second clips A (root 0 -> 1) and B (root 10 -> 11),
  // a 0.2s frozen_fade transition starts at A phase 0.5.
  cooked_project cooked = build_chain_project(
      {{.id = "a", .root_x_from = 0.0F, .root_x_to = 1.0F, .rotate = false},
       {.id = "b", .root_x_from = 10.0F, .root_x_to = 11.0F, .rotate = false}},
      {{.breakpoint = 0.5F, .duration_s = 0.2F, .use_param = false}}, false);

  const skeleton_pose coarse = play_steps(*cooked.project_ptr, {0.6F});
  const skeleton_pose split = play_steps(*cooked.project_ptr, {0.5F, 0.1F});

  TASK_CHECK(float_near_check(root_x(coarse), 5.3F, 1.0e-3F));
  TASK_CHECK(float_near_check(root_x(split), 5.3F, 1.0e-3F));
  TASK_CHECK(pose_near_check(coarse, split));
  return 0;
}

int case_cross_breakpoint_from_nonzero_phase()
{
  cooked_project cooked = build_chain_project(
      {{.id = "a", .root_x_from = 0.0F, .root_x_to = 1.0F, .rotate = false},
       {.id = "b", .root_x_from = 10.0F, .root_x_to = 11.0F, .rotate = false}},
      {{.breakpoint = 0.5F, .duration_s = 0.2F, .use_param = false}}, false);

  // Every run first reaches A phase 0.2, then crosses the 0.5 breakpoint.
  const skeleton_pose one = play_steps(*cooked.project_ptr, {0.2F, 0.4F});
  const skeleton_pose split = play_steps(*cooked.project_ptr, {0.2F, 0.2F, 0.2F});
  const skeleton_pose jagged =
      play_steps(*cooked.project_ptr, {0.2F, 0.13F, 0.07F, 0.2F});

  TASK_CHECK(pose_near_check(one, split));
  TASK_CHECK(pose_near_check(one, jagged));
  return 0;
}

int case_exact_completion()
{
  cooked_project cooked = build_chain_project(
      {{.id = "a", .root_x_from = 0.0F, .root_x_to = 1.0F, .rotate = false},
       {.id = "b", .root_x_from = 10.0F, .root_x_to = 11.0F, .rotate = false}},
      {{.breakpoint = 0.5F, .duration_s = 0.2F, .use_param = false}}, false);

  // 0.5s reaches the breakpoint, another 0.2s finishes the transition exactly.
  // B has played for 0.2s, so its root must be at 10.2.
  const skeleton_pose pose = play_steps(*cooked.project_ptr, {0.5F, 0.2F});
  TASK_CHECK(float_near_check(root_x(pose), 10.2F, 1.0e-3F));
  return 0;
}

int case_destination_breakpoint_already_passed()
{
  cooked_project cooked = build_chain_project(
      {{.id = "a", .root_x_from = 0.0F, .root_x_to = 1.0F, .rotate = false},
       {.id = "b", .root_x_from = 10.0F, .root_x_to = 11.0F, .rotate = false},
       {.id = "c", .root_x_from = 20.0F, .root_x_to = 21.0F, .rotate = false}},
      {{.breakpoint = 0.5F, .duration_s = 0.2F, .use_param = false},
       {.breakpoint = 0.1F, .duration_s = 0.2F, .use_param = false}},
      false);

  // B enters at phase 0.2, while its breakpoint is 0.1: it is already passed,
  // so B -> C must be checked immediately when the first transition ends.
  const skeleton_pose one = play_steps(*cooked.project_ptr, {1.2F});
  const skeleton_pose split =
      play_steps(*cooked.project_ptr, {0.5F, 0.2F, 0.2F, 0.3F});

  TASK_CHECK(pose_near_check(one, split));
  TASK_CHECK(root_x(one) > 20.0F);
  return 0;
}

int case_dt_zero_does_not_advance()
{
  cooked_project cooked = build_chain_project(
      {{.id = "a", .root_x_from = 0.0F, .root_x_to = 1.0F, .rotate = false},
       {.id = "b", .root_x_from = 10.0F, .root_x_to = 11.0F, .rotate = false}},
      {{.breakpoint = 0.5F, .duration_s = 0.2F, .use_param = false}}, false);

  const skeleton_pose idle = play_steps(*cooked.project_ptr, {0.0F, 0.0F});
  TASK_CHECK(float_near_check(root_x(idle), 0.0F));

  const skeleton_pose before = play_steps(*cooked.project_ptr, {0.3F});
  const skeleton_pose after = play_steps(*cooked.project_ptr, {0.3F, 0.0F, 0.0F});
  TASK_CHECK(pose_near_check(before, after));
  return 0;
}

int case_looping()
{
  cooked_project cooked = build_chain_project(
      {{.id = "a", .root_x_from = 0.0F, .root_x_to = 1.0F, .rotate = false},
       {.id = "b", .root_x_from = 10.0F, .root_x_to = 11.0F, .rotate = false}},
      {{.breakpoint = 0.5F, .duration_s = 0.2F, .use_param = false}}, false);

  const skeleton_pose one = play_steps(*cooked.project_ptr, {3.0F});
  const skeleton_pose split =
      play_steps(*cooked.project_ptr, {0.33F, 0.67F, 1.1F, 0.9F});
  TASK_CHECK(pose_near_check(one, split));
  return 0;
}

// ---------------------------------------------------------------------------
// chains
// ---------------------------------------------------------------------------

int case_multiple_positive_transitions()
{
  cooked_project cooked = build_chain_project(
      {{.id = "a", .root_x_from = 0.0F, .root_x_to = 1.0F, .rotate = true},
       {.id = "b", .root_x_from = 10.0F, .root_x_to = 11.0F, .rotate = true},
       {.id = "c", .root_x_from = 20.0F, .root_x_to = 21.0F, .rotate = true}},
      {{.breakpoint = 0.5F, .duration_s = 0.2F, .use_param = false},
       {.breakpoint = 0.5F, .duration_s = 0.2F, .use_param = false}},
      true);

  const skeleton_pose one = play_steps(*cooked.project_ptr, {1.6F});
  const skeleton_pose split =
      play_steps(*cooked.project_ptr, {0.37F, 0.13F, 0.5F, 0.3F, 0.3F});
  TASK_CHECK(pose_near_check(one, split));
  TASK_CHECK(root_x(one) > 20.0F);
  return 0;
}

int case_hard_cut_chain()
{
  cooked_project cooked = build_chain_project(
      {{.id = "a", .root_x_from = 0.0F, .root_x_to = 1.0F, .rotate = false},
       {.id = "b", .root_x_from = 10.0F, .root_x_to = 11.0F, .rotate = false},
       {.id = "c", .root_x_from = 20.0F, .root_x_to = 21.0F, .rotate = false}},
      {{.breakpoint = 0.5F, .duration_s = 0.0F, .use_param = false},
       {.breakpoint = 0.5F, .duration_s = 0.2F, .use_param = false}},
      false);

  const skeleton_pose at_cut = play_steps(*cooked.project_ptr, {0.5F});
  // Zero-duration transition is a hard cut: B at phase zero must be shown.
  TASK_CHECK(float_near_check(root_x(at_cut), 10.0F, 1.0e-3F));

  const skeleton_pose one = play_steps(*cooked.project_ptr, {1.0F});
  const skeleton_pose split =
      play_steps(*cooked.project_ptr, {0.2F, 0.3F, 0.1F, 0.4F});
  TASK_CHECK(pose_near_check(one, split));
  return 0;
}

int case_param_delayed_satisfaction()
{
  cooked_project cooked = build_chain_project(
      {{.id = "a", .root_x_from = 0.0F, .root_x_to = 1.0F, .rotate = false},
       {.id = "b", .root_x_from = 10.0F, .root_x_to = 11.0F, .rotate = false},
       {.id = "c", .root_x_from = 20.0F, .root_x_to = 21.0F, .rotate = false}},
      {{.breakpoint = 0.0F, .duration_s = 0.2F, .use_param = true},
       {.breakpoint = 0.5F, .duration_s = 0.2F, .use_param = false}},
      false);

  // Both players share the same parameter timeline:
  // "go" is false for the first 0.3s and becomes true afterwards.
  const auto* graph = cooked.project_ptr->get_resource<anim_graph>("graph");
  const eely::skeleton* rig = cooked.project_ptr->get_resource<skeleton>("rig");

  anim_graph_player player_one{*graph};
  anim_graph_player player_split{*graph};
  skeleton_pose pose_one{*rig};
  skeleton_pose pose_split{*rig};
  params params_false;
  params_false.get_value<bool>("go") = false;
  params params_true;
  params_true.get_value<bool>("go") = true;
  params_true.get_value<float>("f") = 0.3F;
  params_false.get_value<float>("f") = 0.3F;

  player_one.play(0.0F, params_false, pose_one);
  player_split.play(0.0F, params_false, pose_split);
  player_one.play(0.3F, params_false, pose_one);
  player_split.play(0.3F, params_false, pose_split);

  // The condition becomes satisfied on the current pose, mid-phase.
  player_one.play(0.6F, params_true, pose_one);
  player_split.play(0.25F, params_true, pose_split);
  player_split.play(0.35F, params_true, pose_split);

  TASK_CHECK(pose_near_check(pose_one, pose_split));
  return 0;
}

// ---------------------------------------------------------------------------
// pipeline
// ---------------------------------------------------------------------------

int case_non_commutative_rotations_and_object_space()
{
  cooked_project cooked = build_chain_project(
      {{.id = "a", .root_x_from = 0.0F, .root_x_to = 1.0F, .rotate = true},
       {.id = "b", .root_x_from = 10.0F, .root_x_to = 11.0F, .rotate = true}},
      {{.breakpoint = 0.5F, .duration_s = 0.2F, .use_param = false}}, true);

  const skeleton_pose one = play_steps(*cooked.project_ptr, {0.9F});
  const skeleton_pose split =
      play_steps(*cooked.project_ptr, {0.21F, 0.29F, 0.17F, 0.23F});

  // Local TRS and object-space end effector must agree regardless of splitting.
  TASK_CHECK(pose_near_check(one, split));

  const transform& end_effector = one.get_transform_object_space(1);
  TASK_CHECK(std::isfinite(end_effector.translation.x));
  TASK_CHECK(std::isfinite(end_effector.rotation.w));
  TASK_CHECK(std::fabs(end_effector.rotation.w) < 0.999F);
  return 0;
}

int case_blend_sum_state_pose()
{
  cooked_project cooked = build_blend_sum_project();

  const skeleton_pose inside_state = play_steps(*cooked.project_ptr, {0.3F});
  const skeleton_pose inside_state_split =
      play_steps(*cooked.project_ptr, {0.12F, 0.08F, 0.1F});
  TASK_CHECK(pose_near_check(inside_state, inside_state_split));

  const skeleton_pose after_transition = play_steps(*cooked.project_ptr, {0.9F});
  const skeleton_pose after_transition_split =
      play_steps(*cooked.project_ptr, {0.2F, 0.3F, 0.1F, 0.3F});
  TASK_CHECK(pose_near_check(after_transition, after_transition_split));
  return 0;
}

int case_two_players_sharing_project_are_independent()
{
  cooked_project cooked = build_chain_project(
      {{.id = "a", .root_x_from = 0.0F, .root_x_to = 1.0F, .rotate = false},
       {.id = "b", .root_x_from = 10.0F, .root_x_to = 11.0F, .rotate = false}},
      {{.breakpoint = 0.5F, .duration_s = 0.2F, .use_param = false}}, false);

  const auto* graph = cooked.project_ptr->get_resource<anim_graph>("graph");
  const eely::skeleton* rig = cooked.project_ptr->get_resource<skeleton>("rig");

  anim_graph_player player_a{*graph};
  anim_graph_player player_b{*graph};
  skeleton_pose pose_a{*rig};
  skeleton_pose pose_b{*rig};
  params parameters;
  player_a.play(0.0F, parameters, pose_a);
  player_b.play(0.0F, parameters, pose_b);

  player_a.play(0.9F, parameters, pose_a);
  player_b.play(0.3F, parameters, pose_b);

  // The players must not share transition/phase state.
  TASK_CHECK(!float_near_check(root_x(pose_a), root_x(pose_b), 1.0e-2F));

  // A second player following the first one's steps still reproduces its result.
  anim_graph_player player_c{*graph};
  skeleton_pose pose_c{*rig};
  player_c.play(0.0F, parameters, pose_c);
  player_c.play(0.9F, parameters, pose_c);
  TASK_CHECK(pose_near_check(pose_a, pose_c));
  return 0;
}

int case_synchronized_path_regression()
{
  cooked_project cooked = build_synced_project();

  const auto* graph = cooked.project_ptr->get_resource<anim_graph>("graph");
  const eely::skeleton* rig = cooked.project_ptr->get_resource<skeleton>("rig");

  anim_graph_player player_one{*graph};
  anim_graph_player player_two{*graph};
  skeleton_pose pose_one{*rig};
  skeleton_pose pose_two{*rig};
  params parameters;
  parameters.get_value<float>("f") = 0.5F;

  player_one.play(0.0F, parameters, pose_one);
  player_two.play(0.0F, parameters, pose_two);

  bool transition_observed = false;
  float previous_x = root_x(pose_one);
  for (int i = 0; i < 12; ++i) {
    player_one.play(0.1F, parameters, pose_one);
    player_two.play(0.05F, parameters, pose_two);
    player_two.play(0.05F, parameters, pose_two);

    const float x_one = root_x(pose_one);
    TASK_CHECK(std::isfinite(x_one));
    if (std::fabs(x_one - previous_x) > 1.0F) {
      transition_observed = true;
    }
    previous_x = x_one;
  }

  TASK_CHECK(transition_observed);
  TASK_CHECK(pose_near_check(pose_one, pose_two));
  return 0;
}
}  // namespace

const task_case task_cases[] = {
    {"boundaries", "reported_numerical_gap", case_reported_numerical_gap},
    {"boundaries", "cross_breakpoint_from_nonzero_phase",
     case_cross_breakpoint_from_nonzero_phase},
    {"boundaries", "exact_completion", case_exact_completion},
    {"boundaries", "destination_breakpoint_already_passed",
     case_destination_breakpoint_already_passed},
    {"boundaries", "dt_zero_does_not_advance", case_dt_zero_does_not_advance},
    {"boundaries", "looping", case_looping},

    {"chains", "multiple_positive_transitions", case_multiple_positive_transitions},
    {"chains", "hard_cut_chain", case_hard_cut_chain},
    {"chains", "param_delayed_satisfaction", case_param_delayed_satisfaction},

    {"pipeline", "non_commutative_rotations_and_object_space",
     case_non_commutative_rotations_and_object_space},
    {"pipeline", "blend_sum_state_pose", case_blend_sum_state_pose},
    {"pipeline", "two_players_sharing_project_are_independent",
     case_two_players_sharing_project_are_independent},
    {"pipeline", "synchronized_path_regression", case_synchronized_path_regression},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
