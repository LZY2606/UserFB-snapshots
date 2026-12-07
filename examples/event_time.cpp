// Windowless event-clock demo for eely's state machine player.
//
// It builds and cooks a three-state action chain entirely in memory:
//   A (clip "act_a") -- phase 0.5, 0.2s frozen fade -->
//   B (clip "act_b") -- phase 0.3, 0.2s frozen fade -->
//   C (clip "act_c")
//
// The same total timeline is played two ways:
//   1. one advance of 1.25s after the initialization play;
//   2. several unequal advances whose lengths add up to 1.25s, with chunk
//      boundaries falling inside states and transitions.
//
// The event clock splits every play call at phase breakpoints and
// transition boundaries, so both runs must end with the same local TRS
// and object-space pose (within the normal 1e-4 scale), including the
// non-commutative parent/child rotations baked into the clips.
//
// Build (from the repository root, via task_support/run.sh target or):
//   c++ -std=c++23 -O1 -DEELY_DEBUG \
//     -Ilibs/eely/include -Iexternal/gsl/include -Iexternal/acl/include -I. \
//     examples/event_time.cpp .task-build/libeely.a -o event_time_example

#include <eely/anim_graph/anim_graph_node_clip.h>
#include <eely/anim_graph/anim_graph_node_state.h>
#include <eely/anim_graph/anim_graph_node_state_condition.h>
#include <eely/anim_graph/anim_graph_node_state_machine.h>
#include <eely/anim_graph/anim_graph_node_state_transition.h>
#include <eely/anim_graph/anim_graph_player.h>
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
#include <span>
#include <string>
#include <vector>

using namespace eely;

namespace {

constexpr float kCompareEps{1.0e-4F};

float quat_diff(const quaternion& a, const quaternion& b)
{
  const float direct{std::max({std::fabs(a.x - b.x), std::fabs(a.y - b.y),
                              std::fabs(a.z - b.z), std::fabs(a.w - b.w)})};
  const float negated{std::max({std::fabs(a.x + b.x), std::fabs(a.y + b.y),
                               std::fabs(a.z + b.z), std::fabs(a.w + b.w)})};
  return std::min(direct, negated);
}

float transform_max_diff(const transform& a, const transform& b)
{
  return std::max({std::fabs(a.translation.x - b.translation.x),
                   std::fabs(a.translation.y - b.translation.y),
                   std::fabs(a.translation.z - b.translation.z),
                   quat_diff(a.rotation, b.rotation),
                   std::fabs(a.scale.x - b.scale.x), std::fabs(a.scale.y - b.scale.y),
                   std::fabs(a.scale.z - b.scale.z)});
}

struct pose_data final {
  std::vector<transform> joint_space;
  std::vector<transform> object_space;

  explicit pose_data(const skeleton_pose& pose)
  {
    const gsl::index count{pose.get_joints_count()};
    joint_space.resize(static_cast<size_t>(count));
    object_space.resize(static_cast<size_t>(count));
    for (gsl::index i{0}; i < count; ++i) {
      joint_space[static_cast<size_t>(i)] = pose.get_transform_joint_space(i);
      object_space[static_cast<size_t>(i)] = pose.get_transform_object_space(i);
    }
  }

  float max_joint_diff(const pose_data& other) const
  {
    float result{0.0F};
    for (size_t i{0}; i < joint_space.size(); ++i) {
      result = std::max(result, transform_max_diff(joint_space[i], other.joint_space[i]));
    }
    return result;
  }

