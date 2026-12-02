// Implementation of the offline tiled earcut entry point.
//
// Pipeline per tile:
//   1. Exact integer/rational event collection on the four tile sides (tile
//      corners + every contour contact, including collinear overlaps).
//   2. Subdivide each side into elementary intervals; classify each interval as
//      a contour-covered segment (owned only by the tile on the solid side) or
//      a pure grid segment whose midpoint is tested exactly against the
//      outer-minus-holes region.
//   3. Clip every non-side contour edge to the tile box with exact rationals.
//   4. Trace the resulting boundary fragments into cycles (outer components and
//      holes still fully contained in the tile); cut holes are already opened
//      into outer-cycle notches by step 2.
//   5. Run the existing mapbox::earcut on each component's cycles and map the
//      returned indices back to the canonical tile vertices.
//
// No triangle of the original polygon is clipped; earcut only ever sees the
// freshly built per-tile boundary rings.

#include "include/mapbox/earcut_tiles.hpp"

#include "include/mapbox/earcut.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace mapbox {
namespace tiles {

namespace {

using i128 = __int128_t;

constexpr std::int64_t kMaxCoord = 100'000'000LL;
constexpr std::int64_t kMaxTileSize = 100'000'000LL;
constexpr std::int64_t kMaxWindowSide = 100'000LL;
constexpr std::size_t kMaxWindowTiles = 1'000'000;
constexpr i128 kMaxGridAbs = 10'000'000'000LL;

// ---------------------------------------------------------------------------
// Exact rationals (normalized, denominators positive).
// ---------------------------------------------------------------------------

struct Rat {
    i128 n = 0;
    i128 d = 1;
};

i128 abs128(i128 x) { return x < 0 ? -x : x; }

i128 gcd128(i128 a, i128 b) {
    a = abs128(a);
    b = abs128(b);
    while (b != 0) {
        i128 t = a % b;
        a = b;
        b = t;
    }
    return a;
}

Rat rat(i128 n, i128 d) {
    if (d < 0) {
        n = -n;
        d = -d;
    }
    i128 g = gcd128(n, d);
    if (g != 0) {
        n /= g;
        d /= g;
    }
    return Rat{n, d};
}

Rat ratInt(std::int64_t v) { return Rat{static_cast<i128>(v), 1}; }

int cmpRat(const Rat& a, const Rat& b) {
    i128 lhs = a.n * b.d;
    i128 rhs = b.n * a.d;
    if (lhs < rhs) return -1;
    if (lhs > rhs) return 1;
    return 0;
}

Rat addRat(const Rat& a, const Rat& b) { return rat(a.n * b.d + b.n * a.d, a.d * b.d); }
Rat subRat(const Rat& a, const Rat& b) { return rat(a.n * b.d - b.n * a.d, a.d * b.d); }
Rat mulRat(const Rat& a, const Rat& b) { return rat(a.n * b.n, a.d * b.d); }
Rat divRat(const Rat& a, const Rat& b) { return rat(a.n * b.d, a.d * b.n); }

Rat midRat(const Rat& a, const Rat& b) {
    return rat(a.n * b.d + b.n * a.d, static_cast<i128>(2) * a.d * b.d);
}

double ratDouble(const Rat& r) {
    return static_cast<double>(r.n) / static_cast<double>(r.d);
}

struct RP {
    Rat x;
    Rat y;
};

bool ratToId(const Rat& r, RationalId& out) {
    if (r.n < static_cast<i128>(INT64_MIN) || r.n > static_cast<i128>(INT64_MAX) ||
        r.d < 1 || r.d > static_cast<i128>(INT64_MAX)) {
        return false;
    }
    out = RationalId{static_cast<std::int64_t>(r.n), static_cast<std::int64_t>(r.d)};
    return true;
}

bool rpToPoint(const RP& p, RationalPoint& out) {
    return ratToId(p.x, out.x) && ratToId(p.y, out.y);
}

// ---------------------------------------------------------------------------
// Integer geometry predicates (all exact via __int128).
// ---------------------------------------------------------------------------

i128 orientInt(const IntPoint& a, const IntPoint& b, const IntPoint& c) {
    return (static_cast<i128>(b.x) - a.x) * (static_cast<i128>(c.y) - a.y) -
           (static_cast<i128>(b.y) - a.y) * (static_cast<i128>(c.x) - a.x);
}

bool onSegmentInt(const IntPoint& a, const IntPoint& b, const IntPoint& p) {
    return std::min(a.x, b.x) <= p.x && p.x <= std::max(a.x, b.x) &&
           std::min(a.y, b.y) <= p.y && p.y <= std::max(a.y, b.y);
}

// True if integer segments ab and cd intersect in any point (proper crossing,
// endpoint touch, or collinear overlap).
bool segmentsIntersectInt(const IntPoint& a, const IntPoint& b,
                          const IntPoint& c, const IntPoint& d) {
    i128 o1 = orientInt(a, b, c);
    i128 o2 = orientInt(a, b, d);
    i128 o3 = orientInt(c, d, a);
    i128 o4 = orientInt(c, d, b);

    if (((o1 > 0 && o2 < 0) || (o1 < 0 && o2 > 0)) &&
        ((o3 > 0 && o4 < 0) || (o3 < 0 && o4 > 0))) {
        return true;
    }
    if (o1 == 0 && onSegmentInt(a, b, c)) return true;
    if (o2 == 0 && onSegmentInt(a, b, d)) return true;
    if (o3 == 0 && onSegmentInt(c, d, a)) return true;
    if (o4 == 0 && onSegmentInt(c, d, b)) return true;
    return false;
}

bool pointOnRingInt(const IntPoint& p, const std::vector<IntPoint>& ring) {
    const std::size_t n = ring.size();
    for (std::size_t i = 0; i < n; ++i) {
        if (segmentsIntersectInt(ring[i], ring[(i + 1) % n], p, p)) return true;
    }
    return false;
}

// Ray-cast point-in-ring for an exact rational point against an integer ring.
bool pointInRingRP(const RP& p, const std::vector<IntPoint>& ring) {
    bool inside = false;
    const std::size_t n = ring.size();
    for (std::size_t i = 0; i < n; ++i) {
        const IntPoint& a = ring[i];
        const IntPoint& b = ring[(i + 1) % n];
        Rat ay = ratInt(a.y);
        Rat by = ratInt(b.y);
        bool aAbove = cmpRat(ay, p.y) > 0;
        bool bAbove = cmpRat(by, p.y) > 0;
        if (aAbove == bAbove) continue; // horizontal edges / straddle rule

        // x of the edge at y = p.y: ax + (p.y - ay) * (bx - ax) / (by - ay)
        Rat dy = subRat(p.y, ay);
        Rat dx = ratInt(b.x - a.x);
        Rat den = ratInt(b.y - a.y);
        Rat xint = addRat(ratInt(a.x), divRat(mulRat(dy, dx), den));
        if (cmpRat(xint, p.x) > 0) inside = !inside;
    }
    return inside;
}

// Ray-cast for an arbitrary rational ring (used for cycle containment).
bool pointInRpRing(const RP& p, const std::vector<RP>& ring) {
    bool inside = false;
    const std::size_t n = ring.size();
    for (std::size_t i = 0; i < n; ++i) {
        const RP& a = ring[i];
        const RP& b = ring[(i + 1) % n];
        bool aAbove = cmpRat(a.y, p.y) > 0;
        bool bAbove = cmpRat(b.y, p.y) > 0;
        if (aAbove == bAbove) continue;
        Rat dy = subRat(p.y, a.y);
        Rat ey = subRat(b.y, a.y);
        Rat ex = subRat(b.x, a.x);
        Rat xint = addRat(a.x, divRat(mulRat(dy, ex), ey));
        if (cmpRat(xint, p.x) > 0) inside = !inside;
    }
    return inside;
}

// ---------------------------------------------------------------------------
// Validation and normalization (whole-call atomic failure).
// ---------------------------------------------------------------------------

struct InputRing {
    std::vector<IntPoint> p;
    bool ccw = true; // signed shoelace area > 0 in y-up
};

struct Input {
    std::vector<InputRing> rings;
};

bool validateInput(const std::vector<std::vector<IntPoint>>& rings,
                   const TileConfig& cfg, Input& input, std::string& err) {
    if (rings.empty()) {
        err = "at least one ring (outer boundary) is required";
        return false;
    }
    if (cfg.tileSize < 1) {
        err = "tileSize must be a positive integer";
        return false;
    }
    if (cfg.tileSize > kMaxTileSize) {
        err = "tileSize exceeds the supported finite integer range";
        return false;
    }
    const TileWindow& w = cfg.window;
    i128 nx = static_cast<i128>(w.maxX) - w.minX + 1;
    i128 ny = static_cast<i128>(w.maxY) - w.minY + 1;
    if (nx <= 0 || ny <= 0) {
        err = "tile window must be finite with min <= max on both axes";
        return false;
    }
    if (nx > kMaxWindowSide || ny > kMaxWindowSide) {
        err = "tile window side exceeds the supported limit";
        return false;
    }
    if (nx * ny > static_cast<i128>(kMaxWindowTiles)) {
        err = "tile window contains too many tiles";
        return false;
    }
    auto gridOk = [&](i128 g) { return g >= -kMaxGridAbs && g <= kMaxGridAbs; };
    if (!gridOk(static_cast<i128>(w.minX) * cfg.tileSize) ||
        !gridOk((static_cast<i128>(w.maxX) + 1) * cfg.tileSize) ||
        !gridOk(static_cast<i128>(w.minY) * cfg.tileSize) ||
        !gridOk((static_cast<i128>(w.maxY) + 1) * cfg.tileSize)) {
        err = "tile window grid coordinates exceed the safe integer range";
        return false;
    }

    input.rings.clear();
    input.rings.reserve(rings.size());
    for (std::size_t ri = 0; ri < rings.size(); ++ri) {
        const auto& src = rings[ri];
        if (src.empty()) {
            err = "ring " + std::to_string(ri) + " is empty";
            return false;
        }
        for (const IntPoint& q : src) {
            if (q.x < -kMaxCoord || q.x > kMaxCoord || q.y < -kMaxCoord || q.y > kMaxCoord) {
                err = "ring " + std::to_string(ri) +
                      " has a coordinate outside the supported integer range";
                return false;
            }
        }

        std::vector<IntPoint> p = src;
        // The ring may repeat its first point once as the closing marker.
        if (p.size() >= 2 && p.front().x == p.back().x && p.front().y == p.back().y) {
            p.pop_back();
        }
        if (p.size() < 3) {
            err = "ring " + std::to_string(ri) + " must contain at least 3 vertices";
            return false;
        }
        const std::size_t n = p.size();
        for (std::size_t i = 0; i < n; ++i) {
            const IntPoint& a = p[i];
            const IntPoint& b = p[(i + 1) % n];
            if (a.x == b.x && a.y == b.y) {
                err = "ring " + std::to_string(ri) +
                      " has a zero-length degenerate edge (only the closing repeat is allowed)";
                return false;
            }
        }

        i128 area2 = 0;
        for (std::size_t i = 0; i < n; ++i) {
            area2 += static_cast<i128>(p[i].x) * p[(i + 1) % n].y -
                     static_cast<i128>(p[(i + 1) % n].x) * p[i].y;
        }
        if (area2 == 0) {
            err = "ring " + std::to_string(ri) + " is degenerate (zero area)";
            return false;
        }

        // Simple-ring check: no intersections between non-adjacent edges.
        for (std::size_t i = 0; i < n; ++i) {
            const IntPoint& a = p[i];
            const IntPoint& b = p[(i + 1) % n];
            for (std::size_t j = i + 1; j < n; ++j) {
                if (j == i + 1) continue;                 // consecutive edges share p[i+1]
                if (i == 0 && j == n - 1) continue;       // wrap edges share p[0]
                if (segmentsIntersectInt(a, b, p[j], p[(j + 1) % n])) {
                    err = "ring " + std::to_string(ri) + " is not a simple ring";
                    return false;
                }
            }
        }

        InputRing ir;
        ir.p = std::move(p);
        ir.ccw = area2 > 0;
        input.rings.push_back(std::move(ir));
    }

    // Hole validation: every hole lies strictly inside the outer ring and
    // holes are pairwise separated (no crossing/touch/nesting).
    const InputRing& outer = input.rings[0];
    for (std::size_t hi = 1; hi < input.rings.size(); ++hi) {
        const auto& h = input.rings[hi].p;
        for (const IntPoint& q : h) {
            RP qr{ratInt(q.x), ratInt(q.y)};
            if (pointOnRingInt(q, outer.p) || !pointInRingRP(qr, outer.p)) {
                err = "hole ring " + std::to_string(hi) + " is not strictly inside the outer ring";
                return false;
            }
        }
    }
    for (std::size_t hi = 1; hi < input.rings.size(); ++hi) {
        for (std::size_t hj = hi + 1; hj < input.rings.size(); ++hj) {
            const auto& a = input.rings[hi].p;
            const auto& b = input.rings[hj].p;
            for (std::size_t i = 0; i < a.size(); ++i) {
                for (std::size_t j = 0; j < b.size(); ++j) {
                    if (segmentsIntersectInt(a[i], a[(i + 1) % a.size()],
                                             b[j], b[(j + 1) % b.size()])) {
                        err = "hole rings " + std::to_string(hi) + " and " +
                              std::to_string(hj) + " intersect or touch";
                        return false;
                    }
                }
            }
            for (const IntPoint& q : b) {
                RP qr{ratInt(q.x), ratInt(q.y)};
                if (pointInRingRP(qr, a)) {
                    err = "hole rings " + std::to_string(hi) + " and " +
                          std::to_string(hj) + " are nested";
                    return false;
                }
            }
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Per-tile builder.
// ---------------------------------------------------------------------------

struct GNode {
    RP rp;
    RationalPoint id;
    double dx = 0.0;
    double dy = 0.0;
    std::vector<SourceRef> sources;
};

struct Frag {
    std::uint32_t u = 0;
    std::uint32_t v = 0;
    std::vector<SourceRef> src;
    bool grid = false;
    int side = -1;
};

struct SideSpec {
    int side;
    int axis;   // 0 vertical (fixed x), 1 horizontal (fixed y)
    std::int64_t fixed;
    std::int64_t lo;
    std::int64_t hi;
};

struct EventRec {
    Rat along;
    RP rp;
    RationalPoint id;
    std::vector<SourceRef> src;
};

struct Cover {
    std::int64_t cLo = 0;
    std::int64_t cHi = 0;
    SourceRef ref;
};

class TileBuilder {
public:
    TileBuilder(const Input& in, std::int64_t size, std::int64_t tx, std::int64_t ty)
        : in_(in), tx_(tx), ty_(ty) {
        L_ = tx * size;
        R_ = (tx + 1) * size;
        B_ = ty * size;
        T_ = (ty + 1) * size;
    }

    bool build(Tile& out, std::string& err) {
        out.x = tx_;
        out.y = ty_;

        std::array<SideSpec, 4> sides = {{
            {0, 0, L_, B_, T_},
            {1, 0, R_, B_, T_},
            {2, 1, B_, L_, R_},
            {3, 1, T_, L_, R_},
        }};

        std::vector<std::vector<std::uint32_t>> sideNodes(4);
        std::vector<std::vector<ChainSegment>> sideSegs(4);
        std::vector<std::vector<RationalPoint>> sideIds(4);

        for (int s = 0; s < 4; ++s) {
            if (!buildSide(sides[s], sideNodes[s], sideIds[s], sideSegs[s], err)) return false;
        }
        buildContourFragments();

        if (!extractCycles()) return false;

        // Assign fully-contained hole cycles to an outer component.
        std::vector<int> holeToOuter(cycles_.size(), -1);
        for (std::size_t ci = 0; ci < cycles_.size(); ++ci) {
            if (cycles_[ci].role != 1) continue;
            const RP& rep = nodes_[cycles_[ci].vertices[0]].rp;
            for (std::size_t oi = 0; oi < cycles_.size(); ++oi) {
                if (cycles_[oi].role != 0) continue;
                std::vector<RP> ringRp;
                ringRp.reserve(cycles_[oi].vertices.size());
                for (std::uint32_t ni : cycles_[oi].vertices) ringRp.push_back(nodes_[ni].rp);
                if (pointInRpRing(rep, ringRp)) {
                    holeToOuter[ci] = static_cast<int>(oi);
                    break;
                }
            }
            if (holeToOuter[ci] < 0) {
                err = "internal error: could not assign a contained hole to a tile component";
                return false;
            }
        }

        // Triangulate each outer component together with its assigned holes.
        std::vector<std::uint32_t> triangles;
        for (std::size_t oi = 0; oi < cycles_.size(); ++oi) {
            if (cycles_[oi].role != 0) continue;
            std::vector<const Cycle*> comp;
            comp.push_back(&cycles_[oi]);
            for (std::size_t hi = 0; hi < cycles_.size(); ++hi) {
                if (cycles_[hi].role == 1 && holeToOuter[hi] == static_cast<int>(oi)) {
                    comp.push_back(&cycles_[hi]);
                }
            }
            if (!triangulateComponent(comp, triangles, err)) return false;
        }

        // Assemble the public Tile. Vertex indices are node indices.
        out.empty = cycles_.empty();
        out.vertices.reserve(nodes_.size());
        for (GNode& n : nodes_) {
            Vertex v;
            v.x = n.dx;
            v.y = n.dy;
            v.id = n.id;
            v.sources = std::move(n.sources);
            out.vertices.push_back(std::move(v));
        }
        out.triangles = std::move(triangles);
        out.cycles.clear();
        for (const Cycle& c : cycles_) out.cycles.push_back(c);

        for (int s = 0; s < 4; ++s) {
            BoundaryChain ch;
            ch.tileX = tx_;
            ch.tileY = ty_;
            ch.side = sides[s].side;
            ch.axis = sides[s].axis;
            ch.grid = sides[s].fixed;
            ch.vertices = sideNodes[s];
            ch.ids = std::move(sideIds[s]);
            ch.segments = std::move(sideSegs[s]);
            out.chains.push_back(std::move(ch));
        }
        return true;
    }

private:
    const Input& in_;
    std::int64_t tx_, ty_;
    std::int64_t L_, R_, B_, T_;

    std::vector<GNode> nodes_;
    std::map<RationalPoint, std::uint32_t> nodeMap_;
    std::vector<Frag> frags_;
    std::vector<Cycle> cycles_;
    std::vector<std::vector<std::uint32_t>> atNode_;

    // ---- node internment -------------------------------------------------

    std::uint32_t intern(const RP& rp) {
        RationalPoint id;
        if (!rpToPoint(rp, id)) return UINT32_MAX;
        auto it = nodeMap_.find(id);
        if (it != nodeMap_.end()) return it->second;
        GNode gn;
        gn.rp = rp;
        gn.id = id;
        gn.dx = ratDouble(rp.x);
        gn.dy = ratDouble(rp.y);
        std::uint32_t idx = static_cast<std::uint32_t>(nodes_.size());
        nodes_.push_back(std::move(gn));
        nodeMap_.emplace(id, idx);
        return idx;
    }

    void addSource(std::uint32_t node, const SourceRef& ref) {
        if (node == UINT32_MAX) return;
        auto& src = nodes_[node].sources;
        auto it = std::lower_bound(src.begin(), src.end(), ref);
        if (it == src.end() || !(*it == ref)) src.insert(it, ref);
    }

    bool pointInSolid(const RP& p) const {
        if (!pointInRingRP(p, in_.rings[0].p)) return false;
        for (std::size_t r = 1; r < in_.rings.size(); ++r) {
            if (pointInRingRP(p, in_.rings[r].p)) return false;
        }
        return true;
    }

    // ---- side event collection + elementary intervals --------------------

    bool buildSide(const SideSpec& spec, std::vector<std::uint32_t>& nodeIds,
                   std::vector<RationalPoint>& ids,
                   std::vector<ChainSegment>& segments, std::string& err) {
        std::vector<EventRec> evs;
        std::vector<Cover> covers;

        auto makeEvent = [&](const Rat& along, const RP& rp,
                             const std::vector<SourceRef>& src) -> EventRec {
            EventRec e;
            e.along = along;
            e.rp = rp;
            if (!rpToPoint(rp, e.id)) {
                e.id = RationalPoint{RationalId{0, 1}, RationalId{0, 1}};
            }
            e.src = src;
            return e;
        };

        auto addCorner = [&](std::int64_t along) {
            RP rp = spec.axis == 0 ? RP{ratInt(spec.fixed), ratInt(along)}
                                   : RP{ratInt(along), ratInt(spec.fixed)};
            evs.push_back(makeEvent(ratInt(along), rp, {}));
        };
        addCorner(spec.lo);
        addCorner(spec.hi);

        for (int ri = 0; ri < static_cast<int>(in_.rings.size()); ++ri) {
            const auto& ring = in_.rings[ri].p;
            const std::size_t n = ring.size();
            for (std::size_t ei = 0; ei < n; ++ei) {
                const IntPoint& p = ring[ei];
                const IntPoint& q = ring[(ei + 1) % n];
                SourceRef ref{ri, static_cast<int>(ei)};
                std::vector<SourceRef> oneSrc{ref};

                if (spec.axis == 0) {
                    // Vertical side x = fixed.
                    if (p.x == q.x) {
                        if (p.x == spec.fixed) {
                            std::int64_t yLo = std::min(p.y, q.y);
                            std::int64_t yHi = std::max(p.y, q.y);
                            std::int64_t cLo = std::max(yLo, spec.lo);
                            std::int64_t cHi = std::min(yHi, spec.hi);
                            if (cLo <= cHi) {
                                covers.push_back({cLo, cHi, ref});
                                for (std::int64_t yy : {cLo, cHi}) {
                                    RP rp{ratInt(spec.fixed), ratInt(yy)};
                                    evs.push_back(makeEvent(ratInt(yy), rp, oneSrc));
                                }
                            }
                        }
                        continue;
                    }
                    i128 dx = static_cast<i128>(q.x) - p.x;
                    i128 dy = static_cast<i128>(q.y) - p.y;
                    if (spec.fixed < std::min(p.x, q.x) || spec.fixed > std::max(p.x, q.x))
                        continue;
                    i128 ny = static_cast<i128>(p.y) * dx +
                              (static_cast<i128>(spec.fixed) - p.x) * dy;
                    Rat yv = rat(ny, dx);
                    if (cmpRat(yv, ratInt(spec.lo)) < 0 || cmpRat(yv, ratInt(spec.hi)) > 0)
                        continue;
                    RP rp{ratInt(spec.fixed), yv};
                    EventRec e = makeEvent(yv, rp, oneSrc);
                    if (!rpToPoint(rp, e.id)) {
                        err = "rational split identity out of range";
                        return false;
                    }
                    evs.push_back(std::move(e));
                } else {
                    // Horizontal side y = fixed.
                    if (p.y == q.y) {
                        if (p.y == spec.fixed) {
                            std::int64_t xLo = std::min(p.x, q.x);
                            std::int64_t xHi = std::max(p.x, q.x);
                            std::int64_t cLo = std::max(xLo, spec.lo);
                            std::int64_t cHi = std::min(xHi, spec.hi);
                            if (cLo <= cHi) {
                                covers.push_back({cLo, cHi, ref});
                                for (std::int64_t xx : {cLo, cHi}) {
                                    RP rp{ratInt(xx), ratInt(spec.fixed)};
                                    evs.push_back(makeEvent(ratInt(xx), rp, oneSrc));
                                }
                            }
                        }
                        continue;
                    }
                    i128 dy = static_cast<i128>(q.y) - p.y;
                    i128 dx = static_cast<i128>(q.x) - p.x;
                    if (spec.fixed < std::min(p.y, q.y) || spec.fixed > std::max(p.y, q.y))
                        continue;
                    i128 nx = static_cast<i128>(p.x) * dy +
                              (static_cast<i128>(spec.fixed) - p.y) * dx;
                    Rat xv = rat(nx, dy);
                    if (cmpRat(xv, ratInt(spec.lo)) < 0 || cmpRat(xv, ratInt(spec.hi)) > 0)
                        continue;
                    RP rp{xv, ratInt(spec.fixed)};
                    EventRec e = makeEvent(xv, rp, oneSrc);
                    if (!rpToPoint(rp, e.id)) {
                        err = "rational split identity out of range";
                        return false;
                    }
                    evs.push_back(std::move(e));
                }
            }
        }

        // Sort by position along the side and merge identical canonical ids.
        std::sort(evs.begin(), evs.end(), [](const EventRec& a, const EventRec& b) {
            int c = cmpRat(a.along, b.along);
            if (c != 0) return c < 0;
            return a.id.toString() < b.id.toString();
        });
        std::vector<EventRec> uniq;
        for (EventRec& e : evs) {
            if (!uniq.empty() && uniq.back().id == e.id) {
                for (const SourceRef& s : e.src) {
                    auto& ss = uniq.back().src;
                    if (std::find(ss.begin(), ss.end(), s) == ss.end()) ss.push_back(s);
                }
            } else {
                uniq.push_back(std::move(e));
            }
        }

        nodeIds.reserve(uniq.size());
        ids.reserve(uniq.size());
        for (const EventRec& e : uniq) {
            std::uint32_t ni = intern(e.rp);
            if (ni == UINT32_MAX) {
                err = "rational split identity out of range";
                return false;
            }
            for (const SourceRef& s : e.src) addSource(ni, s);
            nodeIds.push_back(ni);
            ids.push_back(e.id);
        }

        // Elementary intervals.
        for (std::size_t i = 0; i + 1 < uniq.size(); ++i) {
            const EventRec& ea = uniq[i];
            const EventRec& eb = uniq[i + 1];
            std::uint32_t na = nodeIds[i];
            std::uint32_t nb = nodeIds[i + 1];
            ChainSegment seg;
            seg.a = na;
            seg.b = nb;

            const Cover* cover = nullptr;
            for (const Cover& c : covers) {
                if (cmpRat(ea.along, ratInt(c.cLo)) >= 0 &&
                    cmpRat(eb.along, ratInt(c.cHi)) <= 0) {
                    cover = &c;
                    break;
                }
            }

            if (cover != nullptr) {
                seg.contour = true;
                seg.sources.push_back(cover->ref);
                bool owned = contourOwnedByTile(cover->ref, spec);
                seg.solid = owned;
                if (owned) {
                    Frag f;
                    f.u = na;
                    f.v = nb;
                    f.src.push_back(cover->ref);
                    f.grid = false;
                    f.side = spec.side;
                    frags_.push_back(std::move(f));
                }
            } else {
                Rat mid = midRat(ea.along, eb.along);
                RP mp = spec.axis == 0 ? RP{ratInt(spec.fixed), mid}
                                       : RP{mid, ratInt(spec.fixed)};
                if (pointInSolid(mp)) {
                    seg.solid = true;
                    Frag f;
                    f.u = na;
                    f.v = nb;
                    f.grid = true;
                    f.side = spec.side;
                    frags_.push_back(std::move(f));
                }
            }
            segments.push_back(std::move(seg));
        }
        return true;
    }

    // Whether a contour edge lying exactly on this tile side has its solid
    // side inside this tile (the "only the solid side outputs" rule).
    bool contourOwnedByTile(const SourceRef& ref, const SideSpec& spec) const {
        const InputRing& ring = in_.rings[static_cast<std::size_t>(ref.ring)];
        const IntPoint& p = ring.p[static_cast<std::size_t>(ref.edge)];
        const IntPoint& q = ring.p[(static_cast<std::size_t>(ref.edge) + 1) % ring.p.size()];

        // Solid lies to the left of the stored edge direction for the outer
        // ring when CCW; for a hole the solid is outside the hole.
        bool solidLeft;
        if (ref.ring == 0) {
            solidLeft = ring.ccw;
        } else {
            solidLeft = !ring.ccw;
        }

        if (spec.axis == 0) {
            int dySign = (q.y > p.y) - (q.y < p.y);
            // Left normal of (0, dy) has x = -dy; right normal has x = +dy.
            int solidDirX = solidLeft ? -dySign : dySign;
            int inwardX = (spec.side == 0) ? +1 : -1; // left side -> +x, right -> -x
            return solidDirX == inwardX;
        } else {
            int dxSign = (q.x > p.x) - (q.x < p.x);
            // Left normal of (dx, 0) has y = dx; right normal has y = -dx.
            int solidDirY = solidLeft ? dxSign : -dxSign;
            int inwardY = (spec.side == 2) ? +1 : -1; // bottom -> +y, top -> -y
            return solidDirY == inwardY;
        }
    }

    // ---- clip all non-side contour edges to the tile box -----------------

    void buildContourFragments() {
        // Edges already emitted as side-cover intervals.
        std::vector<std::pair<int, int>> covered;
        for (const Frag& f : frags_) {
            if (!f.grid && !f.src.empty()) covered.emplace_back(f.src[0].ring, f.src[0].edge);
        }
        auto isCovered = [&](int r, int e) {
            return std::find(covered.begin(), covered.end(), std::make_pair(r, e)) != covered.end();
        };

        for (int ri = 0; ri < static_cast<int>(in_.rings.size()); ++ri) {
            const auto& ring = in_.rings[ri].p;
            const std::size_t n = ring.size();
            for (std::size_t ei = 0; ei < n; ++ei) {
                int e = static_cast<int>(ei);
                if (isCovered(ri, e)) continue;
                const IntPoint& P = ring[ei];
                const IntPoint& Q = ring[(ei + 1) % n];

                Rat t0 = ratInt(0);
                Rat t1 = ratInt(1);
                bool ok = true;

                // Liang-Barsky against [L,R] x [B,T] with exact rationals.
                struct Axis {
                    Rat p, d, lo, hi;
                };
                std::array<Axis, 2> axes = {{
                    {ratInt(P.x), rat(static_cast<i128>(Q.x) - P.x, 1), ratInt(L_), ratInt(R_)},
                    {ratInt(P.y), rat(static_cast<i128>(Q.y) - P.y, 1), ratInt(B_), ratInt(T_)},
                }};
                for (Axis& ax : axes) {
                    if (cmpRat(ax.d, ratInt(0)) == 0) {
                        if (cmpRat(ax.p, ax.lo) < 0 || cmpRat(ax.p, ax.hi) > 0) {
                            ok = false;
                            break;
                        }
                    } else {
                        Rat tLo = divRat(subRat(ax.lo, ax.p), ax.d);
                        Rat tHi = divRat(subRat(ax.hi, ax.p), ax.d);
                        if (cmpRat(tLo, tHi) > 0) std::swap(tLo, tHi);
                        if (cmpRat(tLo, t0) > 0) t0 = tLo;
                        if (cmpRat(tHi, t1) < 0) t1 = tHi;
                        if (cmpRat(t0, t1) > 0) {
                            ok = false;
                            break;
                        }
                    }
                }
                if (!ok || cmpRat(t0, t1) == 0) continue; // empty or point contact

                RP A = pointAt(P, Q, t0);
                RP B = pointAt(P, Q, t1);

                // A segment lying exactly on a tile side is handled by the side
                // subdivision (and would have been a cover); skip defensively.
                if (onTileSideLine(A, B)) continue;

                std::uint32_t ua = intern(A);
                std::uint32_t ub = intern(B);
                if (ua == UINT32_MAX || ub == UINT32_MAX) continue;
                SourceRef ref{ri, e};
                addSource(ua, ref);
                addSource(ub, ref);
                Frag f;
                f.u = ua;
                f.v = ub;
                f.src.push_back(ref);
                f.grid = false;
                f.side = -1;
                frags_.push_back(std::move(f));
            }
        }
    }

    static RP pointAt(const IntPoint& P, const IntPoint& Q, const Rat& t) {
        Rat dx = rat(static_cast<i128>(Q.x) - P.x, 1);
        Rat dy = rat(static_cast<i128>(Q.y) - P.y, 1);
        return RP{addRat(ratInt(P.x), mulRat(t, dx)),
                  addRat(ratInt(P.y), mulRat(t, dy))};
    }

    bool onTileSideLine(const RP& A, const RP& B) const {
        auto eqInt = [](const Rat& r, std::int64_t v) { return cmpRat(r, ratInt(v)) == 0; };
        bool vert = eqInt(A.x, L_) && eqInt(B.x, L_);
        bool vertR = eqInt(A.x, R_) && eqInt(B.x, R_);
        bool hori = eqInt(A.y, B_) && eqInt(B.y, B_);
        bool horiT = eqInt(A.y, T_) && eqInt(B.y, T_);
        return vert || vertR || hori || horiT;
    }

    // ---- cycle tracing ----------------------------------------------------

    bool extractCycles() {
        atNode_.assign(nodes_.size(), {});
        for (std::uint32_t f = 0; f < frags_.size(); ++f) {
            atNode_[frags_[f].u].push_back(f);
            atNode_[frags_[f].v].push_back(f);
        }

        std::vector<char> used(frags_.size(), false);
        for (std::uint32_t startF = 0; startF < frags_.size(); ++startF) {
            if (used[startF]) continue;

            std::vector<std::uint32_t> cycNodes;
            std::vector<std::uint32_t> cycFrags;
            std::uint32_t curF = startF;
            std::uint32_t prevNode = frags_[curF].u;
            std::uint32_t curNode = frags_[curF].v;
            used[curF] = true;
            cycNodes.push_back(prevNode);
            cycNodes.push_back(curNode);
            cycFrags.push_back(curF);

            bool closed = false;
            for (std::size_t guard = 0; guard <= frags_.size() + 2; ++guard) {
                std::vector<std::uint32_t> cand;
                for (std::uint32_t g : atNode_[curNode]) {
                    if (g != curF) cand.push_back(g);
                }
                if (cand.empty()) break;

                std::uint32_t nxt;
                if (cand.size() == 1) {
                    nxt = cand[0];
                } else {
                    nxt = nextByAngle(curF, curNode, cand);
                }
                if (used[nxt]) {
                    if (nxt == startF) closed = true;
                    break;
                }
                used[nxt] = true;
                cycFrags.push_back(nxt);
                std::uint32_t other = frags_[nxt].u == curNode ? frags_[nxt].v : frags_[nxt].u;
                if (other == cycNodes.front()) {
                    closed = true;
                    break;
                }
                cycNodes.push_back(other);
                curF = nxt;
                curNode = other;
            }

            if (!closed || cycNodes.size() < 3) {
                // A path or a degenerate loop: drop it. Genuine boundary cycles
                // of the valid input always close with >= 3 nodes.
                continue;
            }

            bool isHole = !cycFrags.empty();
            for (std::uint32_t f : cycFrags) {
                const Frag& fr = frags_[f];
                if (fr.grid || fr.src.empty() || fr.src[0].ring < 1) {
                    isHole = false;
                    break;
                }
            }
            Cycle c;
            c.role = isHole ? 1 : 0;
            c.vertices = std::move(cycNodes);
            cycles_.push_back(std::move(c));
        }
        return true;
    }

    // At a multi-way vertex choose the outgoing ray immediately clockwise
    // from the ray back along the incoming fragment (standard face pairing).
    std::uint32_t nextByAngle(std::uint32_t curF, std::uint32_t v,
                              const std::vector<std::uint32_t>& cand) const {
        struct Ray {
            double ang;
            std::uint32_t f;
        };
        std::vector<Ray> rays;
        for (std::uint32_t g : atNode_[v]) {
            std::uint32_t w = frags_[g].u == v ? frags_[g].v : frags_[g].u;
            double dx = nodes_[w].dx - nodes_[v].dx;
            double dy = nodes_[w].dy - nodes_[v].dy;
            double ang = std::atan2(dy, dx);
            if (ang < 0) ang += 2.0 * 3.14159265358979323846;
            rays.push_back({ang, g});
        }
        std::sort(rays.begin(), rays.end(), [](const Ray& a, const Ray& b) {
            if (a.ang != b.ang) return a.ang < b.ang;
            return a.f < b.f;
        });
        std::size_t twinPos = 0;
        for (std::size_t i = 0; i < rays.size(); ++i) {
            if (rays[i].f == curF) {
                twinPos = i;
                break;
            }
        }
        std::size_t pred = (twinPos + rays.size() - 1) % rays.size();
        std::uint32_t chosen = rays[pred].f;
        if (chosen == curF) {
            pred = (pred + rays.size() - 1) % rays.size();
            chosen = rays[pred].f;
        }
        if (std::find(cand.begin(), cand.end(), chosen) == cand.end()) {
            return cand[0];
        }
        return chosen;
    }

    // ---- earcut -----------------------------------------------------------

    static double cycleArea2(const std::vector<GNode>& ns,
                             const std::vector<std::uint32_t>& ord) {
        double a = 0.0;
        for (std::size_t i = 0; i < ord.size(); ++i) {
            const GNode& p = ns[ord[i]];
            const GNode& q = ns[ord[(i + 1) % ord.size()]];
            a += p.dx * q.dy - q.dx * p.dy;
        }
        return a;
    }

    bool triangulateComponent(const std::vector<const Cycle*>& comp,
                              std::vector<std::uint32_t>& triangles, std::string& err) {
        std::vector<std::vector<std::array<double, 2>>> poly;
        std::vector<std::uint32_t> globalToNode;
        for (const Cycle* c : comp) {
            std::vector<std::uint32_t> ord = c->vertices;
            double a2 = cycleArea2(nodes_, ord);
            // Outer rings CCW (positive), hole rings CW (negative) for the
            // conventional polygon layout; earcut itself is winding-tolerant.
            if (c->role == 0 && a2 < 0.0) std::reverse(ord.begin(), ord.end());
            if (c->role == 1 && a2 > 0.0) std::reverse(ord.begin(), ord.end());

            std::vector<std::array<double, 2>> ringPts;
            ringPts.reserve(ord.size());
            for (std::uint32_t ni : ord) {
                ringPts.push_back({nodes_[ni].dx, nodes_[ni].dy});
                globalToNode.push_back(ni);
            }
            poly.push_back(std::move(ringPts));
        }

        std::vector<std::uint32_t> idx;
        try {
            idx = mapbox::earcut<std::uint32_t>(poly);
        } catch (...) {
            err = "earcut failed on a tile component";
            return false;
        }
        if (idx.size() % 3 != 0) {
            err = "earcut returned a non-triangle index count";
            return false;
        }
        for (std::size_t i = 0; i < idx.size(); i += 3) {
            for (int k = 0; k < 3; ++k) {
                std::uint32_t g = idx[i + k];
                if (g >= globalToNode.size()) {
                    err = "earcut index out of range";
                    return false;
                }
                triangles.push_back(globalToNode[g]);
            }
        }
        return true;
    }
};

} // namespace

// ---------------------------------------------------------------------------
// Public identity helpers.
// ---------------------------------------------------------------------------

bool RationalId::operator==(const RationalId& other) const {
    return num == other.num && den == other.den;
}
bool RationalId::operator!=(const RationalId& other) const { return !(*this == other); }
bool RationalId::operator<(const RationalId& other) const {
    return static_cast<i128>(num) * other.den < static_cast<i128>(other.num) * den;
}
bool RationalId::operator>(const RationalId& other) const { return other < *this; }

std::string RationalId::toString() const {
    if (den == 1) return std::to_string(num);
    return std::to_string(num) + "/" + std::to_string(den);
}

RationalId makeRationalId(std::int64_t num, std::int64_t den) {
    if (den == 0) return RationalId{num, 1};
    i128 n = num;
    i128 d = den;
    if (d < 0) {
        n = -n;
        d = -d;
    }
    i128 g = gcd128(n, d);
    if (g != 0) {
        n /= g;
        d /= g;
    }
    return RationalId{static_cast<std::int64_t>(n), static_cast<std::int64_t>(d)};
}

bool RationalPoint::operator==(const RationalPoint& other) const {
    return x == other.x && y == other.y;
}
bool RationalPoint::operator!=(const RationalPoint& other) const { return !(*this == other); }
bool RationalPoint::operator<(const RationalPoint& other) const {
    if (x < other.x) return true;
    if (other.x < x) return false;
    return y < other.y;
}

std::string RationalPoint::toString() const {
    return "(" + x.toString() + "," + y.toString() + ")";
}

RationalPoint makeRationalPoint(std::int64_t nx, std::int64_t dx,
                                 std::int64_t ny, std::int64_t dy) {
    return RationalPoint{makeRationalId(nx, dx), makeRationalId(ny, dy)};
}

bool SourceRef::operator==(const SourceRef& other) const {
    return ring == other.ring && edge == other.edge;
}
bool SourceRef::operator<(const SourceRef& other) const {
    if (ring != other.ring) return ring < other.ring;
    return edge < other.edge;
}

int Tile::findVertex(const RationalPoint& id) const {
    for (std::uint32_t i = 0; i < vertices.size(); ++i) {
        if (vertices[i].id == id) return static_cast<int>(i);
    }
    return -1;
}

const Tile* Result::find(std::int64_t tx, std::int64_t ty) const {
    for (const Tile& t : tiles) {
        if (t.x == tx && t.y == ty) return &t;
    }
    return nullptr;
}

Tile* Result::find(std::int64_t tx, std::int64_t ty) {
    for (Tile& t : tiles) {
        if (t.x == tx && t.y == ty) return &t;
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// Public entries.
// ---------------------------------------------------------------------------

Result buildTiles(const std::vector<std::vector<IntPoint>>& rings,
                  const TileConfig& config) {
    Result result;
    Input input;
    std::string err;
    if (!validateInput(rings, config, input, err)) {
        result.ok = false;
        result.error = std::move(err);
        return result; // atomic: no tiles produced
    }

    std::vector<Tile> built;
    const std::int64_t nx = config.window.maxX - config.window.minX + 1;
    const std::int64_t ny = config.window.maxY - config.window.minY + 1;
    built.reserve(static_cast<std::size_t>(nx) * static_cast<std::size_t>(ny));

    for (std::int64_t ty = config.window.minY; ty <= config.window.maxY; ++ty) {
        for (std::int64_t tx = config.window.minX; tx <= config.window.maxX; ++tx) {
            Tile tile;
            TileBuilder builder(input, config.tileSize, tx, ty);
            if (!builder.build(tile, err)) {
                Result failed;
                failed.ok = false;
                failed.error = "tile (" + std::to_string(tx) + "," + std::to_string(ty) +
                               ") failed: " + err;
                return failed; // discard the whole group
            }
            built.push_back(std::move(tile));
        }
    }

    result.tiles = std::move(built);
    result.ok = true;
    return result;
}

Result buildTile(const std::vector<std::vector<IntPoint>>& rings,
                 std::int64_t tileSize, std::int64_t tx, std::int64_t ty) {
    TileConfig cfg;
    cfg.tileSize = tileSize;
    cfg.window = TileWindow{tx, ty, tx, ty};
    return buildTiles(rings, cfg);
}

} // namespace tiles
} // namespace mapbox
