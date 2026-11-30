#include "fixtures.h"
#include <cassert>
#include <fstream>
#include <iostream>
#include <sstream>
int main(){
    auto s=quarter_band(); assert(tinynurbs::surfaceIsValid(s));
    auto p=tinynurbs::surfacePoint(s,3.5,12.);
    assert(std::abs(p.x-std::sqrt(.5))<1e-12 && std::abs(p.y-p.x)<1e-12 && std::abs(p.z-1)<1e-12);
    auto d=tinynurbs::surfaceDerivatives(s,2,3.5,12.);
    assert(std::abs(glm::dot(p,glm::dvec3(d(1,0).x,d(1,0).y,0)))<1e-12);
    assert(std::abs(d(0,1).z-.5)<1e-12 && glm::length(glm::cross(d(1,0),d(0,1)))>.2);
    auto inserted=tinynurbs::surfaceKnotInsertU(s,3.0,1);
    assert(glm::length(tinynurbs::surfacePoint(inserted,3.5,12.)-p)<1e-12);
    std::ostringstream output;tinynurbs::surfaceSaveOBJ(output,s);
    assert(output.str().find("surf ")!=std::string::npos && output.str().find("cstype rat bspline")!=std::string::npos);
    std::ofstream f(".task-build/baseline-surface.obj");f<<output.str();f.close();assert(f.good());
    std::cout<<"BASELINE_NURBS rational_radius=1 z=1 dv_z=0.5 knot_insertion=preserved obj=surf COMPLETE\n";
}
