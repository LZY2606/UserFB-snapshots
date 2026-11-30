// Shared compaction checks: phase/layout contracts, real multi-invocation
// execution equivalence, and compatibility behavior. Registered through
// task_support/check.h; no main() here (task_support/driver.c drives it).
#include "task_support/check.h"
#include "glsl_optimizer.h"
#include "shared_compaction.h"
#include "task_tests/exec_bridge.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace {

glslopt_shader*
compile(glslopt_ctx* ctx, const char* src, unsigned options)
{
   glslopt_shader* sh = glslopt_optimize(ctx, kGlslOptShaderCompute, src, options);
   return sh;
}

bool floats_close(float a, float b) { return std::fabs(a - b) <= 1e-6f; }

bool pixels_equal(const std::vector<exec_bridge::Pixel>& a,
                  const std::vector<exec_bridge::Pixel>& b)
{
   if (a.size() != b.size())
      return false;
   for (size_t i = 0; i < a.size(); i++)
      if (!floats_close(a[i].x, b[i].x) || !floats_close(a[i].y, b[i].y) ||
          !floats_close(a[i].z, b[i].z) || !floats_close(a[i].w, b[i].w))
         return false;
   return true;
}

const char* kLinear = R"GLSL(#version 430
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

const char* kDynamic = R"GLSL(#version 430
layout(local_size_x=4) in;
layout(rgba32f,binding=0) writeonly uniform image2D dst;
shared uint a[4];
shared uint b[4];
uniform uint k;
void main() {
 uint i=gl_LocalInvocationIndex;
 a[(i+k)&3u]=i*7u+1u;
 barrier();
 uint v=a[(i*k)&3u];
 barrier();
 b[i]=v+5u;
 barrier();
 imageStore(dst,ivec2(int(i),0),vec4(float(b[i]),float(k),float(v),1.0));
}
)GLSL";

const char* kFenceOnly = R"GLSL(#version 430
layout(local_size_x=4) in;
layout(rgba32f,binding=0) writeonly uniform image2D dst;
shared uint a[4];
shared uint b[4];
void main() {
 uint i=gl_LocalInvocationIndex;
 a[i]=i+100u;
 memoryBarrierShared();
 b[i]=a[i]+1u;
 imageStore(dst,ivec2(int(i),0),vec4(float(a[i]),float(b[i]),0.0,1.0));
}
)GLSL";

const char* kUniformBranch = R"GLSL(#version 430
layout(local_size_x=4) in;
layout(rgba32f,binding=0) writeonly uniform image2D dst;
shared uint a[4];
shared uint b[4];
uniform bool pick;
void main() {
 uint i=gl_LocalInvocationIndex;
 if(pick){a[i]=i;}else{a[i]=i+1u;}
 barrier();
 uint v=a[i];
 barrier();
 b[i]=v;
 barrier();
 imageStore(dst,ivec2(int(i),0),vec4(float(b[i]),float(v),0.0,1.0));
}
)GLSL";

const char* kBackEdge = R"GLSL(#version 430
layout(local_size_x=4) in;
layout(rgba32f,binding=0) writeonly uniform image2D dst;
shared uint a[4];
shared uint b[4];
uniform uint n;
void main() {
 uint i=gl_LocalInvocationIndex;
 a[i]=i;
 b[i]=2u*i;
 for(uint k=0u;k<n;k++){
   a[i]=a[i]+b[i]+1u;
   barrier();
   b[i]=a[i]+2u;
   barrier();
 }
 imageStore(dst,ivec2(int(i),0),vec4(float(a[i]),float(b[i]),0.0,1.0));
}
)GLSL";

// Same computation as kBackEdge but with b wrongly aliased onto a: a correct
// compaction never produces this, and the bridge must observe different
// texels, proving a wrong reuse across the back edge would be detected.
const char* kBackEdgeWrongAlias = R"GLSL(#version 430
layout(local_size_x=4) in;
layout(rgba32f,binding=0) writeonly uniform image2D dst;
shared uint a[4];
uniform uint n;
void main() {
 uint i=gl_LocalInvocationIndex;
 a[i]=i;
 for(uint k=0u;k<n;k++){
   a[i]=a[i]+a[i]+1u;
   barrier();
   a[i]=a[i]+2u;
   barrier();
 }
 imageStore(dst,ivec2(int(i),0),vec4(float(a[i]),float(a[i]),0.0,1.0));
}
)GLSL";

