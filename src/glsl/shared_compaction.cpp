// Production implementation of shared-memory compaction; see
// shared_compaction.h and task_support/contract.md for the semantics.
//
// The pass runs on the production NIR right after glslopt_lower_nir(): helpers
// are inlined, the structured CFG is intact and values are still in SSA. It
// validates the supported shared object/address forms, proves which barriers
// are whole-workgroup cuts, builds a phase graph from block segments, derives
// object occupancies as reachability closures, lays the objects out with
// first-fit and rewrites every shared access onto one backing array.
#include "shared_compaction.h"

#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"
#include "compiler/nir/nir_deref.h"
#include "compiler/glsl_types.h"
#include "compiler/shader_enums.h"

#include <algorithm>
#include <limits.h>
#include <map>
#include <queue>
#include <set>
#include <string>
#include <vector>

namespace {

// ---------------------------------------------------------------------------
// shared object validation

struct shared_object {
   nir_variable* var;
   std::string name;
   int words;
   int offset = 0;
};

// Fail on any shared variable that is not a 1-D fixed-length scalar uint
// array, and on address (deref) uses the pass cannot rewrite as
// base + original index.
static bool
validate_shared_vars(nir_shader* nir, std::vector<shared_object>& objects,
                     std::string& error)
{
   nir_function_impl* impl = nir_shader_get_entrypoint(nir);

   nir_foreach_variable_in_shader(v, nir) {
      if (v->data.mode != nir_var_mem_shared)
         continue;
      if (!v->name || !*v->name) {
         error = "shared compaction: anonymous shared variables are not supported";
         return false;
      }
      const glsl_type* t = v->type;
      if (!glsl_type_is_array(t) || glsl_type_is_array(glsl_get_array_element(t)) ||
          glsl_type_is_unsized_array(t) ||
          glsl_get_base_type(glsl_without_array(t)) != GLSL_TYPE_UINT ||
          !glsl_type_is_scalar(glsl_get_array_element(t))) {
         error = std::string("shared compaction: only one-dimensional fixed-length "
                             "shared uint arrays are supported (variable '") + v->name + "')";
         return false;
      }
      unsigned length = glsl_get_length(t);
      if (length == 0 || length > (unsigned)INT_MAX) {
         error = std::string("shared compaction: invalid length for shared object '") + v->name + "'";
         return false;
      }
      objects.push_back({v, v->name, (int)length});
   }
   if (objects.empty())
      return true;

   // Local or uniform variables may reuse a name; they are not shared
   // objects and never reach this check because deref mode distinguishes
   // them. Duplicate shared names would make the catalog ambiguous.
   std::set<std::string> names;
   for (auto& o : objects) {
      if (!names.insert(o.name).second) {
         error = std::string("shared compaction: duplicate shared variable name '") + o.name + "'";
         return false;
      }
   }

   // Every shared-memory deref must root at a declared object through plain
   // array-index steps (no casts, structs, pointer arithmetic).
   nir_foreach_block(block, impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_deref)
            continue;
         nir_deref_instr* d = nir_instr_as_deref(instr);
         if (!nir_deref_mode_is(d, nir_var_mem_shared))
            continue;
         nir_deref_path path;
         nir_deref_path_init(&path, d, NULL);
         bool ok = false;
         if (path.path[0] && path.path[0]->deref_type == nir_deref_type_var) {
            nir_variable* root = path.path[0]->var;
            for (auto& o : objects) {
               if (o.var != root)
                  continue;
               ok = true;
               for (unsigned i = 1; path.path[i]; i++) {
                  if (path.path[i]->deref_type != nir_deref_type_array)
                     ok = false;
               }
            }
         }
         nir_deref_path_finish(&path);
         if (!ok) {
            error = "shared compaction: unsupported shared memory address use";
            return false;
         }
      }
   }

   // Every intrinsic touching a shared deref must be one of the accesses the
   // rewrite knows how to move onto the backing array.
   nir_foreach_block(block, impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;
         nir_intrinsic_instr* in = nir_instr_as_intrinsic(instr);
         unsigned nsrc = nir_intrinsic_infos[in->intrinsic].num_srcs;
         for (unsigned i = 0; i < nsrc; i++) {
            if (nir_src_is_deref(in->src[i]) &&
                nir_deref_mode_is(nir_src_as_deref(in->src[i]), nir_var_mem_shared)) {
               switch (in->intrinsic) {
               case nir_intrinsic_load_deref:
               case nir_intrinsic_store_deref:
               case nir_intrinsic_copy_deref:
               case nir_intrinsic_deref_atomic:
               case nir_intrinsic_deref_atomic_swap:
                  break;
               default:
                  error = "shared compaction: unsupported shared memory operation";
                  return false;
               }
            }
         }
      }
   }
   return true;
}

