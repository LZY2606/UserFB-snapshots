#pragma once
/* Input construction only. This does not solve balance. */
#include "SkeletalAnimation/SkeletalModel.h"
inline void make_balance_caller_fixture(SA::SkeletalModel& m){
 auto&s=m.GetSkeleton();s.Bones.resize(1);auto&b=s.Bones[0];b.Name="root";b.NodeTransform=glm::mat4(1);b.OffsetMatrix=glm::mat4(1);b.OffsetMatrix[3][0]=-1;b.FinalTransformation=glm::mat4(1);b.NumChildren=0;b.pChildren=nullptr;b.NumWeights=1;b.pWeights=new SA::sWeight[1]{{0,1}};
 SA::sAnimatedMesh mesh={};mesh.NumVertices=1;mesh.pVertices=new glm::vec3[1]{glm::vec3(2,2,3)};mesh.pNormals=new glm::vec3[1]{glm::vec3(0,1,0)};mesh.pTransformedVertices=new glm::vec3[1]{glm::vec3(77)};mesh.pTransformedNormals=new glm::vec3[1]{glm::vec3(77)};m.AddMesh(mesh);m.GetAnimation().Duration=1;m.GetAnimation().TicksPerSecond=1;
}