const char* kAtomics = R"GLSL(#version 430
layout(local_size_x=4) in;
layout(rgba32f,binding=0) writeonly uniform image2D dst;
shared uint a[4];
shared uint b[4];
void main() {
 uint i=gl_LocalInvocationIndex;
 a[i]=i*100u;
 b[i]=i*10u+5u;
 barrier();
 uint r1=atomicAdd(a[i],3u);
 barrier();
 uint r2=atomicExchange(b[i],r1);
 barrier();
 uint r3=atomicCompSwap(a[i],i*100u+3u,99u);
 imageStore(dst,ivec2(int(i),0),vec4(float(r1),float(r2),float(r3),1.0));
}
)GLSL";

const char* kSsbo = R"GLSL(#version 430
layout(local_size_x=4) in;
layout(std430,binding=0) buffer Block { uint data[]; } bb;
layout(rgba32f,binding=1) writeonly uniform image2D dst;
shared uint a[4];
shared uint b[4];
void main() {
 uint i=gl_LocalInvocationIndex;
 a[i]=bb.data[i]+1u;
 barrier();
 b[i]=a[3u-i]+2u;
 barrier();
 bb.data[i+4u]=b[i];
 imageStore(dst,ivec2(int(i),0),vec4(float(bb.data[i]),float(bb.data[i+4u]),0.0,1.0));
}
)GLSL";

const char* kDivergent = R"GLSL(#version 430
layout(local_size_x=4) in;
shared uint a[4];
shared uint b[4];
void main() {
 uint i=gl_LocalInvocationIndex;
 if(i<2u){ a[i]=i; barrier(); }
 b[i]=i;
}
)GLSL";

// A divergent break inside a loop lets some invocations leave while others
// reach the barrier; every barrier in that loop must lose its cut status.
const char* kDivergentBreak = R"GLSL(#version 430
layout(local_size_x=4) in;
shared uint a[4];
shared uint b[4];
uniform uint n;
void main() {
 uint i=gl_LocalInvocationIndex;
 for(uint k=0u;k<n;k++){
   a[i]=a[i]+1u;
   if(i<2u){ break; }
   barrier();
   b[i]=a[i];
   barrier();
 }
}
)GLSL";

// Shared access hidden in helper functions that get inlined before analysis.
const char* kInlinedHelpers = R"GLSL(#version 430
layout(local_size_x=4) in;
layout(rgba32f,binding=0) writeonly uniform image2D dst;
shared uint a[4];
shared uint b[4];
void storeA(uint idx, uint val) { a[idx] = val; }
uint loadA(uint idx) { return a[idx]; }
void storeB(uint idx, uint val) { b[idx] = val; }
uint loadB(uint idx) { return b[idx]; }
void main() {
 uint i=gl_LocalInvocationIndex;
 storeA(i, i+10u);
 barrier();
 uint v=loadA(3u-i);
 barrier();
 storeB(i, v+1u);
 barrier();
 imageStore(dst,ivec2(int(i),0),vec4(float(loadB(3u-i)),float(v),0.0,1.0));
}
)GLSL";

// Whole-array copy (nir copy_deref): both sides are shared accesses.
const char* kArrayCopy = R"GLSL(#version 430
layout(local_size_x=4) in;
layout(rgba32f,binding=0) writeonly uniform image2D dst;
shared uint a[4];
shared uint b[4];
void main() {
 uint i=gl_LocalInvocationIndex;
 a[i]=i+1u;
 barrier();
 b = a;
 barrier();
 imageStore(dst,ivec2(int(i),0),vec4(float(b[i]),0.0,0.0,1.0));
}
)GLSL";

const char* kBadInt = R"GLSL(#version 430
layout(local_size_x=4) in;
shared int a[4];
void main(){ a[gl_LocalInvocationIndex]=1; }
)GLSL";

const char* kBadVec = R"GLSL(#version 430
layout(local_size_x=4) in;
shared uvec4 a[4];
void main(){ a[0].x=1u; }
)GLSL";

const char* kBad2D = R"GLSL(#version 430
layout(local_size_x=4) in;
shared uint a[2][2];
void main(){ a[0][0]=1u; }
)GLSL";

