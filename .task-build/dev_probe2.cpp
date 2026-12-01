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
 std::array<glm::dvec3,9> env{};env[0]=glm::dvec3(3.544907701811032);
 for(int ty=0;ty<13;ty++){for(int tx=0;tx<17;tx++){auto px=target.pixel(tx,ty);printf("%3d ",px.r);}printf("\n");}
 p->draw(renderer,glm::mat4(1),env);
 printf("after draw\n");
 for(int ty=0;ty<13;ty++){for(int tx=0;tx<17;tx++){auto px=target.pixel(tx,ty);printf("%3d ",px.r);}printf("\n");}
}
