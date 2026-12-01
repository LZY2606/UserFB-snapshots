// Implementation of the persistent projected-visibility session.
//
// The planar topology is a true half-edge arrangement of the projection
// plane.  Triangle contour edges and pairwise depth-equality lines are split
// at every crossing into atomic segments; at each vertex the outgoing
// halfedges are angularly ordered and next links are derived from that order,
// which enumerates the face cycles.  Cycles with the same covering stack are
// fused into cells (a cell may therefore carry several loops: one CCW outer
// ring plus CW holes).  Incremental updates rebuild only the envelope reached
// by the notified faces, splice fresh geometry against surviving edges by
// exact geometric identity, re-link only the touched vertices, and keep every
// untouched vertex / halfedge / cell id.

#include "wrap/visibility/projected_visibility.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <numeric>
#include <queue>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace vcg {
namespace tri {

using pvdetail::PVFaceData;
using pvdetail::PVFrameData;

namespace {

constexpr double kEps = 1e-10;       // geometric coincidence tolerance
constexpr double kAreaEps = 1e-12;   // positive-area predicate threshold
constexpr double kDepthEps = 1e-10;  // depth equality tolerance

// ---------------------------------------------------------------------------
// Planar geometry
// ---------------------------------------------------------------------------

struct P2 {
  double x = 0.0, y = 0.0;
  P2() = default;
  P2(double xx, double yy) : x(xx), y(yy) {}
  P2 operator+(const P2 &o) const { return P2(x + o.x, y + o.y); }
  P2 operator-(const P2 &o) const { return P2(x - o.x, y - o.y); }
  P2 operator*(double s) const { return P2(x * s, y * s); }
};

inline double cross(const P2 &a, const P2 &b) { return a.x * b.y - a.y * b.x; }
inline double dot(const P2 &a, const P2 &b) { return a.x * b.x + a.y * b.y; }
inline double orient2(const P2 &a, const P2 &b, const P2 &c) {
  return cross(b - a, c - a);
}
inline double norm2(const P2 &a) { return dot(a, a); }

struct GeoKey {
  int64_t kx, ky;
  bool operator==(const GeoKey &o) const { return kx == o.kx && ky == o.ky; }
  bool operator<(const GeoKey &o) const {
    return kx != o.kx ? kx < o.kx : ky < o.ky;
  }
};

inline GeoKey keyOf(const P2 &p) {
  return GeoKey{std::llround(p.x / kEps), std::llround(p.y / kEps)};
}

struct GeoKeyHash {
  size_t operator()(const GeoKey &k) const noexcept {
    uint64_t a = static_cast<uint64_t>(static_cast<int64_t>(k.kx));
    uint64_t b = static_cast<uint64_t>(static_cast<int64_t>(k.ky));
    return static_cast<size_t>(a * 1099511628211ULL ^
                               (b + 0x9e3779b97f4a7c15ULL));
  }
};

struct EdgeKey {
  GeoKey a, b;
  bool operator==(const EdgeKey &o) const { return a == o.a && b == o.b; }
};

struct EdgeKeyHash {
  size_t operator()(const EdgeKey &e) const noexcept {
    GeoKeyHash h;
    return h(e.a) * 31ULL + h(e.b);
  }
};

struct CellKeyHash {
  size_t operator()(const std::pair<int64_t, int64_t> &k) const noexcept {
    return static_cast<size_t>(
        static_cast<uint64_t>(k.first) * 1099511628211ULL +
        static_cast<uint64_t>(k.second) + 0x9e3779b97f4a7c15ULL);
  }
};

bool onSegment(const P2 &p, const P2 &a, const P2 &b) {
  if (std::abs(orient2(a, b, p)) > kEps * 64.0) return false;
  return p.x >= std::min(a.x, b.x) - kEps &&
         p.x <= std::max(a.x, b.x) + kEps &&
         p.y >= std::min(a.y, b.y) - kEps &&
         p.y <= std::max(a.y, b.y) + kEps;
}

// Intersection of two open segments.  Returns 0 for none, 1 for a point
// (out1), 2 for collinear overlap (out1/out2 are the extreme points).
int segmentIntersect(const P2 &a, const P2 &b, const P2 &c, const P2 &d,
                     P2 &out1, P2 &out2) {
  P2 r = b - a, s = d - c;
  double rxs = cross(r, s);
  double qpxr = cross(c - a, r);
  if (std::abs(rxs) > kEps * 64.0) {
    double t = cross(c - a, s) / rxs;
    double u = qpxr / rxs;
    if (t >= -kEps && t <= 1.0 + kEps && u >= -kEps && u <= 1.0 + kEps) {
      out1 = a + r * std::min(1.0, std::max(0.0, t));
      return 1;
    }
    return 0;
  }
  if (std::abs(qpxr) > kEps * 64.0) return 0;
  P2 pts[4];
  int n = 0;
  if (onSegment(a, c, d)) pts[n++] = a;
  if (onSegment(b, c, d)) pts[n++] = b;
  if (onSegment(c, a, b)) pts[n++] = c;
  if (onSegment(d, a, b)) pts[n++] = d;
  if (n == 0) return 0;
  out1 = out2 = pts[0];
  for (int i = 1; i < n; ++i)
    if (norm2(pts[i] - out1) > kEps * kEps) out2 = pts[i];
  if (norm2(out2 - out1) <= kEps * kEps) return 1;
  return 2;
}

double loopAreaKeys(const std::vector<GeoKey> &loop,
                    const std::unordered_map<GeoKey, P2, GeoKeyHash> &pts) {
  double a = 0.0;
  for (size_t i = 0; i < loop.size(); ++i) {
    const P2 &p = pts.at(loop[i]);
    const P2 &q = pts.at(loop[(i + 1) % loop.size()]);
    a += p.x * q.y - q.x * p.y;
  }
  return 0.5 * a;
}

double polygonArea(const std::vector<P2> &poly) {
  double a = 0.0;
  for (size_t i = 0; i < poly.size(); ++i) {
    const P2 &p = poly[i];
    const P2 &q = poly[(i + 1) % poly.size()];
    a += p.x * q.y - q.x * p.y;
  }
  return 0.5 * a;
}

bool pointInPolygon(const P2 &p, const std::vector<P2> &poly) {
  bool inside = false;
  for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
    const P2 &a = poly[j], &b = poly[i];
    if (onSegment(p, a, b)) return true;
    if ((a.y > p.y) != (b.y > p.y)) {
      double x = a.x + (p.y - a.y) * (b.x - a.x) / (b.y - a.y);
      if (x > p.x) inside = !inside;
    }
  }
  return inside;
}

// Clip a convex polygon by the left half-plane of directed edge a->b.
std::vector<P2> clipHalfPlane(const std::vector<P2> &poly, const P2 &a,
                              const P2 &b) {
  std::vector<P2> out;
  if (poly.empty()) return out;
  for (size_t i = 0; i < poly.size(); ++i) {
    const P2 &p = poly[i];
    const P2 &q = poly[(i + 1) % poly.size()];
    double dp = orient2(a, b, p);
    double dq = orient2(a, b, q);
    bool pin = dp >= -kEps, qin = dq >= -kEps;
    if (pin && qin) {
      out.push_back(q);
    } else if (pin && !qin) {
      double t = dp / (dp - dq);
      out.push_back(p + (q - p) * t);
    } else if (!pin && qin) {
      double t = dp / (dp - dq);
      out.push_back(p + (q - p) * t);
      out.push_back(q);
    }
  }
  return out;
}

// Intersection polygon of two triangles (t clips u); empty if disjoint.
std::vector<P2> triIntersect(const P2 t[3], const P2 u[3]) {
  std::vector<P2> poly{u[0], u[1], u[2]};
  for (int i = 0; i < 3 && !poly.empty(); ++i)
    poly = clipHalfPlane(poly, t[i], t[(i + 1) % 3]);
  return poly;
}

bool positiveOverlap(const P2 a[3], const P2 b[3]) {
  std::vector<P2> q = triIntersect(a, b);
  return q.size() >= 3 && std::abs(polygonArea(q)) > kAreaEps;
}

bool pointInTriangle(const P2 &p, const P2 t[3]) {
  double d0 = orient2(t[0], t[1], p);
  double d1 = orient2(t[1], t[2], p);
  double d2 = orient2(t[2], t[0], p);
  bool neg = (d0 < -kEps) || (d1 < -kEps) || (d2 < -kEps);
  bool pos = (d0 > kEps) || (d1 > kEps) || (d2 > kEps);
  return !(neg && pos);
}

// A projected source triangle with its affine depth plane d = a*x+b*y+c.
struct Tri2 {
  P2 p[3];
  double dep[3]{};
  double a = 0.0, b = 0.0, c = 0.0;
  double area = 0.0;
  P2 bmin, bmax;

