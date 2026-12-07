// Shared-memory compaction checks.
//
// Three groups registered through task_support/check.h:
//   phases    - phase graph, cuts, occupancy and first-fit layout decisions
//   execution - a real multi-invocation interpreter runs the GLSL produced
//               by the production library, with barrier rendezvous and
//               different lane schedules
//   compat    - scope failures, naming, verbatim baseline and result lifetime
//
// Every case contains concrete TASK_CHECK assertions; text-only inspection is
// not used as the sole proof of correctness.
#include "task_support/check.h"
#include "glsl_optimizer.h"
#include "shared_compaction.h"
#include "task_support/sample.h"
#include "exec_bridge.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace task_bridge;

namespace {

struct CompileResult {
   glslopt_ctx* ctx = nullptr;
   glslopt_shader* shader = nullptr;
   bool ok = false;
   std::string output;
   std::string log;

   ~CompileResult()
   {
      if (shader) glslopt_shader_delete(shader);
      if (ctx) glslopt_cleanup(ctx);
   }
};

CompileResult
build_result(const std::string& src, unsigned options, glslopt_target target = kGlslTargetOpenGL)
{
   CompileResult r;
   r.ctx = glslopt_initialize(target);
   r.shader = glslopt_optimize(r.ctx, kGlslOptShaderCompute, src.c_str(), options);
   r.ok = r.shader && glslopt_get_status(r.shader);
   if (r.shader) {
      r.output = glslopt_get_output(r.shader) ? glslopt_get_output(r.shader) : "";
      r.log = glslopt_get_log(r.shader) ? glslopt_get_log(r.shader) : "";
   }
   return r;
}

const glslopt_shared_stats*
stats_of(const CompileResult& r)
{
   return glslopt_shader_get_shared_stats(r.shader);
}

unsigned
count_substring(const std::string& haystack, const std::string& needle)
{
   unsigned n = 0;
   size_t p = 0;
   while ((p = haystack.find(needle, p)) != std::string::npos) { ++n; p += needle.size(); }
   return n;
}

// Run baseline and compacted GLSL through the cooperative bridge with every
// supported lane schedule; returns false if any observable result differs.
bool
equivalent_execution(const std::string& source, unsigned lanes)
{
   glslopt_ctx* ctx = glslopt_initialize(kGlslTargetOpenGL);
   std::string base = task_bridge::compile(ctx, source, 0);
   std::string packed = task_bridge::compile(ctx, source, kGlslOptionCompactShared);
   glslopt_cleanup(ctx);

   for (int schedule = 0; schedule < 3; ++schedule) {
      RunResult a = interpret(base, lanes, schedule);
      RunResult b = interpret(packed, lanes, schedule);
      if (!same_image(a, b) || !same_ssbo(a, b) || !same_atomics(a, b))
         return false;
   }
   return true;
}

// ---------------------------------------------------------------------------
// phase group shaders
// ---------------------------------------------------------------------------

const char* kLinearShader = R"GLSL(#version 430
layout(local_size_x=2) in;
layout(rgba32f,binding=0) writeonly uniform image2D dst;
shared uint a[2];
shared uint b[2];
void main() {
 uint i=gl_LocalInvocationIndex;
 a[i]=i+10u;
 barrier();
 uint saved=a[1u-i];
 barrier();
 b[i]=saved+3u;
 barrier();
 imageStore(dst,ivec2(int(i),0),vec4(float(b[1u-i])/255.0,float(i+2u)/255.0,4.0/255.0,1.0));
}
)GLSL";

const char* kFenceOnlyShader = R"GLSL(#version 430
layout(local_size_x=2) in;
shared uint a[2];
shared uint b[2];
void main() {
 uint i=gl_LocalInvocationIndex;
 a[i]=i+1u;
 memoryBarrierShared();
 b[i]=a[i]+4u;
}
)GLSL";