// Canonicalize local scalars into SSA so loop-carried and helper-local values
// take part in the uniformity proof. The contract explicitly allows SSA
// normalization before analysis; shared variables and the structured CFG are
// left untouched, and no user barrier or shared access is removed or moved.
static void
canonicalize_locals_to_ssa(nir_shader* nir)
{
   NIR_PASS(_, nir, nir_lower_vars_to_ssa);
   nir_index_ssa_defs(nir_shader_get_entrypoint(nir));
}

// ---------------------------------------------------------------------------
// workgroup-uniformity analysis
//
// Divergent roots: local/global invocation ids, helper/sample inputs, loads
// from shared/SSBO/function-temp memory, texture and image reads, atomic
// results and anything unknown. Uniform roots: constants, undefs, default
// uniforms/UBOs, WorkGroupID/NumWorkGroups and pure ALU/phi composition of
// uniform values. A phi additionally needs every enclosing if to be uniform,
// because its control selection is part of its value.

class uniformity {
public:
   explicit uniformity(nir_function_impl* impl) : impl(impl)
   {
      nir_index_ssa_defs(impl);
      uniform.assign(impl->ssa_alloc, 1); // start uniform, flip to divergent
      nir_foreach_block(block, impl)
         nir_foreach_instr(instr, block)
            if (nir_def* def = nir_instr_def(instr))
               defs.push_back(def);
   }

   // Monotone fixed point: values only move uniform -> divergent. Phi cycles
   // converge because the estimate can only shrink.
   void solve()
   {
      bool changed = true;
      int limit = (int)defs.size() + 4;
      for (int pass = 0; changed && pass < limit; pass++) {
         changed = false;
         for (nir_def* def : defs) {
            if (uniform[def->index] && !classify(def)) {
               uniform[def->index] = 0;
               changed = true;
            }
         }
      }
   }

   bool is_uniform(nir_def* def) const { return def && uniform[def->index]; }

   bool condition_uniform(const nir_src& src) const
   {
      return is_uniform(src.ssa);
   }

private:
   // Returns true when the def is provably uniform with the current state.
   bool classify(nir_def* def) const
   {
      nir_instr* instr = nir_def_instr(def);
      switch (instr->type) {
      case nir_instr_type_alu: {
         nir_alu_instr* alu = nir_instr_as_alu(instr);
         for (unsigned i = 0; i < nir_op_infos[alu->op].num_inputs; i++) {
            if (!is_uniform(alu->src[i].src.ssa))
               return false;
         }
         return true;
      }
      case nir_instr_type_load_const:
      case nir_instr_type_undef:
      case nir_instr_type_deref:
         return true;
      case nir_instr_type_phi: {
         nir_phi_instr* phi = nir_instr_as_phi(instr);
         nir_foreach_phi_src(src, phi) {
            if (!is_uniform(src->src.ssa))
               return false;
         }
         // The control selection is uniform only when every enclosing if is.
         for (nir_cf_node* node = phi->instr.block->cf_node.parent; node;
              node = node->parent) {
            if (node->type == nir_cf_node_if &&
                !condition_uniform(nir_cf_node_as_if(node)->condition))
               return false;
         }
         return true;
      }
      case nir_instr_type_intrinsic:
         return intrinsic_uniform(nir_instr_as_intrinsic(instr));
      default:
         return false; // tex, call, ...
      }
   }

