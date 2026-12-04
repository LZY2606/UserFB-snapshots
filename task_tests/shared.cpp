// Task checks for shared-storage compaction: phase graph/layout, execution
// through the multi-invocation bridge, and API/compatibility/lifecycle.
// Registered with task_support/check.h via task_cases (no main here).
#include "task_support/check.h"
#include "glsl_optimizer.h"
#include "shared_compaction.h"
#include "task_support/sample.h"
#include "task_tests/exec_bridge.h"

#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

namespace {

const unsigned kCompact = kGlslOptionCompactShared;

bool nearD(double a, double b, double eps = 1e-6) { return std::fabs(a - b) <= eps; }

int countToken(const std::string& s, const char* token)
{
   int n = 0;
   size_t p = 0;
   size_t len = std::string(token).size();
   while ((p = s.find(token, p)) != std::string::npos) { ++n; p += len; }
   return n;
}

struct Compiled {
   glslopt_ctx* ctx = nullptr;
   glslopt_shader* sh = nullptr;
   std::string output;
   std::string log;
   bool ok = false;
   ~Compiled() { if (sh) glslopt_shader_delete(sh); if (ctx) glslopt_cleanup(ctx); }
   bool compile(const char* src, unsigned opts, glslopt_target target = kGlslTargetOpenGL,
                glslopt_shader_type stage = kGlslOptShaderCompute)
   {
      ctx = glslopt_initialize(target);
      if (!ctx) return false;
      sh = glslopt_optimize(ctx, stage, src, opts);
      if (!sh) return false;
      ok = glslopt_get_status(sh) != false;
      if (ok) {
         const char* out = glslopt_get_output(sh);
         output = out ? out : "";
      } else {
         const char* l = glslopt_get_log(sh);
         log = l ? l : "";
      }
      return ok;
   }
};

task_bridge::BridgeOutput bridgeRun(const std::string& glsl, int lanes, int w, int h,
                                   task_bridge::Schedule sched, std::vector<int> order,
                                   std::string* err = nullptr)
{
   task_bridge::BridgeRunOptions opt;
   opt.lanes = lanes;
   opt.imageWidth = w;
   opt.imageHeight = h;
   opt.schedule = sched;
   opt.order = std::move(order);
   return task_bridge::runGlslBridge(glsl, opt, err);
}

const task_bridge::PixelF* floatPixel(const task_bridge::BridgeOutput& out, const char* name, int i)
{
   auto it = out.floatImages.find(name);
   if (it == out.floatImages.end() || i < 0 || i >= (int)it->second.size()) return nullptr;
   return &it->second[i];
}
const task_bridge::PixelU* uintPixel(const task_bridge::BridgeOutput& out, const char* name, int i)
{
   auto it = out.uintImages.find(name);
   if (it == out.uintImages.end() || i < 0 || i >= (int)it->second.size()) return nullptr;
   return &it->second[i];
}

bool sameFloatPixels(const task_bridge::BridgeOutput& a, const task_bridge::BridgeOutput& b,
                    const char* name, double eps = 1e-9)
{
   auto ia = a.floatImages.find(name), ib = b.floatImages.find(name);
   if (ia == a.floatImages.end() || ib == b.floatImages.end()) return false;
   if (ia->second.size() != ib->second.size()) return false;
   for (size_t i = 0; i < ia->second.size(); ++i)
      for (int k = 0; k < 4; ++k)
         if (!nearD(ia->second[i].c[k], ib->second[i].c[k], eps)) return false;
   return true;
}
bool sameUintPixels(const task_bridge::BridgeOutput& a, const task_bridge::BridgeOutput& b, const char* name)
{
   auto ia = a.uintImages.find(name), ib = b.uintImages.find(name);
   if (ia == a.uintImages.end() || ib == b.uintImages.end()) return false;
   if (ia->second.size() != ib->second.size()) return false;
   for (size_t i = 0; i < ia->second.size(); ++i)
      for (int k = 0; k < 4; ++k)
         if (ia->second[i].c[k] != ib->second[i].c[k]) return false;
   return true;
}

// ---------------------------------------------------------------------------
// Shaders used by the cases (all #version 430, fixed local size).
// ---------------------------------------------------------------------------

const char* kDynamicIndexShader = R"GLSL(
#version 430
layout(local_size_x=4) in;
layout(r32ui,binding=0) uniform uimage2D dst;
shared uint x[4];
shared uint y[4];
void main() {
  uint i = gl_LocalInvocationIndex;
  x[i] = i*3u + 1u;
  barrier();
  uint v = x[(i+1u)%4u];
  barrier();
  y[i] = v + 100u;
  barrier();
  imageStore(dst, ivec2(int(i),0), uvec4(y[(i+2u)%4u], 0u, 0u, 0u));
}
)GLSL";

