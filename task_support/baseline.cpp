#include <cmath>
#include <iostream>
#include <stdexcept>
#include "animation.h"
#include "character.h"
static void check(bool v){if(!v)throw std::runtime_error("baseline assertion");}
int main(){
 database db;db.bone_positions.resize(128,3);db.features.resize(128,1);db.features_offset.resize(1);db.features_scale.resize(1);
 db.features_offset(0)=0;db.features_scale(0)=1;db.range_starts.resize(1);db.range_stops.resize(1);db.range_starts(0)=0;db.range_stops(0)=128;
 for(int i=0;i<128;i++)db.features(i,0)=float(i);
 database_build_bounds(db);array1d<float> q(1);q(0)=47.3f;int index=-1;float cost=FLT_MAX;
 database_search(index,cost,db,q,0,0,0);check(index==47);check(std::abs(cost-.09f)<1e-4);
 array1d<vec3> pos(3);pos(0)=vec3();pos(1)=vec3(0,1,0);pos(2)=vec3(1,0,0);
 array1d<quat> rot(3);rot.set(quat());array1d<int> parents(3);parents(0)=-1;parents(1)=0;parents(2)=1;
 vec3 hand;quat hand_rot;forward_kinematics(hand,hand_rot,pos,rot,parents,2);check(length(hand-vec3(1,1,0))<1e-6);
 array1d<vec3> rest(1),out(1),rest_bones(3),anim_bones(3);rest(0)=vec3(1,1,0);rest_bones(0)=vec3();rest_bones(1)=vec3(0,1,0);rest_bones(2)=vec3(1,1,0);anim_bones=rest_bones;anim_bones(2)=vec3(2,1,0);
 array2d<float> weights(1,1);weights(0,0)=1;array2d<unsigned short> indices(1,1);indices(0,0)=2;
 linear_blend_skinning_positions(out,rest,weights,indices,rest_bones,rot,anim_bones,rot);check(length(out(0)-vec3(2,1,0))<1e-6);
 array1d<vec3> op(3),ov(3),oa(3);array1d<quat> oq(3);vec3 sp,dp;quat sr,dr;
 inertialize_pose_reset(op,ov,oq,oa,sp,sr,dp,dr,vec3(3,0,0),quat());check(length(sp-vec3(3,0,0))<1e-6);check(length(op(2))<1e-6);
 float damp=damper_exact(0.0f,1.0f,.1f,.1f);check(damp>.49f&&damp<.51f);
 std::cout<<"BASELINE_OK search=47 cost=0.09 fk=1,1,0 skin=2,1,0 inertia=reset\n";
}
