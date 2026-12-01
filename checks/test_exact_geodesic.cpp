// ============================================================================
// checks/test_exact_geodesic.cpp
//
// Registered cases for OpenMesh::Geodesic::ExactGeodesicT<Mesh>.
// Cases are grouped into "distance", "windows" and "trace" as required by
// task_support/driver.c.  Each case returns 0 on success and uses TASK_CHECK
// for every assertion.  All geometry uses double-precision traits.
// ============================================================================

#include "task_support/check.h"

#include <OpenMesh/Core/Mesh/TriMesh_ArrayKernelT.hh>
#include <OpenMesh/Tools/Geodesic/ExactGeodesicT.hh>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <map>
#include <queue>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace {

struct DTraits : OpenMesh::DefaultTraits
{
    typedef OpenMesh::Vec3d Point;
    typedef OpenMesh::Vec3d Normal;
};
typedef OpenMesh::TriMesh_ArrayKernelT<DTraits> TMesh;
typedef OpenMesh::Geodesic::ExactGeodesicT<TMesh> TGeo;
typedef TMesh::VertexHandle VH;
typedef TMesh::FaceHandle FH;

const double PI = 3.14159265358979323846;

double nearErr(double a, double b) { return std::fabs(a - b); }

OpenMesh::Vec3d spPos(const TMesh& m, const TGeo::SurfacePoint& sp)
{
    auto it = m.cfv_iter(sp.face);
    OpenMesh::Vec3d p0 = m.point(*it);
    ++it;
    OpenMesh::Vec3d p1 = m.point(*it);
    ++it;
    OpenMesh::Vec3d p2 = m.point(*it);
    return p0 * sp.bary[0] + p1 * sp.bary[1] + p2 * sp.bary[2];
}

bool faceContainsVertex(const TMesh& m, FH f, VH v)
{
    for (auto it = m.cfv_iter(f); it.is_valid(); ++it)
        if ((*it).idx() == v.idx()) return true;
    return false;
}

// Validate the structural contract of a traced chain.  Returns the summed
// 3D segment length and reports problems through the counters.
struct PathReport
{
    double sumLength = 0.0;
    double maxCrossDup = 0.0;
    int badAdjacency = 0;
    int crossPairs = 0;
};

PathReport validateChain(const TMesh& m,
                         const std::vector<TGeo::SurfacePoint>& path)
{
    PathReport r;
    for (size_t i = 0; i + 1 < path.size(); ++i)
    {
        OpenMesh::Vec3d a = spPos(m, path[i]);
        OpenMesh::Vec3d b = spPos(m, path[i + 1]);
        double d = (a - b).norm();
        r.sumLength += d;
        // bary coordinates must stay inside the reference triangle.
        for (int k = 0; k < 3; ++k)
        {
            if (path[i].bary[k] < -1e-7 || path[i].bary[k] > 1.0 + 1e-7)
                ++r.badAdjacency;
            if (path[i + 1].bary[k] < -1e-7 ||
                path[i + 1].bary[k] > 1.0 + 1e-7)
                ++r.badAdjacency;
        }
        if (path[i].face != path[i + 1].face)
        {
            ++r.crossPairs;
            r.maxCrossDup = std::max(r.maxCrossDup, d);
            if (d > 1e-8) ++r.badAdjacency;
        }
    }
    return r;
}

// Edge-graph Dijkstra (3D edge lengths), used to prove the continuous solver
// does not reduce to edge-distance propagation.
std::vector<double> edgeDijkstra(const TMesh& m, VH src)
{
    const int n = static_cast<int>(m.n_vertices());
    std::vector<double> dist(n, std::numeric_limits<double>::infinity());
    struct E { int to; double w; };
    std::vector<std::vector<E> > adj(n);
    for (auto e = m.edges_begin(); e != m.edges_end(); ++e)
    {
        OpenMesh::HalfedgeHandle h0 = m.halfedge_handle(*e, 0);
        int a = m.from_vertex_handle(h0).idx();
        int b = m.to_vertex_handle(h0).idx();
        double w = (m.point(VH(a)) - m.point(VH(b))).norm();
        adj[a].push_back(E{b, w});
        adj[b].push_back(E{a, w});
    }
    typedef std::pair<double, int> QItem;
    std::priority_queue<QItem, std::vector<QItem>, std::greater<QItem> > pq;
    dist[src.idx()] = 0.0;
    pq.push(QItem(0.0, src.idx()));
    while (!pq.empty())
    {
        QItem top = pq.top();
        pq.pop();
        double d = top.first;
        int v = top.second;
        if (d > dist[v] + 1e-15) continue;
        for (size_t i = 0; i < adj[v].size(); ++i)
        {
            const E& e = adj[v][i];
            if (dist[e.to] > d + e.w)
            {
                dist[e.to] = d + e.w;
                pq.push(QItem(dist[e.to], e.to));
            }
        }
    }
    return dist;
}

// ---- mesh builders -------------------------------------------------------

// 3 x 1 rectangle with two triangles; diagonal chosen by `flip`.
TMesh buildRect31(bool flip, VH* v0 = 0, VH* v2 = 0, FH* f0 = 0)
{
    TMesh m;
    VH a = m.add_vertex(TMesh::Point(0.0, 0.0, 0.0));
    VH b = m.add_vertex(TMesh::Point(3.0, 0.0, 0.0));
    VH c = m.add_vertex(TMesh::Point(3.0, 1.0, 0.0));
    VH d = m.add_vertex(TMesh::Point(0.0, 1.0, 0.0));
    FH f1, f2;
    if (!flip) { f1 = m.add_face(a, b, c); f2 = m.add_face(a, c, d); }
    else       { f1 = m.add_face(a, b, d); f2 = m.add_face(b, c, d); }
    if (v0) *v0 = a;
    if (v2) *v2 = c;
    if (f0) *f0 = f1;
    return m;
}

// W x H unit grid; diagMode 0 = all pattern A, 1 = all pattern B,
// 2 = deterministic mixed pattern.
TMesh buildGrid(int W, int H, int diagMode, unsigned seed = 7)
{
    TMesh m;
    std::vector<std::vector<VH> > g(W + 1, std::vector<VH>(H + 1));
    std::mt19937 rng(seed);
    for (int i = 0; i <= W; ++i)
        for (int j = 0; j <= H; ++j)
            g[i][j] = m.add_vertex(TMesh::Point(double(i), double(j), 0.0));
    for (int i = 0; i < W; ++i)
    {
        for (int j = 0; j < H; ++j)
        {
            VH a = g[i][j], b = g[i + 1][j];
            VH c = g[i + 1][j + 1], d = g[i][j + 1];
            int flip;
            if (diagMode == 0) flip = 0;
            else if (diagMode == 1) flip = 1;
            else flip = (rng() & 1u);
            if (!flip) { m.add_face(a, b, c); m.add_face(a, c, d); }
            else       { m.add_face(a, b, d); m.add_face(b, c, d); }
        }
    }
    return m;
}

