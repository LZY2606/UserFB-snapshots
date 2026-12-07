// Shared-memory compaction: phase analysis on production NIR and rewrite of
// one-dimensional fixed-length shared uint arrays onto a single backing
// array.  See task_support/contract.md for the semantic contract.
//
// Pipeline (all on the post-glslopt_lower_nir structured NIR, before the
// generic optimizer and before leaving SSA):
//
//   1. scope/type validation of every shared variable and shared access.
//   2. SSA normalization of function temporaries so phi-based analysis sees
//      real loop-carried values.  User barriers and shared accesses are never
//      deleted or rewritten before analysis.
//   3. workgroup-uniformity analysis (constants, default uniforms,
//      WorkGroupID/NumWorkGroups, pure scalar/vector ALU, phis and
//      loop-carried values; LocalInvocationID etc. are divergent).
//   4. barrier cuts: only execution barriers of workgroup scope with shared
//      AcquireRelease memory semantics on a proven uniform control flow.
//   5. instruction-level CFG cut at each valid barrier; phases are the
//      undirected connected components of the remaining graph.
//   6. per-object occupancy: access phases plus every phase on a directed
//      reachable path between any two access phases (non-empty self loops
//      included), so back edges widen occupancy.
//   7. interference from intersecting occupancies; first-fit lowest offset in
//      words-descending / name-ascending order.
//   8. NIR rewrite: one shared uint backing array, every original shared deref
//      becomes backing[offset + original index], atomics included; original
//      shared declarations are removed.

#include "shared_compaction.h"

#include "compiler/nir/nir_builder.h"
#include "compiler/nir/nir_deref.h"
#include "compiler/glsl_types.h"
#include "compiler/shader_enums.h"
#include "util/ralloc.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {

// ---------------------------------------------------------------------------
// small graph helpers
// ---------------------------------------------------------------------------

struct Bits {
   std::vector<uint64_t> w;
   Bits() = default;
   explicit Bits(unsigned n) : w((n + 63u) / 64u, 0) {}
   void set(unsigned i) { w[i >> 6] |= 1ull << (i & 63); }
   bool get(unsigned i) const { return (w[i >> 6] >> (i & 63)) & 1ull; }
   bool intersects(const Bits& o) const
   {
      unsigned n = (unsigned)std::min(w.size(), o.w.size());
      for (unsigned i = 0; i < n; ++i)
         if (w[i] & o.w[i]) return true;
      return false;
   }
};

// ---------------------------------------------------------------------------
// shared object catalog
// ---------------------------------------------------------------------------

struct SharedObject {
   nir_variable* var;
   std::string name;
   int words = 0;
   int offset = 0;
   Bits occupancy;      // phase indices
   std::set<unsigned> accessPhases;
};

struct Analysis {
   nir_shader* nir = nullptr;
   nir_function_impl* impl = nullptr;
   std::vector<SharedObject> objects;
   std::map<nir_variable*, unsigned> objectIndex;

   // instruction-level CFG
   std::vector<nir_instr*> nodes;             // index -> instruction
   std::map<nir_instr*, unsigned> nodeIndex;  // instruction -> index
   std::vector<std::vector<unsigned>> succ;   // directed successors
   std::vector<std::vector<unsigned>> pred;

   // cuts and phases
   std::vector<unsigned> cutNodes;            // node indices of valid barriers
   std::vector<int> nodePhase;                // phase id per node, -1 on cut nodes
   unsigned phaseCount = 0;

   // uniformity per SSA def index
   std::vector<unsigned char> uniformDef;
};

// ---------------------------------------------------------------------------
// scope validation
// ---------------------------------------------------------------------------

bool
supported_shared_type(const glsl_type* t)
{
   // Exactly one dimension, fixed positive length, scalar uint elements.
   if (!glsl_type_is_array(t) || glsl_type_is_unsized_array(t))
      return false;
   if (glsl_type_is_array(glsl_get_array_element(t)))
      return false;
   const glsl_type* e = glsl_get_array_element(t);
   if (glsl_get_base_type(e) != GLSL_TYPE_UINT || !glsl_type_is_scalar(e))
      return false;
   return glsl_get_length(t) > 0;
}