const char* kFenceOnlyShader = R"GLSL(
#version 430
layout(local_size_x=2) in;
layout(rgba32f,binding=0) writeonly uniform image2D dst;
shared uint a[2];
shared uint b[2];
void main() {
  uint i = gl_LocalInvocationIndex;
  a[i] = 10u + i;
  memoryBarrierShared();
  uint saved = a[1u-i];
  b[i] = saved + 3u;
  barrier();
  imageStore(dst, ivec2(int(i),0), vec4(float(b[1u-i])/255.0, 1.0, 1.0, 1.0));
}
)GLSL";

const char* kUniformBranchLoopShader = R"GLSL(
#version 430
layout(local_size_x=2) in;
layout(rgba32f,binding=0) writeonly uniform image2D dst;
uniform uint mode;
shared uint a[2];
shared uint b[2];
void main() {
  uint i = gl_LocalInvocationIndex;
  a[i] = 10u + i;
  barrier();
  if (mode == 1u) {
    a[1u-i] = a[i] + 1u;
    barrier();
  }
  for (uint k = 0u; k < 2u; ++k) {
    barrier();
  }
  b[i] = 20u + i;
  barrier();
  imageStore(dst, ivec2(int(i),0), vec4(float(b[1u-i])/255.0, 1.0, 1.0, 1.0));
}
)GLSL";

const char* kBackedgeShader = R"GLSL(
#version 430
layout(local_size_x=2) in;
layout(rgba32f,binding=0) writeonly uniform image2D dst;
shared uint a[2];
shared uint b[2];
void main() {
  uint i = gl_LocalInvocationIndex;
  a[i] = 100u + i;
  barrier();
  for (uint k = 0u; k < 2u; ++k) {
    b[i] = 500u + k*10u + i;
    barrier();
    uint bv = b[1u-i];
    barrier();
    b[i] = bv + 1u;
    barrier();
  }
  uint av = a[1u-i];
  barrier();
  a[i] = av + 1u;
  barrier();
  imageStore(dst, ivec2(int(i),0), vec4(float(a[1u-i])/255.0, float(b[1u-i])/255.0, 9.0/255.0, 1.0));
}
)GLSL";

const char* kConservativeDivergeShader = R"GLSL(
#version 430
layout(local_size_x=2) in;
layout(rgba32f,binding=0) writeonly uniform image2D dst;
shared uint a[2];
shared uint b[2];
void main() {
  uint i = gl_LocalInvocationIndex;
  a[i] = 10u + i;
  barrier();
  if (gl_LocalInvocationIndex == 0u) {
    a[0] = 77u;
    barrier();
  }
  uint av = a[1u-i];
  barrier();
  b[i] = av + 3u;
  barrier();
  imageStore(dst, ivec2(int(i),0), vec4(float(b[1u-i])/255.0, float(av)/255.0, 1.0, 1.0));
}
)GLSL";

const char* kAtomicShader = R"GLSL(
#version 430
layout(local_size_x=4) in;
layout(r32ui,binding=0) uniform uimage2D outImg;
shared uint counters[4];
void main() {
  uint i = gl_LocalInvocationIndex;
  counters[i] = 0u;
  barrier();
  uint old = atomicAdd(counters[i % 2u], 1u);
  uint sw = atomicExchange(counters[0], 0u);
  uint cmp = atomicCompSwap(counters[1], 5u, 7u);
  barrier();
  imageStore(outImg, ivec2(int(i),0), uvec4(old, sw, cmp, counters[i]));
}
)GLSL";

const char* kSsboShader = R"GLSL(
#version 430
layout(local_size_x=2) in;
layout(std430,binding=0) buffer OutBuf { uint data[2]; };
shared uint a[2];
shared uint b[2];
void main() {
  uint i = gl_LocalInvocationIndex;
  a[i] = i + 100u;
  barrier();
  uint v = a[1u-i];
  barrier();
  b[i] = v + 5u;
  barrier();
  data[i] = b[1u-i] + 7u;
}
)GLSL";

const char* kBadTypeShader = R"GLSL(
#version 430
layout(local_size_x=2) in;
shared float f[4];
shared uint a[2];
void main() {
  uint i = gl_LocalInvocationIndex;
  f[i] = float(i);
  a[i] = uint(f[i]) + 1u;
  barrier();
}
)GLSL";