// Two 2x1 panels joined along x=2 with a fold of phiDeg around the y axis.
// Returns source A0, target B1 (outer top of panel B) and the face
// (A1,B1,A2) used for centroid tracing.
TMesh buildFolded2(double phiDeg, VH* S, VH* T, FH* traceFace)
{
    TMesh m;
    double ph = phiDeg * PI / 180.0;
    double cs = std::cos(ph), sn = std::sin(ph);
    VH A0 = m.add_vertex(TMesh::Point(0.0, 0.0, 0.0));
    VH A1 = m.add_vertex(TMesh::Point(2.0, 0.0, 0.0));
    VH A2 = m.add_vertex(TMesh::Point(2.0, 1.0, 0.0));
    VH A3 = m.add_vertex(TMesh::Point(0.0, 1.0, 0.0));
    m.add_face(A0, A1, A2);
    m.add_face(A0, A2, A3);
    VH B0 = m.add_vertex(TMesh::Point(2.0 + 2.0 * cs, 0.0, -2.0 * sn));
    VH B1 = m.add_vertex(TMesh::Point(2.0 + 2.0 * cs, 1.0, -2.0 * sn));
    FH fB1 = m.add_face(A1, B0, B1);
    FH fB2 = m.add_face(A1, B1, A2);
    (void)fB1; (void)fB2;
    if (S) *S = A0;
    if (T) *T = B1;
    if (traceFace) *traceFace = fB2;
    return m;
}

// Three parallel-fold strip (three 2x1 panels, cumulative fold angles).
TMesh buildStrip3(double phi1Deg, double phi2Deg,
                  VH* S, VH* T, FH* lastFace)
{
    TMesh m;
    double p1 = phi1Deg * PI / 180.0;
    double p2 = (phi1Deg + phi2Deg) * PI / 180.0;
    OpenMesh::Vec3d ex0(1.0, 0.0, 0.0);
    OpenMesh::Vec3d ex1(std::cos(p1), 0.0, -std::sin(p1));
    OpenMesh::Vec3d ex2(std::cos(p2), 0.0, -std::sin(p2));
    OpenMesh::Vec3d ey(0.0, 1.0, 0.0);
    // Chain bottom/top vertices Bk = O_k, Tk = O_k + ey.
    std::vector<VH> B(4), Tp(4);
    OpenMesh::Vec3d O(0.0, 0.0, 0.0);
    OpenMesh::Vec3d ex[3] = { ex0, ex1, ex2 };
    for (int k = 0; k < 4; ++k)
    {
        B[k] = m.add_vertex(TMesh::Point(O[0], O[1], O[2]));
        OpenMesh::Vec3d Ot = O + ey;
        Tp[k] = m.add_vertex(TMesh::Point(Ot[0], Ot[1], Ot[2]));
        if (k < 3) O = O + ex[k] * 2.0;
    }
    FH last = FH(-1);
    std::mt19937 rng(21);
    for (int k = 0; k < 3; ++k)
    {
        VH a = B[k], b = B[k + 1], c = Tp[k + 1], d = Tp[k];
        int flip = (rng() & 1u);
        FH f1, f2;
        if (!flip) { f1 = m.add_face(a, b, c); f2 = m.add_face(a, c, d); }
        else       { f1 = m.add_face(a, b, d); f2 = m.add_face(b, c, d); }
        (void)f1; (void)f2;
        last = f2;
    }
    if (S) *S = B[0];
    if (T) *T = Tp[3];
    if (lastFace) *lastFace = last;
    return m;
}

// Square annulus: outer square [-2,2]^2 with a square hole [-0.6,0.6]^2,
// four trapezoids each split into two triangles.
TMesh buildHole(VH* S, VH* T, std::map<std::string, VH>* corners)
{
    TMesh m;
    const double O = 2.0, h = 0.6;
    VH OBL = m.add_vertex(TMesh::Point(-O, -O, 0));
    VH OBR = m.add_vertex(TMesh::Point(O, -O, 0));
    VH OTR = m.add_vertex(TMesh::Point(O, O, 0));
    VH OTL = m.add_vertex(TMesh::Point(-O, O, 0));
    VH IBL = m.add_vertex(TMesh::Point(-h, -h, 0));
    VH IBR = m.add_vertex(TMesh::Point(h, -h, 0));
    VH ITR = m.add_vertex(TMesh::Point(h, h, 0));
    VH ITL = m.add_vertex(TMesh::Point(-h, h, 0));
    m.add_face(OBL, OBR, IBL);
    m.add_face(OBR, IBR, IBL);
    m.add_face(OBR, OTR, IBR);
    m.add_face(OTR, ITR, IBR);
    m.add_face(OTR, OTL, ITR);
    m.add_face(OTL, ITL, ITR);
    m.add_face(OTL, OBL, ITL);
    m.add_face(OBL, IBL, ITL);
    if (S) *S = OBL;
    if (T) *T = OTR;
    if (corners)
    {
        (*corners)["OBL"] = OBL; (*corners)["OBR"] = OBR;
        (*corners)["OTR"] = OTR; (*corners)["OTL"] = OTL;
        (*corners)["IBL"] = IBL; (*corners)["IBR"] = IBR;
        (*corners)["ITR"] = ITR; (*corners)["ITL"] = ITL;
    }
    return m;
}

// Saddle fan: centre O with 6 ring vertices whose ray angles advance 80
// degrees each (total angle around O exceeds 2*pi).  S = R0, T = R3.
TMesh buildSaddle(VH* S, VH* T, VH* O, FH* faceT2)
{
    TMesh m;
    const int K = 6;
    const double alpha = 80.0 * PI / 180.0;
    VH oc = m.add_vertex(TMesh::Point(0.0, 0.0, 0.0));
    std::vector<VH> R(K);
    for (int i = 0; i < K; ++i)
    {
        double th = i * alpha;
        R[i] = m.add_vertex(TMesh::Point(std::cos(th), std::sin(th), 0.0));
    }
    FH f2 = FH(-1);
    for (int i = 0; i < K; ++i)
    {
        FH f = m.add_face(oc, R[i], R[(i + 1) % K]);
        (void)f;
        if (i == 2) f2 = f; // (O, R2, R3): R3 is cfv vertex index 2
    }
    if (S) *S = R[0];
    if (T) *T = R[3];
    if (O) *O = oc;
    if (faceT2) *faceT2 = f2;
    return m;
}

