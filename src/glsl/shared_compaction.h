// Shared-memory compaction pass.
//
// When kGlslOptionCompactShared is enabled, the one-dimensional fixed-size
// `shared uint name[N]` variables of a GLSL 430 compute shader are merged into
// a single backing array. Whether two objects may share storage is decided on
// the production NIR (after inlining, while the structured CFG is still
// intact): only execution barriers that provably rendezvous the whole
// workgroup and carry shared-memory AcquireRelease semantics are cuts, and
// object lifetimes are reachability closures over the resulting phase graph,
// including loop back edges. See task_support/contract.md.
#pragma once

#include "glsl_optimizer.h"
#include <string>
#include <vector>

struct nir_shader;

// One original shared object, where its words were placed in the backing array.
struct glslopt_shared_object {
   std::string name;
   int words = 0;
   int offset = 0;
};

// Owned outcome of a compaction run. glslopt_shader copies the data into its
// own ralloc-owned storage, so this structure itself is only live during the
// optimize call.
struct glslopt_shared_compaction {
   bool ran = false; // the option was enabled and the target/stage was accepted
   std::vector<glslopt_shared_object> objects; // original names, byte-sorted
   glslopt_shared_stats stats = {};
   std::string backing_name;
};

// Run analysis, layout and rewriting on the inlined, structured, SSA-form
// production NIR. Returns false (with `error` filled) on any unsupported
// shared type or address use; the NIR is left untouched in that case.
bool glslopt_compact_shared(nir_shader* nir, glslopt_shared_compaction& out,
                             std::string& error);
