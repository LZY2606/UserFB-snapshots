#include <cassert>
#include <cmath>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <array>
#include <iostream>
int main(int argc,char**argv){
 assert(argc==2);std::ifstream in(argv[1]);assert(in.good());
 std::string line;std::getline(in,line);assert(line=="SKIN_LOD");
 size_t nf=0,nw=0;std::vector<std::array<double,3>> p;std::vector<double> sums;
 std::vector<std::array<int,3>> faces;
 while(std::getline(in,line)){
  std::istringstream s(line);std::string tag;s>>tag;if(tag.empty())continue;
  if(tag=="v"){double x,y,z;s>>x>>y>>z;assert(s&&!std::isnan(x+y+z)&&std::isfinite(x+y+z));p.push_back({{x,y,z}});sums.push_back(0);}
  else if(tag=="w"){int i,b;double w;s>>i>>b>>w;assert(s&&i>=0&&size_t(i)<sums.size()&&b>=0&&std::isfinite(w)&&w>0);sums[i]+=w;++nw;}
  else if(tag=="f"){int a,b,c;s>>a>>b>>c;assert(s);faces.push_back({{a,b,c}});++nf;}
  else assert(false);
 }
 assert(!p.empty()&&nf>0&&nw>0);
 for(double s:sums)assert(std::abs(s-1)<1e-9);
 for(auto f:faces)for(int i:f)assert(i>=0&&size_t(i)<p.size());
 std::cout<<"SKIN_ARTIFACT_OK vertices="<<p.size()<<" faces="<<nf<<"\n";
}