// Validates the shape of one shared-memory dereference.  Variable-level
// derefs are intermediate nodes (&name); actual accesses carry exactly one
// array deref of a scalar element so they become backing[offset + index].
const char*
validate_shared_deref(nir_deref_instr* d)
{
   unsigned arrayDims = 0;
   for (nir_deref_instr* p = d; p; p = nir_deref_instr_parent(p)) {
      switch (p->deref_type) {
      case nir_deref_type_var:
         if (!supported_shared_type(p->var->type))
            return "unsupported shared variable dereference";
         break;
      case nir_deref_type_array:
         ++arrayDims;
         break;
      default:
         return "unsupported shared memory address use (struct, cast or wildcard dereference)";
      }
   }
   if (arrayDims == 0) {
      // Intermediate &name node; legal only while it still names the array.
      return glsl_type_is_array(d->type) ? nullptr :
             "unsupported shared memory address use (scalar shared variable)";
   }
   if (arrayDims != 1)
      return "unsupported shared memory address use (only one array index level is supported)";
   return nullptr;
}

// Fails when a shared variable or a shared-memory access is outside the first
// version scope.  Function-temp variables with the same source name never
// enter the catalog because matching is by nir_variable identity.
const char*
validate_shared(Analysis& a, bool compute, unsigned version, bool es)
{
   if (!compute)
      return "shared compaction is only supported for compute shaders";
   if (es)
      return "shared compaction is only supported for desktop OpenGL GLSL 430 or newer";
   if (version < 430)
      return "shared compaction requires desktop GLSL 430 or newer";

   nir_foreach_variable_in_shader(v, a.nir) {
      if (v->data.mode == nir_var_mem_shared && !supported_shared_type(v->type))
         return "shared compaction only supports one-dimensional fixed-length shared uint arrays; "
                "other shared variable types, runtime sizes or multi-dimensional arrays are rejected";
   }

   nir_foreach_block(block, a.impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type == nir_instr_type_deref) {
            nir_deref_instr* d = nir_instr_as_deref(instr);
            if (nir_deref_mode_is(d, nir_var_mem_shared))
               if (const char* e = validate_shared_deref(d))
                  return e;
            continue;
         }
         if (instr->type != nir_instr_type_intrinsic)
            continue;
         nir_intrinsic_instr* in = nir_instr_as_intrinsic(instr);
         switch (in->intrinsic) {
         case nir_intrinsic_load_deref:
         case nir_intrinsic_store_deref:
         case nir_intrinsic_copy_deref:
         case nir_intrinsic_deref_atomic:
         case nir_intrinsic_deref_atomic_swap:
         case nir_intrinsic_memcpy_deref: {
            unsigned num_srcs = nir_intrinsic_infos[in->intrinsic].num_srcs;
            for (unsigned i = 0; i < num_srcs; ++i) {
               if (nir_def_instr(in->src[i].ssa)->type != nir_instr_type_deref)
                  continue;
               nir_deref_instr* d = nir_src_as_deref(in->src[i]);
               if (!nir_deref_mode_is(d, nir_var_mem_shared))
                  continue;
               if (in->intrinsic == nir_intrinsic_memcpy_deref)
                  return "shared compaction does not support memory-copy intrinsics on shared memory";
               if (const char* e = validate_shared_deref(d))
                  return e;
               // An actual memory access must name a scalar element, i.e.
               // carry exactly the one array index of the original object.
               if (!glsl_type_is_scalar(d->type))
                  return "unsupported shared memory access: aggregate shared addresses are not supported";
               if ((in->intrinsic == nir_intrinsic_deref_atomic ||
                    in->intrinsic == nir_intrinsic_deref_atomic_swap) &&
                   (glsl_get_base_type(d->type) != GLSL_TYPE_UINT || !glsl_type_is_scalar(d->type)))
                  return "shared atomics are only supported on scalar uint elements";
            }
            break;
         }
         default:
            break;
         }
      }
   }
   return nullptr;
}

// ---------------------------------------------------------------------------
// SSA normalization for analysis (barriers/shared accesses stay untouched)
// ---------------------------------------------------------------------------

void
normalize_for_analysis(nir_shader* nir)
{
   // Barriers and shared accesses are side effects and survive DCE.
   NIR_PASS(_, nir, nir_opt_dce);
   NIR_PASS(_, nir, nir_lower_vars_to_ssa);
   NIR_PASS(_, nir, nir_opt_dce);
   nir_index_ssa_defs(nir_shader_get_entrypoint(nir));
}

// ---------------------------------------------------------------------------
// workgroup uniformity
// ---------------------------------------------------------------------------