  void build() {
    area = std::abs(orient2(p[0], p[1], p[2])) * 0.5;
    double den = orient2(p[0], p[1], p[2]);
    if (std::abs(den) > kAreaEps) {
      a = ((dep[1] - dep[0]) * (p[2].y - p[0].y) -
           (dep[2] - dep[0]) * (p[1].y - p[0].y)) /
          den;
      b = ((p[1].x - p[0].x) * (dep[2] - dep[0]) -
           (p[2].x - p[0].x) * (dep[1] - dep[0])) /
          den;
      c = dep[0] - a * p[0].x - b * p[0].y;
    }
    bmin = bmax = p[0];
    for (int i = 1; i < 3; ++i) {
      bmin.x = std::min(bmin.x, p[i].x);
      bmin.y = std::min(bmin.y, p[i].y);
      bmax.x = std::max(bmax.x, p[i].x);
      bmax.y = std::max(bmax.y, p[i].y);
    }
  }
  double depthAt(const P2 &q) const { return a * q.x + b * q.y + c; }
  bool bboxHit(const P2 &lo, const P2 &hi) const {
    return !(bmax.x < lo.x - kEps || bmin.x > hi.x + kEps ||
             bmax.y < lo.y - kEps || bmin.y > hi.y + kEps);
  }
};

// Segment of the depth-equality line of two triangles inside their overlap.
bool depthEqualitySegment(const Tri2 &t, const Tri2 &u, P2 &q0, P2 &q1) {
  double ga = t.a - u.a, gb = t.b - u.b, gc = t.c - u.c;
  if (std::abs(ga) <= kDepthEps && std::abs(gb) <= kDepthEps) return false;
  P2 dir(-gb, ga);
  P2 point = (std::abs(ga) >= std::abs(gb)) ? P2(-gc / ga, 0.0)
                                             : P2(0.0, -gc / gb);
  std::vector<P2> overlap = triIntersect(const_cast<P2 *>(t.p),
                                         const_cast<P2 *>(u.p));
  if (overlap.size() < 3) return false;
  double lo = std::numeric_limits<double>::infinity();
  double hi = -std::numeric_limits<double>::infinity();
  for (const P2 &v : overlap) {
    double s = dot(v - point, dir);
    lo = std::min(lo, s);
    hi = std::max(hi, s);
  }
  if (hi - lo <= kEps * 16.0) return false;
  double inv_len2 = 1.0 / norm2(dir);
  q0 = point + dir * (lo * inv_len2);
  q1 = point + dir * (hi * inv_len2);
  return true;
}

}  // namespace

// ===========================================================================
// Public-record shims
// ===========================================================================

P2 vpos(const VisibilityVertex &v) { return P2(v.xy[0], v.xy[1]); }

GeoKey vkey(const VisibilityVertex &v) { return keyOf(vpos(v)); }

VisibilityVertex makeVertex(uint64_t id, const P2 &p) {
  VisibilityVertex v;
  v.id = id;
  v.xy = {{p.x, p.y}};
  return v;
}

// ===========================================================================
// Persistent topology engine
// ===========================================================================

struct VisibilityOverlay::Impl {
  std::map<uint64_t, VisibilityVertex> verts;
  std::map<uint64_t, VisibilityHalfedge> hedges;
  std::map<uint64_t, VisibilityCell> cells;
  uint64_t next_id = 1;
  uint64_t version = 0;

  struct FCache {
    bool active = false;
    Tri2 tri;
    double p3[3][3]{};
    double wt[3][2]{};
    int wtn[3]{0, 0, 0};
    bool in_grid = false;
  };
  std::vector<FCache> faces;

  double cell_size = 1.0;
  std::unordered_map<std::pair<int64_t, int64_t>, std::vector<size_t>,
                     CellKeyHash>
      grid;
  std::unordered_map<size_t, std::vector<uint64_t>> face_hedges;
  std::unordered_map<GeoKey, uint64_t, GeoKeyHash> vertex_by_key;

  VisibilityStats stats;
  PVFrameData frame{};
  size_t source_size = 0;

  uint64_t allocId() { return next_id++; }

  void clearTopology() {
    verts.clear();
    hedges.clear();
    cells.clear();
    face_hedges.clear();
    vertex_by_key.clear();
  }

  std::pair<int64_t, int64_t> cellOf(const P2 &p) const {
    return {std::floor(p.x / cell_size), std::floor(p.y / cell_size)};
  }
  void gridRemove(size_t fi) {
    FCache &f = faces[fi];
    if (!f.in_grid) return;
    auto lo = cellOf(f.tri.bmin), hi = cellOf(f.tri.bmax);
    for (int64_t cx = lo.first; cx <= hi.first; ++cx)
      for (int64_t cy = lo.second; cy <= hi.second; ++cy) {
        auto it = grid.find({cx, cy});
        if (it == grid.end()) continue;
        auto &v = it->second;
        v.erase(std::remove(v.begin(), v.end(), fi), v.end());
        if (v.empty()) grid.erase(it);
      }
    f.in_grid = false;
  }
  void gridInsert(size_t fi) {
    FCache &f = faces[fi];
    if (!f.active) return;
    auto lo = cellOf(f.tri.bmin), hi = cellOf(f.tri.bmax);
    for (int64_t cx = lo.first; cx <= hi.first; ++cx)
      for (int64_t cy = lo.second; cy <= hi.second; ++cy)
        grid[{cx, cy}].push_back(fi);
    f.in_grid = true;
  }
  std::vector<size_t> gridQueryBox(const P2 &lo, const P2 &hi) const {
    std::vector<size_t> out;
    auto clo = cellOf(lo), chi = cellOf(hi);
    for (int64_t cx = clo.first; cx <= chi.first; ++cx)
      for (int64_t cy = clo.second; cy <= chi.second; ++cy) {
        auto it = grid.find({cx, cy});
        if (it != grid.end())
          for (size_t fi : it->second)
            if (std::find(out.begin(), out.end(), fi) == out.end())
              out.push_back(fi);
      }
    return out;
  }
};

namespace {

typedef VisibilityOverlay::Impl Impl;

// ---------------------------------------------------------------------------
// Self-contained arrangement build over an explicit face envelope.
// Produces local ids; publishing into the persistent overlay is handled by
// FullCommit (construction) or Splice (incremental update).
// ---------------------------------------------------------------------------

struct Arranger {
  Impl *core;
  std::vector<size_t> env;  // sorted, de-duplicated participating slots

  std::unordered_map<GeoKey, P2, GeoKeyHash> points;
  struct EdgeInfo {
    uint64_t h_ab = 0, h_ba = 0;
  };
  std::unordered_map<EdgeKey, EdgeInfo, EdgeKeyHash> edges;
  std::unordered_map<GeoKey, std::vector<EdgeKey>, GeoKeyHash> outgoing;
  struct LH {
    GeoKey a, b;
    uint64_t twin = 0, next = 0, cell = 0;
  };
  std::unordered_map<uint64_t, LH> lh;
  uint64_t next_lh = 1;
  struct LC {
    std::vector<std::vector<GeoKey>> loops;  // [0] outer CCW, rest CW holes
    std::vector<size_t> stack;
  };
  std::unordered_map<uint64_t, LC> lc;
  uint64_t next_lc = 1;

  Arranger(Impl *c, std::vector<size_t> envelope)
      : core(c), env(std::move(envelope)) {
    std::sort(env.begin(), env.end());
    env.erase(std::unique(env.begin(), env.end()), env.end());
  }