// ===========================================================================
// phases group: analysis and layout contracts through the owned queries
// ===========================================================================

int phases_linear_reuse()
{
   auto* ctx = glslopt_initialize(kGlslTargetOpenGL);
   auto* sh = compile(ctx, kLinear, kGlslOptionCompactShared);
   TASK_CHECK(sh && glslopt_get_status(sh));
   const auto* st = glslopt_shader_get_shared_stats(sh);
   TASK_CHECK(st && st->originalWords == 4 && st->packedWords == 2 &&
              st->objectCount == 2 && st->cutCount == 3);
   TASK_CHECK(glslopt_shader_get_shared_count(sh) == 2);
   const auto* da = glslopt_shader_get_shared_desc(sh, 0);
   const auto* db = glslopt_shader_get_shared_desc(sh, 1);
   TASK_CHECK(da && db && std::string(da->name) == "a" && std::string(db->name) == "b");
   TASK_CHECK(da->words == 2 && da->offset == 0 && db->words == 2 && db->offset == 0);
   glslopt_shader_delete(sh);
   glslopt_cleanup(ctx);
   return 0;
}

int phases_dynamic_index()
{
   auto* ctx = glslopt_initialize(kGlslTargetOpenGL);
   auto* sh = compile(ctx, kDynamic, kGlslOptionCompactShared);
   TASK_CHECK(sh && glslopt_get_status(sh));
   const auto* st = glslopt_shader_get_shared_stats(sh);
   // dynamic indices do not disable the cuts; disjoint phases still overlap
   TASK_CHECK(st && st->originalWords == 8 && st->packedWords == 4 && st->cutCount == 3);
   const auto* da = glslopt_shader_get_shared_desc(sh, 0);
   TASK_CHECK(da && da->words == 4 && da->offset == 0);
   glslopt_shader_delete(sh);
   glslopt_cleanup(ctx);
   return 0;
}

int phases_memory_fence_is_not_a_cut()
{
   auto* ctx = glslopt_initialize(kGlslTargetOpenGL);
   auto* sh = compile(ctx, kFenceOnly, kGlslOptionCompactShared);
   TASK_CHECK(sh && glslopt_get_status(sh));
   const auto* st = glslopt_shader_get_shared_stats(sh);
   // memoryBarrierShared alone has no execution scope: zero cuts, no reuse
   TASK_CHECK(st && st->cutCount == 0 && st->packedWords == 8);
   const auto* db = glslopt_shader_get_shared_desc(sh, 1);
   TASK_CHECK(db && std::string(db->name) == "b" && db->offset == 4);
   glslopt_shader_delete(sh);
   glslopt_cleanup(ctx);
   return 0;
}

int phases_uniform_branch()
{
   auto* ctx = glslopt_initialize(kGlslTargetOpenGL);
   auto* sh = compile(ctx, kUniformBranch, kGlslOptionCompactShared);
   TASK_CHECK(sh && glslopt_get_status(sh));
   const auto* st = glslopt_shader_get_shared_stats(sh);
   // the workgroup-uniform branch keeps every barrier provable, and the two
   // objects end up in disjoint phases
   TASK_CHECK(st && st->cutCount == 3 && st->packedWords == 4);
   glslopt_shader_delete(sh);
   glslopt_cleanup(ctx);
   return 0;
}

int phases_back_edge_occupancy()
{
   auto* ctx = glslopt_initialize(kGlslTargetOpenGL);
   auto* sh = compile(ctx, kBackEdge, kGlslOptionCompactShared);
   TASK_CHECK(sh && glslopt_get_status(sh));
   const auto* st = glslopt_shader_get_shared_stats(sh);
   // the loop back edge makes a and b interfere across the whole loop, so the
   // two objects cannot share storage even though barriers are recognized
   TASK_CHECK(st && st->cutCount == 2 && st->packedWords == 8);
   const auto* da = glslopt_shader_get_shared_desc(sh, 0);
   const auto* db = glslopt_shader_get_shared_desc(sh, 1);
   TASK_CHECK(da && db && da->offset == 0 && db->offset == 4);
   glslopt_shader_delete(sh);
   glslopt_cleanup(ctx);
   return 0;
}

