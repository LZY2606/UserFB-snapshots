// Windowless example for event-driven state machine time.
//
// It cooks a three-state animation chain (A -> B -> C) with frozen-fade
// transitions and compares the pose produced by one large `play` call against
// the pose produced by several unequal calls that cover the same total time.
// Event timing must make both results identical up to floating point tolerance.
//
// On success it prints `EVENT_TIME_DEMO_OK`.

#include <eely/anim_graph/anim_graph.h>
#include <eely/anim_graph/anim_graph_node_clip.h>
#include <eely/anim_graph/anim_graph_node_state.h>
#include <eely/anim_graph/anim_graph_node_state_condition.h>
#include <eely/anim_graph/anim_graph_node_state_machine.h>
#include <eely/anim_graph/anim_graph_node_state_transition.h>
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
#include <cstdio>
#include <vector>

using namespace eely;

namespace {
constexpr float comparison_epsilon = 1.0e-4F;

void add_linear_clip(project_uncooked& input,
                     const char* id,
                     const float root_x_from,
                     const float root_x_to)
{
  auto& clip = input.add_resource<clip_uncooked>(id);
  clip.set_target_skeleton_id("rig");
  clip.set_compression_scheme(clip_compression_scheme::fixed);

  // Root rotates around Y and the child around Z, so parent/child rotations
  // do not commute: object-space results exercise the full pose pipeline.
  const quaternion root_rotation_from = quaternion_from_axis_angle(0.0F, 1.0F, 0.0F, 0.3F);
  const quaternion root_rotation_to = quaternion_from_axis_angle(0.0F, 1.0F, 0.0F, 1.0F);
  const quaternion child_rotation_from = quaternion_from_axis_angle(0.0F, 0.0F, 1.0F, 0.2F);
  const quaternion child_rotation_to = quaternion_from_axis_angle(0.0F, 0.0F, 1.0F, 1.2F);

  clip.set_tracks(
      {{.joint_id = "root",
        .keys = {{0.0F,
                  {.translation = float3{root_x_from, 0.0F, 0.0F},
                   .rotation = root_rotation_from}},
                 {1.0F,
                  {.translation = float3{root_x_to, 0.0F, 0.0F},
                   .rotation = root_rotation_to}}}},
       {.joint_id = "child",
        .keys = {{0.0F,
                  {.translation = float3{0.0F, 1.0F, 0.0F},
                   .rotation = child_rotation_from}},
                 {1.0F,
                  {.translation = float3{0.0F, 2.0F, 0.0F},
                   .rotation = child_rotation_to}}}}});
}

void cook_demo_project(std::span<std::byte> buffer)
{
  project_uncooked input{measurement_unit::meters, axis_system::y_up_x_right_z_forward};

  auto& skeleton = input.add_resource<skeleton_uncooked>("rig");
  skeleton.get_joints() = {
      {.id = "root", .parent_index = std::nullopt, .rest_pose_transform = {}},
      {.id = "child",
       .parent_index = 0,
       .rest_pose_transform = {.translation = float3{0.0F, 1.0F, 0.0F}}}};

  add_linear_clip(input, "a", 0.0F, 1.0F);
  add_linear_clip(input, "b", 10.0F, 11.0F);
  add_linear_clip(input, "c", 20.0F, 21.0F);

  auto& graph = input.add_resource<anim_graph_uncooked>("graph");
  graph.set_skeleton_id("rig");

  auto& clip_a = graph.add_node<anim_graph_node_clip>();
  clip_a.set_clip_id("a");
  auto& clip_b = graph.add_node<anim_graph_node_clip>();
  clip_b.set_clip_id("b");
  auto& clip_c = graph.add_node<anim_graph_node_clip>();
  clip_c.set_clip_id("c");

  auto& state_a = graph.add_node<anim_graph_node_state>();
  state_a.set_name("A");
  state_a.set_pose_node(clip_a.get_id());
  auto& state_b = graph.add_node<anim_graph_node_state>();
  state_b.set_name("B");
  state_b.set_pose_node(clip_b.get_id());
  auto& state_c = graph.add_node<anim_graph_node_state>();
  state_c.set_name("C");
  state_c.set_pose_node(clip_c.get_id());

  auto& condition_a = graph.add_node<anim_graph_node_state_condition>();
  condition_a.set_phase(0.5F);
  auto& transition_ab = graph.add_node<anim_graph_node_state_transition>();
  transition_ab.set_condition_node(condition_a.get_id());
  transition_ab.set_destination_state_node(state_b.get_id());
  transition_ab.set_duration_s(0.2F);
  transition_ab.set_reversible(false);
  state_a.get_out_transition_nodes().push_back(transition_ab.get_id());

  auto& condition_b = graph.add_node<anim_graph_node_state_condition>();
  condition_b.set_phase(0.5F);
  auto& transition_bc = graph.add_node<anim_graph_node_state_transition>();
  transition_bc.set_condition_node(condition_b.get_id());
  transition_bc.set_destination_state_node(state_c.get_id());
  transition_bc.set_duration_s(0.2F);
  transition_bc.set_reversible(false);
  state_b.get_out_transition_nodes().push_back(transition_bc.get_id());

  auto& state_machine = graph.add_node<anim_graph_node_state_machine>();
  state_machine.get_state_nodes() = {state_a.get_id(), state_b.get_id(), state_c.get_id()};
  graph.set_root_node_id(state_machine.get_id());

  std::span<std::byte> bytes{buffer};
  project::cook(input, bytes);
}

skeleton_pose run_steps(const project& cooked, const std::vector<float>& steps)
{
  const auto* graph = cooked.get_resource<anim_graph>("graph");
  const auto* rig = cooked.get_resource<skeleton>("rig");

  anim_graph_player player{*graph};
  skeleton_pose pose{*rig};
  params parameters;

  // Initialization play does not consume any delta time.
  player.play(0.0F, parameters, pose);
  for (const float dt : steps) {
    player.play(dt, parameters, pose);
  }
  return pose;
}

bool near(const float a, const float b)
{
  return std::fabs(a - b) <= comparison_epsilon;
}

bool poses_match(const skeleton_pose& expected, const skeleton_pose& actual)
{
  for (gsl::index joint{0}; joint < expected.get_joints_count(); ++joint) {
    const transform& local_expected = expected.get_transform_joint_space(joint);
    const transform& local_actual = actual.get_transform_joint_space(joint);
    const transform& object_expected = expected.get_transform_object_space(joint);
    const transform& object_actual = actual.get_transform_object_space(joint);

    if (!near(local_expected.translation.x, local_actual.translation.x) ||
        !near(local_expected.translation.y, local_actual.translation.y) ||
        !near(local_expected.translation.z, local_actual.translation.z) ||
        !near(local_expected.rotation.x, local_actual.rotation.x) ||
        !near(local_expected.rotation.y, local_actual.rotation.y) ||
        !near(local_expected.rotation.z, local_actual.rotation.z) ||
        !near(local_expected.rotation.w, local_actual.rotation.w) ||
        !near(object_expected.translation.x, object_actual.translation.x) ||
        !near(object_expected.translation.y, object_actual.translation.y) ||
        !near(object_expected.translation.z, object_actual.translation.z) ||
        !near(object_expected.rotation.x, object_actual.rotation.x) ||
        !near(object_expected.rotation.y, object_actual.rotation.y) ||
        !near(object_expected.rotation.z, object_actual.rotation.z) ||
        !near(object_expected.rotation.w, object_actual.rotation.w)) {
      return false;
    }
  }

  return true;
}
}  // namespace

int main()
{
  std::vector<std::byte> buffer(4 * 1024 * 1024);
  std::span<std::byte> bytes{buffer};
  cook_demo_project(bytes);
  project cooked{bytes};

  // Both runs cover 1.6 seconds, crossing both transitions and several loops,
  // but the second run splits the time into unequal pieces that land between
  // and on top of the transition events.
  const skeleton_pose single_play = run_steps(cooked, {1.6F});
  const skeleton_pose split_play =
      run_steps(cooked, {0.17F, 0.33F, 0.21F, 0.49F, 0.11F, 0.29F});

  if (!poses_match(single_play, split_play)) {
    std::fprintf(stderr, "EVENT_TIME_DEMO_FAILED: split-step pose diverged\n");
    return 1;
  }

  const float root_x = single_play.get_transform_object_space(0).translation.x;
  if (!std::isfinite(root_x)) {
    std::fprintf(stderr, "EVENT_TIME_DEMO_FAILED: non-finite result\n");
    return 1;
  }

  std::printf("root_x=%.6f\n", root_x);
  std::printf("EVENT_TIME_DEMO_OK\n");
  return 0;
}
