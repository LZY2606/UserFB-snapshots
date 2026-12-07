// Shared-memory compaction for compute shaders.
//
// When enabled, every one-dimensional fixed-length `shared uint name[N]`
// variable is rewritten onto a single shared backing array.  Reuse of backing
// words is decided from a phase graph cut at proven workgroup-uniform
// execution barriers, not from source line ranges or per-lane liveness.
//
// First version scope: OpenGL GLSL 430 compute only.  Everything outside the
// scope fails explicitly while the option is enabled; with the option off
// the normal pipeline is untouched.
#pragma once
#ifndef GLSL_SHARED_COMPACTION_H
#define GLSL_SHARED_COMPACTION_H

#include "glsl_optimizer.h"
#include <string>
#include <vector>

// Forward declaration keeps this public header independent of the private
// NIR include paths; the implementation includes the full definition.
typedef struct nir_shader nir_shader;

// Option bit consumed by glslopt_optimize().  Declared in glsl_optimizer.h;
// the include is retained here so production code including this header sees
// the full API surface regardless of include order.
static_assert((int)kGlslOptionCompactShared == (1 << 1),
              "shared compaction option bit mismatch");

// Owned result of a successful compaction.  The layout object outlives the
// optimizer context: it is owned by the glslopt_shader result and stays valid
// until glslopt_shader_delete().
struct glslopt_shared_result {
   glslopt_shared_result();
   ~glslopt_shared_result();

   bool enabled = false;          // the option was on and analysis ran
   bool active = false;           // at least one shared object was packed
   std::vector<std::string> ownedNames; // result-owned name storage
   std::vector<glslopt_shared_desc> descs;
   glslopt_shared_stats stats = {};
   // Name of the generated backing array (empty when no object was packed).
   std::string backingName;
};

// Run the full analysis + layout + rewrite on a structured, post-inline
// production NIR shader.  Returns nullptr on success and a diagnostic string
// describing the unsupported construct on failure.
//
// target/version/es describe the output target; the first version only
// accepts desktop OpenGL compute shaders of GLSL 430 or newer.
const char* glslopt_compact_shared(nir_shader* nir, glslopt_target target, unsigned glsl_version, bool es,
                                   glslopt_shared_result* out_result);

// Query entry points implemented in glsl_optimizer.cpp; declared here so the
// production header is the single place describing the owned-result contract.
int glslopt_shader_get_shared_count(glslopt_shader* shader);
const glslopt_shared_desc* glslopt_shader_get_shared_desc(glslopt_shader* shader, int index);
const glslopt_shared_stats* glslopt_shader_get_shared_stats(glslopt_shader* shader);

#endif // GLSL_SHARED_COMPACTION_H
