#include "tiny_obj_strips.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <iostream>
#include <limits>
#include <map>
#include <tuple>
#include <utility>
#include <vector>

namespace tinyobj {

namespace {

struct StripTriangle {
  // Render vertex ids (into StripMesh::vertices), keeping the source face's
  // corner order so the original winding is preserved.
  uint32_t corner[3];
  int material_id;
  uint32_t shape_id;
  uint32_t source_face;
  int position[3];
};

struct EdgeKey {
  uint32_t lo;
  uint32_t hi;

  bool operator<(const EdgeKey &other) const {
    if (lo != other.lo) return lo < other.lo;
    return hi < other.hi;
  }
};

EdgeKey MakeEdge(uint32_t a, uint32_t b) {
  EdgeKey e;
  if (a < b) {
    e.lo = a;
    e.hi = b;
  } else {
    e.lo = b;
    e.hi = a;
  }
  return e;
}

void ReportError(const std::string &message) {
  std::cerr << "tinyobj::build_strips: " << message << std::endl;
}

// Returns the side (0..2) of triangle `tri` whose static neighbor link points
// at triangle `neighbor`, or -1 when there is no such link.
int SideFacing(const std::vector<std::array<int, 3> > &neighbor, int tri,
               int neighbor_tri) {
  for (int side = 0; side < 3; ++side) {
    if (neighbor[tri][side] == neighbor_tri) return side;
  }
  return -1;
}

}  // namespace

bool build_strips(const attrib_t &attrib,
                  const std::vector<shape_t> &shapes, StripMesh &out) {
  StripMesh result;

  // Render vertex deduplication table. std::map keeps every decision below
  // independent of hash ordering, so a fixed input always produces the same
  // strip order. The full triple is the identity, so a -1 uv/normal index is
  // just another distinct value rather than a wildcard.
  std::map<std::tuple<int, int, int>, uint32_t> vertex_table;

  // All triangles, grouped into contiguous shape/material runs.
  std::vector<StripTriangle> triangles;

  // Position-indexed edge usage, counted per shape. Edges reached from three
  // or more faces must never extend a strip even when two of the faces happen
  // to share full render vertices.
  std::vector<std::map<EdgeKey, unsigned int> > position_edge_count(
      shapes.size());

  const size_t num_positions = attrib.vertices.size() / 3;
  const size_t num_normals = attrib.normals.size() / 3;
  const size_t num_texcoords = attrib.texcoords.size() / 2;

  for (size_t s = 0; s < shapes.size(); ++s) {
    const mesh_t &mesh = shapes[s].mesh;
    const size_t face_count = mesh.num_face_vertices.size();

    if (mesh.indices.size() != face_count * 3) {
      ReportError("shape " + std::to_string(s) +
                  ": index count is not three times the face count (input "
                  "must be triangulated)");
      return false;
    }

    if (!mesh.material_ids.empty() &&
        mesh.material_ids.size() != face_count) {
      ReportError("shape " + std::to_string(s) +
                  ": material_ids size does not match the face count");
      return false;
    }

    if (!mesh.source_face_ids.empty() &&
        mesh.source_face_ids.size() != face_count) {
      ReportError("shape " + std::to_string(s) +
                  ": source_face_ids size does not match the face count");
      return false;
    }

    for (size_t f = 0; f < face_count; ++f) {
      if (mesh.num_face_vertices[f] != 3) {
        ReportError("shape " + std::to_string(s) + " face " +
                    std::to_string(f) + " has " +
                    std::to_string(mesh.num_face_vertices[f]) +
                    " vertices; only triangulated input is accepted");
        return false;
      }

      StripTriangle tri;
      tri.shape_id = static_cast<uint32_t>(s);
      tri.material_id = mesh.material_ids.empty() ? -1 : mesh.material_ids[f];
      tri.source_face = mesh.source_face_ids.empty()
                            ? static_cast<uint32_t>(f)
                            : mesh.source_face_ids[f];

      for (int c = 0; c < 3; ++c) {
        const index_t &idx = mesh.indices[3 * f + c];

        if (idx.vertex_index < 0 ||
            static_cast<size_t>(idx.vertex_index) >= num_positions) {
          ReportError("shape " + std::to_string(s) + " face " +
                      std::to_string(f) + " corner " + std::to_string(c) +
                      ": position index " +
                      std::to_string(idx.vertex_index) + " out of range");
          return false;
        }
        if (idx.normal_index != -1 &&
            (idx.normal_index < 0 ||
             static_cast<size_t>(idx.normal_index) >= num_normals)) {
          ReportError("shape " + std::to_string(s) + " face " +
                      std::to_string(f) + " corner " + std::to_string(c) +
                      ": normal index " + std::to_string(idx.normal_index) +
                      " out of range");
          return false;
        }
        if (idx.texcoord_index != -1 &&
            (idx.texcoord_index < 0 ||
             static_cast<size_t>(idx.texcoord_index) >= num_texcoords)) {
          ReportError("shape " + std::to_string(s) + " face " +
                      std::to_string(f) + " corner " + std::to_string(c) +
                      ": texcoord index " +
                      std::to_string(idx.texcoord_index) + " out of range");
          return false;
        }

        tri.position[c] = idx.vertex_index;

        const std::tuple<int, int, int> key =
            std::make_tuple(idx.vertex_index, idx.texcoord_index,
                            idx.normal_index);
        std::map<std::tuple<int, int, int>, uint32_t>::iterator it =
            vertex_table.find(key);
        if (it == vertex_table.end()) {
          if (vertex_table.size() >=
              static_cast<size_t>(kStripRestartIndex)) {
            ReportError("shape " + std::to_string(s) + " face " +
                        std::to_string(f) +
                        ": vertex table exceeds uint32_t range minus the "
                        "restart index");
            return false;
          }
          const uint32_t new_id =
              static_cast<uint32_t>(vertex_table.size());
          vertex_table.insert(std::make_pair(key, new_id));
          tri.corner[c] = new_id;
        } else {
          tri.corner[c] = it->second;
        }
      }

      // Reject zero-area triangles using the exact cross product. Non-finite
      // coordinates are rejected up front, since a NaN cross product would
      // compare unequal to zero and slip past the degenerate test.
      const real_t *p0 = &attrib.vertices[3 * tri.position[0]];
      const real_t *p1 = &attrib.vertices[3 * tri.position[1]];
      const real_t *p2 = &attrib.vertices[3 * tri.position[2]];
      const real_t *const points[3] = {p0, p1, p2};
      for (int pt = 0; pt < 3; ++pt) {
        for (int comp = 0; comp < 3; ++comp) {
          if (!std::isfinite(points[pt][comp])) {
            ReportError("shape " + std::to_string(s) + " face " +
                        std::to_string(f) +
                        ": non-finite vertex position");
            return false;
          }
        }
      }
      const real_t e1[3] = {p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]};
      const real_t e2[3] = {p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]};
      const real_t cx = e1[1] * e2[2] - e1[2] * e2[1];
      const real_t cy = e1[2] * e2[0] - e1[0] * e2[2];
      const real_t cz = e1[0] * e2[1] - e1[1] * e2[0];
      if (cx == real_t(0) && cy == real_t(0) && cz == real_t(0)) {
        ReportError("shape " + std::to_string(s) + " face " +
                    std::to_string(f) + ": zero-area triangle");
        return false;
      }

      for (int side = 0; side < 3; ++side) {
        const EdgeKey edge = MakeEdge(
            static_cast<uint32_t>(tri.position[side]),
            static_cast<uint32_t>(tri.position[(side + 1) % 3]));
        position_edge_count[s][edge] += 1;
      }

      triangles.push_back(tri);
    }
  }

  // Materialize the render vertex table. The ids were assigned in
  // first-seen order during the input walk, so the table is deterministic for
  // a fixed input even though the map itself is ordered by triple.
  result.vertices.resize(vertex_table.size());
  for (std::map<std::tuple<int, int, int>, uint32_t>::const_iterator it =
           vertex_table.begin();
       it != vertex_table.end(); ++it) {
    index_t render_vertex;
    render_vertex.vertex_index = std::get<0>(it->first);
    render_vertex.texcoord_index = std::get<1>(it->first);
    render_vertex.normal_index = std::get<2>(it->first);
    result.vertices[it->second] = render_vertex;
  }

  const size_t triangle_count = triangles.size();
  if (triangle_count >
      static_cast<size_t>(std::numeric_limits<int>::max())) {
    ReportError("triangle count exceeds the addressable integer range");
    return false;
  }

  // Static neighbor links, one slot per triangle side. Filled independently
  // for each shape/material run so a link never crosses a boundary.
  std::vector<std::array<int, 3> > neighbor(
      triangle_count, std::array<int, 3>{{-1, -1, -1}});

  size_t run_begin = 0;
  while (run_begin < triangle_count) {
    size_t run_end = run_begin + 1;
    const uint32_t run_shape = triangles[run_begin].shape_id;
    const int run_material = triangles[run_begin].material_id;
    while (run_end < triangle_count &&
           triangles[run_end].shape_id == run_shape &&
           triangles[run_end].material_id == run_material) {
      ++run_end;
    }

    // Render-vertex edge -> triangles touching it within this run.
    std::map<EdgeKey, std::vector<std::pair<int, int> > > render_edges;
    for (size_t t = run_begin; t < run_end; ++t) {
      for (int side = 0; side < 3; ++side) {
        const EdgeKey edge =
            MakeEdge(triangles[t].corner[side],
                     triangles[t].corner[(side + 1) % 3]);
        render_edges[edge].push_back(
            std::make_pair(static_cast<int>(t), side));
      }
    }

    for (std::map<EdgeKey, std::vector<std::pair<int, int> > >::iterator it =
             render_edges.begin();
         it != render_edges.end(); ++it) {
      const std::vector<std::pair<int, int> > &users = it->second;
      if (users.size() != 2) {
        continue;  // boundary edge, or more than two render-equal users.
      }

      const int t0 = users[0].first;
      const int side0 = users[0].second;
      const int t1 = users[1].first;
      const int side1 = users[1].second;

      // Break when three or more faces in the shape share the underlying
      // position edge.
      const EdgeKey position_edge = MakeEdge(
          static_cast<uint32_t>(triangles[t0].position[side0]),
          static_cast<uint32_t>(
              triangles[t0].position[(side0 + 1) % 3]));
      if (position_edge_count[run_shape][position_edge] >= 3) {
        continue;
      }

      // A valid strip join needs the two faces to traverse the shared edge
      // in opposite directions; otherwise strip parity would reverse the
      // second triangle's winding.
      const uint32_t directed0a = triangles[t0].corner[side0];
      const uint32_t directed0b = triangles[t0].corner[(side0 + 1) % 3];
      const uint32_t directed1a = triangles[t1].corner[side1];
      const uint32_t directed1b = triangles[t1].corner[(side1 + 1) % 3];
      if (!(directed0a == directed1b && directed0b == directed1a)) {
        continue;
      }

      neighbor[t0][side0] = t1;
      neighbor[t1][side1] = t0;
    }

    run_begin = run_end;
  }

  // Emission-driven strip growth. A strip may continue only through its
  // current leading edge (the last two emitted render vertices): a fan around
  // one vertex cannot keep the same edge leading, so such links naturally
  // terminate the strip and the leftover triangles start new strips. Each seed
  // is emitted once, rotated so a joinable edge leads; then any unused
  // neighbor containing the exact leading edge is appended, which makes the
  // edge (old leading vertex, new vertex) the new leading edge. Lowest-index
  // tie-breaking keeps the output reproducible.
  std::vector<char> used(triangle_count, 0);
  bool first_strip = true;

  auto contains_vertices = [](const StripTriangle &t, uint32_t a,
                              uint32_t b) {
    bool has_a = false, has_b = false;
    for (int c = 0; c < 3; ++c) {
      if (t.corner[c] == a) has_a = true;
      if (t.corner[c] == b) has_b = true;
    }
    return has_a && has_b;
  };

  // Finds the lowest unused neighbor of `tri` whose three corners contain
  // both leading-edge vertices. With no fixed edge yet (first step), any
  // unused neighbor qualifies. Returns -1 when none exists.
  auto pick_neighbor = [&](int tri, bool have_edge, uint32_t edge_a,
                           uint32_t edge_b) {
    int best = -1;
    for (int side = 0; side < 3; ++side) {
      const int candidate = neighbor[tri][side];
      if (candidate < 0 || used[candidate]) continue;
      if (have_edge &&
          !contains_vertices(triangles[candidate], edge_a, edge_b)) {
        continue;
      }
      if (best < 0 || candidate < best) best = candidate;
    }
    return best;
  };

  for (size_t seed_index = 0; seed_index < triangle_count; ++seed_index) {
    if (used[seed_index]) continue;

    if (!first_strip) {
      result.indices.push_back(kStripRestartIndex);
    }
    first_strip = false;

    // Emit the seed. When it has an unused neighbor, rotate the seed so the
    // edge shared with that neighbor is the strip's first leading edge (the
    // last two corners); a cyclic rotation preserves winding.
    int current = static_cast<int>(seed_index);
    const int first_neighbor = pick_neighbor(current, false, 0, 0);
    const StripTriangle &seed = triangles[current];
    if (first_neighbor < 0) {
      result.indices.push_back(seed.corner[0]);
      result.indices.push_back(seed.corner[1]);
      result.indices.push_back(seed.corner[2]);
    } else {
      const int leave_side = SideFacing(neighbor, current, first_neighbor);
      if (leave_side < 0) {
        ReportError("internal error: seed lost its link");
        return false;
      }
      result.indices.push_back(seed.corner[(leave_side + 2) % 3]);
      result.indices.push_back(seed.corner[leave_side]);
      result.indices.push_back(seed.corner[(leave_side + 1) % 3]);
    }
    result.source_faces.push_back(
        std::make_pair(seed.shape_id, seed.source_face));
    used[current] = 1;

    // Keep appending through the leading edge until no neighbor matches.
    while (true) {
      const uint32_t edge_a = result.indices[result.indices.size() - 2];
      const uint32_t edge_b = result.indices[result.indices.size() - 1];
      const int next = pick_neighbor(current, true, edge_a, edge_b);
      if (next < 0) break;

      const StripTriangle &added = triangles[next];
      int third = -1;
      for (int c = 0; c < 3; ++c) {
        if (added.corner[c] != edge_a && added.corner[c] != edge_b) {
          third = static_cast<int>(added.corner[c]);
        }
      }
      if (third < 0) {
        ReportError("internal error: strip join without a new vertex");
        return false;
      }

      result.indices.push_back(static_cast<uint32_t>(third));
      result.source_faces.push_back(
          std::make_pair(added.shape_id, added.source_face));
      used[next] = 1;
      current = next;
    }
  }

  if (result.source_faces.size() != triangle_count) {
    ReportError("internal error: emitted triangle count mismatch");
    return false;
  }

  out = std::move(result);
  return true;
}

}  // namespace tinyobj
