#include <cassert>
#include <cmath>
#include <cstdio>
#include <glm/glm.hpp>
#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_projection.hpp>
int main() {
 const glm::dmat4 proj=glm::perspectiveRH_ZO(1.1,1.4,.5,20.0), model(1.0);
 const glm::dvec4 viewport(11,19,800,600);
 const glm::dvec3 point(.1,-.2,-5.0);
 auto win=glm::projectZO(point,model,proj,viewport);
 assert(win.z>0 && win.z<1 && glm::length(glm::unProjectZO(win,model,proj,viewport)-point)<1e-10);
 auto near=glm::projectZO(glm::dvec3(0,0,-.5),model,proj,viewport);
 assert(std::abs(near.z)<1e-12 && std::abs(near.x-411)<1e-9);
 std::puts("BASELINE_OK finite_projection_round_trip=1 near_depth=0");
}