// Pure scalar/vector operations that propagate uniformity from all operands.
// Deliberately conservative: anything not listed (texture/image/SSBO/shared
// reads, atomics, subgroup shuffles, derivatives) stays divergent.
bool
pure_uniform_alu(nir_op op)
{
   switch (op) {
   case nir_op_mov:
   case nir_op_vec2: case nir_op_vec3: case nir_op_vec4:
   case nir_op_iadd: case nir_op_isub: case nir_op_imul:
   case nir_op_iabs: case nir_op_ineg:
   case nir_op_idiv: case nir_op_udiv: case nir_op_umod: case nir_op_irem:
   case nir_op_ishl: case nir_op_ishr: case nir_op_ushr:
   case nir_op_iand: case nir_op_ior: case nir_op_ixor: case nir_op_inot:
   case nir_op_b2i32: case nir_op_b2b32: case nir_op_b2b1:
   case nir_op_i2i32: case nir_op_u2u32:
   case nir_op_f2i32: case nir_op_f2u32: case nir_op_i2f32: case nir_op_u2f32:
   case nir_op_f2f32: case nir_op_fneg: case nir_op_fabs: case nir_op_fadd:
   case nir_op_fsub: case nir_op_fmul: case nir_op_fdiv: case nir_op_fsat:
   case nir_op_ieq: case nir_op_ine: case nir_op_ilt: case nir_op_ige:
   case nir_op_ult: case nir_op_uge:
   case nir_op_feq: case nir_op_fneu: case nir_op_flt: case nir_op_fge:
   case nir_op_bcsel:
   case nir_op_ball_iequal2: case nir_op_bany_inequal2:
   case nir_op_b32all_fequal2: case nir_op_b32all_iequal2:
   case nir_op_b32any_inequal2:
   case nir_op_imin: case nir_op_imax: case nir_op_umin: case nir_op_umax:
   case nir_op_fmin: case nir_op_fmax:
      return true;
   default:
      return false;
   }
}

bool
uniform_intrinsic(nir_intrinsic_op op)
{
   switch (op) {
   // Workgroup-scoped builtins are identical for every invocation of the
   // workgroup; default uniform loads are per-draw constants.
   case nir_intrinsic_load_workgroup_id:
   case nir_intrinsic_load_num_workgroups:
   case nir_intrinsic_load_constant:
   case nir_intrinsic_load_uniform:
      return true;
   default:
      return false;
   }
}

// If `block` is the header block of a loop, return that loop; otherwise NULL.
nir_loop*
loop_header_of(nir_block* block)
{
   for (nir_cf_node* n = block->cf_node.parent; n; n = n->parent) {
      if (n->type != nir_cf_node_loop)
         continue;
      nir_loop* loop = nir_cf_node_as_loop(n);
      if (nir_loop_first_block(loop) == block)
         return loop;
   }
   return nullptr;
}

bool
block_inside_loop(nir_block* block, nir_loop* loop)
{
   for (nir_cf_node* n = &block->cf_node; n; n = n->parent)
      if (n == &loop->cf_node)
         return true;
   return false;
}

// One fixpoint sweep under the current (partially repaired) classification.
// Loop-header phis bootstrap from their pre-loop sources only.
static void
uniformity_fixpoint(Analysis& a)
{
   nir_function_impl* impl = a.impl;
   std::vector<unsigned char>& u = a.uniformDef;
   bool changed = true;
   for (unsigned pass = 0; changed && pass < 1024; ++pass) {
      changed = false;
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            bool value = false;
            if (instr->type == nir_instr_type_alu) {
               nir_alu_instr* alu = nir_instr_as_alu(instr);
               if (pure_uniform_alu(alu->op)) {
                  value = true;
                  for (unsigned i = 0; i < nir_op_infos[alu->op].num_inputs; ++i) {
                     if (!u[alu->src[i].src.ssa->index]) { value = false; break; }
                  }
               }
            } else if (instr->type == nir_instr_type_intrinsic) {
               nir_intrinsic_instr* in = nir_instr_as_intrinsic(instr);
               if (in->intrinsic == nir_intrinsic_load_deref) {
                  nir_deref_instr* d = nir_src_as_deref(in->src[0]);
                  nir_variable* v = nir_deref_instr_get_variable(d);
                  value = v && v->data.mode == nir_var_uniform;
                  if (value) {
                     for (nir_deref_instr* p = d; p && p->deref_type != nir_deref_type_var;
                          p = nir_deref_instr_parent(p)) {
                        if (p->deref_type == nir_deref_type_array &&
                            !(nir_src_is_const(p->arr.index) || u[p->arr.index.ssa->index])) {
                           value = false;
                           break;
                        }
                     }
                  }
               } else if (in->intrinsic == nir_intrinsic_load_ubo) {
                  value = true;
                  unsigned num_srcs = nir_intrinsic_infos[in->intrinsic].num_srcs;
                  for (unsigned i = 0; i < num_srcs; ++i)
                     if (!u[in->src[i].ssa->index]) { value = false; break; }
               } else {
                  value = uniform_intrinsic(in->intrinsic);
               }
            } else if (instr->type == nir_instr_type_phi) {
               nir_phi_instr* phi = nir_instr_as_phi(instr);
               value = true;
               // A loop-header phi's back-edge source references the phi
               // itself transitively; bootstrap from pre-loop sources.
               nir_loop* headerLoop = loop_header_of(instr->block);
               nir_foreach_phi_src(ps, phi) {
                  if (headerLoop && block_inside_loop(ps->pred, headerLoop))
                     continue;
                  if (!u[ps->src.ssa->index]) { value = false; break; }
               }
            } else if (instr->type == nir_instr_type_load_const ||
                       instr->type == nir_instr_type_undef) {
               value = true;
            }
            nir_def* d = nir_instr_def(instr);
            if (d && value && !u[d->index]) {
               u[d->index] = 1;
               changed = true;
            }
         }
      }
   }
}

