// Projected-visibility test suite.
//
// Registered through task_support/check.h; this translation unit never
// defines main().  The three groups (arrangement, updates, export) exercise
// independent geometric scenarios and assert on full stack contents, shared
// half-edge topology, identity preservation across edits, and independently
// recomputed export geometry.

#include "task_support/check.h"
#include "task_support/mesh.hpp"
#include "wrap/visibility/projected_visibility.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <set>
#include <stdexcept>
#include <vector>

namespace {

using vcg::tri::ProjectedVisibility;
using vcg::tri::ProjectionFrame;
using vcg::tri::VisibilityOverlay;

constexpr double kTol = 1e-9;

bool close(double a, double b, double tol = kTol) {
  return std::isfinite(a) && std::isfinite(b) && std::abs(a - b) <= tol;
}

void addMesh(VMesh &m, int n) {
  vcg::tri::Allocator<VMesh>::AddVertices(m, 3 * n);
  vcg::tri::Allocator<VMesh>::AddFaces(m, n);
  for (int i = 0; i < n; ++i)
    for (int k = 0; k < 3; ++k) {
      m.face[i].V(k) = &m.vert[3 * i + k];
      m.face[i].WT(k).N() = 0;
    }
}

void setTri(VMesh &m, size_t f, vcg::Point3d a, vcg::Point3d b,
            vcg::Point3d c) {
  VFace &fc = m.face[f];
  fc.V(0)->P() = a;
  fc.V(1)->P() = b;
  fc.V(2)->P() = c;
  for (int i = 0; i < 3; ++i) {
    fc.WT(i).P() = vcg::Point2d(fc.V(i)->P()[0] + 0.25 * f,
                                fc.V(i)->P()[1] - 0.5 * f);
    fc.WT(i).N() = static_cast<short>(f % 3);
  }
}

// Independent planar helpers (do not call into the engine).
struct P {
  double x, y;
};
double cross2(P a, P b) { return a.x * b.y - a.y * b.x; }
P sub(P a, P b) { return {a.x - b.x, a.y - b.y}; }
double orient(P a, P b, P c) { return cross2(sub(b, a), sub(c, a)); }

bool onSeg(P p, P a, P b) {
  if (std::abs(orient(a, b, p)) > 1e-8) return false;
  return p.x >= std::min(a.x, b.x) - 1e-8 &&
         p.x <= std::max(a.x, b.x) + 1e-8 &&
         p.y >= std::min(a.y, b.y) - 1e-8 &&
         p.y <= std::max(a.y, b.y) + 1e-8;
}

bool inTri(P p, P t[3]) {
  double d0 = orient(t[0], t[1], p);
  double d1 = orient(t[1], t[2], p);
  double d2 = orient(t[2], t[0], p);
  bool neg = d0 < -1e-8 || d1 < -1e-8 || d2 < -1e-8;
  bool pos = d0 > 1e-8 || d1 > 1e-8 || d2 > 1e-8;
  return !(neg && pos);
}

P projXY(const vcg::Point3d &q) { return {q[0], q[1]}; }

// Walk every cell loop and return its signed doubled area.
double loopArea2(const VisibilityOverlay &o, uint64_t h0) {
  double a = 0.0;
  uint64_t h = h0;
  do {
    auto p = o.vertices().at(o.halfedges().at(h).origin).xy;
    auto q =
        o.vertices().at(o.halfedges().at(o.halfedges().at(h).next).origin).xy;
    a += p[0] * q[1] - q[0] * p[1];
    h = o.halfedges().at(h).next;
  } while (h != h0);
  return a;
}

// Full structural invariant check shared by every scenario.
int checkTopology(const VisibilityOverlay &o) {
  for (auto &kv : o.halfedges()) {
    const auto &h = kv.second;
    TASK_CHECK(o.vertices().count(h.origin) != 0);
    TASK_CHECK(o.halfedges().count(h.twin) != 0);
    TASK_CHECK(o.halfedges().count(h.next) != 0);
    TASK_CHECK(o.halfedges().at(h.twin).twin == h.id);
    TASK_CHECK(o.halfedges().at(h.twin).origin ==
               o.halfedges().at(h.next).origin);
    TASK_CHECK(h.cell == 0 || o.cells().count(h.cell) != 0);
  }
  std::set<uint64_t> referenced;
  for (auto &kv : o.halfedges()) referenced.insert(kv.second.origin);
  TASK_CHECK(referenced.size() == o.vertices().size());
  for (auto &ckv : o.cells()) {
    TASK_CHECK(!ckv.second.stack.empty());
    TASK_CHECK(!ckv.second.loops.empty());
    for (size_t li = 0; li < ckv.second.loops.size(); ++li) {
      double a2 = loopArea2(o, ckv.second.loops[li]);
      if (li == 0)
        TASK_CHECK(a2 > 0.0);  // outer ring counter-clockwise
      else
        TASK_CHECK(a2 < 0.0);  // holes clockwise
    }
  }
  TASK_CHECK(std::isfinite(o.covered_area()));
  TASK_CHECK(o.covered_area() > 0.0);
  return 0;
}

// Cell whose region (outer ring minus holes) contains the given plane point.
uint64_t cellAt(const VisibilityOverlay &o, P q) {
  auto pointInPoly = [&](const std::vector<P> &poly) {
    for (size_t i = 0; i < poly.size(); ++i)
      if (onSeg(q, poly[i], poly[(i + 1) % poly.size()])) return true;
    bool inside = false;
    for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
      if ((poly[j].y > q.y) != (poly[i].y > q.y)) {
        double x = poly[j].x + (q.y - poly[j].y) *
                                   (poly[i].x - poly[j].x) /
                                   (poly[i].y - poly[j].y);
        if (x > q.x) inside = !inside;
      }
    }
    return inside;
  };
  for (auto &kv : o.cells()) {
    bool in_region = false;
    for (size_t li = 0; li < kv.second.loops.size(); ++li) {
      uint64_t h = kv.second.loops[li], h0 = h;
      std::vector<P> poly;
      do {
        auto xy = o.vertices().at(o.halfedges().at(h).origin).xy;
        poly.push_back({xy[0], xy[1]});
        h = o.halfedges().at(h).next;
      } while (h != h0);
      bool pin = pointInPoly(poly);
      if (li == 0)
        in_region = pin;  // outer ring
      else if (pin)
        in_region = false;  // inside a hole
    }
    if (in_region) return kv.first;
  }
  return 0;
}

}  // namespace

