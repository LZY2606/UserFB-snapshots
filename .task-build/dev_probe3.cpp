#include "Render/Software/PrtTransferSoft.h"
#include <cmath>
#include <cstdio>
#include "checks/fixture.hpp"
using namespace SoftGL;
int main(){
 fixture::Target target;auto &renderer=target.r;
 PrtMeshSoft m;
 m.vertices={{{-.5,-.5,.5},{0,0,1},{.5,.5,.5}},{{.5,-.5,.5},{0,0,1},{.5,.5,.5}},{{0,.5,.5},{0,0,1},{.5,.5,.5}}};
 m.faces={{{0,1,2}}}; PrtBakeSettings settings;settings.resolution=4;settings.farDistance=10;
 auto p=PrtTransferSoft::bake(renderer,m,settings);
 for(size_t i=0;i<3;i++){
   auto s=p->sky(i); double ss=0; for(double v:s) ss+=v;
   double g=0; for(size_t j=0;j<3;j++) g+=p->coupling(i,j);
   printf("i=%zu sky0=%.6f skysum=%.6f g=%.6f  sky:",i,s[0],ss,g);
   for(double v:s) printf(" %.4f",v); printf("\n");
 }
}