const char* kUniformBranchShader = R"GLSL(#version 430
layout(local_size_x=4) in;
uniform uint mode;
shared uint a[4];
shared uint b[4];
void main() {
 uint i=gl_LocalInvocationIndex;
 a[i]=i+1u;
 if(mode<3u){ barrier(); }
 b[i]=a[3u-i]+5u;
}
)GLSL";

const char* kDivergentBranchShader = R"GLSL(#version 430
layout(local_size_x=4) in;
shared uint a[4];
shared uint b[4];
void main() {
 uint i=gl_LocalInvocationIndex;
 a[i]=i+1u;
 if(i<2u){ barrier(); }
 b[i]=a[3u-i]+5u;
}
)GLSL";

const char* kUniformLoopShader = R"GLSL(#version 430
layout(local_size_x=4) in;
shared uint a[4];
shared uint b[4];
void main() {
 uint i=gl_LocalInvocationIndex;
 a[i]=i+1u;
 for(uint k=0u;k<3u;++k){ barrier(); }
 b[i]=a[3u-i]+5u;
}
)GLSL";

const char* kBackEdgeShader = R"GLSL(#version 430
layout(local_size_x=4) in;
shared uint a[4];
shared uint b[4];
void main() {
 uint i=gl_LocalInvocationIndex;
 a[i]=i+1u;
 for(uint k=0u;k<2u;++k){
   b[i]=a[i]+k;
   barrier();
   a[i]=b[i]+1u;
   barrier();
 }
 b[i]=99u;
}
)GLSL";

const char* kDynamicShader = R"GLSL(#version 430
layout(local_size_x=4) in;
layout(binding=0) buffer Out { uint o[]; };
shared uint a[4];
shared uint b[4];
void main() {
 uint i=gl_LocalInvocationIndex;
 uint idx=(i*2u+1u)%4u;
 a[idx]=i+10u;
 barrier();
 b[idx]=a[3u-idx]+6u;
 barrier();
 o[i]=b[idx];
}
)GLSL";

// ---------------------------------------------------------------------------
// execution group shaders
// ---------------------------------------------------------------------------

const char* kAtomicShader = R"GLSL(#version 430
layout(local_size_x=4) in;
layout(binding=0) buffer Out { uint o[]; };
shared uint a[4];
shared uint b[4];
void main() {
 uint i=gl_LocalInvocationIndex;
 a[i]=100u+i*17u;
 barrier();
 uint r1=atomicAdd(b[i], a[3u-i]);
 uint r2=atomicExchange(b[(i+1u)%4u], r1+7u);
 uint r3=atomicCompSwap(b[i], r2, r1);
 barrier();
 o[i]=r1+13u*r2+101u*r3+b[i];
}
)GLSL";

const char* kBackEdgeImageShader = R"GLSL(#version 430
layout(local_size_x=2) in;
layout(rgba32f,binding=0) writeonly uniform image2D dst;
shared uint a[2];
shared uint b[2];
void main() {
 uint i=gl_LocalInvocationIndex;
 a[i]=10u+i;
 for(uint k=0u;k<2u;++k){
   b[i]=a[1u-i]+1u;
   barrier();
   a[i]=b[1u-i]+2u;
   barrier();
 }
 imageStore(dst,ivec2(int(i),0),vec4(float(a[i]),float(b[i]),1.0,1.0));
}
)GLSL";

// Deliberately wrong: a and b from kBackEdgeImageShader are merged into one
// array across the loop, ignoring back-edge widening.  Its image must differ
// from the correct result.
const char* kNaiveMergedShader = R"GLSL(#version 430
layout(local_size_x=2) in;
layout(rgba32f,binding=0) writeonly uniform image2D dst;
shared uint s[2];
void main() {
 uint i=gl_LocalInvocationIndex;
 s[i]=10u+i;
 for(uint k=0u;k<2u;++k){
   s[i]=s[1u-i]+1u;
   barrier();
   s[i]=s[1u-i]+2u;
   barrier();
 }
 imageStore(dst,ivec2(int(i),0),vec4(float(s[i]),float(s[i]),1.0,1.0));
}
)GLSL";

