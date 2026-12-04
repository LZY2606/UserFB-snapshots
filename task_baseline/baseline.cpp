#include <cassert>
#include <cstdio>
#include <cstring>
#include "hlsl2glsl.h"
static void run(EShLanguage stage,const char *text,const char *needed) {
 ShHandle h=Hlsl2Glsl_ConstructCompiler(stage);
 assert(h && Hlsl2Glsl_Parse(h,text,ETargetGLSL_ES_300,nullptr,0));
 assert(Hlsl2Glsl_Translate(h,"main",ETargetGLSL_ES_300,0));
 const char *shader=Hlsl2Glsl_GetShader(h);assert(shader && std::strstr(shader,"void main") && std::strstr(shader,needed));
 Hlsl2Glsl_DestructCompiler(h);
}
int main() {
 assert(Hlsl2Glsl_Initialize());
 run(EShLangVertex,"float4 main(float4 p:POSITION, out float2 uv:TEXCOORD0):POSITION { uv=p.xy; return p; }","gl_Position");
 run(EShLangFragment,"float4 main(float2 uv:TEXCOORD0):COLOR { return float4(uv,0,1); }","uv");
 Hlsl2Glsl_Shutdown();
 std::puts("BASELINE_OK vertex_and_fragment_translate=2");
}