  void addPoint(const P2 &p) { points.emplace(keyOf(p), p); }

  void addRawSegment(const P2 &a, const P2 &b) {
    if (norm2(b - a) <= kEps * kEps) return;
    GeoKey ka = keyOf(a), kb = keyOf(b);
    if (ka == kb) return;
    addPoint(a);
    addPoint(b);
    EdgeKey ek{ka, kb};
    if (edges.count(ek)) return;
    EdgeInfo ei;
    ei.h_ab = next_lh++;
    ei.h_ba = next_lh++;
    edges[ek] = ei;
    // Reverse direction maps to the same pair with the halfedges swapped.
    edges[EdgeKey{kb, ka}] = EdgeInfo{ei.h_ba, ei.h_ab};
    lh[ei.h_ab] = LH{ka, kb, ei.h_ba, 0, 0};
    lh[ei.h_ba] = LH{kb, ka, ei.h_ab, 0, 0};
    outgoing[ka].push_back(EdgeKey{ka, kb});
    outgoing[kb].push_back(EdgeKey{kb, ka});
  }

  // Collect all input segments, then split them at every crossing so the
  // edge set contains only atomic non-crossing segments.
  void build() {
    struct Seg {
      P2 a, b;
    };
    std::vector<Seg> segs;
    for (size_t fi : env) {
      const Impl::FCache &f = core->faces[fi];
      if (!f.active) continue;
      for (int i = 0; i < 3; ++i)
        segs.push_back({f.tri.p[i], f.tri.p[(i + 1) % 3]});
    }
    for (size_t ii = 0; ii < env.size(); ++ii) {
      const Impl::FCache &f = core->faces[env[ii]];
      if (!f.active) continue;
      for (size_t jj = ii + 1; jj < env.size(); ++jj) {
        const Impl::FCache &g = core->faces[env[jj]];
        if (!g.active) continue;
        ++core->stats.pair_tests;
        if (!f.tri.bboxHit(g.tri.bmin, g.tri.bmax)) continue;
        if (!positiveOverlap(f.tri.p, g.tri.p)) continue;
        P2 q0, q1;
        if (depthEqualitySegment(f.tri, g.tri, q0, q1))
          segs.push_back({q0, q1});
      }
    }
    for (size_t i = 0; i < segs.size(); ++i) {
      std::vector<std::pair<double, P2>> cuts;
      cuts.push_back({0.0, segs[i].a});
      cuts.push_back({1.0, segs[i].b});
      P2 r = segs[i].b - segs[i].a;
      for (size_t j = 0; j < segs.size(); ++j) {
        if (j == i) continue;
        P2 o1, o2;
        int kind = segmentIntersect(segs[i].a, segs[i].b, segs[j].a,
                                    segs[j].b, o1, o2);
        if (kind == 0) continue;
        auto addCut = [&](const P2 &q) {
          double t = norm2(r) > kEps * kEps ? dot(q - segs[i].a, r) / norm2(r)
                                            : 0.0;
          t = std::min(1.0, std::max(0.0, t));
          cuts.push_back({t, q});
        };
        addCut(o1);
        if (kind == 2) addCut(o2);
      }
      std::sort(cuts.begin(), cuts.end(),
                [](const auto &x, const auto &y) { return x.first < y.first; });
      for (size_t k = 0; k + 1 < cuts.size(); ++k)
        addRawSegment(cuts[k].second, cuts[k + 1].second);
    }
    connectCycles();
    labelCells();
    fuseCells();
  }

  // At each vertex, an arriving halfedge's successor is the outgoing edge
  // immediately clockwise (predecessor in CCW angular order).
  void connectCycles() {
    for (auto &kv : outgoing) {
      const GeoKey &va = kv.first;
      auto &outs = kv.second;
      std::sort(outs.begin(), outs.end(), [&](const EdgeKey &e1,
                                              const EdgeKey &e2) {
        P2 p1 = points.at(e1.b) - points.at(va);
        P2 p2 = points.at(e2.b) - points.at(va);
        return std::atan2(p1.y, p1.x) < std::atan2(p2.y, p2.x);
      });
      size_t n = outs.size();
      for (size_t k = 0; k < n; ++k) {
        const EdgeKey &e = outs[k];
        uint64_t incoming = lh.at(edges.at(e).h_ab).twin;
        const EdgeKey &pred = outs[(k + n - 1) % n];
        lh[incoming].next = edges.at(pred).h_ab;
      }
    }
  }

  std::vector<size_t> stackAt(const P2 &sample) const {
    std::vector<std::pair<double, size_t>> cover;
    for (size_t fi : env) {
      const Impl::FCache &f = core->faces[fi];
      if (f.active && pointInTriangle(sample, f.tri.p))
        cover.push_back({f.tri.depthAt(sample), fi});
    }
    std::sort(cover.begin(), cover.end(), [](const auto &x, const auto &y) {
      if (std::abs(x.first - y.first) > kDepthEps)
        return x.first < y.first;
      return x.second < y.second;
    });
    std::vector<size_t> st;
    st.reserve(cover.size());
    for (auto &pr : cover) st.push_back(pr.second);
    return st;
  }

  // A point strictly inside the bounded face of a CCW cycle.  The sample sits
  // just off the first edge on its left side: that strip always belongs to
  // this cycle's region even when the polygon contains holes, whereas a
  // centroid could fall through a hole into a different cell.
  P2 interiorSample(const std::vector<GeoKey> &loop) const {
    P2 a = points.at(loop[0]);
    P2 b = points.at(loop[1]);
    P2 d = b - a;
    double len = std::sqrt(norm2(d));
    P2 inward(-d.y / len, d.x / len);  // left normal points inside (CCW)
    double delta =
        std::min(1e-9, std::max(1e-11, len * 1e-7));
    return (a + b) * 0.5 + inward * delta;
  }

  void labelCells() {
    std::unordered_set<uint64_t> seen;
    std::vector<uint64_t> cw_cells;
    for (auto &kv : lh) {
      uint64_t start = kv.first;
      if (seen.count(start)) continue;
      std::vector<uint64_t> cycle;
      std::vector<GeoKey> loop;
      uint64_t h = start;
      do {
        seen.insert(h);
        cycle.push_back(h);
        loop.push_back(lh[h].a);
        h = lh[h].next;
      } while (h != start);
      uint64_t cid = next_lc++;
      LC &cell = lc[cid];
      cell.loops.push_back(loop);
      double area = loopAreaKeys(loop, points);
      if (area > kAreaEps) cell.stack = stackAt(interiorSample(loop));
      if (area < 0.0) cw_cells.push_back(cid);
      for (uint64_t hh : cycle) lh[hh].cell = cid;
    }
    // Attach CW hole loops to the CCW cell containing them; unattached CW
    // loops are components of the unbounded exterior and stay stackless.
    // A CW loop's bounded side is its right, so the enclosing material lies
    // on its left: probing the left side lands in the host cell for a true
    // hole but in the open plane for an outer boundary, which keeps
    // boundary-coincident vertices from mis-classifying.
    for (uint64_t hole_id : cw_cells) {
      const std::vector<GeoKey> &hl = lc[hole_id].loops[0];
      P2 a = points.at(hl[0]);
      P2 b = points.at(hl[1 % hl.size()]);
      P2 d = b - a;
      double len = std::sqrt(norm2(d));
      P2 left(-d.y / len, d.x / len);
      double delta = std::min(1e-9, std::max(1e-11, len * 1e-9));
      P2 rep = (a + b) * 0.5 + left * delta;
      uint64_t host = 0;
      for (auto &kv : lc) {
        LC &cand = kv.second;
        if (loopAreaKeys(cand.loops[0], points) <= 0.0) continue;
        std::vector<P2> poly;
        for (const GeoKey &k : cand.loops[0]) poly.push_back(points.at(k));
        if (pointInPolygon(rep, poly)) { host = kv.first; break; }
      }
      if (host == 0) continue;  // exterior component
      lc[host].loops.push_back(hl);
      for (auto &kv : lh)
        if (kv.second.cell == hole_id) kv.second.cell = host;
      lc.erase(hole_id);
    }
  }