int phases_conservative_divergence()
{
   auto* ctx = glslopt_initialize(kGlslTargetOpenGL);
   auto* sh = compile(ctx, kDivergent, kGlslOptionCompactShared);
   TASK_CHECK(sh && glslopt_get_status(sh));
   const auto* st = glslopt_shader_get_shared_stats(sh);
   // a barrier only some invocations can reach is never a cut
   TASK_CHECK(st && st->cutCount == 0 && st->packedWords == 8);
   glslopt_shader_delete(sh);
   glslopt_cleanup(ctx);
   return 0;
}

int phases_divergent_loop_break()
{
   auto* ctx = glslopt_initialize(kGlslTargetOpenGL);
   auto* sh = compile(ctx, kDivergentBreak, kGlslOptionCompactShared);
   TASK_CHECK(sh && glslopt_get_status(sh));
   const auto* st = glslopt_shader_get_shared_stats(sh);
   // the divergent break invalidates both barriers inside the loop
   TASK_CHECK(st && st->cutCount == 0 && st->packedWords == 8);
   glslopt_shader_delete(sh);
   glslopt_cleanup(ctx);
   return 0;
}

int phases_inlined_helpers()
{   auto* ctx = glslopt_initialize(kGlslTargetOpenGL);
   auto* sh = compile(ctx, kInlinedHelpers, kGlslOptionCompactShared);
   TASK_CHECK(sh && glslopt_get_status(sh));
   const auto* st = glslopt_shader_get_shared_stats(sh);
   // helper bodies are inlined before the pass, so their shared accesses are
   // analyzed and rewritten exactly like inline ones
   TASK_CHECK(st && st->cutCount == 3 && st->packedWords == 4 && st->objectCount == 2);
   std::string out = glslopt_get_output(sh);
   TASK_CHECK(out.find("storeA") == std::string::npos); // no call survives
   TASK_CHECK(out.find("shared uint a[") == std::string::npos);
   glslopt_shader_delete(sh);
   glslopt_cleanup(ctx);
   return 0;
}

int phases_array_copy_interferes()
{
   auto* ctx = glslopt_initialize(kGlslTargetOpenGL);
   auto* sh = compile(ctx, kArrayCopy, kGlslOptionCompactShared);
   TASK_CHECK(sh && glslopt_get_status(sh));
   const auto* st = glslopt_shader_get_shared_stats(sh);
   // the copy reads a and writes b in the same phase, so they interfere
   TASK_CHECK(st && st->cutCount == 2 && st->packedWords == 8);
   const auto* db = glslopt_shader_get_shared_desc(sh, 1);
   TASK_CHECK(db && std::string(db->name) == "b" && db->offset == 4);
   glslopt_shader_delete(sh);
   glslopt_cleanup(ctx);
   return 0;
}

// ===========================================================================
// execution group: real multi-invocation runs of the generated GLSL
// ===========================================================================

struct built_pair {
   glslopt_ctx* ctx = nullptr;
   glslopt_shader* base = nullptr;
   glslopt_shader* compact = nullptr;
};

built_pair make_pair(const char* src)
{
   built_pair p;
   p.ctx = glslopt_initialize(kGlslTargetOpenGL);
   p.base = compile(p.ctx, src, 0);
   p.compact = compile(p.ctx, src, kGlslOptionCompactShared);
   return p;
}

void release_pair(built_pair& p)
{
   glslopt_shader_delete(p.base);
   glslopt_shader_delete(p.compact);
   glslopt_cleanup(p.ctx);
}

int execution_sample_texels()
{
   built_pair p = make_pair(kLinear);
   TASK_CHECK(p.base && p.compact && glslopt_get_status(p.base) && glslopt_get_status(p.compact));
   exec_bridge::Config cfg;
   cfg.localSize = 2; cfg.imageWidth = 2; cfg.imageHeight = 1;
   auto rb = exec_bridge::run(glslopt_get_output(p.base), cfg);
   auto rc = exec_bridge::run(glslopt_get_output(p.compact), cfg);
   TASK_CHECK(rb.ok && rc.ok);
   TASK_CHECK(pixels_equal(rb.image, rc.image));
   // independent asymmetric expectation, not just "the two runs agree"
   TASK_CHECK(floats_close(rc.image[0].x, 13.0f / 255.0f));
   TASK_CHECK(floats_close(rc.image[1].x, 14.0f / 255.0f));
   TASK_CHECK(floats_close(rc.image[0].y, 2.0f / 255.0f));
   TASK_CHECK(floats_close(rc.image[1].y, 3.0f / 255.0f));
   TASK_CHECK(floats_close(rc.image[0].z, 4.0f / 255.0f));
   TASK_CHECK(floats_close(rc.image[0].w, 1.0f));
   release_pair(p);
   return 0;
}

