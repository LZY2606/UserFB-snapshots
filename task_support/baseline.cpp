#include "SkeletalAnimation/SkeletalModel.h"
#include <cmath>
#include <cstdio>
using namespace SA;
static bool near3(const glm::vec3&a,const glm::vec3&b){for(int i=0;i<3;++i)if(!std::isfinite(a[i])||!std::isfinite(b[i])||std::fabs(a[i]-b[i])>2e-5)return false;return true;}
int main(){SkeletalModel m;auto&s=m.GetSkeleton();s.Bones.resize(2);for(unsigned i=0;i<2;++i){auto&b=s.Bones[i];b.Name=i?"child":"root";b.NodeTransform=glm::mat4(1);b.OffsetMatrix=glm::mat4(1);b.FinalTransformation=glm::mat4(1);b.NumChildren=0;b.pChildren=nullptr;b.NumWeights=0;b.pWeights=nullptr;}
 s.Bones[0].NumChildren=1;s.Bones[0].pChildren=new unsigned[1]{1};s.Bones[1].NodeTransform[3][1]=2;s.Bones[1].OffsetMatrix[3][1]=-2;s.Bones[1].NumWeights=1;s.Bones[1].pWeights=new sWeight[1]{{0,1}};
 sAnimatedMesh mesh={};mesh.NumVertices=1;mesh.pVertices=new glm::vec3[1]{glm::vec3(2,1,0)};mesh.pNormals=new glm::vec3[1]{glm::vec3(0,1,0)};mesh.pTransformedVertices=new glm::vec3[1];mesh.pTransformedNormals=new glm::vec3[1];m.AddMesh(mesh);
 auto&a=m.GetAnimation();a.Duration=2;a.TicksPerSecond=1;sNodeAnimation c;c.Name="root";c.PositionKeys.push_back({glm::vec3(1,0,0),0});c.PositionKeys.push_back({glm::vec3(3,0,0),2});const double pi=std::acos(-1.0);c.RotationKeys.push_back({glm::quat(1,0,0,0),0});c.RotationKeys.push_back({glm::quat(float(std::cos(pi/4)),0,0,float(std::sin(pi/4))),2});a.NodeAnimations.push_back(c);
 glm::mat4 inv(1);inv[3][0]=-.5;m.SetGlobalInverseTransform(inv);m.Update(.5f);const double co=std::cos(pi/8),si=std::sin(pi/8);glm::vec3 want(float(1+2*co-si),float(2*si+co),0),normal(float(-si),float(co),0);
 if(!near3(m.GetMesh(0).pTransformedVertices[0],want)||!near3(m.GetMesh(0).pTransformedNormals[0],normal))return 2;
 m.Update(0);if(!near3(m.GetMesh(0).pTransformedVertices[0],want))return 3;
 std::printf("BASELINE_ANIMATION_SKIN_OK joints=2 x=%.6f y=%.6f inverse_bind=1 zero_step=1\n",m.GetMesh(0).pTransformedVertices[0].x,m.GetMesh(0).pTransformedVertices[0].y);
 m.Clear();if(m.GetNumMeshes()!=0||!m.GetSkeleton().Bones.empty())return 4;std::puts("BASELINE_CLEAR_OK");return 0;}