   bool intrinsic_uniform(nir_intrinsic_instr* in) const
   {
      switch (in->intrinsic) {
      case nir_intrinsic_load_workgroup_id:
      case nir_intrinsic_load_base_workgroup_id:
      case nir_intrinsic_load_num_workgroups:
      case nir_intrinsic_load_workgroup_size:
      case nir_intrinsic_load_uniform:
      case nir_intrinsic_load_ubo:
      case nir_intrinsic_decl_reg:
         return true;
      case nir_intrinsic_load_deref: {
         nir_deref_instr* d = nir_src_as_deref(in->src[0]);
         nir_variable* v = nir_deref_instr_get_variable(d);
         if (!v)
            return false;
         nir_variable_mode mode = (nir_variable_mode)v->data.mode;
         return mode == nir_var_uniform || mode == nir_var_shader_in ||
                mode == nir_var_mem_ubo;
      }
      case nir_intrinsic_load_reg:
         return is_uniform(in->src[0].ssa);
      default:
         // Invocation ids, shared/SSBO/image loads, atomics, subgroup and
         // unknown intrinsics: possibly different between invocations.
         return false;
      }
   }

   nir_function_impl* impl;
   std::vector<nir_def*> defs;
   std::vector<unsigned char> uniform;
};

// A break/continue is workgroup-uniform when the nearest enclosing if nodes
// (up to the loop it exits) all have uniform conditions. An early return can
// skip every later barrier and is never acceptable.
static bool
jump_controlled_uniform(nir_instr* jump, nir_cf_node* loop_node,
                        const uniformity& uni)
{
   nir_jump_instr* j = nir_instr_as_jump(jump);
   if (j->type == nir_jump_return)
      return false;
   for (nir_cf_node* node = jump->block->cf_node.parent; node && node != loop_node;
        node = node->parent) {
      if (node->type == nir_cf_node_if &&
          !uni.condition_uniform(nir_cf_node_as_if(node)->condition))
         return false;
   }
   return true;
}

// Every invocation reaches the barrier only when no divergent if or
// divergent loop exit controls the block it lives in.
static bool
barrier_uniform(nir_block* block, const uniformity& uni)
{
   for (nir_cf_node* node = block->cf_node.parent; node; node = node->parent) {
      if (node->type == nir_cf_node_if) {
         if (!uni.condition_uniform(nir_cf_node_as_if(node)->condition))
            return false;
      } else if (node->type == nir_cf_node_loop) {
         nir_loop* loop = nir_cf_node_as_loop(node);
         nir_foreach_block_in_cf_node(b, &loop->cf_node) {
            nir_foreach_instr(instr, b) {
               if (instr->type == nir_instr_type_jump &&
                   !jump_controlled_uniform(instr, &loop->cf_node, uni))
                  return false;
            }
         }
      }
   }
   return true;
}

// ---------------------------------------------------------------------------
// block segments, cuts and the phase graph

struct barrier_site {
   nir_instr* instr;
   nir_block* block;
};

struct dsu {
   explicit dsu(unsigned n) : parent(n)
   {
      for (unsigned i = 0; i < n; i++)
         parent[i] = i;
   }
   unsigned find(unsigned x) { return parent[x] == x ? x : parent[x] = find(parent[x]); }
   void unite(unsigned a, unsigned b) { parent[find(a)] = find(b); }
   std::vector<unsigned> parent;
};

struct phase_graph {
   std::vector<std::set<int>> succ; // directed edges, cut edges retained
   std::vector<std::set<int>> pred;
};