// Fixpoint over SSA defs, including phi selection and loop-carried values.
// Loads of shared/SSBO/image memory, atomic results and invocation-local
// builtins are divergent even when their address is uniform.
void
analyze_uniformity(Analysis& a)
{
   nir_function_impl* impl = a.impl;
   a.uniformDef.assign(impl->ssa_alloc, 0);

   // The bootstrap rule can only be accepted once every back-edge source of
   // a supposedly uniform loop-header phi is itself uniform; demote bad phis
   // and re-converge until the classification is stable.
   for (unsigned repair = 0; repair < 1024; ++repair) {
      uniformity_fixpoint(a);
      bool demoted = false;
      nir_foreach_block(block, impl) {
         nir_loop* headerLoop = loop_header_of(block);
         if (!headerLoop)
            continue;
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_phi)
               continue;
            nir_phi_instr* phi = nir_instr_as_phi(instr);
            if (!a.uniformDef[phi->def.index])
               continue;
            nir_foreach_phi_src(ps, phi) {
               if (block_inside_loop(ps->pred, headerLoop) && !a.uniformDef[ps->src.ssa->index]) {
                  a.uniformDef[phi->def.index] = 0;
                  demoted = true;
                  break;
               }
            }
         }
      }
      if (!demoted)
         break;
   }
}

bool
condition_uniform(nir_src& cond, const Analysis& a)
{
   return a.uniformDef[cond.ssa->index] != 0;
}


// ---------------------------------------------------------------------------
// instruction-level CFG construction
// ---------------------------------------------------------------------------

void
build_graph(Analysis& a)
{
   nir_function_impl* impl = a.impl;
   nir_index_blocks(impl);
   // end_block is not a real block: its index equals num_blocks.
   unsigned nb = impl->num_blocks;
   std::vector<unsigned> firstInBlock(nb, 0xffffffffu);
   std::vector<unsigned> lastInBlock(nb, 0xffffffffu);
   a.nodes.clear();
   a.nodeIndex.clear();

   nir_foreach_block(block, impl) {
      unsigned first = (unsigned)a.nodes.size();
      nir_foreach_instr(instr, block) {
         unsigned idx = (unsigned)a.nodes.size();
         a.nodeIndex[instr] = idx;
         a.nodes.push_back(instr);
      }
      if (a.nodes.size() > first) {
         firstInBlock[block->index] = first;
         lastInBlock[block->index] = (unsigned)a.nodes.size() - 1;
      }
   }
   unsigned n = (unsigned)a.nodes.size();
   a.succ.assign(n, {});
   a.pred.assign(n, {});
   auto link = [&](unsigned f, unsigned t) {
      a.succ[f].push_back(t);
      a.pred[t].push_back(f);
   };

   // Straight-line instruction chains inside each (non-empty) block.
   nir_foreach_block(block, impl) {
      unsigned f = firstInBlock[block->index];
      if (f == 0xffffffffu) continue;
      for (unsigned i = f; i < lastInBlock[block->index]; ++i)
         link(i, i + 1);
   }

   // Block CFG edges.  Empty blocks carry no instructions (and therefore no
   // barriers or shared accesses); bypass them so the instruction graph
   // stays connected.  The end_block has no instructions and terminates a
   // path, so edges into it are dropped.
   std::function<std::vector<nir_block*>(nir_block*)> endpoints =
      [&](nir_block* b) -> std::vector<nir_block*> {
      std::vector<nir_block*> out;
      for (unsigned i = 0; i < 2; ++i) {
         nir_block* nb = b->successors[i];
         if (!nb || nb == impl->end_block) continue;
         if (firstInBlock[nb->index] != 0xffffffffu)
            out.push_back(nb);
         else {
            auto deeper = endpoints(nb);
            out.insert(out.end(), deeper.begin(), deeper.end());
         }
      }
      return out;
   };

   nir_foreach_block(block, impl) {
      unsigned l = lastInBlock[block->index];
      if (l == 0xffffffffu) continue;
      for (nir_block* s : endpoints(block))
         link(l, firstInBlock[s->index]);
   }
}