// ---------------------------------------------------------------------------
// compat group shaders
// ---------------------------------------------------------------------------

const char* kBadIntShader = R"GLSL(#version 430
layout(local_size_x=2) in;
shared int a[2];
shared uint b[2];
void main(){ b[gl_LocalInvocationIndex]=1u; }
)GLSL";

const char* kBadVectorShader = R"GLSL(#version 430
layout(local_size_x=2) in;
shared uvec2 a[2];
void main(){ a[gl_LocalInvocationIndex].x=1u; }
)GLSL";

const char* kBadTwoDimShader = R"GLSL(#version 430
layout(local_size_x=2) in;
shared uint a[2][2];
void main(){ a[0u][0u]=1u; }
)GLSL";

const char* kNameClashShader = R"GLSL(#version 430
layout(local_size_x=2) in;
layout(binding=0) buffer Out { uint o[]; };
shared uint glslopt_shared_backing[2];
shared uint b[2];
void main() {
 uint i=gl_LocalInvocationIndex;
 b[i]=i+1u;
 glslopt_shared_backing[i]=i+7u;
 barrier();
 o[i]=b[1u-i]+glslopt_shared_backing[1u-i];
}
)GLSL";

// ===========================================================================
// phases group
// ===========================================================================

int
case_linear_reuse()
{
   CompileResult r = build_result(kLinearShader, kGlslOptionCompactShared);
   TASK_CHECK(r.ok);
   const glslopt_shared_stats* st = stats_of(r);
   TASK_CHECK(st && st->originalWords == 4 && st->packedWords == 2);
   TASK_CHECK(st->objectCount == 2 && st->cutCount == 3);
   TASK_CHECK(glslopt_shader_get_shared_count(r.shader) == 2);
   const glslopt_shared_desc* da = glslopt_shader_get_shared_desc(r.shader, 0);
   const glslopt_shared_desc* db = glslopt_shader_get_shared_desc(r.shader, 1);
   TASK_CHECK(da && db && std::string(da->name) == "a" && std::string(db->name) == "b");
   TASK_CHECK(da->words == 2 && da->offset == 0 && db->words == 2 && db->offset == 0);
   TASK_CHECK(count_substring(r.output, "shared ") == 1);
   TASK_CHECK(r.output.find("shared uint a[") == std::string::npos);
   TASK_CHECK(r.output.find("shared uint b[") == std::string::npos);
   return 0;
}

int
case_dynamic_index_layout()
{
   CompileResult r = build_result(kDynamicShader, kGlslOptionCompactShared);
   TASK_CHECK(r.ok);
   const glslopt_shared_stats* st = stats_of(r);
   TASK_CHECK(st && st->objectCount == 2 && st->originalWords == 8);
   // Both dynamic-index objects exist on both sides of a valid barrier cut.
   TASK_CHECK(st->cutCount >= 1);
   const glslopt_shared_desc* da = glslopt_shader_get_shared_desc(r.shader, 0);
   const glslopt_shared_desc* db = glslopt_shader_get_shared_desc(r.shader, 1);
   TASK_CHECK(da && db);
   // Dynamic indices are rewritten, not dropped: every access names backing.
   TASK_CHECK(count_substring(r.output, "glslopt_shared_backing[") >= 4);
   TASK_CHECK(r.output.find(" a[") == std::string::npos);
   TASK_CHECK(r.output.find(" b[") == std::string::npos);
   // The bridge must observe identical SSBO output for both variants.
   TASK_CHECK(equivalent_execution(kDynamicShader, 4));
   return 0;
}

