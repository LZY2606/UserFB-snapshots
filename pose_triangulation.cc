// Cross-pose shared triangulation for TinyObjLoader polygon faces.
// See pose_triangulation.h for the contract and the optimization rules.

#include "pose_triangulation.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace pose_tri {

namespace {

using ld = long double;

struct V3 {
  ld x = 0.0L;
  ld y = 0.0L;
  ld z = 0.0L;
};

V3 operator-(const V3 &a, const V3 &b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 operator+(const V3 &a, const V3 &b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }

ld dot3(const V3 &a, const V3 &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

V3 cross3(const V3 &a, const V3 &b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

ld length2(const V3 &a) { return dot3(a, a); }
ld length3(const V3 &a) { return std::sqrt(length2(a)); }

V3 cornerPosition(const PoseFrame &frame, int vertex_index) {
  const size_t base = static_cast<size_t>(vertex_index) * 3u;
  return {static_cast<ld>(frame[base + 0]), static_cast<ld>(frame[base + 1]),
          static_cast<ld>(frame[base + 2])};
}

// Per-triple (a < b < c are slots in the original corner list) evaluation
// across all frames.
struct TripleEval {
  int a = -1;
  int b = -1;
  int c = -1;
  bool feasible = false;   // valid (non-zero, same directed orientation) in every frame
  ld worst = -1.0L;        // min over frames of normalized area; -1 when infeasible
};

// Lexicographic best diagonal set for one interval sub-polygon [i..j]
// (the chord (i,j) is the interval boundary and is NOT part of `diag`).
struct LexState {
  bool exists = false;
  int split_k = -1;
  std::vector<std::pair<int, int>> diag;
};

const ld kInf = std::numeric_limits<ld>::infinity();

// Solve one original polygon face.  Returns false (and fills `error`) when
// no triangulation is valid in every frame.
bool SolveFace(int shape_index, int face_index, const tinyobj::mesh_t &mesh,
               size_t index_offset, int n, const std::vector<PoseFrame> &frames,
               const PoseTriOptions &options, PoseFaceSolution *solution,
               std::string *error) {
  const size_t kFrameCount = frames.size();

  // ---- Validate index/frame coverage -------------------------------------
  for (int c = 0; c < n; ++c) {
    const tinyobj::index_t &ix = mesh.indices[index_offset + static_cast<size_t>(c)];
    if (ix.vertex_index < 0) {
      *error = "shape " + std::to_string(shape_index) + " face " +
               std::to_string(face_index) +
               ": corner has no position index (vertex_index < 0)";
      return false;
    }
    const int vid = ix.vertex_index;
    for (size_t f = 0; f < kFrameCount; ++f) {
      if (frames[f].size() < static_cast<size_t>(3 * vid + 3)) {
        *error = "shape " + std::to_string(shape_index) + " face " +
                 std::to_string(face_index) + ": frame " + std::to_string(f) +
                 " does not contain vertex " + std::to_string(vid);
        return false;
      }
    }
  }

  // ---- Per-frame polygon area vector (Newell sum of cross products) ------
  std::vector<V3> polygon_normal(kFrameCount);
  std::vector<ld> polygon_area2(kFrameCount, 0.0L);  // |N| == 2 * face area
  for (size_t f = 0; f < kFrameCount; ++f) {
    V3 normal{0.0L, 0.0L, 0.0L};
    for (int c = 0; c < n; ++c) {
      const int v0 = mesh.indices[index_offset + static_cast<size_t>(c)].vertex_index;
      const int v1 =
          mesh.indices[index_offset + static_cast<size_t>((c + 1) % n)].vertex_index;
      normal = normal + cross3(cornerPosition(frames[f], v0),
                               cornerPosition(frames[f], v1));
    }
    polygon_normal[f] = normal;
    polygon_area2[f] = length3(normal);
    if (!(polygon_area2[f] > static_cast<ld>(options.area_epsilon_abs))) {
      *error = "shape " + std::to_string(shape_index) + " face " +
               std::to_string(face_index) +
               ": original polygon is degenerate (zero area) in frame " +
               std::to_string(f);
      return false;
    }
  }

  // ---- Evaluate every ordered corner triple ------------------------------
  std::vector<std::vector<std::vector<int>>> triple_id(
      n, std::vector<std::vector<int>>(n, std::vector<int>(n, -1)));
  std::vector<TripleEval> triples;
  triples.reserve(static_cast<size_t>(n) * (n - 1) * (n - 2) / 6);

  for (int a = 0; a < n; ++a) {
    for (int b = a + 1; b < n; ++b) {
      for (int c = b + 1; c < n; ++c) {
        TripleEval te;
        te.a = a;
        te.b = b;
        te.c = c;
        te.feasible = true;
        te.worst = kInf;

        for (size_t f = 0; f < kFrameCount; ++f) {
          const int va = mesh.indices[index_offset + static_cast<size_t>(a)].vertex_index;
          const int vb = mesh.indices[index_offset + static_cast<size_t>(b)].vertex_index;
          const int vc = mesh.indices[index_offset + static_cast<size_t>(c)].vertex_index;
          const V3 pa = cornerPosition(frames[f], va);
          const V3 pb = cornerPosition(frames[f], vb);
          const V3 pc = cornerPosition(frames[f], vc);

          // Oriented area vector of the emitted triangle (corners stay in
          // the original cyclic order a < b < c).
          const V3 tri_normal = cross3(pb - pa, pc - pa);
          const ld tri_area2 = length3(tri_normal);  // |T| == 2 * triangle area

          const ld zero_gate =
              static_cast<ld>(options.area_epsilon_rel) * polygon_area2[f] +
              static_cast<ld>(options.area_epsilon_abs);
          const bool zero_area = tri_area2 <= zero_gate;

          // Same directed orientation as the frame's own polygon winding.
          // Because the per-frame polygon is coplanar, T is parallel to N.
          const ld orientation = dot3(tri_normal, polygon_normal[f]);
          const bool flipped = orientation <= 0.0L;

          if (zero_area || flipped) {
            te.feasible = false;
          }

          // Normalized by the original face area of this frame:
          // |T| / |N| == area(triangle) / area(polygon).
          const ld normalized = tri_area2 / polygon_area2[f];
          if (normalized < te.worst) {
            te.worst = normalized;
          }
        }

        if (!te.feasible) {
          te.worst = -1.0L;
        } else if (!std::isfinite(te.worst)) {
          te.feasible = false;
          te.worst = -1.0L;
        }

        triple_id[a][b][c] = static_cast<int>(triples.size());
        triples.push_back(te);
      }
    }
  }

  // ---- Bottleneck DP -----------------------------------------------------
  // dp[i][j] = best achievable min normalized area for triangulating the
  // chain polygon i..j closed by chord (i,j).  A one-corner gap (edge) has
  // an empty triangulation with bottleneck +infinity.
  std::vector<std::vector<ld>> dp(n, std::vector<ld>(n, -kInf));
  for (int i = 0; i + 1 < n; ++i) {
    dp[i][i + 1] = kInf;
  }
  for (int gap = 2; gap <= n - 1; ++gap) {
    for (int i = 0; i + gap < n; ++i) {
      const int j = i + gap;
      ld best = -kInf;
      for (int k = i + 1; k < j; ++k) {
        const TripleEval &root = triples[triple_id[i][k][j]];
        const ld candidate = std::min(root.worst, std::min(dp[i][k], dp[k][j]));
        if (candidate > best) {
          best = candidate;
        }
      }
      dp[i][j] = best;
    }
  }

  const ld best_score = dp[0][n - 1];
  if (!(best_score > 0.0L)) {
    *error = "shape " + std::to_string(shape_index) + " face " +
             std::to_string(face_index) + " (" + std::to_string(n) +
             "-gon): no triangulation is free of flipped/zero-area "
             "triangles in every frame";
    return false;
  }

  // ---- Lexicographic tie-break DP under the optimal threshold -----------
  // Restrict to triangles whose per-triangle worst normalized area is at
  // least the global optimum S*.  Every triangulation built only from such
  // triangles attains exactly S*.  For each interval keep the
  // lexicographically smallest sorted diagonal list of its internal
  // diagonals (the closing chord (i,j) is the interval boundary).
  std::vector<std::vector<LexState>> lex(n, std::vector<LexState>(n));
  for (int i = 0; i + 1 < n; ++i) {
    lex[i][i + 1].exists = true;  // plain edge: no internal diagonal
  }

  for (int gap = 2; gap <= n - 1; ++gap) {
    for (int i = 0; i + gap < n; ++i) {
      const int j = i + gap;
      for (int k = i + 1; k < j; ++k) {
        const TripleEval &root = triples[triple_id[i][k][j]];
        if (!root.feasible || root.worst < best_score) {
          continue;
        }
        const LexState &left = lex[i][k];
        const LexState &right = lex[k][j];
        if (!left.exists || !right.exists) {
          continue;
        }

        std::vector<std::pair<int, int>> candidate_diags;
        candidate_diags.reserve(left.diag.size() + right.diag.size() + 2);
        candidate_diags.insert(candidate_diags.end(), left.diag.begin(),
                              left.diag.end());
        candidate_diags.insert(candidate_diags.end(), right.diag.begin(),
                              right.diag.end());
        // Root edges that are internal diagonals of this interval.
        if (k - i >= 2) {
          candidate_diags.push_back(std::make_pair(i, k));
        }
        if (j - k >= 2) {
          candidate_diags.push_back(std::make_pair(k, j));
        }
        std::sort(candidate_diags.begin(), candidate_diags.end());
        candidate_diags.erase(std::unique(candidate_diags.begin(),
                                          candidate_diags.end()),
                              candidate_diags.end());

        LexState &current = lex[i][j];
        if (!current.exists || candidate_diags < current.diag) {
          current.exists = true;
          current.split_k = k;
          current.diag = std::move(candidate_diags);
        }
      }
    }
  }

  if (!lex[0][n - 1].exists) {
    // Should be unreachable when the bottleneck DP found a positive score.
    *error = "shape " + std::to_string(shape_index) + " face " +
             std::to_string(face_index) +
             ": internal error while selecting the deterministic tie-break";
    return false;
  }

  // ---- Reconstruct the chosen triangles ----------------------------------
  std::vector<int> chosen_triples;
  chosen_triples.reserve(static_cast<size_t>(n - 2));
  std::function<void(int, int)> build = [&](int i, int j) {
    if (j - i <= 1) {
      return;
    }
    const int k = lex[i][j].split_k;
    chosen_triples.push_back(triple_id[i][k][j]);
    build(i, k);
    build(k, j);
  };
  build(0, n - 1);

  if (static_cast<int>(chosen_triples.size()) != n - 2) {
    *error = "shape " + std::to_string(shape_index) + " face " +
             std::to_string(face_index) + ": reconstructed " +
             std::to_string(chosen_triples.size()) + " triangles for " +
             std::to_string(n) + "-gon";
    return false;
  }

  solution->shape_index = shape_index;
  solution->face_index = face_index;
  solution->corner_count = n;
  solution->material_id =
      (face_index < static_cast<int>(mesh.material_ids.size()))
          ? mesh.material_ids[face_index]
          : -1;
  solution->smoothing_group =
      (face_index < static_cast<int>(mesh.smoothing_group_ids.size()))
          ? mesh.smoothing_group_ids[face_index]
          : 0u;
  solution->bottleneck = static_cast<double>(best_score);
  solution->diagonals = lex[0][n - 1].diag;

  solution->triangles.clear();
  solution->triangles.reserve(chosen_triples.size());
  for (int tid : chosen_triples) {
    const TripleEval &te = triples[tid];
    PoseTriangle triangle;
    triangle.corner[0] = te.a;
    triangle.corner[1] = te.b;
    triangle.corner[2] = te.c;
    for (int q = 0; q < 3; ++q) {
      const int slot = triangle.corner[q];
      triangle.index[q] =
          mesh.indices[index_offset + static_cast<size_t>(slot)];
    }
    solution->triangles.push_back(triangle);
  }
  return true;
}

// Compute the flattened index offset of face `face_index` in a mesh.
size_t FaceIndexOffset(const tinyobj::mesh_t &mesh, int face_index) {
  size_t offset = 0;
  for (int f = 0; f < face_index && f < static_cast<int>(mesh.num_face_vertices.size());
       ++f) {
    offset += mesh.num_face_vertices[static_cast<size_t>(f)];
  }
  return offset;
}

// 2D orientation for the independent projection check.
ld orient2(const std::pair<ld, ld> &a, const std::pair<ld, ld> &b,
           const std::pair<ld, ld> &c) {
  return (b.first - a.first) * (c.second - a.second) -
         (b.second - a.second) * (c.first - a.first);
}

bool StrictPointInTriangle(const std::pair<ld, ld> &p,
                           const std::pair<ld, ld> &a,
                           const std::pair<ld, ld> &b,
                           const std::pair<ld, ld> &c) {
  const ld o1 = orient2(a, b, p);
  const ld o2 = orient2(b, c, p);
  const ld o3 = orient2(c, a, p);
  const bool pos = o1 > 0.0L && o2 > 0.0L && o3 > 0.0L;
  const bool neg = o1 < 0.0L && o2 < 0.0L && o3 < 0.0L;
  return pos || neg;
}

bool SegmentsProperCross(const std::pair<ld, ld> &a, const std::pair<ld, ld> &b,
                         const std::pair<ld, ld> &c, const std::pair<ld, ld> &d) {
  const ld s1 = orient2(a, b, c);
  const ld s2 = orient2(a, b, d);
  const ld s3 = orient2(c, d, a);
  const ld s4 = orient2(c, d, b);
  const bool ab_cross = (s1 > 0.0L && s2 < 0.0L) || (s1 < 0.0L && s2 > 0.0L);
  const bool cd_cross = (s3 > 0.0L && s4 < 0.0L) || (s3 < 0.0L && s4 > 0.0L);
  return ab_cross && cd_cross;
}

// True iff the interiors of two projected triangles intersect (shared
// edges/vertices of a proper triangulation are not reported).
bool TrianglesOverlapInterior(const std::array<std::pair<ld, ld>, 3> &t1,
                              const std::array<std::pair<ld, ld>, 3> &t2) {
  for (int v = 0; v < 3; ++v) {
    if (StrictPointInTriangle(t1[v], t2[0], t2[1], t2[2])) return true;
    if (StrictPointInTriangle(t2[v], t1[0], t1[1], t1[2])) return true;
  }
  for (int e1 = 0; e1 < 3; ++e1) {
    const auto &a = t1[e1];
    const auto &b = t1[(e1 + 1) % 3];
    for (int e2 = 0; e2 < 3; ++e2) {
      const auto &c = t2[e2];
      const auto &d = t2[(e2 + 1) % 3];
      if (SegmentsProperCross(a, b, c, d)) return true;
    }
  }
  return false;
}

}  // namespace

PoseFrame MakeFrameFromAttrib(const tinyobj::attrib_t &attrib) {
  PoseFrame frame;
  frame.resize(attrib.vertices.size());
  for (size_t i = 0; i < attrib.vertices.size(); ++i) {
    frame[i] = static_cast<double>(attrib.vertices[i]);
  }
  return frame;
}

bool BuildSharedPoseTriangulation(const tinyobj::ObjReader &reader,
                                  const std::vector<PoseFrame> &frames,
                                  PoseReport *report,
                                  const PoseTriOptions &options) {
  if (report == nullptr) {
    return false;
  }
  report->ok = false;
  report->shape_index = -1;
  report->face_index = -1;
  report->shape_name.clear();
  report->error.clear();
  report->faces.clear();

  if (frames.size() < 2) {
    report->error = "pose_triangulation: at least two pose frames are required";
    return false;
  }

  const std::vector<tinyobj::shape_t> &shapes = reader.GetShapes();
  for (int si = 0; si < static_cast<int>(shapes.size()); ++si) {
    const tinyobj::mesh_t &mesh = shapes[static_cast<size_t>(si)].mesh;
    size_t offset = 0;
    for (int fi = 0; fi < static_cast<int>(mesh.num_face_vertices.size()); ++fi) {
      const unsigned int corner_count_u =
          mesh.num_face_vertices[static_cast<size_t>(fi)];
      const int n = static_cast<int>(corner_count_u);

      if (n >= 3) {
        PoseFaceSolution solution;
        std::string error;
        if (!SolveFace(si, fi, mesh, offset, n, frames, options, &solution,
                       &error)) {
          report->shape_index = si;
          report->face_index = fi;
          report->shape_name = shapes[static_cast<size_t>(si)].name;
          report->error = std::move(error);
          return false;
        }
        report->faces.push_back(std::move(solution));
      }
      offset += static_cast<size_t>(corner_count_u);
    }
  }

  report->ok = true;
  return true;
}

std::vector<tinyobj::shape_t> BuildTriangulatedShapes(
    const tinyobj::ObjReader &reader, const PoseReport &report) {
  std::vector<tinyobj::shape_t> out = reader.GetShapes();
  for (tinyobj::shape_t &shape : out) {
    shape.mesh.indices.clear();
    shape.mesh.num_face_vertices.clear();
    shape.mesh.material_ids.clear();
    shape.mesh.smoothing_group_ids.clear();
    shape.mesh.tags.clear();
  }

  for (const PoseFaceSolution &solution : report.faces) {
    if (solution.shape_index < 0 ||
        solution.shape_index >= static_cast<int>(out.size())) {
      continue;
    }
    tinyobj::mesh_t &mesh = out[static_cast<size_t>(solution.shape_index)].mesh;
    for (const PoseTriangle &triangle : solution.triangles) {
      for (int q = 0; q < 3; ++q) {
        mesh.indices.push_back(triangle.index[q]);
      }
      mesh.num_face_vertices.push_back(3);
      mesh.material_ids.push_back(solution.material_id);
      mesh.smoothing_group_ids.push_back(solution.smoothing_group);
    }
  }
  return out;
}

bool ApplySharedPoseTriangulation(const tinyobj::ObjReader &reader,
                                  const std::vector<PoseFrame> &frames,
                                  std::vector<tinyobj::shape_t> *out_shapes,
                                  PoseReport *report,
                                  const PoseTriOptions &options) {
  PoseReport owned_report;
  PoseReport *target = (report != nullptr) ? report : &owned_report;

  if (!BuildSharedPoseTriangulation(reader, frames, target, options)) {
    // Caller-owned output is never touched on failure.
    return false;
  }

  if (out_shapes != nullptr) {
    *out_shapes = BuildTriangulatedShapes(reader, *target);
  }
  return true;
}

bool ValidatePoseSolution(const tinyobj::ObjReader &reader,
                          const std::vector<PoseFrame> &frames,
                          const PoseReport &report,
                          const PoseTriOptions &options,
                          std::string *detail) {
  auto fail = [&](const std::string &message) {
    if (detail != nullptr) {
      *detail = message;
    }
    return false;
  };

  if (!report.ok) {
    return fail("ValidatePoseSolution: report is not successful");
  }
  if (frames.size() < 2) {
    return fail("ValidatePoseSolution: at least two frames required");
  }

  const std::vector<tinyobj::shape_t> &shapes = reader.GetShapes();

  for (const PoseFaceSolution &sol : report.faces) {
    if (sol.shape_index < 0 || sol.shape_index >= static_cast<int>(shapes.size())) {
      return fail("solution references unknown shape " +
                  std::to_string(sol.shape_index));
    }
    const tinyobj::mesh_t &mesh = shapes[static_cast<size_t>(sol.shape_index)].mesh;
    const size_t offset = FaceIndexOffset(mesh, sol.face_index);
    const int n = sol.corner_count;

    if (n < 3 || static_cast<int>(mesh.num_face_vertices.size()) <= sol.face_index ||
        static_cast<int>(mesh.num_face_vertices[static_cast<size_t>(sol.face_index)]) != n) {
      return fail("shape " + std::to_string(sol.shape_index) + " face " +
                  std::to_string(sol.face_index) + ": corner count mismatch");
    }
    if (static_cast<int>(sol.triangles.size()) != n - 2) {
      return fail("shape " + std::to_string(sol.shape_index) + " face " +
                  std::to_string(sol.face_index) + ": expected " +
                  std::to_string(n - 2) + " triangles, got " +
                  std::to_string(sol.triangles.size()));
    }
    if (static_cast<int>(sol.diagonals.size()) != n - 3) {
      return fail("shape " + std::to_string(sol.shape_index) + " face " +
                  std::to_string(sol.face_index) + ": expected " +
                  std::to_string(n - 3) + " diagonals");
    }

    for (size_t f = 0; f < frames.size(); ++f) {
      const PoseFrame &frame = frames[f];

      // All original corner positions for this frame.
      std::vector<V3> corners(static_cast<size_t>(n));
      for (int c = 0; c < n; ++c) {
        const tinyobj::index_t &ix =
            mesh.indices[offset + static_cast<size_t>(c)];
        if (ix.vertex_index < 0 ||
            frame.size() < static_cast<size_t>(3 * ix.vertex_index + 3)) {
          return fail("shape " + std::to_string(sol.shape_index) + " face " +
                     std::to_string(sol.face_index) + " frame " +
                     std::to_string(f) + ": missing vertex position");
        }
        corners[c] = cornerPosition(frame, ix.vertex_index);
      }

      V3 normal{0.0L, 0.0L, 0.0L};
      for (int c = 0; c < n; ++c) {
        normal = normal + cross3(corners[c], corners[(c + 1) % n]);
      }
      const ld face_area2 = length3(normal);
      if (!(face_area2 > static_cast<ld>(options.area_epsilon_abs))) {
        return fail("shape " + std::to_string(sol.shape_index) + " face " +
                   std::to_string(sol.face_index) + " frame " +
                   std::to_string(f) + ": degenerate original face");
      }

      ld sum_tri_area2 = 0.0L;
      ld sum_signed_along_normal = 0.0L;

      // Per-frame independently chosen projection plane: drop the coordinate
      // axis most aligned with the polygon normal.  The 2D signed area of the
      // polygon in that projection fixes the directed order convention, so
      // no external handedness assumption is needed.
      int axis = 0;
      ld axis_abs = std::abs(normal.x);
      if (std::abs(normal.y) > axis_abs) { axis = 1; axis_abs = std::abs(normal.y); }
      if (std::abs(normal.z) > axis_abs) { axis = 2; axis_abs = std::abs(normal.z); }
      const int u_axis = (axis + 1) % 3;
      const int v_axis = (axis + 2) % 3;  // remaining axes in cyclic order
      auto project = [&](const V3 &p) {
        const ld u = (u_axis == 0 ? p.x : (u_axis == 1 ? p.y : p.z));
        const ld v = (v_axis == 0 ? p.x : (v_axis == 1 ? p.y : p.z));
        return std::make_pair(u, v);
      };
      std::vector<std::pair<ld, ld>> projected(static_cast<size_t>(n));
      for (int c = 0; c < n; ++c) {
        projected[c] = project(corners[c]);
      }
      ld poly2 = 0.0L;
      for (int c = 0; c < n; ++c) {
        const auto &q = projected[c];
        const auto &r = projected[(c + 1) % n];
        poly2 += q.first * r.second - q.second * r.first;
      }
      if (!(std::abs(poly2) > 0.0L)) {
        return fail("shape " + std::to_string(sol.shape_index) + " face " +
                   std::to_string(sol.face_index) + " frame " +
                   std::to_string(f) + ": projection collapsed");
      }

      std::vector<std::array<std::pair<ld, ld>, 3>> projected_tris;
      projected_tris.reserve(sol.triangles.size());

      for (const PoseTriangle &tri : sol.triangles) {
        if (tri.corner[0] < 0 || tri.corner[0] >= n ||
            tri.corner[1] < 0 || tri.corner[1] >= n ||
            tri.corner[2] < 0 || tri.corner[2] >= n) {
          return fail("shape " + std::to_string(sol.shape_index) + " face " +
                     std::to_string(sol.face_index) + ": triangle corner slot out of range");
        }
        const V3 &pa = corners[tri.corner[0]];
        const V3 &pb = corners[tri.corner[1]];
        const V3 &pc = corners[tri.corner[2]];
        const V3 tn = cross3(pb - pa, pc - pa);
        const ld tri_area2 = length3(tn);

        if (tri_area2 <= static_cast<ld>(options.area_epsilon_rel) * face_area2 +
                             static_cast<ld>(options.area_epsilon_abs)) {
          return fail("shape " + std::to_string(sol.shape_index) + " face " +
                     std::to_string(sol.face_index) + " frame " +
                     std::to_string(f) + ": zero-area triangle");
        }
        if (dot3(tn, normal) <= 0.0L) {
          return fail("shape " + std::to_string(sol.shape_index) + " face " +
                     std::to_string(sol.face_index) + " frame " +
                     std::to_string(f) + ": flipped triangle");
        }

        sum_tri_area2 += tri_area2;
        sum_signed_along_normal += dot3(tn, normal) / face_area2;

        std::array<std::pair<ld, ld>, 3> q = {
            projected[tri.corner[0]], projected[tri.corner[1]],
            projected[tri.corner[2]]};
        const ld t2 = orient2(q[0], q[1], q[2]);
        if (t2 == 0.0L || (t2 > 0.0L) != (poly2 > 0.0L)) {
          return fail("shape " + std::to_string(sol.shape_index) + " face " +
                     std::to_string(sol.face_index) + " frame " +
                     std::to_string(f) + ": projected orientation mismatch");
        }
        projected_tris.push_back(q);
      }

      // Exact area coverage: the triangle area vectors telescope to the
      // polygon area vector; with all orientations agreeing the sum of the
      // triangle magnitudes must equal the polygon magnitude.
      const ld coverage_tol = 1e-9L;
      if (std::abs(sum_tri_area2 - face_area2) > coverage_tol * face_area2) {
        return fail("shape " + std::to_string(sol.shape_index) + " face " +
                   std::to_string(sol.face_index) + " frame " +
                   std::to_string(f) + ": triangle areas do not cover the polygon "
                                        "(possible gap/overlap)");
      }
      if (std::abs(sum_signed_along_normal - face_area2) >
          coverage_tol * face_area2) {
        return fail("shape " + std::to_string(sol.shape_index) + " face " +
                   std::to_string(sol.face_index) + " frame " +
                   std::to_string(f) + ": signed area sum mismatch");
      }

      // Pairwise interior overlap in the independent projection.
      for (size_t a = 0; a < projected_tris.size(); ++a) {
        for (size_t b = a + 1; b < projected_tris.size(); ++b) {
          if (TrianglesOverlapInterior(projected_tris[a], projected_tris[b])) {
            return fail("shape " + std::to_string(sol.shape_index) + " face " +
                       std::to_string(sol.face_index) + " frame " +
                       std::to_string(f) + ": overlapping triangles");
          }
        }
      }
    }
  }

  if (detail != nullptr) {
    detail->clear();
  }
  return true;
}

}  // namespace pose_tri