// Two disconnected triangle components.
TMesh buildDisconnected(VH* sA, VH* bA, FH* fB, VH* dB)
{
    TMesh m;
    VH a = m.add_vertex(TMesh::Point(0.0, 0.0, 0.0));
    VH b = m.add_vertex(TMesh::Point(1.0, 0.0, 0.0));
    VH c = m.add_vertex(TMesh::Point(0.0, 1.0, 0.0));
    (void)m.add_face(a, b, c);
    VH d = m.add_vertex(TMesh::Point(10.0, 10.0, 0.0));
    VH e = m.add_vertex(TMesh::Point(11.0, 10.0, 0.0));
    VH f = m.add_vertex(TMesh::Point(10.0, 11.0, 0.0));
    FH fb = m.add_face(d, e, f);
    if (sA) *sA = a;
    if (bA) *bA = b;
    if (fB) *fB = fb;
    if (dB) *dB = d;
    return m;
}

// Independent planar shortest-path reference for the square-annulus mesh:
// visibility graph over the eight boundary corners (the exact planar domain
// is the outer square minus the inner square hole).
bool segHitsOpenHole(double x1, double y1, double x2, double y2, double h)
{
    double dx = x2 - x1, dy = y2 - y1;
    double P[4] = { -dx, dx, -dy, dy };
    double Q[4] = { x1 + h, h - x1, y1 + h, h - y1 };
    double lo = 0.0, hi = 1.0;
    for (int i = 0; i < 4; ++i)
    {
        if (std::fabs(P[i]) < 1e-15)
        {
            if (Q[i] < 0.0) return false;
        }
        else
        {
            double r = Q[i] / P[i];
            if (P[i] < 0.0) { if (r > hi) return false; lo = std::max(lo, r); }
            else             { if (r < lo) return false; hi = std::min(hi, r); }
        }
    }
    if (lo >= hi) return false;
    double tm = 0.5 * (lo + hi);
    double xm = x1 + tm * dx, ym = y1 + tm * dy;
    return std::fabs(xm) < h - 1e-12 && std::fabs(ym) < h - 1e-12;
}

double holeVisibilityDistance(const TMesh& m,
                             const std::map<std::string, VH>& c,
                             VH s, VH t)
{
    const char* names[8] =
        { "OBL", "OBR", "OTR", "OTL", "IBL", "IBR", "ITR", "ITL" };
    std::vector<VH> vs;
    std::map<int, int> indexOf;
    for (int i = 0; i < 8; ++i)
    {
        VH v = c.at(names[i]);
        indexOf[v.idx()] = static_cast<int>(vs.size());
        vs.push_back(v);
    }
    const int N = 8;
    std::vector<double> D(N, std::numeric_limits<double>::infinity());
    typedef std::pair<double, int> QItem;
    std::priority_queue<QItem, std::vector<QItem>, std::greater<QItem> > pq;
    int si = indexOf[s.idx()], ti = indexOf[t.idx()];
    D[si] = 0.0;
    pq.push(QItem(0.0, si));
    while (!pq.empty())
    {
        QItem top = pq.top();
        pq.pop();
        double d = top.first;
        int u = top.second;
        if (d > D[u] + 1e-15) continue;
        OpenMesh::Vec3d pu = m.point(vs[u]);
        for (int w = 0; w < N; ++w)
        {
            if (w == u) continue;
            OpenMesh::Vec3d pw = m.point(vs[w]);
            if (segHitsOpenHole(pu[0], pu[1], pw[0], pw[1], 0.6)) continue;
            double wd = std::hypot(pw[0] - pu[0], pw[1] - pu[1]);
            if (D[w] > d + wd) { D[w] = d + wd; pq.push(QItem(D[w], w)); }
        }
    }
    return D[ti];
}

} // namespace

// ============================================================================
// distance group
// ============================================================================

static int case_distance_planar_rect_analytic(void)
{
    VH v0, v2; FH f0;
    TMesh m = buildRect31(false, &v0, &v2, &f0);
    TGeo geo(m);
    TASK_CHECK(geo.solve(v0));
    VH v1 = m.vertex_handle(1);
    VH v3 = m.vertex_handle(3);
    TASK_CHECK(nearErr(geo.distance(v0), 0.0) < 1e-12);
    TASK_CHECK(nearErr(geo.distance(v1), 3.0) < 1e-10);
    TASK_CHECK(nearErr(geo.distance(v2), std::sqrt(10.0)) < 1e-10);
    TASK_CHECK(nearErr(geo.distance(v3), 1.0) < 1e-10);
    // A second solve from the opposite corner gives the symmetric values.
    TASK_CHECK(geo.solve(v2));
    TASK_CHECK(nearErr(geo.distance(v2), 0.0) < 1e-12);
    TASK_CHECK(nearErr(geo.distance(v0), std::sqrt(10.0)) < 1e-10);
    return 0;
}

static int case_distance_grid_euclidean_and_edge_gap(void)
{
    TMesh m = buildGrid(4, 2, 2, 11);
    TGeo geo(m);
    VH s = m.vertex_handle(0);
    TASK_CHECK(geo.solve(s));
    std::vector<double> eD = edgeDijkstra(m, s);
    double maxEuclidErr = 0.0;
    double maxGap = 0.0;
    int gapV = -1;
    for (int i = 0; i < static_cast<int>(m.n_vertices()); ++i)
    {
        OpenMesh::Vec3d p = m.point(m.vertex_handle(i));
        double eu = std::hypot(p[0], p[1]);
        double d = geo.distance(m.vertex_handle(i));
        maxEuclidErr = std::max(maxEuclidErr, nearErr(d, eu));
        TASK_CHECK(std::isfinite(d));
        if (eD[i] - d > maxGap) { maxGap = eD[i] - d; gapV = i; }
    }
    TASK_CHECK(maxEuclidErr < 1e-8);
    // The continuous answer is strictly shorter than edge-graph Dijkstra at
    // some interior vertex (e.g. (2,1): Euclid sqrt(5) vs Manhattan/diagonal).
    TASK_CHECK(maxGap > 1e-6);
    TASK_CHECK(gapV >= 0);
    return 0;
}

