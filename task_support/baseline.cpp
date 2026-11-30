#include "task_support/mesh.hpp"
#include <vcg/complex/algorithms/closest.h>
#include <vcg/space/index/grid_static_ptr.h>
#include <cmath>
#include <cstdio>
int main(){VMesh m;make_triangle(m);
 vcg::GridStaticPtr<VFace,double> grid;grid.Set(m.face.begin(),m.face.end());
 double distance=10;vcg::Point3d nearest;
 auto *f=vcg::tri::GetClosestFaceBase(m,grid,vcg::Point3d(.25,.25,1),10.0,distance,nearest);
 if(!f || !std::isfinite(distance) || std::abs(distance-1)>1e-12)return 1;
 for(int i=0;i<3;++i)if(!std::isfinite(nearest[i])||!std::isfinite(f->N()[i]))return 2;
 if((nearest-vcg::Point3d(.25,.25,0)).Norm()>1e-12 || std::abs(f->N()[2]-1)>1e-12)return 3;
 std::printf("VCG_BASELINE nearest=(%.6f,%.6f,%.6f) distance=%.6f normal_z=%.6f faces=%d\n",nearest[0],nearest[1],nearest[2],distance,f->N()[2],m.fn);
 return 0;}