// ===========================================================================
// arrangement
// ===========================================================================

static int arrangement_depth_reversal() {
  VMesh m;
  addMesh(m, 2);
  // Congruent tilted triangles: depth planes cross at x=5 inside the overlap.
  setTri(m, 0, {0, 0, 0.0}, {10, 0, 1.0}, {0, 10, 0.0});
  setTri(m, 1, {0, 0, 1.0}, {10, 0, 0.0}, {0, 10, 1.0});
  ProjectionFrame fr;
  ProjectedVisibility<VMesh> s(m, fr);
  const auto &o = s.overlay();
  TASK_CHECK(checkTopology(o) == 0);

  int near0 = 0, near1 = 0;
  for (auto &kv : o.cells()) {
    TASK_CHECK(kv.second.stack.size() == 2);
    if (kv.second.stack[0] == 0) ++near0;
    if (kv.second.stack[0] == 1) ++near1;
    // Full stack content, near to far.
    TASK_CHECK(kv.second.stack[1] == 1 - kv.second.stack[0]);
  }
  TASK_CHECK(near0 >= 1 && near1 >= 1);  // reversal produced both orders
  // Each ordering occupies a positive-area region.
  TASK_CHECK(o.cell_count() >= 2);
  // A rotated orthonormal right-handed frame drives the same engine path on a
  // different projection plane; the result must remain a valid arrangement.
  ProjectionFrame rf;
  rf.u = vcg::Point3d(0, 1, 0);
  rf.v = vcg::Point3d(0, 0, 1);
  rf.depth = vcg::Point3d(1, 0, 0);
  ProjectedVisibility<VMesh> s2(m, rf);
  TASK_CHECK(checkTopology(s2.overlay()) == 0);
  TASK_CHECK(s2.overlay().covered_area() > 0.0);
  for (auto &kv : s2.overlay().cells())
    TASK_CHECK(kv.second.stack.size() >= 1);
  return 0;
}

static int arrangement_three_layers() {
  VMesh m;
  addMesh(m, 3);
  setTri(m, 0, {0, 0, 3}, {10, 0, 3}, {0, 10, 3});
  setTri(m, 1, {0, 0, 2}, {10, 0, 2}, {0, 10, 2});
  setTri(m, 2, {0, 0, 1}, {10, 0, 1}, {0, 10, 1});
  ProjectionFrame fr;
  ProjectedVisibility<VMesh> s(m, fr);
  const auto &o = s.overlay();
  TASK_CHECK(checkTopology(o) == 0);
  TASK_CHECK(o.cell_count() == 1);
  const auto &st = o.cells().begin()->second.stack;
  TASK_CHECK(st.size() == 3);
  TASK_CHECK(st[0] == 2 && st[1] == 1 && st[2] == 0);  // complete layer stack
  TASK_CHECK(close(o.covered_area(), 50.0));
  return 0;
}