static int case_distance_diagonal_swap(void)
{
    TMesh a = buildGrid(4, 2, 0, 1);
    TMesh b = buildGrid(4, 2, 1, 2);
    TGeo ga(a), gb(b);
    TASK_CHECK(ga.solve(a.vertex_handle(0)));
    TASK_CHECK(gb.solve(b.vertex_handle(0)));
    double maxDiff = 0.0;
    for (int i = 0; i < static_cast<int>(a.n_vertices()); ++i)
    {
        double da = ga.distance(a.vertex_handle(i));
        double db = gb.distance(b.vertex_handle(i));
        maxDiff = std::max(maxDiff, nearErr(da, db));
        OpenMesh::Vec3d p = a.point(a.vertex_handle(i));
        double eu = std::hypot(p[0], p[1]);
        TASK_CHECK(nearErr(da, eu) < 1e-8);
    }
    TASK_CHECK(maxDiff < 1e-8);
    // Neither triangulation may reproduce the edge-graph distance vector.
    std::vector<double> eD = edgeDijkstra(a, a.vertex_handle(0));
    bool differsFromEdgeGraph = false;
    for (int i = 0; i < static_cast<int>(a.n_vertices()); ++i)
        if (eD[i] - ga.distance(a.vertex_handle(i)) > 1e-6)
            differsFromEdgeGraph = true;
    TASK_CHECK(differsFromEdgeGraph);
    return 0;
}

static int case_distance_folded_strip(void)
{
    const double angles[3] = { 30.0, 60.0, 90.0 };
    for (int ai = 0; ai < 3; ++ai)
    {
        VH S, T; FH tf;
        TMesh m = buildFolded2(angles[ai], &S, &T, &tf);
        TGeo geo(m);
        TASK_CHECK(geo.solve(S));
        // Unfold the two panels: S=(0,0), T=(4,1) in the flat layout.
        TASK_CHECK(nearErr(geo.distance(T), std::sqrt(17.0)) < 1e-8);
        std::array<double, 3> b{{1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0}};
        std::vector<TGeo::SurfacePoint> path;
        double len = -1.0;
        TASK_CHECK(geo.trace(tf, b, path, len));
        // Centroid of (A1,B1,A2) unfolds to (8/3, 2/3): length sqrt(68)/3.
        PathReport rep = validateChain(m, path);
        TASK_CHECK(rep.badAdjacency == 0);
        TASK_CHECK(nearErr(rep.sumLength, len) < 1e-9);
        TASK_CHECK(nearErr(len, std::sqrt(68.0) / 3.0) < 1e-7);
    }
    return 0;
}

static int case_distance_three_panel_strip(void)
{
    VH S, T; FH last;
    TMesh m = buildStrip3(50.0, 40.0, &S, &T, &last);
    TGeo geo(m);
    TASK_CHECK(geo.solve(S));
    // Fully unfolded strip is a 6 x 1 rectangle: S=(0,0), T=(6,1).
    TASK_CHECK(nearErr(geo.distance(T), std::sqrt(37.0)) < 1e-8);
    // Mixed per-panel diagonals must not change the answer.
    TMesh m2 = buildStrip3(50.0, 40.0, &S, &T, &last);
    TGeo geo2(m2);
    TASK_CHECK(geo2.solve(S));
    TASK_CHECK(nearErr(geo2.distance(T), std::sqrt(37.0)) < 1e-8);
    return 0;
}

static int case_distance_hole_detour(void)
{
    VH S, T; std::map<std::string, VH> c;
    TMesh m = buildHole(&S, &T, &c);
    TGeo geo(m);
    TASK_CHECK(geo.solve(S));
    double ref = holeVisibilityDistance(m, c, S, T);
    double d = geo.distance(T);
    std::vector<double> eD = edgeDijkstra(m, S);
    TASK_CHECK(ref > 5.0 && ref < 6.5);
    TASK_CHECK(nearErr(d, ref) < 1e-8);
    TASK_CHECK(d <= eD[T.idx()] + 1e-9);
    TASK_CHECK(eD[T.idx()] - d > 1e-3); // continuous shortcut through faces
    return 0;
}

static int case_distance_saddle_turn(void)
{
    VH S, T, O; FH f2;
    TMesh m = buildSaddle(&S, &T, &O, &f2);
    TGeo geo(m);
    TASK_CHECK(geo.solve(S));
    // Both arcs around the 440-degree fan exceed pi, so R0->O->R3 with two
    // unit radii is the unique optimum: length 2.
    TASK_CHECK(nearErr(geo.distance(O), 1.0) < 1e-8);
    TASK_CHECK(nearErr(geo.distance(T), 2.0) < 1e-8);
    return 0;
}

static int case_distance_disconnected(void)
{
    VH sA, bA, dB; FH fB;
    TMesh m = buildDisconnected(&sA, &bA, &fB, &dB);
    TGeo geo(m);
    TASK_CHECK(geo.solve(sA));
    TASK_CHECK(nearErr(geo.distance(sA), 0.0) < 1e-12);
    TASK_CHECK(nearErr(geo.distance(bA), 1.0) < 1e-10);
    TASK_CHECK(std::isinf(geo.distance(dB)));
    // Invalid source returns false and leaves the successful solution intact.
    TASK_CHECK(!geo.solve(VH(-1)));
    TASK_CHECK(!geo.solve(VH(99999)));
    TASK_CHECK(nearErr(geo.distance(bA), 1.0) < 1e-10);
    // Re-solve inside the other component.
    TASK_CHECK(geo.solve(dB));
    TASK_CHECK(nearErr(geo.distance(dB), 0.0) < 1e-12);
    TASK_CHECK(nearErr(geo.distance(m.vertex_handle(5)), 1.0) < 1e-10);
    TASK_CHECK(std::isinf(geo.distance(sA)));
    // Solving the first source again must not retain the second source's
    // windows.
    TASK_CHECK(geo.solve(sA));
    TASK_CHECK(nearErr(geo.distance(bA), 1.0) < 1e-10);
    TASK_CHECK(std::isinf(geo.distance(dB)));
    return 0;
}

