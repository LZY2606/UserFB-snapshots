// checks/tiled_polygon.cpp — task_review entry for the offline tiled earcut API.
//
// Registers exactly three groups (normal / boundary / compatibility) through
// task_cases/task_case_count consumed by task_review/driver.c. No main() here.
//
// The fixture is one hand-made concave integer plot (tile size 10):
//   * a deep bottom slot (x 24..26 up to y 22) that splits tiles (2,0) and
//     (2,1) into two solid components each;
//   * hole h1 (diamond around x=40) cut by the x=40 tile edge, becoming a
//     notch in tiles (3,1)/(4,1);
//   * contained holes h2 (tile (4,2)) and h3 (tile (0,2));
//   * outer contour edges exactly on grid lines y=0 / y=10 / y=20 / y=30 and
//     x=40 / x=60, including the y=10 valley floor x14..20 whose solid side
//     is only the lower tile;
//   * slanted edges producing canonical rational contacts (347/6,20) and
//     (50,354/13).
// A second small far plot carries two distinct rational identities
// 999983999982/999983 and 1000004000002/1000003 whose double evaluations are
// bit-identical, proving the identity layer never welds them.

#include "task_review/check.h"

#include "include/mapbox/earcut.hpp"
#include "include/mapbox/earcut_tiles.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace mapbox::tiles;

