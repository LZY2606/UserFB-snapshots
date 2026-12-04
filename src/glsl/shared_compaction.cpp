// Shared-memory storage compaction: workgroup-barrier phase analysis,
// interference layout and real NIR address rewriting.
//
// The graph contract implemented here (see task_support/contract.md):
//   * nodes are the instructions of the inlined entrypoint CFG;
//   * a valid cut is a workgroup-scope AcquireRelease barrier over shared
//     memory whose control path is proven workgroup-uniform by a real SSA /
//     variable dataflow fixpoint (constants, default uniforms, WorkGroupID /
//     NumWorkGroups and pure operations through locals, inlined helpers and
//     loop-carried values);
//   * edges incident to a cut instruction are removed; weak connected
//     components of the remaining graph are the phases;
//   * the removed directed edges are retained as the phase graph;
//   * an object occupies its access phases plus every phase on any directed
//     path between two of its access phases (self-returning loop circuits
//     included);
//   * objects with intersecting occupancy interfere and get non-overlapping
//     half-open word intervals via length-descending / name-ascending
//     lowest-offset first-fit;
//   * all accesses are rewritten onto one new `shared uint pack[N]` variable
//     with base + original index (+ assigned offset), including dynamic
//     indices, atomics and copies.
#include "shared_compaction.h"

#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"
#include "compiler/glsl_types.h"
#include "compiler/shader_enums.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace glslopt_shared {
namespace {

// Layout dimensions are int (the public ABI uses int). Reject anything that
// could overflow the word accounting instead of truncating into a bad layout.
constexpr int kMaxWords = 0x3fffffff;

struct Object {
   nir_variable* var = nullptr;
   std::string name;
   int words = 0;
   int offset = 0;
   // Leaf array derefs belonging to this object, to rewrite.
   std::vector<nir_deref_instr*> arrayDerefs;
   // Root var derefs belonging to this object, to retarget at the pack var.
   std::vector<nir_deref_instr*> rootDerefs;
   std::vector<int> accessPhases;
};

struct InstructionGraph {
   int nodeCount = 0;
   std::vector<nir_instr*> instr;
   std::map<const nir_instr*, int> id;
   std::vector<std::vector<int>> adj;
   std::vector<std::pair<int, int>> edges;
   std::vector<unsigned char> isCut;

   int nodeId(const nir_instr* in) const
   {
      auto it = id.find(in);
      return it == id.end() ? -1 : it->second;
   }
   void addEdge(int from, int to)
   {
      if (from < 0 || to < 0)
         return;
      edges.emplace_back(from, to);
      adj[from].push_back(to);
   }
};

struct Uniformity {
   // 1 = value may differ between invocations of the workgroup.
   std::vector<unsigned char> divergentDef;
   // Monotonic divergence for function/shader temporary variables.
   std::map<const nir_variable*, unsigned char> divergentVar;

