#include "Render/Software/PrtTransferSoft.h"
#include <cmath>
#include <cstdio>
#include <vector>
#include "Render/Software/ShaderProgramSoft.h"
#include "Render/Software/TextureSoft.h"
#include "Render/Software/FramebufferSoft.h"
using namespace SoftGL;

// Temporary: dump the capture of one vertex/view by re-implementing only the
// public path is not possible; instead print sky/G with a slightly different
// offset to see whether the origin is the issue.
int main(){
  PrtMeshSoft mesh;
  auto add=[&](glm::dvec3 P,glm::dvec3 N,glm::dvec3 A){PrtVertexSoft v;v.position=P;v.normal=N;v.albedo=A;mesh.vertices.push_back(v);};
  add({-1,0,-1},{0,1,0},{0.5,0.5,0.5});
  add({ 1,0,-1},{0,1,0},{0.5,0.5,0.5});
  add({ 1,0, 1},{0,1,0},{0.5,0.5,0.5});
  add({-1,0, 1},{0,1,0},{0.5,0.5,0.5});
  mesh.faces={{{0,2,1}},{{0,3,2}}};
  add({-0.5,1.2,-0.3},{0,-1,0.4},{0.5,0.5,0.5});
  add({ 0.5,1.2,-0.3},{0,-1,0.4},{0.5,0.5,0.5});
  add({ 0.5,1.0, 0.5},{0,-1,0.4},{0.5,0.5,0.5});
  add({-0.5,1.0, 0.5},{0,-1,0.4},{0.5,0.5,0.5});
  mesh.faces.push_back({4,6,5});
  mesh.faces.push_back({4,7,6});

  for (double off : {0.01, 0.02, 0.05, 0.1}) {
    RendererSoft r;
    PrtBakeSettings s; s.resolution=16; s.offset=off; s.farDistance=20;
    auto b=PrtTransferSoft::bake(r,mesh,s);
    printf("off=%.3f i=4 G:",off);
    for(size_t j=0;j<8;j++) if(b->coupling(4,j)>1e-3) printf(" %.3f",b->coupling(4,j));
    printf("  sky0=%.4f\n",b->sky(4)[0]);
  }
}