const char* kNameConflictShader = R"GLSL(
#version 430
layout(local_size_x=2) in;
layout(rgba32f,binding=0) writeonly uniform image2D dst;
shared uint glslopt_shared_pack_0[2];
shared uint q[2];
void main() {
  uint i = gl_LocalInvocationIndex;
  glslopt_shared_pack_0[i] = i + 10u;
  barrier();
  uint v = glslopt_shared_pack_0[1u-i];
  barrier();
  q[i] = v + 3u;
  barrier();
  imageStore(dst, ivec2(int(i),0), vec4(float(q[1u-i])/255.0, 1.0, 1.0, 1.0));
}
)GLSL";

const char* kVertexShader = R"GLSL(
#version 430
void main() { gl_Position = vec4(0.0); }
)GLSL";

// Hand-written "naive first-fit that ignores the back-edge closure": both
// objects aliased at offset 0 in one two-word array. This is the wrong layout
// our analysis rejects; running it proves a single bad reuse changes texels.
const char* kBadAliasBackedgeGlsl = R"GLSL(
#version 430
layout(local_size_x = 2) in;
layout(rgba32f, binding = 0) writeonly uniform image2D dst;
shared uint p[2];
void main ()
{
  p[int(gl_LocalInvocationIndex)] = uint((100 + int(gl_LocalInvocationIndex)));
  barrier();
  p[int(gl_LocalInvocationIndex)] = uint((500 + int(gl_LocalInvocationIndex)));
  barrier();
  uint t0 = p[(1 - int(gl_LocalInvocationIndex))];
  barrier();
  p[int(gl_LocalInvocationIndex)] = uint((int(t0) + 1));
  barrier();
  p[int(gl_LocalInvocationIndex)] = uint((510 + int(gl_LocalInvocationIndex)));
  barrier();
  uint t1 = p[(1 - int(gl_LocalInvocationIndex))];
  barrier();
  p[int(gl_LocalInvocationIndex)] = uint((int(t1) + 1));
  barrier();
  uint t2 = p[(1 - int(gl_LocalInvocationIndex))];
  barrier();
  p[int(gl_LocalInvocationIndex)] = uint((int(t2) + 1));
  barrier();
  vec4 t3 = vec4((float(p[(1 - int(gl_LocalInvocationIndex))]) / 255.0), (float(p[(1 - int(gl_LocalInvocationIndex))]) / 255.0), 0.03529412, 1.0);
  imageStore(dst, ivec2(uvec4(gl_LocalInvocationIndex, 0u, 0u, 0u).xy), t3);
}
)GLSL";

// ---------------------------------------------------------------------------
// phases group
// ---------------------------------------------------------------------------

int case_phases_linear_sample()
{
   Compiled c;
   TASK_CHECK(c.compile(task_shared_shader, kCompact));
   TASK_CHECK(c.sh && glslopt_get_status(c.sh));
   TASK_CHECK(glslopt_shader_get_shared_count(c.sh) == 2);
   const auto* st = glslopt_shader_get_shared_stats(c.sh);
   TASK_CHECK(st != nullptr);
   TASK_CHECK(st->originalWords == 4);
   TASK_CHECK(st->packedWords == 2);
   TASK_CHECK(st->objectCount == 2);
   TASK_CHECK(st->cutCount == 3);
   const auto* d0 = glslopt_shader_get_shared_desc(c.sh, 0);
   const auto* d1 = glslopt_shader_get_shared_desc(c.sh, 1);
   TASK_CHECK(d0 && d1);
   TASK_CHECK(std::string(d0->name) == "a");
   TASK_CHECK(std::string(d1->name) == "b");
   TASK_CHECK(d0->words == 2 && d0->offset == 0);
   TASK_CHECK(d1->words == 2 && d1->offset == 0);
   TASK_CHECK(glslopt_shader_get_shared_desc(c.sh, -1) == nullptr);
   TASK_CHECK(glslopt_shader_get_shared_desc(c.sh, 2) == nullptr);
   TASK_CHECK(countToken(c.output, "shared ") == 1);
   TASK_CHECK(c.output.find("glslopt_shared_pack_0") != std::string::npos);
   TASK_CHECK(countToken(c.output, "barrier();") == 3);
   return 0;
}

int case_phases_dynamic_index()
{
   Compiled c;
   TASK_CHECK(c.compile(kDynamicIndexShader, kCompact));
   const auto* st = glslopt_shader_get_shared_stats(c.sh);
   TASK_CHECK(st && st->objectCount == 2);
   TASK_CHECK(st->originalWords == 8);
   TASK_CHECK(st->packedWords == 4); // dynamic indices do not block reuse
   TASK_CHECK(st->cutCount == 3);
   TASK_CHECK(glslopt_shader_get_shared_count(c.sh) == 2);
   TASK_CHECK(std::string(glslopt_shader_get_shared_desc(c.sh, 0)->name) == "x");
   TASK_CHECK(std::string(glslopt_shader_get_shared_desc(c.sh, 1)->name) == "y");
   TASK_CHECK(glslopt_shader_get_shared_desc(c.sh, 0)->offset == 0);
   TASK_CHECK(glslopt_shader_get_shared_desc(c.sh, 1)->offset == 0);
   TASK_CHECK(countToken(c.output, "shared ") == 1);
   // The dynamic index expression (modulo) must survive into the rewritten form.
   TASK_CHECK(c.output.find("glslopt_shared_pack_0[") != std::string::npos);
   return 0;
}

