// Shared-memory storage compaction for the glsl-optimizer production pipeline.
//
// The v1 scope is deliberately narrow: OpenGL target, GLSL 430 compute shaders,
// and one-dimensional fixed-length `shared uint name[N]` arrays. The pass
// analyzes the real post-inlining, pre-final-SSA NIR CFG (workgroup-uniform
// execution barriers are the only cuts), builds the contract phase graph with
// reachability closures including loop back-edges, runs length-descending /
// name-ascending lowest-offset first-fit placement, and rewrites every shared
// address (loads, stores, atomics, copies and dynamic indices) onto one owned
// backing array.
//
// This header is the production boundary between glsl_optimizer.cpp and
// shared_compaction.cpp. It intentionally does not expose NIR types to
// consumers of the public glsl_optimizer.h API.
#pragma once
#ifndef GLSLOPT_SHARED_COMPACTION_H
#define GLSLOPT_SHARED_COMPACTION_H

#include "glsl_optimizer.h"

#include <string>
#include <vector>

struct nir_shader;

namespace glslopt_shared {

struct object_info {
   std::string name; // original declaration name
   int words = 0;     // length in 32-bit uint words (alignment 1)
   int offset = 0;    // assigned word offset inside the backing array
};

struct report {
   bool ok = false;
   // Set (with ok == false) for every unsupported target/type/usage or
   // overflow condition; the NIR is left untouched in that case.
   std::string error;
   // All recognized original objects, sorted by original name byte order.
   std::vector<object_info> objects;
   glslopt_shared_stats stats{};
};

// Runs analysis, layout and the NIR address rewrite. Returns false and fills
// out.error when the shader is outside the supported scope; no mutation is
// performed on failure. On success `nir` is rewritten in place and out is
// populated.
bool compact_shared_storage(nir_shader* nir,
                           glslopt_target target,
                           glslopt_shader_type stage,
                           int glsl_version,
                           bool glsl_es,
                           bool had_version,
                           report& out);

} // namespace glslopt_shared

#endif // GLSLOPT_SHARED_COMPACTION_H
