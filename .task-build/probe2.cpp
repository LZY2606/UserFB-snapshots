#include "tiny_obj_loader.h"
#include <cstdio>
int main(){
 const char*obj="o chain\nv 0 0 0\nv 1 0 0\nv 2 0 0\nv 3 0 0\nv 4 0 0\nv 5 0 0\nv 0 1 0\nv 1 1 0\nv 2 1 0\nv 3 1 0\nv 4 1 0\nv 5 1 0\nf 1 2 8 7\nf 2 3 9 8\nf 3 4 10 9\nf 4 5 11 10\nf 5 6 12 11\n";
 tinyobj::ObjReader r; tinyobj::ObjReaderConfig c; r.ParseFromString(obj,"",c);
 auto&m=r.GetShapes()[0].mesh;
 printf("shapes=%zu nf=%zu\n",r.GetShapes().size(),m.num_face_vertices.size());
 for(size_t i=0;i<m.indices.size();++i) printf("%zu v=%d\n",i,m.indices[i].vertex_index);
 printf("sfid:"); for(auto x:m.source_face_ids)printf(" %u",x); printf("\n");
}