int case_phases_fence_not_cut()
{
   Compiled c;
   TASK_CHECK(c.compile(kFenceOnlyShader, kCompact));
   const auto* st = glslopt_shader_get_shared_stats(c.sh);
   TASK_CHECK(st && st->cutCount == 1); // only the real barrier; memoryBarrierShared is not a cut
   TASK_CHECK(st->originalWords == 4);
   TASK_CHECK(st->packedWords == 4);   // fence-only separation keeps objects apart
   const auto* d0 = glslopt_shader_get_shared_desc(c.sh, 0);
   const auto* d1 = glslopt_shader_get_shared_desc(c.sh, 1);
   TASK_CHECK(d0 && d1 && std::string(d0->name) == "a" && std::string(d1->name) == "b");
   TASK_CHECK(d0->offset == 0 && d0->words == 2);
   TASK_CHECK(d1->offset == 2 && d1->words == 2);
   TASK_CHECK(c.output.find("memoryBarrierShared();") != std::string::npos);
   TASK_CHECK(countToken(c.output, "shared ") == 1);
   TASK_CHECK(c.output.find("glslopt_shared_pack_0[4]") != std::string::npos);
   return 0;
}

int case_phases_uniform_branch_loop()
{
   Compiled c;
   TASK_CHECK(c.compile(kUniformBranchLoopShader, kCompact));
   const auto* st = glslopt_shader_get_shared_stats(c.sh);
   TASK_CHECK(st && st->objectCount == 2);
   // Cuts: top barrier, barrier inside the uniform if, the uniform loop barrier
   // (one static cut), and the post-b write barrier.
   TASK_CHECK(st->cutCount == 4);
   TASK_CHECK(st->originalWords == 4);
   TASK_CHECK(st->packedWords == 4); // phase closure intersects the objects
   TASK_CHECK(glslopt_shader_get_shared_desc(c.sh, 0)->offset == 0);
   TASK_CHECK(glslopt_shader_get_shared_desc(c.sh, 1)->offset == 2);
   // Uniform control flow and its barriers are preserved, not deleted.
   TASK_CHECK(c.output.find("if (") != std::string::npos);
   TASK_CHECK(countToken(c.output, "barrier();") >= 4);
   TASK_CHECK(countToken(c.output, "shared ") == 1);
   return 0;
}

int case_phases_backedge_closure()
{
   Compiled c;
   TASK_CHECK(c.compile(kBackedgeShader, kCompact));
   const auto* st = glslopt_shader_get_shared_stats(c.sh);
   TASK_CHECK(st && st->objectCount == 2);
   // Static cuts: a-init barrier, three loop-body barriers (one static each),
   // post-loop a-read and a-write barriers => 6.
   TASK_CHECK(st->cutCount == 6);
   TASK_CHECK(st->originalWords == 4);
   // The loop back-edge closure puts b's loop phases on a's occupancy paths,
   // so first-fit must not alias a and b.
   TASK_CHECK(st->packedWords == 4);
   const auto* d0 = glslopt_shader_get_shared_desc(c.sh, 0);
   const auto* d1 = glslopt_shader_get_shared_desc(c.sh, 1);
   TASK_CHECK(d0 && d1);
   TASK_CHECK(std::string(d0->name) == "a" && d0->offset == 0);
   TASK_CHECK(std::string(d1->name) == "b" && d1->offset == 2);
   TASK_CHECK(countToken(c.output, "shared ") == 1);
   TASK_CHECK(c.output.find("glslopt_shared_pack_0[4]") != std::string::npos);
   // Offset 2 is really rewritten into b's addresses.
   TASK_CHECK(c.output.find("+ 2") != std::string::npos || c.output.find("+2") != std::string::npos ||
              c.output.find("(3 -") != std::string::npos);
   return 0;
}

