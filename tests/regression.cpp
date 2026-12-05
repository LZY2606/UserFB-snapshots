// Regression tests for sample-level clipping of grass-blade shaders.
//
// The chain under test:
//   1. read the geometric coverage mask from HLSL semantic SV_Coverage
//      (standalone fragment parameter or input struct field, uint32 scalar);
//   2. narrow it with the material alpha (bitwise AND with an alpha gate);
//   3. write the narrowed mask through the sample-mask output
//      (SV_Coverage out parameter or returned struct field; the legacy
//      SAMPLE_MASK alias stays supported);
//   4. keep color (SV_Target) and depth (SV_Depth) outputs working.
//
// GLSL targets #version 400 (gl_SampleMaskIn[0] / gl_SampleMask[0]) with
// explicit uint<->int conversions that preserve the top bit; older GLSL
// targets and invalid declarations produce located diagnostics. Metal emits
// the correct fragment [[sample_mask]] input/output attributes together with
// [[color(n)]] / [[depth(...)]] attributes.
//
// The file is consumed by task_support/driver.c (which supplies main()) and
// registers cases through task_support/check.h. The compiled translator path
// is provided by the harness through TASK_HLSLPARSER.

#include "task_support/check.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <string>
#include <vector>

namespace
{

// ---------------------------------------------------------------------------
// Small process runner: executes the real translator binary given by
// TASK_HLSLPARSER on a test-owned temporary HLSL file and captures both
// stdout and stderr plus the exit status.
// ---------------------------------------------------------------------------

struct ToolResult
{
    int         exitCode;   // Process exit code, or -1 if the tool could not run.
    bool        ran;        // true once the child was spawned and waited for.
    std::string output;     // Combined stdout/stderr text.
    std::string shaderPath; // Temporary shader path used for this invocation.
};

std::string g_tempDir;
int         g_fileCounter = 0;

std::string EnsureTempDir()
{
    if (!g_tempDir.empty())
    {
        return g_tempDir;
    }

    const char* tmpDir = getenv("TMPDIR");
    std::string base = (tmpDir != NULL && tmpDir[0] != '\0') ? tmpDir : "/tmp";
    while (base.size() > 1 && base[base.size() - 1] == '/')
    {
        base.erase(base.size() - 1);
    }

    for (int attempt = 0; attempt < 64; ++attempt)
    {
        std::string dir = base + "/task-hlsl-reg-" + std::to_string(static_cast<long>(getpid())) +
                          "-" + std::to_string(attempt);
        if (mkdir(dir.c_str(), 0700) == 0)
        {
            g_tempDir = dir;
            return g_tempDir;
        }
        if (errno != EEXIST)
        {
            break;
        }
    }

    // Fallback: a test-owned directory inside the build tree (the harness runs
    // the test with the repository root as its working directory).
    mkdir(".task-build", 0755);
    g_tempDir = ".task-build/regression-tmp";
    mkdir(g_tempDir.c_str(), 0700);
    return g_tempDir;
}

ToolResult RunTranslator(const char* hlslSource, const char* entryName,
                         const std::vector<std::string>& flags)
{
    ToolResult result;
    result.exitCode = -1;
    result.ran = false;

    const char* toolPath = getenv("TASK_HLSLPARSER");
    if (toolPath == NULL || toolPath[0] == '\0')
    {
        result.output = "TASK_HLSLPARSER environment variable is not set\n";
        return result;
    }

    const std::string dir = EnsureTempDir();
    result.shaderPath = dir + "/shader-" + std::to_string(++g_fileCounter) + ".hlsl";

    FILE* shaderFile = fopen(result.shaderPath.c_str(), "wb");
    if (shaderFile == NULL)
    {
        result.output = "failed to write shader file '" + result.shaderPath + "': " +
                        strerror(errno) + "\n";
        return result;
    }
    const size_t sourceLength = strlen(hlslSource);
    if (fwrite(hlslSource, 1, sourceLength, shaderFile) != sourceLength)
    {
        fclose(shaderFile);
        result.output = "failed to write all shader bytes to '" + result.shaderPath + "'\n";
        return result;
    }
    fclose(shaderFile);

    int pipeFd[2];
    if (pipe(pipeFd) != 0)
    {
        result.output = std::string("pipe() failed: ") + strerror(errno) + "\n";
        return result;
    }

    pid_t pid = fork();
    if (pid < 0)
    {
        close(pipeFd[0]);
        close(pipeFd[1]);
        result.output = std::string("fork() failed: ") + strerror(errno) + "\n";
        return result;
    }

    if (pid == 0)
    {
        close(pipeFd[0]);
        if (dup2(pipeFd[1], STDOUT_FILENO) < 0 || dup2(pipeFd[1], STDERR_FILENO) < 0)
        {
            _exit(126);
        }
        if (pipeFd[1] != STDOUT_FILENO && pipeFd[1] != STDERR_FILENO)
        {
            close(pipeFd[1]);
        }

        std::vector<std::string> arguments;
        arguments.push_back(toolPath);
        for (size_t i = 0; i < flags.size(); ++i)
        {
            arguments.push_back(flags[i]);
        }
        arguments.push_back(result.shaderPath);
        arguments.push_back(entryName);

        std::vector<char*> argv;
        argv.reserve(arguments.size() + 1);
        for (size_t i = 0; i < arguments.size(); ++i)
        {
            argv.push_back(const_cast<char*>(arguments[i].c_str()));
        }
        argv.push_back(NULL);

        execv(toolPath, argv.data());
        _exit(127);
    }

    close(pipeFd[1]);

    char buffer[4096];
    ssize_t bytesRead;
    while ((bytesRead = read(pipeFd[0], buffer, sizeof(buffer))) > 0)
    {
        result.output.append(buffer, static_cast<size_t>(bytesRead));
    }
    close(pipeFd[0]);

    int waitStatus = 0;
    if (waitpid(pid, &waitStatus, 0) == pid)
    {
        result.ran = true;
        result.exitCode = WIFEXITED(waitStatus) ? WEXITSTATUS(waitStatus) : -1;
    }
    else
    {
        result.output += "waitpid() failed\n";
    }

    return result;
}

// ---------------------------------------------------------------------------
// Text helpers.
// ---------------------------------------------------------------------------

bool Contains(const std::string& text, const std::string& needle)
{
    return text.find(needle) != std::string::npos;
}

// Returns the 1-based line number of the nth line containing needle
// (occurrence starts at 1), or -1 when not found.
int LineOfOccurrence(const char* source, const std::string& needle, int occurrence)
{
    int line = 1;
    int found = 0;
    const char* cursor = source;

    while (*cursor != '\0')
    {
        const char* lineEnd = strchr(cursor, '\n');
        size_t lineLength = (lineEnd != NULL) ? static_cast<size_t>(lineEnd - cursor) : strlen(cursor);

        std::string lineText(cursor, lineLength);
        if (Contains(lineText, needle))
        {
            ++found;
            if (found == occurrence)
            {
                return line;
            }
        }

        if (lineEnd == NULL)
        {
            break;
        }
        ++line;
        cursor = lineEnd + 1;
    }

    return -1;
}

std::string LocationPrefix(const ToolResult& result, int line)
{
    return result.shaderPath + "(" + std::to_string(line) + ") :";
}

void DumpOutputOnFailure(const char* label, const ToolResult& result)
{
    fprintf(stderr, "--- %s (exit=%d) output begin ---\n%s--- %s output end ---\n",
            label, result.exitCode, result.output.c_str(), label);
}

// ---------------------------------------------------------------------------
// Shader sources.
// ---------------------------------------------------------------------------

// Full chain: SV_Coverage input struct field -> alpha narrowing with a cbuffer
// threshold and a sampled leaf -> SV_Target color + SV_Depth + SV_Coverage
// output struct fields.
const char* kGrassChain = R"HLSL(cbuffer GrassMaterial : register(b0) {
    float alphaRef;
};