// ---------------------------------------------------------------------------
// barrier cut detection on uniform control flow
// ---------------------------------------------------------------------------

// Every if condition in a CF subtree must be uniform; this covers divergent
// loop header conditions and divergent break/continue/return branches, since
// lowered returns and loop terminators appear as real if nodes.
bool
subtree_conditions_uniform(nir_cf_node* node, const Analysis& a)
{
   switch (node->type) {
   case nir_cf_node_if: {
      nir_if* nif = nir_cf_node_as_if(node);
      if (!condition_uniform(nif->condition, a))
         return false;
      foreach_list_typed(nir_cf_node, child, node, &nif->then_list)
         if (!subtree_conditions_uniform(child, a)) return false;
      foreach_list_typed(nir_cf_node, child, node, &nif->else_list)
         if (!subtree_conditions_uniform(child, a)) return false;
      return true;
   }
   case nir_cf_node_loop: {
      nir_loop* loop = nir_cf_node_as_loop(node);
      foreach_list_typed(nir_cf_node, child, node, &loop->body)
         if (!subtree_conditions_uniform(child, a)) return false;
      return true;
   }
   default:
      return true;
   }
}

// Barriers inside divergent conditional control flow cannot be proven to
// rendezvous the whole workgroup: the condition of every enclosing if and of
// every if inside an enclosing loop must be uniform.
bool
barrier_control_flow_uniform(Analysis& a, nir_instr* barrier)
{
   for (nir_cf_node* node = barrier->block->cf_node.parent;
        node; node = node->parent) {
      if (node->type == nir_cf_node_if) {
         nir_if* nif = nir_cf_node_as_if(node);
         if (!condition_uniform(nif->condition, a))
            return false;
      } else if (node->type == nir_cf_node_loop) {
         if (!subtree_conditions_uniform(node, a))
            return false;
      }
   }
   return true;
}
bool
is_valid_cut_barrier(Analysis& a, nir_intrinsic_instr* in)
{
   if (in->intrinsic != nir_intrinsic_barrier)
      return false;
   // An execution barrier of workgroup scope.  A plain memoryBarrierShared()
   // has SCOPE_NONE execution scope and fails this first test.
   if (nir_intrinsic_execution_scope(in) != SCOPE_WORKGROUP)
      return false;
   if (nir_intrinsic_memory_scope(in) != SCOPE_WORKGROUP)
      return false;
   // With shared-memory AcquireRelease semantics.
   if (!(nir_intrinsic_memory_modes(in) & nir_var_mem_shared))
      return false;
   if ((nir_intrinsic_memory_semantics(in) & NIR_MEMORY_ACQ_REL) != NIR_MEMORY_ACQ_REL)
      return false;
   return barrier_control_flow_uniform(a, &in->instr);
}

void
find_cuts(Analysis& a)
{
   a.cutNodes.clear();
   nir_foreach_block(block, a.impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;
         if (is_valid_cut_barrier(a, nir_instr_as_intrinsic(instr)))
            a.cutNodes.push_back(a.nodeIndex[instr]);
      }
   }
   std::sort(a.cutNodes.begin(), a.cutNodes.end());
}

// ---------------------------------------------------------------------------
// phases: undirected connected components after removing cut nodes/edges
// ---------------------------------------------------------------------------

void
build_phases(Analysis& a)
{
   unsigned n = (unsigned)a.nodes.size();
   std::vector<unsigned char> isCut(n, 0);
   for (unsigned c : a.cutNodes)
      isCut[c] = 1;

   std::vector<int> comp(n, -1);
   unsigned phases = 0;
   for (unsigned start = 0; start < n; ++start) {
      if (isCut[start] || comp[start] != -1)
         continue;
      std::vector<unsigned> stack(1, start);
      comp[start] = (int)phases;
      while (!stack.empty()) {
         unsigned v = stack.back();
         stack.pop_back();
         auto relax = [&](unsigned t) {
            if (!isCut[t] && comp[t] == -1) {
               comp[t] = (int)phases;
               stack.push_back(t);
            }
         };
         for (unsigned t : a.succ[v]) relax(t);
         for (unsigned t : a.pred[v]) relax(t);
      }
      ++phases;
   }
   a.nodePhase = std::move(comp);
   a.phaseCount = phases;
}

// ---------------------------------------------------------------------------
// object catalog and occupancy
// ---------------------------------------------------------------------------

void
catalog_objects(Analysis& a)
{
   nir_foreach_variable_in_shader(v, a.nir) {
      if (v->data.mode != nir_var_mem_shared)
         continue;
      SharedObject o;
      o.var = v;
      o.name = v->name ? v->name : "";
      o.words = (int)glsl_get_length(v->type);
      a.objectIndex[v] = (unsigned)a.objects.size();
      a.objects.push_back(std::move(o));
   }
}

