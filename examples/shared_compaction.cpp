// Example for optional shared-storage compaction.
//
// Usage: shared_example OUTPUT
//
// Compiles the small compute shader from task_support/sample.h with the real
// production optimizer (kGlslOptionCompactShared), executes both the original
// and the compacted generated GLSL with the minimal multi-invocation bridge
// from task_tests/exec_bridge.h, verifies the 2x1 RGBA result is identical,
// and writes OUTPUT in the task contract format:
//
//   SHARED_EXAMPLE 2 1
//   <8 finite RGBA floats for the two pixels, pixel order>
//
// Exits non-zero if compilation, execution, parity or finiteness fails.
#include "glsl_optimizer.h"
#include "shared_compaction.h"
#include "task_support/sample.h"
#include "task_tests/exec_bridge.h"

#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

namespace {

bool runShader(const char* source, unsigned options, task_bridge::BridgeOutput& out, std::string& err)
{
   glslopt_ctx* ctx = glslopt_initialize(kGlslTargetOpenGL);
   if (!ctx) { err = "glslopt_initialize failed"; return false; }
   glslopt_shader* sh = glslopt_optimize(ctx, kGlslOptShaderCompute, source, options);
   if (!sh || !glslopt_get_status(sh)) {
      err = sh ? glslopt_get_log(sh) : "glslopt_optimize returned null";
      if (sh) glslopt_shader_delete(sh);
      glslopt_cleanup(ctx);
      return false;
   }
   const char* generated = glslopt_get_output(sh);
   if (!generated || !*generated) {
      err = "empty optimized output";
      glslopt_shader_delete(sh);
      glslopt_cleanup(ctx);
      return false;
   }
   std::string glsl = generated;

   task_bridge::BridgeRunOptions opt;
   opt.lanes = 2;
   opt.imageWidth = 2;
   opt.imageHeight = 1;
   opt.schedule = task_bridge::Schedule::RoundRobinOneOp;
   opt.order = {0, 1};
   out = task_bridge::runGlslBridge(glsl, opt, &err);

   // Capture the compaction catalog before tearing the result down.
   int count = glslopt_shader_get_shared_count(sh);
   const glslopt_shared_stats* stats = glslopt_shader_get_shared_stats(sh);
   std::cout << "SHARED_EXAMPLE_COMPILE options=" << options
             << " shared_objects=" << count
             << " original_words=" << (stats ? stats->originalWords : -1)
             << " packed_words=" << (stats ? stats->packedWords : -1)
             << " cuts=" << (stats ? stats->cutCount : -1) << "\n";

   glslopt_shader_delete(sh);
   glslopt_cleanup(ctx);
   return err.empty();
}

} // namespace

int main(int argc, char** argv)
{
   if (argc != 2) {
      std::cerr << "usage: shared_example OUTPUT\n";
      return 2;
   }
   const std::string outPath = argv[1];

   task_bridge::BridgeOutput original, compacted;
   std::string err;
   if (!runShader(task_shared_shader, 0, original, err)) {
      std::cerr << "SHARED_EXAMPLE_ORIGINAL_FAILED: " << err << "\n";
      return 1;
   }
   if (!runShader(task_shared_shader, kGlslOptionCompactShared, compacted, err)) {
      std::cerr << "SHARED_EXAMPLE_COMPACT_FAILED: " << err << "\n";
      return 1;
   }

   auto po = original.floatImages.find("dst");
   auto pc = compacted.floatImages.find("dst");
   if (po == original.floatImages.end() || pc == compacted.floatImages.end() ||
       po->second.size() != 2 || pc->second.size() != 2) {
      std::cerr << "SHARED_EXAMPLE_IMAGE_MISSING\n";
      return 1;
   }

   std::vector<double> values;
   for (int px = 0; px < 2; ++px) {
      for (int c = 0; c < 4; ++c) {
         double a = po->second[px].c[c];
         double b = pc->second[px].c[c];
         if (!std::isfinite(a) || !std::isfinite(b) || std::fabs(a - b) > 1e-12) {
            std::cerr << "SHARED_EXAMPLE_PARITY_FAILED pixel=" << px << " component=" << c
                      << " original=" << a << " compacted=" << b << "\n";
            return 1;
         }
         values.push_back(b);
      }
   }
   if (values.size() != 8) {
      std::cerr << "SHARED_EXAMPLE_COMPONENT_COUNT\n";
      return 1;
   }
   for (double v : values) {
      if (!std::isfinite(v)) {
         std::cerr << "SHARED_EXAMPLE_NONFINITE\n";
         return 1;
      }
   }

   std::ofstream f(outPath, std::ios::trunc);
   if (!f) {
      std::cerr << "SHARED_EXAMPLE_CANNOT_WRITE " << outPath << "\n";
      return 1;
   }
   f << "SHARED_EXAMPLE 2 1\n";
   f << std::setprecision(17);
   for (int i = 0; i < 8; ++i)
      f << values[i] << (i == 7 ? '\n' : ' ');
   f.close();
   if (!f) {
      std::cerr << "SHARED_EXAMPLE_WRITE_FAILED\n";
      return 1;
   }
   std::cout << "SHARED_EXAMPLE_OK wrote " << outPath << " pixels=2 components=8\n";
   return 0;
}
