/* Fixed API caller. Contains no balance implementation. */
#include "SkeletalAnimation/Balance.h"
#include "SkeletalAnimation/SkeletalModel.h"
#include "task_support/fixture.h"
#include <cmath>
#include <cstdio>
#define NEED(x) do{if(!(x)){std::fprintf(stderr,"BALANCE_API_CONSUMER_FAIL line=%d %s\n",__LINE__,#x);return 71;}}while(0)
static bool close(double a,double b){return std::isfinite(a)&&std::isfinite(b)&&std::fabs(a-b)<2e-5;}
int main(){SA::SkeletalModel m;make_balance_caller_fixture(m);SA::BalanceConfig c;c.objectToWorld=glm::dmat4(1);c.gravity=glm::dvec3(0,-10,0);c.forceWeight=1;c.tolerance=1e-5;c.maxIterations=80;
 c.masses.push_back({0,glm::dvec3(0),1});c.contacts.push_back({0,glm::dvec3(0),glm::dvec3(0),glm::dvec3(0,1,0),glm::dvec3(1,0,0),glm::dvec3(0,0,-1),1});SA::BalanceResult r;
 NEED(m.UpdateBalanced(0,c,r));NEED(r.angles.empty());NEED(r.forces.size()==1);NEED(r.equalityMultipliers.size()==9);NEED(r.inequalityMultipliers.size()==5);
 for(unsigned i=0;i<3;++i){NEED(close(r.forces[0][i],i==1?10:0));NEED(close(r.worldCenterOfMass[i],0));}
 for(double v:r.equalityMultipliers)NEED(std::isfinite(v));for(double v:r.inequalityMultipliers)NEED(close(v,0));NEED(close(r.equalityMultipliers[3],0));NEED(close(r.equalityMultipliers[4],-20));NEED(close(r.equalityMultipliers[5],0));
 NEED(close(r.objective,100));const double residuals[]={r.equalityInf,r.violationInf,r.stationarityInf,r.complementarityInf};for(double v:residuals){NEED(std::isfinite(v));NEED(v>=0&&v<=c.tolerance);}NEED(r.iterations<=c.maxIterations);
 const auto&mat=m.GetSkeleton().Bones[0].FinalTransformation;for(int col=0;col<4;++col)for(int row=0;row<4;++row)NEED(close(mat[col][row],col==3&&row==0?-1:(col==row?1:0)));
 const auto&mesh=m.GetMesh(0);const double want[]={1,2,3};for(int i=0;i<3;++i){NEED(close(mesh.pTransformedVertices[0][i],want[i]));NEED(close(mesh.pTransformedNormals[0][i],i==1?1:0));}
 std::puts("SA_BALANCE_API_OK");return 0;}
