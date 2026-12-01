//=============================================================================
// examples/output_slice.cpp
//
// Demonstrates the output-component slice API on a real material that uses
// a helper and a loop. Usage:
//
//     ./output_slice <output-directory>
//
// Writes before.glsl (full translation of the original material),
// after.glsl (fragment GLSL generated from the component-sliced tree),
// after.hlsl (the sliced legacy HLSL, re-parseable) and stats.txt (real
// counts produced by the rewrite).
//
// Only the C++17 standard library and the project sources are used.
//=============================================================================

#include "HLSLComponentSlice.h"
#include "HLSLParser.h"
#include "GLSLGenerator.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

namespace {

// A small procedural material: a helper accumulates a loop, a second helper
// only feeds a component that the requested mask discards.
const char* kMaterial = R"HLSL(
float materialHelper(float t)
{
    return t * 2.0 + 1.0;
}

float deadHelper(float x)
{
    return x * 99.0 + 3.0;
}

float4 main(float2 uv : TEXCOORD0, float time : TEXCOORD1) : COLOR0
{
    float acc = 0.0;
    for (int i = 0; i < 4; ++i)
    {
        acc += materialHelper(float(i) * 0.25);
    }

    float dead = deadHelper(acc);
    float4 color = float4(acc, uv.x, uv.y, 1.0);
    return color;
}
)HLSL";

bool WriteText(const std::string& path, const std::string& text)
{
    std::ofstream file(path.c_str(), std::ios::binary | std::ios::trunc);
    if (!file) return false;
    file << text;
    return file.good();
}

std::string ReadText(const std::string& path)
{
    std::ifstream file(path.c_str(), std::ios::binary);
    std::ostringstream ss;
    ss << file.rdbuf();
    return ss.str();
}

// Collects the specialized helper definition lines for the stats report.
std::string ListSpecialized(const std::string& hlsl)
{
    std::ostringstream out;
    std::istringstream input(hlsl);
    std::string line;
    while (std::getline(input, line))
    {
        // HLSLGenerator emits a definition header as "type name__sliceN_qM(...) {".
        if (line.find("__slice") != std::string::npos &&
            line.find(") {") != std::string::npos)
        {
            size_t start = line.find_first_not_of(" \t\r");
            out << "  " << (start == std::string::npos ? line : line.substr(start)) << "\n";
        }
    }
    return out.str();
}

} // namespace

int main(int argc, char** argv)
{
    std::string outDir = (argc > 1 && argv[1] != NULL) ? argv[1] : ".task-build/example-output";
    std::system(("mkdir -p " + outDir + " >/dev/null 2>&1").c_str());

    M4::Allocator allocator;
    M4::HLSLTree tree(&allocator);
    M4::HLSLParser parser(&allocator, "material.hlsl", kMaterial, std::strlen(kMaterial));
    if (!parser.Parse(&tree))
    {
        std::cerr << "example: failed to parse the material\n";
        return 1;
    }

    // Full baseline GLSL from the untouched parsed tree.
    M4::GLSLGenerator baselineGenerator;
    if (!baselineGenerator.Generate(&tree, M4::GLSLGenerator::Target_FragmentShader,
                                   M4::GLSLGenerator::Version_140, "main"))
    {
        std::cerr << "example: baseline GLSL generation failed\n";
        return 2;
    }
    const char* baselineGlsl = baselineGenerator.GetResult();
    std::string beforePath = outDir + "/before.glsl";
    if (!WriteText(beforePath, baselineGlsl ? baselineGlsl : ""))
    {
        std::cerr << "example: cannot write " << beforePath << "\n";
        return 3;
    }

    // Slice to the x component of the float4 COLOR0 output (mask bit 0).
    M4::SliceRequest request;
    request.entry = "main";
    request.returnMask = 1u; // x only

    M4::SliceResult slice;
    if (!M4::GenerateOutputSlice(&tree, request, slice))
    {
        std::cerr << "example: slice failed: " << slice.error << "\n";
        return 4;
    }

    std::string afterGlslPath = outDir + "/after.glsl";
    std::string afterHlslPath = outDir + "/after.hlsl";
    std::string statsPath = outDir + "/stats.txt";
    if (!WriteText(afterGlslPath, slice.glsl) || !WriteText(afterHlslPath, slice.hlsl))
    {
        std::cerr << "example: cannot write sliced outputs\n";
        return 5;
    }

    std::ostringstream stats;
    stats << "output_slice example\n";
    stats << "entry              : " << request.entry << "\n";
    stats << "returnMask         : " << request.returnMask
          << " (bit0 = x; only the selected material channel is kept)\n";
    stats << "removedStatements  : " << slice.removedStatements << "\n";
    stats << "specializedFunctions: " << slice.specializedFunctions << "\n";
    stats << "beforeGlslBytes    : " << (baselineGlsl ? std::strlen(baselineGlsl) : 0) << "\n";
    stats << "afterGlslBytes     : " << slice.glsl.size() << "\n";
    stats << "afterHlslBytes     : " << slice.hlsl.size() << "\n";
    stats << "\nSpecialized helper versions emitted:\n";
    stats << ListSpecialized(slice.hlsl);
    stats << "\nThe dead helper (deadHelper) and its dead local are absent from\n"
             "after.hlsl/after.glsl; the loop and the materialHelper chain that\n"
             "feeds the selected x component are retained in their original order.\n";

    if (!WriteText(statsPath, stats.str()))
    {
        std::cerr << "example: cannot write " << statsPath << "\n";
        return 6;
    }

    std::cout << "example output_slice: wrote " << beforePath << ", " << afterGlslPath << ", "
              << afterHlslPath << ", " << statsPath << "\n";
    std::cout << "removedStatements=" << slice.removedStatements
              << " specializedFunctions=" << slice.specializedFunctions << "\n";
    return 0;
}
