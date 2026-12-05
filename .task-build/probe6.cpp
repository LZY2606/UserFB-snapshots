#include "tiny_obj_strips.h"
#include <cstdio>
#include <cstdlib>
int main(){
 const char*obj="o mixed\nmtllib scene.mtl\nv 0 0 0\nv 1 0 0\nv 2 0 0\nv 3 0 0\nv 0 1 0\nv 1 1 0\nv 2 1 0\nv 3 1 0\nusemtl a\nf 1 2 6 5\nf 2 3 7 6\nusemtl b\nf 3 4 8 7\n";
 const char*mtl="newmtl a\nKa 1 0 0\nnewmtl b\nKa 0 1 0\n";
 tinyobj::ObjReader r; tinyobj::ObjReaderConfig c; r.ParseFromString(obj,mtl,c);
 tinyobj::StripMesh sm; std::string err; bool ok=tinyobj::build_strips(r.GetAttrib(),r.GetShapes(),sm,&err);
 printf("ok=%d err=%s ni=%zu sf=%zu\n",ok,err.c_str(),sm.indices.size(),sm.source_faces.size());
 for(size_t i=0;i<sm.indices.size();++i){auto x=sm.indices[i]; if(x==tinyobj::kStripRestart)printf("%zu R\n",i); else printf("%zu v=%d\n",i,sm.vertices[x].vertex_index);}
 printf("sf:");for(auto&s:sm.source_faces)printf(" (%u,%u)",s.first,s.second);printf("\n");
 auto&m=r.GetShapes()[0].mesh;
 for(size_t f=0;f<m.num_face_vertices.size();++f)printf("face %zu: %d %d %d mat=%d src=%u\n",f,m.indices[3*f].vertex_index,m.indices[3*f+1].vertex_index,m.indices[3*f+2].vertex_index,m.material_ids[f],m.source_face_ids[f]);
}