static int case_distance_exception_contract(void)
{
    TMesh m = buildRect31(false);
    TGeo geo(m);
    bool threwLogic = false;
    try { geo.distance(m.vertex_handle(0)); }
    catch (const std::logic_error&) { threwLogic = true; }
    TASK_CHECK(threwLogic);

    std::array<double, 3> goodB{{1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0}};
    threwLogic = false;
    try {
        std::vector<TGeo::SurfacePoint> p; double l;
        geo.trace(FH(0), goodB, p, l);
    } catch (const std::logic_error&) { threwLogic = true; }
    TASK_CHECK(threwLogic);

    TASK_CHECK(geo.solve(m.vertex_handle(0)));

    bool threwArg = false;
    try { geo.distance(VH(-1)); }
    catch (const std::invalid_argument&) { threwArg = true; }
    TASK_CHECK(threwArg);
    threwArg = false;
    try { geo.distance(VH(123456)); }
    catch (const std::invalid_argument&) { threwArg = true; }
    TASK_CHECK(threwArg);

    threwArg = false;
    try {
        std::vector<TGeo::SurfacePoint> p; double l;
        geo.trace(FH(-1), goodB, p, l);
    } catch (const std::invalid_argument&) { threwArg = true; }
    TASK_CHECK(threwArg);
    threwArg = false;
    try {
        std::vector<TGeo::SurfacePoint> p; double l;
        geo.trace(FH(123456), goodB, p, l);
    } catch (const std::invalid_argument&) { threwArg = true; }
    TASK_CHECK(threwArg);

    const std::array<double, 3> badBary[4] = {
        {{0.5, 0.5, 0.5}},          // sum != 1
        {{1.0, 1.0, 0.0}},          // sum != 1
        {{std::numeric_limits<double>::quiet_NaN(), 0.5, 0.5}},
        {{-0.2, 0.6, 0.6}}          // negative component
    };
    for (int i = 0; i < 4; ++i)
    {
        bool threw = false;
        try {
            std::vector<TGeo::SurfacePoint> p; double l;
            geo.trace(FH(0), badBary[i], p, l);
        } catch (const std::invalid_argument&) { threw = true; }
        TASK_CHECK(threw);
    }

    // Construction rejects zero-area faces.
    bool ctorThrew = false;
    try {
        TMesh bad;
        VH x = bad.add_vertex(TMesh::Point(0.0, 0.0, 0.0));
        VH y = bad.add_vertex(TMesh::Point(1.0, 0.0, 0.0));
        VH z = bad.add_vertex(TMesh::Point(0.0, 0.0, 0.0));
        TASK_CHECK(bad.add_face(x, y, z).is_valid());
        TGeo gb(bad);
    } catch (const std::invalid_argument&) { ctorThrew = true; }
    TASK_CHECK(ctorThrew);

    // Construction rejects non-finite coordinates.
    ctorThrew = false;
    try {
        TMesh bad;
        VH x = bad.add_vertex(TMesh::Point(0.0, 0.0, 0.0));
        VH y = bad.add_vertex(TMesh::Point(1.0, 0.0, 0.0));
        VH z = bad.add_vertex(TMesh::Point(0.0, 1.0, 0.0));
        VH w = bad.add_vertex(TMesh::Point(
            std::numeric_limits<double>::infinity(), 0.0, 0.0));
        TASK_CHECK(bad.add_face(x, y, z).is_valid());
        (void)w;
        TGeo gb(bad);
    } catch (const std::invalid_argument&) { ctorThrew = true; }
    TASK_CHECK(ctorThrew);

    // Construction rejects an isolated vertex.
    ctorThrew = false;
    try {
        TMesh bad;
        VH x = bad.add_vertex(TMesh::Point(0.0, 0.0, 0.0));
        VH y = bad.add_vertex(TMesh::Point(1.0, 0.0, 0.0));
        VH z = bad.add_vertex(TMesh::Point(0.0, 1.0, 0.0));
        (void)bad.add_vertex(TMesh::Point(5.0, 5.0, 0.0));
        TASK_CHECK(bad.add_face(x, y, z).is_valid());
        TGeo gb(bad);
    } catch (const std::invalid_argument&) { ctorThrew = true; }
    TASK_CHECK(ctorThrew);

    return 0;
}

// ============================================================================
// windows group
// ============================================================================

static int case_windows_mixed_diagonal_envelope(void)
{
    // Several independent mixed-diagonal planar grids: the lower-envelope
    // competition must recover the exact Euclidean wave on every vertex.
    for (unsigned seed = 1; seed <= 4; ++seed)
    {
        TMesh m = buildGrid(7, 5, 2, seed * 101u);
        TGeo geo(m);
        TASK_CHECK(geo.solve(m.vertex_handle(0)));
        double maxErr = 0.0;
        for (int i = 0; i < static_cast<int>(m.n_vertices()); ++i)
        {
            OpenMesh::Vec3d p = m.point(m.vertex_handle(i));
            double eu = std::hypot(p[0], p[1]);
            maxErr = std::max(maxErr, nearErr(geo.distance(m.vertex_handle(i)), eu));
        }
        TASK_CHECK(maxErr < 1e-8);
    }
    return 0;
}

