#include "task_support/mesh.hpp"
#include "wrap/visibility/projected_visibility.h"
#include <cmath>
#include <cstdio>
#define REQUIRE(x) do{if(!(x)){std::fprintf(stderr,"CONSUMER_FAIL line=%d %s\n",__LINE__,#x);return 81;}}while(0)
static bool close(double a,double b){return std::isfinite(a)&&std::isfinite(b)&&std::abs(a-b)<=1e-9;}
int main(){VMesh m;make_triangle(m);vcg::tri::ProjectionFrame frame;
 vcg::tri::ProjectedVisibility<VMesh> s(m,frame);const auto& o=s.overlay();
 REQUIRE(s.version()==1);REQUIRE(o.cell_count()==1);REQUIRE(close(o.covered_area(),.5));
 REQUIRE(o.cells().size()==1);REQUIRE(o.vertices().size()>=3);REQUIRE(o.halfedges().size()>=6);
 for(const auto& p:o.vertices())for(double v:p.second.xy)REQUIRE(std::isfinite(v));
 const auto& c=o.cells().begin()->second;REQUIRE(c.stack.size()==1 && c.stack[0]==0);REQUIRE(c.loops.size()==1);
 for(const auto& p:o.halfedges()){const auto& h=p.second;REQUIRE(o.vertices().count(h.origin));REQUIRE(o.halfedges().count(h.next));REQUIRE(o.halfedges().count(h.twin));REQUIRE(o.halfedges().at(h.twin).twin==p.first);}
 REQUIRE(o.stats().full_rebuilds>=1);VMesh out;std::vector<size_t> src;std::vector<std::array<std::array<double,3>,3>> bary;
 s.export_mesh(out,src,bary);REQUIRE(out.fn>0 && src.size()==out.face.size() && bary.size()==src.size());
 double total=0;
 for(size_t j=0;j<out.face.size();++j){const auto& f=out.face[j];REQUIRE(src[j]==0);
 for(int i=0;i<3;++i){double sum=0;vcg::Point3d expected(0,0,0);for(int k=0;k<3;++k){REQUIRE(std::isfinite(bary[j][i][k]));REQUIRE(bary[j][i][k]>=-1e-9);sum+=bary[j][i][k];expected+=m.face[0].P(k)*bary[j][i][k];}REQUIRE(close(sum,1));
 for(int k=0;k<3;++k){REQUIRE(std::isfinite(f.P(i)[k]));REQUIRE(close(f.P(i)[k],expected[k]));REQUIRE(std::isfinite(f.N()[k]));REQUIRE(std::isfinite(f.V(i)->N()[k]));}
 REQUIRE(close(f.N()[2],1));REQUIRE(close(f.V(i)->N()[2],1));for(int k=0;k<2;++k){REQUIRE(std::isfinite(f.cWT(i).P()[k]));REQUIRE(close(f.cWT(i).P()[k],expected[k]));}REQUIRE(f.cWT(i).N()==0);}
 double area=((f.P(1)-f.P(0))^(f.P(2)-f.P(0))).Norm()*.5;REQUIRE(std::isfinite(area));total+=area;}
 REQUIRE(close(total,.5));s.update(m,{});REQUIRE(s.version()==2);REQUIRE(o.stats().faces_read.empty());REQUIRE(o.stats().full_rebuilds==0);REQUIRE(close(o.covered_area(),.5));
 std::puts("VISIBILITY_API_CONSUMER_OK");return 0;}