sampler2D GrassLeaf;

struct GrassIn {
    float2 uv : TEXCOORD0;
    uint coverage : SV_Coverage;
};

struct GrassOut {
    float4 color : SV_Target0;
    float depth : SV_Depth;
    uint sampleMask : SV_Coverage;
};

GrassOut GrassPS(GrassIn psIn) {
    GrassOut psOut;
    float4 leaf = tex2D(GrassLeaf, psIn.uv);
    uint alphaGate = (leaf.a > alphaRef) ? 1 : 0;
    psOut.color = leaf;
    psOut.depth = 0.5;
    psOut.sampleMask = psIn.coverage & alphaGate;
    return psOut;
}
)HLSL";

// Read side only, via a standalone semantic parameter.
const char* kReadStandalone = R"HLSL(float4 ReadPS(uint coverage : SV_Coverage, float2 uv : TEXCOORD0) : SV_Target {
    uint gate = coverage & coverage;
    return float4(float(gate), uv.x, uv.y, 1.0);
}
)HLSL";

// Write side via a standalone out parameter, paired with a standalone read.
const char* kWriteOutParameter = R"HLSL(float4 WritePS(uint coverage : SV_Coverage, out uint mask : SV_Coverage) : SV_Target {
    mask = coverage;
    return float4(1.0, 0.0, 0.0, 1.0);
}
)HLSL";

