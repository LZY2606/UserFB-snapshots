// End-to-end shared-compaction example.
//
// Compiles task_support/sample.h's compute shader with the real compaction
// pass, executes the generated GLSL through the minimal cooperative bridge,
// and writes the resulting 2x1 float RGBA image as:
//
//   SHARED_EXAMPLE 2 1
//   <8 finite numbers in pixel RGBA order>
//
// It also runs the unmodified shader and fails (non-zero exit) if the compacted
// result differs from the baseline.
#include "glsl_optimizer.h"
#include "shared_compaction.h"
#include "task_support/sample.h"
#include "task_tests/exec_bridge.h"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>

using namespace task_bridge;

int
main(int argc, char** argv)
{
   if (argc != 2) {
      std::cerr << "usage: shared_example OUTPUT\n";
      return 2;
   }

   glslopt_ctx* ctx = glslopt_initialize(kGlslTargetOpenGL);
   std::string baseline;
   std::string compacted;
   try {
      baseline = compile(ctx, task_shared_shader, 0);
      compacted = compile(ctx, task_shared_shader, kGlslOptionCompactShared);
   } catch (const std::string& e) {
      std::cerr << "shared_example compile failure: " << e << '\n';
      glslopt_cleanup(ctx);
      return 3;
   }

   // Real compression happened on the production-generated source.
   if (compacted.find("glslopt_shared_backing") == std::string::npos ||
       compacted.find("shared uint a[") != std::string::npos) {
      std::cerr << "shared_example: generated source was not compacted\n";
      glslopt_cleanup(ctx);
      return 4;
   }

   RunResult baseResult = interpret(baseline, 2, 2);
   RunResult compactResult = interpret(compacted, 2, 2);
   glslopt_cleanup(ctx);

   if (!same_image(baseResult, compactResult)) {
      std::cerr << "shared_example: compacted execution changed the image\n";
      return 5;
   }
   for (unsigned px = 0; px < 2; ++px)
      for (unsigned k = 0; k < 4; ++k)
         if (!std::isfinite(compactResult.image[px][k])) {
            std::cerr << "shared_example: non-finite texel\n";
            return 6;
         }

   std::ofstream out(argv[1]);
   if (!out) {
      std::cerr << "shared_example: cannot open output " << argv[1] << '\n';
      return 7;
   }
   out << "SHARED_EXAMPLE 2 1\n";
   for (unsigned px = 0; px < 2; ++px) {
      for (unsigned k = 0; k < 4; ++k) {
         if (k) out << ' ';
         // General float formatting keeps every component finite and exact
         // enough for the fixed-value check.
         out << compactResult.image[px][k];
      }
      out << '\n';
   }
   if (!out) {
      std::cerr << "shared_example: write failed\n";
      return 8;
   }
   std::cout << "SHARED_EXAMPLE_OK pixels=2\n";
   return 0;
}
