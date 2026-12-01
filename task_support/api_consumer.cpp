#include "HLSLComponentSlice.h"
#include "HLSLParser.h"
#include <cstring>
#include <fstream>
#include <iostream>
int main() {
    const char* input=
      "float dead_only(float x){return x*17.0;}\n"
      "float live_only(float x){return x*2.0;}\n"
      "float4 main(float x:TEXCOORD0):COLOR0 {\n"
      "float dead_value=dead_only(x); float keep=live_only(x);\n"
      "return float4(keep,dead_value,9.0,1.0);}\n";
    M4::Allocator a; M4::HLSLTree t(&a);
    M4::HLSLParser p(&a,"consumer.hlsl",input,std::strlen(input));
    if(!p.Parse(&t)) return 10;
    auto* original=t.FindFunction("dead_only");
    if(!original || original->hidden) return 11;
    M4::SliceRequest q; q.entry="main"; q.returnMask=1;
    M4::SliceResult r;
    if(!M4::GenerateOutputSlice(&t,q,r)) {std::cerr<<"SLICE_API_FAILURE "<<r.error<<'\n';return 12;}
    if(r.hlsl.empty()||r.glsl.empty()||!r.error.empty()||r.removedStatements<1||r.specializedFunctions<1) return 13;
    if(r.hlsl.find("dead_only")!=std::string::npos||r.hlsl.find("dead_value")!=std::string::npos||r.glsl.find("dead_only")!=std::string::npos||r.glsl.find("dead_value")!=std::string::npos) return 14;
    if(t.FindFunction("dead_only")!=original||original->hidden) return 15;
    M4::Allocator b; M4::HLSLTree roundtrip(&b);
    M4::HLSLParser check(&b,"slice.hlsl",r.hlsl.data(),r.hlsl.size());
    if(!check.Parse(&roundtrip)||!roundtrip.FindFunction("main")) return 16;
    std::ofstream f(".task-build/slice.glsl");f<<r.glsl;f.close();if(!f)return 17;
    std::cout<<"SLICE_API_OK removed="<<r.removedStatements<<" versions="<<r.specializedFunctions<<'\n';
}
