#include "tiny_obj_strips.h"

#include <cstdint>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace tinyobj {

namespace {

struct StripTriangle {
  uint32_t vertex[3];  // render vertex ids (into StripMesh::vertices)
  uint32_t shape;      // source shape index
  uint32_t face;       // source OBJ `f` id within that shape
  int material;        // material id (-1 when none)
};

struct TripleKey {
  int v;
  int vt;
  int vn;

  bool operator==(const TripleKey &other) const {
    return v == other.v && vt == other.vt && vn == other.vn;
  }
};

struct TripleKeyHash {
  std::size_t operator()(const TripleKey &k) const {
    // Mix the three (possibly -1) indices into one size_t. A -1 attribute is
    // shifted to 0 so it keeps a distinct identity from real index 0.
    std::size_t h = static_cast<std::size_t>(k.v + 1);
    h = h * 1000003u + static_cast<std::size_t>(k.vt + 1);
    h = h * 1000003u + static_cast<std::size_t>(k.vn + 1);
    return h;
  }
};

static inline uint64_t EdgeKey(uint32_t a, uint32_t b) {
  if (a > b) {
    uint32_t t = a;
    a = b;
    b = t;
  }
  return (static_cast<uint64_t>(a) << 32) | static_cast<uint64_t>(b);
}

// True when (a, b, c) is a cyclic rotation of (x, y, z). A reflection returns
// false, so a strip joined through this test can never reverse winding.
static inline bool SameCyclicOrder(uint32_t a, uint32_t b, uint32_t c,
                                   uint32_t x, uint32_t y, uint32_t z) {
  return (a == x && b == y && c == z) || (a == y && b == z && c == x) ||
         (a == z && b == x && c == y);
}

// Locate the corner of triangle `tri` that is neither `e0` nor `e1`.
static inline uint32_t ThirdCorner(const StripTriangle &tri, uint32_t e0,
                                   uint32_t e1) {
  for (int k = 0; k < 3; ++k) {
    if (tri.vertex[k] != e0 && tri.vertex[k] != e1) return tri.vertex[k];
  }
  return tri.vertex[0];  // unreachable for validated, non-degenerate triangles
}

}  // namespace

