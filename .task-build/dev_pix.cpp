#include "Render/Software/PrtTransferSoft.h"
#include <cmath>
#include <cstdio>
#include "checks/fixture.hpp"
using namespace SoftGL;

int main(){
  PrtMeshSoft mesh;
  auto add=[&](glm::dvec3 P,glm::dvec3 N){PrtVertexSoft v;v.position=P;v.normal=N;v.albedo={0.5,0.5,0.5};mesh.vertices.push_back(v);};
  add({-1.0,0,-1.0},{0,1,0}); add({1.0,0,-1.0},{0,1,0}); add({0.0,0,1.0},{0,1,0});
  mesh.faces.push_back({0,1,2});
  add({-0.4,1.3,-0.3},{0,-1,0}); add({0.7,1.3,-0.3},{0,-1,0}); add({-0.1,1.2,0.8},{0,-1,0});
  mesh.faces.push_back({3,4,5});
  // vertex 0: origin, N=+y, T from A=(0,1,0) -> A x N = 0 -> use (1,0,0)? abs(N.y)=1>=0.9 -> (1,0,0)
  // T=normalize((1,0,0)x(0,1,0))=(0,0,1); B=NxT=(0,1,0)x(0,0,1)=(1,0,0)
  glm::dvec3 N={0,1,0}, T={0,0,1}, B={1,0,0};
  glm::dvec3 origin={-1.0,0.01,-1.0};
  // pixel x=12,y=0 at R=16 -> u=(25)/16-1=0.5625, v=(1)/16-1=-0.9375
  for (auto [x,y] : {std::pair<int,int>{12,0},{13,0},{14,1},{3,8}}) {
    double u=(2.0*x+1)/16-1, v=(2.0*y+1)/16-1;
    glm::dvec3 d=glm::normalize(N+u*T+v*B);
    double best=1e9; int hit=-1; glm::dvec3 bary;
    for(size_t f=0;f<mesh.faces.size();f++){auto&F=mesh.faces[f];
      glm::dvec3 a=mesh.vertices[F[0]].position,b=mesh.vertices[F[1]].position,c=mesh.vertices[F[2]].position;
      glm::dvec3 e1=b-a,e2=c-a,pv=glm::cross(d,e2);double det=glm::dot(e1,pv);
      if(std::abs(det)<1e-12)continue;double inv=1/det;glm::dvec3 tv=origin-a;
      double uu=glm::dot(tv,pv)*inv;if(uu<0||uu>1)continue;
      glm::dvec3 qv=glm::cross(tv,e1);double vv=glm::dot(d,qv)*inv;if(vv<0||uu+vv>1)continue;
      double tt=glm::dot(e2,qv)*inv;if(tt<=0)continue;
      if(tt<best){best=tt;hit=(int)f;bary={1-uu-vv,uu,vv};}
    }
    printf("px(%d,%d) u=%.3f v=%.3f dir=%.3f %.3f %.3f -> face %d bary=%.3f %.3f %.3f t=%.3f\n",x,y,u,v,d.x,d.y,d.z,hit,bary.x,bary.y,bary.z,best);
  }
}