int case_phases_conservative_diverge()
{
   Compiled c;
   TASK_CHECK(c.compile(kConservativeDivergeShader, kCompact));
   const auto* st = glslopt_shader_get_shared_stats(c.sh);
   TASK_CHECK(st && st->objectCount == 2);
   // The barrier guarded by gl_LocalInvocationIndex == 0 is not proven
   // workgroup-uniform and must not become a cut; the three top-level
   // barriers are.
   TASK_CHECK(st->cutCount == 3);
   TASK_CHECK(glslopt_shader_get_shared_count(c.sh) == 2);
   // The proven top-level cuts still separate the two object lifetimes.
   TASK_CHECK(st->packedWords == 2);
   TASK_CHECK(glslopt_shader_get_shared_desc(c.sh, 0)->offset == 0);
   TASK_CHECK(glslopt_shader_get_shared_desc(c.sh, 1)->offset == 0);
   // The divergent branch and its barrier survive the rewrite unchanged.
   TASK_CHECK(c.output.find("gl_LocalInvocationIndex) == 0") != std::string::npos);
   TASK_CHECK(countToken(c.output, "barrier();") == 4); // 3 valid + 1 guarded
   TASK_CHECK(countToken(c.output, "shared ") == 1);
   return 0;
}

// ---------------------------------------------------------------------------
// execution group (real bridge runs of production-generated GLSL)
// ---------------------------------------------------------------------------

int case_exec_sample_texels()
{
   Compiled off, on;
   TASK_CHECK(off.compile(task_shared_shader, 0));
   TASK_CHECK(on.compile(task_shared_shader, kCompact));
   std::string e1, e2, e3, e4;
   auto baseRR = bridgeRun(off.output, 2, 2, 1, task_bridge::Schedule::RoundRobinOneOp, {0, 1}, &e1);
   auto compRR = bridgeRun(on.output, 2, 2, 1, task_bridge::Schedule::RoundRobinOneOp, {0, 1}, &e2);
   auto baseRev = bridgeRun(off.output, 2, 2, 1, task_bridge::Schedule::LaneBatch, {1, 0}, &e3);
   auto compRev = bridgeRun(on.output, 2, 2, 1, task_bridge::Schedule::LaneBatch, {1, 0}, &e4);
   TASK_CHECK(e1.empty() && e2.empty() && e3.empty() && e4.empty());
   TASK_CHECK(sameFloatPixels(baseRR, compRR, "dst"));
   TASK_CHECK(sameFloatPixels(baseRev, compRev, "dst"));
   TASK_CHECK(sameFloatPixels(compRR, compRev, "dst"));
   const double want[8] = {13.0/255, 2.0/255, 4.0/255, 1.0,
                           14.0/255, 3.0/255, 4.0/255, 1.0};
   const auto* p0 = floatPixel(compRR, "dst", 0);
   const auto* p1 = floatPixel(compRR, "dst", 1);
   TASK_CHECK(p0 && p1);
   double got[8] = {p0->c[0], p0->c[1], p0->c[2], p0->c[3],
                    p1->c[0], p1->c[1], p1->c[2], p1->c[3]};
   for (int k = 0; k < 8; ++k)
      TASK_CHECK(nearD(got[k], want[k], 1e-6));
   return 0;
}

int case_exec_atomic_returns()
{
   Compiled off, on;
   TASK_CHECK(off.compile(kAtomicShader, 0));
   TASK_CHECK(on.compile(kAtomicShader, kCompact));
   std::string err;
   auto baseRR = bridgeRun(off.output, 4, 4, 1, task_bridge::Schedule::RoundRobinOneOp, {0,1,2,3}, &err);
   TASK_CHECK(err.empty());
   auto compRR = bridgeRun(on.output, 4, 4, 1, task_bridge::Schedule::RoundRobinOneOp, {0,1,2,3}, &err);
   TASK_CHECK(err.empty());
   auto baseRev = bridgeRun(off.output, 4, 4, 1, task_bridge::Schedule::LaneBatch, {3,2,1,0}, &err);
   TASK_CHECK(err.empty());
   auto compRev = bridgeRun(on.output, 4, 4, 1, task_bridge::Schedule::LaneBatch, {3,2,1,0}, &err);
   TASK_CHECK(err.empty());
   // Switching the compaction on must not change any atomic return or image.
   TASK_CHECK(sameUintPixels(baseRR, compRR, "outImg"));
   TASK_CHECK(sameUintPixels(baseRev, compRev, "outImg"));
   // The bridge really interleaves lanes: the two advance orders assign the
   // atomicAdd old values to lanes differently (asymmetric data).
   const auto* rr = uintPixel(compRR, "outImg", 0);
   const auto* rv = uintPixel(compRev, "outImg", 0);
   TASK_CHECK(rr && rv);
   uint32_t rrR[4] = {uintPixel(compRR,"outImg",0)->c[0], uintPixel(compRR,"outImg",1)->c[0],
                      uintPixel(compRR,"outImg",2)->c[0], uintPixel(compRR,"outImg",3)->c[0]};
   uint32_t rvR[4] = {uintPixel(compRev,"outImg",0)->c[0], uintPixel(compRev,"outImg",1)->c[0],
                      uintPixel(compRev,"outImg",2)->c[0], uintPixel(compRev,"outImg",3)->c[0]};
   TASK_CHECK(rrR[0]==0 && rrR[1]==0 && rrR[2]==1 && rrR[3]==1);
   TASK_CHECK(rvR[0]==0 && rvR[1]==1 && rvR[2]==0 && rvR[3]==0);
   TASK_CHECK(!(rrR[0]==rvR[0] && rrR[1]==rvR[1] && rrR[2]==rvR[2] && rrR[3]==rvR[3]));
   // AtomicExchange/CompSwap returns are preserved per lane under both orders.
   for (int i = 0; i < 4; ++i) {
      const auto* a = uintPixel(compRR, "outImg", i);
      const auto* b = uintPixel(baseRR, "outImg", i);
      TASK_CHECK(a && b && a->c[1] == b->c[1] && a->c[2] == b->c[2]);
   }
   return 0;
}