static int arrangement_hole() {
  VMesh m;
  addMesh(m, 2);
  setTri(m, 0, {0, 0, 1}, {10, 0, 1}, {0, 10, 1});
  setTri(m, 1, {3, 3, 0}, {6, 3, 0}, {3, 6, 0});  // near inner triangle
  ProjectionFrame fr;
  ProjectedVisibility<VMesh> s(m, fr);
  const auto &o = s.overlay();
  TASK_CHECK(checkTopology(o) == 0);
  // A bounded cell carries an outer CCW ring plus a CW hole ring.
  bool found_hole = false;
  for (auto &kv : o.cells()) {
    if (kv.second.loops.size() >= 2) {
      found_hole = true;
      // Ring region is covered by the big face only, so a single-layer stack.
      TASK_CHECK(kv.second.stack.size() == 1);
      TASK_CHECK(kv.second.stack[0] == 0);
    }
  }
  TASK_CHECK(found_hole);
  // The hole center is covered by the inner face's single-layer cell.
  uint64_t inner = cellAt(o, {4, 4});
  TASK_CHECK(inner != 0);
  TASK_CHECK(o.cells().at(inner).stack.size() == 2);
  TASK_CHECK(o.cells().at(inner).stack[0] == 1);
  return 0;
}

static int arrangement_shared_edge_equal_depth() {
  VMesh m;
  addMesh(m, 2);
  setTri(m, 0, {0, 0, 1}, {5, 0, 1}, {0, 5, 1});
  setTri(m, 1, {5, 0, 1}, {5, 5, 1}, {0, 5, 1});  // shared edge, equal depth
  ProjectionFrame fr;
  ProjectedVisibility<VMesh> s(m, fr);
  const auto &o = s.overlay();
  TASK_CHECK(checkTopology(o) == 0);
  for (auto &kv : o.cells()) {
    TASK_CHECK(kv.second.stack.size() == 1);
    TASK_CHECK(kv.second.stack[0] <= 1);
  }
  // A real shared halfedge: twin sides owned by two different bounded cells.
  bool shared = false;
  for (auto &kv : o.halfedges()) {
    const auto &h = kv.second;
    const auto &t = o.halfedges().at(h.twin);
    if (h.cell != 0 && t.cell != 0 && h.cell != t.cell) {
      shared = true;
      // Shared planar vertex identity: twin origin equals next origin.
      TASK_CHECK(t.origin == o.halfedges().at(h.next).origin);
      TASK_CHECK(h.origin == o.halfedges().at(t.next).origin);
    }
  }
  TASK_CHECK(shared);

  // Coplanar equal-depth overlap with positive area resolves ties by index.
  VMesh m2;
  addMesh(m2, 2);
  setTri(m2, 0, {0, 0, 1}, {10, 0, 1}, {0, 10, 1});
  setTri(m2, 1, {1, 1, 1}, {9, 1, 1}, {1, 9, 1});
  ProjectedVisibility<VMesh> s3(m2, fr);
  for (auto &kv : s3.overlay().cells())
    if (kv.second.stack.size() == 2)
      TASK_CHECK(kv.second.stack[0] == 0 && kv.second.stack[1] == 1);
  return 0;
}

static int arrangement_sliver() {
  VMesh m;
  addMesh(m, 2);
  setTri(m, 0, {0, 0, 1}, {10, 0, 1}, {0, 10, 1});
  setTri(m, 1, {1, 1, 0}, {1.0005, 1, 0}, {1, 9, 0});  // narrow strip
  ProjectionFrame fr;
  ProjectedVisibility<VMesh> s(m, fr);
  const auto &o = s.overlay();
  TASK_CHECK(checkTopology(o) == 0);
  bool sliver_cell = false;
  double sliver_area = 0.0;
  for (auto &kv : o.cells()) {
    if (kv.second.stack.size() == 2 && kv.second.stack[0] == 1) {
      sliver_cell = true;
      sliver_area += std::abs(loopArea2(o, kv.second.loops[0])) * 0.5;
    }
  }
  TASK_CHECK(sliver_cell);
  TASK_CHECK(sliver_area > 0.0);  // positive area, not a sampled sliver
  return 0;
}

// ===========================================================================
// updates
// ===========================================================================