// Barrier() in GLSL 430 compute lowers to an execution barrier with at least
// workgroup execution scope, workgroup memory scope, shared AcquireRelease
// semantics. A plain memoryBarrierShared() has no execution scope and is not
// a cut.
static bool
is_cut_barrier(nir_intrinsic_instr* in)
{
   if (in->intrinsic != nir_intrinsic_barrier)
      return false;
   return nir_intrinsic_execution_scope(in) >= SCOPE_WORKGROUP &&
          nir_intrinsic_memory_scope(in) >= SCOPE_WORKGROUP &&
          (nir_intrinsic_memory_semantics(in) & NIR_MEMORY_ACQ_REL) == NIR_MEMORY_ACQ_REL &&
          (nir_intrinsic_memory_modes(in) & nir_var_mem_shared);
}

struct layout_analysis {
   nir_function_impl* impl;
   std::vector<barrier_site> barriers;
   std::vector<unsigned> segment_of_block; // first segment id of each block
   std::vector<unsigned> segment_count;   // segments in each block
   unsigned total_segments = 0;
   std::vector<int> region_of_segment;
   int region_count = 0;
   phase_graph graph;

   explicit layout_analysis(nir_function_impl* impl) : impl(impl) {}

   bool build(const uniformity& uni, std::string& error)
   {
      nir_index_blocks(impl);
      unsigned nb = impl->num_blocks;
      segment_of_block.assign(nb, 0);
      segment_count.assign(nb, 0);
      std::vector<unsigned char> starts_with_cut(nb, 0);
      std::vector<unsigned char> ends_with_cut(nb, 0);

      // A block with k proven cuts is split into k+1 segments. Barriers that
      // cannot be proven uniform stay inside their segment (no cut).
      nir_foreach_block(block, impl) {
         unsigned cuts = 0;
         nir_instr* first_instr = nir_block_first_instr(block);
         nir_instr* last_instr = nir_block_last_instr(block);
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic ||
                nir_instr_as_intrinsic(instr)->intrinsic != nir_intrinsic_barrier)
               continue;
            nir_intrinsic_instr* in = nir_instr_as_intrinsic(instr);
            if (!is_cut_barrier(in) || !barrier_uniform(block, uni))
               continue;
            barriers.push_back({instr, block});
            if (instr == first_instr)
               starts_with_cut[block->index] = 1;
            if (instr == last_instr)
               ends_with_cut[block->index] = 1;
            cuts++;
         }
         segment_of_block[block->index] = total_segments;
         segment_count[block->index] = cuts + 1;
         total_segments += cuts + 1;
      }

      dsu sets(total_segments);
      struct edge { unsigned from, to; bool cut; };
      std::vector<edge> edges;

      // Intra-block: every proven cut separates its two neighboring segments.
      nir_foreach_block(block, impl) {
         unsigned first = segment_of_block[block->index];
         for (unsigned i = 0; i + 1 < segment_count[block->index]; i++)
            edges.push_back({first + i, first + i + 1, true});
      }
      // CFG edges: cut when the source block ends in a cut barrier or the
      // destination block begins with one. Otherwise the two segments belong
      // to the same phase and get unioned.
      nir_foreach_block(block, impl) {
         unsigned last_seg = segment_of_block[block->index] +
                             segment_count[block->index] - 1;
         for (unsigned s = 0; s < 2; s++) {
            nir_block* succ = block->successors[s];
            // The function end_block sits outside the cf tree (its index is
            // num_blocks) and has no segment; edges into it terminate.
            if (!succ || succ == impl->end_block)
               continue;
            unsigned first_succ = segment_of_block[succ->index];
            bool cut = ends_with_cut[block->index] ||
                       starts_with_cut[succ->index];
            edges.push_back({last_seg, first_succ, cut});
         }
      }

      for (auto& e : edges) {
         if (!e.cut)
            sets.unite(e.from, e.to);
      }

      // Assign compact region ids by DSU root.
      std::map<unsigned, int> root_to_region;
      region_of_segment.assign(total_segments, -1);
      for (unsigned i = 0; i < total_segments; i++) {
         unsigned root = sets.find(i);
         auto it = root_to_region.find(root);
         if (it == root_to_region.end()) {
            root_to_region[root] = region_count;
            region_of_segment[i] = region_count++;
         } else {
            region_of_segment[i] = it->second;
         }
      }
      graph.succ.assign(region_count, {});
      graph.pred.assign(region_count, {});
      for (auto& e : edges) {
         int rf = region_of_segment[e.from], rt = region_of_segment[e.to];
         if (rf == rt)
            continue; // internal to one phase
         if (graph.succ[rf].insert(rt).second)
            graph.pred[rt].insert(rf);
      }
      return true;
   }

   int region_of_instr(nir_instr* instr)
   {
      nir_block* block = instr->block;
      unsigned seg = segment_of_block[block->index];
      nir_foreach_instr(it, block) {
         if (it == instr)
            break;
         if (it->type == nir_instr_type_intrinsic &&
             nir_instr_as_intrinsic(it)->intrinsic == nir_intrinsic_barrier) {
            for (auto& site : barriers) {
               if (site.instr == it) {
                  seg++;
                  break;
               }
            }
         }
      }
      return region_of_segment[seg];
   }
};

