#include <cctype>
#include <cassert>
#include <cmath>
#include <cstdio>
#include "src.cmd/Simplify.h"
int main(int argc,char** argv) {
 using namespace Simplify;
 if(argc==2){
   load_obj(argv[1],false);
   assert(!triangles.empty()&&triangles.size()<128);
 } else {
   for(int y=0;y<9;++y)for(int x=0;x<9;++x){
     Vertex v={};v.p=vec3f(x,y,0.03*x*x+0.02*y*y);vertices.push_back(v);
   }
   for(int y=0;y<8;++y)for(int x=0;x<8;++x){
     int a=y*9+x,b=a+1,c=a+9,d=c+1;
     Triangle t={};t.material=-1;t.v[0]=a;t.v[1]=b;t.v[2]=d;triangles.push_back(t);
     t.v[0]=a;t.v[1]=d;t.v[2]=c;triangles.push_back(t);
   }
   write_obj(".task-build/grid.obj");
   update_mesh(0);
   vec3f p;double e=calculate_error(10,11,p);
   assert(std::isfinite(e)&&e>=-1e-10&&std::isfinite(p.z));
   simplify_mesh(48,7,false);
   assert(triangles.size()<=48&&triangles.size()>=4);
 }
 for(size_t i=0;i<triangles.size();++i){
   Triangle&t=triangles[i];
   for(int k=0;k<3;++k)assert(t.v[k]>=0&&size_t(t.v[k])<vertices.size());
   vec3f n;n.cross(vertices[t.v[1]].p-vertices[t.v[0]].p,vertices[t.v[2]].p-vertices[t.v[0]].p);
   assert(n.length()>1e-10&&std::isfinite(n.length()));
 }
 std::printf("FQ_BASELINE_OK faces=%zu vertices=%zu\n",triangles.size(),vertices.size());
}