static int updates_hide_reveal() {
  VMesh m;
  addMesh(m, 3);
  setTri(m, 0, {0, 0, 3}, {10, 0, 3}, {0, 10, 3});
  setTri(m, 1, {0, 0, 2}, {10, 0, 2}, {0, 10, 2});
  setTri(m, 2, {0, 0, 1}, {10, 0, 1}, {0, 10, 1});
  ProjectionFrame fr;
  ProjectedVisibility<VMesh> s(m, fr);
  TASK_CHECK(s.version() == 1);

  m.face[2].SetD();  // hide the nearest face
  s.update(m, {2});
  const auto &o = s.overlay();
  TASK_CHECK(s.version() == 2);
  TASK_CHECK(o.stats().full_rebuilds == 0);
  TASK_CHECK(o.cell_count() == 1);
  auto st = o.cells().begin()->second.stack;
  TASK_CHECK(st.size() == 2 && st[0] == 1 && st[1] == 0);  // hidden layer gone

  // Restore: the formerly fully-occluded ordering comes back intact.
  m.face[2].ClearD();
  s.update(m, {2});
  TASK_CHECK(s.version() == 3);
  st = o.cells().begin()->second.stack;
  TASK_CHECK(st.size() == 3 && st[0] == 2 && st[1] == 1 && st[2] == 0);
  TASK_CHECK(close(o.covered_area(), 50.0));
  return 0;
}

static int updates_opposite_edits_identity() {
  VMesh m;
  addMesh(m, 9);
  for (int i = 0; i < 9; ++i) {
    double x = (i % 3) * 4.0, y = (i / 3) * 4.0;
    setTri(m, i, {x, y, 0}, {x + 3.5, y, 0}, {x, y + 3.5, 0});
  }
  ProjectionFrame fr;
  ProjectedVisibility<VMesh> s(m, fr);
  const auto &o = s.overlay();
  TASK_CHECK(checkTopology(o) == 0);

  std::set<uint64_t> far_cells, far_hedges, far_verts;
  for (auto &kv : o.cells()) {
    double cx = 0, cy = 0;
    size_t nv = 0;
    uint64_t h0 = kv.second.loops[0], h = h0;
    do {
      auto xy = o.vertices().at(o.halfedges().at(h).origin).xy;
      cx += xy[0];
      cy += xy[1];
      ++nv;
      h = o.halfedges().at(h).next;
    } while (h != h0);
    cx /= nv;
    cy /= nv;
    bool near4 = cx > 3 && cx < 8.5 && cy > 3 && cy < 8.5;
    if (!near4) {
      far_cells.insert(kv.first);
      h = h0;
      do {
        far_hedges.insert(h);
        far_verts.insert(o.halfedges().at(h).origin);
        h = o.halfedges().at(h).next;
      } while (h != h0);
    }
  }
  TASK_CHECK(!far_cells.empty());

  setTri(m, 4, {4, 4, -1}, {7.5, 4, -1}, {4, 7.5, -1});
  s.update(m, {4});
  TASK_CHECK(checkTopology(o) == 0);
  // First opposite edit: untouched records keep their identity.
  for (uint64_t c : far_cells) TASK_CHECK(o.cells().count(c) != 0);
  for (uint64_t v : far_verts) TASK_CHECK(o.vertices().count(v) != 0);
  for (uint64_t h : far_hedges) TASK_CHECK(o.halfedges().count(h) != 0);
  // Read set is local and does not scan the whole source.
  TASK_CHECK(o.stats().faces_read.size() < 9);
  TASK_CHECK(std::find(o.stats().faces_read.begin(),
                       o.stats().faces_read.end(),
                       (size_t)4) != o.stats().faces_read.end());

  // Second, opposite edit: move face 4 back. Far identity still preserved.
  setTri(m, 4, {4, 4, 0}, {7.5, 4, 0}, {4, 7.5, 0});
  s.update(m, {4});
  TASK_CHECK(checkTopology(o) == 0);
  for (uint64_t c : far_cells) TASK_CHECK(o.cells().count(c) != 0);
  return 0;
}

