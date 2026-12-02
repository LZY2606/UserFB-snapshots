#include "glsl_optimizer.h"
#include "sample.h"
#include <iostream>
#include <string>
#include <cstdlib>
static void need(bool b,const char* why){if(!b){std::cerr<<why<<'\n';std::exit(1);}}
int main(){
 auto* ctx=glslopt_initialize(kGlslTargetOpenGL);need(ctx,"context");
 auto* sh=glslopt_optimize(ctx,kGlslOptShaderCompute,task_shared_shader,0);
 need(sh&&glslopt_get_status(sh),sh?glslopt_get_log(sh):"null shader");
 int x=0,y=0,z=0;glslopt_shader_get_compute_local_size(sh,&x,&y,&z);
 std::string out=glslopt_get_output(sh);size_t count=0,p=0;
 while((p=out.find("shared ",p))!=std::string::npos){++count;p+=7;}
 size_t barriers=0;p=0;while((p=out.find("barrier();",p))!=std::string::npos){++barriers;p+=10;}
 need(x==2&&y==1&&z==1,"local size");need(count==2,"two independent shared declarations");need(barriers==3,"execution barriers");
 need(glslopt_shader_get_texture_count(sh)==1,"live image resource");
 int math=0,tex=0,flow=0;glslopt_shader_get_stats(sh,&math,&tex,&flow);need(math>0&&math<10000&&flow>=0,"actual optimized instructions");
 std::cout<<"BASELINE_OK compute="<<x<<'x'<<y<<'x'<<z<<" shared_declarations="<<count<<" barriers="<<barriers<<" images="<<glslopt_shader_get_texture_count(sh)<<" math="<<math<<'\n';
 glslopt_shader_delete(sh);glslopt_cleanup(ctx);
}
