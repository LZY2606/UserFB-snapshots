#include "source/integrator/path-tracer/path-tracer.hpp"
#include "source/sampling/sampler.hpp"
#include "source/material/material.hpp"
#include <cmath>
#include <cstdio>
int main(){
 const double pi=std::acos(-1.0);
 nlohmann::json j={{"num_render_threads",1},{"materials",{{"lamp",{{"reflectance",{0,0,0}},{"specular_reflectance",{0,0,0}},{"emittance",{4*pi,8*pi,12*pi}}}}}},
 {"surfaces",nlohmann::json::array({{{"type","sphere"},{"radius",1},{"material","lamp"}}})}};
 PathTracer pt(j);Sampler::initiate(19);Sampler::setIndex(0);
 glm::dvec3 c=pt.sampleRay(Ray(glm::dvec3(0,0,3),glm::dvec3(0,0,-1),1));
 for(int k=0;k<3;k++)if(!std::isfinite(c[k])||std::abs(c[k]-(k+1))>1e-10)return 2;
 Material m;double pdf=0;glm::dvec3 f=m.diffuseReflection({0,0,1},{0,0,1},pdf);
 if(!std::isfinite(pdf)||std::abs(pdf-1/pi)>1e-12)return 3;
 for(int k=0;k<3;k++)if(!std::isfinite(f[k])||std::abs(f[k]-1/pi)>1e-12)return 4;
 std::printf("BASELINE transport=(%.12g,%.12g,%.12g) lambert_pdf=%.12g\n",c.x,c.y,c.z,pdf);
 return 0;
}