static int updates_shared_halfedge_preserved() {
  VMesh m;
  addMesh(m, 2);
  setTri(m, 0, {0, 0, 1}, {10, 0, 1}, {0, 10, 1});
  setTri(m, 1, {3, 3, 0}, {6, 3, 0}, {3, 6, 0});
  ProjectionFrame fr;
  ProjectedVisibility<VMesh> s(m, fr);
  const auto &o = s.overlay();
  // Record the fixed outer-corner planar vertices (shared across cells).
  std::set<uint64_t> outer_vertex_ids;
  for (auto &kv : o.vertices()) {
    auto xy = kv.second.xy;
    bool corner = (close(xy[0], 0) && close(xy[1], 0)) ||
                  (close(xy[0], 10) && close(xy[1], 0)) ||
                  (close(xy[0], 0) && close(xy[1], 10));
    if (corner) outer_vertex_ids.insert(kv.first);
  }
  TASK_CHECK(outer_vertex_ids.size() == 3);

  // Move the inner face while staying fully inside the fixed outer face; the
  // union boundary does not move, so its planar vertices keep their identity.
  setTri(m, 1, {3.5, 3.5, 0}, {6.5, 3.5, 0}, {3.5, 6.5, 0});
  s.update(m, {1});
  TASK_CHECK(checkTopology(o) == 0);
  for (uint64_t vid : outer_vertex_ids)
    TASK_CHECK(o.vertices().count(vid) != 0);  // shared vertex identity
  // Every halfedge still forms a valid reverse pair sharing planar vertices.
  for (auto &kv : o.halfedges()) {
    const auto &h = kv.second;
    TASK_CHECK(o.halfedges().at(h.twin).origin ==
               o.halfedges().at(h.next).origin);
  }
  return 0;
}

static int updates_locality_far_component() {
  VMesh m;
  addMesh(m, 6);
  // Component A around the origin, component B far away, disconnected.
  setTri(m, 0, {0, 0, 0}, {3, 0, 0}, {0, 3, 0});
  setTri(m, 1, {0.5, 0.5, -1}, {2, 0.5, -1}, {0.5, 2, -1});
  setTri(m, 2, {100, 100, 0}, {103, 100, 0}, {100, 103, 0});
  setTri(m, 3, {100.5, 100.5, -1}, {102, 100.5, -1}, {100.5, 102, -1});
  setTri(m, 4, {200, 200, 0}, {203, 200, 0}, {200, 203, 0});
  setTri(m, 5, {200.5, 200.5, -1}, {202, 200.5, -1}, {200.5, 202, -1});
  ProjectionFrame fr;
  ProjectedVisibility<VMesh> s(m, fr);
  const auto &o = s.overlay();
  TASK_CHECK(checkTopology(o) == 0);
  double area0 = o.covered_area();

  m.face[0].SetD();
  s.update(m, {0});
  TASK_CHECK(checkTopology(o) == 0);
  // The notification read set stays inside component A.
  for (size_t f : o.stats().faces_read) {
    TASK_CHECK(f <= 1);
  }
  TASK_CHECK(o.covered_area() < area0);
  // Far component cells are untouched: still two layers at its inner point.
  uint64_t far = cellAt(o, {101, 101});
  TASK_CHECK(far != 0);
  TASK_CHECK(o.cells().at(far).stack.size() == 2);
  uint64_t farther = cellAt(o, {201, 201});
  TASK_CHECK(farther != 0);
  TASK_CHECK(o.cells().at(farther).stack.size() == 2);

  m.face[0].ClearD();
  s.update(m, {0});
  TASK_CHECK(close(o.covered_area(), area0));
  return 0;
}

static int updates_bad_input_retry() {
  VMesh m;
  addMesh(m, 1);
  setTri(m, 0, {0, 0, 0}, {1, 0, 0}, {0, 1, 0});
  ProjectionFrame fr;
  ProjectedVisibility<VMesh> s(m, fr);
  uint64_t v0 = s.version();
  size_t cells0 = s.overlay().cell_count();

  // Non-finite vertex: the call throws and committed state is untouched.
  m.vert[0].P() = vcg::Point3d(std::nan("x"), 0, 0);
  bool threw = false;
  try {
    s.update(m, {0});
  } catch (const std::invalid_argument &) {
    threw = true;
  }
  TASK_CHECK(threw);
  TASK_CHECK(s.version() == v0);
  TASK_CHECK(s.overlay().cell_count() == cells0);

  // Out-of-range dirty index likewise leaves the session intact.
  m.vert[0].P() = vcg::Point3d(0, 0, 0);
  threw = false;
  try {
    s.update(m, {999});
  } catch (const std::invalid_argument &) {
    threw = true;
  }
  TASK_CHECK(threw);
  TASK_CHECK(s.version() == v0);

  // Caller retracts the bad edit; the session keeps working.
  s.update(m, {0});
  TASK_CHECK(s.version() == v0 + 1);
  TASK_CHECK(s.overlay().cell_count() == cells0);
  return 0;
}

