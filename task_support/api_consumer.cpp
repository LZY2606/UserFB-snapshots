#include "src/CoverageRender.h"
#include <array>
#include <vector>
#include <cmath>
int main(){
  using namespace al::graphics;
  CoverageRenderer r(2,2,std::array<double,3>{{.2,.3,.4}});
  std::vector<std::array<double,4>> v;
  std::vector<CoverageFace> f;
  auto out=r.render(v,f);
  if(out.pixels.size()!=4)return 21;
  for(auto c:out.pixels)if(std::abs(c[0]-.2)>1e-12||std::abs(c[1]-.3)>1e-12||std::abs(c[2]-.4)>1e-12)return 22;
  auto g=r.backward(out,std::vector<std::array<double,3>>(4,{{1,1,1}}));
  if(!g.vertices.empty()||!g.colors.empty())return 23;
}