nir_variable*
deref_shared_variable(nir_deref_instr* d)
{
   nir_variable* v = nir_deref_instr_get_variable(d);
   return v && v->data.mode == nir_var_mem_shared ? v : nullptr;
}

// Collect every (object, phase) access.  Loads, stores, atomics and the real
// source/destination of copies all count; dynamic indices do not change
// which object is touched.
void
collect_accesses(Analysis& a)
{
   // Phases are known now; size each occupancy set once.
   for (SharedObject& o : a.objects)
      o.occupancy = Bits(a.phaseCount);
   nir_foreach_block(block, a.impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;
         nir_intrinsic_instr* in = nir_instr_as_intrinsic(instr);
         auto touch = [&](nir_src& s) {
            if (nir_def_instr(s.ssa)->type != nir_instr_type_deref)
               return;
            nir_deref_instr* d = nir_src_as_deref(s);
            nir_variable* v = deref_shared_variable(d);
            if (!v) return;
            auto it = a.objectIndex.find(v);
            if (it == a.objectIndex.end()) return;
            unsigned ni = a.nodeIndex[instr];
            int ph = a.nodePhase[ni];
            if (ph < 0) return; // cut barrier nodes never access shared memory
            SharedObject& o = a.objects[it->second];
            o.accessPhases.insert((unsigned)ph);
            o.occupancy.set((unsigned)ph);
         };
         switch (in->intrinsic) {
         case nir_intrinsic_load_deref:
         case nir_intrinsic_store_deref:
         case nir_intrinsic_deref_atomic:
         case nir_intrinsic_deref_atomic_swap:
            touch(in->src[0]);
            break;
         case nir_intrinsic_copy_deref:
            touch(in->src[0]);
            touch(in->src[1]);
            break;
         default:
            break;
         }
      }
   }
}

// Occupancy of an object is its access phases plus every phase lying on a
// directed path between any two of its access phases; a non-empty path from a
// phase back to itself widens occupancy through loop back edges.  The phase
// graph keeps only directed edges that survived the cuts.
void
compute_occupancy(Analysis& a)
{
   unsigned np = a.phaseCount;
   std::vector<std::set<unsigned>> phaseSucc(np);
   unsigned n = (unsigned)a.nodes.size();
   for (unsigned v = 0; v < n; ++v) {
      int pv = a.nodePhase[v];
      if (pv < 0) continue;
      for (unsigned t : a.succ[v]) {
         int pt = a.nodePhase[t];
         if (pt >= 0 && (unsigned)pt != (unsigned)pv)
            phaseSucc[pv].insert((unsigned)pt);
      }
   }

   // reach[p] = phases reachable from p through a non-empty directed path.
   std::vector<Bits> reach(np, Bits(np));
   bool changed = true;
   while (changed) {
      changed = false;
      for (unsigned p = 0; p < np; ++p) {
         for (unsigned q : phaseSucc[p]) {
            if (!reach[p].get(q)) { reach[p].set(q); changed = true; }
            for (unsigned r = 0; r < np; ++r) {
               if (reach[q].get(r) && !reach[p].get(r)) {
                  reach[p].set(r);
                  changed = true;
               }
            }
         }
      }
   }

   for (SharedObject& o : a.objects) {
      if (o.accessPhases.empty())
         continue; // unused object: empty occupancy
      for (unsigned p : o.accessPhases) {
         for (unsigned q : o.accessPhases) {
            if (p == q) {
               // Phases on a non-empty cycle out of and back to p: this is
               // the back-edge widening rule.
               for (unsigned r = 0; r < np; ++r)
                  if (reach[p].get(r) && reach[r].get(p))
                     o.occupancy.set(r);
               continue;
            }
            if (reach[p].get(q)) {
               o.occupancy.set(q);
               for (unsigned r = 0; r < np; ++r)
                  if (reach[p].get(r) && reach[r].get(q))
                     o.occupancy.set(r);
            }
         }
      }
   }
}

// ---------------------------------------------------------------------------
// interference and first-fit layout
// ---------------------------------------------------------------------------

bool
overflow_add(int a, int b, int* r)
{
   int64_t x = (int64_t)a + (int64_t)b;
   if (x > 0x7fffffffLL)
      return true;
   *r = (int)x;
   return false;
}

