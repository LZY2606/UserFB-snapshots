#include <cinolib/meshes/trimesh.h>
#include <cinolib/subdivision_1_to_4.h>
#include <iostream>
#include <stdexcept>
#include <cmath>
static void need(bool x){if(!x)throw std::runtime_error("production baseline");}
int main(){
 using namespace cinolib;
 std::vector<vec3d> v={vec3d(0,0,0),vec3d(2,0,0),vec3d(2,2,0),vec3d(0,2,0)};
 std::vector<std::vector<uint>> f={{0,1,2},{0,2,3}};Trimesh<> m(v,f);
 double area=0;for(uint i=0;i<m.num_polys();++i)area+=m.poly_area(i);need(std::abs(area-4)<1e-12);
 subdivision_1_to_4(m);need(m.num_verts()==9&&m.num_polys()==8);m.update_normals();m.update_bbox();
 double after=0;for(uint i=0;i<m.num_polys();++i){after+=m.poly_area(i);need(m.poly_data(i).normal.z()>.999999);}
 need(std::abs(after-area)<1e-12);std::cout<<"SUBDIV vertices="<<m.num_verts()<<" faces="<<m.num_polys()<<" area="<<after<<"\n";
 for(uint i=0;i<m.num_verts();++i)m.vert(i).z()=m.vert(i).x()*.25;
 m.update_normals();m.update_bbox();need(std::abs(m.bbox().max.z()-.5)<1e-12);
 for(uint i=0;i<m.num_polys();++i)need(std::abs(m.poly_data(i).normal.norm()-1)<1e-12);
 m.save(".task-build/baseline.obj");Trimesh<> copy(".task-build/baseline.obj");need(copy.num_polys()==8&&copy.num_verts()==9);
 copy.edge_split(0);need(copy.num_verts()==10);copy.update_normals();copy.update_bbox();
 std::cout<<"GEOMETRY normals=unit bbox_z=0.5 OBJ faces=8 EDIT vertices="<<copy.num_verts()<<"\nBASELINE_OK\n";
}