   bool defDivergent(const nir_def* d) const
   {
      if (!d || d->index >= divergentDef.size())
         return true; // unknown value: stay conservative
      return divergentDef[d->index] != 0;
   }
   bool varDivergent(const nir_variable* v) const
   {
      if (!v)
         return true;
      switch (v->data.mode) {
      case nir_var_uniform:
         return false; // default uniforms and uniform blocks are group-uniform
      case nir_var_function_temp:
      case nir_var_shader_temp: {
         auto it = divergentVar.find(v);
         return it != divergentVar.end() && it->second;
      }
      // Shared / SSBO / image / input / system-value reads may be lane- or
      // data-dependent; the contract treats them as possibly divergent.
      default:
         return true;
      }
   }
};

bool debugEnabled()
{
   static const int on = getenv("GLOPT_SHARED_COMPACT_DEBUG") != nullptr;
   return on;
}

const char* targetName(glslopt_target t)
{
   switch (t) {
   case kGlslTargetOpenGL: return "OpenGL";
   case kGlslTargetOpenGLES30: return "OpenGL ES 3.0";
   case kGlslTargetMetal: return "Metal";
   }
   return "unknown target";
}

const char* stageName(glslopt_shader_type t)
{
   switch (t) {
   case kGlslOptShaderVertex: return "vertex";
   case kGlslOptShaderFragment: return "fragment";
   case kGlslOptShaderCompute: return "compute";
   }
   return "unknown stage";
}

// ---------------------------------------------------------------------------
// Uniformity dataflow
// ---------------------------------------------------------------------------

bool intrinsicProducesDivergent(nir_intrinsic_instr* in, const Uniformity& u)
{
   switch (in->intrinsic) {
   case nir_intrinsic_load_deref: {
      nir_deref_instr* d = nir_src_as_deref(in->src[0]);
      return u.varDivergent(d ? nir_deref_instr_get_variable(d) : nullptr);
   }
   // Workgroup-wide fixed quantities and pure arithmetic on them are uniform.
   case nir_intrinsic_load_workgroup_id:
   case nir_intrinsic_load_num_workgroups:
   case nir_intrinsic_load_workgroup_size:
   case nir_intrinsic_load_base_workgroup_id:
      return false;
   // Per-invocation identifiers and lane/subgroup state are divergent.
   case nir_intrinsic_load_local_invocation_id:
   case nir_intrinsic_load_local_invocation_index:
   case nir_intrinsic_load_global_invocation_id:
   case nir_intrinsic_load_global_invocation_index:
   case nir_intrinsic_load_workgroup_index:
   case nir_intrinsic_load_subgroup_invocation:
      return true;
   // Memory reads and atomic return values may depend on the lane or order.
   case nir_intrinsic_deref_atomic:
   case nir_intrinsic_deref_atomic_swap:
   case nir_intrinsic_image_deref_load:
   case nir_intrinsic_image_deref_atomic:
   case nir_intrinsic_image_deref_atomic_swap:
   case nir_intrinsic_load_ssbo:
   case nir_intrinsic_load_global:
   case nir_intrinsic_load_shared:
      return true;
   default:
      // Any unmodeled producing intrinsic is treated as possibly divergent;
      // this only makes cut selection more conservative.
      return true;
   }
}

void runUniformityFixpoint(nir_function_impl* impl, Uniformity& u)
{
   nir_index_ssa_defs(impl);
   u.divergentDef.assign(impl->ssa_alloc, 0);

   for (int pass = 0; pass < 256; ++pass) {
      bool changed = false;
      auto markDef = [&](nir_def* d, bool div) {
         if (!d || d->index >= u.divergentDef.size() || !div)
            return;
         if (!u.divergentDef[d->index]) {
            u.divergentDef[d->index] = 1;
            changed = true;
         }
      };

      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_load_const ||
                instr->type == nir_instr_type_undef) {
               continue; // constants and undef are not lane-dependent
            }
            if (instr->type == nir_instr_type_deref) {
               nir_deref_instr* d = nir_instr_as_deref(instr);
               bool div = false;
               if (d->deref_type != nir_deref_type_var) {
                  nir_deref_instr* parent = nir_deref_instr_parent(d);
                  if (parent)
                     div |= u.defDivergent(&parent->def);
               }
               if (d->deref_type == nir_deref_type_array)
                  div |= u.defDivergent(d->arr.index.ssa);
               markDef(&d->def, div);
               continue;
            }
            if (instr->type == nir_instr_type_alu) {
               nir_alu_instr* alu = nir_instr_as_alu(instr);
               bool div = false;
               for (unsigned i = 0; i < nir_op_infos[alu->op].num_inputs; ++i)
                  div |= u.defDivergent(alu->src[i].src.ssa);
               markDef(&alu->def, div);
               continue;
            }
            if (instr->type == nir_instr_type_phi) {
               nir_phi_instr* phi = nir_instr_as_phi(instr);
               bool div = false;
               nir_foreach_phi_src(src, phi)
                  div |= u.defDivergent(src->src.ssa);
               markDef(&phi->def, div);
               continue;
            }
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr* in = nir_instr_as_intrinsic(instr);
            if (in->intrinsic == nir_intrinsic_store_deref &&
                nir_intrinsic_infos[in->intrinsic].num_srcs >= 2) {
               nir_deref_instr* d = nir_src_as_deref(in->src[0]);
               nir_variable* v = d ? nir_deref_instr_get_variable(d) : nullptr;
               if (v && (v->data.mode == nir_var_function_temp || v->data.mode == nir_var_shader_temp)) {
                  bool valueDiv = u.defDivergent(in->src[1].ssa);
                  unsigned char& slot = u.divergentVar[v];
                  if (valueDiv && !slot) {
                     slot = 1;
                     changed = true;
                  }
               }
               continue;
            }
            if (nir_intrinsic_infos[in->intrinsic].has_dest)
               markDef(&in->def, intrinsicProducesDivergent(in, u));
         }
      }
      if (!changed)
         break;
   }
}