const char*
layout_objects(Analysis& a, glslopt_shared_stats& stats)
{
   unsigned m = (unsigned)a.objects.size();
   std::vector<Bits> interfere(m, Bits(a.phaseCount));
   for (unsigned i = 0; i < m; ++i) {
      for (unsigned j = i + 1; j < m; ++j) {
         if (a.objects[i].occupancy.intersects(a.objects[j].occupancy)) {
            interfere[i].set(j);
            interfere[j].set(i);
         }
      }
   }

   // Placement order: words descending, original name byte-ascending.
   std::vector<unsigned> order(m);
   for (unsigned i = 0; i < m; ++i) order[i] = i;
   std::sort(order.begin(), order.end(), [&](unsigned x, unsigned y) {
      if (a.objects[x].words != a.objects[y].words)
         return a.objects[x].words > a.objects[y].words;
      return a.objects[x].name < a.objects[y].name;
   });

   struct Placed {
      unsigned obj;
      int begin, end; // half-open word interval
   };
   std::vector<Placed> placed;
   int packed = 0;
   int originalTotal = 0;
   for (unsigned idx : order) {
      SharedObject& o = a.objects[idx];
      int total;
      if (overflow_add(originalTotal, o.words, &total))
         return "shared layout size overflow";
      originalTotal = total;

      int candidate = 0;
      for (;;) {
         int end;
         if (overflow_add(candidate, o.words, &end))
            return "shared layout size overflow";
         bool fit = true;
         for (const Placed& p : placed) {
            if (!interfere[idx].get(p.obj))
               continue; // non-interfering objects may overlap freely
            if (candidate < p.end && p.begin < end) {
               candidate = p.end;
               fit = false;
               break;
            }
         }
         if (fit) {
            o.offset = candidate;
            placed.push_back({idx, candidate, end});
            if (end > packed) packed = end;
            break;
         }
      }
   }

   stats.originalWords = originalTotal;
   stats.packedWords = packed;
   stats.objectCount = (int)m;
   stats.cutCount = (int)a.cutNodes.size();
   return nullptr;
}

// ---------------------------------------------------------------------------
// NIR rewrite
// ---------------------------------------------------------------------------

struct DerefInfo {
   unsigned object;
   nir_def* dynamicIndex; // NULL when the single array index is constant
   unsigned constantIndex;
};

bool
shared_deref_info(Analysis& a, nir_deref_instr* d, DerefInfo* out)
{
   nir_variable* v = nir_deref_instr_get_variable(d);
   if (!v || v->data.mode != nir_var_mem_shared)
      return false;
   auto it = a.objectIndex.find(v);
   if (it == a.objectIndex.end())
      return false;
   out->object = it->second;
   out->dynamicIndex = nullptr;
   out->constantIndex = 0;
   for (nir_deref_instr* p = d; p->deref_type != nir_deref_type_var;
        p = nir_deref_instr_parent(p)) {
      if (p->deref_type != nir_deref_type_array)
         continue;
      if (nir_src_is_const(p->arr.index))
         out->constantIndex = nir_src_as_uint(p->arr.index);
      else
         out->dynamicIndex = p->arr.index.ssa;
   }
   return true;
}

void
rewrite_derefs(Analysis& a, nir_variable* backing)
{
   struct Job {
      nir_deref_instr* deref;
      unsigned object;
      nir_def* dynamicIndex;
      unsigned constantIndex;
   };
   std::vector<Job> jobs;
   nir_foreach_block(block, a.impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_deref)
            continue;
         nir_deref_instr* d = nir_instr_as_deref(instr);
         if (!nir_deref_mode_is(d, nir_var_mem_shared))
            continue;
         // Only rewrite leaf derefs (the addresses memory intrinsics use).
         // Intermediate &name nodes are left dead for the regular DCE pass.
         bool leaf = true;
         nir_foreach_use(use, &d->def) {
            nir_instr* ui = nir_src_use_instr(use);
            if (ui->type == nir_instr_type_deref &&
                nir_src_as_deref(nir_instr_as_deref(ui)->parent) == d) {
               leaf = false;
               break;
            }
         }
         if (!leaf)
            continue;
         DerefInfo di;
         if (shared_deref_info(a, d, &di))
            jobs.push_back({d, di.object, di.dynamicIndex, di.constantIndex});
      }
   }

   for (Job& job : jobs) {
      nir_builder b = nir_builder_at(nir_before_instr(&job.deref->instr));
      int offset = a.objects[job.object].offset;
      nir_deref_instr* base = nir_build_deref_var(&b, backing);
      nir_def* idx;
      if (job.dynamicIndex) {
         nir_def* off = nir_imm_int(&b, offset);
         idx = nir_iadd(&b, off, job.dynamicIndex);
      } else {
         idx = nir_imm_int(&b, offset + (int)job.constantIndex);
      }
      nir_deref_instr* nd = nir_build_deref_array(&b, base, idx);
      nir_def_rewrite_uses(&job.deref->def, &nd->def);
      nir_instr_remove(&job.deref->instr);
   }
}

