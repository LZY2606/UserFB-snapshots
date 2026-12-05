#include "tiny_obj_strips.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace tinyobj {

namespace {

struct CornerTriple {
  int v;
  int vt;
  int vn;

  bool operator<(const CornerTriple &o) const {
    if (v != o.v) return v < o.v;
    if (vt != o.vt) return vt < o.vt;
    return vn < o.vn;
  }
};

struct FaceInfo {
  std::array<uint32_t, 3> render;  // render vertex ids, in source winding
  std::array<int, 3> position;     // position indices, in source winding
  int material;
  uint32_t source_face;
};

// Shape-local undirected position edge.
typedef std::pair<int, int> PositionEdge;

// Directed render-vertex edge.
typedef std::pair<uint32_t, uint32_t> RenderEdge;

static PositionEdge position_edge(int a, int b) {
  return a < b ? PositionEdge(a, b) : PositionEdge(b, a);
}

static bool fail(std::string *err, const std::string &message) {
  if (err) *err = message;
  return false;
}

static std::string where(size_t shape, size_t face, size_t corner,
                         bool has_corner) {
  std::ostringstream ss;
  ss << "shape " << shape << " face " << face;
  if (has_corner) ss << " corner " << corner;
  ss << ": ";
  return ss.str();
}

}  // namespace