namespace {

using Ring = std::vector<IntPoint>;
using Polygon = std::vector<Ring>;

constexpr std::int64_t kS = 10;
const TileWindow kMainWindow{0, 0, 5, 3};

// ---------------------------------------------------------------------------
// Fixtures (frozen against the exact-rational design oracle).
// ---------------------------------------------------------------------------

Ring mainOuter() {
    return Ring{{0, 0},  {24, 0}, {24, 22}, {26, 22}, {26, 0},  {60, 0},
                {60, 18}, {47, 30}, {40, 30}, {40, 20}, {30, 20}, {30, 26},
                {20, 26}, {20, 10}, {14, 10}, {14, 28}, {4, 28},  {4, 10},
                {0, 10}};
}

Ring holeCut() { return Ring{{40, 11}, {44, 15}, {40, 19}, {36, 15}}; }
Ring holeMid() { return Ring{{43, 24}, {45, 23}, {47, 24}, {45, 26}}; }
Ring holeLeft() { return Ring{{5, 22}, {9, 22}, {9, 27}, {5, 27}}; }

Polygon mainRings() { return Polygon{mainOuter(), holeCut(), holeMid(), holeLeft()}; }

// Thin concave sliver at y ~ 1e6; its first two long edges cross x=1000000 at
// the two same-double distinct rationals.
Ring farRing() {
    return Ring{{-2, 1000000}, {1000001, 1000001}, {18, 1000000},
                {14, 999996},  {8, 999998},        {2, 999994}};
}

RationalPoint farIdA() { return makeRationalPoint(1000000, 1, 999983999982LL, 999983LL); }
RationalPoint farIdB() { return makeRationalPoint(1000000, 1, 1000004000002LL, 1000003LL); }
RationalPoint ratY20() { return makeRationalPoint(347, 6, 20, 1); }
RationalPoint ratX50() { return makeRationalPoint(50, 1, 354, 13); }
RationalPoint corner(int64_t x, int64_t y) { return makeRationalPoint(x, 1, y, 1); }

// ---------------------------------------------------------------------------
// Area helpers.
// ---------------------------------------------------------------------------

double meshArea(const Tile& t) {
    double a = 0.0;
    for (std::size_t i = 0; i + 2 < t.triangles.size(); i += 3) {
        const Vertex& p = t.vertices[t.triangles[i]];
        const Vertex& q = t.vertices[t.triangles[i + 1]];
        const Vertex& r = t.vertices[t.triangles[i + 2]];
        a += std::fabs((q.x - p.x) * (r.y - p.y) - (q.y - p.y) * (r.x - p.x)) * 0.5;
    }
    return a;
}

// Exact integer shoelace area (coordinates are small for the main plot).
long double exactRingArea(const Ring& r) {
    __int128 s = 0;
    for (std::size_t i = 0; i < r.size(); ++i) {
        const IntPoint& a = r[i];
        const IntPoint& b = r[(i + 1) % r.size()];
        s += static_cast<__int128>(a.x) * b.y - static_cast<__int128>(b.x) * a.y;
    }
    return static_cast<long double>(s < 0 ? -s : s) * 0.5L;
}

// Independent double-precision Sutherland-Hodgman clipper, written separately
// from the library's exact arrangement code.
struct DPt {
    double x, y;
};

std::vector<DPt> clipAxis(std::vector<DPt> pts, int axis, double bound, bool keepGe) {
    if (pts.empty()) return pts;
    std::vector<DPt> out;
    auto inside = [&](const DPt& p) {
        double v = axis == 0 ? p.x : p.y;
        return keepGe ? v >= bound : v <= bound;
    };
    auto interp = [&](const DPt& s, const DPt& e) -> DPt {
        if (axis == 0) {
            double t = (bound - s.x) / (e.x - s.x);
            return {bound, s.y + t * (e.y - s.y)};
        }
        double t = (bound - s.y) / (e.y - s.y);
        return {s.x + t * (e.x - s.x), bound};
    };
    DPt s = pts.back();
    for (const DPt& e : pts) {
        if (inside(e)) {
            if (!inside(s)) out.push_back(interp(s, e));
            out.push_back(e);
        } else if (inside(s)) {
            out.push_back(interp(s, e));
        }
        s = e;
    }
    return out;
}

double clippedRingArea(const Ring& ring, int tx, int ty, int S) {
    double L = static_cast<double>(tx * S);
    double R = static_cast<double>((tx + 1) * S);
    double B = static_cast<double>(ty * S);
    double T = static_cast<double>((ty + 1) * S);
    std::vector<DPt> pts;
    pts.reserve(ring.size());
    for (const IntPoint& p : ring) pts.push_back({static_cast<double>(p.x), static_cast<double>(p.y)});
    pts = clipAxis(pts, 0, L, true);
    pts = clipAxis(pts, 0, R, false);
    pts = clipAxis(pts, 1, B, true);
    pts = clipAxis(pts, 1, T, false);
    if (pts.size() < 3) return 0.0;
    long double s = 0;
    for (std::size_t i = 0; i < pts.size(); ++i) {
        const DPt& a = pts[i];
        const DPt& b = pts[(i + 1) % pts.size()];
        s += static_cast<long double>(a.x) * b.y - static_cast<long double>(b.x) * a.y;
    }
    return static_cast<double>(std::fabs(static_cast<double>(s)) * 0.5);
}

double independentTileArea(const Polygon& rings, int tx, int ty, int S) {
    double a = clippedRingArea(rings[0], tx, ty, S);
    for (std::size_t h = 1; h < rings.size(); ++h) a -= clippedRingArea(rings[h], tx, ty, S);
    return a;
}

// Exact rational reconstruction of a segment's crossing with x = X (test-side
// independent arithmetic, normalized with its own gcd).
RationalId testCrossingY(const IntPoint& p, const IntPoint& q, int64_t X) {
    __int128 dx = static_cast<__int128>(q.x) - p.x;
    __int128 dy = static_cast<__int128>(q.y) - p.y;
    __int128 ny = static_cast<__int128>(p.y) * dx +
                  (static_cast<__int128>(X) - p.x) * dy;
    __int128 d = dx;
    if (d < 0) {
        ny = -ny;
        d = -d;
    }
    auto gcd = [](__int128 a, __int128 b) {
        if (a < 0) a = -a;
        if (b < 0) b = -b;
        while (b) {
            __int128 t = a % b;
            a = b;
            b = t;
        }
        return a;
    };
    __int128 g = gcd(ny, d);
    return makeRationalId(static_cast<int64_t>(ny / g), static_cast<int64_t>(d / g));
}

// ---------------------------------------------------------------------------
// Chain / mesh inspection helpers.
// ---------------------------------------------------------------------------

const BoundaryChain* chainBySide(const Tile& t, int side) {
    for (const BoundaryChain& c : t.chains) {
        if (c.side == side) return &c;
    }
    return nullptr;
}

// Segment index parallel to consecutive chain ids (segments[i] is ids[i]->ids[i+1]).
int chainSegmentIndex(const BoundaryChain& ch, const RationalPoint& a, const RationalPoint& b) {
    for (std::size_t i = 0; i + 1 < ch.ids.size(); ++i) {
        if ((ch.ids[i] == a && ch.ids[i + 1] == b) ||
            (ch.ids[i] == b && ch.ids[i + 1] == a)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

// A failed whole-call must report !ok, a message and no tiles at all.
bool expectBuildFailure(const Polygon& rings, const TileConfig& cfg) {
    Result r = buildTiles(rings, cfg);
    if (r.ok || r.error.empty() || !r.tiles.empty()) {
        std::fprintf(stderr, "expected failure for cfg size=%lld window=(%lld,%lld,%lld,%lld) "
                              "but ok=%d error='%s' tiles=%zu\n",
                     static_cast<long long>(cfg.tileSize),
                     static_cast<long long>(cfg.window.minX),
                     static_cast<long long>(cfg.window.minY),
                     static_cast<long long>(cfg.window.maxX),
                     static_cast<long long>(cfg.window.maxY),
                     static_cast<int>(r.ok), r.error.c_str(), r.tiles.size());
        return false;
    }
    return true;
}

// Canonical ordered along-axis interval key for a point on a chain line.
std::pair<RationalId, RationalId> alongPair(const BoundaryChain& ch,
                                             const RationalPoint& a,
                                             const RationalPoint& b) {
    RationalId ua = ch.axis == 0 ? a.y : a.x;
    RationalId ub = ch.axis == 0 ? b.y : b.x;
    if (ub < ua) std::swap(ua, ub);
    return {ua, ub};
}

// Set of boundary (triangle-edge used once) intervals lying on the chain line,
// keyed by canonical along-coordinate pairs.
std::set<std::pair<RationalId, RationalId>> meshBoundaryIntervals(const Tile& t,
                                                                   const BoundaryChain& ch) {
    std::map<std::pair<uint32_t, uint32_t>, int> ec;
    auto addEdge = [&](uint32_t a, uint32_t b) {
        if (a > b) std::swap(a, b);
        ++ec[{a, b}];
    };
    for (std::size_t i = 0; i + 2 < t.triangles.size(); i += 3) {
        uint32_t a = t.triangles[i];
        uint32_t b = t.triangles[i + 1];
        uint32_t c = t.triangles[i + 2];
        addEdge(a, b);
        addEdge(b, c);
        addEdge(c, a);
    }
    auto onLine = [&](const RationalPoint& p) {
        RationalId g = makeRationalId(ch.grid, 1);
        return ch.axis == 0 ? p.x == g : p.y == g;
    };
    std::set<std::pair<RationalId, RationalId>> out;
    for (const auto& [key, count] : ec) {
        if (count != 1) continue;
        const RationalPoint& pa = t.vertices[key.first].id;
        const RationalPoint& pb = t.vertices[key.second].id;
        if (onLine(pa) && onLine(pb)) out.insert(alongPair(ch, pa, pb));
    }
    return out;
}

// Solid chain intervals as canonical along pairs.
std::set<std::pair<RationalId, RationalId>> chainSolidIntervals(const Tile& t,
                                                                 const BoundaryChain& ch) {
    std::set<std::pair<RationalId, RationalId>> out;
    for (const ChainSegment& s : ch.segments) {
        if (!s.solid) continue;
        const RationalPoint& pa = t.vertices[s.a].id;
        const RationalPoint& pb = t.vertices[s.b].id;
        out.insert(alongPair(ch, pa, pb));
    }
    return out;
}

// Merge intervals that share an endpoint (collinear split points may be kept
// or removed by earcut; the maximal covered ranges are what matter for seams).
std::vector<std::pair<RationalId, RationalId>> mergeIntervals(
    const std::set<std::pair<RationalId, RationalId>>& in) {
    std::vector<std::pair<RationalId, RationalId>> v(in.begin(), in.end());
    std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) {
        if (a.first < b.first) return true;
        if (b.first < a.first) return false;
        return a.second < b.second;
    });
    std::vector<std::pair<RationalId, RationalId>> out;
    for (auto& iv : v) {
        if (out.empty() || out.back().second < iv.first) {
            out.push_back(iv);
        } else if (out.back().second < iv.second) {
            out.back().second = iv.second;
        }
    }
    return out;
}

std::string sourceSig(const std::vector<SourceRef>& s) {
    std::ostringstream os;
    for (const SourceRef& r : s) os << "r" << r.ring << "e" << r.edge << ";";
    return os.str();
}

// Full deterministic signature of one tile output, used to compare a window
// export with a standalone single-tile export.
std::string tileSignature(const Tile& t) {
    std::ostringstream os;
    os << "tile " << t.x << "," << t.y << " empty=" << t.empty << "\n";
    for (const Vertex& v : t.vertices) {
        os << "V " << v.id.toString() << " [" << sourceSig(v.sources) << "]\n";
    }
    for (std::size_t i = 0; i + 2 < t.triangles.size(); i += 3) {
        os << "F " << t.vertices[t.triangles[i]].id.toString() << " "
           << t.vertices[t.triangles[i + 1]].id.toString() << " "
           << t.vertices[t.triangles[i + 2]].id.toString() << "\n";
    }
    for (const BoundaryChain& ch : t.chains) {
        os << "C side=" << ch.side << " axis=" << ch.axis << " grid=" << ch.grid << "\n";
        for (const RationalPoint& id : ch.ids) os << "  id " << id.toString() << "\n";
        for (const ChainSegment& s : ch.segments) {
            os << "  seg " << t.vertices[s.a].id.toString() << " -> "
               << t.vertices[s.b].id.toString() << " solid=" << s.solid
               << " contour=" << s.contour << " [" << sourceSig(s.sources) << "]\n";
        }
    }
    return os.str();
}

Result buildMainWindow() {
    TileConfig cfg;
    cfg.tileSize = static_cast<int64_t>(kS);
    cfg.window = kMainWindow;
    return buildTiles(mainRings(), cfg);
}

int countCycles(const Tile& t, int role) {
    int n = 0;
    for (const Cycle& c : t.cycles)
        if (c.role == role) ++n;
    return n;
}

bool sourceListIs(const Vertex& v, std::initializer_list<std::pair<int, int>> expected) {
    if (v.sources.size() != expected.size()) return false;
    std::vector<SourceRef> got = v.sources;
    std::vector<SourceRef> want;
    for (auto [r, e] : expected) want.push_back(SourceRef{r, e});
    std::sort(got.begin(), got.end());
    std::sort(want.begin(), want.end());
    return got == want;
}

// Brace-free single-source checks (braced initializers inside TASK_CHECK's
// macro argument would be split on the commas).
bool vertexSourceIsOne(const Vertex& v, int ring, int edge) {
    return v.sources.size() == 1 && v.sources[0] == SourceRef{ring, edge};
}

bool segmentSourceIsOne(const ChainSegment& s, int ring, int edge) {
    return s.sources.size() == 1 && s.sources[0] == SourceRef{ring, edge};
}

} // namespace

// ===========================================================================
// normal group
// ===========================================================================

static int case_normal_main(void) {
    Result r = buildMainWindow();
    if (!r.ok) std::fprintf(stderr, "build failed: %s\n", r.error.c_str());
    TASK_CHECK(r.ok);
    TASK_CHECK(r.tiles.size() == 24); // 6 x 4 finite window

    // Exact whole-plot area: outer 1318 - holes 32 - 6 - 20 = 1260.
    long double exact = exactRingArea(mainOuter()) - exactRingArea(holeCut()) -
                       exactRingArea(holeMid()) - exactRingArea(holeLeft());
    TASK_CHECK(std::fabs(exact - 1260.0L) < 1e-9L);

    double totalArea = 0.0;
    for (const Tile& t : r.tiles) {
        TASK_CHECK(t.triangles.size() % 3 == 0);
        for (uint32_t idx : t.triangles) TASK_CHECK(idx < t.vertices.size());
        double ma = meshArea(t);
        totalArea += ma;
        double independent = independentTileArea(mainRings(), t.x, t.y, kS);
        // Independent clipper and the library must agree tile by tile.
        TASK_CHECK(std::fabs(ma - independent) < 1e-6);
        // Every emitted triangle is finite and non-degenerate in the main plot.
        for (std::size_t i = 0; i + 2 < t.triangles.size(); i += 3) {
            const Vertex& p = t.vertices[t.triangles[i]];
            const Vertex& q = t.vertices[t.triangles[i + 1]];
            const Vertex& z = t.vertices[t.triangles[i + 2]];
            double a = std::fabs((q.x - p.x) * (z.y - p.y) - (q.y - p.y) * (z.x - p.x));
            TASK_CHECK(std::isfinite(a) && a > 1e-12);
        }
    }
    TASK_CHECK(std::fabs(totalArea - 1260.0) < 1e-7);

    // The deep slot splits two tiles into two disconnected solid components.
    const Tile* t20 = r.find(2, 0);
    const Tile* t21 = r.find(2, 1);
    TASK_CHECK(t20 != nullptr && t21 != nullptr);
    TASK_CHECK(countCycles(*t20, 0) == 2);
    TASK_CHECK(countCycles(*t20, 1) == 0);
    TASK_CHECK(countCycles(*t21, 0) == 2);
    TASK_CHECK(countCycles(*t21, 1) == 0);
    TASK_CHECK(t20->triangles.size() == 12); // two quad components -> 2 tris each
    TASK_CHECK(t21->triangles.size() == 12);
    TASK_CHECK(std::fabs(meshArea(*t20) - 80.0) < 1e-9);
    TASK_CHECK(std::fabs(meshArea(*t21) - 80.0) < 1e-9);

    // Contained holes stay genuine hole cycles; boundary-cut h1 becomes a notch.
    TASK_CHECK(countCycles(*r.find(0, 2), 0) == 1);
    TASK_CHECK(countCycles(*r.find(0, 2), 1) == 1); // h3
    TASK_CHECK(countCycles(*r.find(4, 2), 0) == 1);
    TASK_CHECK(countCycles(*r.find(4, 2), 1) == 1); // h2
    TASK_CHECK(countCycles(*r.find(3, 1), 0) == 1);
    TASK_CHECK(countCycles(*r.find(3, 1), 1) == 0); // h1 opened to the x=40 edge
    TASK_CHECK(countCycles(*r.find(4, 1), 0) == 1);
    TASK_CHECK(countCycles(*r.find(4, 1), 1) == 0);
    TASK_CHECK(std::fabs(meshArea(*r.find(3, 1)) - 84.0) < 1e-9);
    TASK_CHECK(std::fabs(meshArea(*r.find(4, 1)) - 84.0) < 1e-9);
    TASK_CHECK(std::fabs(meshArea(*r.find(4, 2)) - 1168.0 / 13.0) < 1e-9);
    TASK_CHECK(std::fabs(meshArea(*r.find(5, 2)) - 2209.0 / 78.0) < 1e-9);

    // A tile wholly in the exterior notch is reported empty with no triangles.
    const Tile* t32 = r.find(3, 2);
    TASK_CHECK(t32 != nullptr && t32->empty);
    TASK_CHECK(t32->triangles.empty() && t32->cycles.empty());
    return 0;
}

static int case_normal_seams(void) {
    Result r = buildMainWindow();
    TASK_CHECK(r.ok);

    // For every internal shared tile edge the two sides independently build
    // the same ordered canonical split sequence (corners + contour contacts).
    for (int64_t ty = 0; ty <= 3; ++ty) {
        for (int64_t tx = 0; tx <= 5; ++tx) {
            const Tile* a = r.find(tx, ty);
            TASK_CHECK(a != nullptr);
            if (tx + 1 <= 5) {
                const Tile* b = r.find(tx + 1, ty);
                const BoundaryChain* ca = chainBySide(*a, 1); // right x=(tx+1)S
                const BoundaryChain* cb = chainBySide(*b, 0); // left  x=(tx+1)S
                TASK_CHECK(ca != nullptr && cb != nullptr);
                TASK_CHECK(ca->grid == cb->grid);
                TASK_CHECK(ca->ids == cb->ids);
            }
            if (ty + 1 <= 3) {
                const Tile* b = r.find(tx, ty + 1);
                const BoundaryChain* ca = chainBySide(*a, 3); // top y=(ty+1)S
                const BoundaryChain* cb = chainBySide(*b, 2); // bottom y=(ty+1)S
                TASK_CHECK(ca != nullptr && cb != nullptr);
                TASK_CHECK(ca->grid == cb->grid);
                TASK_CHECK(ca->ids == cb->ids);
            }
        }
    }

    // Mesh boundary intervals must reproduce the deterministic solid chain
    // ranges on every side of every tile (no triangle diagonal moves a tile
    // edge; collinear split retention differences are merged away).
    for (const Tile& t : r.tiles) {
        for (const BoundaryChain& ch : t.chains) {
            auto mesh = mergeIntervals(meshBoundaryIntervals(t, ch));
            auto chain = mergeIntervals(chainSolidIntervals(t, ch));
            TASK_CHECK(mesh == chain);
        }
    }

    // The x=40 edge cut by h1: both adjacent tiles share exactly the two solid
    // grid intervals beside the hole mouth; the mouth itself is absent.
    const Tile* l = r.find(3, 1);
    const Tile* rr = r.find(4, 1);
    const BoundaryChain* cl = chainBySide(*l, 1);
    const BoundaryChain* cr = chainBySide(*rr, 0);
    TASK_CHECK(cl->ids.size() == 4 && cr->ids.size() == 4);
    TASK_CHECK(cl->ids[0] == corner(40, 10));
    TASK_CHECK(cl->ids[1] == corner(40, 11));
    TASK_CHECK(cl->ids[2] == corner(40, 19));
    TASK_CHECK(cl->ids[3] == corner(40, 20));
    TASK_CHECK(cl->ids == cr->ids);
    auto ml = mergeIntervals(meshBoundaryIntervals(*l, *cl));
    auto mr = mergeIntervals(meshBoundaryIntervals(*rr, *cr));
    std::vector<std::pair<RationalId, RationalId>> expected40 = {
        {makeRationalId(10, 1), makeRationalId(11, 1)},
        {makeRationalId(19, 1), makeRationalId(20, 1)}};
    TASK_CHECK(ml == expected40);
    TASK_CHECK(mr == expected40);

    // The rational y=20 contact is a common split on the (5,1)/(5,2) edge and
    // the solid interval ending at it matches on both sides.
    const Tile* up = r.find(5, 1);
    const Tile* dn = r.find(5, 2);
    const BoundaryChain* cu = chainBySide(*up, 3);
    const BoundaryChain* cd = chainBySide(*dn, 2);
    TASK_CHECK(cu->ids == cd->ids);
    TASK_CHECK(std::find(cu->ids.begin(), cu->ids.end(), ratY20()) != cu->ids.end());
    auto mu = mergeIntervals(meshBoundaryIntervals(*up, *cu));
    auto md = mergeIntervals(meshBoundaryIntervals(*dn, *cd));
    std::vector<std::pair<RationalId, RationalId>> expectedY20 = {
        {makeRationalId(50, 1), makeRationalId(347, 6)}};
    TASK_CHECK(mu == expectedY20);
    TASK_CHECK(md == expectedY20);

    // The rational x=50 contact shared by (4,2)/(5,2).
    const Tile* a42 = r.find(4, 2);
    const Tile* b52 = r.find(5, 2);
    const BoundaryChain* c42 = chainBySide(*a42, 1);
    const BoundaryChain* c52 = chainBySide(*b52, 0);
    TASK_CHECK(c42->ids == c52->ids);
    TASK_CHECK(std::find(c42->ids.begin(), c42->ids.end(), ratX50()) != c42->ids.end());
    auto m42 = mergeIntervals(meshBoundaryIntervals(*a42, *c42));
    auto m52 = mergeIntervals(meshBoundaryIntervals(*b52, *c52));
    std::vector<std::pair<RationalId, RationalId>> expectedX50 = {
        {makeRationalId(20, 1), makeRationalId(354, 13)}};
    TASK_CHECK(m42 == expectedX50);
    TASK_CHECK(m52 == expectedX50);
    return 0;
}

static int case_normal_single(void) {
    Result window = buildMainWindow();
    TASK_CHECK(window.ok);

    // Every window tile must be reproducible by an independent one-tile export
    // with the same canonical identities, sources, triangles and chains.
    for (int64_t ty = 0; ty <= 3; ++ty) {
        for (int64_t tx = 0; tx <= 5; ++tx) {
            const Tile* w = window.find(tx, ty);
            Result one = buildTile(mainRings(), kS, tx, ty);
            TASK_CHECK(one.ok);
            TASK_CHECK(one.tiles.size() == 1);
            const Tile& s = one.tiles[0];
            TASK_CHECK(s.x == tx && s.y == ty);
            TASK_CHECK(tileSignature(*w) == tileSignature(s));
        }
    }

    // Explicit "request left and right tiles separately" comparison for the
    // h1-cut shared edge, via two standalone calls (not the window result).
    Result left = buildTile(mainRings(), kS, 3, 1);
    Result right = buildTile(mainRings(), kS, 4, 1);
    TASK_CHECK(left.ok && right.ok);
    const BoundaryChain* cl = chainBySide(left.tiles[0], 1);
    const BoundaryChain* cr = chainBySide(right.tiles[0], 0);
    TASK_CHECK(cl != nullptr && cr != nullptr);
    TASK_CHECK(cl->ids == cr->ids);
    TASK_CHECK(cl->ids.size() == 4);
    return 0;
}

// ===========================================================================
// boundary group
// ===========================================================================

static int case_boundary_grid_ownership(void) {
    Result r = buildMainWindow();
    TASK_CHECK(r.ok);

    // y=10 valley floor edge e13 (20,10)->(14,10) lies exactly on the shared
    // edge between tiles (1,0) below and (1,1) above. Only the solid side
    // (lower tile) outputs the contour segment.
    const Tile* below = r.find(1, 0);
    const Tile* above = r.find(1, 1);
    const BoundaryChain* cb = chainBySide(*below, 3); // top of lower tile
    const BoundaryChain* ca = chainBySide(*above, 2); // bottom of upper tile
    TASK_CHECK(cb != nullptr && ca != nullptr);

    int ib = chainSegmentIndex(*cb, corner(14, 10), corner(20, 10));
    int ia = chainSegmentIndex(*ca, corner(14, 10), corner(20, 10));
    TASK_CHECK(ib >= 0 && ia >= 0);
    const ChainSegment& sb = cb->segments[static_cast<std::size_t>(ib)];
    const ChainSegment& sa = ca->segments[static_cast<std::size_t>(ia)];
    TASK_CHECK(sb.solid && sb.contour);
    TASK_CHECK(!sa.solid && sa.contour);
    TASK_CHECK(segmentSourceIsOne(sb, 0, 13));
    TASK_CHECK(segmentSourceIsOne(sa, 0, 13));

    // The common grid interval (10,10)-(14,10) is solid on both sides.
    int jb = chainSegmentIndex(*cb, corner(10, 10), corner(14, 10));
    int ja = chainSegmentIndex(*ca, corner(10, 10), corner(14, 10));
    TASK_CHECK(jb >= 0 && ja >= 0);
    TASK_CHECK(cb->segments[jb].solid && !cb->segments[jb].contour);
    TASK_CHECK(ca->segments[ja].solid && !ca->segments[ja].contour);

    // Mesh-level: the aligned contour interval is a boundary edge of the lower
    // tile but absent from the upper tile's mesh on that line.
    auto mb = meshBoundaryIntervals(*below, *cb);
    auto ma = meshBoundaryIntervals(*above, *ca);
    std::pair<RationalId, RationalId> e13 = {makeRationalId(14, 1), makeRationalId(20, 1)};
    TASK_CHECK(mb.count(e13) == 1);
    TASK_CHECK(ma.count(e13) == 0);
    std::pair<RationalId, RationalId> common = {makeRationalId(10, 1), makeRationalId(14, 1)};
    TASK_CHECK(mb.count(common) == 1);
    TASK_CHECK(ma.count(common) == 1);

    // The y=10 x0..4 contour edge e17 has the same one-sided ownership across
    // the (0,0)/(0,1) edge.
    const Tile* b00 = r.find(0, 0);
    const Tile* a01 = r.find(0, 1);
    const BoundaryChain* c00 = chainBySide(*b00, 3);
    const BoundaryChain* c01 = chainBySide(*a01, 2);
    int k0 = chainSegmentIndex(*c00, corner(0, 10), corner(4, 10));
    int k1 = chainSegmentIndex(*c01, corner(0, 10), corner(4, 10));
    TASK_CHECK(k0 >= 0 && k1 >= 0);
    TASK_CHECK(c00->segments[k0].solid);
    TASK_CHECK(segmentSourceIsOne(c00->segments[k0], 0, 17));
    TASK_CHECK(!c01->segments[k1].solid);
    TASK_CHECK(segmentSourceIsOne(c01->segments[k1], 0, 17));

    // A contour edge exactly along the outer window boundary y=0 is owned by
    // the tile above it (ty=0 bottom side), with source provenance.
    const BoundaryChain* c00b = chainBySide(*b00, 2);
    int kb = chainSegmentIndex(*c00b, corner(0, 0), corner(10, 0));
    TASK_CHECK(kb >= 0);
    TASK_CHECK(c00b->segments[kb].solid);
    TASK_CHECK(c00b->segments[kb].contour);
    TASK_CHECK(segmentSourceIsOne(c00b->segments[kb], 0, 0));
    return 0;
}

static int case_boundary_cut_hole(void) {
    Result r = buildMainWindow();
    TASK_CHECK(r.ok);
    const Tile* l = r.find(3, 1);
    const Tile* rr = r.find(4, 1);
    TASK_CHECK(l != nullptr && rr != nullptr);

    // h1 is cut by x=40: in each tile it contributes a notch detour inside the
    // single outer cycle; no role-1 hole cycle remains.
    TASK_CHECK(countCycles(*l, 0) == 1 && countCycles(*l, 1) == 0);
    TASK_CHECK(countCycles(*rr, 0) == 1 && countCycles(*rr, 1) == 0);
    TASK_CHECK(l->triangles.size() == 15 && rr->triangles.size() == 15);

    // Every split vertex carries the right original-edge provenance.
    int i11l = l->findVertex(corner(40, 11));
    int i19l = l->findVertex(corner(40, 19));
    int i11r = rr->findVertex(corner(40, 11));
    int i19r = rr->findVertex(corner(40, 19));
    TASK_CHECK(i11l >= 0 && i19l >= 0 && i11r >= 0 && i19r >= 0);
    TASK_CHECK(sourceListIs(l->vertices[i11l], {{1, 0}, {1, 3}}));
    TASK_CHECK(sourceListIs(l->vertices[i19l], {{1, 1}, {1, 2}}));
    TASK_CHECK(sourceListIs(rr->vertices[i11r], {{1, 0}, {1, 3}}));
    TASK_CHECK(sourceListIs(rr->vertices[i19r], {{1, 1}, {1, 2}}));

    // The interior-only halves of the cut hole live in their own tiles and
    // carry the expected sources.
    int i36 = l->findVertex(corner(36, 15));
    int i44 = rr->findVertex(corner(44, 15));
    TASK_CHECK(i36 >= 0 && i44 >= 0);
    TASK_CHECK(sourceListIs(l->vertices[i36], {{1, 2}, {1, 3}}));
    TASK_CHECK(sourceListIs(rr->vertices[i44], {{1, 0}, {1, 1}}));

    // The mouth interval between the two crossing points is the open gap and
    // is non-solid in both tiles.
    const BoundaryChain* cl = chainBySide(*l, 1);
    const BoundaryChain* cr = chainBySide(*rr, 0);
    int ml = chainSegmentIndex(*cl, corner(40, 11), corner(40, 19));
    int mr = chainSegmentIndex(*cr, corner(40, 11), corner(40, 19));
    TASK_CHECK(ml >= 0 && mr >= 0);
    TASK_CHECK(!cl->segments[ml].solid && !cr->segments[mr].solid);

    // Independent area bookkeeping: each cut tile is 100 - 16 (half diamond).
    TASK_CHECK(std::fabs(meshArea(*l) - independentTileArea(mainRings(), 3, 1, kS)) < 1e-6);
    TASK_CHECK(std::fabs(meshArea(*rr) - independentTileArea(mainRings(), 4, 1, kS)) < 1e-6);
    return 0;
}

static int case_boundary_corner_provenance(void) {
    Result r = buildMainWindow();
    TASK_CHECK(r.ok);

    // A pure tile corner that no contour edge passes through has no sources.
    const Tile* t11 = r.find(1, 1);
    const Tile* t10 = r.find(1, 0);
    int c1010a = t11->findVertex(corner(10, 10));
    int c1010b = t10->findVertex(corner(10, 10));
    TASK_CHECK(c1010a >= 0 && c1010b >= 0);
    TASK_CHECK(t11->vertices[c1010a].sources.empty());
    TASK_CHECK(t10->vertices[c1010b].sources.empty());
    TASK_CHECK(t11->vertices[c1010a].id == corner(10, 10));

    // A tile corner that coincides with an original contour vertex keeps both
    // incident edge sources (no corner-only assumption).
    const Tile* t31 = r.find(3, 1);
    int c4020 = t31->findVertex(corner(40, 20));
    TASK_CHECK(c4020 >= 0);
    TASK_CHECK(sourceListIs(t31->vertices[c4020], {{0, 8}, {0, 9}}));

    const Tile* t10b = r.find(1, 0);
    int c2010 = t10b->findVertex(corner(20, 10));
    TASK_CHECK(c2010 >= 0);
    TASK_CHECK(sourceListIs(t10b->vertices[c2010], {{0, 12}, {0, 13}}));

    // A non-corner contour contact on a grid line carries its single edge source
    // and a canonical rational identity.
    const Tile* t51 = r.find(5, 1);
    int ir = t51->findVertex(ratY20());
    TASK_CHECK(ir >= 0);
    TASK_CHECK(sourceListIs(t51->vertices[ir], {{0, 6}}));
    TASK_CHECK(std::fabs(t51->vertices[ir].x - 347.0 / 6.0) < 1e-12);
    TASK_CHECK(t51->vertices[ir].y == 20.0);
    return 0;
}

// ===========================================================================
// compatibility group
// ===========================================================================

static int case_compat_rational_identities(void) {
    TileConfig cfg;
    cfg.tileSize = kS;
    cfg.window = TileWindow{99999, 99999, 100001, 100001};
    Result r = buildTiles(Polygon{farRing()}, cfg);
    if (!r.ok) std::fprintf(stderr, "far build failed: %s\n", r.error.c_str());
    TASK_CHECK(r.ok);

    const Tile* ft = r.find(100000, 100000);
    const Tile* lt = r.find(99999, 100000);
    TASK_CHECK(ft != nullptr && lt != nullptr);

    int ia = ft->findVertex(farIdA());
    int ib = ft->findVertex(farIdB());
    TASK_CHECK(ia >= 0 && ib >= 0);
    const Vertex& va = ft->vertices[ia];
    const Vertex& vb = ft->vertices[ib];

    // Distinct canonical rational identities...
    TASK_CHECK(va.id == farIdA());
    TASK_CHECK(vb.id == farIdB());
    TASK_CHECK(va.id != vb.id);
    TASK_CHECK(va.id.x == makeRationalId(1000000, 1));
    TASK_CHECK(vb.id.x == makeRationalId(1000000, 1));
    // ...but their double evaluations land in the same floating neighborhood
    // (bit-identical here) — the library must not weld them with epsilon.
    TASK_CHECK(va.y == vb.y);
    TASK_CHECK(std::fabs(va.y - 1000000.999999) < 1e-9);

    // Provenance: RA lies on stored edge 1 (Q -> (18,1e6)), RB on edge 0.
    TASK_CHECK(vertexSourceIsOne(va, 0, 1));
    TASK_CHECK(vertexSourceIsOne(vb, 0, 0));

    // Exact independent reconstruction of both identities from the raw edges.
    RationalId recA = testCrossingY(farRing()[1], farRing()[2], 1000000);
    RationalId recB = testCrossingY(farRing()[0], farRing()[1], 1000000);
    TASK_CHECK(recA == farIdA().y);
    TASK_CHECK(recB == farIdB().y);
    TASK_CHECK(recA.toString() == "999983999982/999983");
    TASK_CHECK(recB.toString() == "1000004000002/1000003");

    // Exact ordering along the shared vertical edge is preserved even though
    // the doubles compare equal: RA is the lower contact, RB the upper.
    const BoundaryChain* fc = chainBySide(*ft, 0); // left side x=1000000, +y order
    TASK_CHECK(fc != nullptr);
    int posA = -1, posB = -1;
    for (std::size_t i = 0; i < fc->ids.size(); ++i) {
        if (fc->ids[i] == farIdA()) posA = static_cast<int>(i);
        if (fc->ids[i] == farIdB()) posB = static_cast<int>(i);
    }
    TASK_CHECK(posA >= 0 && posB >= 0 && posA < posB);

    // The neighbouring tile's right-side chain carries the same ordered ids.
    const BoundaryChain* lc = chainBySide(*lt, 1);
    TASK_CHECK(lc != nullptr);
    TASK_CHECK(lc->ids == fc->ids);

    // Two independent single-tile exports of the two sides agree too.
    Result sl = buildTile(Polygon{farRing()}, kS, 99999, 100000);
    Result sr = buildTile(Polygon{farRing()}, kS, 100000, 100000);
    TASK_CHECK(sl.ok && sr.ok);
    const BoundaryChain* slc = chainBySide(sl.tiles[0], 1);
    const BoundaryChain* src_ = chainBySide(sr.tiles[0], 0);
    TASK_CHECK(slc != nullptr && src_ != nullptr);
    TASK_CHECK(slc->ids == src_->ids);
    TASK_CHECK(src_->ids == fc->ids);
    return 0;
}

static int case_compat_invalid(void) {
    Polygon good = mainRings();

    TileConfig badSize0;
    badSize0.tileSize = 0;
    badSize0.window = kMainWindow;
    TASK_CHECK(expectBuildFailure(good, badSize0));

    TileConfig badSizeNeg;
    badSizeNeg.tileSize = -7;
    badSizeNeg.window = kMainWindow;
    TASK_CHECK(expectBuildFailure(good, badSizeNeg));

    TileConfig inverted;
    inverted.tileSize = kS;
    inverted.window = TileWindow{5, 5, 1, 1};
    TASK_CHECK(expectBuildFailure(good, inverted));

    TileConfig tooWide;
    tooWide.tileSize = kS;
    tooWide.window = TileWindow{0, 0, 1000000, 0};
    TASK_CHECK(expectBuildFailure(good, tooWide));

    TileConfig one;
    one.tileSize = kS;
    one.window = TileWindow{0, 0, 0, 0};

    // Zero-length degenerate edge (a repeated consecutive point that is not
    // the single allowed closing repeat).
    Polygon zeroEdge{Ring{{0, 0}, {10, 0}, {10, 10}, {10, 10}, {0, 10}}};
    TASK_CHECK(expectBuildFailure(zeroEdge, one));

    // Ring with too few vertices.
    Polygon tooFew{Ring{{0, 0}, {10, 0}}};
    TASK_CHECK(expectBuildFailure(tooFew, one));

    // Self-intersecting bowtie ring.
    Polygon bowtie{Ring{{0, 0}, {10, 10}, {10, 0}, {0, 10}}};
    TASK_CHECK(expectBuildFailure(bowtie, one));

    // Hole outside the outer ring.
    Polygon outsideHole{Ring{{0, 0}, {20, 0}, {20, 20}, {0, 20}},
                         Ring{{100, 100}, {110, 100}, {110, 110}, {100, 110}}};
    TASK_CHECK(expectBuildFailure(outsideHole, one));

    // The allowed closing repeat is accepted and yields the same area as the
    // unclosed form.
    Ring closedOuter = mainOuter();
    closedOuter.push_back(closedOuter.front());
    Polygon closedRings = mainRings();
    closedRings[0] = closedOuter;
    Result rc = buildTile(closedRings, kS, 0, 0);
    TASK_CHECK(rc.ok);
    Result rn = buildTile(good, kS, 0, 0);
    TASK_CHECK(rn.ok);
    TASK_CHECK(std::fabs(meshArea(rc.tiles[0]) - meshArea(rn.tiles[0])) < 1e-12);
    TASK_CHECK(rc.tiles[0].findVertex(corner(4, 10)) >= 0);

    // A finite window far from the geometry is valid and returns empty tiles.
    TileConfig farEmpty;
    farEmpty.tileSize = kS;
    farEmpty.window = TileWindow{500, 500, 501, 501};
    Result fe = buildTiles(good, farEmpty);
    TASK_CHECK(fe.ok);
    TASK_CHECK(fe.tiles.size() == 4);
    for (const Tile& t : fe.tiles) {
        TASK_CHECK(t.empty);
        TASK_CHECK(t.triangles.empty());
    }
    return 0;
}

static int case_compat_earcut_entry(void) {
    // The original single-face earcut entry and refine post-pass must keep
    // working on the integer fixture converted to double points.
    Polygon rings = mainRings();
    std::vector<std::vector<std::array<double, 2>>> poly;
    std::vector<std::array<double, 2>> coords;
    for (const Ring& ring : rings) {
        std::vector<std::array<double, 2>> rp;
        for (const IntPoint& p : ring) {
            rp.push_back({static_cast<double>(p.x), static_cast<double>(p.y)});
            coords.push_back(rp.back());
        }
        poly.push_back(std::move(rp));
    }
    std::vector<uint32_t> idx = mapbox::earcut<uint32_t>(poly);
    TASK_CHECK(!idx.empty());
    TASK_CHECK(idx.size() % 3 == 0);
    double area = 0.0;
    for (std::size_t i = 0; i + 2 < idx.size(); i += 3) {
        const auto& a = coords[idx[i]];
        const auto& b = coords[idx[i + 1]];
        const auto& c = coords[idx[i + 2]];
        area += std::fabs((b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])) * 0.5;
    }
    TASK_CHECK(std::fabs(area - 1260.0) < 1e-6);

