// Fixed API linkage and minimal normal-result probe; no layer implementation.
#include "source/material/layered.hpp"
#include <cmath>
#include <cstdio>
#include <vector>
static bool near(double x,double y){return std::isfinite(x)&&std::isfinite(y)&&std::abs(x-y)<=2e-8;}
static bool finite3(glm::dvec3 v){return std::isfinite(v.x)&&std::isfinite(v.y)&&std::isfinite(v.z);}
int main(){
 const double pi=std::acos(-1.0);LayeredBSDF b(std::vector<OpticalLayer>{},glm::dvec3(.25),4);
 double p=-1;auto f=b.evaluate({0,0,1},{0,0,1},p);
 if(!finite3(f)||!near(p,1/pi)||!near(f.x,.25/pi)||!near(f.y,.25/pi)||!near(f.z,.25/pi)){std::puts("API_REJECT evaluate");return 91;}
 auto a=b.directionalAlbedo(0);
 if(!finite3(a)||!near(a.x,.25)||!near(a.y,.25)||!near(a.z,.25)){std::puts("API_REJECT albedo");return 92;}
 auto d=b.sample({0,0,1},.37,.61,p);
 if(!finite3(d)||!(d.z>0)||!near(glm::dot(d,d),1)||!near(p,d.z/pi)){std::puts("API_REJECT sample");return 93;}
 std::puts("API_CONSUMER_COMPLETE");return 0;
}