// Legacy SAMPLE_MASK output alias (returned struct field) must keep working.
const char* kLegacySampleMaskAlias = R"HLSL(struct LegacyOut {
    float4 color : SV_Target0;
    uint mask : SAMPLE_MASK;
};

LegacyOut LegacyPS(float2 uv : TEXCOORD0) {
    LegacyOut psOut;
    psOut.color = float4(uv, 0.0, 1.0);
    psOut.mask = 7;
    return psOut;
}
)HLSL";

// The original two-entry reference shader shipped with task_support/baseline.sh.
const char* kLegacyBaseline = R"HLSL(float4 vs(float2 inputPosition : POSITION) : SV_Position {
    return float4(inputPosition, 0.0, 1.0);
}
float4 ps(float2 uv : TEXCOORD0) : SV_Target {
    return float4(uv, 0.0, 1.0);
}
)HLSL";

// Minimal chain used for the GLSL version gate.
const char* kVersionGate = R"HLSL(struct GateIn {
    float2 uv : TEXCOORD0;
    uint coverage : SV_Coverage;
};

struct GateOut {
    float4 color : SV_Target0;
    uint mask : SV_Coverage;
};

GateOut GatePS(GateIn psIn) {
    GateOut psOut;
    psOut.color = float4(psIn.uv, 0.0, 1.0);
    psOut.mask = psIn.coverage;
    return psOut;
}
)HLSL";

// SV_Coverage on a vertex entry must be rejected.
const char* kVertexMask = R"HLSL(float4 VertexVS(
    uint coverage : SV_Coverage,
    float2 pos : POSITION
) : SV_Position {
    return float4(pos, 0.0, 1.0);
}
)HLSL";

// Two read-direction mask declarations in one entry.
const char* kDuplicateRead = R"HLSL(float4 DupReadPS(
    uint cov0 : SV_Coverage,
    uint cov1 : SV_Coverage
) : SV_Target {
    uint m = cov0 & cov1;
    return float4(m, 0.0, 0.0, 1.0);
}
)HLSL";

// Two write-direction mask fields in one returned struct (plus one valid read).
const char* kDuplicateWrite = R"HLSL(struct DupWriteOut {
    float4 color : SV_Target0;
    uint mask0 : SV_Coverage;
    uint mask1 : SV_Coverage;
};

DupWriteOut DupWritePS(uint coverage : SV_Coverage) {
    DupWriteOut psOut;
    psOut.color = float4(1.0, 1.0, 1.0, 1.0);
    psOut.mask0 = coverage;
    psOut.mask1 = coverage;
    return psOut;
}
)HLSL";

// Wrong mask types.
const char* kTypeInt = R"HLSL(float4 TypeIntPS(int coverage : SV_Coverage) : SV_Target {
    return float4(1.0, 0.0, 0.0, 1.0);
}
)HLSL";

const char* kTypeFloatField = R"HLSL(struct TypeFloatIn {
    float coverage : SV_Coverage;
};

float4 TypeFloatPS(TypeFloatIn psIn) : SV_Target {
    return float4(psIn.coverage, 0.0, 0.0, 1.0);
}
)HLSL";

const char* kTypeVector = R"HLSL(struct TypeVecIn {
    uint2 coverage : SV_Coverage;
};

float4 TypeVecPS(TypeVecIn psIn) : SV_Target {
    return float4(1.0, 0.0, 0.0, 1.0);
}
)HLSL";