int
case_memory_fence_is_not_a_cut()
{
   CompileResult r = build_result(kFenceOnlyShader, kGlslOptionCompactShared);
   TASK_CHECK(r.ok);
   const glslopt_shared_stats* st = stats_of(r);
   TASK_CHECK(st && st->cutCount == 0);
   // Without a proven cut the objects cannot reuse any word: packed 4.
   TASK_CHECK(st->packedWords == 4 && st->originalWords == 4);
   const glslopt_shared_desc* da = glslopt_shader_get_shared_desc(r.shader, 0);
   const glslopt_shared_desc* db = glslopt_shader_get_shared_desc(r.shader, 1);
   TASK_CHECK(da && db && da->offset != db->offset);
   TASK_CHECK(r.output.find("memoryBarrierShared();") != std::string::npos);
   return 0;
}

int
case_uniform_branch_and_loop()
{
   CompileResult rb = build_result(kUniformBranchShader, kGlslOptionCompactShared);
   TASK_CHECK(rb.ok);
   TASK_CHECK(stats_of(rb)->cutCount == 1);

   CompileResult rl = build_result(kUniformLoopShader, kGlslOptionCompactShared);
   TASK_CHECK(rl.ok);
   // A single static barrier site inside a uniform structured loop (the
   // generic optimizer may unroll it; either form keeps all rendezvous).
   TASK_CHECK(stats_of(rl)->cutCount == 1);
   TASK_CHECK(count_substring(rl.output, "barrier();") == 3);
   return 0;
}

int
case_backedge_widens_occupancy()
{
   CompileResult r = build_result(kBackEdgeShader, kGlslOptionCompactShared);
   TASK_CHECK(r.ok);
   const glslopt_shared_stats* st = stats_of(r);
   // The loop back edge makes both occupancies span the loop phases: the
   // objects interfere and cannot share backing words.
   TASK_CHECK(st && st->packedWords == st->originalWords);
   const glslopt_shared_desc* da = glslopt_shader_get_shared_desc(r.shader, 0);
   const glslopt_shared_desc* db = glslopt_shader_get_shared_desc(r.shader, 1);
   TASK_CHECK(da && db && da->offset != db->offset);
   return 0;
}

int
case_conservative_divergence()
{
   CompileResult r = build_result(kDivergentBranchShader, kGlslOptionCompactShared);
   TASK_CHECK(r.ok);
   // The barrier sits on a LocalInvocationID-dependent condition: it cannot
   // be proven to rendezvous the whole workgroup, so there is no cut.
   TASK_CHECK(stats_of(r)->cutCount == 0);
   TASK_CHECK(stats_of(r)->packedWords == stats_of(r)->originalWords);
   // The barrier itself must survive in the generated source.
   TASK_CHECK(r.output.find("barrier();") != std::string::npos);
   return 0;
}

// ===========================================================================
// execution group
// ===========================================================================

int
case_exec_sample_pixels()
{
   glslopt_ctx* ctx = glslopt_initialize(kGlslTargetOpenGL);
   std::string base = task_bridge::compile(ctx, task_shared_shader, 0);
   std::string packed = task_bridge::compile(ctx, task_shared_shader, kGlslOptionCompactShared);
   glslopt_cleanup(ctx);
   TASK_CHECK(!base.empty() && !packed.empty());

   for (int schedule = 0; schedule < 3; ++schedule) {
      RunResult a = interpret(base, 2, schedule);
      RunResult b = interpret(packed, 2, schedule);
      TASK_CHECK(same_image(a, b));
      // Asymmetric expected red channels 13/255 and 14/255.
      TASK_CHECK(std::abs(a.image[0][0] - 13.0 / 255.0) < 1e-6);
      TASK_CHECK(std::abs(a.image[1][0] - 14.0 / 255.0) < 1e-6);
      TASK_CHECK(std::abs(b.image[0][0] - 13.0 / 255.0) < 1e-6);
      TASK_CHECK(std::abs(b.image[1][0] - 14.0 / 255.0) < 1e-6);
      for (unsigned px = 0; px < 2; ++px)
         for (unsigned k = 0; k < 4; ++k)
            TASK_CHECK(std::isfinite(b.image[px][k]));
   }
   return 0;
}