int case_exec_backedge_counterexample()
{
   Compiled off, on;
   TASK_CHECK(off.compile(kBackedgeShader, 0));
   TASK_CHECK(on.compile(kBackedgeShader, kCompact));
   std::string err;
   auto base = bridgeRun(off.output, 2, 2, 1, task_bridge::Schedule::RoundRobinOneOp, {0,1}, &err);
   TASK_CHECK(err.empty());
   auto comp = bridgeRun(on.output, 2, 2, 1, task_bridge::Schedule::RoundRobinOneOp, {0,1}, &err);
   TASK_CHECK(err.empty());
   auto compRev = bridgeRun(on.output, 2, 2, 1, task_bridge::Schedule::LaneBatch, {1,0}, &err);
   TASK_CHECK(err.empty());
   TASK_CHECK(sameFloatPixels(base, comp, "dst"));
   TASK_CHECK(sameFloatPixels(comp, compRev, "dst"));
   // Independent asymmetric expectation from the barrier program:
   // pixel0 R = a[1]/255 = 101/255, G = b[1]/255 = 511/255;
   // pixel1 R = a[0]/255 = 102/255, G = b[0]/255 = 512/255.
   const auto* p0 = floatPixel(comp, "dst", 0);
   const auto* p1 = floatPixel(comp, "dst", 1);
   TASK_CHECK(p0 && p1);
   TASK_CHECK(nearD(p0->c[0], 101.0/255, 1e-6));
   TASK_CHECK(nearD(p0->c[1], 511.0/255, 1e-6));
   TASK_CHECK(nearD(p1->c[0], 102.0/255, 1e-6));
   TASK_CHECK(nearD(p1->c[1], 512.0/255, 1e-6));
   // The rejected naive reuse (both objects at offset 0) must change texels.
   auto bad = bridgeRun(kBadAliasBackedgeGlsl, 2, 2, 1, task_bridge::Schedule::RoundRobinOneOp, {0,1}, &err);
   TASK_CHECK(err.empty());
   const auto* bp0 = floatPixel(bad, "dst", 0);
   const auto* bp1 = floatPixel(bad, "dst", 1);
   TASK_CHECK(bp0 && bp1);
   TASK_CHECK(!nearD(bp0->c[0], p0->c[0], 1e-6));
   TASK_CHECK(!nearD(bp1->c[0], p1->c[0], 1e-6));
   // Concrete wrong values: aliased final words give R = 513/255 (px0) and
   // 512/255 (px1), and R == G because both objects share one word.
   TASK_CHECK(nearD(bp0->c[0], 513.0/255, 1e-6));
   TASK_CHECK(nearD(bp1->c[0], 512.0/255, 1e-6));
   TASK_CHECK(nearD(bp0->c[0], bp0->c[1], 1e-6));
   TASK_CHECK(nearD(bp1->c[0], bp1->c[1], 1e-6));
   return 0;
}

int case_exec_ssbo()
{
   Compiled off, on;
   TASK_CHECK(off.compile(kSsboShader, 0));
   TASK_CHECK(on.compile(kSsboShader, kCompact));
   std::string err;
   auto base = bridgeRun(off.output, 2, 2, 1, task_bridge::Schedule::RoundRobinOneOp, {0,1}, &err);
   TASK_CHECK(err.empty());
   auto comp = bridgeRun(on.output, 2, 2, 1, task_bridge::Schedule::LaneBatch, {1,0}, &err);
   TASK_CHECK(err.empty());
   auto ib = base.buffers.find("data");
   auto ic = comp.buffers.find("data");
   TASK_CHECK(ib != base.buffers.end() && ic != comp.buffers.end());
   TASK_CHECK(ib->second.size() == 2 && ic->second.size() == 2);
   // data[0] = b[1] + 7 = 105 + 7 = 112; data[1] = b[0] + 7 = 106 + 7 = 113.
   TASK_CHECK(ib->second[0] == 112 && ib->second[1] == 113);
   TASK_CHECK(ic->second[0] == 112 && ic->second[1] == 113);
   TASK_CHECK(ib->second == ic->second);
   // The image/SSBO resource declaration survived the rewrite.
   TASK_CHECK(on.output.find("buffer OutBuf") != std::string::npos);
   return 0;
}