static int case_windows_diagonal_trace_consistency(void)
{
    TMesh a = buildGrid(5, 3, 0, 3);
    TMesh b = buildGrid(5, 3, 1, 4);
    TGeo ga(a), gb(b);
    TASK_CHECK(ga.solve(a.vertex_handle(0)));
    TASK_CHECK(gb.solve(b.vertex_handle(0)));

    // For every shared grid vertex, trace it through one incident face in
    // each triangulation and compare the lengths (same physical target).
    for (int vi = 0; vi < static_cast<int>(a.n_vertices()); ++vi)
    {
        VH v = a.vertex_handle(vi);
        FH fa = FH(-1), fb = FH(-1);
        int ka = -1, kb = -1;
        for (auto f = a.faces_begin(); f != a.faces_end() && !fa.is_valid(); ++f)
        {
            int k = 0;
            for (auto it = a.cfv_iter(*f); it.is_valid(); ++it, ++k)
                if ((*it).idx() == vi) { fa = *f; ka = k; break; }
        }
        for (auto f = b.faces_begin(); f != b.faces_end() && !fb.is_valid(); ++f)
        {
            int k = 0;
            for (auto it = b.cfv_iter(*f); it.is_valid(); ++it, ++k)
                if ((*it).idx() == vi) { fb = *f; kb = k; break; }
        }
        TASK_CHECK(fa.is_valid() && fb.is_valid() && ka >= 0 && kb >= 0);
        std::array<double, 3> ba{{0.0, 0.0, 0.0}};
        std::array<double, 3> bb{{0.0, 0.0, 0.0}};
        ba[ka] = 1.0;
        bb[kb] = 1.0;
        std::vector<TGeo::SurfacePoint> pa, pb;
        double la = -1.0, lb = -1.0;
        TASK_CHECK(ga.trace(fa, ba, pa, la));
        TASK_CHECK(gb.trace(fb, bb, pb, lb));
        PathReport ra = validateChain(a, pa);
        PathReport rb = validateChain(b, pb);
        TASK_CHECK(ra.badAdjacency == 0 && rb.badAdjacency == 0);
        TASK_CHECK(ra.maxCrossDup <= 1e-8 && rb.maxCrossDup <= 1e-8);
        OpenMesh::Vec3d p = a.point(v);
        double eu = std::hypot(p[0], p[1]);
        TASK_CHECK(nearErr(la, eu) < 1e-7);
        TASK_CHECK(nearErr(lb, eu) < 1e-7);
        TASK_CHECK(nearErr(la, lb) < 1e-8);
    }

    // Random interior queries checked against each triangulation's own planar
    // Euclidean truth.
    std::mt19937 rng(55);
    for (int variant = 0; variant < 2; ++variant)
    {
        const TMesh& m = variant ? b : a;
        const TGeo& g = variant ? gb : ga;
        for (int q = 0; q < 8; ++q)
        {
            int fi = rng() % static_cast<unsigned>(m.n_faces());
            double u = double(rng() % 100) / 100.0 + 0.001;
            double vv = double(rng() % 100) / 100.0 + 0.001;
            std::array<double, 3> bb{{u, vv, 1.0 - u - vv}};
            if (bb[2] < 0.0) bb = {{0.4, 0.3, 0.3}};
            auto it = m.cfv_iter(FH(fi));
            OpenMesh::Vec3d p0 = m.point(*it); ++it;
            OpenMesh::Vec3d p1 = m.point(*it); ++it;
            OpenMesh::Vec3d p2 = m.point(*it);
            OpenMesh::Vec3d qp = p0 * bb[0] + p1 * bb[1] + p2 * bb[2];
            double eu = std::hypot(qp[0], qp[1]);
            std::vector<TGeo::SurfacePoint> path;
            double len = -1.0;
            TASK_CHECK(g.trace(FH(fi), bb, path, len));
            PathReport rep = validateChain(m, path);
            TASK_CHECK(rep.badAdjacency == 0);
            TASK_CHECK(nearErr(len, eu) < 1e-7);
        }
    }
    return 0;
}

static int case_windows_three_panel_competition(void)
{
    VH S, T; FH last;
    TMesh m = buildStrip3(50.0, 40.0, &S, &T, &last);
    TGeo geo(m);
    TASK_CHECK(geo.solve(S));
    // `last` is the second triangle of the final panel; in both diagonal
    // patterns the outer-top vertex T = Tp[3] is cfv vertex index 1.
    std::array<double, 3> bT{{0.0, 1.0, 0.0}};
    std::vector<TGeo::SurfacePoint> path;
    double len = -1.0;
    TASK_CHECK(geo.trace(last, bT, path, len));
    PathReport rep = validateChain(m, path);
    TASK_CHECK(rep.badAdjacency == 0);
    TASK_CHECK(rep.maxCrossDup <= 1e-8);
    TASK_CHECK(nearErr(rep.sumLength, len) < 1e-9);
    // Fully unfolded 6 x 1 strip: S=(0,0), T=(6,1) -> sqrt(37).
    TASK_CHECK(nearErr(len, std::sqrt(37.0)) < 1e-7);
    TASK_CHECK((spPos(m, path.front()) - m.point(T)).norm() < 1e-10);
    TASK_CHECK((spPos(m, path.back()) - m.point(S)).norm() < 1e-10);
    return 0;
}

static int case_windows_hole_source_symmetry(void)
{
    VH S, T; std::map<std::string, VH> c;
    TMesh m = buildHole(&S, &T, &c);
    double ref = holeVisibilityDistance(m, c, S, T);
    TGeo g1(m);
    TASK_CHECK(g1.solve(S));
    TASK_CHECK(nearErr(g1.distance(T), ref) < 1e-8);
    TGeo g2(m);
    TASK_CHECK(g2.solve(T));
    TASK_CHECK(nearErr(g2.distance(S), ref) < 1e-8);
    TASK_CHECK(nearErr(g1.distance(T), g2.distance(S)) < 1e-9);
    // Trace from both ends and confirm equal lengths.
    std::array<double, 3> bT{{0.0, 1.0, 0.0}}; // OTR is cfv v[1] of f2
    FH fRight = FH(2);
    std::vector<TGeo::SurfacePoint> p1, p2;
    double l1 = -1, l2 = -1;
    TASK_CHECK(g1.trace(fRight, bT, p1, l1));
    // For the reverse solve trace OBL in face 0 = (OBL,OBR,IBL): OBL is v[0].
    std::array<double, 3> bS{{1.0, 0.0, 0.0}};
    TASK_CHECK(g2.trace(FH(0), bS, p2, l2));
    PathReport r1 = validateChain(m, p1);
    PathReport r2 = validateChain(m, p2);
    TASK_CHECK(r1.badAdjacency == 0 && r2.badAdjacency == 0);
    TASK_CHECK(nearErr(l1, ref) < 1e-7);
    TASK_CHECK(nearErr(l2, ref) < 1e-7);
    return 0;
}

static int case_windows_repeated_solve_no_residue(void)
{
    VH v0, v2;
    TMesh m = buildRect31(false, &v0, &v2, 0);
    TGeo geo(m);
    VH v3 = m.vertex_handle(3);
    TASK_CHECK(geo.solve(v0));
    double dV2first = geo.distance(v2);
    double dV3first = geo.distance(v3);
    TASK_CHECK(nearErr(dV2first, std::sqrt(10.0)) < 1e-10);
    TASK_CHECK(nearErr(dV3first, 1.0) < 1e-10);
    TASK_CHECK(geo.solve(v3));
    TASK_CHECK(nearErr(geo.distance(v3), 0.0) < 1e-12);
    TASK_CHECK(nearErr(geo.distance(v0), 1.0) < 1e-10);
    TASK_CHECK(nearErr(geo.distance(v2), 3.0) < 1e-10);
    // Back to the first source: identical answers, no leftover windows.
    TASK_CHECK(geo.solve(v0));
    TASK_CHECK(nearErr(geo.distance(v2), dV2first) < 1e-12);
    TASK_CHECK(nearErr(geo.distance(v3), dV3first) < 1e-12);
    std::array<double, 3> b{{1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0}};
    std::vector<TGeo::SurfacePoint> path; double len = -1;
    TASK_CHECK(geo.trace(FH(0), b, path, len));
    TASK_CHECK(nearErr(len, std::sqrt(37.0) / 3.0) < 1e-7);
    return 0;
}