int
case_exec_atomic_returns()
{
   glslopt_ctx* ctx = glslopt_initialize(kGlslTargetOpenGL);
   std::string base = task_bridge::compile(ctx, kAtomicShader, 0);
   std::string packed = task_bridge::compile(ctx, kAtomicShader, kGlslOptionCompactShared);
   glslopt_cleanup(ctx);

   for (int schedule = 0; schedule < 3; ++schedule) {
      RunResult a = interpret(base, 4, schedule);
      RunResult b = interpret(packed, 4, schedule);
      TASK_CHECK(same_ssbo(a, b));
      TASK_CHECK(same_atomics(a, b));
      // Every lane performs three atomic operations with real return values.
      for (unsigned lane = 0; lane < 4; ++lane)
         TASK_CHECK(a.atomicReturns[lane].size() == 3 && b.atomicReturns[lane].size() == 3);
      // Asymmetric integer data: lane 0 and lane 3 cannot produce equal SSBO.
      TASK_CHECK(a.ssbo[0] != a.ssbo[3]);
   }
   return 0;
}

int
case_exec_backedge_counterexample()
{
   glslopt_ctx* ctx = glslopt_initialize(kGlslTargetOpenGL);
   std::string base = task_bridge::compile(ctx, kBackEdgeImageShader, 0);
   std::string packed = task_bridge::compile(ctx, kBackEdgeImageShader, kGlslOptionCompactShared);
   std::string naive = task_bridge::compile(ctx, kNaiveMergedShader, 0);
   glslopt_cleanup(ctx);

   for (int schedule = 0; schedule < 3; ++schedule) {
      RunResult correct = interpret(base, 2, schedule);
      RunResult compacted = interpret(packed, 2, schedule);
      RunResult wrong = interpret(naive, 2, schedule);
      // Production compaction preserves the image exactly.
      TASK_CHECK(same_image(correct, compacted));
      // The naive merge that ignores the back edge changes the texels: this
      // is the observable counterexample behind the occupancy rule.
      TASK_CHECK(!same_image(correct, wrong));
      TASK_CHECK(correct.image[0][0] != wrong.image[0][0] ||
                 correct.image[1][1] != wrong.image[1][1]);
   }
   return 0;
}

// ===========================================================================
// compat group
// ===========================================================================

int
case_reject_unsupported_shared_types()
{
   const char* shaders[] = {kBadIntShader, kBadVectorShader, kBadTwoDimShader};
   for (int si = 0; si < 3; ++si) {
      CompileResult r = build_result(shaders[si], kGlslOptionCompactShared);
      TASK_CHECK(!r.ok);
      TASK_CHECK(!r.log.empty());
      TASK_CHECK(glslopt_shader_get_shared_count(r.shader) == 0);
      TASK_CHECK(glslopt_shader_get_shared_stats(r.shader)->packedWords == 0);
   }
   return 0;
}

int
case_reject_unsupported_targets()
{
   // A GLSL ES 3.10 compute shader reaches the pass on the ES target and must
   // be rejected with an explicit scope diagnostic.
   static const char* kEsCompute = R"GLSL(#version 310 es
layout(local_size_x=2) in;
shared highp uint a[2];
void main(){ a[gl_LocalInvocationIndex]=1u; }
)GLSL";
   CompileResult es = build_result(kEsCompute, kGlslOptionCompactShared, kGlslTargetOpenGLES30);
   TASK_CHECK(!es.ok);
   TASK_CHECK(es.log.find("OpenGL") != std::string::npos);

   CompileResult metal = build_result(kLinearShader, kGlslOptionCompactShared, kGlslTargetMetal);
   TASK_CHECK(!metal.ok);
   TASK_CHECK(metal.log.find("OpenGL") != std::string::npos);

   // The same shaders stay valid when the option is off.
   CompileResult plain = build_result(kLinearShader, 0);
   TASK_CHECK(plain.ok);
   return 0;
}