// ---------------------------------------------------------------------------
// compat group
// ---------------------------------------------------------------------------

int case_compat_bad_shared_type()
{
   Compiled c;
   bool compiled = c.compile(kBadTypeShader, kCompact);
   TASK_CHECK(!compiled);
   TASK_CHECK(c.sh && !glslopt_get_status(c.sh));
   TASK_CHECK(c.log.find("shared storage compaction") != std::string::npos);
   TASK_CHECK(c.log.find("f") != std::string::npos);
   TASK_CHECK(glslopt_shader_get_shared_count(c.sh) == 0);
   TASK_CHECK(glslopt_shader_get_shared_desc(c.sh, 0) == nullptr);
   TASK_CHECK(glslopt_shader_get_shared_stats(c.sh) == nullptr);
   // Same shader without the switch keeps the ordinary failure-free path
   // behavior for supported code; here the unsupported type only matters with
   // the switch, and the no-switch compiler still accepts the shader.
   Compiled plain;
   TASK_CHECK(plain.compile(kBadTypeShader, 0));
   TASK_CHECK(glslopt_shader_get_shared_count(plain.sh) == 0);
   TASK_CHECK(glslopt_shader_get_shared_stats(plain.sh) == nullptr);
   return 0;
}

int case_compat_unsupported_target_and_stage()
{
   // Metal target with the flag is rejected with an explicit scope diagnostic.
   Compiled metal;
   bool mok = metal.compile(task_shared_shader, kCompact, kGlslTargetMetal);
   TASK_CHECK(!mok);
   TASK_CHECK(metal.sh && !glslopt_get_status(metal.sh));
   TASK_CHECK(metal.log.find("OpenGL") != std::string::npos);
   TASK_CHECK(metal.log.find("430") != std::string::npos || metal.log.find("target") != std::string::npos);
   TASK_CHECK(glslopt_shader_get_shared_count(metal.sh) == 0);
   TASK_CHECK(glslopt_shader_get_shared_stats(metal.sh) == nullptr);
   // Vertex stage on OpenGL is outside the compute-only v1 scope.
   Compiled vert;
   bool vok = vert.compile(kVertexShader, kCompact, kGlslTargetOpenGL, kGlslOptShaderVertex);
   TASK_CHECK(!vok);
   TASK_CHECK(vert.log.find("compute") != std::string::npos);
   TASK_CHECK(glslopt_shader_get_shared_desc(vert.sh, 0) == nullptr);
   // The same vertex shader without the switch compiles normally.
   Compiled vertPlain;
   TASK_CHECK(vertPlain.compile(kVertexShader, 0, kGlslTargetOpenGL, kGlslOptShaderVertex));
   TASK_CHECK(vertPlain.ok);
   return 0;
}

int case_compat_name_conflict_and_recompile()
{
   Compiled c;
   TASK_CHECK(c.compile(kNameConflictShader, kCompact));
   TASK_CHECK(glslopt_shader_get_shared_count(c.sh) == 2);
   const auto* st = glslopt_shader_get_shared_stats(c.sh);
   // Clean three-barrier separation => the two objects share offset 0 and the
   // backing array is two words; the allocator still must dodge the user's
   // own `glslopt_shared_pack_0` name.
   TASK_CHECK(st && st->objectCount == 2 && st->packedWords == 2 && st->cutCount == 3);
   const auto* d0 = glslopt_shader_get_shared_desc(c.sh, 0);
   const auto* d1 = glslopt_shader_get_shared_desc(c.sh, 1);
   TASK_CHECK(d0 && d1);
   TASK_CHECK(std::string(d0->name) == "glslopt_shared_pack_0" && d0->offset == 0);
   TASK_CHECK(std::string(d1->name) == "q" && d1->offset == 0);
   // The generated backing name avoids the user's chosen prefix and the old
   // declarations/names are fully rewritten away.
   TASK_CHECK(c.output.find("glslopt_shared_pack_0") == std::string::npos);
   TASK_CHECK(c.output.find("shared uint glslopt_shared_pack_1[2];") != std::string::npos);
   TASK_CHECK(countToken(c.output, "shared ") == 1);
   // Generated GLSL must compile again with this library.
   Compiled recompiled;
   TASK_CHECK(recompiled.compile(c.output.c_str(), 0));
   TASK_CHECK(recompiled.ok);
   Compiled recompiledCompact;
   TASK_CHECK(recompiledCompact.compile(c.output.c_str(), kCompact));
   TASK_CHECK(recompiledCompact.ok);
   TASK_CHECK(glslopt_shader_get_shared_count(recompiledCompact.sh) == 1);
   return 0;
}