static int updates_duplicate_and_empty() {
  VMesh m;
  addMesh(m, 2);
  setTri(m, 0, {0, 0, 1}, {10, 0, 1}, {0, 10, 1});
  setTri(m, 1, {2, 2, 0}, {8, 2, 0}, {2, 8, 0});
  ProjectionFrame fr;
  ProjectedVisibility<VMesh> s(m, fr);
  const auto &o = s.overlay();
  size_t cells0 = o.cell_count();

  setTri(m, 1, {2, 2, -2}, {8, 2, -2}, {2, 8, -2});
  std::vector<size_t> dirty{1, 1, 1};  // repeated indices allowed
  s.update(m, dirty);
  TASK_CHECK(s.version() == 2);
  // De-duplicated read set.
  std::vector<size_t> rd = o.stats().faces_read;
  std::sort(rd.begin(), rd.end());
  rd.erase(std::unique(rd.begin(), rd.end()), rd.end());
  TASK_CHECK(rd.size() == o.stats().faces_read.size());

  // Empty notification: no source reads, version still advances.
  s.update(m, {});
  TASK_CHECK(s.version() == 3);
  TASK_CHECK(o.stats().faces_read.empty());
  TASK_CHECK(o.stats().full_rebuilds == 0);
  TASK_CHECK(o.cell_count() == cells0);
  return 0;
}

// Two sessions over the same mesh evolve independently, and an export that
// would overwrite the source mesh in place is rejected.
static int updates_independent_sessions_alias() {
  VMesh m;
  addMesh(m, 2);
  setTri(m, 0, {0, 0, 1}, {10, 0, 1}, {0, 10, 1});
  setTri(m, 1, {3, 3, 0}, {6, 3, 0}, {3, 6, 0});
  ProjectionFrame fr;
  ProjectedVisibility<VMesh> a(m, fr);
  ProjectedVisibility<VMesh> b(m, fr);
  size_t b_cells = b.overlay().cell_count();

  m.face[1].SetD();
  a.update(m, {1});
  TASK_CHECK(a.version() == 2);
  // The second session keeps its own committed snapshot.
  TASK_CHECK(b.version() == 1);
  TASK_CHECK(b.overlay().cell_count() == b_cells);
  TASK_CHECK(a.overlay().cell_count() != b_cells);

  // Exporting back into the source mesh must be rejected before mutation.
  VMesh out;
  std::vector<size_t> src;
  std::vector<std::array<std::array<double, 3>, 3>> bary;
  bool threw = false;
  try {
    a.export_mesh(m, src, bary);
  } catch (const std::invalid_argument &) {
    threw = true;
  }
  TASK_CHECK(threw);
  TASK_CHECK(m.face.size() == 2);  // source untouched by the rejected call

  // A distinct output mesh is accepted and stays valid.
  a.export_mesh(out, src, bary);
  TASK_CHECK(out.face.size() > 0);
  return 0;
}

// ===========================================================================
// export
// ===========================================================================

namespace {

// Independently recompute the nearest covering source face at a plane point,
// evaluating the affine depth plane at q (no knowledge of the engine internals).
size_t independentTopFace(const VMesh &m, P q) {
  size_t best = static_cast<size_t>(-1);
  double best_depth = 0.0;
  for (size_t f = 0; f < m.face.size(); ++f) {
    if (m.face[f].IsD()) continue;
    P t[3] = {projXY(m.face[f].V(0)->P()), projXY(m.face[f].V(1)->P()),
              projXY(m.face[f].V(2)->P())};
    if (std::abs(orient(t[0], t[1], t[2])) <= 1e-12) continue;
    if (!inTri(q, t)) continue;
    // Barycentric coordinates of q inside the projected triangle.
    double den = orient(t[0], t[1], t[2]);
    double w1 = orient(t[0], q, t[2]) / den;
    double w2 = orient(t[0], t[1], q) / den;
    double w0 = 1.0 - w1 - w2;
    double depth = w0 * m.face[f].V(0)->P()[2] +
                   w1 * m.face[f].V(1)->P()[2] +
                   w2 * m.face[f].V(2)->P()[2];
    if (best == static_cast<size_t>(-1) || depth < best_depth - 1e-9 ||
        (std::abs(depth - best_depth) <= 1e-9 && f < best)) {
      best = f;
      best_depth = depth;
    }
  }
  return best;
}

}  // namespace

