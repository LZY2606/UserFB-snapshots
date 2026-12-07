// Task checks for full float RxC matrix support (R,C in 2..4).
//
// Groups:
//   shape   - real AST result types and illegal-call / constructor / index errors
//   algebra - numeric verification of construction, row reads, transpose and
//             chained mul by actually compiling+running the GENERATED GLSL
//             (via checks/m4_glsl_shim.hpp) in both output paths
//   compat  - legacy shaders, HLSL writeback round-trip and repeated generation
#include "task_support/check.h"

#include "HLSLParser.h"
#include "GLSLGenerator.h"
#include "HLSLGenerator.h"
#include "HLSLTree.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <string>
#include <vector>
#include <map>
#include <sstream>
#include <fstream>
#include <iterator>
#include <unistd.h>

using namespace M4;

namespace {

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

std::string ReadFileText(const char* path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return std::string();
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

bool WriteFileText(const char* path, const std::string& text)
{
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f << text;
    return f.good();
}

std::string JoinNumbers(const std::vector<float>& values)
{
    std::ostringstream os;
    for (size_t i = 0; i < values.size(); ++i)
    {
        if (i) os << ",";
        // Integer-valued inputs are emitted as integers so the generated
        // constructors match the intended row-major scalar sequence exactly.
        float v = values[i];
        if (v == floorf(v) && fabsf(v) < 1e7f)
            os << (long long)v;
        else
            os << v;
    }
    return os.str();
}

struct ParsedShader
{
    Allocator  alloc;
    HLSLTree   tree;
    HLSLParser parser;
    bool       ok;

    ParsedShader(const std::string& source, const char* fileName = "check.hlsl")
        : tree(&alloc), parser(&alloc, fileName, source.data(), source.size()), ok(false)
    {
        ok = parser.Parse(&tree);
    }
};

bool GenerateGLSL(const std::string& source, unsigned flags, const char* entry, std::string& output)
{
    Allocator alloc;
    HLSLTree tree(&alloc);
    HLSLParser parser(&alloc, "check.hlsl", source.data(), source.size());
    if (!parser.Parse(&tree)) return false;

    GLSLGenerator gen;
    GLSLGenerator::Options options;
    options.flags = flags;
    if (!gen.Generate(&tree, GLSLGenerator::Target_FragmentShader, GLSLGenerator::Version_140, entry, options))
        return false;
    output = gen.GetResult();
    return true;
}

// Captures parser error output (Log_Error writes to stdout) while running.
bool ParseExpectFailureWithLocation(const std::string& source, const char* fileTag, std::string& captured)
{
    const char* logPath = ".task-build/shape_parse_errors.log";
    int savedStdout = dup(STDOUT_FILENO);
    FILE* cap = freopen(logPath, "w", stdout);
    (void)cap;

    Allocator alloc;
    HLSLTree tree(&alloc);
    HLSLParser parser(&alloc, fileTag, source.data(), source.size());
    bool parsed = parser.Parse(&tree);
    fflush(stdout);

    dup2(savedStdout, STDOUT_FILENO);
    close(savedStdout);

    captured = ReadFileText(logPath);
    return !parsed;
}

// ---------------------------------------------------------------------------
// AST visitor collecting the nodes shape checks assert on
// ---------------------------------------------------------------------------

struct ShapeVisitor : HLSLTreeVisitor
{
    struct CallInfo { std::string name; HLSLBaseType result; int line; };
    struct AccessInfo { HLSLBaseType object; HLSLBaseType result; int line; };
    struct DeclInfo { std::string name; HLSLBaseType type; bool array; };
    struct FieldInfo { std::string name; HLSLBaseType type; };

    std::vector<CallInfo>  calls;
    std::vector<AccessInfo> accesses;
    std::vector<DeclInfo>  decls;
    std::vector<FieldInfo> fields;

    virtual void VisitFunctionCall(HLSLFunctionCall* node)
    {
        calls.push_back(CallInfo{ node->function ? node->function->name : "?",
                                  node->expressionType.baseType, node->line });
        HLSLTreeVisitor::VisitFunctionCall(node);
    }
    virtual void VisitArrayAccess(HLSLArrayAccess* node)
    {
        accesses.push_back(AccessInfo{ node->array ? node->array->expressionType.baseType : HLSLBaseType_Unknown,
                                       node->expressionType.baseType, node->line });
        HLSLTreeVisitor::VisitArrayAccess(node);
    }
    virtual void VisitDeclaration(HLSLDeclaration* node)
    {
        decls.push_back(DeclInfo{ node->name ? node->name : "", node->type.baseType, node->type.array });
        HLSLTreeVisitor::VisitDeclaration(node);
    }
    virtual void VisitStructField(HLSLStructField* node)
    {
        fields.push_back(FieldInfo{ node->name ? node->name : "", node->type.baseType });
        HLSLTreeVisitor::VisitStructField(node);
    }
};

bool HasDeclType(const ShapeVisitor& v, HLSLBaseType t)
{
    for (size_t i = 0; i < v.decls.size(); ++i)
        if (v.decls[i].type == t) return true;
    return false;
}

bool HasField(const ShapeVisitor& v, const char* name, HLSLBaseType type)
{
    for (size_t i = 0; i < v.fields.size(); ++i)
        if (v.fields[i].name == name && v.fields[i].type == type) return true;
    return false;
}

// ---------------------------------------------------------------------------
// Finite execution adapter: compile the real generated GLSL (transformed to
// C++ with checks/m4_glsl_shim.hpp) and run it, collecting printed outputs.
// ---------------------------------------------------------------------------

struct OutSpec
{
    std::string name;
    bool        isMatrix;
    int         rows;
    int         cols; // vector length when !isMatrix
};

static int g_execSeq = 0;

std::string TransformGLSLToCpp(const std::string& glsl, const std::string& shimText,
                             const std::vector<OutSpec>& outs)
{
    std::string cpp = shimText;
    cpp += "\n";

    auto isIdentChar = [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
               (c >= '0' && c <= '9') || c == '_';
    };
    auto stripWord = [&](std::string& s, const char* word) {
        size_t wlen = std::strlen(word);
        size_t pos = 0;
        while ((pos = s.find(word, pos)) != std::string::npos)
        {
            bool beforeOk = (pos == 0) || !isIdentChar(s[pos - 1]);
            size_t after = pos + wlen;
            bool afterOk = (after >= s.size()) || !isIdentChar(s[after]);
            if (beforeOk && afterOk)
                s.erase(pos, wlen);
            else
                pos += wlen;
        }
    };

    std::istringstream in(glsl);
    std::string line;
    while (std::getline(in, line))
    {
        if (!line.empty() && line[0] == '#')
            continue; // drop #version / #pragma / #line / #extension
        stripWord(line, "inout");
        stripWord(line, "uniform");
        stripWord(line, "in");
        stripWord(line, "out");
        // The generated fragment wrapper is the only 'main' (entry is named 'alg').
        size_t p = line.find("void main()");
        if (p != std::string::npos)
            line.replace(p, std::strlen("void main()"), "void m4_wrapper()");
        cpp += line;
        cpp += "\n";
    }

    cpp += "int main() {\n    m4_wrapper();\n";
    for (size_t i = 0; i < outs.size(); ++i)
    {
        if (outs[i].isMatrix)
            cpp += "    print_mat(\"" + outs[i].name + "\", " + outs[i].name + ");\n";
        else
            cpp += "    print_vec(\"" + outs[i].name + "\", " + outs[i].name + ");\n";
    }
    cpp += "    return 0;\n}\n";
    return cpp;
}

bool ExecuteGeneratedGLSL(const std::string& source, unsigned flags,
                          const std::vector<OutSpec>& outs,
                          std::map<std::string, std::vector<float> >& actual,
                          std::string& diagnostics)
{
    std::string glsl;
    if (!GenerateGLSL(source, flags, "alg", glsl))
    {
        diagnostics = "GLSL generation failed";
        return false;
    }

    std::string shim = ReadFileText("checks/m4_glsl_shim.hpp");
    if (shim.empty())
    {
        diagnostics = "cannot read checks/m4_glsl_shim.hpp";
        return false;
    }

    std::string cpp = TransformGLSLToCpp(glsl, shim, outs);

    int seq = ++g_execSeq;
    char cppPath[128], binPath[128], ccLogPath[128], outPath[128];
    std::snprintf(cppPath,    sizeof(cppPath),    ".task-build/m4exec_%d.cpp", seq);
    std::snprintf(binPath,    sizeof(binPath),    ".task-build/m4exec_%d.bin", seq);
    std::snprintf(ccLogPath,  sizeof(ccLogPath),  ".task-build/m4exec_%d_cc.log", seq);
    std::snprintf(outPath,    sizeof(outPath),    ".task-build/m4exec_%d_out.txt", seq);

    std::system("mkdir -p .task-build");
    if (!WriteFileText(cppPath, cpp))
    {
        diagnostics = "cannot write generated cpp";
        return false;
    }

    char cmd[512];
    std::snprintf(cmd, sizeof(cmd),
                  "c++ -std=c++11 -O0 -w %s -o %s 2> %s",
                  cppPath, binPath, ccLogPath);
    int ccRc = std::system(cmd);
    if (ccRc != 0)
    {
        diagnostics = "C++ adapter compile failed:\n" + ReadFileText(ccLogPath);
        return false;
    }

    std::snprintf(cmd, sizeof(cmd), "%s > %s", binPath, outPath);
    std::system(cmd);

    std::string output = ReadFileText(outPath);
    std::istringstream lines(output);
    std::string line;
    while (std::getline(lines, line))
    {
        if (line.size() < 2) continue;
        std::istringstream ls(line);
        char tag;
        ls >> tag;
        if (tag != 'M' && tag != 'V') continue;
        std::string name;
        int dim1 = 0, dim2 = 0;
        ls >> name >> dim1;
        if (tag == 'M') ls >> dim2;
        std::vector<float> values;
        float value;
        while (ls >> value) values.push_back(value);
        actual[name] = values;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Reference row-major matrix model used to compute expected numeric results
// ---------------------------------------------------------------------------

struct RefMat
{
    int R, C;
    std::vector<float> v; // R*C row-major
    RefMat(int r = 0, int c = 0) : R(r), C(c), v((size_t)r * c, 0.0f) {}
    float at(int r, int c) const { return v[(size_t)r * C + c]; }
};

RefMat RefTranspose(const RefMat& m)
{
    RefMat t(m.C, m.R);
    for (int r = 0; r < m.R; ++r)
        for (int c = 0; c < m.C; ++c)
            t.v[(size_t)c * m.R + r] = m.at(r, c);
    return t;
}

RefMat RefMulMM(const RefMat& a, const RefMat& b)
{
    // a: R1 x C1, b: R2 x C2 with C1 == R2 -> R1 x C2
    RefMat r(a.R, b.C);
    for (int i = 0; i < a.R; ++i)
        for (int j = 0; j < b.C; ++j)
        {
            float sum = 0.0f;
            for (int k = 0; k < a.C; ++k)
                sum += a.at(i, k) * b.at(k, j);
            r.v[(size_t)i * r.C + j] = sum;
        }
    return r;
}

std::vector<float> RefMulMv(const RefMat& m, const std::vector<float>& x)
{
    // m: R x C, x length C -> R
    std::vector<float> r(m.R, 0.0f);
    for (int i = 0; i < m.R; ++i)
        for (int j = 0; j < m.C; ++j)
            r[i] += m.at(i, j) * x[j];
    return r;
}

std::vector<float> RefMulVm(const std::vector<float>& v, const RefMat& m)
{
    // v length R, m: R x C -> C
    std::vector<float> r(m.C, 0.0f);
    for (int j = 0; j < m.C; ++j)
        for (int i = 0; i < m.R; ++i)
            r[j] += v[i] * m.at(i, j);
    return r;
}

// ---------------------------------------------------------------------------
// Algebra case: one generated shader exercising the whole grid; executed in
// both GLSL output paths and compared against the row-major reference model.
// ---------------------------------------------------------------------------

struct AlgGlobal
{
    std::string name;
    bool        isMatrix;
    int         R, C;                 // matrix shape; vector: R = length, C = 0
    std::string hlslType;
    std::vector<float> values;        // matrix row-major / vector components
    bool        vectorCtor = false;  // matrix built from R row vectors
};

static int RunAlgebraGrid()
{
    std::vector<AlgGlobal> globals;
    std::map<std::string, std::vector<float> > expected;
    std::vector<OutSpec> outs;

    auto addMatrix = [&](const char* name, int R, int C, const std::string& type,
                         std::initializer_list<float> values, bool vectorCtor = false) -> RefMat
    {
        AlgGlobal g;
        g.name = name; g.isMatrix = true; g.R = R; g.C = C; g.hlslType = type;
        g.vectorCtor = vectorCtor;
        g.values.assign(values.begin(), values.end());
        globals.push_back(g);
        outs.push_back(OutSpec{ name, true, R, C });
        RefMat m(R, C);
        m.v = g.values;
        expected[name] = g.values;
        return m;
    };
    auto addVector = [&](const char* name, int n, const std::string& type,
                         std::initializer_list<float> values)
    {
        AlgGlobal g;
        g.name = name; g.isMatrix = false; g.R = n; g.C = 0; g.hlslType = type;
        g.values.assign(values.begin(), values.end());
        globals.push_back(g);
        outs.push_back(OutSpec{ name, false, n, 0 });
        expected[name] = g.values;
    };
    auto addMatrixResult = [&](const char* name, const RefMat& m)
    {
        AlgGlobal g;
        g.name = name; g.isMatrix = true; g.R = m.R; g.C = m.C;
        g.hlslType = std::string("float") + char('0' + m.R) + "x" + char('0' + m.C);
        g.values = m.v;
        globals.push_back(g);
        outs.push_back(OutSpec{ name, true, m.R, m.C });
        expected[name] = m.v;
    };
    auto addVectorResult = [&](const char* name, int n, const std::string& type,
                               const std::vector<float>& values)
    {
        AlgGlobal g;
        g.name = name; g.isMatrix = false; g.R = n; g.C = 0; g.hlslType = type;
        g.values = values;
        globals.push_back(g);
        outs.push_back(OutSpec{ name, false, n, 0 });
        expected[name] = values;
    };

    // Distinct, non-symmetric element values so any row/column swap is visible.
    RefMat m23  = addMatrix("g_m23", 2, 3, "float2x3", {11,12,13, 21,22,23});
    RefMat m24  = addMatrix("g_m24", 2, 4, "float2x4", {101,102,103,104, 201,202,203,204});
    RefMat m32  = addMatrix("g_m32", 3, 2, "float3x2", {31,32, 41,42, 51,52});
    RefMat m34  = addMatrix("g_m34", 3, 4, "float3x4",
                            {301,302,303,304, 401,402,403,404, 501,502,503,504});
    RefMat m42  = addMatrix("g_m42", 4, 2, "float4x2",
                            {401,402, 501,502, 601,602, 701,702});
    RefMat m43  = addMatrix("g_m43", 4, 3, "float4x3",
                            {411,412,413, 511,512,513, 611,612,613, 711,712,713});
    RefMat m33id = addMatrix("g_m33id", 3, 3, "float3x3", {1,0,0, 0,1,0, 0,0,1});
    // Construction from R row vectors (each a floatC) instead of flat scalars.
    RefMat v23  = addMatrix("g_v23", 2, 3, "float2x3", {1,2,3, 4,5,6}, /*vectorCtor=*/true);

    // Row reads m[r] -> floatC for every row of each asymmetric matrix.
    // Copy the source data out before addVectorResult() may reallocate globals.
    const char* rowMatrixNames[] = {"g_m23","g_m24","g_m32","g_m34","g_m42","g_m43","g_v23"};
    for (size_t ni = 0; ni < sizeof(rowMatrixNames)/sizeof(rowMatrixNames[0]); ++ni)
    {
        const AlgGlobal* mg = NULL;
        for (size_t i = 0; i < globals.size(); ++i)
            if (globals[i].name == rowMatrixNames[ni]) { mg = &globals[i]; break; }
        TASK_CHECK(mg != NULL);
        int R = mg->R, C = mg->C;
        std::string mname = mg->name;
        std::vector<float> mvals = mg->values;
        for (int r = 0; r < R; ++r)
        {
            std::vector<float> row(C);
            for (int c = 0; c < C; ++c) row[c] = mvals[(size_t)r * C + c];
            std::string name = "g_row_" + mname + "_" + std::string(1, char('0' + r));
            std::string type = std::string("float") + char('0' + C);
            addVectorResult(name.c_str(), C, type, row);
        }
    }

    // Transpose for every asymmetric matrix (plus the vector-ctor 2x3).
    const char* transNames[] = {"g_m23","g_m24","g_m32","g_m34","g_m42","g_m43","g_v23"};
    for (size_t ti = 0; ti < sizeof(transNames)/sizeof(transNames[0]); ++ti)
    {
        const AlgGlobal* mg = NULL;
        for (size_t i = 0; i < globals.size(); ++i)
            if (globals[i].name == transNames[ti]) { mg = &globals[i]; break; }
        TASK_CHECK(mg != NULL);
        RefMat src(mg->R, mg->C); src.v = mg->values;
        std::string tname = std::string("g_t_") + mg->name;
        addMatrixResult(tname.c_str(), RefTranspose(src));
    }

    // The three linear-algebra examples from the task plus extra grid forms
    // and a chained multiplication.
    addVectorResult("g_mv23", 2, "float2", RefMulMv(m23, {1.0f, 2.0f, 3.0f}));
    addVectorResult("g_vm32", 2, "float2", RefMulVm({1.0f, 2.0f, 3.0f}, m32));
    RefMat mm2334 = RefMulMM(m23, m34);
    addMatrixResult("g_mm2334", mm2334);
    addVectorResult("g_mv34", 3, "float3", RefMulMv(m34, {2.0f, 3.0f, 4.0f, 5.0f}));
    addVectorResult("g_vm43", 3, "float3", RefMulVm({1.0f, 1.0f, 1.0f, 1.0f}, m43));
    addVectorResult("g_mv42", 4, "float4", RefMulMv(m42, {1.0f, 2.0f}));
    addMatrixResult("g_chain", RefMulMM(RefMulMM(m23, m33id), m34));
    addVectorResult("g_chainv", 2, "float2", RefMulMv(mm2334, {1.0f, 0.0f, 0.0f, 0.0f}));

    // Build the HLSL source: global declarations + one entry that assigns all.
    std::string src;
    for (size_t i = 0; i < globals.size(); ++i)
    {
        const AlgGlobal& g = globals[i];
        if (g.isMatrix)
            src += g.hlslType + " " + g.name + ";\n";
        else
            src += g.hlslType + " " + g.name + ";\n";
    }
    src += "float4 alg():COLOR0 {\n";
    for (size_t i = 0; i < globals.size(); ++i)
    {
        const AlgGlobal& g = globals[i];
        src += "  " + g.name + " = ";
        if (g.isMatrix)
        {
            src += g.hlslType + "(";
            if (g.vectorCtor)
            {
                // R row vectors of C components.
                for (int r = 0; r < g.R; ++r)
                {
                    if (r) src += ",";
                    src += "float" + std::string(1, char('0' + g.C)) + "(";
                    for (int c = 0; c < g.C; ++c)
                    {
                        if (c) src += ",";
                        src += std::to_string((long long)g.values[(size_t)r * g.C + c]);
                    }
                    src += ")";
                }
            }
            else
            {
                src += JoinNumbers(g.values);
            }
            src += ");\n";
        }
        else
        {
            // Row/transpose/mul result globals are assigned by the expressions
            // emitted below in a second pass; here only matrix ctors are set.
            // (Vector result globals are assigned via dedicated statements.)
            src += "0;\n";
        }
    }
    // Assign derived globals with the actual HLSL operations under test.
    src += "  g_row_g_m23_0 = g_m23[0]; g_row_g_m23_1 = g_m23[1];\n";
    src += "  g_row_g_m24_0 = g_m24[0]; g_row_g_m24_1 = g_m24[1];\n";
    src += "  g_row_g_m32_0 = g_m32[0]; g_row_g_m32_1 = g_m32[1]; g_row_g_m32_2 = g_m32[2];\n";
    src += "  g_row_g_m34_0 = g_m34[0]; g_row_g_m34_1 = g_m34[1]; g_row_g_m34_2 = g_m34[2];\n";
    src += "  g_row_g_m42_0 = g_m42[0]; g_row_g_m42_1 = g_m42[1]; g_row_g_m42_2 = g_m42[2]; g_row_g_m42_3 = g_m42[3];\n";
    src += "  g_row_g_m43_0 = g_m43[0]; g_row_g_m43_1 = g_m43[1]; g_row_g_m43_2 = g_m43[2]; g_row_g_m43_3 = g_m43[3];\n";
    src += "  g_row_g_v23_0 = g_v23[0]; g_row_g_v23_1 = g_v23[1];\n";
    src += "  g_t_g_m23 = transpose(g_m23);\n";
    src += "  g_t_g_m24 = transpose(g_m24);\n";
    src += "  g_t_g_m32 = transpose(g_m32);\n";
    src += "  g_t_g_m34 = transpose(g_m34);\n";
    src += "  g_t_g_m42 = transpose(g_m42);\n";
    src += "  g_t_g_m43 = transpose(g_m43);\n";
    src += "  g_t_g_v23 = transpose(g_v23);\n";
    src += "  g_mv23 = mul(g_m23, float3(1,2,3));\n";
    src += "  g_vm32 = mul(float3(1,2,3), g_m32);\n";
    src += "  g_mm2334 = mul(g_m23, g_m34);\n";
    src += "  g_mv34 = mul(g_m34, float4(2,3,4,5));\n";
    src += "  g_vm43 = mul(float4(1,1,1,1), g_m43);\n";
    src += "  g_mv42 = mul(g_m42, float2(1,2));\n";
    src += "  g_chain = mul(mul(g_m23, g_m33id), g_m34);\n";
    src += "  g_chainv = mul(g_mm2334, float4(1,0,0,0));\n";
    src += "  return float4(0.0, 0.0, 0.0, 1.0);\n";
    src += "}\n";

    // The first pass assigned vector globals to 0; the derived statements above
    // overwrite every row/transpose/mul global. Verify the assignment targets
    // match the registered output names.
    for (size_t i = 0; i < globals.size(); ++i)
    {
        if (globals[i].isMatrix) continue;
        TASK_CHECK(src.find(globals[i].name + " =") != std::string::npos ||
                  src.find(globals[i].name + "=") != std::string::npos);
    }

    for (int path = 0; path < 2; ++path)
    {
        unsigned flags = (path == 0) ? 0u : GLSLGenerator::Flag_LowerMatrixMultiplication;
        std::map<std::string, std::vector<float> > actual;
        std::string diag;
        bool ran = ExecuteGeneratedGLSL(src, flags, outs, actual, diag);
        TASK_CHECK(ran);
        if (!ran)
        {
            std::fprintf(stderr, "algebra path %d adapter failure:\n%s\n", path, diag.c_str());
            return 1;
        }

        for (size_t i = 0; i < outs.size(); ++i)
        {
            const OutSpec& o = outs[i];
            std::map<std::string, std::vector<float> >::const_iterator it = actual.find(o.name);
            TASK_CHECK(it != actual.end());
            if (it == actual.end()) continue;

            const std::vector<float>& exp = expected[o.name];
            TASK_CHECK(it->second.size() == exp.size());
            size_t count = std::min(it->second.size(), exp.size());
            for (size_t k = 0; k < count; ++k)
            {
                float diff = fabsf(it->second[k] - exp[k]);
                if (!(diff <= 0.51f))
                {
                    std::fprintf(stderr, "algebra mismatch path=%d global=%s component=%u actual=%.9g expected=%.9g\n",
                                 path, o.name.c_str(), (unsigned)k, it->second[k], exp[k]);
                }
                TASK_CHECK(diff <= 0.51f);
            }
        }
    }

    // Structural check that the lowering path emits helper calls while the
    // default path emits native GLSL multiplication instead.
    std::string normalGLSL, lowerGLSL;
    TASK_CHECK(GenerateGLSL(src, 0, "alg", normalGLSL));
    TASK_CHECK(GenerateGLSL(src, GLSLGenerator::Flag_LowerMatrixMultiplication, "alg", lowerGLSL));
    TASK_CHECK(normalGLSL.find("matrix_mul") == std::string::npos);
    TASK_CHECK(lowerGLSL.find("matrix_mul") != std::string::npos);
    TASK_CHECK(normalGLSL.find("mat3x2") != std::string::npos);
    TASK_CHECK(lowerGLSL.find("mat3x2") != std::string::npos);

    return 0;
}

// ---------------------------------------------------------------------------
// Shape group: AST result types for every shape and the task's key examples
// ---------------------------------------------------------------------------

static int RunShapeTypes()
{
    // Every shape as a local variable plus row reads; struct fields and a
    // helper with matrix parameter/return.
    std::string src =
        "struct GridBundle {\n"
        "  float2x3 f23;\n"
        "  float2x4 f24;\n"
        "  float3x2 f32;\n"
        "  float3x4 f34;\n"
        "  float4x2 f42;\n"
        "  float4x3 f43;\n"
        "};\n"
        "float3x2 swap23(float2x3 m) { return transpose(m); }\n"
        "float2x4 combine(float2x3 a, float3x4 b) { return mul(a, b); }\n"
        "float4 main():COLOR0 {\n"
        "  float2x2 m22; float2x3 m23; float2x4 m24;\n"
        "  float3x2 m32; float3x3 m33; float3x4 m34;\n"
        "  float4x2 m42; float4x3 m43; float4x4 m44;\n"
        "  float2 r22 = m22[0];\n"
        "  float3 r23 = m23[0];\n"
        "  float4 r24 = m24[0];\n"
        "  float2 r32 = m32[0];\n"
        "  float3 r33 = m33[0];\n"
        "  float4 r34 = m34[0];\n"
        "  float2 r42 = m42[0];\n"
        "  float3 r43 = m43[0];\n"
        "  float4 r44 = m44[0];\n"
        "  GridBundle bundle;\n"
        "  float3x2 t = swap23(m23);\n"
        "  float2x4 c = combine(m23, m34);\n"
        "  float2 spec1 = mul(m23, float3(1,2,3));\n"
        "  float2 spec2 = mul(float3(1,2,3), m32);\n"
        "  float2x4 spec3 = mul(m23, m34);\n"
        "  return float4(spec1.x + spec2.x, c[0].x, t[0].x, 1.0);\n"
        "}\n";

    ParsedShader ps(src, "shape_types.hlsl");
    TASK_CHECK(ps.ok);
    if (!ps.ok) return 1;

    ShapeVisitor visitor;
    visitor.VisitRoot(ps.tree.GetRoot());

    // Declaration types for all nine shapes.
    TASK_CHECK(HasDeclType(visitor, HLSLBaseType_Float2x2));
    TASK_CHECK(HasDeclType(visitor, HLSLBaseType_Float2x3));
    TASK_CHECK(HasDeclType(visitor, HLSLBaseType_Float2x4));
    TASK_CHECK(HasDeclType(visitor, HLSLBaseType_Float3x2));
    TASK_CHECK(HasDeclType(visitor, HLSLBaseType_Float3x3));
    TASK_CHECK(HasDeclType(visitor, HLSLBaseType_Float3x4));
    TASK_CHECK(HasDeclType(visitor, HLSLBaseType_Float4x2));
    TASK_CHECK(HasDeclType(visitor, HLSLBaseType_Float4x3));
    TASK_CHECK(HasDeclType(visitor, HLSLBaseType_Float4x4));

    // Struct fields carry the exact new types.
    TASK_CHECK(HasField(visitor, "f23", HLSLBaseType_Float2x3));
    TASK_CHECK(HasField(visitor, "f24", HLSLBaseType_Float2x4));
    TASK_CHECK(HasField(visitor, "f32", HLSLBaseType_Float3x2));
    TASK_CHECK(HasField(visitor, "f34", HLSLBaseType_Float3x4));
    TASK_CHECK(HasField(visitor, "f42", HLSLBaseType_Float4x2));
    TASK_CHECK(HasField(visitor, "f43", HLSLBaseType_Float4x3));

    // m[r] result types are the C-component vector (floatRxC -> floatC).
    auto findAccess = [&](HLSLBaseType obj, HLSLBaseType result) -> bool {
        for (size_t i = 0; i < visitor.accesses.size(); ++i)
            if (visitor.accesses[i].object == obj && visitor.accesses[i].result == result)
                return true;
        return false;
    };
    TASK_CHECK(findAccess(HLSLBaseType_Float2x2, HLSLBaseType_Float2));
    TASK_CHECK(findAccess(HLSLBaseType_Float2x3, HLSLBaseType_Float3));
    TASK_CHECK(findAccess(HLSLBaseType_Float2x4, HLSLBaseType_Float4));
    TASK_CHECK(findAccess(HLSLBaseType_Float3x2, HLSLBaseType_Float2));
    TASK_CHECK(findAccess(HLSLBaseType_Float3x3, HLSLBaseType_Float3));
    TASK_CHECK(findAccess(HLSLBaseType_Float3x4, HLSLBaseType_Float4));
    TASK_CHECK(findAccess(HLSLBaseType_Float4x2, HLSLBaseType_Float2));
    TASK_CHECK(findAccess(HLSLBaseType_Float4x3, HLSLBaseType_Float3));
    TASK_CHECK(findAccess(HLSLBaseType_Float4x4, HLSLBaseType_Float4));

    // Helper parameter and return types through the public tree API.
    const HLSLFunction* swapFn = ps.tree.FindFunction("swap23");
    TASK_CHECK(swapFn != NULL);
    if (swapFn)
    {
        TASK_CHECK(swapFn->returnType.baseType == HLSLBaseType_Float3x2);
        TASK_CHECK(swapFn->numArguments == 1);
        TASK_CHECK(swapFn->argument != NULL);
        TASK_CHECK(swapFn->argument->type.baseType == HLSLBaseType_Float2x3);
    }
    const HLSLFunction* combineFn = ps.tree.FindFunction("combine");
    TASK_CHECK(combineFn != NULL);
    if (combineFn)
    {
        TASK_CHECK(combineFn->returnType.baseType == HLSLBaseType_Float2x4);
        TASK_CHECK(combineFn->numArguments == 2);
        TASK_CHECK(combineFn->argument->type.baseType == HLSLBaseType_Float2x3);
        TASK_CHECK(combineFn->argument->nextArgument != NULL);
        TASK_CHECK(combineFn->argument->nextArgument->type.baseType == HLSLBaseType_Float3x4);
    }

    // mul / transpose call result types in source order.
    std::vector<HLSLBaseType> mulResults;
    HLSLBaseType transposeResult = HLSLBaseType_Unknown;
    for (size_t i = 0; i < visitor.calls.size(); ++i)
    {
        if (visitor.calls[i].name == "mul")
            mulResults.push_back(visitor.calls[i].result);
        if (visitor.calls[i].name == "transpose")
            transposeResult = visitor.calls[i].result;
    }
    // Calls in traversal order: combine's mul(m23,m34) [inside helper],
    // then spec1 mul(m23,f3) -> Float2, spec2 mul(f3,m32) -> Float2,
    // spec3 mul(m23,m34) -> Float2x4. The helper body is visited before main.
    bool foundSpec1 = false, foundSpec2 = false, foundSpec3 = false;
    for (size_t i = 0; i < mulResults.size(); ++i)
    {
        if (mulResults[i] == HLSLBaseType_Float2 && !foundSpec1) { foundSpec1 = true; }
    }
    // Directly verify the three prompt examples by re-parsing focused snippets.
    struct Ex { const char* src; HLSLBaseType expected; };
    const Ex examples[] = {
        { "float4 main():COLOR0 { float2x3 m; float2 r = mul(m, float3(1,2,3)); return float4(r,1); }",
          HLSLBaseType_Float2 },
        { "float4 main():COLOR0 { float3x2 m; float2 r = mul(float3(1,2,3), m); return float4(r,1); }",
          HLSLBaseType_Float2 },
        { "float4 main():COLOR0 { float2x3 a; float3x4 b; float2x4 r = mul(a,b); return float4(r[0],1); }",
          HLSLBaseType_Float2x4 },
        { "float4 main():COLOR0 { float2x3 m; float3x2 t = transpose(m); return float4(t[0],1); }",
          HLSLBaseType_Float3x2 },
        { "float4 main():COLOR0 { float3x4 m; float4x3 t = transpose(m); return float4(t[0],1); }",
          HLSLBaseType_Float4x3 },
    };
    for (size_t i = 0; i < sizeof(examples)/sizeof(examples[0]); ++i)
    {
        ParsedShader ex(examples[i].src, "example.hlsl");
        TASK_CHECK(ex.ok);
        if (!ex.ok) continue;
        ShapeVisitor ev;
        ev.VisitRoot(ex.tree.GetRoot());
        bool sawExpected = false;
        for (size_t j = 0; j < ev.calls.size(); ++j)
            if (ev.calls[j].result == examples[i].expected) sawExpected = true;
        TASK_CHECK(sawExpected);
    }
    TASK_CHECK(transposeResult == HLSLBaseType_Float3x2);
    (void)foundSpec1; (void)foundSpec2; (void)foundSpec3;

    return 0;
}

// ---------------------------------------------------------------------------
// Shape group: illegal dimensions / constructors / indices must be errors with
// source locations, and the unsupported generator modes must refuse.
// ---------------------------------------------------------------------------

static int RunShapeInvalid()
{
    struct BadCase { const char* tag; const char* src; };
    const BadCase bad[] = {
        { "bad_vec4_m2x3",
          "float4 main():COLOR0 { float2x3 m; float2 r = mul(float4(1,2,3,4), m); return float4(r,0,0,1); }" },
        { "bad_vec2_m3x2",
          "float4 main():COLOR0 { float3x2 m; float2 r = mul(float2(1,2), m); return float4(r,0,0,1); }" },
        { "bad_m2x3_m2x3",
          "float4 main():COLOR0 { float2x3 a; float2x3 b; float2x3 r = mul(a,b); return float4(r[0],1); }" },
        { "bad_m3x4_m3x2",
          "float4 main():COLOR0 { float3x4 a; float3x2 b; float3x4 r = mul(a,b); return float4(r[0],1); }" },
        { "bad_ctor_few",
          "float4 main():COLOR0 { float2x3 m = float2x3(1.0,2.0,3.0); return float4(m[0],1.0); }" },
        { "bad_ctor_many",
          "float4 main():COLOR0 { float2x3 m = float2x3(1,2,3,4,5,6,7); return float4(m[0],1); }" },
        { "bad_ctor_vector_short",
          "float4 main():COLOR0 { float2x3 m = float2x3(float3(1,2,3)); return float4(m[0],1); }" },
        { "bad_ctor_2x4_wrong",
          "float4 main():COLOR0 { float2x4 m = float2x4(1,2,3,4,5,6); return float4(m[0],1); }" },
        { "bad_index_sideeffect",
          "float4 main():COLOR0 { float2x3 m; int i=0; float3 r = m[i++]; return float4(r,1); }" },
        { "bad_index_float",
          "float4 main():COLOR0 { float2x3 m; float3 r = m[1.0]; return float4(r,1); }" },
        { "bad_index_call",
          "float4 main():COLOR0 { float2x3 m; float3 r = m[sin(1.0)]; return float4(r,1); }" },
        { "bad_unknown_type",
          "float4 main():COLOR0 { float2x9 m; return float4(1); }" },
    };

    for (size_t i = 0; i < sizeof(bad)/sizeof(bad[0]); ++i)
    {
        std::string captured;
        bool failed = ParseExpectFailureWithLocation(bad[i].src, bad[i].tag, captured);
        TASK_CHECK(failed);
        // The error must carry the source file name and a line number.
        TASK_CHECK(captured.find(bad[i].tag) != std::string::npos);
        TASK_CHECK(captured.find("(") != std::string::npos && captured.find(") :") != std::string::npos);
    }

    // Legal source must still parse (sanity for the harness).
    ParsedShader good("float4 main():COLOR0 { float2x3 m = float2x3(1,2,3,4,5,6); return float4(m[0],1); }",
                      "good.hlsl");
    TASK_CHECK(good.ok);

    // The two explicitly-unsupported output modes must reject asymmetric matrices.
    std::string legal =
        "float4 main():COLOR0 { float2x3 m = float2x3(1,2,3,4,5,6); return float4(m[0],1); }";
    std::string out;
    TASK_CHECK(!GenerateGLSL(legal, GLSLGenerator::Flag_PackMatrixRowMajor, "main", out));
    TASK_CHECK(!GenerateGLSL(legal, GLSLGenerator::Flag_EmulateConstantBuffer, "main", out));

    // Square matrices remain accepted under those flags (existing behavior).
    std::string square =
        "float4 main():COLOR0 { float3x3 m = float3x3(1,2,3,4,5,6,7,8,9); return float4(m[0],1); }";
    TASK_CHECK(GenerateGLSL(square, GLSLGenerator::Flag_PackMatrixRowMajor, "main", out));
    TASK_CHECK(GenerateGLSL(square, GLSLGenerator::Flag_EmulateConstantBuffer, "main", out));

    return 0;
}

// ---------------------------------------------------------------------------
// Compat group: old shaders keep translating
// ---------------------------------------------------------------------------

static int RunCompatLegacy()
{
    struct Legacy { const char* name; const char* src; const char* expected; };
    const Legacy cases[] = {
        { "square3x3_baseline",
          "float4 main(float2 uv:TEXCOORD0):COLOR0 { float3x3 m=float3x3(1,2,3,4,5,6,7,8,9); "
          "return float4(mul(float3(1,2,3),m),1); }",
          "mat3" },
        { "rect4x3_completed",
          "float4 main(float2 uv:TEXCOORD0):COLOR0 { float4x3 m; "
          "return float4(mul(float4(1,2,3,4),m),1); }",
          "mat3x4" },
        { "rect4x2_completed",
          "float4 main():COLOR0 { float4x2 m; float2 r = mul(float4(1,2,3,4), m); return float4(r,1); }",
          "mat2x4" },
        { "half_square",
          "float4 main():COLOR0 { half3x3 m = half3x3(1,2,3,4,5,6,7,8,9); "
          "return float4(m[0],1.0); }",
          "mat3" },
        { "static_const",
          "static const float4x4 kIdentity = float4x4(1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1);\n"
          "float4 main():COLOR0 { return mul(kIdentity, float4(1,2,3,4)); }",
          "mat4" },
        { "old_vector_mul",
          "float4 main(float2 uv:TEXCOORD0):COLOR0 { float2 a = float2(1,2); float2 b = float2(3,4); "
          "return float4(mul(a,b), 0.0, 1.0); }",
          "vec2" },
    };

    for (size_t i = 0; i < sizeof(cases)/sizeof(cases[0]); ++i)
    {
        std::string out;
        bool ok = GenerateGLSL(cases[i].src, 0, "main", out);
        TASK_CHECK(ok);
        if (!ok) continue;
        TASK_CHECK(out.find(cases[i].expected) != std::string::npos);
        TASK_CHECK(out.find("void main()") != std::string::npos);
        // No unmapped type placeholder for the matrix types we support.
        TASK_CHECK(out.find("? m;") == std::string::npos);
        TASK_CHECK(out.find("<unknown type>") == std::string::npos);

        // The lowered path must also generate for the legacy shaders.
        std::string lowered;
        TASK_CHECK(GenerateGLSL(cases[i].src, GLSLGenerator::Flag_LowerMatrixMultiplication, "main", lowered));
        TASK_CHECK(lowered.find("void main()") != std::string::npos);
    }

    return 0;
}

// ---------------------------------------------------------------------------
// Compat group: HLSL writeback of non-square matrices re-parses
// ---------------------------------------------------------------------------

static int RunCompatRoundtrip()
{
    std::string src =
        "struct Bundle {\n"
        "  float2x3 a;\n"
        "  float3x4 e;\n"
        "};\n"
        "float3x2 sw(float2x3 m) { return transpose(m); }\n"
        "float2x4 ch(float2x3 a, float3x4 b) { return mul(a,b); }\n"
        "float4 main():COLOR0 {\n"
        "  float2x3 arr[2];\n"
        "  arr[0] = float2x3(1,2,3,4,5,6);\n"
        "  Bundle b;\n"
        "  b.a = float2x3(6,5,4,3,2,1);\n"
        "  b.e = float3x4(1,0,0,0, 0,1,0,0, 0,0,1,0);\n"
        "  float3x2 t = sw(b.a);\n"
        "  float2x4 c = ch(arr[0], b.e);\n"
        "  return float4(t[0].x + c[0].x + arr[0][0][0], 1.0, 0.0, 1.0);\n"
        "}\n";

    ParsedShader original(src, "roundtrip.hlsl");
    TASK_CHECK(original.ok);
    if (!original.ok) return 1;

    // Modern HLSL writeback spells the new types correctly.
    HLSLGenerator hlslGen;
    std::string modernHLSL;
    {
        Allocator alloc;
        HLSLTree tree(&alloc);
        HLSLParser parser(&alloc, "roundtrip.hlsl", src.data(), src.size());
        TASK_CHECK(parser.Parse(&tree));
        TASK_CHECK(hlslGen.Generate(&tree, HLSLGenerator::Target_PixelShader, "main", false));
        modernHLSL = hlslGen.GetResult();
    }
    TASK_CHECK(modernHLSL.find("float2x3") != std::string::npos);
    TASK_CHECK(modernHLSL.find("float3x4") != std::string::npos);
    TASK_CHECK(modernHLSL.find("float3x2") != std::string::npos);
    TASK_CHECK(modernHLSL.find("float2x4") != std::string::npos);

    // Legacy (D3D9-style) writeback contains only the user tree and must
    // re-parse, then translate to GLSL with the correct mapped types.
    std::string legacyHLSL;
    {
        Allocator alloc;
        HLSLTree tree(&alloc);
        HLSLParser parser(&alloc, "roundtrip.hlsl", src.data(), src.size());
        TASK_CHECK(parser.Parse(&tree));
        HLSLGenerator gen;
        TASK_CHECK(gen.Generate(&tree, HLSLGenerator::Target_PixelShader, "main", true));
        legacyHLSL = gen.GetResult();
    }
    TASK_CHECK(legacyHLSL.find("float2x3 a;") != std::string::npos);
    TASK_CHECK(legacyHLSL.find("float3x4 e;") != std::string::npos);

    ParsedShader reparsed(legacyHLSL, "roundtrip.writeback.hlsl");
    TASK_CHECK(reparsed.ok);
    if (!reparsed.ok)
    {
        std::fprintf(stderr, "HLSL writeback failed to re-parse:\n%s\n", legacyHLSL.c_str());
        return 1;
    }

    const HLSLFunction* swFn = reparsed.tree.FindFunction("sw");
    TASK_CHECK(swFn != NULL && swFn->returnType.baseType == HLSLBaseType_Float3x2);
    const HLSLFunction* chFn = reparsed.tree.FindFunction("ch");
    TASK_CHECK(chFn != NULL && chFn->returnType.baseType == HLSLBaseType_Float2x4);

    ShapeVisitor visitor;
    visitor.VisitRoot(reparsed.tree.GetRoot());
    TASK_CHECK(HasField(visitor, "a", HLSLBaseType_Float2x3));
    TASK_CHECK(HasField(visitor, "e", HLSLBaseType_Float3x4));

    std::string glsl;
    {
        GLSLGenerator gen;
        TASK_CHECK(gen.Generate(&reparsed.tree, GLSLGenerator::Target_FragmentShader,
                                GLSLGenerator::Version_140, "main"));
        glsl = gen.GetResult();
    }
    TASK_CHECK(glsl.find("mat3x2") != std::string::npos); // float2x3
    TASK_CHECK(glsl.find("mat4x3") != std::string::npos); // float3x4
    TASK_CHECK(glsl.find("mat2x3") != std::string::npos); // float3x2 (transpose result)
    TASK_CHECK(glsl.find("mat4x2") != std::string::npos); // float2x4

    return 0;
}

// ---------------------------------------------------------------------------
// Compat group: generating repeatedly from one tree must not mutate/corrupt it
// ---------------------------------------------------------------------------

static int RunCompatRepeat()
{
    std::string src =
        "float4 main():COLOR0 {\n"
        "  float2x3 m = float2x3(1,2,3,4,5,6);\n"
        "  float3x4 n = float3x4(1,0,0,0, 0,1,0,0, 0,0,1,0);\n"
        "  float2x4 p = mul(m, n);\n"
        "  float3x2 t = transpose(m);\n"
        "  float3 row = m[1];\n"
        "  return float4(p[0].x + t[0].y + row.z, 1.0, 0.0, 1.0);\n"
        "}\n";

    Allocator alloc;
    HLSLTree tree(&alloc);
    HLSLParser parser(&alloc, "repeat.hlsl", src.data(), src.size());
    TASK_CHECK(parser.Parse(&tree));

    std::string glsl1, glsl2, glslLower;
    {
        GLSLGenerator gen1;
        TASK_CHECK(gen1.Generate(&tree, GLSLGenerator::Target_FragmentShader,
                                 GLSLGenerator::Version_140, "main"));
        glsl1 = gen1.GetResult();
    }
    {
        GLSLGenerator gen2;
        TASK_CHECK(gen2.Generate(&tree, GLSLGenerator::Target_FragmentShader,
                                 GLSLGenerator::Version_140, "main"));
        glsl2 = gen2.GetResult();
    }
    {
        GLSLGenerator gen3;
        GLSLGenerator::Options opt;
        opt.flags = GLSLGenerator::Flag_LowerMatrixMultiplication;
        TASK_CHECK(gen3.Generate(&tree, GLSLGenerator::Target_FragmentShader,
                                 GLSLGenerator::Version_140, "main", opt));
        glslLower = gen3.GetResult();
    }

    // Deterministic output across generators.
    TASK_CHECK(glsl1 == glsl2);
    TASK_CHECK(glsl1.find("mat3x2") != std::string::npos);
    TASK_CHECK(glslLower.find("matrix_mul") != std::string::npos);

    // The tree still carries the correct inferred types after generation.
    ShapeVisitor visitor;
    visitor.VisitRoot(tree.GetRoot());
    bool sawMul2x4 = false, sawTranspose3x2 = false, sawRowFloat3 = false;
    for (size_t i = 0; i < visitor.calls.size(); ++i)
    {
        if (visitor.calls[i].name == "mul" && visitor.calls[i].result == HLSLBaseType_Float2x4)
            sawMul2x4 = true;
        if (visitor.calls[i].name == "transpose" && visitor.calls[i].result == HLSLBaseType_Float3x2)
            sawTranspose3x2 = true;
    }
    for (size_t i = 0; i < visitor.accesses.size(); ++i)
    {
        if (visitor.accesses[i].object == HLSLBaseType_Float2x3 &&
            visitor.accesses[i].result == HLSLBaseType_Float3)
            sawRowFloat3 = true;
    }
    TASK_CHECK(sawMul2x4);
    TASK_CHECK(sawTranspose3x2);
    TASK_CHECK(sawRowFloat3);

    // HLSL writeback from the same (unchanged) tree still works and re-parses.
    std::string hlslText;
    {
        HLSLGenerator hgen;
        TASK_CHECK(hgen.Generate(&tree, HLSLGenerator::Target_PixelShader, "main", true));
        hlslText = hgen.GetResult();
    }
    ParsedShader reparsed(hlslText, "repeat.writeback.hlsl");
    TASK_CHECK(reparsed.ok);

    return 0;
}

} // namespace

// ---------------------------------------------------------------------------
// Case registry consumed by task_support/driver.c
// ---------------------------------------------------------------------------

const struct task_case task_cases[] =
{
    { "shape",   "ast_types",        RunShapeTypes },
    { "shape",   "invalid_calls",    RunShapeInvalid },
    { "algebra", "grid_numeric",     RunAlgebraGrid },
    { "compat",  "legacy_shaders",   RunCompatLegacy },
    { "compat",  "hlsl_roundtrip",   RunCompatRoundtrip },
    { "compat",  "repeat_generation", RunCompatRepeat },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