int execution_dynamic_index()
{
   built_pair p = make_pair(kDynamic);
   TASK_CHECK(p.base && p.compact && glslopt_get_status(p.compact));
   exec_bridge::Config cfg;
   cfg.localSize = 4; cfg.imageWidth = 4; cfg.imageHeight = 1;
   cfg.uniforms = {{"k", 3}};
   auto rb = exec_bridge::run(glslopt_get_output(p.base), cfg);
   auto rc = exec_bridge::run(glslopt_get_output(p.compact), cfg);
   TASK_CHECK(rb.ok && rc.ok && pixels_equal(rb.image, rc.image));
   // asymmetric data really flowed through the dynamic indices
   TASK_CHECK(rc.image[0].x != rc.image[1].x || rc.image[1].x != rc.image[2].x);
   release_pair(p);
   return 0;
}

int execution_atomic_returns()
{
   built_pair p = make_pair(kAtomics);
   TASK_CHECK(p.base && p.compact && glslopt_get_status(p.compact));
   exec_bridge::Config cfg;
   cfg.localSize = 4; cfg.imageWidth = 4; cfg.imageHeight = 1;
   auto rb = exec_bridge::run(glslopt_get_output(p.base), cfg);
   auto rc = exec_bridge::run(glslopt_get_output(p.compact), cfg);
   TASK_CHECK(rb.ok && rc.ok && pixels_equal(rb.image, rc.image));
   // per-lane atomic return values, asymmetric and order independent
   const float want_r1[4] = {0, 100, 200, 300};
   const float want_r2[4] = {5, 15, 25, 35};
   const float want_r3[4] = {3, 103, 203, 303};
   for (unsigned i = 0; i < 4; i++) {
      TASK_CHECK(floats_close(rc.image[i].x, want_r1[i]));
      TASK_CHECK(floats_close(rc.image[i].y, want_r2[i]));
      TASK_CHECK(floats_close(rc.image[i].z, want_r3[i]));
   }
   release_pair(p);
   return 0;
}

int execution_ssbo_and_image()
{
   built_pair p = make_pair(kSsbo);
   TASK_CHECK(p.base && p.compact && glslopt_get_status(p.compact));
   exec_bridge::Config cfg;
   cfg.localSize = 4; cfg.imageWidth = 4; cfg.imageHeight = 1;
   cfg.ssboInit = {10, 20, 30, 40, 0, 0, 0, 0};
   auto rb = exec_bridge::run(glslopt_get_output(p.base), cfg);
   auto rc = exec_bridge::run(glslopt_get_output(p.compact), cfg);
   TASK_CHECK(rb.ok && rc.ok);
   TASK_CHECK(pixels_equal(rb.image, rc.image));
   TASK_CHECK(rb.ssbo == rc.ssbo);
   TASK_CHECK(rc.ssbo.size() == 8 && rc.ssbo[4] != 0 && rc.ssbo[5] != rc.ssbo[6]);
   release_pair(p);
   return 0;
}

int execution_back_edge_counterexample()
{   auto* ctx = glslopt_initialize(kGlslTargetOpenGL);
   auto* good = compile(ctx, kBackEdge, kGlslOptionCompactShared);
   auto* wrong = compile(ctx, kBackEdgeWrongAlias, 0);
   TASK_CHECK(good && wrong && glslopt_get_status(good) && glslopt_get_status(wrong));
   // the correct result does not reuse a and b (guards the test itself)
   const auto* st = glslopt_shader_get_shared_stats(good);
   TASK_CHECK(st && st->packedWords == 8);
   exec_bridge::Config cfg;
   cfg.localSize = 4; cfg.imageWidth = 4; cfg.imageHeight = 1;
   cfg.uniforms = {{"n", 3}};
   auto rg = exec_bridge::run(glslopt_get_output(good), cfg);
   auto rw = exec_bridge::run(glslopt_get_output(wrong), cfg);
   TASK_CHECK(rg.ok && rw.ok);
   // the wrong aliasing must change at least one texel: a missed cut / wrong
   // reuse cannot silently pass
   TASK_CHECK(!pixels_equal(rg.image, rw.image));
   TASK_CHECK(floats_close(rg.image[0].x, 13.0f) && floats_close(rg.image[0].y, 15.0f));
   TASK_CHECK(floats_close(rg.image[1].x, 25.0f) && floats_close(rg.image[1].y, 27.0f));
   glslopt_shader_delete(good);
   glslopt_shader_delete(wrong);
   glslopt_cleanup(ctx);
   return 0;
}

