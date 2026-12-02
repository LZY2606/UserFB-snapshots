// Regression tests for the cross-pose shared triangulation offline option.
//
// Registered with task_review/check.h: the harness driver (task_review/driver.c,
// linked in by task_review/bin/c++ when the target is this file) provides
// main() and runs every case listed in task_cases for the three fixed groups
// normal / boundary / compatibility.  All content assertions use TASK_CHECK.
//
// The three required ParseFromString fixtures are:
//   * normal_uv_seam                 - a polygon with a UV seam plus v/vt/vn
//                                      index triples, material and smoothing;
//   * boundary_eliminated_diagonal   - a pentagon whose preferred common
//                                      diagonal is killed by a concave switch
//                                      in a later frame (plus a rotated frame
//                                      exercising an independent projection
//                                      axis);
//   * boundary_no_common_solution    - two frames forcing opposite quad
//                                      diagonals, reporting shape/face ids and
//                                      leaving the caller output untouched.

#include "task_review/check.h"

#include "pose_triangulation.h"
#include "tiny_obj_loader.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using pose_tri::PoseFrame;
using pose_tri::PoseReport;
using pose_tri::PoseTriOptions;
using pose_tri::PoseFaceSolution;
using pose_tri::PoseTriangle;

namespace {

// ---------------------------------------------------------------------------
// Small geometry / fixture helpers
// ---------------------------------------------------------------------------

struct Pt {
  double x, y, z;
};

PoseFrame FrameOf(const std::vector<Pt> &pts) {
  PoseFrame f;
  f.resize(pts.size() * 3u);
  for (size_t i = 0; i < pts.size(); ++i) {
    f[3 * i + 0] = pts[i].x;
    f[3 * i + 1] = pts[i].y;
    f[3 * i + 2] = pts[i].z;
  }
  return f;
}

std::string Num(double v) {
  std::ostringstream os;
  os.precision(17);
  os << v;
  return os.str();
}

// Build a single-shape OBJ whose first `pts.size()` vertex lines are `pts`
// and whose only polygon references all of them in order.
std::string MakeSingleFaceObj(const std::vector<Pt> &pts, unsigned smoothing,
                              const std::string &object_name) {
  std::string s = "o " + object_name + "\n";
  if (smoothing != 0) {
    s += "s " + std::to_string(smoothing) + "\n";
  }
  for (const Pt &p : pts) {
    s += "v " + Num(p.x) + " " + Num(p.y) + " " + Num(p.z) + "\n";
  }
  s += "f";
  for (size_t i = 0; i < pts.size(); ++i) {
    s += " " + std::to_string(i + 1);
  }
  s += "\n";
  return s;
}

tinyobj::ObjReader LoadPolygon(const std::string &obj_text,
                               const std::string &mtl_text = std::string()) {
  tinyobj::ObjReaderConfig config;
  config.triangulate = false;  // keep the original polygons
  config.vertex_color = false;
  tinyobj::ObjReader reader;
  if (!reader.ParseFromString(obj_text, mtl_text, config)) {
    std::fprintf(stderr, "ParseFromString failed: %s\n", reader.Error().c_str());
  }
  return reader;
}

bool HasDiagonal(const PoseFaceSolution &sol, int a, int b) {
  if (a > b) std::swap(a, b);
  return std::find(sol.diagonals.begin(), sol.diagonals.end(),
                   std::make_pair(a, b)) != sol.diagonals.end();
}

std::vector<std::array<int, 3>> SortedTriangleSlots(const PoseFaceSolution &sol) {
  std::vector<std::array<int, 3>> out;
  out.reserve(sol.triangles.size());
  for (const auto &t : sol.triangles) {
    std::array<int, 3> a{t.corner[0], t.corner[1], t.corner[2]};
    std::sort(a.begin(), a.end());
    out.push_back(a);
  }
  std::sort(out.begin(), out.end());
  return out;
}

// ---------------------------------------------------------------------------
// Independent brute-force oracle: enumerate every Catalan triangulation with
// the obviously-correct interval recurrence, evaluate the exact spec metric
// and tie-break, and return the winner.  This is a separate implementation
// from the library DP and cross-checks it on small polygons.
// ---------------------------------------------------------------------------

struct LD3 {
  long double x, y, z;
};
LD3 operator-(const LD3 &a, const LD3 &b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
LD3 operator+(const LD3 &a, const LD3 &b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
long double Dot(const LD3 &a, const LD3 &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
LD3 Cross(const LD3 &a, const LD3 &b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
long double Len(const LD3 &a) { return std::sqrt(Dot(a, a)); }
LD3 ToLD(const Pt &p) { return {(long double)p.x, (long double)p.y, (long double)p.z}; }

bool IsBoundaryPair(int a, int b, int n) {
  if (a > b) std::swap(a, b);
  return (b == a + 1) || (a == 0 && b == n - 1);
}

std::vector<std::vector<std::array<int, 3>>> EnumerateTriangulations(int n) {
  std::function<std::vector<std::vector<std::array<int, 3>>>(int, int)> gen =
      [&](int i, int j) -> std::vector<std::vector<std::array<int, 3>>> {
    if (j - i <= 1) {
      return std::vector<std::vector<std::array<int, 3>>>(1);  // one empty triangulation
    }
    std::vector<std::vector<std::array<int, 3>>> result;
    for (int k = i + 1; k < j; ++k) {
      const auto left = gen(i, k);
      const auto right = gen(k, j);
      for (const auto &l : left) {
        for (const auto &r : right) {
          std::vector<std::array<int, 3>> tri;
          tri.reserve(1 + l.size() + r.size());
          tri.push_back(std::array<int, 3>{i, k, j});
          tri.insert(tri.end(), l.begin(), l.end());
          tri.insert(tri.end(), r.begin(), r.end());
          result.push_back(std::move(tri));
        }
      }
    }
    return result;
  };
  return gen(0, n - 1);
}

struct OracleResult {
  bool found = false;
  long double score = -1.0L;
  std::vector<std::pair<int, int>> diagonals;
};

// Frames are flat xyz arrays indexed by corner slot (single-shape fixtures
// whose OBJ vertex numbering follows the corner order).
OracleResult BruteForceOracle(const std::vector<PoseFrame> &frames, int n) {
  OracleResult best;
  const auto all = EnumerateTriangulations(n);
  for (const auto &tris : all) {
    std::vector<std::pair<int, int>> diags;
    for (const auto &t : tris) {
      const int edges[3][2] = {{t[0], t[1]}, {t[1], t[2]}, {t[2], t[0]}};
      for (const auto &e : edges) {
        int a = e[0], b = e[1];
        if (a > b) std::swap(a, b);
        if (!IsBoundaryPair(a, b, n)) diags.push_back({a, b});
      }
    }
    std::sort(diags.begin(), diags.end());
    diags.erase(std::unique(diags.begin(), diags.end()), diags.end());

    bool feasible = true;
    long double score = std::numeric_limits<long double>::infinity();
    for (const PoseFrame &frame : frames) {
      auto position = [&](int slot) -> LD3 {
        return {(long double)frame[3 * slot], (long double)frame[3 * slot + 1],
                (long double)frame[3 * slot + 2]};
      };
      LD3 normal{0, 0, 0};
      for (int c = 0; c < n; ++c) {
        normal = normal + Cross(position(c), position((c + 1) % n));
      }
      const long double face2 = Len(normal);
      for (const auto &t : tris) {
        const LD3 tn = Cross(position(t[1]) - position(t[0]),
                             position(t[2]) - position(t[0]));
        const long double tri2 = Len(tn);
        if (tri2 <= 1e-12L * face2 || Dot(tn, normal) <= 0.0L) {
          feasible = false;
        }
        score = std::min(score, tri2 / face2);
      }
    }

    if (feasible) {
      if (!best.found || score > best.score ||
          (score == best.score && diags < best.diagonals)) {
        best.found = true;
        best.score = score;
        best.diagonals = diags;
      }
    }
  }
  return best;
}

// ---------------------------------------------------------------------------
// Test-local independent partition verifier: per-frame projection onto the
// plane perpendicular to the dominant polygon-normal axis (chosen anew for
// every frame), directed-order sign checks, area coverage and pairwise
// interior overlap.  Returns an empty string when all invariants hold.
// ---------------------------------------------------------------------------

struct P2 {
  long double x, y;
};
long double Orient2(const P2 &a, const P2 &b, const P2 &c) {
  return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}
bool PointInsideStrict(const P2 &p, const P2 &a, const P2 &b, const P2 &c) {
  const long double o1 = Orient2(a, b, p);
  const long double o2 = Orient2(b, c, p);
  const long double o3 = Orient2(c, a, p);
  return (o1 > 0 && o2 > 0 && o3 > 0) || (o1 < 0 && o2 < 0 && o3 < 0);
}
bool ProperCross(const P2 &a, const P2 &b, const P2 &c, const P2 &d) {
  const long double s1 = Orient2(a, b, c);
  const long double s2 = Orient2(a, b, d);
  const long double s3 = Orient2(c, d, a);
  const long double s4 = Orient2(c, d, b);
  return ((s1 > 0 && s2 < 0) || (s1 < 0 && s2 > 0)) &&
         ((s3 > 0 && s4 < 0) || (s3 < 0 && s4 > 0));
}
bool OverlapInterior(const std::array<P2, 3> &t1, const std::array<P2, 3> &t2) {
  for (int v = 0; v < 3; ++v) {
    if (PointInsideStrict(t1[v], t2[0], t2[1], t2[2])) return true;
    if (PointInsideStrict(t2[v], t1[0], t1[1], t1[2])) return true;
  }
  for (int e1 = 0; e1 < 3; ++e1) {
    for (int e2 = 0; e2 < 3; ++e2) {
      if (ProperCross(t1[e1], t1[(e1 + 1) % 3], t2[e2], t2[(e2 + 1) % 3])) {
        return true;
      }
    }
  }
  return false;
}

std::string VerifyPartition(const std::vector<std::vector<Pt>> &corner_frames,
                            const PoseFaceSolution &sol) {
  const int n = sol.corner_count;
  for (size_t fi = 0; fi < corner_frames.size(); ++fi) {
    const std::vector<Pt> &p = corner_frames[fi];
    if (static_cast<int>(p.size()) != n) return "corner frame size mismatch";

    LD3 normal{0, 0, 0};
    for (int c = 0; c < n; ++c) {
      normal = normal + Cross(ToLD(p[c]), ToLD(p[(c + 1) % n]));
    }
    const long double face2 = Len(normal);
    if (!(face2 > 0.0L)) return "degenerate original face";

    int axis = 0;
    long double best_abs = std::abs(normal.x);
    if (std::abs(normal.y) > best_abs) { axis = 1; best_abs = std::abs(normal.y); }
    if (std::abs(normal.z) > best_abs) { axis = 2; }
    const int ua = (axis + 1) % 3;
    const int va = (axis + 2) % 3;
    auto coord = [&](const Pt &q, int a) {
      return (long double)(a == 0 ? q.x : (a == 1 ? q.y : q.z));
    };
    auto project = [&](const Pt &q) -> P2 { return {coord(q, ua), coord(q, va)}; };

    std::vector<P2> q(n);
    for (int c = 0; c < n; ++c) q[c] = project(p[c]);
    long double poly2 = 0;
    for (int c = 0; c < n; ++c) {
      poly2 += q[c].x * q[(c + 1) % n].y - q[c].y * q[(c + 1) % n].x;
    }
    if (poly2 == 0.0L) return "projection collapsed";

    long double sum_area2 = 0;
    std::vector<std::array<P2, 3>> qtris;
    for (const auto &t : sol.triangles) {
      const LD3 a = ToLD(p[t.corner[0]]);
      const LD3 b = ToLD(p[t.corner[1]]);
      const LD3 c = ToLD(p[t.corner[2]]);
      const LD3 tn = Cross(b - a, c - a);
      const long double tri2 = Len(tn);
      if (tri2 <= 1e-12L * face2) return "zero-area triangle";
      if (Dot(tn, normal) <= 0.0L) return "flipped triangle";
      sum_area2 += tri2;

      std::array<P2, 3> qt{q[t.corner[0]], q[t.corner[1]], q[t.corner[2]]};
      const long double t2 = Orient2(qt[0], qt[1], qt[2]);
      if (t2 == 0.0L || (t2 > 0) != (poly2 > 0)) return "projected orientation flip";
      qtris.push_back(qt);
    }
    if (std::abs(sum_area2 - face2) > 1e-9L * face2) {
      return "area coverage mismatch (gap or overlap)";
    }
    for (size_t i = 0; i < qtris.size(); ++i) {
      for (size_t j = i + 1; j < qtris.size(); ++j) {
        if (OverlapInterior(qtris[i], qtris[j])) return "interior overlap";
      }
    }
  }
  return std::string();
}

// ---------------------------------------------------------------------------
// Fixture coordinate tables (also used to build the matching PoseFrames)
// ---------------------------------------------------------------------------

// Sample A: UV-seam hexagon.  The closing boundary edge (slot 5 -> slot 0)
// is the UV cut: its endpoints carry u=0.05 and u=0.95 with separate vt and
// vn indices.
const std::string kUvSeamObj =
    "# UV seam fixture\n"
    "mtllib seam.mtl\n"
    "o uv_seam_plate\n"
    "usemtl seam_mat\n"
    "s 13\n"
    "v 0 0 0\n"
    "v 3 0 0\n"
    "v 4 1 0\n"
    "v 4 3 0\n"
    "v 2 4 0\n"
    "v 0 3 0\n"
    "vt 0.95 0.00\n"
    "vt 0.30 0.00\n"
    "vt 0.40 0.10\n"
    "vt 0.40 0.30\n"
    "vt 0.20 0.40\n"
    "vt 0.05 0.30\n"
    "vn 0 0 1\n"
    "vn 0 0 1\n"
    "vn 0 0 1\n"
    "vn 0 0 1\n"
    "vn 0 0 1\n"
    "vn 0 0 1\n"
    "f 1/1/1 2/2/2 3/3/3 4/4/4 5/5/5 6/6/6\n";
const std::string kSeamMtl = "newmtl seam_mat\nKd 0.8 0.2 0.2\nKa 0.1 0.1 0.1\n";

const std::vector<Pt> kA0 = {{0, 0, 0}, {3, 0, 0}, {4, 1, 0},
                             {4, 3, 0}, {2, 4, 0}, {0, 3, 0}};
const std::vector<Pt> kA1 = {{0, 0, 0}, {3, 0, 0}, {4, 1.2, 0},
                             {4.2, 3, 0}, {2.2, 4.2, 0}, {0, 3, 0}};

// Tie-break quad: unit square and its uniform x2 scale; both diagonals give
// the same bottleneck 0.5, so the lex-smallest sequence [(0,2)] must win.
const std::vector<Pt> kT0 = {{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}};
const std::vector<Pt> kT1 = {{0, 0, 0}, {2, 0, 0}, {2, 2, 0}, {0, 2, 0}};

// Strict max-min quad: scheme (0,2) bottleneck 0.20, scheme (1,3) 0.4333.
// The optimizer must choose [(1,3)] even though it is lex-larger.
const std::vector<Pt> kO0 = {{4, 0, 0}, {12, 2, 0}, {4, 12, 0}, {2, 6, 0}};
const std::vector<Pt> kO1 = {{2, 0, 0}, {6, 1, 0}, {2, 6, 0}, {1, 3, 0}};

// Sample B: pentagon.  Frame 0 is a convex chamfered plate.  Frame 1 moves
// corner 4 inward so it becomes reflex: the wrap ear (0,3,4) flips
// orientation, eliminating every triangulation containing diagonal (0,3)
// (fans [(0,2),(0,3)] and [(0,3),(1,3)]).  The shared optimum is
// [(1,3),(1,4)] (a score tie with [(1,4),(2,4)] broken by the lex rule).
const std::vector<Pt> kB0 = {{0, 0, 0}, {4, 0, 0}, {4, 2, 0}, {2, 3, 0}, {0, 2, 0}};
const std::vector<Pt> kB1 = {{0, 0, 0}, {4, 0, 0}, {4, 2, 0}, {2, 3, 0}, {1, 1, 0}};
// Frame 2 is kB1 rotated by +90 degrees about X: (x,y,0) -> (x,0,y), i.e.
// the polygon now lies in the XZ plane with a different dominant normal
// axis; normalized areas and orientation consistency are unchanged.
const std::vector<Pt> kB2 = {{0, 0, 0}, {4, 0, 0}, {4, 0, 2}, {2, 0, 3}, {1, 0, 1}};

// Sample C: two concave quads forcing opposite diagonals.
// C0 reflex at slot 2 -> only [(0,2)] valid.
const std::vector<Pt> kC0 = {{0, 0, 0}, {4, 0, 0}, {2, 1, 0}, {0, 4, 0}};
// C1 reflex at slot 1 -> only [(1,3)] valid.
const std::vector<Pt> kC1 = {{4, 0, 0}, {2, 1, 0}, {0, 4, 0}, {0, 0, 0}};

// Multi-shape OBJ for the no-common-solution sample.  Global vertex numbering
// is shared across shapes:
//   v 1..4  -> c_good square (slots global 0..3)
//   v 5..7  -> c_bad triangle face (global 4..6), face ordinal 0 of shape 1
//   v 8..11 -> c_bad impossible quad in frame 0 (global 7..10), face ordinal 1
const std::string kNoIntersectionObj =
    "o c_good\n"
    "v 0 0 0\n"
    "v 2 0 0\n"
    "v 2 2 0\n"
    "v 0 2 0\n"
    "f 1 2 3 4\n"
    "o c_bad\n"
    "v 0 0 0\n"
    "v 1 0 0\n"
    "v 0 1 0\n"
    "f 5 6 7\n"
    "s 5\n"
    "v 0 0 0\n"
    "v 4 0 0\n"
    "v 2 1 0\n"
    "v 0 4 0\n"
    "f 8 9 10 11\n";

// Global frame tables matching kNoIntersectionObj vertex order.
std::vector<Pt> GlobalCFrame0() {
  std::vector<Pt> g;
  g.insert(g.end(), {{0, 0, 0}, {2, 0, 0}, {2, 2, 0}, {0, 2, 0}});
  g.insert(g.end(), {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}});
  g.insert(g.end(), kC0.begin(), kC0.end());
  return g;
}
std::vector<Pt> GlobalCFrame1() {
  std::vector<Pt> g;
  g.insert(g.end(), {{0, 0, 0}, {2, 0, 0}, {2, 2, 0}, {0, 2, 0}});
  g.insert(g.end(), {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}});
  g.insert(g.end(), kC1.begin(), kC1.end());
  return g;
}

// Extra oracle-loop polygons.
const std::vector<Pt> kE0 = {{0, 0, 0}, {5, 0, 0}, {6, 1, 0},
                             {6, 3, 0}, {3, 5, 0}, {0, 4, 0}};
const std::vector<Pt> kE1 = {{0, 0, 0}, {5, 0, 0}, {6, 1.5, 0},
                             {6.3, 3, 0}, {3.2, 5.2, 0}, {0, 4, 0}};
const std::vector<Pt> kH0 = {{0, 0, 0}, {4, 0, 0}, {5, 1, 0}, {5, 3, 0},
                             {3, 4, 0}, {1, 4, 0}, {0, 2, 0}};
const std::vector<Pt> kH1 = {{0, 0, 0}, {4, 0, 0}, {5, 1.2, 0}, {5.2, 3, 0},
                             {3, 4.2, 0}, {1, 4, 0}, {0, 2, 0}};

// The exact baseline.cpp fixture: single-frame loader behavior must not change.
const std::string kBaselineMesh =
    "v 0 0 0\nv 2 0 0\nv 2 2 0\nv 0 2 0\n"
    "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\n"
    "o plate\ns 7\nf 1/4 2/1 3/2 4/3\n";

}  // namespace

// ---------------------------------------------------------------------------
// Group normal
// ---------------------------------------------------------------------------

static int RunNormalUvSeam() {
  tinyobj::ObjReader reader = LoadPolygon(kUvSeamObj, kSeamMtl);
  TASK_CHECK(reader.Valid());
  TASK_CHECK(reader.GetMaterials().size() == 1);
  TASK_CHECK(reader.GetShapes().size() == 1);

  const tinyobj::mesh_t &raw = reader.GetShapes().at(0).mesh;
  TASK_CHECK(raw.num_face_vertices.size() == 1);
  TASK_CHECK(raw.num_face_vertices.at(0) == 6);
  TASK_CHECK(raw.indices.size() == 6);
  TASK_CHECK(raw.material_ids.size() == 1);
  TASK_CHECK(raw.material_ids.at(0) == 0);  // usemtl seam_mat resolved via mtl text
  TASK_CHECK(raw.smoothing_group_ids.size() == 1);
  TASK_CHECK(raw.smoothing_group_ids.at(0) == 13);

  // The UV seam really is present in the loaded attribute data.
  const std::vector<tinyobj::real_t> &uv = reader.GetAttrib().texcoords;
  TASK_CHECK(uv.size() >= 12);
  TASK_CHECK(std::fabs(static_cast<double>(uv[0]) - 0.95) < 1e-5);  // corner 0 vt1
  TASK_CHECK(std::fabs(static_cast<double>(uv[2 * 5]) - 0.05) < 1e-5);  // corner 5 vt6

  const std::vector<PoseFrame> frames = {FrameOf(kA0), FrameOf(kA1)};
  PoseReport report;
  TASK_CHECK(pose_tri::BuildSharedPoseTriangulation(reader, frames, &report));
  TASK_CHECK(report.ok);
  TASK_CHECK(report.faces.size() == 1);

  const PoseFaceSolution &sol = report.faces.at(0);
  TASK_CHECK(sol.shape_index == 0);
  TASK_CHECK(sol.face_index == 0);
  TASK_CHECK(sol.corner_count == 6);
  TASK_CHECK(sol.triangles.size() == 4);
  TASK_CHECK(sol.diagonals ==
             (std::vector<std::pair<int, int>>{{1, 5}, {2, 5}, {3, 5}}));
  TASK_CHECK(sol.material_id == 0);
  TASK_CHECK(sol.smoothing_group == 13u);
  TASK_CHECK(sol.bottleneck > 0.14 && sol.bottleneck < 0.16);

  // Every emitted corner carries the exact source position/texcoord/normal
  // index triple of its original polygon slot (UV seam is never welded).
  for (const PoseTriangle &tri : sol.triangles) {
    for (int q = 0; q < 3; ++q) {
      const int slot = tri.corner[q];
      TASK_CHECK(slot >= 0 && slot < 6);
      TASK_CHECK(tri.index[q].vertex_index == raw.indices[slot].vertex_index);
      TASK_CHECK(tri.index[q].texcoord_index == raw.indices[slot].texcoord_index);
      TASK_CHECK(tri.index[q].normal_index == raw.indices[slot].normal_index);
    }
  }
  // Spot-check the seam endpoints specifically.
  bool saw_slot0 = false, saw_slot5 = false;
  for (const PoseTriangle &tri : sol.triangles) {
    for (int q = 0; q < 3; ++q) {
      if (tri.corner[q] == 0) {
        saw_slot0 = true;
        TASK_CHECK(tri.index[q].texcoord_index == 0);
        TASK_CHECK(tri.index[q].normal_index == 0);
        TASK_CHECK(tri.index[q].vertex_index == 0);
      }
      if (tri.corner[q] == 5) {
        saw_slot5 = true;
        TASK_CHECK(tri.index[q].texcoord_index == 5);
        TASK_CHECK(tri.index[q].normal_index == 5);
        TASK_CHECK(tri.index[q].vertex_index == 5);
      }
    }
  }
  TASK_CHECK(saw_slot0 && saw_slot5);

  // Library validator + test-local independent partition verification.
  std::string why;
  TASK_CHECK(pose_tri::ValidatePoseSolution(reader, frames, report,
                                            PoseTriOptions{}, &why));
  if (!why.empty()) std::fprintf(stderr, "uv-seam validator: %s\n", why.c_str());
  const std::string partition = VerifyPartition({kA0, kA1}, sol);
  if (!partition.empty()) std::fprintf(stderr, "uv-seam partition: %s\n", partition.c_str());
  TASK_CHECK(partition.empty());

  // Independent brute-force oracle agrees on the exact winner.
  const OracleResult oracle = BruteForceOracle(frames, 6);
  TASK_CHECK(oracle.found);
  TASK_CHECK(oracle.diagonals == sol.diagonals);

  // Determinism: a second solve yields the same topology and triangle slots.
  PoseReport again;
  TASK_CHECK(pose_tri::BuildSharedPoseTriangulation(reader, frames, &again));
  TASK_CHECK(again.faces.at(0).diagonals == sol.diagonals);
  TASK_CHECK(SortedTriangleSlots(again.faces.at(0)) == SortedTriangleSlots(sol));
  return 0;
}

static int RunNormalTieBreak() {
  tinyobj::ObjReader reader = LoadPolygon(MakeSingleFaceObj(kT0, 2, "tie_quad"));
  TASK_CHECK(reader.Valid());
  const std::vector<PoseFrame> frames = {FrameOf(kT0), FrameOf(kT1)};

  PoseReport report;
  TASK_CHECK(pose_tri::BuildSharedPoseTriangulation(reader, frames, &report));
  TASK_CHECK(report.ok);
  const PoseFaceSolution &sol = report.faces.at(0);
  TASK_CHECK(sol.corner_count == 4);
  TASK_CHECK(sol.triangles.size() == 2);
  // Exact score tie between the two quad diagonals -> lex-smallest sequence.
  TASK_CHECK(sol.diagonals == (std::vector<std::pair<int, int>>{{0, 2}}));
  TASK_CHECK(!HasDiagonal(sol, 1, 3));
  TASK_CHECK(std::fabs(sol.bottleneck - 0.5) < 1e-12);
  const auto slots = SortedTriangleSlots(sol);
  const std::vector<std::array<int, 3>> expected = {
      std::array<int, 3>{0, 1, 2}, std::array<int, 3>{0, 2, 3}};
  TASK_CHECK(slots == expected);

  std::string why;
  TASK_CHECK(pose_tri::ValidatePoseSolution(reader, frames, report,
                                            PoseTriOptions{}, &why));
  TASK_CHECK(VerifyPartition({kT0, kT1}, sol).empty());
  const OracleResult oracle = BruteForceOracle(frames, 4);
  TASK_CHECK(oracle.found);
  TASK_CHECK(oracle.diagonals == sol.diagonals);
  return 0;
}

static int RunNormalMaxMinOverridesTie() {
  tinyobj::ObjReader reader = LoadPolygon(MakeSingleFaceObj(kO0, 0, "strict_quad"));
  TASK_CHECK(reader.Valid());
  const std::vector<PoseFrame> frames = {FrameOf(kO0), FrameOf(kO1)};

  PoseReport report;
  TASK_CHECK(pose_tri::BuildSharedPoseTriangulation(reader, frames, &report));
  TASK_CHECK(report.ok);
  const PoseFaceSolution &sol = report.faces.at(0);
  // The lex-first diagonal (0,2) has the worse bottleneck (0.20); the
  // max-min objective must select (1,3) with bottleneck ~0.4333.
  TASK_CHECK(sol.diagonals == (std::vector<std::pair<int, int>>{{1, 3}}));
  TASK_CHECK(!HasDiagonal(sol, 0, 2));
  TASK_CHECK(sol.bottleneck > 0.42 && sol.bottleneck < 0.45);

  const OracleResult oracle = BruteForceOracle(frames, 4);
  TASK_CHECK(oracle.found);
  TASK_CHECK(oracle.diagonals == sol.diagonals);
  TASK_CHECK(pose_tri::ValidatePoseSolution(reader, frames, report));
  TASK_CHECK(VerifyPartition({kO0, kO1}, sol).empty());
  return 0;
}

// Cross-check the DP solver against the independent Catalan brute force on a
// data-driven set of small polygons, including the genuinely unsolvable one.
static int RunNormalOracleCrossCheck() {
  struct Fixture {
    const char *name;
    std::vector<std::vector<Pt>> frames;
    bool expect_solution;
    std::vector<std::pair<int, int>> expected_diags;  // empty when unsolvable
  };
  const std::vector<Fixture> fixtures = {
      {"tie_quad", {kT0, kT1}, true, {{0, 2}}},
      {"strict_quad", {kO0, kO1}, true, {{1, 3}}},
      {"uv_seam_hex", {kA0, kA1}, true, {{1, 5}, {2, 5}, {3, 5}}},
      {"eliminated_pent", {kB0, kB1}, true, {{1, 3}, {1, 4}}},
      {"conflict_quad", {kC0, kC1}, false, {}},
      {"deformed_hex", {kE0, kE1}, true, {}},   // oracle decides the key
      {"deformed_hept", {kH0, kH1}, true, {}},  // oracle decides the key
  };

  for (const Fixture &fx : fixtures) {
    tinyobj::ObjReader reader = LoadPolygon(MakeSingleFaceObj(fx.frames[0], 0, fx.name));
    TASK_CHECK(reader.Valid());
    std::vector<PoseFrame> frames;
    for (const auto &f : fx.frames) frames.push_back(FrameOf(f));

    PoseReport report;
    const bool ok = pose_tri::BuildSharedPoseTriangulation(reader, frames, &report);
    const OracleResult oracle = BruteForceOracle(frames, static_cast<int>(fx.frames[0].size()));

    if (fx.expect_solution) {
      TASK_CHECK(ok);
      TASK_CHECK(report.ok);
      TASK_CHECK(oracle.found);
      const PoseFaceSolution &sol = report.faces.at(0);
      TASK_CHECK(sol.diagonals == oracle.diagonals);  // DP == exhaustive spec
      if (!fx.expected_diags.empty()) {
        TASK_CHECK(sol.diagonals == fx.expected_diags);
      }
      std::string why;
      TASK_CHECK(pose_tri::ValidatePoseSolution(reader, frames, report,
                                                PoseTriOptions{}, &why));
      if (!why.empty()) std::fprintf(stderr, "%s validator: %s\n", fx.name, why.c_str());
      TASK_CHECK(why.empty());
    } else {
      TASK_CHECK(!ok);
      TASK_CHECK(!report.ok);
      TASK_CHECK(!oracle.found);  // the fixture really has no intersection
      TASK_CHECK(report.shape_index == 0);
      TASK_CHECK(report.face_index == 0);
      TASK_CHECK(!report.error.empty());
    }
  }
  return 0;
}

// ---------------------------------------------------------------------------
// Group boundary
// ---------------------------------------------------------------------------

static int RunBoundaryEliminatedDiagonal() {
  tinyobj::ObjReader reader = LoadPolygon(MakeSingleFaceObj(kB0, 9, "pose_b"));
  TASK_CHECK(reader.Valid());
  const tinyobj::mesh_t &raw = reader.GetShapes().at(0).mesh;
  TASK_CHECK(raw.num_face_vertices.at(0) == 5);
  TASK_CHECK(raw.smoothing_group_ids.at(0) == 9);

  // Document the elimination cause in frame 1: the wrap ear (0,3,4) of the
  // reflex corner 4 has negative orientation while the polygon stays CCW.
  auto cross2 = [](const std::vector<Pt> &p, int a, int b, int c) {
    return (p[b].x - p[a].x) * (p[c].y - p[a].y) -
           (p[b].y - p[a].y) * (p[c].x - p[a].x);
  };
  long double poly_s2 = 0;
  for (int c = 0; c < 5; ++c) {
    poly_s2 += (long double)kB1[c].x * kB1[(c + 1) % 5].y -
               (long double)kB1[c].y * kB1[(c + 1) % 5].x;
  }
  TASK_CHECK(poly_s2 > 0);
  TASK_CHECK(cross2(kB1, 0, 3, 4) < 0);  // flipped ear kills diag (0,3) schemes

  // Three frames: convex base, concave switch, and a rotated XZ pose.
  const std::vector<PoseFrame> frames = {FrameOf(kB0), FrameOf(kB1), FrameOf(kB2)};
  PoseReport report;
  TASK_CHECK(pose_tri::BuildSharedPoseTriangulation(reader, frames, &report));
  TASK_CHECK(report.ok);
  const PoseFaceSolution &sol = report.faces.at(0);

  // The shared answer no longer contains the eliminated diagonal (0,3); the
  // max-min optimum (with the lex tie-break over the two 0.20 schemes) is
  // the fan at corner 1: [(1,3),(1,4)].
  TASK_CHECK(sol.diagonals ==
             (std::vector<std::pair<int, int>>{{1, 3}, {1, 4}}));
  TASK_CHECK(!HasDiagonal(sol, 0, 3));
  TASK_CHECK(!HasDiagonal(sol, 0, 2));
  const std::vector<std::array<int, 3>> slots = SortedTriangleSlots(sol);
  const std::vector<std::array<int, 3>> expected_slots = {
      std::array<int, 3>{0, 1, 4}, std::array<int, 3>{1, 2, 3},
      std::array<int, 3>{1, 3, 4}};
  TASK_CHECK(slots == expected_slots);
  TASK_CHECK(sol.smoothing_group == 9u);
  for (const auto &tri : sol.triangles) {
    for (int q = 0; q < 3; ++q) {
      TASK_CHECK(tri.index[q].vertex_index ==
                 raw.indices[tri.corner[q]].vertex_index);
    }
  }

  std::string why;
  TASK_CHECK(pose_tri::ValidatePoseSolution(reader, frames, report,
                                            PoseTriOptions{}, &why));
  if (!why.empty()) std::fprintf(stderr, "eliminated validator: %s\n", why.c_str());
  TASK_CHECK(why.empty());
  const std::string partition = VerifyPartition({kB0, kB1, kB2}, sol);
  if (!partition.empty())
    std::fprintf(stderr, "eliminated partition: %s\n", partition.c_str());
  TASK_CHECK(partition.empty());

  // The 2-frame oracle (rotation preserves normalized metrics) agrees.
  const OracleResult oracle = BruteForceOracle({FrameOf(kB0), FrameOf(kB1)}, 5);
  TASK_CHECK(oracle.found);
  TASK_CHECK(oracle.diagonals == sol.diagonals);
  return 0;
}

static int RunBoundaryNoCommonSolution() {
  tinyobj::ObjReader reader = LoadPolygon(kNoIntersectionObj);
  TASK_CHECK(reader.Valid());
  TASK_CHECK(reader.GetShapes().size() == 2);

  const tinyobj::mesh_t &good = reader.GetShapes().at(0).mesh;
  const tinyobj::mesh_t &bad = reader.GetShapes().at(1).mesh;
  TASK_CHECK(good.num_face_vertices.size() == 1);
  TASK_CHECK(good.num_face_vertices.at(0) == 4);
  TASK_CHECK(bad.num_face_vertices.size() == 2);
  TASK_CHECK(bad.num_face_vertices.at(0) == 3);  // triangle face ordinal 0
  TASK_CHECK(bad.num_face_vertices.at(1) == 4);  // impossible quad face ordinal 1
  TASK_CHECK(bad.indices.size() == 7);

  // The standalone quad fixture really has an empty common solution set.
  const OracleResult oracle_c =
      BruteForceOracle({FrameOf(kC0), FrameOf(kC1)}, 4);
  TASK_CHECK(!oracle_c.found);

  const std::vector<PoseFrame> frames = {FrameOf(GlobalCFrame0()),
                                         FrameOf(GlobalCFrame1())};

  // Caller's existing output must survive the failed Apply untouched.
  std::vector<tinyobj::shape_t> caller_output(1);
  caller_output.at(0).name = "CALLER_KEEP_ME";
  const std::string sentinel_name = caller_output.at(0).name;

  PoseReport report;
  const bool applied = pose_tri::ApplySharedPoseTriangulation(
      reader, frames, &caller_output, &report);
  TASK_CHECK(!applied);
  TASK_CHECK(!report.ok);
  TASK_CHECK(report.shape_index == 1);  // second shape `c_bad`
  TASK_CHECK(report.face_index == 1);  // second polygon in that shape's mesh
  TASK_CHECK(report.shape_name == "c_bad");
  TASK_CHECK(!report.error.empty());

  // Caller output unchanged.
  TASK_CHECK(caller_output.size() == 1);
  TASK_CHECK(caller_output.at(0).name == sentinel_name);
  TASK_CHECK(caller_output.at(0).mesh.indices.empty());

  // The input reader and its original polygon output are unchanged.
  TASK_CHECK(reader.GetShapes().size() == 2);
  TASK_CHECK(reader.GetShapes().at(0).name == "c_good");
  TASK_CHECK(reader.GetShapes().at(1).name == "c_bad");
  TASK_CHECK(reader.GetShapes().at(1).mesh.indices.size() == 7);
  TASK_CHECK(reader.GetShapes().at(1).mesh.num_face_vertices.at(1) == 4);

  // Build directly reports the same coordinates and never claims success.
  PoseReport direct;
  TASK_CHECK(!pose_tri::BuildSharedPoseTriangulation(reader, frames, &direct));
  TASK_CHECK(direct.shape_index == 1);
  TASK_CHECK(direct.face_index == 1);
  return 0;
}

static int RunBoundaryTriangleAndInputs() {
  const std::vector<Pt> tri0 = {{0, 0, 0}, {2, 0, 0}, {0, 2, 0}};
  const std::vector<Pt> tri1 = {{0, 0, 0}, {3, 0, 0}, {0, 3, 0}};
  tinyobj::ObjReader reader = LoadPolygon(MakeSingleFaceObj(tri0, 0, "tri"));
  TASK_CHECK(reader.Valid());
  const std::vector<PoseFrame> frames = {FrameOf(tri0), FrameOf(tri1)};

  PoseReport report;
  TASK_CHECK(pose_tri::BuildSharedPoseTriangulation(reader, frames, &report));
  TASK_CHECK(report.ok);
  const PoseFaceSolution &sol = report.faces.at(0);
  TASK_CHECK(sol.corner_count == 3);
  TASK_CHECK(sol.triangles.size() == 1);
  TASK_CHECK(sol.diagonals.empty());
  TASK_CHECK(SortedTriangleSlots(sol) ==
             (std::vector<std::array<int, 3>>{std::array<int, 3>{0, 1, 2}}));
  TASK_CHECK(pose_tri::ValidatePoseSolution(reader, frames, report));
  TASK_CHECK(VerifyPartition({tri0, tri1}, sol).empty());

  // A frame in which the original polygon collapses to a line is no common
  // solution; the offending face is reported.
  const std::vector<Pt> collapsed = {{0, 0, 0}, {1, 0, 0}, {2, 0, 0}};
  PoseReport bad;
  TASK_CHECK(!pose_tri::BuildSharedPoseTriangulation(
      reader, {FrameOf(tri0), FrameOf(collapsed)}, &bad));
  TASK_CHECK(!bad.ok);
  TASK_CHECK(bad.shape_index == 0);
  TASK_CHECK(bad.face_index == 0);
  TASK_CHECK(!bad.error.empty());

  // Fewer than two frames is an argument-level failure (no shape/face).
  PoseReport one;
  TASK_CHECK(!pose_tri::BuildSharedPoseTriangulation(reader, {FrameOf(tri0)}, &one));
  TASK_CHECK(one.shape_index == -1);
  TASK_CHECK(one.face_index == -1);
  TASK_CHECK(!one.error.empty());
  return 0;
}

// ---------------------------------------------------------------------------
// Group compatibility
// ---------------------------------------------------------------------------

static int RunCompatibilitySingleFrameLoaderUnchanged() {
  // The exact fixture from task_baseline/baseline.cpp: the original
  // single-frame TinyObjLoader behavior must remain intact.
  tinyobj::ObjReaderConfig polygon_config;
  polygon_config.triangulate = false;
  tinyobj::ObjReader polygon_reader;
  TASK_CHECK(polygon_reader.ParseFromString(kBaselineMesh, "", polygon_config));
  const tinyobj::mesh_t &raw = polygon_reader.GetShapes().at(0).mesh;
  TASK_CHECK(raw.num_face_vertices.at(0) == 4);
  TASK_CHECK(raw.indices.at(0).texcoord_index == 3);
  TASK_CHECK(raw.smoothing_group_ids.at(0) == 7);

  tinyobj::ObjReaderConfig triangle_config;  // default triangulate=true
  TASK_CHECK(triangle_config.triangulate == true);
  tinyobj::ObjReader triangle_reader;
  TASK_CHECK(triangle_reader.ParseFromString(kBaselineMesh, "", triangle_config));
  TASK_CHECK(triangle_reader.GetShapes().at(0).mesh.indices.size() == 6);

  // The new offline path consumes the polygon-preserving load and two frames
  // derived from the same vertex numbering (base + uniform scale).
  const PoseFrame base_frame = pose_tri::MakeFrameFromAttrib(polygon_reader.GetAttrib());
  TASK_CHECK(base_frame.size() == 12);  // 4 vertices * xyz
  PoseFrame scaled_frame = base_frame;
  for (double &v : scaled_frame) v *= 2.0;
  const std::vector<PoseFrame> frames = {base_frame, scaled_frame};

  PoseReport report;
  TASK_CHECK(pose_tri::BuildSharedPoseTriangulation(polygon_reader, frames, &report));
  TASK_CHECK(report.ok);
  const PoseFaceSolution &sol = report.faces.at(0);
  TASK_CHECK(sol.diagonals == (std::vector<std::pair<int, int>>{{0, 2}}));  // symmetric tie
  TASK_CHECK(sol.smoothing_group == 7u);

  std::vector<tinyobj::shape_t> out;
  TASK_CHECK(pose_tri::ApplySharedPoseTriangulation(polygon_reader, frames, &out, &report));
  TASK_CHECK(out.size() == 1);
  const tinyobj::mesh_t &om = out.at(0).mesh;
  TASK_CHECK(om.indices.size() == 6);
  TASK_CHECK(om.num_face_vertices.size() == 2);
  TASK_CHECK(om.num_face_vertices.at(0) == 3);
  TASK_CHECK(om.num_face_vertices.at(1) == 3);
  TASK_CHECK(om.material_ids.size() == 2);
  const std::vector<unsigned int> expected_smoothing = {7u, 7u};
  TASK_CHECK(om.smoothing_group_ids == expected_smoothing);

  // Every flattened output index is the exact source corner triple.
  for (size_t ti = 0; ti < sol.triangles.size(); ++ti) {
    const PoseTriangle &tri = sol.triangles.at(ti);
    for (int q = 0; q < 3; ++q) {
      const size_t out_pos = ti * 3u + static_cast<size_t>(q);
      const tinyobj::index_t &src = raw.indices[tri.corner[q]];
      TASK_CHECK(om.indices[out_pos].vertex_index == src.vertex_index);
      TASK_CHECK(om.indices[out_pos].texcoord_index == src.texcoord_index);
      TASK_CHECK(om.indices[out_pos].normal_index == src.normal_index);
    }
  }
  // The polygon-preserving reader output is still the original quad.
  TASK_CHECK(polygon_reader.GetShapes().at(0).mesh.indices.size() == 4);
  TASK_CHECK(polygon_reader.GetShapes().at(0).mesh.num_face_vertices.at(0) == 4);
  return 0;
}

static int RunCompatibilityApplyOutputStructure() {
  tinyobj::ObjReader reader = LoadPolygon(kUvSeamObj, kSeamMtl);
  TASK_CHECK(reader.Valid());
  const std::vector<PoseFrame> frames = {FrameOf(kA0), FrameOf(kA1)};

  PoseReport report;
  std::vector<tinyobj::shape_t> out;
  TASK_CHECK(pose_tri::ApplySharedPoseTriangulation(reader, frames, &out, &report));
  TASK_CHECK(report.ok);
  TASK_CHECK(out.size() == reader.GetShapes().size());
  TASK_CHECK(out.at(0).name == "uv_seam_plate");

  const tinyobj::mesh_t &om = out.at(0).mesh;
  TASK_CHECK(om.num_face_vertices.size() == 4);
  TASK_CHECK(om.indices.size() == 12);
  for (unsigned int nfv : om.num_face_vertices) TASK_CHECK(nfv == 3);
  TASK_CHECK(om.material_ids.size() == 4);
  for (int mid : om.material_ids) TASK_CHECK(mid == 0);
  TASK_CHECK(om.smoothing_group_ids.size() == 4);
  for (unsigned int sg : om.smoothing_group_ids) TASK_CHECK(sg == 13u);

  // Applied output itself triangulates validly in every frame through the
  // same invariant check on the report.
  std::string why;
  TASK_CHECK(pose_tri::ValidatePoseSolution(reader, frames, report,
                                            PoseTriOptions{}, &why));
  TASK_CHECK(why.empty());

  // The source reader remains polygon-preserved after Apply.
  const tinyobj::mesh_t &raw = reader.GetShapes().at(0).mesh;
  TASK_CHECK(raw.num_face_vertices.size() == 1);
  TASK_CHECK(raw.num_face_vertices.at(0) == 6);
  TASK_CHECK(raw.indices.size() == 6);
  return 0;
}

// ---------------------------------------------------------------------------
// Registration consumed by task_review/driver.c.  No main() is defined here.
// ---------------------------------------------------------------------------

extern "C" const task_case task_cases[] = {
    {"normal", "uv_seam_carries_three_index_sets_material_smoothing", RunNormalUvSeam},
    {"normal", "quad_exact_tie_uses_lexicographic_diagonal_sequence", RunNormalTieBreak},
    {"normal", "max_min_normalized_area_beats_lex_tie_break", RunNormalMaxMinOverridesTie},
    {"normal", "dp_solver_matches_independent_catalan_bruteforce", RunNormalOracleCrossCheck},

    {"boundary", "concave_switch_eliminates_common_diagonal", RunBoundaryEliminatedDiagonal},
    {"boundary", "no_common_solution_reports_shape_and_face", RunBoundaryNoCommonSolution},
    {"boundary", "triangle_face_collapsed_frame_and_frame_count", RunBoundaryTriangleAndInputs},

    {"compatibility", "original_single_frame_loader_behavior_unchanged",
     RunCompatibilitySingleFrameLoaderUnchanged},
    {"compatibility", "apply_output_structure_carries_material_and_smoothing",
     RunCompatibilityApplyOutputStructure},
};

extern "C" const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
