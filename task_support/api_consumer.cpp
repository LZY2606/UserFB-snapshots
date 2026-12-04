// Fixed API consumer only; no target implementation or expected-test solution.
#include <polymesh/algorithms/grid_atlas.hh>
#include <polymesh/Mesh.hh>
#include <array>
#include <iostream>
int main(){
 namespace pm=polymesh;pm::Mesh m;
 auto p=m.vertices().make_attribute<std::array<double,3>>();
 auto uv=m.halfedges().make_attribute<std::array<double,2>>();
 auto tr=m.halfedges().make_attribute<std::array<int,3>>();
 auto a=m.vertices().add(),b=m.vertices().add(),c=m.vertices().add(),d=m.vertices().add();
 p[a]={0,0,0};p[b]={1,0,0};p[c]={1,1,0};p[d]={0,1,0};m.faces().add(a,b,c);m.faces().add(a,c,d);
 for(auto f:m.faces())for(auto h:f.halfedges()){auto v=p[h.vertex_to()];uv[h]={v[0],v[1]};}
 pm::grid_atlas_session s(m,p,uv,tr,64);
 if(s.quad_count()!=1||s.partition_build_count()!=1)return 23;
 s.update_positions({{a.idx.value,{0,0,.125}}});
 if(s.quad_count()!=1||s.partition_build_count()!=1)return 24;
 std::cout<<"API_CONSUMER_OK\n";
}
