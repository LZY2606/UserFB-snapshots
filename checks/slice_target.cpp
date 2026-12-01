//=============================================================================
// checks/slice_target.cpp
//
// Registration + assertions for the output-component slice API
// (src/HLSLComponentSlice.h). The three groups required by
// task_support/run.sh are registered through task_support/check.h:
//
//   valueflow - real execution of production-generated GLSL through a small
//               C++ adapter (vec types + swizzle proxies + discard), checking
//               selected components, loop-carried values, break/continue,
//               early return and discard/global-write ordering.
//   calls     - per-context helper specialization (same helper, two masks),
//               out/inout passing, side-effect arguments, overloads and dead
//               pure-call removal.
//   compat    - invalid requests, failure retry, source-tree immutability,
//               unreachable unsupported code and HLSL round-trip.
//
// This file defines no main(); task_support/driver.c provides it.
// Only the C++17 standard library and the project sources are used.
//=============================================================================

#include "task_support/check.h"

#include "HLSLComponentSlice.h"
#include "HLSLParser.h"
#include "GLSLGenerator.h"
#include "HLSLTree.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace {

std::string ReplaceAll(std::string s, const std::string& from, const std::string& to);

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

bool Contains(const std::string& hay, const std::string& needle)
{
    return hay.find(needle) != std::string::npos;
}