int execution_inlined_helpers()
{
   built_pair p = make_pair(kInlinedHelpers);
   TASK_CHECK(p.base && p.compact && glslopt_get_status(p.compact));
   exec_bridge::Config cfg;
   cfg.localSize = 4; cfg.imageWidth = 4; cfg.imageHeight = 1;
   auto rb = exec_bridge::run(glslopt_get_output(p.base), cfg);
   auto rc = exec_bridge::run(glslopt_get_output(p.compact), cfg);
   TASK_CHECK(rb.ok && rc.ok && pixels_equal(rb.image, rc.image));
   // lane 0 reads b[3] which was stored from a[0]=10, plus one: 11;
   // v for lane 0 is loadA(3) = 13
   TASK_CHECK(floats_close(rc.image[0].x, 11.0f));
   TASK_CHECK(floats_close(rc.image[0].y, 13.0f));
   release_pair(p);
   return 0;
}

int execution_array_copy()
{
   built_pair p = make_pair(kArrayCopy);
   TASK_CHECK(p.base && p.compact && glslopt_get_status(p.compact));
   exec_bridge::Config cfg;
   cfg.localSize = 4; cfg.imageWidth = 4; cfg.imageHeight = 1;
   auto rb = exec_bridge::run(glslopt_get_output(p.base), cfg);
   auto rc = exec_bridge::run(glslopt_get_output(p.compact), cfg);
   TASK_CHECK(rb.ok && rc.ok && pixels_equal(rb.image, rc.image));
   for (unsigned i = 0; i < 4; i++)
      TASK_CHECK(floats_close(rc.image[i].x, (float)(i + 1)));
   release_pair(p);
   return 0;
}

// ===========================================================================
// compat group: failures, naming, verbatim baseline, lifetime
// ===========================================================================
int compat_illegal_shared_types()
{
   auto* ctx = glslopt_initialize(kGlslTargetOpenGL);
   for (const char* src : {kBadInt, kBadVec, kBad2D}) {
      auto* sh = compile(ctx, src, kGlslOptionCompactShared);
      TASK_CHECK(sh && !glslopt_get_status(sh));
      TASK_CHECK(glslopt_get_log(sh) && *glslopt_get_log(sh));
      TASK_CHECK(glslopt_shader_get_shared_count(sh) == 0);
      TASK_CHECK(glslopt_shader_get_shared_stats(sh) == nullptr);
      glslopt_shader_delete(sh);
   }
   glslopt_cleanup(ctx);
   return 0;
}

int compat_unsupported_targets()
{
   const char* src = kLinear;
   auto* es = glslopt_initialize(kGlslTargetOpenGLES30);
   auto* metal = glslopt_initialize(kGlslTargetMetal);
   auto* shes = compile(es, src, kGlslOptionCompactShared);
   auto* shmt = compile(metal, src, kGlslOptionCompactShared);
   TASK_CHECK(shes && !glslopt_get_status(shes));
   TASK_CHECK(shmt && !glslopt_get_status(shmt));
   TASK_CHECK(glslopt_shader_get_shared_count(shes) == 0);
   glslopt_shader_delete(shes);
   glslopt_shader_delete(shmt);
   glslopt_cleanup(es);
   glslopt_cleanup(metal);
   return 0;
}

