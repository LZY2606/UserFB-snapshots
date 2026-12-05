#include "tiny_obj_loader.h"
#include <cstdio>
#include <vector>
int main(){
 const char*obj2=
  "v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nv 2 0 0\nv 3 0 0\nv 3 1 0\n"
  "f 1 2 3\nf 1 3 4\n"
  "o second\n"
  "f 5 6 7\nf 5 7 1\n"
  "o third\n"
  "f 5 6 1\nf 6 7 2\n";
 tinyobj::basic_attrib_t<> a; std::vector<tinyobj::basic_shape_t<> > sh; std::vector<tinyobj::material_t> m;
 std::string w,e; tinyobj::OptLoadConfig c; c.triangulate=true; c.num_threads=1;
 bool ok=tinyobj::LoadObjOpt(&a,&sh,&m,&w,&e,obj2,strlen(obj2),c);
 printf("ok=%d shapes=%zu\n",ok,sh.size());
 for(size_t i=0;i<sh.size();++i){printf(" shape %zu name='%s' nf=%zu sfid:",i,sh[i].name.c_str(),sh[i].mesh.num_face_vertices.size());for(auto x:sh[i].mesh.source_face_ids)printf(" %u",x);printf("\n");}
}
