#include "tiny_obj_strips.h"
#include <cstdio>
int main(){
 const char*obj="o chain\nv 0 0 0\nv 1 0 0\nv 2 0 0\nv 3 0 0\nv 4 0 0\nv 5 0 0\nv 0 1 0\nv 1 1 0\nv 2 1 0\nv 3 1 0\nv 4 1 0\nv 5 1 0\nf 1 2 8 7\nf 2 3 9 8\nf 3 4 10 9\nf 4 5 11 10\nf 5 6 12 11\n";
 tinyobj::ObjReader r; tinyobj::ObjReaderConfig c; r.ParseFromString(obj,"",c);
 tinyobj::StripMesh sm; std::string err;
 bool ok=tinyobj::build_strips(r.GetAttrib(),r.GetShapes(),sm,&err);
 printf("ok=%d err=%s ni=%zu nv=%zu\n",ok,err.c_str(),sm.indices.size(),sm.vertices.size());
 for(size_t i=0;i<sm.indices.size();++i){auto x=sm.indices[i]; if(x==tinyobj::kStripRestart)printf("%zu RESTART\n",i); else printf("%zu %u v=%d vt=%d\n",i,x,sm.vertices[x].vertex_index,sm.vertices[x].texcoord_index);}
 printf("sf:"); for(auto&s:sm.source_faces)printf(" (%u,%u)",s.first,s.second); printf("\n");
}
