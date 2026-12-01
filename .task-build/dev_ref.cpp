#include "Render/Software/PrtTransferSoft.h"
#include <cmath>
#include <cstdio>
#include <vector>
#include "Render/Software/ShaderProgramSoft.h"
#include "Render/Software/TextureSoft.h"
#include "Render/Software/FramebufferSoft.h"
using namespace SoftGL;

static void shBasis(const glm::dvec3 &d, double *o) {
  o[0] = 0.28209479177387814;
  o[1] = 0.4886025119029199 * d.y;
  o[2] = 0.4886025119029199 * d.z;
  o[3] = 0.4886025119029199 * d.x;
  o[4] = 1.0925484305920792 * d.x * d.y;
  o[5] = 1.0925484305920792 * d.y * d.z;
  o[6] = 0.31539156525252005 * (3 * d.z * d.z - 1);
  o[7] = 1.0925484305920792 * d.x * d.z;
  o[8] = 0.5462742152960396 * (d.x * d.x - d.y * d.y);
}

int main() {
  PrtMeshSoft mesh;
  auto add = [&](glm::dvec3 P, glm::dvec3 Na, glm::dvec3 A) {
    PrtVertexSoft v; v.position = P; v.normal = Na; v.albedo = A; mesh.vertices.push_back(v);
  };
  glm::dvec3 fn[4] = {{-1,0,-1},{1,0,-1},{1,0,1},{-1,0,1}};
  for (auto &P : fn) add(P, {0,1,0}, {0.5,0.5,0.5});
  glm::dvec3 bn[4] = {{-1,0,-1},{1,0,-1},{1,1,-1},{-1,1,-1}};
  for (auto &P : bn) add(P, {0,0,1}, {0.5,0.5,0.5});
  glm::dvec3 rn[4] = {{1,0,-1},{1,0,1},{1,1,1},{1,1,-1}};
  for (auto &P : rn) add(P, {-1,0,0}, {0.5,0.5,0.5});
  mesh.faces = {{{0,2,1}},{{0,3,2}},{{4,5,6}},{{4,6,7}},{{8,10,9}},{{8,11,10}}};

  RendererSoft r;
  PrtBakeSettings s; s.resolution = 8; s.offset = 0.01; s.farDistance = 20;
  auto baked = PrtTransferSoft::bake(r, mesh, s);

  // Independent reference: sine-weighted hemisphere integration via rays.
  auto trace = [&](glm::dvec3 o, glm::dvec3 d, size_t skip, double &t, glm::dvec3 &bary, size_t &hitFace) {
    bool any = false; double best = 0;
    for (size_t f = 0; f < mesh.faces.size(); f++) {
      auto &F = mesh.faces[f];
      if (F[0]==skip||F[1]==skip||F[2]==skip) continue;  // exclude faces containing i
      glm::dvec3 a=mesh.vertices[F[0]].position,b=mesh.vertices[F[1]].position,c=mesh.vertices[F[2]].position;
      glm::dvec3 e1=b-a,e2=c-a,pv=glm::cross(d,e2); double det=glm::dot(e1,pv);
      if(std::abs(det)<1e-12) continue; double inv=1.0/det; glm::dvec3 tv=o-a;
      double u=glm::dot(tv,pv)*inv; if(u<0||u>1) continue;
      glm::dvec3 qv=glm::cross(tv,e1); double v=glm::dot(d,qv)*inv; if(v<0||u+v>1) continue;
      double tt=glm::dot(e2,qv)*inv; if(tt<=0) continue;
      if(!any||tt<best){any=true;best=tt;bary=glm::dvec3(1-u-v,u,v);hitFace=f;}
    }
    t=best; return any;
  };

  const int S = 512;
  for (size_t i = 0; i < mesh.vertices.size(); i++) {
    glm::dvec3 N = glm::normalize(mesh.vertices[i].normal);
    glm::dvec3 o = mesh.vertices[i].position + 0.01 * N;
    glm::dvec3 A = std::fabs(N.y)<0.9 ? glm::dvec3(0,1,0) : glm::dvec3(1,0,0);
    glm::dvec3 T = glm::normalize(glm::cross(A,N)), B = glm::cross(N,T);
    std::vector<double> G(mesh.vertices.size(),0.0);
    std::array<double,9> sky{};
    double tot=0;
    for(int a=0;a<S;a++)for(int b=0;b<S;b++){
      double u=(a+0.5)/S,v=(b+0.5)/S;
      double rr=std::sqrt(u),phi=2*M_PI*v;
      double x=rr*std::cos(phi),y=rr*std::sin(phi),z=std::sqrt(std::max(0.0,1-x*x-y*y));
      glm::dvec3 d=glm::normalize(x*T+y*B+z*N);
      double w=1.0/(S*S); tot+=w;
      double t; glm::dvec3 bary; size_t hf=0;
      if(trace(o,d,i,t,bary,hf)){
        auto&F=mesh.faces[hf];
        glm::dvec3 p0=mesh.vertices[F[0]].position,p1=mesh.vertices[F[1]].position,p2=mesh.vertices[F[2]].position;
        glm::dvec3 pn=glm::cross(p1-p0,p2-p0);
        if(glm::dot(pn,d)<0){ for(int c=0;c<3;c++) G[F[c]]+=bary[c]*w; }
      } else { double sh[9]; shBasis(d,sh); for(int k=0;k<9;k++) sky[k]+=w*sh[k]; }
    }
    double gsum=0; for(double g:G)gsum+=g;
    printf("i=%zu Gsum=%.4f bakedG=%.4f sky0=%.5f bakedSky0=%.5f shDiff=%.5f\n",i,gsum,
      [&]{double t=0;for(size_t j=0;j<mesh.vertices.size();j++)t+=baked->coupling(i,j);return t;}(),
      sky[0],baked->sky(i)[0],
      [&]{double mx=0;auto b=baked->sky(i);for(int k=0;k<9;k++)mx=std::max(mx,std::fabs(b[k]-sky[k]));return mx;}());
  }
}