// ---------------------------------------------------------------------------
// occupancy: reachability closure over the phase graph, back edges included

static std::set<int>
reverse_reachable(const phase_graph& graph, const std::set<int>& targets)
{
   std::set<int> seen = targets;
   std::queue<int> work;
   for (int t : targets)
      work.push(t);
   while (!work.empty()) {
      int r = work.front();
      work.pop();
      for (int p : graph.pred[r]) {
         if (seen.insert(p).second)
            work.push(p);
      }
   }
   return seen;
}

static std::set<int>
occupancy(const phase_graph& graph, const std::set<int>& access_regions)
{
   if (access_regions.empty())
      return {};
   // Regions from which some access region is reachable (zero-length paths
   // included, so an access region always qualifies).
   std::set<int> reaches_access = reverse_reachable(graph, access_regions);
   std::set<int> occupied;
   std::queue<int> work;
   std::set<int> visited;
   for (int s : access_regions) {
      work.push(s);
      visited.insert(s);
   }
   while (!work.empty()) {
      int r = work.front();
      work.pop();
      if (reaches_access.count(r))
         occupied.insert(r);
      for (int n : graph.succ[r]) {
         if (visited.insert(n).second)
            work.push(n);
      }
   }
   return occupied;
}

// ---------------------------------------------------------------------------
// first-fit layout

struct placed_interval {
   int offset, words;
};

static bool
layout_objects(std::vector<shared_object>& objects,
               const std::vector<std::set<int>>& occupancies, int64_t& packed,
               std::string& error)
{
   std::vector<size_t> order(objects.size());
   for (size_t i = 0; i < objects.size(); i++)
      order[i] = i;
   // words descending, original name byte-wise ascending
   std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
      if (objects[a].words != objects[b].words)
         return objects[a].words > objects[b].words;
      return objects[a].name < objects[b].name;
   });

   std::vector<placed_interval> placed(objects.size(), {-1, 0});
   packed = 0;
   for (size_t idx : order) {
      int64_t words = objects[idx].words;
      // Lowest-offset first-fit: try 0, then every placed interval's end.
      std::vector<int> candidates = {0};
      for (size_t j : order)
         if (placed[j].offset >= 0)
            candidates.push_back(placed[j].offset + placed[j].words);
      std::sort(candidates.begin(), candidates.end());
      candidates.erase(std::unique(candidates.begin(), candidates.end()),
                       candidates.end());

      auto interferes = [&](size_t a, size_t b) {
         for (int r : occupancies[a])
            if (occupancies[b].count(r))
               return true;
         return false;
      };

      bool fit = false;
      for (int off : candidates) {
         bool ok = true;
         for (size_t j : order) {
            if (placed[j].offset < 0 || !interferes(idx, j))
               continue;
            int64_t end_new = (int64_t)off + words;
            int64_t end_j = (int64_t)placed[j].offset + placed[j].words;
            if (off < end_j && placed[j].offset < end_new) {
               ok = false;
               break;
            }
         }
         if (!ok)
            continue;
         objects[idx].offset = off;
         placed[idx] = {off, (int)words};
         packed = std::max(packed, (int64_t)off + words);
         fit = true;
         break;
      }
      if (!fit) {
         error = "shared compaction: layout failed";
         return false;
      }
      if (packed > INT_MAX) {
         error = "shared compaction: packed shared storage exceeds INT_MAX words";
         return false;
      }
   }
   return true;
}