int compat_backing_name_avoids_user_declaration()
{
   static const char* kNamed = R"GLSL(#version 430
layout(local_size_x=2) in;
shared uint _glslopt_shared_pack[2];
shared uint other[2];
void main() {
 uint i=gl_LocalInvocationIndex;
 _glslopt_shared_pack[i]=i+1u;
 barrier();
 other[i]=_glslopt_shared_pack[1u-i];
 barrier();
}
)GLSL";
   auto* ctx = glslopt_initialize(kGlslTargetOpenGL);
   auto* sh = compile(ctx, kNamed, kGlslOptionCompactShared);
   TASK_CHECK(sh && glslopt_get_status(sh));
   std::string out = glslopt_get_output(sh);
   // exactly one shared declaration remains, and it cannot keep a user name
   size_t count = 0, pos = 0;
   while ((pos = out.find("shared ", pos)) != std::string::npos) { count++; pos += 7; }
   TASK_CHECK(count == 1);
   TASK_CHECK(out.find("shared uint _glslopt_shared_pack[2];") == std::string::npos);
   TASK_CHECK(out.find("_glslopt_shared_pack_1[") != std::string::npos);
   glslopt_shader_delete(sh);
   glslopt_cleanup(ctx);
   return 0;
}

int compat_verbatim_output_without_flag()
{
   auto* ctx = glslopt_initialize(kGlslTargetOpenGL);
   auto* a = compile(ctx, kLinear, 0);
   auto* b = compile(ctx, kLinear, 0);
   TASK_CHECK(a && b && glslopt_get_status(a) && glslopt_get_status(b));
   TASK_CHECK(std::string(glslopt_get_output(a)) == std::string(glslopt_get_output(b)));
   TASK_CHECK(glslopt_shader_get_shared_count(a) == 0);
   TASK_CHECK(glslopt_shader_get_shared_stats(a) == nullptr);
   // the original independent declarations survive untouched
   std::string out = glslopt_get_output(a);
   TASK_CHECK(out.find("shared uint a[2];") != std::string::npos);
   TASK_CHECK(out.find("shared uint b[2];") != std::string::npos);
   glslopt_shader_delete(a);
   glslopt_shader_delete(b);
   glslopt_cleanup(ctx);
   return 0;
}

int compat_result_outlives_context()
{
   auto* ctx = glslopt_initialize(kGlslTargetOpenGL);
   auto* sh = compile(ctx, kLinear, kGlslOptionCompactShared);
   TASK_CHECK(sh && glslopt_get_status(sh));
   glslopt_cleanup(ctx);
   // every owned pointer must remain readable after the context is gone
   TASK_CHECK(glslopt_shader_get_shared_count(sh) == 2);
   const auto* st = glslopt_shader_get_shared_stats(sh);
   TASK_CHECK(st && st->packedWords == 2 && st->cutCount == 3);
   const auto* d0 = glslopt_shader_get_shared_desc(sh, 0);
   TASK_CHECK(d0 && d0->name && std::string(d0->name) == "a");
   TASK_CHECK(!glslopt_shader_get_shared_desc(sh, -1));
   TASK_CHECK(!glslopt_shader_get_shared_desc(sh, 2));
   glslopt_shader_delete(sh);
   return 0;
}

int compat_empty_and_unsized_queries()
{
   static const char* kNoShared = R"GLSL(#version 430
layout(local_size_x=4) in;
layout(rgba32f,binding=0) writeonly uniform image2D dst;
void main(){ imageStore(dst,ivec2(0),vec4(1.0)); }
)GLSL";
   auto* ctx = glslopt_initialize(kGlslTargetOpenGL);
   auto* sh = compile(ctx, kNoShared, kGlslOptionCompactShared);
   TASK_CHECK(sh && glslopt_get_status(sh));
   TASK_CHECK(glslopt_shader_get_shared_count(sh) == 0);
   TASK_CHECK(glslopt_shader_get_shared_stats(sh) == nullptr);
   TASK_CHECK(glslopt_shader_get_shared_desc(sh, 0) == nullptr);
   TASK_CHECK(glslopt_shader_get_shared_desc(sh, -7) == nullptr);
   glslopt_shader_delete(sh);
   glslopt_cleanup(ctx);
   return 0;
}

int compat_scope_rejects_stage_and_version()
{
   static const char* kFrag = R"GLSL(#version 430
layout(rgba32f,binding=0) writeonly uniform image2D dst;
void main(){ imageStore(dst,ivec2(0),vec4(1.0)); }
)GLSL";
   static const char* k420 = R"GLSL(#version 420