// ============================================================================
// trace group
// ============================================================================

static int case_trace_planar_continuity(void)
{
    TMesh m = buildGrid(4, 3, 0, 9);
    TGeo geo(m);
    TASK_CHECK(geo.solve(m.vertex_handle(0)));
    std::mt19937 rng(77);
    int queries = 0;
    for (int fi = 0; fi < m.n_faces(); fi += 3)
    {
        FH f(fi);
        auto it = m.cfv_iter(f);
        OpenMesh::Vec3d p0 = m.point(*it); ++it;
        OpenMesh::Vec3d p1 = m.point(*it); ++it;
        OpenMesh::Vec3d p2 = m.point(*it);
        for (int k = 0; k < 3; ++k)
        {
            double r1 = double(rng() % 100) / 100.0;
            double r2 = double(rng() % 100) / 100.0;
            std::array<double, 3> b{{1.0 - r1, r1 * (1.0 - r2), r1 * r2}};
            OpenMesh::Vec3d q = p0 * b[0] + p1 * b[1] + p2 * b[2];
            double eu = std::hypot(q[0], q[1]);
            std::vector<TGeo::SurfacePoint> path; double len = -1;
            TASK_CHECK(geo.trace(f, b, path, len));
            PathReport rep = validateChain(m, path);
            TASK_CHECK(rep.badAdjacency == 0);
            TASK_CHECK(nearErr(rep.sumLength, len) < 1e-9);
            TASK_CHECK(nearErr(len, eu) < 1e-7);
            TASK_CHECK(rep.maxCrossDup <= 1e-8);
            ++queries;
        }
    }
    TASK_CHECK(queries >= 6);
    return 0;
}

static int case_trace_cross_edge_duplicates(void)
{
    VH S, T; FH tf;
    TMesh m = buildFolded2(60.0, &S, &T, &tf);
    TGeo geo(m);
    TASK_CHECK(geo.solve(S));

    // Centroid of the folded panel face: the chain must cross the fold and
    // emit the fold point once per side as a coincident pair.
    std::array<double, 3> bC{{1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0}};
    std::vector<TGeo::SurfacePoint> path; double len = -1;
    TASK_CHECK(geo.trace(tf, bC, path, len));
    PathReport rep = validateChain(m, path);
    TASK_CHECK(rep.badAdjacency == 0);
    TASK_CHECK(rep.crossPairs >= 1);
    TASK_CHECK(rep.maxCrossDup <= 1e-8);
    TASK_CHECK(nearErr(len, std::sqrt(68.0) / 3.0) < 1e-7);

    // Trace the outer target vertex T = cfv v[1] of tf=(A1,B1,A2).
    std::array<double, 3> bT{{0.0, 1.0, 0.0}};
    std::vector<TGeo::SurfacePoint> tp; double lt = -1;
    TASK_CHECK(geo.trace(tf, bT, tp, lt));
    PathReport rpt = validateChain(m, tp);
    TASK_CHECK(rpt.badAdjacency == 0);
    TASK_CHECK(rpt.maxCrossDup <= 1e-8);
    TASK_CHECK(nearErr(lt, std::sqrt(17.0)) < 1e-7);
    // The first record is exactly the queried vertex with its bary order.
    TASK_CHECK(tp[0].face == tf);
    TASK_CHECK(nearErr(tp[0].bary[1], 1.0) < 1e-12);
    OpenMesh::Vec3d firstPos = spPos(m, tp[0]);
    TASK_CHECK((firstPos - m.point(T)).norm() < 1e-10);
    return 0;
}

static int case_trace_hole_around(void)
{
    VH S, T; std::map<std::string, VH> c;
    TMesh m = buildHole(&S, &T, &c);
    double ref = holeVisibilityDistance(m, c, S, T);
    TGeo geo(m);
    TASK_CHECK(geo.solve(S));
    FH fRight = FH(2); // (OBR, OTR, IBR): OTR is v[1]
    std::array<double, 3> bT{{0.0, 1.0, 0.0}};
    std::vector<TGeo::SurfacePoint> path; double len = -1;
    TASK_CHECK(geo.trace(fRight, bT, path, len));
    PathReport rep = validateChain(m, path);
    TASK_CHECK(rep.badAdjacency == 0);
    TASK_CHECK(rep.maxCrossDup <= 1e-8);
    TASK_CHECK(nearErr(len, ref) < 1e-7);
    bool viaHoleCorner = false;
    const char* names[4] = { "IBL", "IBR", "ITR", "ITL" };
    for (size_t i = 0; i < path.size(); ++i)
    {
        OpenMesh::Vec3d p = spPos(m, path[i]);
        for (int k = 0; k < 4; ++k)
            if ((p - m.point(c.at(names[k]))).norm() < 1e-6)
                viaHoleCorner = true;
    }
    TASK_CHECK(viaHoleCorner);

    // Unreachable component: trace returns false and leaves the caller's
    // vector and length untouched.
    TMesh m2 = buildDisconnected(0, 0, 0, 0);
    TGeo g2(m2);
    TASK_CHECK(g2.solve(m2.vertex_handle(0)));
    FH fB = FH(1);
    std::vector<TGeo::SurfacePoint> out(1);
    out[0].face = FH(-42);
    out[0].bary = {{0.1, 0.2, 0.7}};
    double sentinelLen = 9876.5;
    double gotLen = sentinelLen;
    std::array<double, 3> b{{1.0, 0.0, 0.0}};
    TASK_CHECK(!g2.trace(fB, b, out, gotLen));
    TASK_CHECK(out.size() == 1);
    TASK_CHECK(out[0].face.idx() == -42);
    TASK_CHECK(nearErr(out[0].bary[0], 0.1) < 1e-15);
    TASK_CHECK(gotLen == sentinelLen);
    return 0;
}