// ---------------------------------------------------------------------------
// rewriting onto the single backing array

static std::string
backing_name(nir_shader* nir)
{
   std::set<std::string> used;
   nir_foreach_variable_in_shader(v, nir)
      if (v->name)
         used.insert(v->name);
   nir_foreach_function_impl(impl, nir)
      nir_foreach_function_temp_variable(v, impl)
         if (v->name)
            used.insert(v->name);
   std::string base = "_glslopt_shared_pack";
   std::string name = base;
   for (int n = 1; used.count(name); n++)
      name = base + "_" + std::to_string(n);
   return name;
}

static bool
rewrite_accesses(nir_shader* nir, nir_function_impl* impl,
                 const std::vector<shared_object>& objects,
                 nir_variable* backing, std::string& error)
{
   std::map<nir_variable*, const shared_object*> by_var;
   for (auto& o : objects)
      by_var[o.var] = &o;

   nir_builder b = nir_builder_create(impl);
   nir_foreach_block_safe(block, impl) {
      nir_foreach_instr_safe(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;
         nir_intrinsic_instr* in = nir_instr_as_intrinsic(instr);
         unsigned nsrc = nir_intrinsic_infos[in->intrinsic].num_srcs;
         for (unsigned i = 0; i < nsrc; i++) {
            if (!nir_src_is_deref(in->src[i]))
               continue;
            nir_deref_instr* d = nir_src_as_deref(in->src[i]);
            if (!nir_deref_mode_is(d, nir_var_mem_shared))
               continue;
            nir_deref_path path;
            nir_deref_path_init(&path, d, NULL);
            nir_variable* root = path.path[0]->var;
            auto it = by_var.find(root);
            if (it == by_var.end()) {
               nir_deref_path_finish(&path);
               error = "shared compaction: internal error, unknown shared root";
               return false;
            }
            const shared_object* obj = it->second;
            // Validation guaranteed var + exactly one array-index level.
            nir_deref_instr* index_deref = nullptr;
            for (unsigned k = 1; path.path[k]; k++)
               index_deref = path.path[k];
            if (!index_deref || index_deref->deref_type != nir_deref_type_array) {
               nir_deref_path_finish(&path);
               error = "shared compaction: internal error, non-array shared address";
               return false;
            }
            nir_def* index = index_deref->arr.index.ssa;
            nir_deref_path_finish(&path);

            b.cursor = nir_before_instr(instr);
            nir_deref_instr* base = nir_build_deref_var(&b, backing);
            if (index->bit_size != base->def.bit_size)
               index = nir_u2uN(&b, index, base->def.bit_size);
            nir_def* shifted = obj->offset == 0 ? index :
                              nir_iadd_imm(&b, index, obj->offset);
            nir_deref_instr* nd = nir_build_deref_array(&b, base, shifted);
            nir_src_rewrite(&in->src[i], &nd->def);
         }
      }
   }
   nir_progress(true, impl, nir_metadata_control_flow);
   return true;
}

} // namespace

// ---------------------------------------------------------------------------
// public entry point