static int export_independent_geometry() {
  VMesh m;
  addMesh(m, 3);
  setTri(m, 0, {0, 0, 2}, {10, 0, 2}, {0, 10, 2});
  setTri(m, 1, {2, 2, 1}, {8, 2, 1}, {2, 8, 1});
  setTri(m, 2, {3, 3, 0}, {6, 3, 0}, {3, 6, 0});
  ProjectionFrame fr;
  ProjectedVisibility<VMesh> s(m, fr);
  const auto &o = s.overlay();
  TASK_CHECK(checkTopology(o) == 0);

  VMesh out;
  std::vector<size_t> src;
  std::vector<std::array<std::array<double, 3>, 3>> bary;
  s.export_mesh(out, src, bary);
  TASK_CHECK(out.face.size() == src.size());
  TASK_CHECK(out.face.size() == bary.size());
  TASK_CHECK(out.face.size() > 0);

  double exported_area = 0.0;
  for (size_t fi = 0; fi < out.face.size(); ++fi) {
    const VFace &f = out.face[fi];
    // Every output triangle belongs to its cell's nearest face.
    P centroid{0, 0};
    for (int i = 0; i < 3; ++i)
      centroid = {centroid.x + f.P(i)[0] / 3.0,
                  centroid.y + f.P(i)[1] / 3.0};
    TASK_CHECK(src[fi] == independentTopFace(m, centroid));

    for (int i = 0; i < 3; ++i) {
      const auto &w = bary[fi][i];
      double sum = 0.0;
      vcg::Point3d expected(0, 0, 0);
      vcg::Point2d expected_uv(0, 0);
      for (int k = 0; k < 3; ++k) {
        TASK_CHECK(w[k] >= -1e-9);
        TASK_CHECK(std::isfinite(w[k]));
        sum += w[k];
        expected += m.face[src[fi]].V(k)->P() * w[k];
        expected_uv += m.face[src[fi]].WT(k).P() * w[k];
      }
      TASK_CHECK(close(sum, 1.0));
      // Position reconstructed from barycentric coordinates.
      for (int k = 0; k < 3; ++k)
        TASK_CHECK(close(f.P(i)[k], expected[k]));
      // Wedge UV interpolated per corner, texture index carried over.
      TASK_CHECK(close(f.cWT(i).P()[0], expected_uv[0]));
      TASK_CHECK(close(f.cWT(i).P()[1], expected_uv[1]));
      TASK_CHECK(f.cWT(i).N() == m.face[src[fi]].cWT(i).N());
      TASK_CHECK(std::isfinite(f.V(i)->N()[0]) &&
                 std::isfinite(f.V(i)->N()[2]));
    }
    // Face normal follows the real VCG path and matches the source plane.
    vcg::Point3d e0 = f.P(1) - f.P(0);
    vcg::Point3d e1 = f.P(2) - f.P(0);
    vcg::Point3d expected_n = e0 ^ e1;
    expected_n.Normalize();
    for (int k = 0; k < 3; ++k)
      TASK_CHECK(close(f.N()[k], expected_n[k], 1e-8));
    exported_area += ((e0 ^ e1).Norm()) * 0.5;
  }
  // Triangulated output covers exactly the arrangement coverage.
  TASK_CHECK(close(exported_area, o.covered_area(), 1e-7));
  // Every output vertex lies on its source face (no cross-layer welding).
  for (size_t fi = 0; fi < out.face.size(); ++fi) {
    P t[3] = {projXY(m.face[src[fi]].V(0)->P()),
              projXY(m.face[src[fi]].V(1)->P()),
              projXY(m.face[src[fi]].V(2)->P())};
    for (int i = 0; i < 3; ++i) {
      P q{out.face[fi].P(i)[0], out.face[fi].P(i)[1]};
      TASK_CHECK(inTri(q, t) || onSeg(q, t[0], t[1]) ||
                 onSeg(q, t[1], t[2]) || onSeg(q, t[2], t[0]));
    }
  }
  return 0;
}