  // Fuse adjacent cells whose covering stacks are identical.
  void fuseCells() {
    std::unordered_map<uint64_t, uint64_t> parent;
    for (auto &kv : lc) parent[kv.first] = kv.first;
    std::function<uint64_t(uint64_t)> find = [&](uint64_t x) -> uint64_t {
      return parent[x] == x ? x : parent[x] = find(parent[x]);
    };
    for (auto &kv : lh) {
      uint64_t c1 = find(kv.second.cell);
      uint64_t c2 = find(lh[kv.second.twin].cell);
      if (c1 == c2) continue;
      const LC &a = lc[c1];
      const LC &b = lc[c2];
      if (a.stack.empty() != b.stack.empty()) continue;
      if (a.stack != b.stack) continue;
      uint64_t r1 = find(c1), r2 = find(c2);
      if (r1 != r2) {
        parent[r2] = r1;
        ++core->stats.cell_merges;
      }
    }
    bool any = false;
    for (auto &kv : lc)
      if (find(kv.first) != kv.first) any = true;
    if (!any) {
      sortLoops();
      return;
    }
    std::unordered_map<uint64_t, uint64_t> root_cell;
    for (auto &kv : lh) {
      uint64_t r = find(kv.second.cell);
      if (!root_cell.count(r)) root_cell[r] = kv.second.cell;
    }
    for (auto &kv : lh)
      kv.second.cell = root_cell[find(kv.second.cell)];
    std::unordered_set<uint64_t> live;
    for (auto &kv : lh) live.insert(kv.second.cell);
    std::unordered_map<uint64_t, LC> merged;
    for (uint64_t cid : live) merged[cid] = LC{{}, lc[cid].stack};
    std::unordered_set<uint64_t> visited;
    for (auto &kv : lh) {
      uint64_t start = kv.first;
      if (visited.count(start)) continue;
      uint64_t cid = lh[start].cell;
      std::vector<GeoKey> loop;
      uint64_t h = start;
      do {
        visited.insert(h);
        loop.push_back(lh[h].a);
        h = lh[h].next;
      } while (h != start);
      merged[cid].loops.push_back(std::move(loop));
    }
    lc.swap(merged);
    sortLoops();
  }

  void sortLoops() {
    for (auto &kv : lc) {
      auto &ls = kv.second.loops;
      std::sort(ls.begin(), ls.end(),
                [&](const std::vector<GeoKey> &x,
                    const std::vector<GeoKey> &y) {
                  return loopAreaKeys(x, points) > loopAreaKeys(y, points);
                });
    }
  }
};

}  // namespace

// ---------------------------------------------------------------------------
// Geometry helpers operating on the cached frame and faces
// ---------------------------------------------------------------------------

namespace {

P2 projectPoint(const PVFrameData &f, const double p[3]) {
  double rx = p[0] - f.o[0], ry = p[1] - f.o[1], rz = p[2] - f.o[2];
  return P2(rx * f.u[0] + ry * f.u[1] + rz * f.u[2],
            rx * f.v[0] + ry * f.v[1] + rz * f.v[2]);
}

double projectDepth(const PVFrameData &f, const double p[3]) {
  double rx = p[0] - f.o[0], ry = p[1] - f.o[1], rz = p[2] - f.o[2];
  return rx * f.d[0] + ry * f.d[1] + rz * f.d[2];
}

Tri2 makeTri(const PVFrameData &fr, const PVFaceData &fd) {
  Tri2 t;
  for (int i = 0; i < 3; ++i) {
    t.p[i] = projectPoint(fr, fd.p[i]);
    t.dep[i] = projectDepth(fr, fd.p[i]);
  }
  t.build();
  return t;
}

}  // namespace

// ---------------------------------------------------------------------------
// Full construction commit
// ---------------------------------------------------------------------------

namespace {

void commitFull(Impl *core, const Arranger &ar) {
  core->clearTopology();
  core->vertex_by_key.clear();

  std::unordered_map<GeoKey, uint64_t, GeoKeyHash> vid;
  for (auto &kv : ar.points) {
    uint64_t id = core->allocId();
    core->verts[id] = makeVertex(id, kv.second);
    vid[kv.first] = id;
    core->vertex_by_key[kv.first] = id;
  }
  std::unordered_map<uint64_t, uint64_t> hid;
  for (auto &kv : ar.edges) {
    if (kv.second.h_ab >= kv.second.h_ba) continue;  // canonical direction only
    const EdgeKey &ek = kv.first;
    uint64_t a = vid.at(ek.a), b = vid.at(ek.b);
    uint64_t i1 = core->allocId(), i2 = core->allocId();
    core->hedges[i1] = VisibilityHalfedge{i1, a, i2, 0, 0};
    core->hedges[i2] = VisibilityHalfedge{i2, b, i1, 0, 0};
    hid[kv.second.h_ab] = i1;
    hid[kv.second.h_ba] = i2;
  }
  for (auto &kv : ar.lh) {
    VisibilityHalfedge &hr = core->hedges.at(hid.at(kv.first));
    hr.next = hid.at(kv.second.next);
    hr.cell = kv.second.cell == 0 ? 0 : 0;  // resolved after cell creation
  }
  // Local cell 0 does not exist; stackless local cells are the exterior.
  std::unordered_map<uint64_t, uint64_t> cid;
  for (auto &kv : ar.lc) {
    if (kv.second.stack.empty()) {
      cid[kv.first] = 0;
      continue;
    }
    uint64_t id = core->allocId();
    core->cells[id] = VisibilityCell{id, {}, kv.second.stack};
    cid[kv.first] = id;
  }
  for (auto &kv : ar.lh) {
    VisibilityHalfedge &hr = core->hedges.at(hid.at(kv.first));
    hr.cell = cid.at(kv.second.cell);
  }
  // Loop heads: for each cell loop, find the local hedge starting at its
  // first key and belonging to that cell.
  for (auto &kv : ar.lc) {
    uint64_t gid = cid.at(kv.first);
    if (gid == 0) continue;
    VisibilityCell &cr = core->cells.at(gid);
    for (const auto &loop : kv.second.loops) {
      for (auto &eh : ar.lh) {
        if (eh.second.cell == kv.first && eh.second.a == loop[0]) {
          cr.loops.push_back(hid.at(eh.first));
          break;
        }
      }
    }
  }
  // Reverse relations.
  for (size_t fi : ar.env) {
    const Impl::FCache &f = core->faces[fi];
    if (!f.active) continue;
    auto &rev = core->face_hedges[fi];
    for (auto &kv : ar.edges) {
      if (kv.second.h_ab >= kv.second.h_ba) continue;
      P2 a = ar.points.at(kv.first.a);
      P2 b = ar.points.at(kv.first.b);
      if (pointInTriangle((a + b) * 0.5, f.tri.p)) {
        uint64_t h = hid.at(kv.second.h_ab);
        rev.push_back(h);
        rev.push_back(core->hedges.at(h).twin);
      }
    }
  }
}

}  // namespace

// ---------------------------------------------------------------------------
// Incremental splice
//
// The rebuild region is the geometric union of every notified face's old and
// new projection.  Bounded cells meeting that region (seeded through the
// cached reverse relations) are rebuilt; every other cell keeps its identity
// and records.  All halfedges of a rebuilt cell are replaced by complete fresh
// twin pairs from the local arrangement, and next-links are re-derived over
// the whole overlay by angular order (an untouched vertex has an unchanged
// outgoing set and therefore reproduces its identical links).  Cell loops are
// re-enumerated globally so affected and surviving cycles stay consistent.
// ---------------------------------------------------------------------------

namespace {

struct Splicer {
  Impl *core;
  Arranger &ar;
  const std::vector<size_t> &reads;
  const std::vector<Tri2> &region_tris;

  std::unordered_set<uint64_t> affected_cells;
  std::unordered_set<uint64_t> dead_h;
  std::unordered_map<GeoKey, uint64_t, GeoKeyHash> vid;
  std::unordered_map<uint64_t, uint64_t> hid;  // local -> committed hedge
  std::unordered_map<uint64_t, uint64_t> cid;  // local -> committed cell
  uint64_t fresh_cells = 0;
  std::unordered_set<uint64_t> reused_cells;

