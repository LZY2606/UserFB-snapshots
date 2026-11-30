#pragma once
#include <libnurbs/Surface/Surface.hpp>
namespace fixtures {
inline libnurbs::Surface cylinder_quarter() {
 using namespace libnurbs;
 Surface s;s.DegreeU=2;s.DegreeV=1;
 s.KnotsU=KnotVector{{0,0,0,1,1,1}};s.KnotsV=KnotVector{{0,0,1,1}};
 s.ControlPoints=ControlPointGrid(3,2);
 double w=std::sqrt(0.5);
 for(int j=0;j<2;++j){
   s.ControlPoints.Get(0,j)=Vec4(1,0,j,1);
   s.ControlPoints.Get(1,j)=Vec4(1,1,j,w);
   s.ControlPoints.Get(2,j)=Vec4(0,1,j,1);
 }
 return s;
}
inline libnurbs::Surface plane() {
 using namespace libnurbs;
 Surface s;s.DegreeU=s.DegreeV=1;
 s.KnotsU=s.KnotsV=KnotVector{{0,0,1,1}};
 s.ControlPoints=ControlPointGrid(2,2);
 for(int j=0;j<2;++j)for(int i=0;i<2;++i)
   s.ControlPoints.Get(i,j)=Vec4(2*i,2*j,.5,1);
 return s;
}
}
