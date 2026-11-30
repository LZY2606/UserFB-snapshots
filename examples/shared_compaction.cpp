// End-to-end example of kGlslOptionCompactShared: compile the small compute
// Shader from task_support/sample.h with real compaction, execute the
// generated GLSL with the verification multi-invocation bridge, check the
// result against the uncompacted shader, and write the 2x1 finite float RGBA
// texture as plain text.
#include "glsl_optimizer.h"
#include "task_support/sample.h"
#include "task_tests/exec_bridge.h"

#include <cmath>
#include <cstdio>
#include <string>

int main(int argc, char** argv)
{
   if (argc != 2) {
      std::fprintf(stderr, "usage: shared_example OUTPUT\n");
      return 2;
   }

   glslopt_ctx* ctx = glslopt_initialize(kGlslTargetOpenGL);
   glslopt_shader* base = glslopt_optimize(ctx, kGlslOptShaderCompute,
                                           task_shared_shader, 0);
   glslopt_shader* compact = glslopt_optimize(ctx, kGlslOptShaderCompute,
                                              task_shared_shader,
                                              kGlslOptionCompactShared);
   if (!glslopt_get_status(base) || !glslopt_get_status(compact)) {
      std::fprintf(stderr, "shared_example: compilation failed: %s\n",
                   glslopt_get_log(compact));
      glslopt_cleanup(ctx);
      return 3;
   }

   // The point of the option: one compacted backing array instead of two.
   const glslopt_shared_stats* st = glslopt_shader_get_shared_stats(compact);
   if (!st || st->packedWords != 2 || st->objectCount != 2) {
      std::fprintf(stderr, "shared_example: unexpected compaction stats\n");
      glslopt_cleanup(ctx);
      return 4;
   }

   exec_bridge::Config cfg;
   cfg.localSize = 2;
   cfg.imageWidth = 2;
   cfg.imageHeight = 1;
   exec_bridge::Result rb = exec_bridge::run(glslopt_get_output(base), cfg);
   exec_bridge::Result rc = exec_bridge::run(glslopt_get_output(compact), cfg);
   if (!rb.ok || !rc.ok) {
      std::fprintf(stderr, "shared_example: execution bridge error: %s / %s\n",
                   rb.error.c_str(), rc.error.c_str());
      glslopt_cleanup(ctx);
      return 5;
   }
   if (rb.image != rc.image) {
      std::fprintf(stderr, "shared_example: compacted shader changed the image\n");
      glslopt_cleanup(ctx);
      return 6;
   }
   for (const auto& px : rc.image)
      if (!std::isfinite(px.x) || !std::isfinite(px.y) ||
          !std::isfinite(px.z) || !std::isfinite(px.w)) {
         std::fprintf(stderr, "shared_example: non-finite texel\n");
         glslopt_cleanup(ctx);
         return 7;
      }

   FILE* f = std::fopen(argv[1], "w");
   if (!f) {
      std::fprintf(stderr, "shared_example: cannot open %s\n", argv[1]);
      glslopt_cleanup(ctx);
      return 8;
   }
   std::fprintf(f, "SHARED_EXAMPLE 2 1\n");
   for (const auto& px : rc.image)
      std::fprintf(f, "%.9g %.9g %.9g %.9g\n", px.x, px.y, px.z, px.w);
   std::fclose(f);

   glslopt_shader_delete(base);
   glslopt_shader_delete(compact);
   glslopt_cleanup(ctx);
   return 0;
}