  Splicer(Impl *c, Arranger &a, const std::vector<size_t> &r,
          const std::vector<Tri2> &rt)
      : core(c), ar(a), reads(r), region_tris(rt) {}

  bool pointInRegion(const P2 &p) const {
    for (const Tri2 &t : region_tris)
      if (t.area > kAreaEps && pointInTriangle(p, t.p)) return true;
    return false;
  }

  P2 cellInteriorSample(uint64_t cell_id) const {
    const VisibilityCell &cr = core->cells.at(cell_id);
    uint64_t h0 = cr.loops[0];
    const VisibilityHalfedge &hr = core->hedges.at(h0);
    const P2 &a = vpos(core->verts.at(hr.origin));
    const P2 &b = vpos(core->verts.at(core->hedges.at(hr.next).origin));
    P2 d = b - a;
    double len = std::sqrt(norm2(d));
    P2 left(-d.y / len, d.x / len);
    double delta = std::min(1e-9, std::max(1e-11, len * 1e-7));
    return (a + b) * 0.5 + left * delta;
  }

  std::vector<GeoKey> committedCellSignature(uint64_t cell_id) const {
    std::vector<GeoKey> keys;
    const VisibilityCell &cr = core->cells.at(cell_id);
    for (uint64_t h0 : cr.loops) {
      uint64_t h = h0;
      do {
        keys.push_back(vkey(core->verts.at(core->hedges.at(h).origin)));
        h = core->hedges.at(h).next;
      } while (h != h0);
    }
    std::sort(keys.begin(), keys.end());
    return keys;
  }

  std::vector<GeoKey> localSignature(const Arranger::LC &lc) const {
    std::vector<GeoKey> keys;
    for (const auto &loop : lc.loops)
      for (const GeoKey &k : loop) keys.push_back(k);
    std::sort(keys.begin(), keys.end());
    return keys;
  }

  void run() {
    chooseAffectedCells();
    collectDeadHedges();
    buildVertexMap();
    mapLocalCells();
    removeDead();
    createVertices();
    createHedges();
    pruneVertices();
    relinkAllVertices();
    rewriteCells();
    rebuildReverseRelations();
    accountWork();
  }

  // Bounded cells that intersect the rebuild region.  Seeded by the reverse
  // relations of the read faces and closed across bounded twin adjacency while
  // the neighbouring interior remains inside the region.
  void chooseAffectedCells() {
    std::queue<uint64_t> q;
    auto pushCell = [&](uint64_t c) {
      if (c != 0 && affected_cells.insert(c).second) q.push(c);
    };
    for (size_t fi : reads) {
      auto it = core->face_hedges.find(fi);
      if (it == core->face_hedges.end()) continue;
      for (uint64_t h : it->second) {
        pushCell(core->hedges.at(h).cell);
        uint64_t tc = core->hedges.at(core->hedges.at(h).twin).cell;
        if (tc != 0 && pointInRegion(cellInteriorSample(tc))) pushCell(tc);
      }
    }
    size_t guard = 0;
    while (!q.empty()) {
      uint64_t c = q.front();
      q.pop();
      if (++guard > core->cells.size() + 4) break;
      const VisibilityCell &cr = core->cells.at(c);
      for (uint64_t h0 : cr.loops) {
        uint64_t h = h0;
        do {
          uint64_t nb = core->hedges.at(core->hedges.at(h).twin).cell;
          if (nb != 0 && !affected_cells.count(nb) &&
              pointInRegion(cellInteriorSample(nb)))
            pushCell(nb);
          h = core->hedges.at(h).next;
        } while (h != h0);
      }
    }
  }

  void collectDeadHedges() {
    for (auto &kv : core->hedges) {
      const VisibilityHalfedge &h = kv.second;
      bool l = h.cell != 0 && affected_cells.count(h.cell) != 0;
      bool r = core->hedges.at(h.twin).cell != 0 &&
               affected_cells.count(core->hedges.at(h.twin).cell) != 0;
      if (l || r) {
        dead_h.insert(h.id);
        dead_h.insert(h.twin);
      }
    }
  }

  void buildVertexMap() {
    for (auto &kv : core->verts) vid[vkey(kv.second)] = kv.first;
  }

  void mapLocalCells() {
    for (auto &kv : ar.lc) {
      const Arranger::LC &lc = kv.second;
      if (lc.stack.empty()) {
        cid[kv.first] = 0;
        continue;
      }
      P2 sample = ar.interiorSample(lc.loops[0]);
      std::vector<GeoKey> sig = localSignature(lc);
      uint64_t chosen = 0;
      for (uint64_t old : affected_cells) {
        const VisibilityCell &oc = core->cells.at(old);
        if (oc.stack != lc.stack) continue;
        if (committedCellSignature(old) != sig) continue;
        std::vector<P2> poly;
        uint64_t h0 = oc.loops[0], h = h0;
        do {
          poly.push_back(vpos(core->verts.at(core->hedges.at(h).origin)));
          h = core->hedges.at(h).next;
        } while (h != h0);
        if (pointInPolygon(sample, poly)) { chosen = old; break; }
      }
      cid[kv.first] = chosen;
    }
  }

  void removeDead() {
    for (uint64_t c : affected_cells) core->cells.erase(c);
    for (uint64_t h : dead_h) core->hedges.erase(h);
    for (auto &kv : core->face_hedges) {
      auto &v = kv.second;
      v.erase(std::remove_if(v.begin(), v.end(),
                             [&](uint64_t h) { return dead_h.count(h); }),
              v.end());
    }
  }

  void createVertices() {
    for (auto &kv : ar.points) {
      if (vid.count(kv.first)) continue;
      uint64_t id = core->allocId();
      core->verts[id] = makeVertex(id, kv.second);
      vid[kv.first] = id;
      core->vertex_by_key[kv.first] = id;
    }
  }

  // Complete fresh twin pairs for every local atomic edge.
  void createHedges() {
    for (auto &kv : ar.edges) {
      if (kv.second.h_ab >= kv.second.h_ba) continue;  // canonical only
      const EdgeKey &ek = kv.first;
      uint64_t oa = vid.at(ek.a), ob = vid.at(ek.b);
      uint64_t h_ab = core->allocId();
      uint64_t h_ba = core->allocId();
      core->hedges[h_ab] = VisibilityHalfedge{h_ab, oa, h_ba, 0, 0};
      core->hedges[h_ba] = VisibilityHalfedge{h_ba, ob, h_ab, 0, 0};
      hid[kv.second.h_ab] = h_ab;
      hid[kv.second.h_ba] = h_ba;
    }
  }

  void pruneVertices() {
    std::unordered_set<uint64_t> used;
    for (auto &kv : core->hedges) {
      used.insert(kv.second.origin);
      used.insert(core->hedges.at(kv.second.twin).origin);
    }
    for (auto it = core->verts.begin(); it != core->verts.end();) {
      if (!used.count(it->first)) {
        core->vertex_by_key.erase(vkey(it->second));
        it = core->verts.erase(it);
      } else {
        ++it;
      }
    }
    vid.clear();
    for (auto &kv : core->verts) vid[vkey(kv.second)] = kv.first;
  }

  // Re-derive every vertex's angular next-links from the current global hedge
  // set.  An untouched vertex has an unchanged outgoing set and reconstructs
  // identical links; splice-boundary vertices absorb the fresh halfedges.
  void relinkAllVertices() {
    std::unordered_map<uint64_t, std::vector<uint64_t>> by_vertex;
    for (auto &kv : core->hedges)
      by_vertex[kv.second.origin].push_back(kv.first);
    for (auto &vv : by_vertex) {
      uint64_t v = vv.first;
      std::vector<uint64_t> &outs = vv.second;
      const P2 &pv = vpos(core->verts.at(v));
      std::sort(outs.begin(), outs.end(), [&](uint64_t h1, uint64_t h2) {
        const P2 &p1 = vpos(
            core->verts.at(core->hedges.at(core->hedges.at(h1).twin).origin));
        const P2 &p2 = vpos(
            core->verts.at(core->hedges.at(core->hedges.at(h2).twin).origin));
        P2 d1 = p1 - pv, d2 = p2 - pv;
        return std::atan2(d1.y, d1.x) < std::atan2(d2.y, d2.x);
      });
      size_t n = outs.size();
      for (size_t k = 0; k < n; ++k) {
        uint64_t incoming = core->hedges.at(outs[k]).twin;
        core->hedges.at(incoming).next = outs[(k + n - 1) % n];
      }
    }
    for (auto &kv : ar.lh) {
      auto it = hid.find(kv.first);
      if (it == hid.end()) continue;
      core->hedges.at(it->second).cell = cid.at(kv.second.cell);
    }
  }