// Whole-loop conservative scan: any non-uniform control condition or early
// return inside the loop may keep some invocations away from a barrier.
bool cfListHasDivergentControl(struct exec_list* list, const Uniformity& u);

bool loopRegionUniform(nir_loop* loop, const Uniformity& u)
{
   if (cfListHasDivergentControl(&loop->body, u))
      return false;
   if (!exec_list_is_empty(&loop->continue_list) &&
       cfListHasDivergentControl(&loop->continue_list, u))
      return false;
   return true;
}

bool cfListHasDivergentControl(struct exec_list* list, const Uniformity& u)
{
   foreach_list_typed(nir_cf_node, node, node, list) {
      if (node->type == nir_cf_node_block) {
         nir_block* block = nir_cf_node_as_block(node);
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_jump &&
                nir_instr_as_jump(instr)->type == nir_jump_return)
               return true;
         }
      } else if (node->type == nir_cf_node_if) {
         nir_if* iff = nir_cf_node_as_if(node);
         if (u.defDivergent(iff->condition.ssa))
            return true;
         if (cfListHasDivergentControl(&iff->then_list, u) ||
             cfListHasDivergentControl(&iff->else_list, u))
            return true;
      } else if (node->type == nir_cf_node_loop) {
         nir_loop* loop = nir_cf_node_as_loop(node);
         if (!loopRegionUniform(loop, u))
            return true;
      }
   }
   return false;
}

// Record, for every barrier instruction, whether the structured control path
// reaching it is proven workgroup-uniform.
void markBarrierControlUniform(struct exec_list* list, bool uniform, const Uniformity& u,
                              std::map<const nir_instr*, bool>& controlUniform)
{
   foreach_list_typed(nir_cf_node, node, node, list) {
      if (node->type == nir_cf_node_block) {
         nir_block* block = nir_cf_node_as_block(node);
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic == nir_intrinsic_barrier)
               controlUniform[instr] = uniform;
         }
      } else if (node->type == nir_cf_node_if) {
         nir_if* iff = nir_cf_node_as_if(node);
         bool childUniform = uniform && !u.defDivergent(iff->condition.ssa);
         markBarrierControlUniform(&iff->then_list, childUniform, u, controlUniform);
         markBarrierControlUniform(&iff->else_list, childUniform, u, controlUniform);
      } else if (node->type == nir_cf_node_loop) {
         nir_loop* loop = nir_cf_node_as_loop(node);
         bool childUniform = uniform && loopRegionUniform(loop, u);
         markBarrierControlUniform(&loop->body, childUniform, u, controlUniform);
         if (!exec_list_is_empty(&loop->continue_list))
            markBarrierControlUniform(&loop->continue_list, childUniform, u, controlUniform);
      }
   }
}

bool isValidCut(nir_intrinsic_instr* in, bool controlUniform)
{
   if (in->intrinsic != nir_intrinsic_barrier)
      return false;
   // Plain GLSL barrier() lowers to execution scope WORKGROUP. A standalone
   // memoryBarrierShared() uses execution scope NONE (device memory scope),
   // and subgroupBarrier() uses SUBGROUP; neither is a workgroup cut.
   if (nir_intrinsic_execution_scope(in) < SCOPE_WORKGROUP)
      return false;
   unsigned semantics = nir_intrinsic_memory_semantics(in);
   if ((semantics & NIR_MEMORY_ACQ_REL) != NIR_MEMORY_ACQ_REL)
      return false;
   unsigned modes = nir_intrinsic_memory_modes(in);
   if ((modes & nir_var_mem_shared) == 0)
      return false;
   return controlUniform;
}

// ---------------------------------------------------------------------------
// Instruction-level CFG
// ---------------------------------------------------------------------------

nir_instr* blockEntryAnchor(nir_block* block, std::set<nir_block*>& seen)
{
   if (nir_block_first_instr(block))
      return nir_block_first_instr(block);
   if (!seen.insert(block).second)
      return nullptr;
   for (unsigned i = 0; i < 2; ++i) {
      nir_block* succ = block->successors[i];
      if (succ) {
         if (nir_instr* anchor = blockEntryAnchor(succ, seen))
            return anchor;
      }
   }
   return nullptr;
}