    std::vector<uint32_t> before = idx;
    mapbox::refine(idx, coords);
    TASK_CHECK(idx.size() == before.size()); // refine keeps triangle count
    double area2 = 0.0;
    for (std::size_t i = 0; i + 2 < idx.size(); i += 3) {
        const auto& a = coords[idx[i]];
        const auto& b = coords[idx[i + 1]];
        const auto& c = coords[idx[i + 2]];
        area2 += std::fabs((b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])) * 0.5;
    }
    TASK_CHECK(std::fabs(area2 - 1260.0) < 1e-6);
    return 0;
}

// ---------------------------------------------------------------------------
// Registration consumed by task_review/driver.c (groups must be exactly the
// three harness groups; every case runs real TASK_CHECK assertions).
// ---------------------------------------------------------------------------

extern "C" const struct task_case task_cases[] = {
    {"normal", "main_window_area_and_components", case_normal_main},
    {"normal", "shared_chains_and_seams", case_normal_seams},
    {"normal", "window_matches_separate_exports", case_normal_single},
    {"boundary", "grid_line_ownership", case_boundary_grid_ownership},
    {"boundary", "cut_hole_becomes_notch", case_boundary_cut_hole},
    {"boundary", "tile_corner_provenance", case_boundary_corner_provenance},
    {"compatibility", "same_double_distinct_rational_ids", case_compat_rational_identities},
    {"compatibility", "invalid_inputs_fail_atomically", case_compat_invalid},
    {"compatibility", "original_earcut_and_refine_preserved", case_compat_earcut_entry},
};

extern "C" const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