int case_compat_off_path_verbatim()
{
   Compiled c;
   TASK_CHECK(c.compile(task_shared_shader, 0));
   TASK_CHECK(c.ok);
   // No switch: no compaction metadata and the original declarations remain.
   TASK_CHECK(glslopt_shader_get_shared_count(c.sh) == 0);
   TASK_CHECK(glslopt_shader_get_shared_stats(c.sh) == nullptr);
   TASK_CHECK(glslopt_shader_get_shared_desc(c.sh, 0) == nullptr);
   TASK_CHECK(c.output.find("shared uint a[2];") != std::string::npos);
   TASK_CHECK(c.output.find("shared uint b[2];") != std::string::npos);
   TASK_CHECK(countToken(c.output, "shared ") == 2);
   TASK_CHECK(countToken(c.output, "barrier();") == 3);
   TASK_CHECK(c.output.find("glslopt_shared_pack") == std::string::npos);
   int x = 0, y = 0, z = 0;
   glslopt_shader_get_compute_local_size(c.sh, &x, &y, &z);
   TASK_CHECK(x == 2 && y == 1 && z == 1);
   TASK_CHECK(glslopt_shader_get_texture_count(c.sh) == 1);
   return 0;
}

int case_compat_result_lifetime()
{
   glslopt_ctx* ctx = glslopt_initialize(kGlslTargetOpenGL);
   TASK_CHECK(ctx != nullptr);
   glslopt_shader* sh = glslopt_optimize(ctx, kGlslOptShaderCompute, task_shared_shader, kCompact);
   TASK_CHECK(sh && glslopt_get_status(sh));
   TASK_CHECK(glslopt_shader_get_shared_count(sh) == 2);
   const glslopt_shared_stats* st = glslopt_shader_get_shared_stats(sh);
   const glslopt_shared_desc* d0 = glslopt_shader_get_shared_desc(sh, 0);
   const glslopt_shared_desc* d1 = glslopt_shader_get_shared_desc(sh, 1);
   TASK_CHECK(st && d0 && d1);
   TASK_CHECK(st->packedWords == 2 && st->cutCount == 3);
   TASK_CHECK(std::string(d0->name) == "a" && std::string(d1->name) == "b");
   const char* output = glslopt_get_output(sh);
   TASK_CHECK(output && *output);
   // Release the context; the result owns its names/descriptors/stats/output.
   glslopt_cleanup(ctx);
   TASK_CHECK(glslopt_shader_get_shared_count(sh) == 2);
   const glslopt_shared_stats* st2 = glslopt_shader_get_shared_stats(sh);
   const glslopt_shared_desc* d0b = glslopt_shader_get_shared_desc(sh, 0);
   TASK_CHECK(st2 && st2->originalWords == 4 && st2->packedWords == 2);
   TASK_CHECK(d0b && std::string(d0b->name) == "a" && d0b->offset == 0);
   TASK_CHECK(std::string(glslopt_get_output(sh)) == std::string(output));
   glslopt_shader_delete(sh);
   return 0;
}

} // namespace

const struct task_case task_cases[] = {
   {"phases", "linear_sample_layout", case_phases_linear_sample},
   {"phases", "dynamic_index_reuse", case_phases_dynamic_index},
   {"phases", "memory_fence_is_not_cut", case_phases_fence_not_cut},
   {"phases", "uniform_branch_and_loop", case_phases_uniform_branch_loop},
   {"phases", "backedge_occupancy_closure", case_phases_backedge_closure},
   {"phases", "conservative_divergent_barrier", case_phases_conservative_diverge},
   {"execution", "sample_texels_schedules", case_exec_sample_texels},
   {"execution", "atomic_returns_interleaving", case_exec_atomic_returns},
   {"execution", "backedge_counterexample", case_exec_backedge_counterexample},
   {"execution", "ssbo_output_parity", case_exec_ssbo},
   {"compat", "unsupported_shared_type_fails", case_compat_bad_shared_type},
   {"compat", "unsupported_target_and_stage", case_compat_unsupported_target_and_stage},
   {"compat", "name_conflict_and_recompile", case_compat_name_conflict_and_recompile},
   {"compat", "off_path_unchanged", case_compat_off_path_verbatim},
   {"compat", "owned_result_lifetime", case_compat_result_lifetime},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