static bool build_strips_impl(const attrib_t &attrib,
                              const std::vector<shape_t> &shapes,
                              StripMesh &out, std::string *err) {
  StripMesh result;

  const size_t position_count = attrib.vertices.size() / 3;
  const size_t texcoord_count = attrib.texcoords.size() / 2;
  const size_t normal_count = attrib.normals.size() / 3;

  if (position_count >= static_cast<size_t>(kStripRestart)) {
    return fail(err,
                "attrib vertex range cannot be expressed with a uint32 "
                "render index width");
  }

  // A (position, texcoord, normal) triple is one render vertex. The -1
  // sentinel for a missing attribute takes part in the identity, so corners
  // that lack a texcoord or a normal never merge with corners that have one.
  std::map<CornerTriple, uint32_t> vertex_lookup;

  auto render_index = [&](int v, int vt, int vn) -> uint32_t {
    CornerTriple key;
    key.v = v;
    key.vt = vt;
    key.vn = vn;
    std::map<CornerTriple, uint32_t>::iterator it = vertex_lookup.find(key);
    if (it != vertex_lookup.end()) return it->second;
    uint32_t id = static_cast<uint32_t>(result.vertices.size());
    index_t vert;
    vert.vertex_index = v;
    vert.texcoord_index = vt;
    vert.normal_index = vn;
    result.vertices.push_back(vert);
    vertex_lookup.insert(std::make_pair(key, id));
    return id;
  };

  size_t strip_count = 0;

  for (size_t si = 0; si < shapes.size(); ++si) {
    const mesh_t &mesh = shapes[si].mesh;
    const size_t face_count = mesh.num_face_vertices.size();

    // The adapter consumes triangles only. A non-triangle entry means the
    // input was not triangulated (or was not produced by ObjReader).
    if (mesh.indices.size() != face_count * 3) {
      std::ostringstream ss;
      ss << "shape " << si
         << ": index count " << mesh.indices.size()
         << " does not match " << face_count
         << " faces of three corners (input is not triangulated)";
      return fail(err, ss.str());
    }

    std::vector<FaceInfo> faces(face_count);

    // Pass 1: validate every corner and build the render vertex table.
    for (size_t fi = 0; fi < face_count; ++fi) {
      if (mesh.num_face_vertices[fi] != 3) {
        std::ostringstream ss;
        ss << where(si, fi, 0, false) << "face has "
           << mesh.num_face_vertices[fi]
           << " corners (input is not triangulated)";
        return fail(err, ss.str());
      }

      FaceInfo &info = faces[fi];
      info.material =
          fi < mesh.material_ids.size() ? mesh.material_ids[fi] : -1;
      info.source_face =
          fi < mesh.source_face_ids.size()
              ? mesh.source_face_ids[fi]
              : static_cast<uint32_t>(fi);

      const size_t base = fi * 3;
      for (size_t c = 0; c < 3; ++c) {
        const index_t &idx = mesh.indices[base + c];

        if (idx.vertex_index < 0 ||
            static_cast<size_t>(idx.vertex_index) >= position_count) {
          std::ostringstream ss;
          ss << where(si, fi, c, true) << "vertex index "
             << idx.vertex_index << " is out of range [0, " << position_count
             << ")";
          return fail(err, ss.str());
        }
        if (idx.texcoord_index < -1 ||
            (idx.texcoord_index >= 0 &&
             static_cast<size_t>(idx.texcoord_index) >= texcoord_count)) {
          std::ostringstream ss;
          ss << where(si, fi, c, true) << "texcoord index "
             << idx.texcoord_index << " is out of range [-1, "
             << texcoord_count << ")";
          return fail(err, ss.str());
        }
        if (idx.normal_index < -1 ||
            (idx.normal_index >= 0 &&
             static_cast<size_t>(idx.normal_index) >= normal_count)) {
          std::ostringstream ss;
          ss << where(si, fi, c, true) << "normal index " << idx.normal_index
             << " is out of range [-1, " << normal_count << ")";
          return fail(err, ss.str());
        }

        info.position[c] = idx.vertex_index;
        info.render[c] =
            render_index(idx.vertex_index, idx.texcoord_index,
                         idx.normal_index);
      }

      if (result.vertices.size() >= static_cast<size_t>(kStripRestart)) {
        std::ostringstream ss;
        ss << where(si, fi, 0, false)
           << "render vertex count cannot be expressed within a uint32 "
              "index width (restart index reserved)";
        return fail(err, ss.str());
      }

      // Zero-area test in position space. A repeated position corner always
      // yields a zero-area triangle; otherwise reject exactly collinear ones.
      if (info.position[0] == info.position[1] ||
          info.position[1] == info.position[2] ||
          info.position[2] == info.position[0]) {
        std::ostringstream ss;
        ss << where(si, fi, 0, false)
           << "zero-area face (repeated position corner)";
        return fail(err, ss.str());
      }
      {
        const real_t *p0 = &attrib.vertices[static_cast<size_t>(
                                info.position[0]) *
                            3];
        const real_t *p1 = &attrib.vertices[static_cast<size_t>(
                                info.position[1]) *
                            3];
        const real_t *p2 = &attrib.vertices[static_cast<size_t>(
                                info.position[2]) *
                            3];
        real_t e1x = p1[0] - p0[0];
        real_t e1y = p1[1] - p0[1];
        real_t e1z = p1[2] - p0[2];
        real_t e2x = p2[0] - p0[0];
        real_t e2y = p2[1] - p0[1];
        real_t e2z = p2[2] - p0[2];
        real_t nx = e1y * e2z - e1z * e2y;
        real_t ny = e1z * e2x - e1x * e2z;
        real_t nz = e1x * e2y - e1y * e2x;
        if (nx * nx + ny * ny + nz * nz == real_t(0)) {
          std::ostringstream ss;
          ss << where(si, fi, 0, false)
             << "zero-area face (collinear corners)";
          return fail(err, ss.str());
        }
      }
    }

    // Count how many faces of this shape use each position edge. Three or
    // more sharers means the edge must be a strip break.
    std::map<PositionEdge, unsigned int> position_edge_users;
    for (size_t fi = 0; fi < face_count; ++fi) {
      const FaceInfo &info = faces[fi];
      for (size_t c = 0; c < 3; ++c) {
        ++position_edge_users[position_edge(
            info.position[c], info.position[(c + 1) % 3])];
      }
    }

    // Map directed render edges to the faces that traverse them. A face has
    // each directed edge at most once, so duplicates indicate non-manifold
    // input and are rejected as extension candidates.
    std::map<RenderEdge, std::vector<size_t> > directed_edges;
    for (size_t fi = 0; fi < face_count; ++fi) {
      const FaceInfo &info = faces[fi];
      for (size_t c = 0; c < 3; ++c) {
        directed_edges[RenderEdge(info.render[c],
                                  info.render[(c + 1) % 3])]
            .push_back(fi);
      }
    }

    // nbr[fi * 3 + c] is the face reachable by extending across the directed
    // edge c -> c+1 of face fi, or -1 when the edge is a boundary or
    // deliberately broken.
    std::vector<int> nbr(face_count * 3, -1);

    for (size_t fi = 0; fi < face_count; ++fi) {
      const FaceInfo &info = faces[fi];
      for (size_t c = 0; c < 3; ++c) {
        RenderEdge opposite(info.render[(c + 1) % 3], info.render[c]);
        std::map<RenderEdge, std::vector<size_t> >::const_iterator it =
            directed_edges.find(opposite);
        if (it == directed_edges.end()) continue;

        PositionEdge pe =
            position_edge(info.position[c], info.position[(c + 1) % 3]);
        // Only an edge shared by exactly two faces may be extended, and an
        // edge shared by three or more faces is always broken.
        if (position_edge_users[pe] != 2) continue;

        // Exactly one compatible partner is required. Multiple candidates
        // are ambiguous and stay a break.
        size_t candidate = face_count;
        unsigned int compatible = 0;
        for (size_t k = 0; k < it->second.size(); ++k) {
          const size_t gi = it->second[k];
          if (gi == fi) continue;
          if (faces[gi].material != info.material) continue;
          ++compatible;
          candidate = gi;
        }
        if (compatible == 1) nbr[fi * 3 + c] = static_cast<int>(candidate);
      }
    }

    // Build strips. Start at chain endpoints (degree <= 1) so a full planar
    // run is covered by one strip; any remaining faces (cycles or branches)
    // start new strips afterwards. Both passes use face index order, which
    // keeps the output deterministic.
    std::vector<unsigned char> used(face_count, 0);

    for (int pass = 0; pass < 2; ++pass) {
      for (size_t fi = 0; fi < face_count; ++fi) {
        if (used[fi]) continue;

        unsigned int degree = 0;
        int first_edge = -1;
        for (size_t c = 0; c < 3; ++c) {
          if (nbr[fi * 3 + c] >= 0) {
            ++degree;
            if (first_edge < 0) first_edge = static_cast<int>(c);
          }
        }
        if (pass == 0 && degree > 1) continue;
        if (pass == 1 && degree <= 1) continue;

        // Terminate the previous strip with an explicit restart. A leading
        // restart is never emitted.
        if (!result.indices.empty()) result.indices.push_back(kStripRestart);

        const FaceInfo &start = faces[fi];
        if (degree == 0) {
          // An isolated triangle is a complete one-triangle strip.
          result.indices.push_back(start.render[0]);
          result.indices.push_back(start.render[1]);
          result.indices.push_back(start.render[2]);
          result.source_faces.push_back(
              std::make_pair(static_cast<uint32_t>(si), start.source_face));
          used[fi] = 1;
          ++strip_count;
          continue;
        }

        int edge = first_edge;
        // Choose the strip's outgoing edge so its tail becomes the second
        // emitted index (the edge a->b is emitted as p1->p2).
        result.indices.push_back(start.render[(edge + 2) % 3]);
        result.indices.push_back(start.render[edge]);
        result.indices.push_back(start.render[(edge + 1) % 3]);
        result.source_faces.push_back(
            std::make_pair(static_cast<uint32_t>(si), start.source_face));
        used[fi] = 1;
        ++strip_count;

        size_t current = fi;
        size_t current_edge = static_cast<size_t>(edge);
        // Ordinal of the next triangle to append, 0-based from the strip's
        // first triangle. Consecutive triangles in a strip share the edge at
        // [1]->[2] for even ordinals and [2]->[0] for odd ordinals; our
        // emitted order equals each face's source winding, so the outgoing
        // edge index relative to the incoming edge alternates with parity.
        size_t next_ordinal = 1;

        while (true) {
          const int g = nbr[current * 3 + current_edge];
          if (g < 0) break;
          const size_t gi = static_cast<size_t>(g);
          if (used[gi]) break;  // closed cycle: break without duplicating

          const FaceInfo &from = faces[current];
          const FaceInfo &next = faces[gi];
          const uint32_t tail = from.render[current_edge];
          const uint32_t head = from.render[(current_edge + 1) % 3];

          size_t incoming = 3;
          for (size_t c = 0; c < 3; ++c) {
            if (next.render[c] == head &&
                next.render[(c + 1) % 3] == tail) {
              incoming = c;
              break;
            }
          }
          if (incoming == 3) break;  // defensive: link no longer matches

          // Append the corner opposite the shared edge. Its decoded winding
          // (head, tail, new) is a cyclic rotation of the source face, so the
          // source winding is preserved.
          result.indices.push_back(next.render[(incoming + 2) % 3]);
          result.source_faces.push_back(
              std::make_pair(static_cast<uint32_t>(si), next.source_face));
          used[gi] = 1;

          current = gi;
          current_edge =
              (next_ordinal & 1u) ? (incoming + 2) % 3 : (incoming + 1) % 3;
          ++next_ordinal;
        }
      }
    }
  }

  if (result.vertices.size() >= static_cast<size_t>(kStripRestart)) {
    return fail(err,
                "render vertex count cannot be expressed within a uint32 "
                "index width (restart index reserved)");
  }

  (void)strip_count;

  // Commit only on success: a failed build returns no partial output.
  out = std::move(result);
  return true;
}

bool build_strips(const attrib_t &attrib, const std::vector<shape_t> &shapes,
                  StripMesh &out) {
  return build_strips_impl(attrib, shapes, out, nullptr);
}

bool build_strips(const attrib_t &attrib, const std::vector<shape_t> &shapes,
                  StripMesh &out, std::string *err) {
  return build_strips_impl(attrib, shapes, out, err);
}

}  // namespace tinyobj