void
remove_original_variables(Analysis& a)
{
   for (SharedObject& o : a.objects)
      exec_node_remove(&o.var->node);
}

std::string
choose_backing_name(nir_shader* nir)
{
   std::set<std::string> used;
   nir_foreach_variable_in_shader(v, nir)
      if (v->name) used.insert(v->name);
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_function_temp_variable(v, impl)
         if (v->name) used.insert(v->name);
   }
   // Avoid user identifiers; the printer itself renames tN/rN temporaries.
   std::string base = "glslopt_shared_backing";
   std::string candidate = base;
   for (unsigned n = 1; used.count(candidate); ++n)
      candidate = base + "_" + std::to_string(n);
   return candidate;
}

const char*
rewrite(Analysis& a, glslopt_shared_result& result)
{
   if (a.objects.empty()) {
      result.active = false;
      return nullptr;
   }
   int packed = result.stats.packedWords;
   if (packed <= 0)
      return "internal error: non-positive packed shared size";
   const glsl_type* arr = glsl_array_type(glsl_uint_type(), (unsigned)packed, 0);
   if (!arr)
      return "failed to allocate shared backing array type";
   std::string nm = choose_backing_name(a.nir);
   nir_variable* backing =
      nir_variable_create(a.nir, nir_var_mem_shared, arr, ralloc_strdup(a.nir, nm.c_str()));
   backing->data.precision = GLSL_PRECISION_HIGH;

   rewrite_derefs(a, backing);
   // The intermediate var-level derefs (&name) of rewritten chains are now
   // dead; drop them while the original variables still exist so DCE can walk
   // and validate the deref structure normally.
   NIR_PASS(_, a.nir, nir_opt_dce);
   remove_original_variables(a);

   nir_index_ssa_defs(a.impl);
   nir_index_blocks(a.impl);
   nir_validate_shader(a.nir, "after shared compaction rewrite");

   result.backingName = nm;
   result.active = true;
   return nullptr;
}

// Build the owned public catalog (name-ascending) with result-owned strings.
void
fill_result(Analysis& a, glslopt_shared_result& result)
{
   result.ownedNames.clear();
   result.descs.clear();
   std::vector<unsigned> order(a.objects.size());
   for (unsigned i = 0; i < order.size(); ++i) order[i] = i;
   std::sort(order.begin(), order.end(),
             [&](unsigned x, unsigned y) { return a.objects[x].name < a.objects[y].name; });
   for (unsigned i : order) {
      const SharedObject& o = a.objects[i];
      result.ownedNames.push_back(o.name);
      glslopt_shared_desc d = {};
      d.name = result.ownedNames.back().c_str();
      d.words = o.words;
      d.offset = o.offset;
      result.descs.push_back(d);
   }
   // Repoint every descriptor at its final owned name in one shot, so no
   // pointer is ever handed out while the string vector changes.
   for (unsigned i = 0; i < result.descs.size(); ++i)
      result.descs[i].name = result.ownedNames[i].c_str();
}

} // namespace

// ---------------------------------------------------------------------------
// public entry point
// ---------------------------------------------------------------------------

glslopt_shared_result::glslopt_shared_result() = default;
glslopt_shared_result::~glslopt_shared_result() = default;

const char*
glslopt_compact_shared(nir_shader* nir, glslopt_target target, unsigned glsl_version, bool es,
                       glslopt_shared_result* out_result)
{
   if (!out_result)
      return "shared compaction: missing result object";
   out_result->enabled = true;

   if (target != kGlslTargetOpenGL)
      return "shared compaction is only supported for the OpenGL target";

   Analysis a;
   a.nir = nir;
   a.impl = nir_shader_get_entrypoint(nir);
   if (!a.impl)
      return "shared compaction: shader has no entry point";

   bool compute = nir->info.stage == MESA_SHADER_COMPUTE;
   if (const char* e = validate_shared(a, compute, glsl_version, es))
      return e;

   catalog_objects(a);
   if (a.objects.empty()) {
      // Valid in-scope shader without shared objects: no backing generated.
      out_result->active = false;
      return nullptr;
   }

   normalize_for_analysis(nir);
   analyze_uniformity(a);
   build_graph(a);
   find_cuts(a);
   build_phases(a);
   collect_accesses(a);
   compute_occupancy(a);

   glslopt_shared_stats stats = {};
   if (const char* e = layout_objects(a, stats))
      return e;
   out_result->stats = stats;

   if (const char* e = rewrite(a, *out_result))
      return e;
   fill_result(a, *out_result);
   return nullptr;
}