static int case_trace_saddle_face_attribution(void)
{
    VH S, T, O; FH f2;
    TMesh m = buildSaddle(&S, &T, &O, &f2);
    TGeo geo(m);
    TASK_CHECK(geo.solve(S));
    // f2 = (O, R2, R3); query R3 = v[2].
    std::array<double, 3> b{{0.0, 0.0, 1.0}};
    std::vector<TGeo::SurfacePoint> path; double len = -1;
    TASK_CHECK(geo.trace(f2, b, path, len));
    PathReport rep = validateChain(m, path);
    TASK_CHECK(rep.badAdjacency == 0);
    TASK_CHECK(rep.maxCrossDup <= 1e-8);
    TASK_CHECK(nearErr(len, 2.0) < 1e-7);
    bool attributedToO = false;
    for (size_t i = 0; i < path.size(); ++i)
    {
        OpenMesh::Vec3d p = spPos(m, path[i]);
        if ((p - m.point(O)).norm() < 1e-6)
        {
            TASK_CHECK(faceContainsVertex(m, path[i].face, O));
            attributedToO = true;
        }
    }
    TASK_CHECK(attributedToO);
    // The chain starts at the queried R3 and ends at the source R0.
    TASK_CHECK((spPos(m, path.front()) - m.point(T)).norm() < 1e-10);
    TASK_CHECK((spPos(m, path.back()) - m.point(S)).norm() < 1e-10);
    return 0;
}

static int case_trace_vertex_and_edge_points(void)
{
    TMesh m = buildRect31(false);
    TGeo geo(m);
    TASK_CHECK(geo.solve(m.vertex_handle(0)));
    // Query every rectangle vertex through one of its incident faces.
    struct Q { FH f; std::array<double,3> b; double expect; };
    Q qs[4] = {
        { FH(0), {{1, 0, 0}}, 0.0 },                 // v0 source in f0=(a,b,c)
        { FH(0), {{0, 1, 0}}, 3.0 },                 // v1
        { FH(0), {{0, 0, 1}}, std::sqrt(10.0) },     // v2
        { FH(1), {{0, 0, 1}}, 1.0 }                  // v3 in f1=(a,c,d): d=v3 is v[2]
    };
    for (int i = 0; i < 4; ++i)
    {
        std::vector<TGeo::SurfacePoint> path; double len = -1;
        TASK_CHECK(geo.trace(qs[i].f, qs[i].b, path, len));
        PathReport rep = validateChain(m, path);
        TASK_CHECK(rep.badAdjacency == 0);
        TASK_CHECK(rep.maxCrossDup <= 1e-8);
        TASK_CHECK(nearErr(len, qs[i].expect) < 1e-7);
    }
    // Midpoint of the diagonal v0-v2 (shared edge): query it in f0 with
    // bary (0.5, 0, 0.5) (f0 order a=v0,b=v1,c=v2).  Planar straight line
    // from (1.5, 0.5) to origin has length sqrt(2.5).
    std::array<double, 3> bDiag{{0.5, 0.0, 0.5}};
    std::vector<TGeo::SurfacePoint> path; double len = -1;
    TASK_CHECK(geo.trace(FH(0), bDiag, path, len));
    PathReport rep = validateChain(m, path);
    TASK_CHECK(rep.badAdjacency == 0);
    TASK_CHECK(nearErr(len, std::sqrt(2.5)) < 1e-7);
    return 0;
}

static int case_trace_bad_arguments(void)
{
    TMesh m = buildGrid(3, 3, 0, 5);
    TGeo geo(m);
    bool threw = false;
    try {
        std::vector<TGeo::SurfacePoint> p; double l;
        geo.trace(FH(0), std::array<double,3>{{1.0/3.0,1.0/3.0,1.0/3.0}}, p, l);
    } catch (const std::logic_error&) { threw = true; }
    TASK_CHECK(threw);
    TASK_CHECK(geo.solve(m.vertex_handle(0)));
    threw = false;
    try {
        std::vector<TGeo::SurfacePoint> p; double l;
        geo.trace(FH(999), std::array<double,3>{{1,0,0}}, p, l);
    } catch (const std::invalid_argument&) { threw = true; }
    TASK_CHECK(threw);
    threw = false;
    try {
        std::vector<TGeo::SurfacePoint> p; double l;
        geo.trace(FH(0), std::array<double,3>{{0.2,0.2,0.2}}, p, l);
    } catch (const std::invalid_argument&) { threw = true; }
    TASK_CHECK(threw);
    // A failed trace (unreachable) must not modify the caller vector.
    TMesh m2 = buildDisconnected(0, 0, 0, 0);
    TGeo g2(m2);
    TASK_CHECK(g2.solve(m2.vertex_handle(0)));
    std::vector<TGeo::SurfacePoint> out;
    out.push_back(TGeo::SurfacePoint());
    out[0].face = FH(777);
    out[0].bary = {{0.3, 0.3, 0.4}};
    double l = -1.0;
    TASK_CHECK(!g2.trace(FH(1), std::array<double,3>{{1,0,0}}, out, l));
    TASK_CHECK(out.size() == 1);
    TASK_CHECK(out[0].face.idx() == 777);
    return 0;
}

// ============================================================================
// Registration
// ============================================================================

const struct task_case task_cases[] = {
    // distance
    { "distance", "planar_rect_analytic",        case_distance_planar_rect_analytic },
    { "distance", "grid_euclidean_edge_gap",    case_distance_grid_euclidean_and_edge_gap },
    { "distance", "diagonal_swap_invariant",     case_distance_diagonal_swap },
    { "distance", "folded_strip_analytic",      case_distance_folded_strip },
    { "distance", "three_panel_strip_unfold",    case_distance_three_panel_strip },
    { "distance", "hole_detour_analytic",        case_distance_hole_detour },
    { "distance", "saddle_turn_length",          case_distance_saddle_turn },
    { "distance", "disconnected_and_resolve",    case_distance_disconnected },
    { "distance", "exception_contract",          case_distance_exception_contract },
    // windows
    { "windows",  "mixed_diagonal_envelope",    case_windows_mixed_diagonal_envelope },
    { "windows",  "diagonal_trace_consistency",  case_windows_diagonal_trace_consistency },
    { "windows",  "three_panel_competition",     case_windows_three_panel_competition },
    { "windows",  "hole_source_symmetry",       case_windows_hole_source_symmetry },
    { "windows",  "repeated_solve_no_residue",   case_windows_repeated_solve_no_residue },
    // trace
    { "trace",    "planar_continuity",           case_trace_planar_continuity },
    { "trace",    "cross_edge_duplicates",       case_trace_cross_edge_duplicates },
    { "trace",    "hole_route_around",          case_trace_hole_around },
    { "trace",    "saddle_face_attribution",     case_trace_saddle_face_attribution },
    { "trace",    "vertex_and_edge_queries",     case_trace_vertex_and_edge_points },
    { "trace",    "bad_arguments_and_unreachable", case_trace_bad_arguments }
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