InstructionGraph buildGraph(nir_function_impl* impl)
{
   InstructionGraph g;
   std::vector<nir_block*> blocks;
   nir_foreach_block(block, impl) {
      blocks.push_back(block);
      nir_foreach_instr(instr, block) {
         g.id[instr] = g.nodeCount;
         g.instr.push_back(instr);
         g.adj.emplace_back();
         ++g.nodeCount;
      }
   }
   for (nir_block* block : blocks) {
      std::vector<nir_instr*> ins;
      nir_foreach_instr(instr, block)
         ins.push_back(instr);
      for (size_t i = 1; i < ins.size(); ++i)
         g.addEdge(g.nodeId(ins[i - 1]), g.nodeId(ins[i]));
      nir_instr* src = ins.empty() ? nullptr : ins.back();
      for (unsigned i = 0; i < 2; ++i) {
         nir_block* succ = block->successors[i];
         if (!succ)
            continue;
         std::set<nir_block*> seen;
         nir_instr* dst = blockEntryAnchor(succ, seen);
         // An empty source block is bypassed by the destination resolution of
         // its incoming edges; its own outgoing edge has no instruction node.
         if (src && dst)
            g.addEdge(g.nodeId(src), g.nodeId(dst));
      }
   }
   g.isCut.assign(g.nodeCount, 0);
   return g;
}

struct DSU {
   std::vector<int> parent, size;
   explicit DSU(int n) : parent(n), size(n, 1) { for (int i = 0; i < n; ++i) parent[i] = i; }
   int find(int x) { while (parent[x] != x) { parent[x] = parent[parent[x]]; x = parent[x]; } return x; }
   void unite(int a, int b) {
      a = find(a); b = find(b);
      if (a == b) return;
      if (size[a] < size[b]) std::swap(a, b);
      parent[b] = a; size[a] += size[b];
   }
};

// ---------------------------------------------------------------------------
// Compactor
// ---------------------------------------------------------------------------

class Compactor {
public:
   Compactor(nir_shader* shader, report& rep) : nir(shader), impl(nir_shader_get_entrypoint(shader)), rep(rep) {}

   bool run(int glslVersion, bool glslEs, bool hadVersion, glslopt_target target, glslopt_shader_type stage)
   {
      if (target != kGlslTargetOpenGL)
         return fail("shared storage compaction v1 supports only the OpenGL target (got " +
                     std::string(targetName(target)) + "); the " + targetName(target) +
                     " backend keeps its original shared layout.");
      if (stage != kGlslOptShaderCompute)
         return fail("shared storage compaction v1 supports only GLSL 430 compute shaders (got " +
                     std::string(stageName(stage)) + ").");
      if (!hadVersion || glslEs || glslVersion != 430)
         return fail("shared storage compaction v1 requires a desktop '#version 430' compute shader"
                     " (got version " + std::to_string(glslVersion) + (glslEs ? " es" : "") + ").");
      if (!impl)
         return fail("compaction requires an entrypoint function.");

      if (!collectObjects())
         return false;
      if (objects.empty()) {
         // Nothing to pack: emit no backing array and leave the shader untouched.
         rep.ok = true;
         rep.stats = {};
         return true;
      }

      Uniformity u;
      runUniformityFixpoint(impl, u);

      std::map<const nir_instr*, bool> controlUniform;
      markBarrierControlUniform(&impl->body, true, u, controlUniform);

      graph = buildGraph(impl);
      std::vector<const nir_instr*> cutInstrs;
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr* in = nir_instr_as_intrinsic(instr);
            if (in->intrinsic != nir_intrinsic_barrier)
               continue;
            auto it = controlUniform.find(instr);
            bool cu = it != controlUniform.end() && it->second;
            if (isValidCut(in, cu)) {
               graph.isCut[graph.nodeId(instr)] = 1;
               cutInstrs.push_back(instr);
            }
         }
      }
      cutCount = (int)cutInstrs.size();

      if (!validateDerefShapes())
         return false;

      buildPhases();
      collectAccessPhases();
      computeOccupancy();
      layoutObjects();
      if (!rewriteNir())
         return false;

      finishReport();
      if (debugEnabled())
         dumpDebug(cutInstrs);
      rep.ok = true;
      return true;
   }

