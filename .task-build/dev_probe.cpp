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
 printf("verts=%zu stats views=%zu fact=%zu\n",p->vertexCount(),p->stats().captured_views,p->stats().full_factorizations);
 for(size_t i=0;i<3;i++){auto b=p->sky(i);printf("sky[%zu]=%.6f %.6f\n",i,b[0],b[6]);}
 std::array<glm::dvec3,9> env{};env[0]=glm::dvec3(3.544907701811032);
 for(size_t i=0;i<3;i++){auto c=p->evaluate(i,env);printf("eval[%zu]=%.6f %.6f %.6f\n",i,c.x,c.y,c.z);}
 auto changed=p->editAlbedos({{0,glm::dvec3(.25)}});
 printf("edited rank=%zu views=%zu fact=%zu eval=%.6f old=%.6f\n",changed->stats().update_rank,changed->stats().captured_views,changed->stats().full_factorizations,changed->evaluate(0,env).x,p->evaluate(0,env).x);
 p->draw(renderer,glm::mat4(1),env);
 auto pixel=target.pixel(8,6);
 printf("pixel=%d %d %d %d depth=%.3f\n",pixel.r,pixel.g,pixel.b,pixel.a,target.z(8,6));
}