layout(local_size_x=4) in;
shared uint a[4];
void main(){ a[gl_LocalInvocationIndex]=1u; }
)GLSL";
   auto* ctx = glslopt_initialize(kGlslTargetOpenGL);
   auto* frag = glslopt_optimize(ctx, kGlslOptShaderFragment, kFrag, kGlslOptionCompactShared);
   auto* old = compile(ctx, k420, kGlslOptionCompactShared);
   TASK_CHECK(frag && !glslopt_get_status(frag));
   TASK_CHECK(old && !glslopt_get_status(old));
   TASK_CHECK(glslopt_shader_get_shared_count(frag) == 0);
   TASK_CHECK(glslopt_shader_get_shared_count(old) == 0);
   // option off leaves the ordinary non-compute pipeline available
   auto* frag_base = glslopt_optimize(ctx, kGlslOptShaderFragment, kFrag, 0);
   TASK_CHECK(frag_base && glslopt_get_status(frag_base));
   glslopt_shader_delete(frag);
   glslopt_shader_delete(old);
   glslopt_shader_delete(frag_base);
   glslopt_cleanup(ctx);
   return 0;
}

int compat_generated_source_recompiles_and_keeps_barriers()
{
   auto* ctx = glslopt_initialize(kGlslTargetOpenGL);
   auto* sh = compile(ctx, kLinear, kGlslOptionCompactShared);
   TASK_CHECK(sh && glslopt_get_status(sh));
   std::string out = glslopt_get_output(sh);
   // original object names must not survive as shared declarations/addresses
   TASK_CHECK(out.find("shared uint a[") == std::string::npos);
   TASK_CHECK(out.find("shared uint b[") == std::string::npos);
   size_t barriers = 0, pos = 0;
   while ((pos = out.find("barrier();", pos)) != std::string::npos) { barriers++; pos += 10; }
   TASK_CHECK(barriers == 3); // every user barrier is preserved
   // the generated GLSL must compile again through this very library
   auto* again = compile(ctx, out.c_str(), 0);
   TASK_CHECK(again && glslopt_get_status(again));
   exec_bridge::Config cfg;
   cfg.localSize = 2; cfg.imageWidth = 2; cfg.imageHeight = 1;
   auto rerun = exec_bridge::run(glslopt_get_output(again), cfg);
   TASK_CHECK(rerun.ok && floats_close(rerun.image[0].x, 13.0f / 255.0f));
   glslopt_shader_delete(again);
   glslopt_shader_delete(sh);
   glslopt_cleanup(ctx);
   return 0;
}

} // namespace

const task_case task_cases[] = {
   {"phases", "linear_reuse", phases_linear_reuse},
   {"phases", "dynamic_index", phases_dynamic_index},
   {"phases", "memory_fence_not_cut", phases_memory_fence_is_not_a_cut},
   {"phases", "uniform_branch", phases_uniform_branch},
   {"phases", "back_edge_occupancy", phases_back_edge_occupancy},
   {"phases", "conservative_divergence", phases_conservative_divergence},
   {"phases", "divergent_loop_break", phases_divergent_loop_break},
   {"phases", "inlined_helpers", phases_inlined_helpers},
   {"phases", "array_copy_interferes", phases_array_copy_interferes},
   {"execution", "sample_texels", execution_sample_texels},
   {"execution", "dynamic_index", execution_dynamic_index},
   {"execution", "atomic_returns", execution_atomic_returns},
   {"execution", "ssbo_and_image", execution_ssbo_and_image},
   {"execution", "back_edge_counterexample", execution_back_edge_counterexample},
   {"execution", "inlined_helpers", execution_inlined_helpers},
   {"execution", "array_copy", execution_array_copy},
   {"compat", "illegal_shared_types", compat_illegal_shared_types},
   {"compat", "unsupported_targets", compat_unsupported_targets},
   {"compat", "backing_name_conflict", compat_backing_name_avoids_user_declaration},
   {"compat", "verbatim_baseline", compat_verbatim_output_without_flag},
   {"compat", "result_lifetime", compat_result_outlives_context},
   {"compat", "empty_queries", compat_empty_and_unsized_queries},
   {"compat", "scope_stage_and_version", compat_scope_rejects_stage_and_version},
   {"compat", "recompile_and_barriers", compat_generated_source_recompiles_and_keeps_barriers},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);