private:
   nir_shader* nir;
   nir_function_impl* impl;
   report& rep;
   std::vector<Object> objects;
   std::map<const nir_variable*, int> objectByVar;
   InstructionGraph graph;
   int cutCount = 0;
   int phaseCount = 0;
   std::vector<int> phaseOf;
   std::vector<std::vector<unsigned char>> reach;
   std::vector<std::vector<unsigned char>> occupancy; // per object, per phase
   int packedWords = 0;

   bool fail(const std::string& msg)
   {
      rep.ok = false;
      rep.error = "shared storage compaction: " + msg;
      return false;
   }

   bool collectObjects()
   {
      std::set<std::string> seenNames;
      nir_foreach_variable_in_shader(v, nir) {
         if (v->data.mode != nir_var_mem_shared)
            continue;
         if (v->name)
            seenNames.insert(v->name);
         const glsl_type* t = v->type;
         const char* label = v->name ? v->name : "<unnamed>";
         if (!glsl_type_is_array(t) || glsl_type_is_unsized_array(t))
            return fail(std::string("unsupported shared variable '") + label +
                        "': only fixed-length one-dimensional 'shared uint name[N]' arrays are supported "
                        "(runtime-sized or non-array shared storage is outside compaction v1).");
         const glsl_type* elem = glsl_get_array_element(t);
         if (glsl_type_is_array(elem) || glsl_type_is_struct(elem) || glsl_type_is_interface(elem) ||
             glsl_get_base_type(elem) != GLSL_TYPE_UINT || !glsl_type_is_scalar(elem) ||
             glsl_get_vector_elements(elem) != 1)
            return fail(std::string("unsupported shared variable '") + label +
                        "': element type must be scalar 32-bit uint; nested arrays, structs, vectors and "
                        "other shared types are outside compaction v1.");
         unsigned words = glsl_get_length(t);
         if (words == 0 || words > (unsigned)kMaxWords)
            return fail(std::string("shared variable '") + label + "' has an invalid or overflowing length.");
         Object obj;
         obj.var = v;
         obj.name = label;
         obj.words = (int)words;
         objectByVar[v] = (int)objects.size();
         objects.push_back(std::move(obj));
      }
      // Defensive: duplicate names would make the generated catalog ambiguous.
      std::set<std::string> unique;
      for (const auto& o : objects)
         if (!unique.insert(o.name).second)
            return fail("duplicate shared object name '" + o.name + "'.");
      int64_t total = 0;
      for (const auto& o : objects) {
         total += o.words;
         if (total > kMaxWords)
            return fail("shared object word total overflows int.");
      }
      return true;
   }

   // Validate every deref chain rooted at a recognized object and gather the
   // root/array derefs used by the rewrite.
   bool validateDerefShapes()
   {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_deref)
               continue;
            nir_deref_instr* d = nir_instr_as_deref(instr);
            nir_variable* rootVar = nir_deref_instr_get_variable(d);
            auto it = rootVar ? objectByVar.find(rootVar) : objectByVar.end();
            if (it == objectByVar.end())
               continue;
            Object& obj = objects[it->second];
            if (d->deref_type == nir_deref_type_var) {
               if (d->var != obj.var)
                  return fail("internal error: shared deref root mismatch for '" + obj.name + "'.");
               obj.rootDerefs.push_back(d);
               continue;
            }
            if (d->deref_type != nir_deref_type_array)
               return fail("unsupported shared address usage on '" + obj.name +
                           "': only a single array index is allowed.");
            nir_deref_instr* parent = nir_deref_instr_parent(d);
            if (!parent || parent->deref_type != nir_deref_type_var || parent->var != obj.var)
               return fail("unsupported shared address chain for '" + obj.name +
                           "': expected one-dimensional array indexing.");
            obj.arrayDerefs.push_back(d);
         }
      }
      return true;
   }

   void buildPhases()
   {
      DSU dsu(graph.nodeCount);
      for (auto [u, v] : graph.edges) {
         if (!graph.isCut[u] && !graph.isCut[v])
            dsu.unite(u, v);
      }
      std::map<int, int> rootToPhase;
      phaseOf.assign(graph.nodeCount, -1);
      phaseCount = 0;
      for (int n = 0; n < graph.nodeCount; ++n) {
         int root = dsu.find(n);
         auto it = rootToPhase.find(root);
         if (it == rootToPhase.end()) {
            rootToPhase[root] = phaseCount;
            phaseOf[n] = phaseCount++;
         } else {
            phaseOf[n] = it->second;
         }
      }

      // Condensed directed phase graph, retaining the cut edges.
      std::set<std::pair<int, int>> pgEdges;
      for (auto [u, v] : graph.edges)
         pgEdges.insert({phaseOf[u], phaseOf[v]});
      reach.assign(phaseCount, std::vector<unsigned char>(phaseCount, 0));
      for (int p = 0; p < phaseCount; ++p)
         reach[p][p] = 1;
      for (auto [u, v] : pgEdges)
         reach[u][v] = 1;
      for (int k = 0; k < phaseCount; ++k)
         for (int i = 0; i < phaseCount; ++i)
            if (reach[i][k])
               for (int j = 0; j < phaseCount; ++j)
                  if (reach[k][j])
                     reach[i][j] = 1;
   }

   // Every load, store, atomic and (not-yet-lowered) copy marks its phase.
   void collectAccessPhases()
   {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr* in = nir_instr_as_intrinsic(instr);
            int phase = phaseOf[graph.nodeId(instr)];
            auto markDeref = [&](nir_deref_instr* d) {
               if (!d)
                  return;
               nir_variable* v = nir_deref_instr_get_variable(d);
               auto it = v ? objectByVar.find(v) : objectByVar.end();
               if (it == objectByVar.end())
                  return;
               objects[it->second].accessPhases.push_back(phase);
            };
            switch (in->intrinsic) {
            case nir_intrinsic_load_deref:
            case nir_intrinsic_store_deref:
            case nir_intrinsic_deref_atomic:
            case nir_intrinsic_deref_atomic_swap:
               markDeref(nir_src_as_deref(in->src[0]));
               break;
            case nir_intrinsic_copy_deref:
               if (nir_intrinsic_infos[in->intrinsic].num_srcs >= 2) {
                  markDeref(nir_src_as_deref(in->src[0]));
                  markDeref(nir_src_as_deref(in->src[1]));
               }
               break;
            default:
               break;
            }
         }
      }
      for (auto& o : objects) {
         std::sort(o.accessPhases.begin(), o.accessPhases.end());
         o.accessPhases.erase(std::unique(o.accessPhases.begin(), o.accessPhases.end()), o.accessPhases.end());
      }
   }

   void computeOccupancy()
   {
      occupancy.assign(objects.size(), std::vector<unsigned char>(phaseCount, 0));
      for (size_t oi = 0; oi < objects.size(); ++oi) {
         Object& o = objects[oi];
         for (int p : o.accessPhases)
            occupancy[oi][p] = 1;
         // Every phase on a directed path between two access phases (including
         // p -> p circuits from loop back-edges) belongs to the occupancy.
         for (int p : o.accessPhases) {
            for (int q : o.accessPhases) {
               for (int r = 0; r < phaseCount; ++r) {
                  if (reach[p][r] && reach[r][q])
                     occupancy[oi][r] = 1;
               }
            }
         }
      }
   }

   bool interfere(size_t a, size_t b) const
   {
      for (int p = 0; p < phaseCount; ++p)
         if (occupancy[a][p] && occupancy[b][p])
            return true;
      return false;
   }

   void layoutObjects()
   {
      std::vector<size_t> order(objects.size());
      for (size_t i = 0; i < objects.size(); ++i)
         order[i] = i;
      std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
         if (objects[a].words != objects[b].words)
            return objects[a].words > objects[b].words; // words descending
         return objects[a].name < objects[b].name;       // name byte ascending
      });

      packedWords = 0;
      std::vector<int> placedOffset(objects.size(), -1);
      for (size_t idx : order) {
         Object& cur = objects[idx];
         int offset = 0;
         for (;;) {
            bool clash = false;
            for (size_t j = 0; j < objects.size(); ++j) {
               if (placedOffset[j] < 0 || j == idx)
                  continue;
               if (!interfere(idx, j))
                  continue; // non-interfering objects may overlap
               int oj = objects[j].offset;
               if (offset < oj + objects[j].words && oj < offset + cur.words) {
                  clash = true;
                  break;
               }
            }
            if (!clash)
               break;
            ++offset;
            if (offset > kMaxWords - cur.words) {
               // Overflow is reported by the caller through fail(); set a sentinel.
               offset = -1;
               break;
            }
         }
         if (offset < 0) {
            // Stored and turned into a failure after layout via a flag.
            layoutOverflow = true;
            cur.offset = 0;
            continue;
         }
         cur.offset = offset;
         placedOffset[idx] = offset;
         int64_t end = (int64_t)offset + cur.words;
         if (end > packedWords)
            packedWords = (int)end;
      }
   }
   bool layoutOverflow = false;

   bool rewriteNir()
   {
      if (layoutOverflow)
         return fail("shared compaction layout overflow: packed storage exceeds the int word range.");

      // Choose a backing name that cannot collide with any user declaration.
      std::set<std::string> used;
      nir_foreach_variable_in_shader(v, nir)
         if (v->name) used.insert(v->name);
      nir_foreach_function_temp_variable(v, impl)
         if (v->name) used.insert(v->name);
      std::string packName;
      for (unsigned k = 0;; ++k) {
         std::string candidate = "glslopt_shared_pack_" + std::to_string(k);
         if (!used.count(candidate)) {
            packName = candidate;
            break;
         }
      }

      const glsl_type* packType = glsl_array_type(glsl_uint_type(), (unsigned)packedWords, 0);
      nir_variable* pack = nir_variable_create(nir, nir_var_mem_shared, packType, packName.c_str());
      if (!pack)
         return fail("failed to create packed shared backing variable.");

      nir_builder b = nir_builder_create(impl);
      for (Object& o : objects) {
         // Retarget every root var deref of this object at the backing array.
         for (nir_deref_instr* root : o.rootDerefs) {
            root->var = pack;
            root->type = packType;
         }
         // Shift each original index by the assigned word offset.
         for (nir_deref_instr* d : o.arrayDerefs) {
            if (o.offset != 0) {
               b.cursor = nir_before_instr(&d->instr);
               nir_def* baseIndex = d->arr.index.ssa;
               nir_def* shifted = nir_iadd(&b, baseIndex, nir_imm_int(&b, o.offset));
               nir_src_rewrite(&d->arr.index, shifted);
            }
         }
      }

      // Remove the original declarations from the shader variable list; the
      // standard dead-variable pass would drop them too, but removing them here
      // guarantees the printer emits exactly one shared declaration.
      for (Object& o : objects)
         exec_node_remove(&o.var->node);

      return true;
   }

   void finishReport()
   {
      rep.stats.originalWords = 0;
      rep.stats.packedWords = packedWords;
      rep.stats.objectCount = (int)objects.size();
      rep.stats.cutCount = cutCount;
      for (const Object& o : objects)
         rep.stats.originalWords += o.words;
      rep.objects.clear();
      for (const Object& o : objects)
         rep.objects.push_back({o.name, o.words, o.offset});
      std::sort(rep.objects.begin(), rep.objects.end(),
                [](const object_info& a, const object_info& b) { return a.name < b.name; });
   }

   void dumpDebug(const std::vector<const nir_instr*>& cutInstrs)
   {
      std::fprintf(stderr, "[shared_compaction] cuts=%d phases=%d packed=%d objects=%zu\n",
                   cutCount, phaseCount, packedWords, objects.size());
      for (size_t oi = 0; oi < objects.size(); ++oi) {
         const Object& o = objects[oi];
         std::fprintf(stderr, "[shared_compaction] object %s words=%d offset=%d accessPhases:",
                      o.name.c_str(), o.words, o.offset);
         for (int p : o.accessPhases)
            std::fprintf(stderr, " %d", p);
         std::fprintf(stderr, " occupancy:");
         for (int p = 0; p < phaseCount; ++p)
            if (occupancy[oi][p])
               std::fprintf(stderr, " %d", p);
         std::fprintf(stderr, "\n");
      }
      std::fprintf(stderr, "[shared_compaction] cut instructions:\n");
      for (const nir_instr* in : cutInstrs)
         nir_print_instr(in, stderr);
      std::fprintf(stderr, "[shared_compaction] rewritten NIR:\n");
      nir_print_shader(nir, stderr);
   }
};

} // namespace

bool compact_shared_storage(nir_shader* nir,
                           glslopt_target target,
                           glslopt_shader_type stage,
                           int glsl_version,
                           bool glsl_es,
                           bool had_version,
                           report& out)
{
   out = report{};
   if (!nir)
      return false;
   Compactor compactor(nir, out);
   return compactor.run(glsl_version, glsl_es, had_version, target, stage);
}

} // namespace glslopt_shared
