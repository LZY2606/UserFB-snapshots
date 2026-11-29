#include "opennurbs.h"
#include "finite.h"
#include <iostream>
#include <memory>
int main(){try{
 ON::Begin();
 const ON_3dPoint p[8]={ON_3dPoint(0,0,0),ON_3dPoint(1,0,0),ON_3dPoint(1,1,0),ON_3dPoint(0,1,0),ON_3dPoint(0,0,1),ON_3dPoint(1,0,1),ON_3dPoint(1,1,1),ON_3dPoint(0,1,1)};
 std::unique_ptr<ON_Brep> b(ON_BrepBox(p));
 if(!b || !b->IsValid() || !b->IsSolid())return 2;
 int observation=b->SolidOrientation();
 b->FlipFace(b->m_F[2]);bool oriented=true,boundary=true;b->IsManifold(&oriented,&boundary);
 if(oriented||boundary)return 3;
 b->FlipFace(b->m_F[2]);if(!b->IsSolid())return 4;
 ON_NurbsSurface s(3,true,3,3,3,3);
 if(!s.MakeClampedUniformKnotVector(0,1.0)||!s.MakeClampedUniformKnotVector(1,1.0))return 5;
 for(int i=0;i<3;i++)for(int j=0;j<3;j++){double w=1+.1*i+.05*j;s.SetCV(i,j,ON_4dPoint(.5*i*w,.5*j*w,.08*i*j*w,w));}
 ON_3dPoint before=s.PointAt(.31,.67);
 if(!s.InsertKnot(0,.5,1)||!s.InsertKnot(1,.4,1))return 6;
 ON_3dPoint after;ON_3dVector du,dv;if(!s.Ev1Der(.31,.67,after,du,dv))return 7;
 for(int k=0;k<3;k++){task_close(before[k],after[k],1e-12,"nurbs insertion");task_finite(du[k],"du");task_finite(dv[k],"dv");}
 std::cout<<"BREP_BASELINE faces="<<b->m_F.Count()<<" solid=1 orientation_observed="<<observation<<" rational_insert=preserved\n";
 return 0;
 }catch(const std::exception&e){std::cerr<<e.what()<<'\n';return 1;}}