  float max_object_diff(const pose_data& other) const
  {
    float result{0.0F};
    for (size_t i{0}; i < object_space.size(); ++i) {
      result = std::max(result, transform_max_diff(object_space[i], other.object_space[i]));
    }
    return result;
  }
};

void add_action_clip(project_uncooked& project, const std::string& id, float x_start,
                     float x_end, float root_yaw_rad, float child_pitch_rad)
{
  auto& clip{project.add_resource<clip_uncooked>(id)};
  clip.set_target_skeleton_id("rig");
  clip.set_compression_scheme(clip_compression_scheme::fixed);

  const quaternion identity{0.0F, 0.0F, 0.0F, 1.0F};
  const quaternion root_end{quaternion_from_axis_angle(0.0F, 1.0F, 0.0F, root_yaw_rad)};
  const quaternion child_end{quaternion_from_axis_angle(1.0F, 0.0F, 0.0F, child_pitch_rad)};

  clip.set_tracks({
      clip_uncooked_track{
          .joint_id = "root",
          .keys = {
              {0.0F, clip_uncooked_key{.translation = float3{x_start, 0.0F, 0.0F},
                                        .rotation = identity}},
              {1.0F, clip_uncooked_key{.translation = float3{x_end, 0.0F, 0.0F},
                                       .rotation = root_end}},
          }},
      clip_uncooked_track{
          .joint_id = "child",
          .keys = {
              {0.0F, clip_uncooked_key{.translation = float3{0.0F, 1.0F, 0.0F},
                                        .rotation = identity}},
              {1.0F, clip_uncooked_key{.translation = float3{0.0F, 1.0F, 0.0F},
                                       .rotation = child_end}},
          }},
  });
}

project build_chain_project()
{
  project_uncooked uncooked{measurement_unit::meters, axis_system::y_up_x_right_z_forward};

  auto& skeleton{uncooked.add_resource<skeleton_uncooked>("rig")};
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

  add_action_clip(uncooked, "act_a", 0.0F, 1.0F, 0.55F, 0.45F);
  add_action_clip(uncooked, "act_b", 10.0F, 11.0F, -0.35F, 0.60F);
  add_action_clip(uncooked, "act_c", 20.0F, 21.0F, 0.25F, -0.50F);

  auto& graph{uncooked.add_resource<anim_graph_uncooked>("event_chain")};
  graph.set_skeleton_id("rig");

  auto& clip_a{graph.add_node<anim_graph_node_clip>()};
  clip_a.set_clip_id("act_a");
  auto& state_a{graph.add_node<anim_graph_node_state>()};
  state_a.set_name("A");
  state_a.set_pose_node(clip_a.get_id());

  auto& clip_b{graph.add_node<anim_graph_node_clip>()};
  clip_b.set_clip_id("act_b");
  auto& state_b{graph.add_node<anim_graph_node_state>()};
  state_b.set_name("B");
  state_b.set_pose_node(clip_b.get_id());

  auto& clip_c{graph.add_node<anim_graph_node_clip>()};
  clip_c.set_clip_id("act_c");
  auto& state_c{graph.add_node<anim_graph_node_state>()};
  state_c.set_name("C");
  state_c.set_pose_node(clip_c.get_id());

  auto& cond_ab{graph.add_node<anim_graph_node_state_condition>()};
  cond_ab.set_phase(0.5F);
  auto& trans_ab{graph.add_node<anim_graph_node_state_transition>()};
  trans_ab.set_condition_node(cond_ab.get_id());
  trans_ab.set_destination_state_node(state_b.get_id());
  trans_ab.set_duration_s(0.2F);
  trans_ab.set_reversible(false);
  state_a.get_out_transition_nodes().push_back(trans_ab.get_id());

  auto& cond_bc{graph.add_node<anim_graph_node_state_condition>()};
  cond_bc.set_phase(0.3F);
  auto& trans_bc{graph.add_node<anim_graph_node_state_transition>()};
  trans_bc.set_condition_node(cond_bc.get_id());
  trans_bc.set_destination_state_node(state_c.get_id());
  trans_bc.set_duration_s(0.2F);
  trans_bc.set_reversible(false);
  state_b.get_out_transition_nodes().push_back(trans_bc.get_id());

  auto& machine{graph.add_node<anim_graph_node_state_machine>()};
  machine.get_state_nodes() = {state_a.get_id(), state_b.get_id(), state_c.get_id()};
  graph.set_root_node_id(machine.get_id());

  std::vector<std::byte> buffer(16u * 1024u * 1024u);
  std::span<std::byte> bytes{buffer};
  project::cook(uncooked, bytes);
  return project{bytes};
}

pose_data play_timeline(const project& cooked, const std::vector<float>& steps)
{
  const auto* graph{cooked.get_resource<anim_graph>("event_chain")};
  const auto* skeleton_resource{cooked.get_resource<skeleton>("rig")};
  if (graph == nullptr || skeleton_resource == nullptr) {
    std::fprintf(stderr, "EVENT_TIME_DEMO_FAIL missing cooked resources\n");
    std::exit(2);
  }

  anim_graph_player player{*graph};
  skeleton_pose pose{*skeleton_resource};
  params parameters;

  // First play is initialization; it does not consume dt.
  player.play(0.0F, parameters, pose);

  for (float dt : steps) {
    player.play(dt, parameters, pose);
  }

  for (gsl::index i{0}; i < pose.get_joints_count(); ++i) {
    const transform& t{pose.get_transform_object_space(i)};
    if (!std::isfinite(t.translation.x) || !std::isfinite(t.rotation.w)) {
      std::fprintf(stderr, "EVENT_TIME_DEMO_FAIL non-finite pose at joint %lld\n",
                    static_cast<long long>(i));
      std::exit(3);
    }
  }

  return pose_data{pose};
}

float root_object_x(const pose_data& pose)
{
  return pose.object_space[0].translation.x;
}

}  // namespace

