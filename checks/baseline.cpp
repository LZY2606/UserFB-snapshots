#include "fixture.hpp"
int main(){
 fixture::Target t;t.triangle(.25f);auto a=t.pixel(8,6);assert(a.r==255&&a.g==0&&a.b==0);assert(std::abs(t.z(8,6)-.25f)<1e-6);
 t.triangle(.5f,{0,1,0,1});auto b=t.pixel(8,6);assert(b.r==255&&b.g==0&&b.b==0);
 auto c=t.pixel(0,0);assert(c.r==0&&c.b==255);
 std::cout<<"BASELINE_OK center="<<int(a.r)<<","<<int(a.g)<<","<<int(a.b)<<" depth="<<t.z(8,6)<<" occluded_green=0 background_blue="<<int(c.b)<<"\n";
}
