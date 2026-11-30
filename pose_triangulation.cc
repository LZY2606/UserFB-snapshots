//
// pose_triangulation.cc
//
// Offline cross-pose triangulation for TinyObjLoader.
//
// Computes one triangle index set per polygon face that stays valid for
// every given pose of the same vertex numbering, so a renderer can
// vertex-interpolate a morphing prop without re-triangulating each frame
// (where a moving concave corner could flip the chosen internal diagonal).
//

#include "tiny_obj_loader.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace tinyobj {
namespace {

struct Vec2 {
  double x;
  double y;
};

// z component of (b - a) x (c - a)
inline double Cross2(const Vec2 &a, const Vec2 &b, const Vec2 &c) {
  return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

// A polygon pose projected onto its dominant plane. `orient` folds in the
// projection handedness so that `orient * signed_area` stays positive for
// corners kept in their original (loaded) oriented order, even when the
// chosen projection direction looks at the face from the back.
struct PoseProjection {
  std::vector<Vec2> p;  // per-corner 2D coordinates
  double orient;        // +1.0 or -1.0
  double area2;         // doubled polygon area (> 0)
};

// Projects the polygon (corner vertex ids `verts`, positions from
// `positions`) onto the coordinate plane that best preserves its area.
// Returns false when the polygon degenerates (zero area) in this pose.
bool ProjectPolygon(const std::vector<real_t> &positions,
                    const std::vector<int> &verts, PoseProjection *proj) {
  const size_t n = verts.size();

  // Newell's method: each normal component is the doubled signed area of
  // the projection onto the plane perpendicular to that axis.
  double nx = 0.0, ny = 0.0, nz = 0.0;
  for (size_t i = 0; i < n; ++i) {
    const real_t *a = &positions[3 * size_t(verts[i])];
    const real_t *b = &positions[3 * size_t(verts[(i + 1) % n])];
    nx += double(a[1] - b[1]) * double(a[2] + b[2]);
    ny += double(a[2] - b[2]) * double(a[0] + b[0]);
    nz += double(a[0] - b[0]) * double(a[1] + b[1]);
  }

  const double ax = std::fabs(nx);
  const double ay = std::fabs(ny);
  const double az = std::fabs(nz);

  double normal_axis;
  proj->p.resize(n);
  if (ax >= ay && ax >= az) {
    normal_axis = nx;
    for (size_t i = 0; i < n; ++i) {
      const real_t *v = &positions[3 * size_t(verts[i])];
      proj->p[i].x = v[1];
      proj->p[i].y = v[2];
    }
  } else if (ay >= az) {
    normal_axis = ny;
    for (size_t i = 0; i < n; ++i) {
      const real_t *v = &positions[3 * size_t(verts[i])];
      proj->p[i].x = v[2];
      proj->p[i].y = v[0];
    }
  } else {
    normal_axis = nz;
    for (size_t i = 0; i < n; ++i) {
      const real_t *v = &positions[3 * size_t(verts[i])];
      proj->p[i].x = v[0];
      proj->p[i].y = v[1];
    }
  }

  if (normal_axis == 0.0) {
    return false;  // degenerate (zero-area) polygon in this pose
  }
  proj->orient = (normal_axis > 0.0) ? 1.0 : -1.0;
  proj->area2 = std::fabs(normal_axis);
  return true;
}

// Oriented left tests in the pose's projection.
inline bool Left(const PoseProjection &f, size_t a, size_t b, size_t c) {
  return f.orient * Cross2(f.p[a], f.p[b], f.p[c]) > 0.0;
}

inline bool LeftOn(const PoseProjection &f, size_t a, size_t b, size_t c) {
  return f.orient * Cross2(f.p[a], f.p[b], f.p[c]) >= 0.0;
}

// O'Rourke, "Computational Geometry in C": segment a->b lies within the
// interior cone at corner `a` of a simple polygon.
bool InCone(const PoseProjection &f, size_t a, size_t b) {
  const size_t n = f.p.size();
  const size_t prev = (a + n - 1) % n;
  const size_t next = (a + 1) % n;
  if (LeftOn(f, prev, a, next)) {  // convex corner
    return Left(f, a, b, prev) && Left(f, b, a, next);
  }
  // reflex corner
  return !(LeftOn(f, a, b, next) && LeftOn(f, b, a, prev));
}

// Proper (interior-to-interior) segment intersection.
bool SegmentsCrossProperly(const Vec2 &a, const Vec2 &b, const Vec2 &c,
                           const Vec2 &d) {
  const double c1 = Cross2(a, b, c);
  const double c2 = Cross2(a, b, d);
  const double c3 = Cross2(c, d, a);
  const double c4 = Cross2(c, d, b);
  return (c1 * c2 < 0.0) && (c3 * c4 < 0.0);
}

// Diagonal (a, b) is internal to the polygon in this pose: inside the cone
// at both ends and not crossing any edge.
bool DiagonalInternal(const PoseProjection &f, size_t a, size_t b) {
  const size_t n = f.p.size();
  if (!InCone(f, a, b) || !InCone(f, b, a)) {
    return false;
  }
  for (size_t c = 0; c < n; ++c) {
    const size_t d = (c + 1) % n;
    if (c == a || c == b || d == a || d == b) {
      continue;
    }
    if (SegmentsCrossProperly(f.p[a], f.p[b], f.p[c], f.p[d])) {
      return false;
    }
  }
  return true;
}

typedef std::pair<int, int> Diagonal;  // corner index pair, first < second

// Solver for one polygon face shared by all poses.
struct FaceSolver {
  explicit FaceSolver(const std::vector<PoseProjection> &frames)
      : frames(frames), n(frames[0].p.size()) {}

  // Minimum over poses of the oriented triangle area normalized by the
  // polygon area of that pose. <= 0 means the triangle is flipped or
  // zero-area in some pose.
  double TriValue(size_t i, size_t j, size_t k) const {
    double m = std::numeric_limits<double>::infinity();
    for (size_t f = 0; f < frames.size(); ++f) {
      const PoseProjection &fr = frames[f];
      const double v =
          fr.orient * Cross2(fr.p[i], fr.p[j], fr.p[k]) / fr.area2;
      if (v < m) {
        m = v;
      }
    }
    return m;
  }

  // Fills `tri_corners` with n-2 corner index triples of the selected
  // triangulation. Returns false when no triangulation is valid in every
  // pose.
  bool Solve(std::vector<int> *tri_corners) {
    const double kInf = std::numeric_limits<double>::infinity();

    // Diagonals internal in every pose.
    std::vector<std::vector<char> > diag_ok(n, std::vector<char>(n, 0));
    for (size_t i = 0; i < n; ++i) {
      for (size_t j = i + 2; j < n; ++j) {
        if (i == 0 && j == n - 1) {
          continue;  // polygon edge, not a diagonal
        }
        bool ok = true;
        for (size_t f = 0; f < frames.size() && ok; ++f) {
          ok = DiagonalInternal(frames[f], i, j);
        }
        diag_ok[i][j] = diag_ok[j][i] = ok ? 1 : 0;
      }
    }

    // Bottleneck dynamic program over sub-polygons (i..j): the value of a
    // triangulation is the minimum normalized triangle area over all its
    // triangles and all poses.
    std::vector<std::vector<double> > best(n,
                                           std::vector<double>(n, -kInf));
    for (size_t i = 0; i + 1 < n; ++i) {
      best[i][i + 1] = kInf;  // polygon edge: no triangles
    }
    for (size_t len = 2; len < n; ++len) {
      for (size_t i = 0; i + len < n; ++i) {
        const size_t j = i + len;
        double b = -kInf;
        for (size_t k = i + 1; k < j; ++k) {
          if (k > i + 1 && !diag_ok[i][k]) continue;
          if (k < j - 1 && !diag_ok[k][j]) continue;
          const double tv = TriValue(i, k, j);
          if (tv <= 0.0) continue;
          const double cand = std::min(tv, std::min(best[i][k], best[k][j]));
          if (cand > b) {
            b = cand;
          }
        }
        best[i][j] = b;
      }
    }

    const double target = best[0][n - 1];
    if (!(target > 0.0)) {
      return false;  // no triangulation survives every pose
    }

    // Among the bottleneck-optimal triangulations pick the one whose
    // diagonal sequence (sorted by original corner indices) is
    // lexicographically smallest, for a deterministic result.
    diagonals = &diag_ok;
    values = &best;
    this->target = target;
    budget = size_t(1) << 20;  // enumeration safety cap; order is fixed,
                               // so the outcome stays deterministic
    has_result = false;
    std::vector<Diagonal> cur_diags;
    std::vector<int> cur_tris;
    Enumerate(0, n - 1, true, &cur_diags, &cur_tris);

    if (!has_result) {
      return false;
    }
    tri_corners->swap(best_tris);
    return true;
  }

  void Consider(const std::vector<Diagonal> &cur_diags,
                const std::vector<int> &cur_tris) {
    std::vector<Diagonal> sorted = cur_diags;
    std::sort(sorted.begin(), sorted.end());
    if (!has_result || sorted < best_diags) {
      has_result = true;
      best_diags = sorted;
      best_tris = cur_tris;
    }
  }

  // Depth-first enumeration of the bottleneck-optimal triangulations of
  // sub-polygon (i..j). Only the root call (i == 0, j == n - 1) scores a
  // completed triangulation.
  void Enumerate(size_t i, size_t j, bool is_root,
                 std::vector<Diagonal> *cur_diags,
                 std::vector<int> *cur_tris) {
    static const double kTol = 1e-12;
    if (budget == 0) {
      return;
    }
    if (j == i + 1) {
      return;  // polygon edge: nothing to emit
    }
    const std::vector<std::vector<char> > &diag_ok = *diagonals;
    const std::vector<std::vector<double> > &best = *values;
    for (size_t k = i + 1; k < j; ++k) {
      if (k > i + 1 && !diag_ok[i][k]) continue;
      if (k < j - 1 && !diag_ok[k][j]) continue;
      if (TriValue(i, k, j) < target - kTol) continue;
      if (best[i][k] < target - kTol || best[k][j] < target - kTol) continue;

      size_t pushed = 0;
      if (k > i + 1) {
        cur_diags->push_back(Diagonal(int(i), int(k)));
        ++pushed;
      }
      if (k < j - 1) {
        cur_diags->push_back(Diagonal(int(k), int(j)));
        ++pushed;
      }

      // Recurse first so triangles come out in polygon-sweep order.
      const size_t tris_before = cur_tris->size();
      Enumerate(i, k, false, cur_diags, cur_tris);
      Enumerate(k, j, false, cur_diags, cur_tris);

      if (budget == 0) {
        // Enumeration cap hit mid-triangulation: roll back the partial
        // state. The best complete triangulation seen so far is kept.
        cur_tris->resize(tris_before);
        cur_diags->resize(cur_diags->size() - pushed);
        return;
      }

      cur_tris->push_back(int(i));
      cur_tris->push_back(int(k));
      cur_tris->push_back(int(j));

      if (is_root) {
        --budget;
        Consider(*cur_diags, *cur_tris);
        cur_tris->clear();
      }
      cur_diags->resize(cur_diags->size() - pushed);
    }
  }

  const std::vector<PoseProjection> &frames;
  size_t n;

  // Reconstruction state (valid during Solve).
  const std::vector<std::vector<char> > *diagonals;
  const std::vector<std::vector<double> > *values;
  double target;
  size_t budget;
  bool has_result;
  std::vector<Diagonal> best_diags;
  std::vector<int> best_tris;
};

// Triangulates one polygon face (corner vertex ids `verts`) so that the
// result is valid in every pose. Returns false when impossible.
bool TriangulateFaceAcrossPoses(
    const std::vector<std::vector<real_t> > &pose_vertices,
    const std::vector<int> &verts, std::vector<int> *tri_corners) {
  const size_t n = verts.size();
  if (n < 3) {
    return false;
  }

  std::vector<PoseProjection> frames(pose_vertices.size());
  for (size_t p = 0; p < pose_vertices.size(); ++p) {
    if (!ProjectPolygon(pose_vertices[p], verts, &frames[p])) {
      return false;
    }
  }

  tri_corners->clear();
  if (n == 3) {
    // A non-degenerate triangle is its own only triangulation.
    tri_corners->push_back(0);
    tri_corners->push_back(1);
    tri_corners->push_back(2);
    return true;
  }

  FaceSolver solver(frames);
  return solver.Solve(tri_corners);
}

}  // namespace

bool TriangulateAcrossPoses(
    const attrib_t &attrib, const std::vector<shape_t> &shapes,
    const std::vector<std::vector<real_t> > &pose_vertices,
    std::vector<shape_t> *triangulated_shapes,
    std::vector<pose_triangulation_failure_t> *failures, std::string *err) {
  if (triangulated_shapes == NULL || failures == NULL) {
    if (err) {
      *err = "TriangulateAcrossPoses: null output argument.";
    }
    return false;
  }
  if (pose_vertices.size() < 2) {
    if (err) {
      *err = "TriangulateAcrossPoses: at least 2 poses are required.";
    }
    return false;
  }
  for (size_t p = 0; p < pose_vertices.size(); ++p) {
    if (pose_vertices[p].size() != attrib.vertices.size()) {
      if (err) {
        *err =
            "TriangulateAcrossPoses: pose vertex count does not match the "
            "loaded attrib.vertices.";
      }
      return false;
    }
  }

  // Build into a local result so the caller's outputs stay untouched when
  // any face has no common triangulation.
  std::vector<shape_t> result;
  result.reserve(shapes.size());
  std::vector<pose_triangulation_failure_t> bad;

  for (size_t s = 0; s < shapes.size(); ++s) {
    const shape_t &src = shapes[s];
    shape_t dst;
    dst.name = src.name;
    dst.lines = src.lines;
    dst.points = src.points;
    dst.mesh.tags = src.mesh.tags;

    size_t offset = 0;
    const size_t nfaces = src.mesh.num_face_vertices.size();
    for (size_t f = 0; f < nfaces; ++f) {
      const size_t nv = src.mesh.num_face_vertices[f];
      const int material_id =
          (f < src.mesh.material_ids.size()) ? src.mesh.material_ids[f] : -1;
      const unsigned int smoothing_group =
          (f < src.mesh.smoothing_group_ids.size())
              ? src.mesh.smoothing_group_ids[f]
              : 0;

      if (nv < 3 || offset + nv > src.mesh.indices.size()) {
        // Not a polygon face: copy through verbatim.
        for (size_t c = 0; c < nv && offset + c < src.mesh.indices.size();
             ++c) {
          dst.mesh.indices.push_back(src.mesh.indices[offset + c]);
        }
        dst.mesh.num_face_vertices.push_back(src.mesh.num_face_vertices[f]);
        dst.mesh.material_ids.push_back(material_id);
        dst.mesh.smoothing_group_ids.push_back(smoothing_group);
        offset += nv;
        continue;
      }

      std::vector<int> verts(nv);
      bool valid = true;
      for (size_t c = 0; c < nv; ++c) {
        const int vi = src.mesh.indices[offset + c].vertex_index;
        if (vi < 0 || 3 * size_t(vi) + 2 >= attrib.vertices.size()) {
          valid = false;
        }
        verts[c] = vi;
      }

      std::vector<int> tris;
      if (!valid ||
          !TriangulateFaceAcrossPoses(pose_vertices, verts, &tris)) {
        pose_triangulation_failure_t failure;
        failure.shape_index = s;
        failure.face_index = f;
        bad.push_back(failure);
        offset += nv;
        continue;
      }

      // Carry the original corner indices (position/texcoord/normal) plus
      // the face's material and smoothing group into each triangle.
      for (size_t t = 0; t + 2 < tris.size(); t += 3) {
        for (size_t c = 0; c < 3; ++c) {
          dst.mesh.indices.push_back(
              src.mesh.indices[offset + size_t(tris[t + c])]);
        }
        dst.mesh.num_face_vertices.push_back(3);
        dst.mesh.material_ids.push_back(material_id);
        dst.mesh.smoothing_group_ids.push_back(smoothing_group);
      }
      offset += nv;
    }
    result.push_back(dst);
  }

  if (!bad.empty()) {
    *failures = bad;
    if (err) {
      std::string msg =
          "TriangulateAcrossPoses: no common triangulation for";
      for (size_t i = 0; i < bad.size(); ++i) {
        msg += (i == 0) ? " " : ", ";
        msg += "shape " + std::to_string(bad[i].shape_index) + " face " +
               std::to_string(bad[i].face_index);
      }
      msg += ".";
      *err = msg;
    }
    return false;
  }

  triangulated_shapes->swap(result);
  failures->clear();
  return true;
}

}  // namespace tinyobj