int main()
{
  const project cooked{build_chain_project()};

  // One advance covering the whole 1.25s timeline.
  const pose_data one_shot{play_timeline(cooked, {1.25F})};

  // Unequal chunks; sums to 1.25 and cuts across events and segment ends.
  const pose_data chunked{play_timeline(cooked, {0.37F, 0.23F, 0.11F, 0.29F, 0.25F})};

  // A second, differently shaped chunking (event-aligned pieces).
  const pose_data aligned{play_timeline(cooked, {0.5F, 0.2F, 0.1F, 0.3F, 0.15F})};

  const float joint_diff{one_shot.max_joint_diff(chunked)};
  const float object_diff{one_shot.max_object_diff(chunked)};
  const float aligned_object_diff{one_shot.max_object_diff(aligned)};

  std::printf("event_time demo: three-state chain A->B->C, total dt=1.25s\n");
  std::printf("  one-shot root object x = %.6f\n", root_object_x(one_shot));
  std::printf("  chunked  root object x = %.6f (steps 0.37/0.23/0.11/0.29/0.25)\n",
              root_object_x(chunked));
  std::printf("  aligned  root object x = %.6f (steps 0.5/0.2/0.1/0.3/0.15)\n",
              root_object_x(aligned));
  std::printf("  max local TRS diff   one-shot vs chunked: %.3e\n", joint_diff);
  std::printf("  max object TRS diff  one-shot vs chunked: %.3e\n", object_diff);
  std::printf("  max object TRS diff  one-shot vs aligned: %.3e\n", aligned_object_diff);

  bool ok = true;
  if (joint_diff > kCompareEps || object_diff > kCompareEps || aligned_object_diff > kCompareEps) {
    std::fprintf(stderr,
                 "EVENT_TIME_DEMO_FAIL chunked poses diverge beyond %.0e "
                 "(joint=%.3e object=%.3e aligned=%.3e)\n",
                 kCompareEps, joint_diff, object_diff, aligned_object_diff);
    ok = false;
  }

  // Sanity check of the event accounting for the chosen 1.25s timeline:
  // 0.5 to A's breakpoint + 0.2 T1 + 0.1 B to its breakpoint + 0.2 T2 = 1.0s
  // of events; C accumulated 0.2s while playing as T2's destination and then
  // keeps the remaining 0.25s, so C ends at phase 0.45 -> root x ~= 20.45.
  const float final_x{root_object_x(one_shot)};
  if (std::fabs(final_x - 20.45F) > 2.0e-3F) {
    std::fprintf(stderr, "EVENT_TIME_DEMO_FAIL unexpected final root x %.6f (expected ~20.45)\n",
                 final_x);
    ok = false;
  }

  if (!ok) {
    return 1;
  }

  std::printf("EVENT_TIME_DEMO_OK\n");
  return 0;
}
