#include "tiny_obj_strips.h"
#include <cstdio>
int main(){
 tinyobj::attrib_t a; a.vertices.resize(9,0.0); a.vertices[7]=1.0;
 tinyobj::shape_t s; s.mesh.num_face_vertices.push_back(3);
 tinyobj::index_t i0 = {}, i1 = {}, i2 = {}; i0.vertex_index=0;i1.vertex_index=2;i2.vertex_index=3;
 s.mesh.indices.push_back(i0);s.mesh.indices.push_back(i1);s.mesh.indices.push_back(i2);
 std::vector<tinyobj::shape_t> sh; sh.push_back(s);
 tinyobj::StripMesh out; std::string err;
 bool ok=tinyobj::build_strips(a,sh,out,&err);
 printf("ok=%d err='%s'\n",ok,err.c_str());
}