const char* kTypeArray = R"HLSL(float4 TypeArrayPS(uint coverage[2] : SV_Coverage) : SV_Target {
    return float4(1.0, 0.0, 0.0, 1.0);
}
)HLSL";

// ---------------------------------------------------------------------------
// coverage_read group: reading the geometry coverage mask.
// ---------------------------------------------------------------------------

int CaseReadStructFieldWrapper()
{
    ToolResult glsl = RunTranslator(kGrassChain, "GrassPS",
                                    {"-glsl", "-fs", "-glsl-version", "400"});
    if (glsl.exitCode != 0)
    {
        DumpOutputOnFailure("read-struct GLSL", glsl);
    }
    TASK_CHECK(glsl.ran);
    TASK_CHECK(glsl.exitCode == 0);
    TASK_CHECK(Contains(glsl.output, "#version 400"));
    // Explicit signed->unsigned conversion keeps the top bit of the mask.
    TASK_CHECK(Contains(glsl.output, "psIn.coverage = uint(gl_SampleMaskIn[0]);"));
    TASK_CHECK(Contains(glsl.output, "uint(gl_SampleMaskIn[0])"));
    // The coverage mask must never become an ordinary user varying.
    TASK_CHECK(!Contains(glsl.output, "frag_SV_Coverage"));
    TASK_CHECK(!Contains(glsl.output, "in uint frag_SV_Coverage"));

    ToolResult metal = RunTranslator(kGrassChain, "GrassPS", {"-metal", "-fs"});
    if (metal.exitCode != 0)
    {
        DumpOutputOnFailure("read-struct MSL", metal);
    }
    TASK_CHECK(metal.ran);
    TASK_CHECK(metal.exitCode == 0);
    // Correct fragment input attribute on the input struct field.
    TASK_CHECK(Contains(metal.output, "uint coverage [[sample_mask]];"));
    TASK_CHECK(Contains(metal.output,
                        "fragment Pixel_Shader::GrassOut GrassPS(Pixel_Shader::GrassIn psIn [[stage_in]]"));
    TASK_CHECK(Contains(metal.output, "return GrassPS.GrassPS(psIn);"));

    return 0;
}

int CaseReadStandaloneParameter()
{
    ToolResult glsl = RunTranslator(kReadStandalone, "ReadPS",
                                     {"-glsl", "-fs", "-glsl-version", "400"});
    if (glsl.exitCode != 0)
    {
        DumpOutputOnFailure("read-standalone GLSL", glsl);
    }
    TASK_CHECK(glsl.ran);
    TASK_CHECK(glsl.exitCode == 0);
    TASK_CHECK(Contains(glsl.output, "coverage = uint(gl_SampleMaskIn[0]);"));
    TASK_CHECK(!Contains(glsl.output, "frag_SV_Coverage"));

    ToolResult metal = RunTranslator(kReadStandalone, "ReadPS", {"-metal", "-fs"});
    if (metal.exitCode != 0)
    {
        DumpOutputOnFailure("read-standalone MSL", metal);
    }
    TASK_CHECK(metal.ran);
    TASK_CHECK(metal.exitCode == 0);
    // A standalone fragment parameter gets the Metal sample_mask input attr.
    TASK_CHECK(Contains(metal.output,
                        "fragment float4 ReadPS(uint coverage [[sample_mask]], float2 uv)"));

    return 0;
}

// ---------------------------------------------------------------------------
// coverage_write group: narrowing and writing the sample mask, with color/depth.
// ---------------------------------------------------------------------------