  // Re-enumerate every cell's loops from the global next chain, so affected
  // and surviving cycles agree on their head halfedges.  Untouched cells keep
  // the same id and regain an equivalent loop set.
  void rewriteCells() {
    for (auto &kv : ar.lc) {
      if (kv.second.stack.empty()) continue;
      uint64_t gid = cid.at(kv.first);
      if (gid == 0) {
        gid = core->allocId();
        cid[kv.first] = gid;
        core->cells[gid] = VisibilityCell{gid, {}, kv.second.stack};
        ++fresh_cells;
      } else if (!core->cells.count(gid)) {
        core->cells[gid] = VisibilityCell{gid, {}, kv.second.stack};
      } else {
        core->cells.at(gid).stack = kv.second.stack;
      }
      reused_cells.insert(gid);
    }
    for (auto &kv : ar.lh) {
      auto it = hid.find(kv.first);
      if (it == hid.end()) continue;
      core->hedges.at(it->second).cell = cid.at(kv.second.cell);
    }
    std::unordered_set<uint64_t> walked;
    std::unordered_map<uint64_t, std::vector<uint64_t>> heads;
    for (auto &kv : core->hedges) {
      uint64_t start = kv.first;
      if (walked.count(start)) continue;
      uint64_t cell_id = kv.second.cell;
      uint64_t h = start;
      size_t steps = 0;
      do {
        walked.insert(h);
        h = core->hedges.at(h).next;
        if (++steps > core->hedges.size() + 1) break;  // defensive
      } while (h != start);
      if (cell_id) heads[cell_id].push_back(start);
    }
    for (auto &kv : core->cells) {
      auto it = heads.find(kv.first);
      if (it == heads.end()) continue;
      VisibilityCell &cr = kv.second;
      cr.loops = it->second;
      std::sort(cr.loops.begin(), cr.loops.end(), [&](uint64_t h1, uint64_t h2) {
        auto area = [&](uint64_t h0) {
          double a = 0.0;
          uint64_t h = h0;
          do {
            const P2 &p = vpos(core->verts.at(core->hedges.at(h).origin));
            const P2 &q = vpos(
                core->verts.at(core->hedges.at(core->hedges.at(h).next)
                                    .origin));
            a += p.x * q.y - q.x * p.y;
            h = core->hedges.at(h).next;
          } while (h != h0);
          return a;
        };
        return area(h1) > area(h2);
      });
    }
  }

  void rebuildReverseRelations() {
    for (size_t fi : reads) core->face_hedges[fi].clear();
    for (size_t fi : reads) {
      const Impl::FCache &f = core->faces[fi];
      if (!f.active) continue;
      auto &rev = core->face_hedges[fi];
      for (auto &kv : ar.edges) {
        if (kv.second.h_ab >= kv.second.h_ba) continue;
        P2 a = ar.points.at(kv.first.a);
        P2 b = ar.points.at(kv.first.b);
        if (pointInTriangle((a + b) * 0.5, f.tri.p)) {
          uint64_t h = hid.at(kv.second.h_ab);
          rev.push_back(h);
          rev.push_back(core->hedges.at(h).twin);
        }
      }
    }
  }

  void accountWork() {
    uint64_t destroyed = 0;
    for (uint64_t old : affected_cells)
      if (!reused_cells.count(old)) ++destroyed;
    uint64_t keep = std::min(destroyed, fresh_cells);
    core->stats.cell_splits = fresh_cells - keep;
    core->stats.cell_merges = destroyed - keep;
  }
};

}  // namespace

// ---------------------------------------------------------------------------
// Validation helpers
// ---------------------------------------------------------------------------

namespace {

bool finite3(const double p[3]) {
  return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]);
}

void validateFrame(const PVFrameData &f) {
  const double *axes[3] = {f.u, f.v, f.d};
  for (const double *a : axes)
    if (!std::isfinite(a[0]) || !std::isfinite(a[1]) || !std::isfinite(a[2]))
      throw std::invalid_argument("projection frame contains non-finite axis");
  if (!finite3(f.o))
    throw std::invalid_argument("projection frame origin is non-finite");
  auto len = [](const double *a) {
    return std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
  };
  auto dot3 = [](const double *a, const double *b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
  };
  for (const double *a : axes)
    if (std::abs(len(a) - 1.0) > 1e-10)
      throw std::invalid_argument("projection frame axis is not unit length");
  if (std::abs(dot3(f.u, f.v)) > 1e-10 ||
      std::abs(dot3(f.u, f.d)) > 1e-10 ||
      std::abs(dot3(f.v, f.d)) > 1e-10)
    throw std::invalid_argument("projection frame axes are not orthogonal");
  // Right-handed: u x v = depth.
  double cx = f.u[1] * f.v[2] - f.u[2] * f.v[1];
  double cy = f.u[2] * f.v[0] - f.u[0] * f.v[2];
  double cz = f.u[0] * f.v[1] - f.u[1] * f.v[0];
  if (std::abs(cx - f.d[0]) > 1e-10 || std::abs(cy - f.d[1]) > 1e-10 ||
      std::abs(cz - f.d[2]) > 1e-10)
    throw std::invalid_argument("projection frame is not right-handed");
}

void validateFace(const PVFrameData &fr, const PVFaceData &fd) {
  if (!fd.active) return;
  for (int i = 0; i < 3; ++i) {
    if (!finite3(fd.p[i]))
      throw std::invalid_argument("face corner position is non-finite");
    for (int k = 0; k < 3; ++k)
      if (std::abs(fd.p[i][k]) > 1000.0)
        throw std::invalid_argument("face corner position exceeds bounds");
    if (!std::isfinite(fd.wt[i][0]) || !std::isfinite(fd.wt[i][1]))
      throw std::invalid_argument("wedge texture coordinate is non-finite");
    if (fd.wtn[i] < 0)
      throw std::invalid_argument("wedge texture index is negative");
  }
  if (fd.wtn[0] != fd.wtn[1] || fd.wtn[1] != fd.wtn[2])
    throw std::invalid_argument("wedge texture indices differ on one face");
  // Faces projecting to a line or a point are legal and contribute no area;
  // the builder drops them.  Every active face must still have positive 3D
  // area.
  double ax = fd.p[1][0] - fd.p[0][0], ay = fd.p[1][1] - fd.p[0][1],
         az = fd.p[1][2] - fd.p[0][2];
  double bx = fd.p[2][0] - fd.p[0][0], by = fd.p[2][1] - fd.p[0][1],
         bz = fd.p[2][2] - fd.p[0][2];
  double nx = ay * bz - az * by, ny = az * bx - ax * bz,
         nz = ax * by - ay * bx;
  if (nx * nx + ny * ny + nz * nz <= kAreaEps * kAreaEps)
    throw std::invalid_argument("active face is degenerate in 3D");
}

void resetOpStats(Impl *core) {
  core->stats.faces_read.clear();
  core->stats.full_rebuilds = 0;
  core->stats.pair_tests = 0;
  core->stats.cell_splits = 0;
  core->stats.cell_merges = 0;
}

}  // namespace

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

