#include <polymesh/Mesh.hh>
#include <polymesh/formats/obj.hh>
#include <array>
#include <sstream>
#include <iostream>
#include <stdexcept>
namespace pm=polymesh;
static void need(bool x){if(!x)throw std::runtime_error("production baseline");}
int main(){
 pm::Mesh m; auto p=m.vertices().make_attribute<std::array<double,4>>();
 auto uv=m.halfedges().make_attribute<std::array<double,3>>();
 auto n=m.halfedges().make_attribute<std::array<double,3>>();
 auto tag=m.vertices().make_attribute<int>(-7);
 auto a=m.vertices().add(),b=m.vertices().add(),c=m.vertices().add(),d=m.vertices().add();
 p[a]={0,0,0,1};p[b]={1,0,0,1};p[c]={1,1,0,1};p[d]={0,1,0,1};tag[c]=37;
 m.faces().add(a,b,c);m.faces().add(a,c,d);m.assert_consistency();
 auto ll=pm::low_level_api(m); auto e=ll.edge_of(ll.find_halfedge(a.idx,c.idx));
 auto v=m.handle_of(ll.edge_split_and_triangulate(e));p[v]={.5,.5,0,1};
 m.assert_consistency();need(m.faces().size()==4);need(tag[v]==-7);
 std::cout<<"SPLIT faces="<<m.faces().size()<<" vertices="<<m.vertices().size()<<"\n";
 auto removed=*m.faces().begin();m.faces().remove(removed);m.compactify();m.assert_consistency();
 need(m.faces().size()==3);bool kept=false;for(auto x:m.vertices())kept|=tag[x]==37;need(kept);
 for(auto f:m.faces())for(auto h:f.halfedges()){auto x=p[h.vertex_to()];uv[h]={x[0],x[1],0};n[h]={0,0,1};}
 std::stringstream bytes;{pm::obj_writer<double> out(bytes);out.write_mesh(p,&uv,&n);}
 pm::Mesh copy;pm::obj_reader<double> in(bytes,copy);copy.assert_consistency();need(in.error_faces()==0);need(copy.faces().size()==3);
 for(auto f:copy.faces())for(auto h:f.halfedges())need(in.get_normals()[h][2]==1);
 std::cout<<"COMPACT attributes=preserved OBJ faces="<<copy.faces().size()<<" corners=9\nBASELINE_OK\n";
}
