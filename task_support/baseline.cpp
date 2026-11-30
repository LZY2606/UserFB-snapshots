#include "fixtures.hpp"
#include <cassert>
#include <cmath>
#include <iostream>
#include <sstream>
int main(){
 auto s=fixtures::cylinder_quarter();auto b=fixtures::plane();
 const auto p=s.Evaluate(.5,.5);auto d=s.EvaluateAll(.5,.5,1,1);
 const double r=std::sqrt(.5);
 assert((p-libnurbs::Vec3(r,r,.5)).norm()<1e-12);
 assert((d.Get(0,1)-libnurbs::Vec3(0,0,1)).norm()<1e-12);
 assert(std::abs(d.Get(1,0).dot(p-libnurbs::Vec3(0,0,.5)))<1e-12);
 assert((p-b.Evaluate(r/2,r/2)).norm()<1e-12);
 auto uv=s.SearchParameter(p,.4,.6,1e-9,512);
 assert((s.Evaluate(uv.first,uv.second)-p).norm()<1e-8);
 auto refined=s.InsertKnotU(.3);
 assert((refined.Evaluate(.42,.7)-s.Evaluate(.42,.7)).norm()<1e-12);
 std::stringstream out;s.SaveToFile(out,false);libnurbs::Surface copy;copy.LoadFromFile(out);
 assert((copy.Evaluate(.5,.5)-p).norm()<1e-12);
 std::cout.precision(15);
 std::cout<<"SURFACE_BASELINE_OK radius="<<p.head<2>().norm()<<" z="<<p.z()<<" inverse_residual="<<(s.Evaluate(uv.first,uv.second)-p).norm()<<"\n";
}
