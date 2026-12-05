#include "tiny_obj_strips.h"
#include <cassert>
#include <cstdio>
#include <limits>
#include <set>
int main(){
 tinyobj::ObjReader reader; tinyobj::ObjReaderConfig cfg; cfg.triangulate=true;
 const char *obj=
   "o plate\nv 0 0 0\nv 2 0 0\nv 2 2 0\nv 0 2 0\nv 1 -1 0\n"
   "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\nvt 0.2 0.2\nvt 0.5 -1\n"
   "f 1/1 2/2 3/3 4/4\nf 2/5 1/1 5/6\n";
 assert(reader.ParseFromString(obj,"",cfg));
 tinyobj::StripMesh mesh;
 std::string err;
 bool ok = tinyobj::build_strips(reader.GetAttrib(), reader.GetShapes(), mesh, &err);
 printf("ok=%d err=%s\n", ok, err.c_str());
 printf("nv=%zu nind=%zu nsf=%zu\n", mesh.vertices.size(), mesh.indices.size(), mesh.source_faces.size());
 for(size_t i=0;i<mesh.indices.size();++i){ auto x=mesh.indices[i]; if(x==tinyobj::kStripRestart) printf("%zu: RESTART\n",i); else {auto&v=mesh.vertices[x]; printf("%zu: %u (v=%d vt=%d vn=%d)\n",i,x,v.vertex_index,v.texcoord_index,v.normal_index);}}
 for(auto&s:mesh.source_faces) printf("src shape=%u face=%u\n",s.first,s.second);
 for(size_t i=0;i<reader.GetShapes()[0].mesh.source_face_ids.size();++i) printf("sfid[%zu]=%u\n",i,reader.GetShapes()[0].mesh.source_face_ids[i]);
}