bool build_strips(const attrib_t &attrib,
                  const std::vector<shape_t> &shapes, StripMesh &out,
                  std::string *err) {
  StripMesh result;

  const size_t num_positions = attrib.vertices.size() / 3;
  const size_t num_texcoords = attrib.texcoords.size() / 2;
  const size_t num_normals = attrib.normals.size() / 3;

  std::unordered_map<TripleKey, uint32_t, TripleKeyHash> vertex_ids;
  std::vector<StripTriangle> triangles;

  size_t total_faces = 0;
  for (size_t s = 0; s < shapes.size(); ++s) {
    total_faces += shapes[s].mesh.num_face_vertices.size();
  }
  triangles.reserve(total_faces);
  vertex_ids.reserve(total_faces * 3);

  // ----------------------------------------------------------------------
  // Pass 1: validate the input and flatten every triangle corner into a
  // deduplicated (position, texcoord, normal) render vertex table.
  // ----------------------------------------------------------------------
  for (size_t s = 0; s < shapes.size(); ++s) {
    const mesh_t &mesh = shapes[s].mesh;
    const size_t face_count = mesh.num_face_vertices.size();

    if (mesh.indices.size() != face_count * 3) {
      if (err) {
        *err = "shape " + std::to_string(s) +
               ": index count is not 3 per face (input is not triangulated)";
      }
      return false;
    }
    if (!mesh.material_ids.empty() &&
        mesh.material_ids.size() != face_count) {
      if (err) {
        *err = "shape " + std::to_string(s) +
               ": material_ids count does not match face count";
      }
      return false;
    }
    if (!mesh.source_face_ids.empty() &&
        mesh.source_face_ids.size() != face_count) {
      if (err) {
        *err = "shape " + std::to_string(s) +
               ": source_face_ids count does not match face count";
      }
      return false;
    }

    for (size_t f = 0; f < face_count; ++f) {
      if (mesh.num_face_vertices[f] != 3u) {
        if (err) {
          *err = "shape " + std::to_string(s) + " face " +
                 std::to_string(f) + ": " +
                 std::to_string(mesh.num_face_vertices[f]) +
                 " corners (input is not triangulated)";
        }
        return false;
      }

      StripTriangle tri;
      tri.shape = static_cast<uint32_t>(s);
      tri.face = mesh.source_face_ids.empty()
                     ? static_cast<uint32_t>(f)
                     : mesh.source_face_ids[f];
      tri.material = mesh.material_ids.empty() ? -1 : mesh.material_ids[f];

      for (int k = 0; k < 3; ++k) {
        const index_t &corner = mesh.indices[3 * f + k];

        if (corner.vertex_index < 0 ||
            static_cast<size_t>(corner.vertex_index) >= num_positions) {
          if (err) {
            *err = "shape " + std::to_string(s) + " face " +
                   std::to_string(f) + " corner " + std::to_string(k) +
                   ": position index out of range";
          }
          return false;
        }
        if (corner.texcoord_index < -1 ||
            (corner.texcoord_index >= 0 &&
             static_cast<size_t>(corner.texcoord_index) >= num_texcoords)) {
          if (err) {
            *err = "shape " + std::to_string(s) + " face " +
                   std::to_string(f) + " corner " + std::to_string(k) +
                   ": texcoord index out of range";
          }
          return false;
        }
        if (corner.normal_index < -1 ||
            (corner.normal_index >= 0 &&
             static_cast<size_t>(corner.normal_index) >= num_normals)) {
          if (err) {
            *err = "shape " + std::to_string(s) + " face " +
                   std::to_string(f) + " corner " + std::to_string(k) +
                   ": normal index out of range";
          }
          return false;
        }

        const TripleKey key = {corner.vertex_index, corner.texcoord_index,
                               corner.normal_index};
        std::unordered_map<TripleKey, uint32_t, TripleKeyHash>::iterator it =
            vertex_ids.find(key);
        if (it == vertex_ids.end()) {
          // UINT32_MAX is reserved for primitive restart.
          if (result.vertices.size() >=
              std::numeric_limits<uint32_t>::max()) {
            if (err) {
              *err = "shape " + std::to_string(s) + " face " +
                     std::to_string(f) +
                     ": too many render vertices for uint32_t indices";
            }
            return false;
          }
          const uint32_t id =
              static_cast<uint32_t>(result.vertices.size());
          vertex_ids.insert(std::make_pair(key, id));
          result.vertices.push_back(corner);
          tri.vertex[k] = id;
        } else {
          tri.vertex[k] = it->second;
        }
      }

      // Reject zero-area faces: a repeated or collinear corner leaves edge
      // orientation (and therefore strip winding) undefined.
      const real_t *p0 =
          &attrib.vertices[3 * mesh.indices[3 * f + 0].vertex_index];
      const real_t *p1 =
          &attrib.vertices[3 * mesh.indices[3 * f + 1].vertex_index];
      const real_t *p2 =
          &attrib.vertices[3 * mesh.indices[3 * f + 2].vertex_index];
      const real_t e1x = p1[0] - p0[0];
      const real_t e1y = p1[1] - p0[1];
      const real_t e1z = p1[2] - p0[2];
      const real_t e2x = p2[0] - p0[0];
      const real_t e2y = p2[1] - p0[1];
      const real_t e2z = p2[2] - p0[2];
      const real_t cx = e1y * e2z - e1z * e2y;
      const real_t cy = e1z * e2x - e1x * e2z;
      const real_t cz = e1x * e2y - e1y * e2x;
      if (cx == real_t(0) && cy == real_t(0) && cz == real_t(0)) {
        if (err) {
          *err = "shape " + std::to_string(s) + " face " +
                 std::to_string(f) + ": zero-area triangle";
        }
        return false;
      }

      triangles.push_back(tri);
    }
  }

  if (triangles.size() >= std::numeric_limits<uint32_t>::max()) {
    if (err) *err = "too many triangles for uint32_t source face ids";
    return false;
  }

  // ----------------------------------------------------------------------
  // Pass 2: per shape, count position edges. A position edge shared by three
  // or more faces can never extend a strip, even when two of the faces happen
  // to carry identical render triples on that edge.
  // ----------------------------------------------------------------------
  std::vector<std::unordered_set<uint64_t> > blocked_edges(shapes.size());
  for (size_t s = 0; s < shapes.size(); ++s) {
    const mesh_t &mesh = shapes[s].mesh;
    std::unordered_map<uint64_t, unsigned int> counts;
    counts.reserve(mesh.num_face_vertices.size() * 3);
    for (size_t f = 0; f < mesh.num_face_vertices.size(); ++f) {
      const index_t *corners = &mesh.indices[3 * f];
      for (int e = 0; e < 3; ++e) {
        const uint32_t a =
            static_cast<uint32_t>(corners[e].vertex_index);
        const uint32_t b =
            static_cast<uint32_t>(corners[(e + 1) % 3].vertex_index);
        if (++counts[EdgeKey(a, b)] >= 3u) {
          blocked_edges[s].insert(EdgeKey(a, b));
        }
      }
    }
  }

  // ----------------------------------------------------------------------
  // Pass 3: build strips. Triangles were flattened in shape/face order, so a
  // contiguous run with the same (shape, material) is one join domain.
  // ----------------------------------------------------------------------
  std::vector<bool> consumed(triangles.size(), false);
  // Allocated once; each run only touches entries in [run_begin, run_end).
  std::vector<std::vector<uint32_t> > neighbors(triangles.size());
  result.indices.reserve(triangles.size() * 3 + triangles.size());
  result.source_faces.reserve(triangles.size());

  size_t run_begin = 0;
  while (run_begin < triangles.size()) {
    size_t run_end = run_begin + 1;
    while (run_end < triangles.size() &&
           triangles[run_end].shape == triangles[run_begin].shape &&
           triangles[run_end].material == triangles[run_begin].material) {
      ++run_end;
    }
    const uint32_t run_shape = triangles[run_begin].shape;
    const std::unordered_set<uint64_t> &blocked = blocked_edges[run_shape];

    // Render-edge adjacency: an edge is joinable only when exactly two
    // triangles use it and its underlying position edge is not blocked.
    std::unordered_map<uint64_t, std::vector<uint32_t> > edge_tris;
    edge_tris.reserve((run_end - run_begin) * 3);
    for (size_t t = run_begin; t < run_end; ++t) {
      const StripTriangle &tri = triangles[t];
      for (int e = 0; e < 3; ++e) {
        const uint32_t ra = tri.vertex[e];
        const uint32_t rb = tri.vertex[(e + 1) % 3];
        const index_t &ca = result.vertices[ra];
        const index_t &cb = result.vertices[rb];
        const uint64_t pedge = EdgeKey(
            static_cast<uint32_t>(ca.vertex_index),
            static_cast<uint32_t>(cb.vertex_index));
        if (blocked.count(pedge)) continue;  // 3+ faces share this edge
        edge_tris[EdgeKey(ra, rb)].push_back(static_cast<uint32_t>(t));
      }
    }

    for (std::unordered_map<uint64_t,
                            std::vector<uint32_t> >::const_iterator it =
             edge_tris.begin();
         it != edge_tris.end(); ++it) {
      if (it->second.size() != 2) continue;  // seam split or open edge
      const uint32_t a = it->second[0];
      const uint32_t b = it->second[1];
      neighbors[a].push_back(b);
      neighbors[b].push_back(a);
    }

    // Greedy walk used both for probing seed rotations and for emitting. It
    // extends only through the strip's back edge and accepts a neighbor only
    // when the cyclic (never reflected) ordering preserves source winding.
    class WalkState {
     public:
      std::vector<uint32_t> tris;
      std::vector<uint32_t> verts;
    };

    const auto simulate_walk = [&](uint32_t seed_tri, int rotation,
                                   const std::vector<bool> &global_consumed,
                                   WalkState *walk) -> void {
      walk->tris.clear();
      walk->verts.clear();
      const StripTriangle &seed = triangles[seed_tri];
      walk->tris.push_back(seed_tri);
      for (int k = 0; k < 3; ++k) {
        walk->verts.push_back(seed.vertex[(rotation + k) % 3]);
      }
      std::unordered_set<uint32_t> used;
      used.insert(seed_tri);

      for (;;) {
        const uint32_t cur = walk->tris.back();
        uint32_t best = std::numeric_limits<uint32_t>::max();
        const std::vector<uint32_t> &cands = neighbors[cur];
        for (size_t i = 0; i < cands.size(); ++i) {
          const uint32_t nb = cands[i];
          if (nb < run_begin || nb >= run_end || global_consumed[nb] ||
              used.count(nb)) {
            continue;
          }

          const StripTriangle &ntri = triangles[nb];
          const uint32_t edge_a = walk->verts[walk->verts.size() - 2];
          const uint32_t edge_b = walk->verts.back();

          // The neighbor must actually contain the strip's back edge.
          bool has_edge = false;
          for (int e = 0; e < 3; ++e) {
            const uint32_t a = ntri.vertex[e];
            const uint32_t b = ntri.vertex[(e + 1) % 3];
            if ((a == edge_a && b == edge_b) ||
                (a == edge_b && b == edge_a)) {
              has_edge = true;
              break;
            }
          }
          if (!has_edge) continue;

          const uint32_t w = ThirdCorner(ntri, edge_a, edge_b);
          // Strip parity: even-indexed triangles keep the edge order, odd
          // ones traverse it backwards.
          const bool ok =
              (walk->tris.size() % 2) == 0
                  ? SameCyclicOrder(edge_a, edge_b, w, ntri.vertex[0],
                                    ntri.vertex[1], ntri.vertex[2])
                  : SameCyclicOrder(w, edge_b, edge_a, ntri.vertex[0],
                                    ntri.vertex[1], ntri.vertex[2]);
          if (ok && (best == std::numeric_limits<uint32_t>::max() ||
                     nb < best)) {
            best = nb;
          }
        }
        if (best == std::numeric_limits<uint32_t>::max()) break;

        used.insert(best);
        walk->tris.push_back(best);
        walk->verts.push_back(ThirdCorner(
            triangles[best], walk->verts[walk->verts.size() - 2],
            walk->verts.back()));
      }
    };

    // Grow one strip at a time from the lowest unused triangle.
    for (size_t start = run_begin; start < run_end; ++start) {
      if (consumed[start]) continue;

      // Probe to an endpoint of the adjacency chain without consuming
      // anything, so a long compatible bar always becomes one strip rather
      // than two pieces meeting at the lowest-indexed triangle.
      uint32_t endpoint = static_cast<uint32_t>(start);
      {
        std::unordered_set<uint32_t> probe_seen;
        uint32_t prev = std::numeric_limits<uint32_t>::max();
        probe_seen.insert(endpoint);
        for (;;) {
          uint32_t next = std::numeric_limits<uint32_t>::max();
          const std::vector<uint32_t> &cands = neighbors[endpoint];
          for (size_t i = 0; i < cands.size(); ++i) {
            const uint32_t nb = cands[i];
            if (nb == prev || probe_seen.count(nb)) continue;
            if (next == std::numeric_limits<uint32_t>::max() || nb < next) {
              next = nb;
            }
          }
          if (next == std::numeric_limits<uint32_t>::max()) break;
          prev = endpoint;
          endpoint = next;
          probe_seen.insert(endpoint);
        }
      }

      // The endpoint's three cyclic rotations place each of its edges at the
      // tail; exactly the rotation matching the chain's parity phase walks
      // the whole bar, so keep the longest (ties: smallest rotation).
      WalkState best_walk;
      WalkState trial;
      for (int rotation = 0; rotation < 3; ++rotation) {
        simulate_walk(endpoint, rotation, consumed, &trial);
        if (trial.tris.size() > best_walk.tris.size()) {
          best_walk.tris = trial.tris;
          best_walk.verts = trial.verts;
        }
      }

      for (size_t i = 0; i < best_walk.tris.size(); ++i) {
        consumed[best_walk.tris[i]] = true;
      }
      if (!result.indices.empty()) {
        result.indices.push_back(kStripRestartIndex);
      }
      for (size_t i = 0; i < best_walk.verts.size(); ++i) {
        result.indices.push_back(best_walk.verts[i]);
      }
      for (size_t i = 0; i < best_walk.tris.size(); ++i) {
        result.source_faces.push_back(std::make_pair(
            triangles[best_walk.tris[i]].shape,
            triangles[best_walk.tris[i]].face));
      }
    }

    run_begin = run_end;
  }

  out.indices.swap(result.indices);
  out.vertices.swap(result.vertices);
  out.source_faces.swap(result.source_faces);
  return true;
}

}  // namespace tinyobj