int CaseWriteReturnStructChain()
{
    ToolResult glsl = RunTranslator(kGrassChain, "GrassPS",
                                     {"-glsl", "-fs", "-glsl-version", "400"});
    if (glsl.exitCode != 0)
    {
        DumpOutputOnFailure("write-struct GLSL", glsl);
    }
    TASK_CHECK(glsl.ran);
    TASK_CHECK(glsl.exitCode == 0);
    // Write side: unsigned mask -> signed built-in array with explicit cast.
    TASK_CHECK(Contains(glsl.output, "gl_SampleMask[0] = int(result.sampleMask);"));
    TASK_CHECK(Contains(glsl.output, "int(result.sampleMask)"));
    // Color and depth outputs keep their earlier structure.
    TASK_CHECK(Contains(glsl.output, "rast_FragData[0] = result.color;"));
    TASK_CHECK(Contains(glsl.output, "gl_FragDepth = clamp(float(result.depth), 0.0, 1.0);"));
    // The alpha narrowing expression is carried through both wrappers.
    TASK_CHECK(Contains(glsl.output, "coverage & alphaGate"));

    ToolResult metal = RunTranslator(kGrassChain, "GrassPS", {"-metal", "-fs"});
    if (metal.exitCode != 0)
    {
        DumpOutputOnFailure("write-struct MSL", metal);
    }
    TASK_CHECK(metal.ran);
    TASK_CHECK(metal.exitCode == 0);
    TASK_CHECK(Contains(metal.output, "float4 color [[color(0)]];"));
    TASK_CHECK(Contains(metal.output, "float depth [[depth(any)]];"));
    TASK_CHECK(Contains(metal.output, "uint sampleMask [[sample_mask]];"));
    TASK_CHECK(Contains(metal.output, "coverage & alphaGate"));
    TASK_CHECK(Contains(metal.output,
                        "fragment Pixel_Shader::GrassOut GrassPS("));

    return 0;
}

int CaseWriteOutParameter()
{
    ToolResult glsl = RunTranslator(kWriteOutParameter, "WritePS",
                                     {"-glsl", "-fs", "-glsl-version", "400"});
    if (glsl.exitCode != 0)
    {
        DumpOutputOnFailure("write-out GLSL", glsl);
    }
    TASK_CHECK(glsl.ran);
    TASK_CHECK(glsl.exitCode == 0);
    // The generated entry function keeps the semantic-less out parameter.
    TASK_CHECK(Contains(glsl.output, "vec4 WritePS(uint coverage, out uint mask)"));
    // main() declares the local, passes it to the entry and stores it in the
    // sample mask built-in with the explicit conversion.
    TASK_CHECK(Contains(glsl.output, "uint mask;"));
    TASK_CHECK(Contains(glsl.output, "vec4 result = WritePS(coverage, mask);"));
    TASK_CHECK(Contains(glsl.output, "coverage = uint(gl_SampleMaskIn[0]);"));
    TASK_CHECK(Contains(glsl.output, "gl_SampleMask[0] = int(mask);"));
    TASK_CHECK(Contains(glsl.output, "rast_FragData[0] = result;"));

    ToolResult metal = RunTranslator(kWriteOutParameter, "WritePS", {"-metal", "-fs"});
    if (metal.exitCode != 0)
    {
        DumpOutputOnFailure("write-out MSL", metal);
    }
    TASK_CHECK(metal.ran);
    TASK_CHECK(metal.exitCode == 0);
    // The out-parameter tuple is lifted into an attributed Metal output struct.
    TASK_CHECK(Contains(metal.output, "struct WritePS_output {"));
    TASK_CHECK(Contains(metal.output, "float4 result [[color(0)]];"));
    TASK_CHECK(Contains(metal.output, "uint mask [[sample_mask]];"));
    TASK_CHECK(Contains(metal.output,
                        "fragment WritePS_output WritePS(uint coverage [[sample_mask]])"));
    TASK_CHECK(Contains(metal.output, "WritePS_tuple = WritePS.WritePS_"));
    TASK_CHECK(Contains(metal.output, "output.result = WritePS_tuple.__result;"));
    TASK_CHECK(Contains(metal.output, "output.mask = WritePS_tuple.mask;"));
    TASK_CHECK(Contains(metal.output, "return output;"));

    return 0;
}

// ---------------------------------------------------------------------------
// compatibility group: old entries, legacy alias, version gate and diagnostics.
// ---------------------------------------------------------------------------

