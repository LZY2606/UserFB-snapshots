#include "HLSLParser.h"
#include "HLSLGenerator.h"
#include "GLSLGenerator.h"
#include <cstdio>
#include <cstring>
#include <fstream>
int main() {
    const char* input =
      "float dead_only(float x) { return x * 17.0; }\n"
      "float live_only(float x) { return x * 2.0; }\n"
      "float4 main(float x : TEXCOORD0) : COLOR0 {\n"
      " float dead_value = dead_only(x);\n"
      " float keep = live_only(x);\n"
      " return float4(keep, dead_value, 9.0, 1.0); }\n";
    M4::Allocator a; M4::HLSLTree t(&a);
    M4::HLSLParser p(&a,"baseline.hlsl",input,std::strlen(input));
    if (!p.Parse(&t)) return 2;
    M4::PruneTree(&t,"main");
    auto* dead = t.FindFunction("dead_only");
    if (!dead || dead->hidden) return 3;
    M4::GLSLGenerator g;
    if (!g.Generate(&t,M4::GLSLGenerator::Target_FragmentShader,M4::GLSLGenerator::Version_140,"main")) return 4;
    const char* output=g.GetResult();
    if (!output || !std::strstr(output,"dead_only") || !std::strstr(output,"dead_value")) return 5;
    std::ofstream f(".task-build/baseline.glsl"); f<<output; f.close(); if(!f) return 6;
    std::puts("BASELINE parse=ok prune=ok glsl=ok dead_helper_retained=1 dead_local_retained=1");
    return 0;
}
