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
 tinyobj::OptLoadConfig c; c.triangulate=true; c.num_threads=1; std::string w,e;
 auto res=tinyobj::LoadObjOptTyped(obj2,strlen(obj2),&w,&e,c);
 printf("shapes=%zu sfid:",res.shapes.size());
 for(size_t i=0;i<res.attrib.source_face_ids.size();++i)printf(" %u",res.attrib.source_face_ids[i]);
 printf("\n");
 for(size_t i=0;i<res.shapes.size();++i)printf("shape %zu name='%s' foff=%zu fcnt=%zu idxoff=%zu\n",i,res.shapes[i].name.c_str(),res.shapes[i].face_offset,res.shapes[i].face_count,res.shapes[i].index_offset);
}
