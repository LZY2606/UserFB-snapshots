#include "tiny_obj_loader.h"
#include <cstdio>
int main(){
 const char*obj="o mixed\nv 0 0 0\nv 1 0 0\nv 2 0 0\nv 3 0 0\nv 0 1 0\nv 1 1 0\nv 2 1 0\nv 3 1 0\nusemtl a\nf 1 2 6 5\nf 2 3 7 6\nusemtl b\nf 3 4 8 7\n";
 const char*mtl="newmtl a\nKa 1 0 0\nnewmtl b\nKa 0 1 0\n";
 tinyobj::ObjReader r; tinyobj::ObjReaderConfig c; r.ParseFromString(obj,mtl,c);
 auto&sh=r.GetShapes(); printf("shapes=%zu warn='%s'\n",sh.size(),r.Warning().c_str());
 for(size_t i=0;i<sh.size();++i){printf("shape %zu name=%s nf=%zu mats:",i,sh[i].name.c_str(),sh[i].mesh.num_face_vertices.size());
  for(auto m:sh[i].mesh.material_ids)printf(" %d",m); printf(" sfid:"); for(auto x:sh[i].mesh.source_face_ids)printf(" %u",x); printf("\n");}
}
