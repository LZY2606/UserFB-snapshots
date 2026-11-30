#include <cstddef>
#include <cstdint>
#include "surface_nets.h"
#include <cassert>
#include <cmath>
#include <cstdio>
int main(){
 isosurface::regular_grid_t g{-2,-2,-2,.5,.5,.5,8,8,8};
 const auto mesh=isosurface::surface_nets([](float x,float y,float z){return x*x+y*y+z*z-1.21f;},g,0.f);
 assert(mesh.V.rows()>0 && mesh.F.rows()>0);
 for(int r=0;r<mesh.V.rows();++r) for(int c=0;c<3;++c) assert(std::isfinite(mesh.V(r,c)) && std::abs(mesh.V(r,c))<1.11);
 for(int r=0;r<mesh.F.rows();++r) for(int c=0;c<3;++c) assert(mesh.F(r,c)>=0 && mesh.F(r,c)<mesh.V.rows());
 std::printf("UPSTREAM_SURFACE vertices=%ld triangles=%ld finite=1 indices=1\n",long(mesh.V.rows()),long(mesh.F.rows()));
}