int CaseLegacyEntryAndDefaultVersion()
{
    ToolResult glslVs = RunTranslator(kLegacyBaseline, "vs", {"-glsl", "-vs"});
    if (glslVs.exitCode != 0)
    {
        DumpOutputOnFailure("legacy GLSL vertex", glslVs);
    }
    TASK_CHECK(glslVs.ran);
    TASK_CHECK(glslVs.exitCode == 0);
    TASK_CHECK(Contains(glslVs.output, "gl_Position"));

    ToolResult glslFs = RunTranslator(kLegacyBaseline, "ps", {"-glsl", "-fs"});
    if (glslFs.exitCode != 0)
    {
        DumpOutputOnFailure("legacy GLSL fragment", glslFs);
    }
    TASK_CHECK(glslFs.ran);
    TASK_CHECK(glslFs.exitCode == 0);
    TASK_CHECK(Contains(glslFs.output, "void main"));
    // The CLI default target version stays 140 unless -glsl-version is given.
    TASK_CHECK(Contains(glslFs.output, "#version 140"));

    ToolResult metalVs = RunTranslator(kLegacyBaseline, "vs", {"-metal", "-vs"});
    if (metalVs.exitCode != 0)
    {
        DumpOutputOnFailure("legacy Metal vertex", metalVs);
    }
    TASK_CHECK(metalVs.ran);
    TASK_CHECK(metalVs.exitCode == 0);
    TASK_CHECK(Contains(metalVs.output, "vertex"));

    ToolResult metalFs = RunTranslator(kLegacyBaseline, "ps", {"-metal", "-fs"});
    if (metalFs.exitCode != 0)
    {
        DumpOutputOnFailure("legacy Metal fragment", metalFs);
    }
    TASK_CHECK(metalFs.ran);
    TASK_CHECK(metalFs.exitCode == 0);
    TASK_CHECK(Contains(metalFs.output, "fragment"));

    return 0;
}

int CaseLegacySampleMaskAlias()
{
    ToolResult metal = RunTranslator(kLegacySampleMaskAlias, "LegacyPS", {"-metal", "-fs"});
    if (metal.exitCode != 0)
    {
        DumpOutputOnFailure("legacy alias MSL", metal);
    }
    TASK_CHECK(metal.ran);
    TASK_CHECK(metal.exitCode == 0);
    // The previously working SAMPLE_MASK -> [[sample_mask]] output mapping is
    // preserved, together with the color attribute.
    TASK_CHECK(Contains(metal.output, "uint mask [[sample_mask]];"));
    TASK_CHECK(Contains(metal.output, "float4 color [[color(0)]];"));
    TASK_CHECK(Contains(metal.output,
                        "fragment Pixel_Shader::LegacyOut LegacyPS("));

    ToolResult glsl400 = RunTranslator(kLegacySampleMaskAlias, "LegacyPS",
                                        {"-glsl", "-fs", "-glsl-version", "400"});
    if (glsl400.exitCode != 0)
    {
        DumpOutputOnFailure("legacy alias GLSL 400", glsl400);
    }
    TASK_CHECK(glsl400.ran);
    TASK_CHECK(glsl400.exitCode == 0);
    TASK_CHECK(Contains(glsl400.output, "#version 400"));
    TASK_CHECK(Contains(glsl400.output, "gl_SampleMask[0] = int(result.mask);"));

    return 0;
}

int CaseOldGLSLVersionDiagnostic()
{
    const int maskLine = LineOfOccurrence(kVersionGate, "SV_Coverage", 1);
    TASK_CHECK(maskLine > 0);

    ToolResult v140 = RunTranslator(kVersionGate, "GatePS",
                                     {"-glsl", "-fs", "-glsl-version", "140"});
    if (v140.exitCode == 0)
    {
        DumpOutputOnFailure("GLSL 140 version gate", v140);
    }
    TASK_CHECK(v140.ran);
    TASK_CHECK(v140.exitCode != 0);
    TASK_CHECK(Contains(v140.output, LocationPrefix(v140, maskLine)));
    TASK_CHECK(Contains(v140.output, "requires GLSL version 400"));
    TASK_CHECK(Contains(v140.output, "#version 140"));

    // The implicit CLI default is also the older 140 target.
    ToolResult defaultVersion = RunTranslator(kVersionGate, "GatePS", {"-glsl", "-fs"});
    TASK_CHECK(defaultVersion.ran);
    TASK_CHECK(defaultVersion.exitCode != 0);
    TASK_CHECK(Contains(defaultVersion.output, "requires GLSL version 400"));
    TASK_CHECK(Contains(defaultVersion.output, LocationPrefix(defaultVersion, maskLine)));

    // 150 predates the sample mask built-ins as well.
    ToolResult v150 = RunTranslator(kVersionGate, "GatePS",
                                    {"-glsl", "-fs", "-glsl-version", "150"});
    TASK_CHECK(v150.ran);
    TASK_CHECK(v150.exitCode != 0);
    TASK_CHECK(Contains(v150.output, "requires GLSL version 400"));
    TASK_CHECK(Contains(v150.output, "#version 150"));

    // The 400 target accepts the same shader and emits the real chain.
    ToolResult v400 = RunTranslator(kVersionGate, "GatePS",
                                     {"-glsl", "-fs", "-glsl-version", "400"});
    if (v400.exitCode != 0)
    {
        DumpOutputOnFailure("GLSL 400 version gate", v400);
    }
    TASK_CHECK(v400.ran);
    TASK_CHECK(v400.exitCode == 0);
    TASK_CHECK(Contains(v400.output, "#version 400"));
    TASK_CHECK(Contains(v400.output, "uint(gl_SampleMaskIn[0])"));
    TASK_CHECK(Contains(v400.output, "gl_SampleMask[0] = int(result.mask);"));

    return 0;
}