int
case_backing_name_avoids_user_identifiers()
{
   CompileResult r = build_result(kNameClashShader, kGlslOptionCompactShared);
   TASK_CHECK(r.ok);
   TASK_CHECK(r.output.find("shared uint glslopt_shared_backing[") == std::string::npos);
   TASK_CHECK(r.output.find("shared uint glslopt_shared_backing_1[") != std::string::npos);
   TASK_CHECK(equivalent_execution(kNameClashShader, 2));
   return 0;
}

int
case_verbatim_baseline_and_lifetime()
{
   CompileResult plain = build_result(kLinearShader, 0);
   TASK_CHECK(plain.ok);
   // No compaction pass runs: both original declarations survive.
   TASK_CHECK(count_substring(plain.output, "shared uint a[") == 1);
   TASK_CHECK(count_substring(plain.output, "shared uint b[") == 1);
   TASK_CHECK(plain.output.find("glslopt_shared_backing") == std::string::npos);
   TASK_CHECK(glslopt_shader_get_shared_count(plain.shader) == 0);
   TASK_CHECK(glslopt_shader_get_shared_stats(plain.shader)->objectCount == 0);
   TASK_CHECK(!glslopt_shader_get_shared_desc(plain.shader, 0));

   // Deterministic output across runs.
   CompileResult plain2 = build_result(kLinearShader, 0);
   TASK_CHECK(plain.output == plain2.output);

   // Owned results stay readable after the context is released, and out of
   // range descriptor indices return NULL.
   CompileResult compact = build_result(kLinearShader, kGlslOptionCompactShared);
   TASK_CHECK(compact.ok);
   const glslopt_shared_desc* d0 = glslopt_shader_get_shared_desc(compact.shader, 0);
   TASK_CHECK(d0 && d0->name);
   std::string keptName = d0->name;
   int keptOffset = d0->offset;
   const glslopt_shared_stats keptStats = *glslopt_shader_get_shared_stats(compact.shader);
   glslopt_cleanup(compact.ctx);
   compact.ctx = nullptr; // ownership transferred to the shader result
   TASK_CHECK(keptName == glslopt_shader_get_shared_desc(compact.shader, 0)->name);
   TASK_CHECK(keptOffset == glslopt_shader_get_shared_desc(compact.shader, 0)->offset);
   TASK_CHECK(keptStats.packedWords == glslopt_shader_get_shared_stats(compact.shader)->packedWords);
   TASK_CHECK(!glslopt_shader_get_shared_desc(compact.shader, -1));
   TASK_CHECK(!glslopt_shader_get_shared_desc(compact.shader, 99));

   // The generated GLSL must compile again through the library.
   CompileResult recompiled = build_result(compact.output, 0);
   TASK_CHECK(recompiled.ok);
   return 0;
}

} // namespace

const task_case task_cases[] = {
   {"phases", "linear_stage_reuse", case_linear_reuse},
   {"phases", "dynamic_index_layout", case_dynamic_index_layout},
   {"phases", "memory_fence_is_not_a_cut", case_memory_fence_is_not_a_cut},
   {"phases", "uniform_branch_and_loop", case_uniform_branch_and_loop},
   {"phases", "backedge_widens_occupancy", case_backedge_widens_occupancy},
   {"phases", "conservative_divergence", case_conservative_divergence},

   {"execution", "sample_pixel_preservation", case_exec_sample_pixels},
   {"execution", "atomic_return_preservation", case_exec_atomic_returns},
   {"execution", "backedge_reuse_counterexample", case_exec_backedge_counterexample},

   {"compat", "reject_unsupported_shared_types", case_reject_unsupported_shared_types},
   {"compat", "reject_unsupported_targets", case_reject_unsupported_targets},
   {"compat", "backing_name_avoidance", case_backing_name_avoids_user_identifiers},
   {"compat", "verbatim_baseline_and_lifetime", case_verbatim_baseline_and_lifetime},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