static int export_hole_preserved() {
  VMesh m;
  addMesh(m, 2);
  setTri(m, 0, {0, 0, 1}, {10, 0, 1}, {0, 10, 1});
  setTri(m, 1, {3, 3, 0}, {6, 3, 0}, {3, 6, 0});
  ProjectionFrame fr;
  ProjectedVisibility<VMesh> s(m, fr);
  VMesh out;
  std::vector<size_t> src;
  std::vector<std::array<std::array<double, 3>, 3>> bary;
  s.export_mesh(out, src, bary);

  // The hole center (4,4) must not be covered by any big-face output triangle.
  P hole{4, 4};
  for (size_t fi = 0; fi < out.face.size(); ++fi) {
    if (src[fi] != 0) continue;
    P t[3] = {{out.face[fi].P(0)[0], out.face[fi].P(0)[1]},
              {out.face[fi].P(1)[0], out.face[fi].P(1)[1]},
              {out.face[fi].P(2)[0], out.face[fi].P(2)[1]}};
    TASK_CHECK(!inTri(hole, t));
  }
  // The annulus area (50 - 4.5) is still exported via the ring cell.
  double ring = 0.0;
  for (size_t fi = 0; fi < out.face.size(); ++fi)
    if (src[fi] == 0) {
      vcg::Point3d e0 = out.face[fi].P(1) - out.face[fi].P(0);
      vcg::Point3d e1 = out.face[fi].P(2) - out.face[fi].P(0);
      ring += (e0 ^ e1).Norm() * 0.5;
    }
  TASK_CHECK(close(ring, 50.0 - 4.5, 1e-7));
  return 0;
}

// Float-coordinate VCG mesh must drive the same template path.
static int export_float_mesh() {
  class FV;
  class FF;
  struct FTypes
      : vcg::UsedTypes<vcg::Use<FV>::AsVertexType,
                       vcg::Use<FF>::AsFaceType> {};
  class FV : public vcg::Vertex<FTypes, vcg::vertex::Coord3f,
                                vcg::vertex::Normal3f,
                                vcg::vertex::BitFlags> {};
  class FF
      : public vcg::Face<FTypes, vcg::face::VertexRef, vcg::face::Normal3f,
                         vcg::face::WedgeTexCoord2f, vcg::face::BitFlags,
                         vcg::face::Mark> {};
  class FMesh
      : public vcg::tri::TriMesh<std::vector<FV>, std::vector<FF>> {};

  FMesh m;
  vcg::tri::Allocator<FMesh>::AddVertices(m, 3);
  vcg::tri::Allocator<FMesh>::AddFaces(m, 1);
  m.vert[0].P() = vcg::Point3f(0, 0, 0);
  m.vert[1].P() = vcg::Point3f(1, 0, 0);
  m.vert[2].P() = vcg::Point3f(0, 1, 0);
  for (int i = 0; i < 3; ++i) {
    m.face[0].V(i) = &m.vert[i];
    m.face[0].WT(i).P() = vcg::Point2f(m.vert[i].P()[0], m.vert[i].P()[1]);
    m.face[0].WT(i).N() = 0;
  }
  vcg::tri::UpdateNormal<FMesh>::PerFaceNormalized(m);
  vcg::tri::UpdateNormal<FMesh>::PerVertexNormalized(m);

  ProjectionFrame fr;
  ProjectedVisibility<FMesh> s(m, fr);
  TASK_CHECK(close(s.overlay().covered_area(), 0.5, 1e-5));
  FMesh out;
  std::vector<size_t> src;
  std::vector<std::array<std::array<double, 3>, 3>> bary;
  s.export_mesh(out, src, bary);
  TASK_CHECK(out.face.size() == 1);
  TASK_CHECK(std::isfinite(out.face[0].N()[2]));
  TASK_CHECK(std::abs(out.face[0].N()[2] - 1.0f) <= 1e-5);
  TASK_CHECK(close(bary[0][0][0] + bary[0][0][1] + bary[0][0][2], 1.0));
  return 0;
}

// ===========================================================================
// Registry
// ===========================================================================

extern const struct task_case task_cases[];
const struct task_case task_cases[] = {
    {"arrangement", "depth_reversal", arrangement_depth_reversal},
    {"arrangement", "three_layers", arrangement_three_layers},
    {"arrangement", "hole", arrangement_hole},
    {"arrangement", "shared_edge_equal_depth",
     arrangement_shared_edge_equal_depth},
    {"arrangement", "sliver", arrangement_sliver},
    {"updates", "hide_reveal", updates_hide_reveal},
    {"updates", "opposite_edits_identity", updates_opposite_edits_identity},
    {"updates", "shared_halfedge_preserved",
     updates_shared_halfedge_preserved},
    {"updates", "locality_far_component", updates_locality_far_component},
    {"updates", "bad_input_retry", updates_bad_input_retry},
    {"updates", "duplicate_and_empty", updates_duplicate_and_empty},
    {"updates", "independent_sessions_alias",
     updates_independent_sessions_alias},
    {"export", "independent_geometry", export_independent_geometry},
    {"export", "hole_preserved", export_hole_preserved},
    {"export", "float_mesh", export_float_mesh},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