bool
glslopt_compact_shared(nir_shader* nir, glslopt_shared_compaction& out,
                       std::string& error)
{
   out = {};
   nir_function_impl* impl = nir_shader_get_entrypoint(nir);
   if (!impl) {
      error = "shared compaction: shader has no entry point";
      return false;
   }

   canonicalize_locals_to_ssa(nir);

   std::vector<shared_object> objects;
   if (!validate_shared_vars(nir, objects, error))
      return false;

   out.ran = true;
   if (objects.empty()) {
      out.stats = {0, 0, 0, 0};
      return true;
   }

   uniformity uni(impl);
   uni.solve();

   layout_analysis analysis(impl);
   if (!analysis.build(uni, error))
      return false;

   // Collect the access region of every object: loads, stores, atomics and
   // both sides of copies, including accesses hidden behind dynamic indices.
   std::vector<std::set<int>> access_regions(objects.size());
   std::map<nir_variable*, size_t> index_by_var;
   for (size_t i = 0; i < objects.size(); i++)
      index_by_var[objects[i].var] = i;

   nir_foreach_block(block, impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;
         nir_intrinsic_instr* in = nir_instr_as_intrinsic(instr);
         unsigned nsrc = nir_intrinsic_infos[in->intrinsic].num_srcs;
         for (unsigned i = 0; i < nsrc; i++) {
            if (!nir_src_is_deref(in->src[i]))
               continue;
            nir_deref_instr* d = nir_src_as_deref(in->src[i]);
            if (!nir_deref_mode_is(d, nir_var_mem_shared))
               continue;
            nir_variable* root = nir_deref_instr_get_variable(d);
            auto it = index_by_var.find(root);
            if (it == index_by_var.end()) {
               error = "shared compaction: internal error, uncatalogued shared access";
               return false;
            }
            access_regions[it->second].insert(analysis.region_of_instr(instr));
         }
      }
   }

   // Occupancy closure per object.
   std::vector<std::set<int>> occupancies(objects.size());
   for (size_t i = 0; i < objects.size(); i++)
      occupancies[i] = occupancy(analysis.graph, access_regions[i]);

   int64_t original = 0;
   for (auto& o : objects)
      original += o.words;
   if (original > INT_MAX) {
      error = "shared compaction: original shared storage exceeds INT_MAX words";
      return false;
   }
   int64_t packed = 0;
   if (!layout_objects(objects, occupancies, packed, error))
      return false;

   // One positive fixed-length backing array; its name avoids every user
   // declaration (and the gl_ reserved prefix).
   std::string name = backing_name(nir);
   const glsl_type* packed_type =
      glsl_array_type(glsl_uint_type(), (unsigned)packed, 0);
   nir_variable* backing =
      nir_variable_create(nir, nir_var_mem_shared, packed_type, name.c_str());

   if (!rewrite_accesses(nir, impl, objects, backing, error))
      return false;

   // The old deref chains are now dead; drop them before removing the vars.
   nir_index_ssa_defs(impl);
   NIR_PASS(_, nir, nir_opt_dce);

   nir_foreach_variable_in_shader_safe(v, nir) {
      if (v->data.mode != nir_var_mem_shared || v == backing)
         continue;
      bool known = false;
      for (auto& o : objects)
         known |= o.var == v;
      if (!known)
         continue;
      // No deref may reference the removed variable anymore.
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_deref)
               continue;
            nir_deref_instr* d = nir_instr_as_deref(instr);
            if (d->deref_type == nir_deref_type_var && d->var == v) {
               error = "shared compaction: internal error, stale shared deref";
               return false;
            }
         }
      }
      v->data.mode = (nir_variable_mode)0;
      exec_node_remove(&v->node);
   }

   nir_validate_shader(nir, "glsl-optimizer: after shared compaction");

   // Emit the owned catalog, original names sorted byte-wise.
   std::vector<size_t> sorted(objects.size());
   for (size_t i = 0; i < objects.size(); i++)
      sorted[i] = i;
   std::sort(sorted.begin(), sorted.end(),
             [&](size_t a, size_t b) { return objects[a].name < objects[b].name; });
   for (size_t i : sorted) {
      out.objects.push_back({objects[i].name, objects[i].words,
                             objects[i].offset});
   }
   out.stats.originalWords = (int)original;
   out.stats.packedWords = (int)packed;
   out.stats.objectCount = (int)objects.size();
   out.stats.cutCount = (int)analysis.barriers.size();
   out.backing_name = name;
   return true;
}
