#include <libnurbs/Surface/Surface.hpp>
#include <cassert>
#include <cmath>
#include <fstream>
#include <iostream>
#include <string>
int main(int argc,char**argv){
 assert(argc==2);std::string dir=argv[1];std::ifstream r(dir+"/fit.txt");assert(r.good());
 std::string key;double before,after;size_t count;
 r>>key>>before;assert(r&&key=="initial_energy");r>>key>>after;assert(r&&key=="final_energy");r>>key>>count;assert(r&&key=="samples");
 assert(std::isfinite(before)&&std::isfinite(after)&&before>after&&after>=0&&count>0);
 libnurbs::Surface s;s.LoadFromFile(dir+"/fitted.surface");
 assert((s.DegreeU==2||s.DegreeU==3)&&(s.DegreeV==2||s.DegreeV==3));
 for(auto&cp:s.ControlPoints.Values)assert(cp.allFinite()&&cp.w()>0);
 for(double u:{.1,.5,.9})for(double v:{.1,.5,.9})assert(s.Evaluate(u,v).allFinite());
 std::cout<<"FIT_ARTIFACT_OK initial="<<before<<" final="<<after<<" samples="<<count<<"\n";
}