namespace pvdetail {

typedef VisibilityOverlay::Impl Impl;

namespace {

double chooseGridCellSize(const Impl *core) {
  double span = 1.0;
  for (const Impl::FCache &f : core->faces) {
    if (!f.active) continue;
    span = std::max(span, f.tri.bmax.x - f.tri.bmin.x);
    span = std::max(span, f.tri.bmax.y - f.tri.bmin.y);
  }
  return std::max(span / 8.0, 1e-6);
}

}  // namespace

VisibilityOverlay::Impl *PvCreate(const PVFrameData &frame,
                                  const PVFaceData *faces, size_t n) {
  validateFrame(frame);
  for (size_t i = 0; i < n; ++i) validateFace(frame, faces[i]);
  Impl *core = new Impl();
  core->frame = frame;
  core->source_size = n;
  core->faces.resize(n);
  std::vector<size_t> env;
  for (size_t i = 0; i < n; ++i) {
    Impl::FCache &fc = core->faces[i];
    fc.active = faces[i].active != 0;
    for (int a = 0; a < 3; ++a) {
      for (int k = 0; k < 3; ++k) fc.p3[a][k] = faces[i].p[a][k];
      for (int k = 0; k < 2; ++k) fc.wt[a][k] = faces[i].wt[a][k];
      fc.wtn[a] = faces[i].wtn[a];
    }
    if (fc.active) {
      fc.tri = makeTri(frame, faces[i]);
      if (fc.tri.area <= kAreaEps) fc.active = false;  // line projections
      if (fc.active) env.push_back(i);
    }
  }
  core->cell_size = chooseGridCellSize(core);
  for (size_t fi : env) core->gridInsert(fi);

  resetOpStats(core);
  core->stats.full_rebuilds = 1;
  core->stats.faces_read = env;
  Arranger ar(core, env);
  ar.build();
  commitFull(core, ar);
  core->version = 1;
  return core;
}

// ---------------------------------------------------------------------------
// Incremental update planning and application
// ---------------------------------------------------------------------------

std::vector<size_t> PvPlan(VisibilityOverlay::Impl *core, const size_t *dirty,
                           size_t m, const PVFaceData *dirty_data) {
  std::vector<size_t> raw;
  raw.reserve(m);
  for (size_t i = 0; i < m; ++i) {
    if (dirty[i] >= core->source_size)
      throw std::invalid_argument("dirty face index out of range");
    raw.push_back(dirty[i]);
  }
  if (raw.empty()) return {};
  validateFrame(core->frame);
  for (size_t i = 0; i < m; ++i)
    validateFace(core->frame, dirty_data[i]);  // throws, commits nothing

  // Map each unique slot to the position of its (last) supplied data.
  std::vector<size_t> dset = raw;
  std::sort(dset.begin(), dset.end());
  dset.erase(std::unique(dset.begin(), dset.end()), dset.end());
  std::unordered_map<size_t, size_t> supplied;
  for (size_t i = 0; i < m; ++i) supplied[dirty[i]] = i;

  // New projections of the notified faces, indexed parallel to dset.
  std::vector<Tri2> ntris(dset.size());
  for (size_t k = 0; k < dset.size(); ++k) {
    const PVFaceData &fd = dirty_data[supplied[dset[k]]];
    if (fd.active) ntris[k] = makeTri(core->frame, fd);
  }

  // Candidates come exclusively from the cached spatial index.
  std::vector<size_t> reads = dset;
  auto addRead = [&](size_t fi) {
    if (std::find(reads.begin(), reads.end(), fi) == reads.end())
      reads.push_back(fi);
  };
  for (size_t k = 0; k < dset.size(); ++k) {
    const Impl::FCache &old = core->faces[dset[k]];
    if (old.active)
      for (size_t c : core->gridQueryBox(old.tri.bmin, old.tri.bmax))
        if (c != dset[k]) addRead(c);
    if (ntris[k].area > kAreaEps)
      for (size_t c : core->gridQueryBox(ntris[k].bmin, ntris[k].bmax))
        if (c != dset[k]) addRead(c);
  }

  // Keep only candidates with a positive-area overlap against an old or new
  // dirty projection.
  std::vector<size_t> out;
  auto keep = [&](size_t fi) {
    if (std::find(out.begin(), out.end(), fi) == out.end())
      out.push_back(fi);
  };
  for (size_t fi : reads) {
    if (std::binary_search(dset.begin(), dset.end(), fi)) {
      keep(fi);
      continue;
    }
    const Impl::FCache &cand = core->faces[fi];
    if (!cand.active) continue;
    bool hit = false;
    for (size_t k = 0; k < dset.size() && !hit; ++k) {
      const Impl::FCache &of = core->faces[dset[k]];
      if (of.active && of.tri.bboxHit(cand.tri.bmin, cand.tri.bmax) &&
          positiveOverlap(of.tri.p, cand.tri.p))
        hit = true;
      if (!hit && ntris[k].area > kAreaEps &&
          ntris[k].bboxHit(cand.tri.bmin, cand.tri.bmax) &&
          positiveOverlap(ntris[k].p, cand.tri.p))
        hit = true;
    }
    if (hit) keep(fi);
  }
  std::sort(out.begin(), out.end());
  return out;
}

void PvApply(VisibilityOverlay::Impl *core, const size_t *dirty, size_t m,
             const PVFaceData *dirty_data, const size_t *reads, size_t nr) {
  validateFrame(core->frame);
  std::vector<size_t> dset;
  for (size_t i = 0; i < m; ++i) {
    if (dirty[i] >= core->source_size)
      throw std::invalid_argument("dirty face index out of range");
    dset.push_back(dirty[i]);
    validateFace(core->frame, dirty_data[i]);  // throws before any mutation
  }
  for (size_t i = 0; i < nr; ++i)
    if (reads[i] >= core->source_size)
      throw std::invalid_argument("read slot out of range");
  std::sort(dset.begin(), dset.end());
  dset.erase(std::unique(dset.begin(), dset.end()), dset.end());
  std::unordered_map<size_t, size_t> supplied;
  for (size_t i = 0; i < m; ++i) supplied[dirty[i]] = i;

  // Rebuild region = old and new projections of the notified faces.  Captured
  // before the cached geometry is overwritten.
  std::vector<Tri2> region_tris;
  for (size_t fi : dset) {
    const Impl::FCache &old = core->faces[fi];
    if (old.active) region_tris.push_back(old.tri);
    const PVFaceData &fd = dirty_data[supplied[fi]];
    if (fd.active) {
      Tri2 nt = makeTri(core->frame, fd);
      if (nt.area > kAreaEps) region_tris.push_back(nt);
    }
  }

  // Commit the new snapshots into the cached geometry.
  for (size_t fi : dset) {
    const PVFaceData &fd = dirty_data[supplied[fi]];
    Impl::FCache &fc = core->faces[fi];
    core->gridRemove(fi);
    fc.active = fd.active != 0;
    for (int a = 0; a < 3; ++a) {
      for (int k = 0; k < 3; ++k) fc.p3[a][k] = fd.p[a][k];
      for (int k = 0; k < 2; ++k) fc.wt[a][k] = fd.wt[a][k];
      fc.wtn[a] = fd.wtn[a];
    }
    if (fc.active) {
      fc.tri = makeTri(core->frame, fd);
      if (fc.tri.area <= kAreaEps) fc.active = false;
    }
    core->gridInsert(fi);
  }

  std::vector<size_t> rset(reads, reads + nr);
  std::sort(rset.begin(), rset.end());
  rset.erase(std::unique(rset.begin(), rset.end()), rset.end());

  resetOpStats(core);
  core->stats.faces_read = rset;
  Arranger ar(core, rset);
  ar.build();
  Splicer sp(core, ar, rset, region_tris);
  sp.run();
  ++core->version;
}

void PvBump(VisibilityOverlay::Impl *core) {
  resetOpStats(core);
  ++core->version;
}

uint64_t PvVersion(const VisibilityOverlay::Impl *core) {
  return core->version;
}

const PVFrameData &PvFrame(const VisibilityOverlay::Impl *core) {
  return core->frame;
}

void PvCachedFace(const VisibilityOverlay::Impl *core, size_t slot,
                  PVFaceData &out) {
  const Impl::FCache &fc = core->faces.at(slot);
  out.active = fc.active ? 1 : 0;
  for (int a = 0; a < 3; ++a) {
    for (int k = 0; k < 3; ++k) out.p[a][k] = fc.p3[a][k];
    for (int k = 0; k < 2; ++k) out.wt[a][k] = fc.wt[a][k];
    out.wtn[a] = fc.wtn[a];
  }
}

void PvDestroy(VisibilityOverlay::Impl *core) noexcept { delete core; }

VisibilityOverlay *PvMakeOverlay(VisibilityOverlay::Impl *core) {
  return VisibilityOverlay::AttachImpl(core);
}

// ---------------------------------------------------------------------------
// Hole-preserving ear-clipping triangulation
// ---------------------------------------------------------------------------

namespace {

// Proper (non-endpoint) intersection of two open segments.
bool segmentsCross(const P2 &a, const P2 &b, const P2 &c, const P2 &d) {
  P2 o1, o2;
  int kind = segmentIntersect(a, b, c, d, o1, o2);
  if (kind != 1) return kind == 2;
  // Touching only at an endpoint is allowed for a bridge diagonal.
  if (norm2(o1 - a) <= kEps * kEps || norm2(o1 - b) <= kEps * kEps)
    return false;
  return true;
}

// True when segment p->q lies inside polygon poly apart from its endpoints and
// does not cross the boundary; used to find a hole-bridge diagonal.
bool diagonalInsidePolygon(const P2 &p, const P2 &q,
                            const std::vector<P2> &poly) {
  for (size_t i = 0; i < poly.size(); ++i) {
    const P2 &a = poly[i], &b = poly[(i + 1) % poly.size()];
    if (segmentsCross(p, q, a, b)) return false;
  }
  P2 mid = (p + q) * 0.5;
  return pointInPolygon(mid, poly);
}

struct EarTriangulator {
  // loops[0] outer CCW, remaining loops are CW holes.
  static std::vector<std::array<P2, 3>> triangulate(
      const std::vector<std::vector<P2>> &loops) {
    // Merge every hole into the outer ring with a mutually visible diagonal.
    // The hole is traversed in its given CW orientation so the bridged simple
    // polygon's interior excludes the hole.
    std::vector<P2> ring = loops[0];
    for (size_t hi = 1; hi < loops.size(); ++hi) {
      const std::vector<P2> hole = loops[hi];
      size_t hp = 0;
      for (size_t i = 1; i < hole.size(); ++i)
        if (hole[i].x > hole[hp].x ||
            (hole[i].x == hole[hp].x && hole[i].y > hole[hp].y))
          hp = i;
      const P2 &m = hole[hp];
      // Find an outer vertex that sees m and maximises x (nearest on the ray).
      size_t ov = 0;
      bool have = false;
      for (size_t i = 0; i < ring.size(); ++i) {
        if (!diagonalInsidePolygon(m, ring[i], ring)) continue;
        if (!have || ring[i].x > ring[ov].x) { ov = i; have = true; }
      }
      if (!have) {  // defensive fallback: closest outer vertex
        double bd = std::numeric_limits<double>::infinity();
        for (size_t i = 0; i < ring.size(); ++i) {
          double d = norm2(ring[i] - m);
          if (d < bd) { bd = d; ov = i; }
        }
      }
      std::vector<P2> merged;
      merged.reserve(ring.size() + hole.size() + 2);
      for (size_t i = 0; i <= ov; ++i) merged.push_back(ring[i]);  // ends at M
      // M -> bridge vertex, around the CW hole back to it, then resume at M.
      size_t hn = hole.size();
      for (size_t k = 0; k <= hn; ++k)
        merged.push_back(hole[(hp + k) % hn]);
      for (size_t i = ov; i < ring.size(); ++i) merged.push_back(ring[i]);
      ring = merged;
    }
    if (polygonArea(ring) < 0.0)
      std::reverse(ring.begin(), ring.end());

    // Standard ear clipping over the weakly-simple bridged polygon.  Bridge
    // corridors repeat their endpoint, so coincident points are treated as
    // non-blocking rather than as vertices lying inside the ear.
    std::vector<std::array<P2, 3>> out;
    auto coincident = [](const P2 &p, const P2 &q) {
      return norm2(p - q) <= (kEps * 64.0) * (kEps * 64.0);
    };
    std::vector<size_t> idx(ring.size());
    std::iota(idx.begin(), idx.end(), 0);
    size_t guard = 0;
    while (idx.size() >= 3 && guard++ < ring.size() * ring.size() + 32) {
      bool clipped = false;
      size_t n = idx.size();
      for (size_t k = 0; k < n; ++k) {
        size_t ia = idx[(k + n - 1) % n];
        size_t ib = idx[k];
        size_t ic = idx[(k + 1) % n];
        const P2 &a = ring[ia], &b = ring[ib], &c = ring[ic];
        if (orient2(a, b, c) <= kEps * 16.0) continue;
        P2 tri[3] = {a, b, c};
        bool empty = true;
        for (size_t q = 0; q < n && empty; ++q) {
          size_t iq = idx[q];
          if (iq == ia || iq == ib || iq == ic) continue;
          const P2 &vp = ring[iq];
          // Zero-width corridor points coincide with an ear corner and must
          // not be treated as geometry inside the ear.
          if (coincident(vp, a) || coincident(vp, b) || coincident(vp, c))
            continue;
          if (pointInTriangle(vp, tri)) empty = false;
        }
        if (!empty) continue;
        out.push_back({a, b, c});
        idx.erase(idx.begin() + static_cast<ptrdiff_t>(k));
        clipped = true;
        break;
      }
      if (!clipped) {  // defensive fan once the polygon is bridged
        for (size_t k = 1; k + 1 < idx.size(); ++k)
          out.push_back({ring[idx[0]], ring[idx[k]], ring[idx[k + 1]]});
        break;
      }
    }
    return out;
  }
};

}  // namespace

void PvCellTriangles(
    const VisibilityOverlay::Impl *core, uint64_t cell_id,
    std::vector<std::array<std::array<double, 2>, 3>> &triangles) {
  const VisibilityCell &cell = core->cells.at(cell_id);
  std::vector<std::vector<P2>> loops;
  for (uint64_t h0 : cell.loops) {
    std::vector<P2> poly;
    uint64_t h = h0;
    do {
      poly.push_back(vpos(core->verts.at(core->hedges.at(h).origin)));
      h = core->hedges.at(h).next;
    } while (h != h0);
    loops.push_back(std::move(poly));
  }
  auto tris = EarTriangulator::triangulate(loops);
  triangles.clear();
  triangles.reserve(tris.size());
  for (const auto &t : tris) {
    std::array<std::array<double, 2>, 3> q;
    for (int i = 0; i < 3; ++i) q[i] = {{t[i].x, t[i].y}};
    triangles.push_back(q);
  }
}

// ---------------------------------------------------------------------------
// VisibilityOverlay accessors
// ---------------------------------------------------------------------------

}  // namespace pvdetail

