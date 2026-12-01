#include "Render/Software/PrtTransferSoft.h"
#include <cmath>
#include "checks/fixture.hpp"
int main(){
 fixture::Target target;auto &renderer=target.r;
 SoftGL::PrtMeshSoft m;
 m.vertices={{{-.5, -.5, .5},{0,0,1},{.5,.5,.5}},{{.5,-.5,.5},{0,0,1},{.5,.5,.5}},{{0,.5,.5},{0,0,1},{.5,.5,.5}}};
 m.faces={{{0,1,2}}}; SoftGL::PrtBakeSettings settings;settings.resolution=4;settings.farDistance=10;
 auto p=SoftGL::PrtTransferSoft::bake(renderer,m,settings);
 if(!p||p->vertexCount()!=3)return 31;
 std::array<glm::dvec3,9> env{};env[0]=glm::dvec3(3.544907701811032);
 auto c=p->evaluate(0,env);if(glm::length(c-glm::dvec3(.5))>1e-8)return 32;
 auto changed=p->editAlbedos({{0,glm::dvec3(.25)}});
 if(!changed||glm::length(changed->evaluate(0,env)-glm::dvec3(.25))>1e-8||glm::length(p->evaluate(0,env)-glm::dvec3(.5))>1e-8)return 33;
 auto work=changed->stats();if(work.captured_views||work.full_factorizations||work.update_rank!=1)return 34;
 p->draw(renderer,glm::mat4(1),env);auto pixel=target.pixel(8,6);
 if(std::abs(int(pixel.r)-127)>2||std::abs(int(pixel.g)-127)>2||std::abs(int(pixel.b)-127)>2)return 35;
 target.triangle(.25f);pixel=target.pixel(8,6);if(pixel.r!=255||pixel.g!=0||pixel.b!=0)return 36;
}
