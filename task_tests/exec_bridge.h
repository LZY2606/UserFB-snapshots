// Minimal multi-invocation execution bridge for the generated GLSL.
//
// This is verification-only code, not a product feature. It parses the small
// GLSL subset the optimizer emits for the task samples (scalar uint/int/float
// arithmetic, one shared uint array, one SSBO, one 2D image, atomics,
// barriers and uniform loops/branches) and interprets it with one virtual
// invocation per workgroup lane. Lanes are scheduled statement by statement
// in a rotating order; barrier() is a real rendezvous that parks every lane
// until the whole workgroup arrives, so a wrong reuse across a missing cut
// produces different results under the rotated schedules.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace exec_bridge {

struct UniformValue {
   std::string name;
   uint32_t value = 0;
};

struct Config {
   unsigned localSize = 1;
   unsigned imageWidth = 0;
   unsigned imageHeight = 0;
   std::vector<UniformValue> uniforms;
   std::vector<uint32_t> ssboInit; // empty when the shader has no SSBO
};

struct Pixel {
   float x = 0, y = 0, z = 0, w = 0;
   bool operator==(const Pixel& o) const
   {
      return x == o.x && y == o.y && z == o.z && w == o.w;
   }
};

struct Result {
   bool ok = false;
   std::string error;
   std::vector<Pixel> image; // imageWidth * imageHeight, row-major
   std::vector<uint32_t> ssbo;
};

// Interpret `glsl` for one workgroup. Returns ok=false with an error when the
// source uses syntax outside the supported subset.
Result run(const std::string& glsl, const Config& config);

} // namespace exec_bridge
