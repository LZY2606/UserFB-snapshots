#include "glsl_optimizer.h"
#include "shared_compaction.h"
#include "sample.h"
#include <iostream>
#include <string>
#include <cstdlib>
static void need(bool b,const char* why){if(!b){std::cerr<<"FIXED_SHARED_CONSUMER: "<<why<<'\n';std::exit(31);}}
int main(){
 auto* c=glslopt_initialize(kGlslTargetOpenGL);need(c,"context");
 auto* sh=glslopt_optimize(c,kGlslOptShaderCompute,task_shared_shader,kGlslOptionCompactShared);
 need(sh&&glslopt_get_status(sh),sh?glslopt_get_log(sh):"null result");
 glslopt_cleanup(c);
 need(glslopt_shader_get_shared_count(sh)==2,"original object catalog");
 const auto* st=glslopt_shader_get_shared_stats(sh);need(st,"stats object");
 need(st->originalWords==4&&st->packedWords==2&&st->objectCount==2&&st->cutCount==3,"normal minimal layout stats");
 for(int j=0;j<2;++j){const auto* d=glslopt_shader_get_shared_desc(sh,j);need(d&&d->name,"descriptor");need(std::string(d->name)==(j==0?"a":"b"),"catalog order");need(d->words==2&&d->offset==0,"both objects share backing words");}
 need(!glslopt_shader_get_shared_desc(sh,-1)&&!glslopt_shader_get_shared_desc(sh,2),"invalid descriptor index");
 const auto* again=glslopt_shader_get_shared_stats(sh);need(again&&again->originalWords==4&&again->packedWords==2&&again->objectCount==2&&again->cutCount==3,"stable owned stats after context release");
 auto* output=glslopt_get_output(sh);need(output&&*output,"generated shader");
 std::string out=output;size_t n=0,p=0;while((p=out.find("shared ",p))!=std::string::npos){++n;p+=7;}need(n==1,"actual compacted output declaration");
 glslopt_shader_delete(sh);std::cout<<"FIXED_SHARED_API_OK objects=2 words=4->2 cuts=3\n";
}
