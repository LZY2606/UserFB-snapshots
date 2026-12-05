#include "tiny_obj_loader.h"
#include <cstdio>
#include <sstream>
int main(){
 const char*obj=
  "f 1 2 3\nf 1 3 4\n"          // faces before first group -> shape 0
  "v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\n"
  "v 2 0 0\nv 3 0 0\nv 3 1 0\n"
  "o second\n"
  "f 5 6 7\n"
  "f 5 7 1\n"
  "o third\n"
  "f 5 6 1\nf 6 7 2\n";
 // Note: f lines before vertices reference later-defined positions (relative indices)
 // Actually negative index resolves relative to current counts; f before any v fails.
 // Rewrite validly below.
 const char*obj2=
  "v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nv 2 0 0\nv 3 0 0\nv 3 1 0\n"
  "f 1 2 3\nf 1 3 4\n"        // shape "" faces 0,1
  "o second\n"
  "f 5 6 7\nf 5 7 1\n"        // shape second, ids 0,1
  "o third\n"
  "f 5 6 1\nf 6 7 2\n";       // shape third, ids 0,1
 (void)obj;
 {tinyobj::ObjReader r; tinyobj::ObjReaderConfig c; c.triangulate=true;
  bool ok=r.ParseFromString(obj2,"",c); (void)ok;
  auto&sh=r.GetShapes(); printf("legacy shapes=%zu\n",sh.size());
  for(size_t i=0;i<sh.size();++i){printf(" shape %zu name='%s' nf=%zu sfid:",i,sh[i].name.c_str(),sh[i].mesh.num_face_vertices.size()); for(auto x:sh[i].mesh.source_face_ids)printf(" %u",x); printf("\n");}}
 {tinyobj::OptLoadConfig c; c.triangulate=true; std::string w,e;
  auto res=tinyobj::LoadObjOptTyped(obj2,strlen(obj2),&w,&e,c);
  printf("typed valid=%d shapes=%zu\n",res.valid,res.shapes.size());
  printf(" sfid:"); for(size_t i=0;i<res.attrib.source_face_ids.size();++i)printf(" %u",res.attrib.source_face_ids[i]); printf("\n");
  for(size_t i=0;i<res.shapes.size();++i)printf(" shape %zu name='%s' face_off=%zu cnt=%zu\n",i,res.shapes[i].name.c_str(),res.shapes[i].face_offset,res.shapes[i].face_count);
  for(auto&s:res.shapes)printf(" range name='%s' sfid:",s.name.c_str()); 
  printf("\n");}
 {tinyobj::attrib_t a; std::vector<tinyobj::shape_t> sh; std::vector<tinyobj::material_t> m; std::string w,e;
  std::istringstream iss(obj2); tinyobj::LoadObj(&a,&sh,&m,&w,&e,&iss,0,true,false);
  printf("basic shapes=%zu\n",sh.size());
  for(size_t i=0;i<sh.size();++i){printf(" shape %zu nf=%zu sfid:",i,sh[i].mesh.num_face_vertices.size()); for(auto x:sh[i].mesh.source_face_ids)printf(" %u",x); printf("\n");}}
}
