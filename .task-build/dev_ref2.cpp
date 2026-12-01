#include "Render/Software/PrtTransferSoft.h"
#include <cmath>
#include <cstdio>
#include <vector>
#include "Render/Software/ShaderProgramSoft.h"
#include "Render/Software/TextureSoft.h"
#include "Render/Software/FramebufferSoft.h"
using namespace SoftGL;

static void shBasis(const glm::dvec3 &d, double *o) {
  o[0] = 0.28209479177387814; o[1] = 0.4886025119029199*d.y; o[2] = 0.4886025119029199*d.z;
  o[3] = 0.4886025119029199*d.x; o[4] = 1.0925484305920792*d.x*d.y; o[5] = 1.0925484305920792*d.y*d.z;
  o[6] = 0.31539156525252005*(3*d.z*d.z-1); o[7] = 1.0925484305920792*d.x*d.z;
  o[8] = 0.5462742152960396*(d.x*d.x-d.y*d.y);
}

int main(){
  PrtMeshSoft mesh;
  auto add=[&](glm::dvec3 P,glm::dvec3 N,glm::dvec3 A){PrtVertexSoft v;v.position=P;v.normal=N;v.albedo=A;mesh.vertices.push_back(v);};
  // Receiver quad at y=0: verts 0..3, normal +y
  add({-1,0,-1},{0,1,0},{0.5,0.5,0.5});
  add({ 1,0,-1},{0,1,0},{0.5,0.5,0.5});
  add({ 1,0, 1},{0,1,0},{0.5,0.5,0.5});
  add({-1,0, 1},{0,1,0},{0.5,0.5,0.5});
  mesh.faces={{{0,2,1}},{{0,3,2}}};
  // Occluder quad above, tilted, verts 4..7, normal -y-ish
  add({-0.5,1.2,-0.3},{0,-1,0.4},{0.5,0.5,0.5});
  add({ 0.5,1.2,-0.3},{0,-1,0.4},{0.5,0.5,0.5});
  add({ 0.5,1.0, 0.5},{0,-1,0.4},{0.5,0.5,0.5});
  add({-0.5,1.0, 0.5},{0,-1,0.4},{0.5,0.5,0.5});
  mesh.faces.push_back({4,6,5});
  mesh.faces.push_back({4,7,6});

  RendererSoft r;
  PrtBakeSettings s; s.resolution=16; s.offset=0.01; s.farDistance=20;
  auto baked=PrtTransferSoft::bake(r,mesh,s);

  auto trace=[&](glm::dvec3 o,glm::dvec3 d,size_t skip,double&t,glm::dvec3&bary,size_t&hf){
    bool any=false;double best=0;
    for(size_t f=0;f<mesh.faces.size();f++){auto&F=mesh.faces[f];
      if(F[0]==skip||F[1]==skip||F[2]==skip)continue;
      glm::dvec3 a=mesh.vertices[F[0]].position,b=mesh.vertices[F[1]].position,c=mesh.vertices[F[2]].position;
      glm::dvec3 e1=b-a,e2=c-a,pv=glm::cross(d,e2);double det=glm::dot(e1,pv);
      if(std::abs(det)<1e-12)continue;double inv=1/det;glm::dvec3 tv=o-a;
      double u=glm::dot(tv,pv)*inv;if(u<0||u>1)continue;
      glm::dvec3 qv=glm::cross(tv,e1);double v=glm::dot(d,qv)*inv;if(v<0||u+v>1)continue;
      double tt=glm::dot(e2,qv)*inv;if(tt<=0)continue;
      if(!any||tt<best){any=true;best=tt;bary=glm::dvec3(1-u-v,u,v);hf=f;}
    } t=best;return any;
  };

  const int S=512;
  for(size_t i=0;i<mesh.vertices.size();i++){
    glm::dvec3 N=glm::normalize(mesh.vertices[i].normal);
    glm::dvec3 o=mesh.vertices[i].position+0.01*N;
    glm::dvec3 A=std::fabs(N.y)<0.9?glm::dvec3(0,1,0):glm::dvec3(1,0,0);
    glm::dvec3 T=glm::normalize(glm::cross(A,N)),B=glm::cross(N,T);
    std::vector<double> G(mesh.vertices.size(),0.0);std::array<double,9> sky{};
    for(int a=0;a<S;a++)for(int b=0;b<S;b++){
      double u=(a+0.5)/S,v=(b+0.5)/S,rr=std::sqrt(u),phi=2*M_PI*v;
      double x=rr*std::cos(phi),y=rr*std::sin(phi),z=std::sqrt(std::max(0.0,1-x*x-y*y));
      glm::dvec3 d=glm::normalize(x*T+y*B+z*N);double w=1.0/(S*S);
      double t;glm::dvec3 bary;size_t hf=0;
      if(trace(o,d,i,t,bary,hf)){
        auto&F=mesh.faces[hf];
        glm::dvec3 p0=mesh.vertices[F[0]].position,p1=mesh.vertices[F[1]].position,p2=mesh.vertices[F[2]].position;
        if(glm::dot(glm::cross(p1-p0,p2-p0),d)<0){for(int c=0;c<3;c++)G[F[c]]+=bary[c]*w;}
      } else {double sh[9];shBasis(d,sh);for(int k=0;k<9;k++)sky[k]+=w*sh[k];}
    }
    double gerr=0;for(size_t j=0;j<mesh.vertices.size();j++)gerr=std::max(gerr,std::fabs(G[j]-baked->coupling(i,j)));
    double serr=0;auto bs=baked->sky(i);for(int k=0;k<9;k++)serr=std::max(serr,std::fabs(bs[k]-sky[k]));
    printf("i=%zu Gerr=%.5f skyerr=%.5f  G:",i,gerr,serr);
    for(size_t j=0;j<mesh.vertices.size();j++)if(G[j]>1e-3||baked->coupling(i,j)>1e-3)printf(" %.4f/%.4f",baked->coupling(i,j),G[j]);
    printf("\n");
  }
}