int CaseVertexEntryRejected()
{
    const int maskLine = LineOfOccurrence(kVertexMask, "SV_Coverage", 1);
    TASK_CHECK(maskLine > 0);

    ToolResult glsl = RunTranslator(kVertexMask, "VertexVS",
                                    {"-glsl", "-vs", "-glsl-version", "400"});
    if (glsl.exitCode == 0)
    {
        DumpOutputOnFailure("vertex GLSL rejection", glsl);
    }
    TASK_CHECK(glsl.ran);
    TASK_CHECK(glsl.exitCode != 0);
    TASK_CHECK(Contains(glsl.output, LocationPrefix(glsl, maskLine)));
    TASK_CHECK(Contains(glsl.output, "SV_Coverage"));
    TASK_CHECK(Contains(glsl.output, "fragment shader"));

    ToolResult metal = RunTranslator(kVertexMask, "VertexVS", {"-metal", "-vs"});
    if (metal.exitCode == 0)
    {
        DumpOutputOnFailure("vertex MSL rejection", metal);
    }
    TASK_CHECK(metal.ran);
    TASK_CHECK(metal.exitCode != 0);
    TASK_CHECK(Contains(metal.output, LocationPrefix(metal, maskLine)));
    TASK_CHECK(Contains(metal.output, "SV_Coverage"));
    TASK_CHECK(Contains(metal.output, "fragment shader"));

    return 0;
}

int CaseDuplicateDeclarationsRejected()
{
    // Two read declarations: the diagnostic must point at the second one.
    const int dupReadLine = LineOfOccurrence(kDuplicateRead, "SV_Coverage", 2);
    TASK_CHECK(dupReadLine > 0);

    ToolResult readGlsl = RunTranslator(kDuplicateRead, "DupReadPS",
                                        {"-glsl", "-fs", "-glsl-version", "400"});
    if (readGlsl.exitCode == 0)
    {
        DumpOutputOnFailure("dup read GLSL", readGlsl);
    }
    TASK_CHECK(readGlsl.ran);
    TASK_CHECK(readGlsl.exitCode != 0);
    TASK_CHECK(Contains(readGlsl.output, LocationPrefix(readGlsl, dupReadLine)));
    TASK_CHECK(Contains(readGlsl.output, "duplicate sample mask read"));

    ToolResult readMetal = RunTranslator(kDuplicateRead, "DupReadPS", {"-metal", "-fs"});
    if (readMetal.exitCode == 0)
    {
        DumpOutputOnFailure("dup read MSL", readMetal);
    }
    TASK_CHECK(readMetal.ran);
    TASK_CHECK(readMetal.exitCode != 0);
    TASK_CHECK(Contains(readMetal.output, "duplicate sample mask read"));

    // Two write fields in the return struct: the diagnostic points at mask1.
    const int dupWriteLine = LineOfOccurrence(kDuplicateWrite, "SV_Coverage", 2);
    TASK_CHECK(dupWriteLine > 0);

    ToolResult writeGlsl = RunTranslator(kDuplicateWrite, "DupWritePS",
                                         {"-glsl", "-fs", "-glsl-version", "400"});
    if (writeGlsl.exitCode == 0)
    {
        DumpOutputOnFailure("dup write GLSL", writeGlsl);
    }
    TASK_CHECK(writeGlsl.ran);
    TASK_CHECK(writeGlsl.exitCode != 0);
    TASK_CHECK(Contains(writeGlsl.output, LocationPrefix(writeGlsl, dupWriteLine)));
    TASK_CHECK(Contains(writeGlsl.output, "duplicate sample mask write"));

    ToolResult writeMetal = RunTranslator(kDuplicateWrite, "DupWritePS", {"-metal", "-fs"});
    if (writeMetal.exitCode == 0)
    {
        DumpOutputOnFailure("dup write MSL", writeMetal);
    }
    TASK_CHECK(writeMetal.ran);
    TASK_CHECK(writeMetal.exitCode != 0);
    TASK_CHECK(Contains(writeMetal.output, "duplicate sample mask write"));

    return 0;
}

