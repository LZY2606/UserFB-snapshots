#pragma once
#include <eely/clip/clip.h>
#include <eely/project/project.h>
#include <eely/project/project_uncooked.h>
#include <eely/skeleton/skeleton_uncooked.h>
#include <eely/skeleton/skeleton_pose.h>
#include <eely/clip/clip_uncooked.h>
#include <eely/anim_graph/anim_graph_uncooked.h>
#include <eely/anim_graph/anim_graph_node_clip.h>
#include <eely/anim_graph/anim_graph_node_state.h>
#include <eely/anim_graph/anim_graph_node_state_machine.h>
#include <eely/anim_graph/anim_graph_node_state_transition.h>
#include <eely/anim_graph/anim_graph_node_state_condition.h>
#include <eely/anim_graph/anim_graph_player.h>
#include <eely/params/params.h>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <vector>
namespace witness {
using namespace eely;
inline void need(bool b,const char* why) {if(!b)throw std::runtime_error(why);}
inline project make_project() {
 project_uncooked input{measurement_unit::meters,axis_system::y_up_x_right_z_forward};
 auto& sk=input.add_resource<skeleton_uncooked>("rig");
 sk.get_joints()={{.id="root",.parent_index=std::nullopt,.rest_pose_transform={}},
 {.id="child",.parent_index=0,.rest_pose_transform={.translation={0,1,0}}}};
 for(int i=0;i<2;++i) {
  auto& c=input.add_resource<clip_uncooked>(i==0?"a":"b");c.set_target_skeleton_id("rig");c.set_compression_scheme(clip_compression_scheme::fixed);
  float x=i*10.0F;
  c.set_tracks({{.joint_id="root",.keys={{0.0F,{.translation=float3{x,0,0}}},{1.0F,{.translation=float3{x+1,0,0}}}}},
   {.joint_id="child",.keys={{0.0F,{.translation=float3{0,1,0}}},{1.0F,{.translation=float3{0,2,0}}}}}});
 }
 auto& g=input.add_resource<anim_graph_uncooked>("graph");g.set_skeleton_id("rig");
 auto& ca=g.add_node<anim_graph_node_clip>();ca.set_clip_id("a");
 auto& cb=g.add_node<anim_graph_node_clip>();cb.set_clip_id("b");
 auto& a=g.add_node<anim_graph_node_state>();a.set_name("A");a.set_pose_node(ca.get_id());
 auto& b=g.add_node<anim_graph_node_state>();b.set_name("B");b.set_pose_node(cb.get_id());
 auto& cond=g.add_node<anim_graph_node_state_condition>();cond.set_phase(.5F);
 auto& tr=g.add_node<anim_graph_node_state_transition>();tr.set_condition_node(cond.get_id());tr.set_destination_state_node(b.get_id());tr.set_duration_s(.2F);tr.set_reversible(false);
 a.get_out_transition_nodes().push_back(tr.get_id());
 auto& sm=g.add_node<anim_graph_node_state_machine>();sm.get_state_nodes()={a.get_id(),b.get_id()};g.set_root_node_id(sm.get_id());
 std::vector<std::byte> buffer(1024*1024);std::span<std::byte> bytes{buffer};project::cook(input,bytes);return project{bytes};
}
inline float finite_pose(const skeleton_pose& pose) {
 for(int i=0;i<2;++i){const auto& t=pose.get_transform_object_space(i);
  const float v[]={t.translation.x,t.translation.y,t.translation.z,t.rotation.x,t.rotation.y,t.rotation.z,t.rotation.w,t.scale.x,t.scale.y,t.scale.z};
  for(float x:v)need(std::isfinite(x),"FINITE_POSE_REJECTED");}
 return pose.get_transform_object_space(0).translation.x;
}
inline float run(const project& p,const std::vector<float>& steps) {
 auto* g=p.get_resource<anim_graph>("graph");auto* s=p.get_resource<skeleton>("rig");need(g&&s,"assets");
 anim_graph_player player{*g};skeleton_pose pose{*s};params ps;player.play(0,ps,pose);
 for(float dt:steps)player.play(dt,ps,pose);return finite_pose(pose);
}
}