VisibilityOverlay::VisibilityOverlay() : impl_(nullptr) {}

VisibilityOverlay *VisibilityOverlay::AttachImpl(
    VisibilityOverlay::Impl *core) {
  VisibilityOverlay *ov = new VisibilityOverlay();
  ov->impl_ = core;
  return ov;
}
VisibilityOverlay::~VisibilityOverlay() {
  if (impl_) pvdetail::PvDestroy(impl_);
}

const std::map<uint64_t, VisibilityVertex> &VisibilityOverlay::vertices()
    const {
  return impl_->verts;
}
const std::map<uint64_t, VisibilityHalfedge> &
VisibilityOverlay::halfedges() const {
  return impl_->hedges;
}
const std::map<uint64_t, VisibilityCell> &VisibilityOverlay::cells() const {
  return impl_->cells;
}
size_t VisibilityOverlay::cell_count() const {
  return impl_->cells.size();
}
double VisibilityOverlay::covered_area() const {
  double total = 0.0;
  for (auto &kv : impl_->cells) {
    for (uint64_t h0 : kv.second.loops) {
      uint64_t h = h0;
      do {
        const P2 &p = vpos(impl_->verts.at(impl_->hedges.at(h).origin));
        uint64_t nh = impl_->hedges.at(h).next;
        const P2 &q =
            vpos(impl_->verts.at(impl_->hedges.at(nh).origin));
        total += p.x * q.y - q.x * p.y;
        h = nh;
      } while (h != h0);
    }
  }
  return 0.5 * total;
}
const VisibilityStats &VisibilityOverlay::stats() const {
  return impl_->stats;
}

}  // namespace tri
}  // namespace vcg