std::string ReadFile(const std::string& path)
{
    std::ifstream f(path.c_str(), std::ios::binary);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

bool WriteFile(const std::string& path, const std::string& data)
{
    std::ofstream f(path.c_str(), std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f << data;
    return f.good();
}

bool CloseFloat(double got, double want)
{
    return std::isfinite(got) && std::fabs(got - want) <= 1e-5 + 1e-5 * std::fabs(want);
}

// Parses `src` and runs the slice request. The Allocator/Tree must outlive
// the call (they are owned by the case function).
bool SliceShader(const char* src, const char* entry, unsigned mask,
                  M4::Allocator& alloc, M4::HLSLTree& tree, M4::SliceResult& result)
{
    M4::HLSLParser parser(&alloc, "check.hlsl", src, std::strlen(src));
    if (!parser.Parse(&tree))
    {
        std::fprintf(stderr, "[slice-test] HLSL parse failed for '%s'\n", entry ? entry : "?");
        return false;
    }
    M4::SliceRequest request;
    request.entry = entry ? entry : "main";
    request.returnMask = mask;
    return M4::GenerateOutputSlice(&tree, request, result);
}

// Generates the baseline (un-sliced) fragment GLSL for a parsed tree.
std::string BaselineGlsl(M4::HLSLTree& tree, const char* entry = "main")
{
    M4::GLSLGenerator generator;
    if (!generator.Generate(&tree, M4::GLSLGenerator::Target_FragmentShader,
                            M4::GLSLGenerator::Version_140, entry))
        return std::string();
    const char* text = generator.GetResult();
    return text ? std::string(text) : std::string();
}

// Extracts the body of a generated specialized function from HLSL text.
std::string FunctionBody(const std::string& hlsl, const std::string& signaturePrefix)
{
    size_t start = hlsl.find(signaturePrefix);
    if (start == std::string::npos) return std::string();
    size_t brace = hlsl.find('{', start);
    if (brace == std::string::npos) return std::string();
    // HLSLGenerator closes function definitions with "};".
    size_t end = hlsl.find("};", brace);
    if (end == std::string::npos) end = hlsl.size();
    return hlsl.substr(start, end - start);
}

// ---------------------------------------------------------------------------
// Limited C++ execution adapter for the production GLSL subset
// ---------------------------------------------------------------------------

static std::string BuildSwizzleMembers(int n, const char* typeName)
{
    (void)typeName;
    // All permutations of n indices chosen from {0,1,2,3}.
    std::vector<int> idx(n);
    for (int i = 0; i < n; ++i) idx[i] = i;
    std::string members;
    do
    {
        char name[8] = {0};
        for (int i = 0; i < n; ++i) name[i] = "xyzw"[idx[i]];
        char decl[256];
        std::snprintf(decl, sizeof(decl),
                      "    SW%d<%d,%d,%d,%d> %s;\n",
                      n, idx[0], n > 1 ? idx[1] : 0, n > 2 ? idx[2] : 0,
                      n > 3 ? idx[3] : 0, name);
        members += decl;
    } while (std::next_permutation(idx.begin(), idx.end()));
    return members;
}

// The C++ shim text prepended to the transformed GLSL body.
static std::string ShimSource()
{
    std::string shim = R"SHIM(
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

struct SliceDiscard {};
static void __slice_discard() { throw SliceDiscard(); }

struct Vec2 {
    float x, y;
    Vec2() : x(0.0f), y(0.0f) { BindAll(); }
    explicit Vec2(float a) : x(a), y(a) { BindAll(); }
    Vec2(float a, float b) : x(a), y(b) { BindAll(); }
    Vec2(const Vec2& o) : x(o.x), y(o.y) { BindAll(); }
    Vec2& operator=(const Vec2& o) { x = o.x; y = o.y; return *this; }
    float& C(int i) { return i == 0 ? x : y; }
    template<int A, int B, int C, int D> struct SW2 {
        Vec2* o;
        operator Vec2() const { return Vec2(o->C(A), o->C(B)); }
    };
@@MEMBERS2@@
    void BindAll() {
@@BIND2@@
    }
    Vec2 operator+(const Vec2& b) const { return Vec2(x + b.x, y + b.y); }
    Vec2 operator-(const Vec2& b) const { return Vec2(x - b.x, y - b.y); }
    Vec2 operator*(const Vec2& b) const { return Vec2(x * b.x, y * b.y); }
    Vec2 operator/(const Vec2& b) const { return Vec2(x / b.x, y / b.y); }
    Vec2 operator+(float s) const { return Vec2(x + s, y + s); }
    Vec2 operator-(float s) const { return Vec2(x - s, y - s); }
    Vec2 operator*(float s) const { return Vec2(x * s, y * s); }
    Vec2 operator/(float s) const { return Vec2(x / s, y / s); }
    Vec2& operator+=(const Vec2& b) { x += b.x; y += b.y; return *this; }
    Vec2& operator-=(const Vec2& b) { x -= b.x; y -= b.y; return *this; }
    Vec2& operator*=(const Vec2& b) { x *= b.x; y *= b.y; return *this; }
    Vec2& operator/=(const Vec2& b) { x /= b.x; y /= b.y; return *this; }
    Vec2 operator-() const { return Vec2(-x, -y); }
};
Vec2 operator+(float s, const Vec2& v) { return Vec2(s + v.x, s + v.y); }
Vec2 operator-(float s, const Vec2& v) { return Vec2(s - v.x, s - v.y); }
Vec2 operator*(float s, const Vec2& v) { return Vec2(s * v.x, s * v.y); }

struct Vec3 {
    float x, y, z;
    Vec3() : x(0.0f), y(0.0f), z(0.0f) { BindAll(); }
    explicit Vec3(float a) : x(a), y(a), z(a) { BindAll(); }
    Vec3(float a, float b, float c) : x(a), y(b), z(c) { BindAll(); }
    Vec3(const Vec3& o) : x(o.x), y(o.y), z(o.z) { BindAll(); }
    Vec3& operator=(const Vec3& o) { x = o.x; y = o.y; z = o.z; return *this; }
    float& C(int i) { return i == 0 ? x : i == 1 ? y : z; }
    template<int A, int B, int C, int D> struct SW3 {
        Vec3* o;
        operator Vec3() const { return Vec3(o->C(A), o->C(B), o->C(C)); }
    };
@@MEMBERS3@@
    void BindAll() {
@@BIND3@@
    }
    Vec3 operator+(const Vec3& b) const { return Vec3(x + b.x, y + b.y, z + b.z); }
    Vec3 operator-(const Vec3& b) const { return Vec3(x - b.x, y - b.y, z - b.z); }
    Vec3 operator*(const Vec3& b) const { return Vec3(x * b.x, y * b.y, z * b.z); }
    Vec3 operator/(const Vec3& b) const { return Vec3(x / b.x, y / b.y, z / b.z); }
    Vec3 operator+(float s) const { return Vec3(x + s, y + s, z + s); }
    Vec3 operator*(float s) const { return Vec3(x * s, y * s, z * s); }
    Vec3 operator-() const { return Vec3(-x, -y, -z); }
};

struct Vec4 {
    float x, y, z, w;
    Vec4() : x(0.0f), y(0.0f), z(0.0f), w(0.0f) { BindAll(); }
    explicit Vec4(float a) : x(a), y(a), z(a), w(a) { BindAll(); }
    Vec4(float a, float b, float c, float d) : x(a), y(b), z(c), w(d) { BindAll(); }
    Vec4(const Vec4& o) : x(o.x), y(o.y), z(o.z), w(o.w) { BindAll(); }
    Vec4& operator=(const Vec4& o) { x = o.x; y = o.y; z = o.z; w = o.w; return *this; }
    float& C(int i) { return i == 0 ? x : i == 1 ? y : i == 2 ? z : w; }
    template<int A, int B, int C, int D> struct SW4 {
        Vec4* o;
        operator Vec4() const { return Vec4(o->C(A), o->C(B), o->C(C), o->C(D)); }
    };
@@MEMBERS4@@
    void BindAll() {
@@BIND4@@
    }
    Vec4 operator+(const Vec4& b) const { return Vec4(x + b.x, y + b.y, z + b.z, w + b.w); }
    Vec4 operator-(const Vec4& b) const { return Vec4(x - b.x, y - b.y, z - b.z, w - b.w); }
    Vec4 operator*(const Vec4& b) const { return Vec4(x * b.x, y * b.y, z * b.z, w * b.w); }
    Vec4 operator/(const Vec4& b) const { return Vec4(x / b.x, y / b.y, z / b.z, w / b.w); }
    Vec4 operator+(float s) const { return Vec4(x + s, y + s, z + s, w + s); }
    Vec4 operator-(float s) const { return Vec4(x - s, y - s, z - s, w - s); }
    Vec4 operator*(float s) const { return Vec4(x * s, y * s, z * s, w * s); }
    Vec4 operator/(float s) const { return Vec4(x / s, y / s, z / s, w / s); }
    Vec4& operator+=(const Vec4& b) { x += b.x; y += b.y; z += b.z; w += b.w; return *this; }
    Vec4& operator-=(const Vec4& b) { x -= b.x; y -= b.y; z -= b.z; w -= b.w; return *this; }
    Vec4& operator*=(const Vec4& b) { x *= b.x; y *= b.y; z *= b.z; w *= b.w; return *this; }
    Vec4& operator/=(const Vec4& b) { x /= b.x; y /= b.y; z /= b.z; w /= b.w; return *this; }
    Vec4 operator-() const { return Vec4(-x, -y, -z, -w); }
};
Vec4 operator+(float s, const Vec4& v) { return Vec4(s + v.x, s + v.y, s + v.z, s + v.w); }
Vec4 operator-(float s, const Vec4& v) { return Vec4(s - v.x, s - v.y, s - v.z, s - v.w); }
Vec4 operator*(float s, const Vec4& v) { return Vec4(s * v.x, s * v.y, s * v.z, s * v.w); }
)SHIM";

    // Generate all swizzle member declarations.
    shim = ReplaceAll(shim, "@@MEMBERS2@@", BuildSwizzleMembers(2, "Vec2"));
    shim = ReplaceAll(shim, "@@MEMBERS3@@", BuildSwizzleMembers(3, "Vec3"));
    shim = ReplaceAll(shim, "@@MEMBERS4@@", BuildSwizzleMembers(4, "Vec4"));

    // Generate BindAll() bodies: each proxy member gets its owner pointer.
    std::string bind2, bind3, bind4;
    for (int n = 2; n <= 4; ++n)
    {
        std::vector<int> idx(n);
        for (int i = 0; i < n; ++i) idx[i] = i;
        std::string* target = (n == 2) ? &bind2 : (n == 3) ? &bind3 : &bind4;
        do
        {
            char name[8] = {0};
            for (int i = 0; i < n; ++i) name[i] = "xyzw"[idx[i]];
            char line[160];
            std::snprintf(line, sizeof(line), "        %s.o = this;\n", name);
            *target += line;
        } while (std::next_permutation(idx.begin(), idx.end()));
    }
    shim = ReplaceAll(shim, "@@BIND2@@", bind2);
    shim = ReplaceAll(shim, "@@BIND3@@", bind3);
    shim = ReplaceAll(shim, "@@BIND4@@", bind4);
    return shim;
}

static std::string ReplaceAll(std::string s, const std::string& from, const std::string& to)
{
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos)
    {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

// Whole-word type rename and GLSL-qualifier lowering for the extracted body.
static std::string TransformGlslLine(std::string line)
{
    static const char* kQualPairs[][2] = {
        {"inout vec4 ", "vec4& "}, {"out vec4 ", "vec4& "}, {"in vec4 ", "vec4 "},
        {"inout vec3 ", "vec3& "}, {"out vec3 ", "vec3& "}, {"in vec3 ", "vec3 "},
        {"inout vec2 ", "vec2& "}, {"out vec2 ", "vec2& "}, {"in vec2 ", "vec2 "},
        {"inout float ", "float& "}, {"out float ", "float& "}, {"in float ", "float "},
        {"inout int ", "int& "}, {"out int ", "int& "}, {"in int ", "int "},
        {"inout bool ", "bool& "}, {"out bool ", "bool& "}, {"in bool ", "bool "},
    };
    for (size_t i = 0; i < sizeof(kQualPairs) / sizeof(kQualPairs[0]); ++i)
    {
        size_t pos = 0;
        while ((pos = line.find(kQualPairs[i][0], pos)) != std::string::npos)
        {
            line.replace(pos, std::strlen(kQualPairs[i][0]), kQualPairs[i][1]);
            pos += std::strlen(kQualPairs[i][1]);
        }
    }

    // Top-level uniform globals become ordinary C++ globals.
    {
        size_t first = line.find_first_not_of(" \t\r");
        if (first != std::string::npos && line.compare(first, 8, "uniform ") == 0)
            line.erase(first, 8);
    }

    // discard -> throwing adapter call.
    {
        size_t pos = 0;
        while ((pos = line.find("discard", pos)) != std::string::npos)
        {
            bool beforeWord = pos == 0 || !std::isalnum((unsigned char)line[pos - 1]) && line[pos - 1] != '_';
            size_t after = pos + 7;
            bool afterWord = after >= line.size() ||
                             !std::isalnum((unsigned char)line[after]) && line[after] != '_';
            if (beforeWord && afterWord)
                line.replace(pos, 7, "__slice_discard()");
            else
                pos += 7;
        }
    }

    // GLSL vector type names -> C++ adapter types (whole word).
    static const char* kTypes[][2] = {
        {"vec4", "Vec4"}, {"vec3", "Vec3"}, {"vec2", "Vec2"},
    };
    for (size_t i = 0; i < sizeof(kTypes) / sizeof(kTypes[0]); ++i)
    {
        const std::string from = kTypes[i][0];
        const std::string to = kTypes[i][1];
        size_t pos = 0;
        while ((pos = line.find(from, pos)) != std::string::npos)
        {
            bool beforeWord = pos == 0 ||
                !std::isalnum((unsigned char)line[pos - 1]) && line[pos - 1] != '_';
            size_t after = pos + from.size();
            bool afterWord = after >= line.size() ||
                !std::isalnum((unsigned char)line[after]) && line[after] != '_';
            if (beforeWord && afterWord)
            {
                line.replace(pos, from.size(), to);
                pos += to.size();
            }
            else
                pos += from.size();
        }
    }
    return line;
}

// Extracts the retained function/global region of production GLSL (after the
// first #line marker, before the generated "void main()" wrapper) and lowers
// it into compilable C++ with the adapter shim and the test driver appended.
static std::string BuildHarness(const std::string& glsl, const std::string& driver)
{
    std::string cpp = ShimSource();
    cpp += "\n#define main slice_entry\n";

    std::istringstream input(glsl);
    std::string line;
    bool started = false;
    while (std::getline(input, line))
    {
        std::string trimmed = line;
        size_t s = trimmed.find_first_not_of(" \t\r");
        if (s != std::string::npos) trimmed = trimmed.substr(s);
        else trimmed.clear();

        if (!started)
        {
            if (trimmed.rfind("#line", 0) == 0) started = true;
            continue;
        }
        if (trimmed.rfind("#", 0) == 0) continue;
        if (trimmed.rfind("void main()", 0) == 0) break;

        cpp += TransformGlslLine(line);
        cpp += "\n";
    }

    cpp += "\n#undef main\n\n";
    cpp += driver;
    return cpp;
}

struct BridgeResult
{
    bool        compiled;
    bool        ran;
    int         exitCode;
    std::string output;
    std::string diagnostics;
    std::string cppPath;
};

static BridgeResult RunBridge(const std::string& glsl, const std::string& driver,
                              const std::string& tag)
{
    BridgeResult br;
    br.compiled = false; br.ran = false; br.exitCode = -1;

    std::system("mkdir -p .task-build/bridge >/dev/null 2>&1");
    std::string base = ".task-build/bridge/" + tag;
    br.cppPath = base + ".cpp";
    std::string binPath = base + ".bin";
    std::string errPath = base + ".err";
    std::string outPath = base + ".out";

    std::string harness = BuildHarness(glsl, driver);
    if (!WriteFile(br.cppPath, harness))
    {
        br.diagnostics = "cannot write harness " + br.cppPath;
        return br;
    }

    std::string compileCmd = "c++ -std=c++17 -O1 -w \"" + br.cppPath + "\" -o \"" +
                             binPath + "\" 2> \"" + errPath + "\"";
    int compileRc = std::system(compileCmd.c_str());
    if (compileRc != 0)
    {
        br.diagnostics = "compile failed (rc=" + std::to_string(compileRc) + "):\n" +
                         ReadFile(errPath) + "\n--- harness at " + br.cppPath + " ---";
        std::fprintf(stderr, "[bridge:%s] %s\n", tag.c_str(), br.diagnostics.c_str());
        return br;
    }
    br.compiled = true;

    std::string runCmd = "\"" + binPath + "\" > \"" + outPath + "\" 2> \"" + errPath + "\"";
    int runRc = std::system(runCmd.c_str());
    br.exitCode = runRc;
    br.ran = (runRc == 0);
    br.output = ReadFile(outPath);
    br.diagnostics = ReadFile(errPath);
    if (!br.ran)
        std::fprintf(stderr, "[bridge:%s] run failed rc=%d stderr=%s\n", tag.c_str(), runRc,
                     br.diagnostics.c_str());
    return br;
}

// Parses a "VALS <tag> <numbers...>" line into the requested component.
static bool ParseVal(const std::string& output, const std::string& tag, int index, double& value)
{
    std::string marker = "VALS " + tag;
    size_t p = output.find(marker);
    if (p == std::string::npos) return false;
    p += marker.size();
    size_t eol = output.find('\n', p);
    std::string line = output.substr(p, eol == std::string::npos ? std::string::npos : eol - p);
    std::istringstream iss(line);
    for (int i = 0; i <= index; ++i)
        if (!(iss >> value)) return false;
    return true;
}

static bool ExpectVals(const std::string& output, const std::string& tag,
                      const std::vector<double>& want)
{
    for (size_t i = 0; i < want.size(); ++i)
    {
        double got = 0.0;
        if (!ParseVal(output, tag, (int)i, got))
        {
            std::fprintf(stderr, "[expect] missing VALS %s lane %zu in:\n%s\n", tag.c_str(), i,
                         output.c_str());
            return false;
        }
        if (!CloseFloat(got, want[i]))
        {
            std::fprintf(stderr, "[expect] VALS %s lane %zu got %.9g want %.9g\n", tag.c_str(), i,
                         got, want[i]);
            return false;
        }
    }
    return true;
}

// Tree snapshot for the immutability check.
struct TreeSnapshot
{
    std::vector<std::pair<std::string, const void*> > functions;
    const void* entry;
};

static TreeSnapshot Snapshot(M4::HLSLTree& tree, const char* entryName)
{
    TreeSnapshot snap;
    snap.entry = tree.FindFunction(entryName);
    M4::HLSLRoot* root = tree.GetRoot();
    for (M4::HLSLStatement* s = root->statement; s != NULL; s = s->nextStatement)
    {
        if (s->nodeType == M4::HLSLNodeType_Function)
        {
            M4::HLSLFunction* f = static_cast<M4::HLSLFunction*>(s);
            snap.functions.push_back(std::make_pair(f->name ? f->name : "", (const void*)f));
        }
    }
    return snap;
}

static bool SameSnapshot(const TreeSnapshot& a, const TreeSnapshot& b)
{
    return a.entry == b.entry && a.functions == b.functions;
}

} // namespace

// ===========================================================================
// valueflow group
// ===========================================================================

static int case_vf_coverage_kill(void)
{
    const char* src =
        "float4 main(float x : TEXCOORD0) : COLOR0 {\n"
        "    float4 c = float4(1.0, 2.0, 3.0, 4.0);\n"
        "    c.y = 9.0;\n"
        "    return c;\n"
        "}\n";

    M4::Allocator alloc;
    M4::HLSLTree tree(&alloc);

    struct Req { unsigned mask; const char* tag; std::vector<double> want; };
    const Req reqs[] = {
        {3u, "COV3", {1.0, 9.0, 0.0, 0.0}},
        {2u, "COV2", {0.0, 9.0, 0.0, 0.0}},
        {1u, "COV1", {1.0, 0.0, 0.0, 0.0}},
    };

    const char* driver =
        "int main(){\n"
        "  Vec4 r = slice_entry(3.0f);\n"
        "  std::printf(\"VALS DRV %g %g %g %g\\n\", r.x, r.y, r.z, r.w);\n"
        "  return 0;\n"
        "}\n";

    for (size_t i = 0; i < sizeof(reqs) / sizeof(reqs[0]); ++i)
    {
        M4::SliceResult r;
        TASK_CHECK(SliceShader(src, "main", reqs[i].mask, alloc, tree, r));
        TASK_CHECK(r.error.empty());
        std::string tag = std::string("COV") + char('0' + reqs[i].mask);
        // The driver prints a fixed DRV tag; rewrite it per request.
        std::string drv = driver;
        size_t drvPos = drv.find("DRV");
        TASK_CHECK(drvPos != std::string::npos);
        drv.replace(drvPos, 3, reqs[i].tag);
        BridgeResult br = RunBridge(r.glsl, drv, tag);
        TASK_CHECK(br.compiled);
        TASK_CHECK(br.ran);
        TASK_CHECK(ExpectVals(br.output, reqs[i].tag, reqs[i].want));
    }
    return 0;
}

static int case_vf_yx_reorder(void)
{
    const char* src =
        "float4 main(float x : TEXCOORD0) : COLOR0 {\n"
        "    float4 c = float4(1.0, 2.0, 3.0, 4.0);\n"
        "    return c.yxzw;\n"
        "}\n";

    M4::Allocator alloc;
    M4::HLSLTree tree(&alloc);

    const char* driver4 =
        "int main(){\n"
        "  Vec4 r = slice_entry(3.0f);\n"
        "  std::printf(\"VALS YXF %g %g %g %g\\n\", r.x, r.y, r.z, r.w);\n"
        "  return 0;\n"
        "}\n";
    const char* driver1 =
        "int main(){\n"
        "  Vec4 r = slice_entry(3.0f);\n"
        "  std::printf(\"VALS YX1 %g %g %g %g\\n\", r.x, r.y, r.z, r.w);\n"
        "  return 0;\n"
        "}\n";

    {
        M4::SliceResult r;
        TASK_CHECK(SliceShader(src, "main", 15, alloc, tree, r));
        TASK_CHECK(r.error.empty());
        BridgeResult br = RunBridge(r.glsl, driver4, "yx_full");
        TASK_CHECK(br.compiled && br.ran);
        TASK_CHECK(ExpectVals(br.output, "YXF", {2.0, 1.0, 3.0, 4.0}));
    }
    {
        M4::SliceResult r;
        TASK_CHECK(SliceShader(src, "main", 1, alloc, tree, r));
        TASK_CHECK(r.error.empty());
        // Selected output lane x is the reordered swizzle's first component (c.y = 2).
        BridgeResult br = RunBridge(r.glsl, driver1, "yx_mask1");
        TASK_CHECK(br.compiled && br.ran);
        TASK_CHECK(ExpectVals(br.output, "YX1", {2.0, 0.0, 0.0, 0.0}));
        TASK_CHECK(Contains(r.hlsl, ".x"));
    }
    return 0;
}

static int case_vf_loop_carried(void)
{
    const char* src =
        "float main(float x : TEXCOORD0) : COLOR0 {\n"
        "    float4 v = float4(1.0, 2.0, 3.0, 4.0);\n"
        "    float s = 0.0;\n"
        "    for (int i = 0; i < 4; ++i) {\n"
        "        v = v.yzxw;\n"
        "        s = s + float(i);\n"
        "    }\n"
        "    return v.x + s;\n"
        "}\n";

    const char* driver =
        "int main(){\n"
        "  float r = slice_entry(3.0f);\n"
        "  std::printf(\"VALS LOOP %g\\n\", r);\n"
        "  return 0;\n"
        "}\n";

    M4::Allocator alloc;
    M4::HLSLTree tree(&alloc);

    // Sliced production GLSL: four rotation rounds + carried sum => 2 + 6 = 8.
    {
        M4::SliceResult r;
        TASK_CHECK(SliceShader(src, "main", 1, alloc, tree, r));
        TASK_CHECK(r.error.empty());
        TASK_CHECK(r.removedStatements >= 0);
        BridgeResult br = RunBridge(r.glsl, driver, "loop_sliced");
        TASK_CHECK(br.compiled && br.ran);
        TASK_CHECK(ExpectVals(br.output, "LOOP", {8.0}));
        // The loop must survive as a loop, not be flattened into a black box.
        TASK_CHECK(Contains(r.glsl, "for ("));
    }

    // Independent comparison against the un-sliced baseline translation.
    {
        std::string baseline = BaselineGlsl(tree);
        TASK_CHECK(!baseline.empty());
        BridgeResult br = RunBridge(baseline, driver, "loop_baseline");
        TASK_CHECK(br.compiled && br.ran);
        TASK_CHECK(ExpectVals(br.output, "LOOP", {8.0}));
    }
    return 0;
}

static int case_vf_break_continue(void)
{
    const char* src =
        "float main(float x : TEXCOORD0) : COLOR0 {\n"
        "    float sum = 0.0;\n"
        "    for (int i = 0; i < 10; ++i) {\n"
        "        if (i == 2) continue;\n"
        "        if (i == 5) break;\n"
        "        sum = sum + float(i);\n"
        "    }\n"
        "    return sum;\n"
        "}\n";

    const char* driver =
        "int main(){\n"
        "  float r = slice_entry(3.0f);\n"
        "  std::printf(\"VALS BC %g\\n\", r);\n"
        "  return 0;\n"
        "}\n";

    M4::Allocator alloc;
    M4::HLSLTree tree(&alloc);
    M4::SliceResult r;
    TASK_CHECK(SliceShader(src, "main", 1, alloc, tree, r));
    TASK_CHECK(r.error.empty());
    TASK_CHECK(Contains(r.glsl, "continue;"));
    TASK_CHECK(Contains(r.glsl, "break;"));
    BridgeResult br = RunBridge(r.glsl, driver, "bc");
    TASK_CHECK(br.compiled && br.ran);
    // i=0,1 added; i=2 skipped by continue; i=3,4 added; i=5 breaks => 0+1+3+4 = 8.
    TASK_CHECK(ExpectVals(br.output, "BC", {8.0}));
    return 0;
}

static int case_vf_early_return(void)
{
    const char* src =
        "float main(float x : TEXCOORD0) : COLOR0 {\n"
        "    if (x > 0.0) return 11.0;\n"
        "    return 22.0;\n"
        "}\n";

    const char* driver =
        "int main(){\n"
        "  float a = slice_entry(3.0f);\n"
        "  float b = slice_entry(-1.0f);\n"
        "  std::printf(\"VALS ER %g %g\\n\", a, b);\n"
        "  return 0;\n"
        "}\n";

    M4::Allocator alloc;
    M4::HLSLTree tree(&alloc);
    M4::SliceResult r;
    TASK_CHECK(SliceShader(src, "main", 1, alloc, tree, r));
    TASK_CHECK(r.error.empty());
    // GLSL renders the literals with a float() cast wrapper.
    TASK_CHECK(Contains(r.glsl, "11.000000"));
    TASK_CHECK(Contains(r.glsl, "22.000000"));
    TASK_CHECK(Contains(r.glsl, "return float"));
    BridgeResult br = RunBridge(r.glsl, driver, "earlyret");
    TASK_CHECK(br.compiled && br.ran);
    TASK_CHECK(ExpectVals(br.output, "ER", {11.0, 22.0}));
    return 0;
}

static int case_vf_discard_order(void)
{
    const char* src =
        "float g_step = 0.0;\n"
        "void step1() { g_step = 1.0; }\n"
        "void step2() { g_step = 2.0; }\n"
        "float4 main(float x : TEXCOORD0) : COLOR0 {\n"
        "    step1();\n"
        "    if (x > 0.0) { discard; }\n"
        "    step2();\n"
        "    return float4(1.0, 2.0, 3.0, 4.0);\n"
        "}\n";

    const char* driver =
        "int main(){\n"
        "  try {\n"
        "    Vec4 r = slice_entry(3.0f);\n"
        "    std::printf(\"DRET %g %g %g %g\\n\", r.x, r.y, r.z, r.w);\n"
        "  } catch (const SliceDiscard&) { std::printf(\"DISCARDED\\n\"); }\n"
        "  std::printf(\"VALS GSTEP %g\\n\", (double)g_step);\n"
        "  try {\n"
        "    Vec4 r2 = slice_entry(-1.0f);\n"
        "    std::printf(\"DRET2 %g %g %g %g\\n\", r2.x, r2.y, r2.z, r2.w);\n"
        "  } catch (const SliceDiscard&) { std::printf(\"DISCARDED2\\n\"); }\n"
        "  std::printf(\"VALS GSTEP2 %g\\n\", (double)g_step);\n"
        "  return 0;\n"
        "}\n";

    M4::Allocator alloc;
    M4::HLSLTree tree(&alloc);
    M4::SliceResult r;
    TASK_CHECK(SliceShader(src, "main", 15, alloc, tree, r));
    TASK_CHECK(r.error.empty());
    // discard stays inside the original branch position.
    TASK_CHECK(Contains(r.glsl, "discard;") || Contains(r.glsl, "__slice_discard()"));
    BridgeResult br = RunBridge(r.glsl, driver, "discard");
    TASK_CHECK(br.compiled && br.ran);
    TASK_CHECK(Contains(br.output, "DISCARDED"));
    TASK_CHECK(!Contains(br.output, "DRET ")); // first call never returns a color
    double step = 0.0;
    TASK_CHECK(ParseVal(br.output, "GSTEP", 0, step));
    TASK_CHECK(CloseFloat(step, 1.0)); // step2 after the discard did not run
    TASK_CHECK(Contains(br.output, "DRET2 1 2 3 4"));
    double step2 = 0.0;
    TASK_CHECK(ParseVal(br.output, "GSTEP2", 0, step2));
    TASK_CHECK(CloseFloat(step2, 2.0)); // no discard on the negative input
    return 0;
}

// ===========================================================================
// calls group
// ===========================================================================

static int case_calls_two_contexts(void)
{
    const char* src =
        "float4 dual(float4 v) {\n"
        "    float ax = v.x * 2.0;\n"
        "    float ay = v.y * 3.0;\n"
        "    return float4(ax, ay, v.z, v.w);\n"
        "}\n"
        "float4 main(float x : TEXCOORD0) : COLOR0 {\n"
        "    float4 a = float4(1.0, 2.0, 3.0, 4.0);\n"
        "    float fx = dual(a).x;\n"
        "    float fy = dual(a).y;\n"
        "    return float4(fx, fy, 0.0, 1.0);\n"
        "}\n";

    const char* driver =
        "int main(){\n"
        "  Vec4 r = slice_entry(3.0f);\n"
        "  std::printf(\"VALS TWO %g %g %g %g\\n\", r.x, r.y, r.z, r.w);\n"
        "  return 0;\n"
        "}\n";

    M4::Allocator alloc;
    M4::HLSLTree tree(&alloc);
    M4::SliceResult r;
    TASK_CHECK(SliceShader(src, "main", 15, alloc, tree, r));
    TASK_CHECK(r.error.empty());
    TASK_CHECK(r.specializedFunctions == 2);

    // Two distinct specialized versions of the same helper.
    size_t q1 = r.hlsl.find("dual__slice0_q1");
    size_t q2 = r.hlsl.find("dual__slice1_q2");
    TASK_CHECK(q1 != std::string::npos);
    TASK_CHECK(q2 != std::string::npos);
    TASK_CHECK(q1 != q2);

    // Each context prunes the computation serving the other component.
    std::string bodyX = FunctionBody(r.hlsl, "dual__slice0_q1");
    std::string bodyY = FunctionBody(r.hlsl, "dual__slice1_q2");
    TASK_CHECK(!bodyX.empty() && !bodyY.empty());
    TASK_CHECK(Contains(bodyX, "ax"));
    TASK_CHECK(!Contains(bodyX, "ay"));
    TASK_CHECK(Contains(bodyY, "ay"));
    TASK_CHECK(!Contains(bodyY, "ax"));

    // The unspecialized full helper definition must be gone.
    TASK_CHECK(!Contains(r.hlsl, "float4 dual(float4 v)"));
    TASK_CHECK(!Contains(r.glsl, "vec4 dual(vec4 v)"));

    BridgeResult br = RunBridge(r.glsl, driver, "twoctx");
    TASK_CHECK(br.compiled && br.ran);
    TASK_CHECK(ExpectVals(br.output, "TWO", {2.0, 6.0, 0.0, 1.0}));
    return 0;
}

static int case_calls_out_inout(void)
{
    const char* src =
        "void addOut(float a, out float o) { o = a + 10.0; }\n"
        "void swap2(inout float a, inout float b) { float t = a; a = b; b = t; }\n"
        "float4 main(float x : TEXCOORD0) : COLOR0 {\n"
        "    float o = 0.0;\n"
        "    addOut(x, o);\n"
        "    float p = x;\n"
        "    float q = x + 1.0;\n"
        "    swap2(p, q);\n"
        "    return float4(o, p, q, 0.0);\n"
        "}\n";

    const char* driver =
        "int main(){\n"
        "  Vec4 r = slice_entry(3.0f);\n"
        "  std::printf(\"VALS OIO %g %g %g %g\\n\", r.x, r.y, r.z, r.w);\n"
        "  return 0;\n"
        "}\n";

    M4::Allocator alloc;
    M4::HLSLTree tree(&alloc);
    M4::SliceResult r;
    TASK_CHECK(SliceShader(src, "main", 15, alloc, tree, r));
    TASK_CHECK(r.error.empty());
    TASK_CHECK(r.specializedFunctions == 2);
    // Parameter shapes/modifiers survive into the production GLSL.
    TASK_CHECK(Contains(r.glsl, "out float"));
    TASK_CHECK(Contains(r.glsl, "inout float"));
    TASK_CHECK(Contains(r.hlsl, "out float o"));
    TASK_CHECK(Contains(r.hlsl, "inout float a"));
    // Bodies must survive (not empty specialized wrappers).
    TASK_CHECK(Contains(r.hlsl, "o = (a + 10.000000)") || Contains(r.hlsl, "o = a + 10"));
    TASK_CHECK(Contains(r.hlsl, "b = t"));

    BridgeResult br = RunBridge(r.glsl, driver, "outinout");
    TASK_CHECK(br.compiled && br.ran);
    // o = 3+10 = 13; swap(p=3,q=4) -> p=4, q=3.
    TASK_CHECK(ExpectVals(br.output, "OIO", {13.0, 4.0, 3.0, 0.0}));
    return 0;
}

static int case_calls_side_effect_args(void)
{
    const char* src =
        "float g_se = 0.0;\n"
        "float effectArg(float v) { g_se = 7.0; return v; }\n"
        "void sink(float unused) { }\n"
        "float deadPure(float v) { return v * 123.0; }\n"
        "float4 main(float x : TEXCOORD0) : COLOR0 {\n"
        "    float z = deadPure(x);\n"
        "    sink(effectArg(x));\n"
        "    return float4(g_se, x, 0.0, 1.0);\n"
        "}\n";

    const char* driver =
        "int main(){\n"
        "  Vec4 r = slice_entry(3.0f);\n"
        "  std::printf(\"VALS SA %g %g %g %g\\n\", r.x, r.y, r.z, r.w);\n"
        "  return 0;\n"
        "}\n";

    M4::Allocator alloc;
    M4::HLSLTree tree(&alloc);
    M4::SliceResult r;
    TASK_CHECK(SliceShader(src, "main", 15, alloc, tree, r));
    TASK_CHECK(r.error.empty());
    // The effectful argument helper and the sink call survive.
    TASK_CHECK(Contains(r.hlsl, "effectArg__slice"));
    TASK_CHECK(Contains(r.hlsl, "sink__slice"));
    TASK_CHECK(Contains(r.glsl, "g_se ="));
    TASK_CHECK(Contains(r.glsl, "7.000000"));
    // The pure helper serving only the dead local z disappears entirely.
    TASK_CHECK(!Contains(r.hlsl, "deadPure"));
    TASK_CHECK(!Contains(r.glsl, "deadPure"));
    TASK_CHECK(r.removedStatements >= 1);

    BridgeResult br = RunBridge(r.glsl, driver, "sidearg");
    TASK_CHECK(br.compiled && br.ran);
    // The argument side effect (global write) executes in the original call spot.
    TASK_CHECK(ExpectVals(br.output, "SA", {7.0, 3.0, 0.0, 1.0}));
    return 0;
}

static int case_calls_overloads(void)
{
    const char* src =
        "float ov(float x) { return x + 1.0; }\n"
        "float ov(float2 v) { return v.x + v.y + 10.0; }\n"
        "float4 main(float x : TEXCOORD0) : COLOR0 {\n"
        "    float a = ov(x);\n"
        "    float2 v = float2(x, x + 2.0);\n"
        "    float b = ov(v);\n"
        "    return float4(a, b, 0.0, 1.0);\n"
        "}\n";

    const char* driver =
        "int main(){\n"
        "  Vec4 r = slice_entry(3.0f);\n"
        "  std::printf(\"VALS OV %g %g %g %g\\n\", r.x, r.y, r.z, r.w);\n"
        "  return 0;\n"
        "}\n";

    M4::Allocator alloc;
    M4::HLSLTree tree(&alloc);
    M4::SliceResult r;
    TASK_CHECK(SliceShader(src, "main", 15, alloc, tree, r));
    TASK_CHECK(r.error.empty());
    // Real overloads produce two distinct specialized versions.
    TASK_CHECK(r.specializedFunctions == 2);
    TASK_CHECK(Contains(r.hlsl, "ov__slice"));
    BridgeResult br = RunBridge(r.glsl, driver, "overload");
    TASK_CHECK(br.compiled && br.ran);
    // ov(3) = 4; v = (3,5); ov(v) = 3 + 5 + 10 = 18.
    TASK_CHECK(ExpectVals(br.output, "OV", {4.0, 18.0, 0.0, 1.0}));
    return 0;
}

static int case_calls_shadow_locals(void)
{
    // The inner block declares its own `t` which shadows the outer one; binding
    // identity must follow the scope, not the shared name string.
    const char* src =
        "float scale(float a) { return a * 2.0; }\n"
        "float4 main(float x : TEXCOORD0) : COLOR0 {\n"
        "    float t = scale(x);\n"
        "    float4 c = float4(t, 0.0, 0.0, 0.0);\n"
        "    {\n"
        "        float t = scale(x + 2.0);\n"
        "        c.y = t;\n"
        "    }\n"
        "    c.z = scale(x);\n"
        "    return c;\n"
        "}\n";

    const char* driver =
        "int main(){\n"
        "  Vec4 r = slice_entry(3.0f);\n"
        "  std::printf(\"VALS SHADOW %g %g %g %g\\n\", r.x, r.y, r.z, r.w);\n"
        "  return 0;\n"
        "}\n";

    M4::Allocator alloc;
    M4::HLSLTree tree(&alloc);
    M4::SliceResult r;
    TASK_CHECK(SliceShader(src, "main", 15, alloc, tree, r));
    TASK_CHECK(r.error.empty());
    // Both shadowed declarations survive in their own nested scope.
    TASK_CHECK(Contains(r.hlsl, "float t = scale__slice"));
    BridgeResult br = RunBridge(r.glsl, driver, "shadow");
    TASK_CHECK(br.compiled && br.ran);
    // x=3: outer t = scale(3) = 6 -> c.x; inner t = scale(5) = 10 -> c.y;
    // c.z = scale(3) = 6; c.w = 0.
    TASK_CHECK(ExpectVals(br.output, "SHADOW", {6.0, 10.0, 6.0, 0.0}));
    return 0;
}

// ===========================================================================
// compat group
// ===========================================================================

static int case_compat_validation_retry_immutable(void)
{
    const char* src =
        "struct UnusedStruct { float a; };\n"
        "float4x4 unusedMatrix;\n"
        "float deadMatrixHelper(float4x4 m) { return float4(m[0][0], 0.0, 0.0, 0.0); }\n"
        "float liveHelper(float x) { return x * 2.0; }\n"
        "float4 main(float x : TEXCOORD0) : COLOR0 {\n"
        "    float keep = liveHelper(x);\n"
        "    float dead = liveHelper(x + 1.0);\n"
        "    return float4(keep, 0.0, 0.0, 1.0);\n"
        "}\n";

    M4::Allocator alloc;
    M4::HLSLTree tree(&alloc);
    M4::HLSLParser parser(&alloc, "compat.hlsl", src, std::strlen(src));
    TASK_CHECK(parser.Parse(&tree));

    TreeSnapshot before = Snapshot(tree, "main");
    const void* mainPtr = tree.FindFunction("main");
    TASK_CHECK(mainPtr != NULL);

    // Unreachable unsupported declarations do not block the request and are
    // removed from the sliced output.
    {
        M4::SliceResult r;
        TASK_CHECK(M4::GenerateOutputSlice(&tree, M4::SliceRequest{"main", 1}, r));
        TASK_CHECK(r.error.empty());
        TASK_CHECK(!Contains(r.hlsl, "UnusedStruct"));
        TASK_CHECK(!Contains(r.hlsl, "deadMatrixHelper"));
        TASK_CHECK(Contains(r.hlsl, "liveHelper__slice"));
        TASK_CHECK(r.removedStatements >= 1);
    }

    // Invalid mask (bits beyond float4 width) -> false, cleared result, reason.
    {
        M4::SliceResult r;
        M4::SliceRequest q; q.entry = "main"; q.returnMask = 0x10u;
        TASK_CHECK(!M4::GenerateOutputSlice(&tree, q, r));
        TASK_CHECK(!r.error.empty());
        TASK_CHECK(r.hlsl.empty() && r.glsl.empty());
        TASK_CHECK(r.removedStatements == 0 && r.specializedFunctions == 0);
    }

    // Zero mask -> failure.
    {
        M4::SliceResult r;
        M4::SliceRequest q; q.entry = "main"; q.returnMask = 0;
        TASK_CHECK(!M4::GenerateOutputSlice(&tree, q, r));
        TASK_CHECK(!r.error.empty());
    }

    // Missing entry -> failure.
    {
        M4::SliceResult r;
        M4::SliceRequest q; q.entry = "no_such_entry"; q.returnMask = 15;
        TASK_CHECK(!M4::GenerateOutputSlice(&tree, q, r));
        TASK_CHECK(Contains(r.error, "no_such_entry"));
    }

    // Null tree -> failure, no crash.
    {
        M4::SliceResult r;
        TASK_CHECK(!M4::GenerateOutputSlice(NULL, M4::SliceRequest{"main", 15}, r));
        TASK_CHECK(!r.error.empty());
    }

    // The original tree is untouched after all calls (bindings/links/hidden).
    TreeSnapshot after = Snapshot(tree, "main");
    TASK_CHECK(SameSnapshot(before, after));
    TASK_CHECK(tree.FindFunction("main") == mainPtr);
    M4::HLSLFunction* mainFn = static_cast<M4::HLSLFunction*>(tree.FindFunction("main"));
    TASK_CHECK(mainFn != NULL && !mainFn->hidden);
    TASK_CHECK(tree.FindFunction("liveHelper") != NULL);
    TASK_CHECK(!tree.FindFunction("liveHelper")->hidden);

    // The tree is still usable after failed requests: a valid retry succeeds.
    {
        M4::SliceResult r;
        TASK_CHECK(M4::GenerateOutputSlice(&tree, M4::SliceRequest{"main", 1}, r));
        TASK_CHECK(r.error.empty());
        TASK_CHECK(!r.hlsl.empty() && !r.glsl.empty());
    }
    return 0;
}

static int case_compat_reachable_unsupported(void)
{
    const char* src =
        "float4 main(float x : TEXCOORD0) : COLOR0 {\n"
        "    return float4(sin(x), 0.0, 0.0, 1.0);\n"
        "}\n";

    M4::Allocator alloc;
    M4::HLSLTree tree(&alloc);
    M4::SliceResult r;
    bool ok = SliceShader(src, "main", 15, alloc, tree, r);
    TASK_CHECK(!ok);
    TASK_CHECK(!r.error.empty());
    TASK_CHECK(Contains(r.error, "sin"));
    TASK_CHECK(r.hlsl.empty() && r.glsl.empty());
    TASK_CHECK(r.removedStatements == 0 && r.specializedFunctions == 0);

    // Failure must not damage the source tree: the ordinary GLSL production
    // path still translates it (baseline keeps the intrinsic call).
    std::string baseline = BaselineGlsl(tree);
    TASK_CHECK(!baseline.empty());
    TASK_CHECK(Contains(baseline, "sin("));
    return 0;
}

static int case_compat_hlsl_roundtrip_exec(void)
{
    const char* src =
        "float4 dual(float4 v) {\n"
        "    float ax = v.x * 2.0;\n"
        "    float ay = v.y * 3.0;\n"
        "    return float4(ax, ay, v.z, v.w);\n"
        "}\n"
        "float4 main(float x : TEXCOORD0) : COLOR0 {\n"
        "    float4 a = float4(1.0, 2.0, 3.0, 4.0);\n"
        "    float fx = dual(a).x;\n"
        "    float fy = dual(a).y;\n"
        "    return float4(fx, fy, 0.0, 1.0);\n"
        "}\n";

    const char* driver =
        "int main(){\n"
        "  Vec4 r = slice_entry(3.0f);\n"
        "  std::printf(\"VALS RT %g %g %g %g\\n\", r.x, r.y, r.z, r.w);\n"
        "  return 0;\n"
        "}\n";

    M4::Allocator alloc;
    M4::HLSLTree tree(&alloc);
    M4::SliceResult r;
    TASK_CHECK(SliceShader(src, "main", 15, alloc, tree, r));
    TASK_CHECK(r.error.empty());

    // r.hlsl must be re-parseable by the existing parser with its entry.
    M4::Allocator rtAlloc;
    M4::HLSLTree rtTree(&rtAlloc);
    M4::HLSLParser rtParser(&rtAlloc, "roundtrip.hlsl", r.hlsl.data(), r.hlsl.size());
    TASK_CHECK(rtParser.Parse(&rtTree));
    TASK_CHECK(rtTree.FindFunction("main") != NULL);

    // GLSL produced by the existing generator from the re-parsed sliced HLSL
    // must execute to the same hand-computed values.
    std::string rtGlsl = BaselineGlsl(rtTree, "main");
    TASK_CHECK(!rtGlsl.empty());
    BridgeResult br = RunBridge(rtGlsl, driver, "roundtrip");
    TASK_CHECK(br.compiled && br.ran);
    TASK_CHECK(ExpectVals(br.output, "RT", {2.0, 6.0, 0.0, 1.0}));
    return 0;
}

// ---------------------------------------------------------------------------
// Registration consumed by task_support/driver.c
// ---------------------------------------------------------------------------

const struct task_case task_cases[] = {
    {"valueflow", "coverage_kill",      case_vf_coverage_kill},
    {"valueflow", "yx_reorder",         case_vf_yx_reorder},
    {"valueflow", "loop_carried",       case_vf_loop_carried},
    {"valueflow", "break_continue",     case_vf_break_continue},
    {"valueflow", "early_return",       case_vf_early_return},
    {"valueflow", "discard_order",      case_vf_discard_order},
    {"calls",     "two_contexts",       case_calls_two_contexts},
    {"calls",     "out_inout",          case_calls_out_inout},
    {"calls",     "side_effect_args",   case_calls_side_effect_args},
    {"calls",     "overloads",          case_calls_overloads},
    {"calls",     "shadow_locals",      case_calls_shadow_locals},
    {"compat",    "validation_retry",   case_compat_validation_retry_immutable},
    {"compat",    "reachable_unsupported", case_compat_reachable_unsupported},
    {"compat",    "hlsl_roundtrip",     case_compat_hlsl_roundtrip_exec},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
