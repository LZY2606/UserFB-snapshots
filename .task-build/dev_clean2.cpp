#include "Render/Software/PrtTransferSoft.h"
#include <cmath>
#include <cstdio>
#include <vector>
#include "Render/Software/ShaderProgramSoft.h"
#include "Render/Software/TextureSoft.h"
#include "Render/Software/FramebufferSoft.h"
using namespace SoftGL;

static void shBasis(const glm::dvec3 &d, double *o) {
  o[0]=0.28209479177387814; o[1]=0.4886025119029199*d.y; o[2]=0.4886025119029199*d.z;
  o[3]=0.4886025119029199*d.x; o[4]=1.0925484305920792*d.x*d.y; o[5]=1.0925484305920792*d.y*d.z;
  o[6]=0.31539156525252005*(3*d.z*d.z-1); o[7]=1.0925484305920792*d.x*d.z;
  o[8]=0.5462742152960396*(d.x*d.x-d.y*d.y);
}

int main(){
  PrtMeshSoft mesh;
  auto add=[&](glm::dvec3 P,glm::dvec3 N){PrtVertexSoft v;v.position=P;v.normal=N;v.albedo={0.5,0.5,0.5};mesh.vertices.push_back(v);};
  // Receiver: horizontal quad at y=0, 4 separate verts (0..3), normal +y.
  add({-1,0,-1},{0,1,0}); add({1,0,-1},{0,1,0}); add({1,0,1},{0,1,0}); add({-1,0,1},{0,1,0});
  mesh.faces.push_back({0,2,1}); mesh.faces.push_back({0,3,2});
  // Occluder: vertical quad above, 4 verts (4..7), normal -z-facing (toward receiver)
  add({-0.6,1.6,-0.4},{0,0,1}); add({0.6,1.6,-0.4},{0,0,1}); add({0.6,0.9,-0.4},{0,0,1}); add({-0.6,0.9,-0.4},{0,0,1});
  mesh.faces.push_back({4,6,5}); mesh.faces.push_back({4,7,6});

  RendererSoft r;
  PrtBakeSettings s; s.resolution=16; s.offset=0.01; s.farDistance=20;
  auto baked=PrtTransferSoft::bake(r,mesh,s);
  const unsigned R=s.resolution;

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

  for(size_t i=0;i<mesh.vertices.size();i++){
    glm::dvec3 N=glm::normalize(mesh.vertices[i].normal);
    glm::dvec3 o=mesh.vertices[i].position+0.01*N;
    glm::dvec3 A=std::fabs(N.y)<0.9?glm::dvec3(0,1,0):glm::dvec3(1,0,0);
    glm::dvec3 T=glm::normalize(glm::cross(A,N)),B=glm::cross(N,T);
    struct V{glm::dvec3 F,r,u;bool front;} views[5]={{N,T,B,true},{T,glm::cross(N,T),N,false},{-T,glm::cross(N,-T),N,false},{B,glm::cross(N,B),N,false},{-B,glm::cross(N,-B),N,false}};
    std::array<std::vector<double>,5> wts; std::array<std::vector<glm::dvec3>,5> dirs;
    double total=0;
    for(int vi=0;vi<5;vi++){auto&vw=views[vi];wts[vi].assign(R*R,0);dirs[vi].assign(R*R,glm::dvec3(0));
      for(unsigned y=0;y<R;y++){if(!vw.front&&y<R/2)continue;for(unsigned x=0;x<R;x++){
        double u=(2.0*x+1)/R-1, v=(2.0*y+1)/R-1;
        if(vw.front){dirs[vi][y*R+x]=glm::normalize(vw.F+u*vw.r+v*vw.u);wts[vi][y*R+x]=4.0/(R*R*M_PI*std::pow(1+u*u+v*v,2.0));}
        else{double z=v;dirs[vi][y*R+x]=glm::normalize(vw.F+u*vw.r+z*N);wts[vi][y*R+x]=std::max(0.0,4*z/(R*R*M_PI*std::pow(1+u*u+z*z,2.0)));}
        total+=wts[vi][y*R+x];
      }}}
    std::vector<double> G(mesh.vertices.size(),0.0);std::array<double,9> sky{}; double refAcc[3]={0,0,0};
    for(int vi=0;vi<5;vi++)for(unsigned p=0;p<R*R;p++){
      double w=wts[vi][p]/total; if(!(w>0))continue; auto d=dirs[vi][p];
      double t;glm::dvec3 bary;size_t hf=0;
      if(trace(o,d,i,t,bary,hf)){
        auto&F=mesh.faces[hf];
        glm::dvec3 p0=mesh.vertices[F[0]].position,p1=mesh.vertices[F[1]].position,p2=mesh.vertices[F[2]].position;
        double nd=glm::dot(glm::cross(p1-p0,p2-p0),d);
        static int rc6=0;
        if(i==6){ if(nd<0) refAcc[0]+=w; else refAcc[1]+=w; if(rc6<6){rc6++; fprintf(stderr,"ref6 p=%u face=%zu bary=%.3f %.3f %.3f dir=%.3f %.3f %.3f\n",p,hf,bary.x,bary.y,bary.z,d.x,d.y,d.z);} }
        if(nd<0){for(int c=0;c<3;c++)G[F[c]]+=bary[c]*w;}
      } else {double sh[9];shBasis(d,sh);for(int k=0;k<9;k++)sky[k]+=w*sh[k]; if(i==6)refAcc[2]+=w;}
    }
    double gerr=0;for(size_t j=0;j<mesh.vertices.size();j++)gerr=std::max(gerr,std::fabs(G[j]-baked->coupling(i,j)));
    double serr=0;auto bs=baked->sky(i);for(int k=0;k<9;k++)serr=std::max(serr,std::fabs(bs[k]-sky[k]));
    printf("i=%zu Gerr=%.6f skyerr=%.6f ref:",i,gerr,serr);
    for(size_t j=0;j<mesh.vertices.size();j++)printf(" %.4f",G[j]);
    printf("  baked:");
    for(size_t j=0;j<mesh.vertices.size();j++)printf(" %.4f",baked->coupling(i,j));
    printf("\n");
    if(i==6) printf("   refAcc front=%.4f back=%.4f bg=%.4f\n",refAcc[0],refAcc[1],refAcc[2]);
    { auto bs2=baked->sky(i); printf("   refSky:"); for(int k=0;k<9;k++)printf(" %.4f",sky[k]);
      printf("\n   bakSky:"); for(int k=0;k<9;k++)printf(" %.4f",bs2[k]); printf("\n"); }
  }
}