int CaseWrongMaskTypeRejected()
{
    struct TypeVariant
    {
        const char* source;
        const char* entry;
        const char* typeToken;
        int         occurrence;
    };

    const TypeVariant variants[] =
    {
        { kTypeInt,         "TypeIntPS",   "int",    1 },
        { kTypeFloatField,  "TypeFloatPS", "float",  1 },
        { kTypeVector,      "TypeVecPS",   "uint2",  1 },
        { kTypeArray,       "TypeArrayPS", "uint[]", 1 },
    };

    for (size_t i = 0; i < sizeof(variants) / sizeof(variants[0]); ++i)
    {
        const TypeVariant& variant = variants[i];
        const int maskLine = LineOfOccurrence(variant.source, "SV_Coverage", variant.occurrence);
        TASK_CHECK(maskLine > 0);

        ToolResult glsl = RunTranslator(variant.source, variant.entry,
                                        {"-glsl", "-fs", "-glsl-version", "400"});
        if (glsl.exitCode == 0)
        {
            DumpOutputOnFailure("wrong-type GLSL", glsl);
        }
        TASK_CHECK(glsl.ran);
        TASK_CHECK(glsl.exitCode != 0);
        TASK_CHECK(Contains(glsl.output, LocationPrefix(glsl, maskLine)));
        TASK_CHECK(Contains(glsl.output, "must be a scalar 32-bit unsigned integer (uint)"));
        TASK_CHECK(Contains(glsl.output, std::string("got '") + variant.typeToken + "'"));
    }

    // The type rule is shared by the Metal backend as well.
    ToolResult metal = RunTranslator(kTypeInt, "TypeIntPS", {"-metal", "-fs"});
    if (metal.exitCode == 0)
    {
        DumpOutputOnFailure("wrong-type MSL", metal);
    }
    TASK_CHECK(metal.ran);
    TASK_CHECK(metal.exitCode != 0);
    TASK_CHECK(Contains(metal.output, "must be a scalar 32-bit unsigned integer (uint)"));
    TASK_CHECK(Contains(metal.output, "got 'int'"));

    return 0;
}

} // namespace

// ---------------------------------------------------------------------------
// Case registration consumed by task_support/driver.c.
// ---------------------------------------------------------------------------

const struct task_case task_cases[] =
{
    { "coverage_read",  "read_struct_field_wrapper",  CaseReadStructFieldWrapper  },
    { "coverage_read",  "read_standalone_parameter",  CaseReadStandaloneParameter },
    { "coverage_write", "write_return_struct_chain",   CaseWriteReturnStructChain  },
    { "coverage_write", "write_out_parameter",         CaseWriteOutParameter       },
    { "compatibility",   "legacy_entry_and_default_version", CaseLegacyEntryAndDefaultVersion },
    { "compatibility",   "legacy_sample_mask_alias",   CaseLegacySampleMaskAlias   },
    { "compatibility",   "old_glsl_version_diagnostic", CaseOldGLSLVersionDiagnostic },
    { "compatibility",   "vertex_entry_rejected",      CaseVertexEntryRejected     },
    { "compatibility",   "duplicate_declarations_rejected", CaseDuplicateDeclarationsRejected },
    { "compatibility",   "wrong_mask_type_rejected",   CaseWrongMaskTypeRejected   },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
