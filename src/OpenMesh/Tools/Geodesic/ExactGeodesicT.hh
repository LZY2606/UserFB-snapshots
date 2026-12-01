/*===========================================================================*\
 *
 *   OpenMesh - Exact continuous geodesic distances on triangle meshes
 *
 *   This header-only tool implements an exact polyhedral shortest-path
 *   (MMP / window propagation) algorithm.  Distance functions on edges are
 *   represented as continuous intervals of unfolded "root" candidates and
 *   competing candidates are merged into a lower envelope.  Paths may cross
 *   triangle interiors; the result is independent of the diagonal choice of
 *   the triangulation.
 *
 *   The solver only reads the mesh at construction time and keeps a private
 *   double-precision snapshot of positions, triangles and original handle
 *   indices.  The mesh is never modified and may be moved or destroyed after
 *   construction.
 *
\*===========================================================================*/

#ifndef OPENMESH_TOOLS_GEODESIC_EXACTGEODESICT_HH
#define OPENMESH_TOOLS_GEODESIC_EXACTGEODESICT_HH

#include <OpenMesh/Core/Mesh/TriMesh_ArrayKernelT.hh>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <queue>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace OpenMesh {
namespace Geodesic {
namespace exact_geodesic_detail {

struct Vec3
{
    double x, y, z;
    Vec3() : x(0.0), y(0.0), z(0.0) {}
    Vec3(double x_, double y_, double z_) : x(x_), y(y_), z(z_) {}
};

inline Vec3 operator+(const Vec3& a, const Vec3& b)
{ return Vec3(a.x + b.x, a.y + b.y, a.z + b.z); }

inline Vec3 operator-(const Vec3& a, const Vec3& b)
{ return Vec3(a.x - b.x, a.y - b.y, a.z - b.z); }

inline Vec3 operator*(const Vec3& a, double s)
{ return Vec3(a.x * s, a.y * s, a.z * s); }

inline double dot(const Vec3& a, const Vec3& b)
{ return a.x * b.x + a.y * b.y + a.z * b.z; }

inline double norm2(const Vec3& a)
{ return dot(a, a); }

inline double norm(const Vec3& a)
{ return std::sqrt(norm2(a)); }

inline double distance3(const Vec3& a, const Vec3& b)
{ return norm(a - b); }

inline double clampd(double x, double lo, double hi)
{ return x < lo ? lo : (x > hi ? hi : x); }

inline bool finite3(const Vec3& v)
{ return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

/// Distance value of a window function f(s) = d0 + |(s,0) - (rx,ry)|.
inline double windowValue(double s, double d0, double rx, double ry)
{
    const double dx = s - rx;
    return d0 + std::sqrt(dx * dx + ry * ry);
}

/// Minimum of a window function over its interval [lo, hi].
inline double windowMinimum(double lo, double hi, double d0, double rx, double ry)
{
    const double s = clampd(rx, lo, hi);
    return windowValue(s, d0, rx, ry);
}

struct Vec2
{
    double x, y;
    Vec2() : x(0.0), y(0.0) {}
    Vec2(double x_, double y_) : x(x_), y(y_) {}
};

/// Intersection of the line through p1,p2 with the line through p3,p4.
inline bool lineIntersection(const Vec2& p1, const Vec2& p2,
                             const Vec2& p3, const Vec2& p4, Vec2& out)
{
    const double den = (p1.x - p2.x) * (p3.y - p4.y)
                     - (p1.y - p2.y) * (p3.x - p4.x);
    if (std::fabs(den) < 1e-15) return false;
    const double t = ((p1.x - p3.x) * (p3.y - p4.y)
                    - (p1.y - p3.y) * (p3.x - p4.x)) / den;
    out.x = p1.x + t * (p2.x - p1.x);
    out.y = p1.y + t * (p2.y - p1.y);
    return true;
}

} // namespace exact_geodesic_detail


/**
 * @brief Exact continuous geodesic shortest paths on a triangle mesh.
 *
 * The class is instantiated with an OpenMesh triangle mesh type, e.g.
 * @code
 *   typedef OpenMesh::TriMesh_ArrayKernelT<OpenMesh::DefaultTraits> Mesh;
 *   OpenMesh::Geodesic::ExactGeodesicT<Mesh> geo(mesh);
 *   geo.solve(mesh.vertex_handle(0));
 *   double d = geo.distance(mesh.vertex_handle(3));
 * @endcode
 *
 * Geometry is evaluated in double precision from a private snapshot, so the
 * original mesh may be released or moved after construction.
 */
template <class Mesh>
class ExactGeodesicT
{
    typedef exact_geodesic_detail::Vec3 Vec3;
    typedef exact_geodesic_detail::Vec2 Vec2;

public:
    typedef typename Mesh::FaceHandle   FaceHandle;
    typedef typename Mesh::VertexHandle VertexHandle;

    /// One point of a reconstructed geodesic, attributed to a face.
    struct SurfacePoint
    {
        FaceHandle face;
        std::array<double, 3> bary{{0.0, 0.0, 0.0}};
    };

    /// Construct the solver and snapshot the mesh.  Unsupported input
    /// (non-finite coordinates, zero-area faces, isolated vertices,
    /// non-manifold edges/vertices, non-triangular faces) throws
    /// std::invalid_argument with an explanatory message.
    explicit ExactGeodesicT(const Mesh& mesh)
        : solved_(false)
    {
        buildSnapshot(mesh);
    }

    /// Re-solve for a live source vertex.  Returns false for an invalid source
    /// handle; in that case any previous successful solution stays intact.
    bool solve(VertexHandle source)
    {
        if (!source.is_valid() || source.idx() < 0 ||
            source.idx() >= static_cast<int>(P_.size()))
        {
            return false;
        }

        SolveData st;
        if (!runSolve(st, source.idx()))
            return false;

        state_.reset(new SolveData(std::move(st)));
        solved_ = true;
        return true;
    }

    /// Global shortest distance to a vertex of the current source.
    /// Vertices in disconnected components yield +infinity.
    /// Throws std::logic_error before the first successful solve and
    /// std::invalid_argument for an illegal handle.
    double distance(VertexHandle v) const
    {
        if (!v.is_valid() || v.idx() < 0 ||
            v.idx() >= static_cast<int>(P_.size()))
        {
            throw std::invalid_argument(
                "ExactGeodesicT::distance: invalid vertex handle");
        }
        if (!solved_ || !state_)
            throw std::logic_error(
                "ExactGeodesicT::distance: no successful solve yet");
        return state_->finalDist[v.idx()];
    }

    /**
     * @brief Trace the shortest path from an arbitrary point of a face back
     *        to the solved source.
     *
     * @param f    face handle (barycentric order follows cfv_iter of the
     *             construction snapshot)
     * @param bary barycentric coordinates in the cfv_iter vertex order
     * @param out  receives the path from target to source; cross-edge points
     *             are emitted twice (once per adjacent face)
     * @param length receives the sum of the in-face segment lengths
     * @return false when the target component is unreachable (out is left
     *         untouched); throws std::invalid_argument for bad handles/bary
     *         and std::logic_error before the first solve.
     */
    bool trace(FaceHandle f,
               const std::array<double, 3>& bary,
               std::vector<SurfacePoint>& out,
               double& length) const
    {
        if (!f.is_valid() || f.idx() < 0 ||
            f.idx() >= static_cast<int>(F_.size()))
        {
            throw std::invalid_argument(
                "ExactGeodesicT::trace: invalid face handle");
        }
        double sum = 0.0;
        if (!validBary(bary, sum))
        {
            throw std::invalid_argument(
                "ExactGeodesicT::trace: invalid barycentric coordinates");
        }
        if (!solved_ || !state_)
            throw std::logic_error(
                "ExactGeodesicT::trace: no successful solve yet");

        const int fid = f.idx();
        const SolveData& st = *state_;

        if (!st.reached[fid])
            return false;

        // Query point in 3D, using the caller's barycentric order.
        std::array<double, 3> w = normalizeBary(bary, sum);
        const FaceSnap& fsn = F_[fid];
        const Vec3 q = P_[fsn.v[0]] * w[0]
                     + P_[fsn.v[1]] * w[1]
                     + P_[fsn.v[2]] * w[2];

        struct Candidate
        {
            int kind;          // 0 = edge window link, 1 = direct face vertex
            int h;
            int wid;
            double s;
            int vtx;
            double value;
        };
        std::vector<Candidate> candidates;

        // Routes whose first segment from Q ends at one of this face's own
        // vertices (the geodesic may leave the query face through a corner,
        // including the case where the source itself is a face vertex).
        for (int k = 0; k < 3; ++k)
        {
            const int V = fsn.v[k];
            const double dv = st.finalDist[V];
            if (!std::isfinite(dv)) continue;
            const double value =
                exact_geodesic_detail::distance3(q, P_[V]) + dv;
            candidates.push_back(Candidate{1, -1, -1, 0.0, V, value});
        }

        for (int k = 0; k < 3; ++k)
        {
            const int hOwn = fsn.he[k];
            const int hs[2] = { hOwn, H_[hOwn].opp };
            for (int side = 0; side < 2; ++side)
            {
                const int h = hs[side];
                if (h < 0) continue;
                const HESnap& hh = H_[h];
                const double L = E_[hh.edge].len;
                const Vec3 A = P_[hh.from];
                const Vec3 B = P_[hh.to];
                const Vec3 u = (B - A) * (1.0 / L);
                const double qx = exact_geodesic_detail::dot(q - A, u);
                const Vec3 qperp = (q - A) - u * qx;
                const double qmag = exact_geodesic_detail::norm(qperp);
                // The HE frame keeps its owner face on the +y side.  The
                // query face is either the owner or the neighbour across e.
                const double qy = (hh.face == fid) ? qmag : -qmag;

                for (const Cell& c : st.env[h])
                {
                    const Window& wn = st.win[c.wid];
                    double sBest = c.lo;
                    double hBest = std::numeric_limits<double>::infinity();

                    // Analytic reflection candidate plus endpoint checks and
                    // a convex ternary polish for full numerical safety.
                    const double rxA = wn.rx, ryA = wn.ry;
                    const double candidatesS[3] = {
                        c.lo, c.hi,
                        minimizeSumCandidate(c.lo, c.hi, rxA, ryA, qx, qy)
                    };
                    for (double s0 : candidatesS)
                    {
                        s0 = exact_geodesic_detail::clampd(s0, c.lo, c.hi);
                        const double hv = routeObjective(s0, wn, qx, qy);
                        if (hv < hBest) { hBest = hv; sBest = s0; }
                    }
                    double a = c.lo, b = c.hi;
                    for (int it = 0; it < 70; ++it)
                    {
                        const double m1 = a + (b - a) / 3.0;
                        const double m2 = b - (b - a) / 3.0;
                        if (routeObjective(m1, wn, qx, qy) <=
                            routeObjective(m2, wn, qx, qy))
                            b = m2;
                        else
                            a = m1;
                    }
                    const double sm = 0.5 * (a + b);
                    const double hm = routeObjective(sm, wn, qx, qy);
                    if (hm < hBest) { hBest = hm; sBest = sm; }

                    candidates.push_back(
                        Candidate{0, h, c.wid, sBest, -1, hBest});
                }
            }
        }

        std::sort(candidates.begin(), candidates.end(),
                  [](const Candidate& a, const Candidate& b)
                  { return a.value < b.value; });

        for (const Candidate& cand : candidates)
        {
            std::vector<SurfacePoint> path;
            double total = 0.0;
            bool ok = false;
            if (cand.kind == 1)
                ok = buildVertexPath(st, fid, bary, q, cand.vtx,
                                     path, total);
            else
                ok = buildPath(st, fid, bary, q, cand.h, cand.wid, cand.s,
                                path, total);
            if (ok)
            {
                out.swap(path);
                length = total;
                return true;
            }
        }

        // Reached face but no reconstructable link: report unreachable rather
        // than emitting a fabricated straight line.
        return false;
    }

    /// Number of window records of the last solve (diagnostics).
    std::size_t debugWindowCount() const
    {
        return state_ ? state_->win.size() : 0u;
    }

private:
    //----------------------------------------------------------------------
    // Snapshot types
    //----------------------------------------------------------------------
    struct FaceSnap
    {
        int v[3];     // vertex handle indices in cfv_iter order
        int he[3];    // directed HE ids: v[k] -> v[(k+1)%3]
        int edge[3];  // undirected edge ids of those directed pairs
    };

    struct EdgeSnap
    {
        int a, b;          // canonical endpoint handle indices (a < b)
        double len;
        int he[2];         // HE with direction a->b / b->a (-1 if absent)
        int occurrences;   // number of face-edge incidences
    };

    struct HESnap
    {
        int edge;
        int from, to;      // directed endpoints (handle indices)
        int face;          // owner face index (original FaceHandle idx)
        int opp;           // opposite directed HE (-1 on boundary)
    };

    //----------------------------------------------------------------------
    // Per-solve state
    //----------------------------------------------------------------------
    struct Window
    {
        int he = -1;
        double lo = 0.0, hi = 0.0;  // interval along HE arclength
        double d0 = 0.0;             // source->root prefix length
        int root = -1;               // root vertex handle index
        double rx = 0.0, ry = 0.0;   // root image in HE frame
        int parent = -1;             // parent window id (-1 for a seed)
        int kind = 0;                // 0 source seed, 1 vertex seed
        bool propagated = false;
    };

    struct Cell
    {
        int wid = -1;
        double lo = 0.0, hi = 0.0;
    };

    struct HEvt
    {
        double key;
        int wid;
    };
    struct HCmp
    {
        bool operator()(const HEvt& a, const HEvt& b) const
        { return a.key > b.key; }
    };

    struct VEvt
    {
        double d;
        int v;
        int wid;
        double s;
    };
    struct VCmp
    {
        bool operator()(const VEvt& a, const VEvt& b) const
        { return a.d > b.d; }
    };

    struct VLink
    {
        int wid = -1;
        double s = 0.0;
    };

    struct SolveData
    {
        std::vector<Window> win;
        std::vector<std::vector<Cell> > env;
        std::priority_queue<HEvt, std::vector<HEvt>, HCmp> hpq;
        std::priority_queue<VEvt, std::vector<VEvt>, VCmp> vpq;
        std::vector<double> vbest;
        std::vector<double> vseed;
        std::vector<VLink> vlink;
        std::vector<unsigned char> reached;
        std::vector<double> finalDist;
        int source = -1;
    };

    static constexpr double INF = std::numeric_limits<double>::infinity();
    static constexpr double SNAP_EPS = 1e-9;

    std::vector<exact_geodesic_detail::Vec3> P_;
    std::vector<FaceSnap> F_;
    std::vector<EdgeSnap> E_;
    std::vector<HESnap> H_;
    std::vector<std::vector<int> > vFaces_;
    std::vector<unsigned char> vBoundary_;  // vertex on a boundary edge
    std::vector<double> vAngle_;           // sum of incident face angles
    std::unique_ptr<SolveData> state_;
    bool solved_;

    //----------------------------------------------------------------------
    // Input snapshot + validation
    //----------------------------------------------------------------------
    void buildSnapshot(const Mesh& mesh)
    {
        const int nv = static_cast<int>(mesh.n_vertices());
        const int nf = static_cast<int>(mesh.n_faces());
        if (nv <= 0 || nf <= 0)
            throw std::invalid_argument(
                "ExactGeodesicT: mesh has no vertices or faces");

        P_.assign(nv, exact_geodesic_detail::Vec3());
        vFaces_.assign(nv, std::vector<int>());

        for (int i = 0; i < nv; ++i)
        {
            const VertexHandle vh(i);
            const typename Mesh::Point& p = mesh.point(vh);
            P_[i] = exact_geodesic_detail::Vec3(
                static_cast<double>(p[0]),
                static_cast<double>(p[1]),
                static_cast<double>(p[2]));
            if (!exact_geodesic_detail::finite3(P_[i]))
                throw std::invalid_argument(
                    "ExactGeodesicT: non-finite vertex coordinate at index "
                    + std::to_string(i));
        }

        F_.assign(nf, FaceSnap());
        E_.clear();
        H_.clear();
        std::unordered_map<unsigned long long, int> edgeMap;
        edgeMap.reserve(static_cast<size_t>(3 * nf + 1));

        for (int fi = 0; fi < nf; ++fi)
        {
            const FaceHandle fh(fi);
            int vv[3];
            int cnt = 0;
            auto it = mesh.cfv_iter(fh);
            for (; it.is_valid() && cnt < 4; ++it)
            {
                vv[cnt++] = (*it).idx();
            }
            if (cnt != 3)
                throw std::invalid_argument(
                    "ExactGeodesicT: only triangle meshes are supported "
                    "(face " + std::to_string(fi) + " has "
                    + std::to_string(cnt) + " vertices)");
            if (vv[0] < 0 || vv[0] >= nv || vv[1] < 0 || vv[1] >= nv ||
                vv[2] < 0 || vv[2] >= nv)
                throw std::invalid_argument(
                    "ExactGeodesicT: face " + std::to_string(fi)
                    + " references an unknown vertex");
            if (vv[0] == vv[1] || vv[1] == vv[2] || vv[2] == vv[0])
                throw std::invalid_argument(
                    "ExactGeodesicT: face " + std::to_string(fi)
                    + " has repeated vertices (degenerate)");

            const exact_geodesic_detail::Vec3 e1 = P_[vv[1]] - P_[vv[0]];
            const exact_geodesic_detail::Vec3 e2 = P_[vv[2]] - P_[vv[0]];
            const exact_geodesic_detail::Vec3 cr =
                exact_geodesic_detail::Vec3(
                    e1.y * e2.z - e1.z * e2.y,
                    e1.z * e2.x - e1.x * e2.z,
                    e1.x * e2.y - e1.y * e2.x);
            const double area2 = exact_geodesic_detail::norm2(cr);
            if (!(area2 > 0.0) || !std::isfinite(area2))
                throw std::invalid_argument(
                    "ExactGeodesicT: zero-area or degenerate face at index "
                    + std::to_string(fi));

            FaceSnap& fs = F_[fi];
            fs.v[0] = vv[0]; fs.v[1] = vv[1]; fs.v[2] = vv[2];
            for (int j = 0; j < 3; ++j)
                vFaces_[vv[j]].push_back(fi);

            for (int k = 0; k < 3; ++k)
            {
                const int from = vv[k];
                const int to = vv[(k + 1) % 3];
                const int lo = std::min(from, to);
                const int hi = std::max(from, to);
                const unsigned long long key =
                    (static_cast<unsigned long long>(
                        static_cast<unsigned int>(lo)) << 32)
                    | static_cast<unsigned int>(hi);

                int eid;
                std::unordered_map<unsigned long long, int>::iterator em =
                    edgeMap.find(key);
                if (em == edgeMap.end())
                {
                    EdgeSnap es;
                    es.a = lo; es.b = hi;
                    es.len = exact_geodesic_detail::distance3(P_[lo], P_[hi]);
                    es.he[0] = es.he[1] = -1;
                    es.occurrences = 0;
                    eid = static_cast<int>(E_.size());
                    edgeMap.insert(std::make_pair(key, eid));
                    E_.push_back(es);
                }
                else
                {
                    eid = em->second;
                }

                EdgeSnap& es = E_[eid];
                ++es.occurrences;
                if (es.occurrences > 2)
                    throw std::invalid_argument(
                        "ExactGeodesicT: non-manifold edge between vertices "
                        + std::to_string(lo) + " and " + std::to_string(hi));

                const int hid = static_cast<int>(H_.size());
                HESnap he;
                he.edge = eid;
                he.from = from;
                he.to = to;
                he.face = fi;
                he.opp = -1;
                H_.push_back(he);

                fs.he[k] = hid;
                fs.edge[k] = eid;

                if (from == es.a && to == es.b)
                {
                    if (es.he[0] >= 0)
                        throw std::invalid_argument(
                            "ExactGeodesicT: inconsistently oriented / "
                            "non-manifold edge " + std::to_string(eid));
                    es.he[0] = hid;
                }
                else
                {
                    if (es.he[1] >= 0)
                        throw std::invalid_argument(
                            "ExactGeodesicT: inconsistently oriented / "
                            "non-manifold edge " + std::to_string(eid));
                    es.he[1] = hid;
                }
            }
        }

        // Pair opposite directed halfedges and validate edge topology.
        for (int eid = 0; eid < static_cast<int>(E_.size()); ++eid)
        {
            EdgeSnap& es = E_[eid];
            if (es.occurrences == 2)
            {
                if (es.he[0] < 0 || es.he[1] < 0)
                    throw std::invalid_argument(
                        "ExactGeodesicT: edge " + std::to_string(eid)
                        + " is shared by two faces with the same winding "
                          "(mesh is not consistently oriented)");
                H_[es.he[0]].opp = es.he[1];
                H_[es.he[1]].opp = es.he[0];
            }
            else if (es.occurrences == 1)
            {
                // boundary edge: exactly one directed occurrence
                if (es.he[0] < 0 && es.he[1] < 0)
                    throw std::invalid_argument(
                        "ExactGeodesicT: internal snapshot error on edge "
                        + std::to_string(eid));
            }
            else
            {
                throw std::invalid_argument(
                    "ExactGeodesicT: edge " + std::to_string(eid)
                    + " has an unsupported incidence count");
            }
        }

        // Boundary flags and intrinsic angle sums for turn-source decisions.
        vBoundary_.assign(nv, 0);
        vAngle_.assign(nv, 0.0);
        for (int eid = 0; eid < static_cast<int>(E_.size()); ++eid)
        {
            if (E_[eid].occurrences == 1)
            {
                vBoundary_[E_[eid].a] = 1;
                vBoundary_[E_[eid].b] = 1;
            }
        }
        for (int v = 0; v < nv; ++v)
        {
            double angleSum = 0.0;
            for (int fi : vFaces_[v])
            {
                const FaceSnap& fs = F_[fi];
                int j = 0;
                while (j < 3 && fs.v[j] != v) ++j;
                if (j >= 3) continue;
                const int u = fs.v[(j + 1) % 3];
                const int w = fs.v[(j + 2) % 3];
                const Vec3 eu = P_[u] - P_[v];
                const Vec3 ew = P_[w] - P_[v];
                const double lu = exact_geodesic_detail::norm(eu);
                const double lw = exact_geodesic_detail::norm(ew);
                if (lu > 0.0 && lw > 0.0)
                {
                    double cs = exact_geodesic_detail::dot(eu, ew) / (lu * lw);
                    cs = exact_geodesic_detail::clampd(cs, -1.0, 1.0);
                    angleSum += std::acos(cs);
                }
            }
            vAngle_[v] = angleSum;
        }

        // Every vertex must belong to a face (isolated points unsupported)
        // and its incident faces must form a single manifold fan.
        for (int v = 0; v < nv; ++v)
        {
            const std::vector<int>& fids = vFaces_[v];
            if (fids.empty())
                throw std::invalid_argument(
                    "ExactGeodesicT: isolated vertex at index "
                    + std::to_string(v) + " is not supported");
            validateVertexFan(v, fids);
        }
    }

    /// Whether a vertex may act as a new path-turn source: every boundary
    /// vertex (holes / outer boundary corners) and interior saddle vertices
    /// with positive curvature deficit (total angle > 2*pi).  Convex or
    /// flat interior vertices are carried by the wave propagation itself.
    bool isTurnSource(int v) const
    {
        if (v < 0 || v >= static_cast<int>(vBoundary_.size())) return false;
        if (vBoundary_[v]) return true;
        const double twoPi = 6.28318530717958647692;
        return vAngle_[v] > twoPi + 1e-9;
    }

    /// Check that the faces around a vertex form one link cycle (interior
    /// vertex) or one link path (boundary vertex).
    void validateVertexFan(int v, const std::vector<int>& fids) const
    {
        // Link graph: for every incident face, the edge opposite v joins the
        // two other vertices.
        std::unordered_map<int, std::vector<int> > link;
        link.reserve(fids.size() * 2 + 1);
        for (int fi : fids)
        {
            const FaceSnap& fs = F_[fi];
            int j = 0;
            while (j < 3 && fs.v[j] != v) ++j;
            if (j >= 3)
                throw std::invalid_argument(
                    "ExactGeodesicT: vertex-face inconsistency at "
                    + std::to_string(v));
            const int u = fs.v[(j + 1) % 3];
            const int w = fs.v[(j + 2) % 3];
            link[u].push_back(w);
            link[w].push_back(u);
        }

        int nodes = 0, degOne = 0;
        for (const auto& kv : link)
        {
            ++nodes;
            const size_t d = kv.second.size();
            // A link neighbour can appear twice only if the same opposite
            // edge is reused; manifold topology forbids that at a vertex.
            if (d > 2)
                throw std::invalid_argument(
                    "ExactGeodesicT: non-manifold vertex at index "
                    + std::to_string(v) + " (link degree "
                    + std::to_string(d) + ")");
            if (d == 1) ++degOne;
        }

        const size_t k = fids.size();
        const bool interior = (degOne == 0 && nodes == static_cast<int>(k));
        const bool boundary =
            (degOne == 2 && nodes == static_cast<int>(k) + 1);
        if (!interior && !boundary)
            throw std::invalid_argument(
                "ExactGeodesicT: non-manifold or complex vertex at index "
                + std::to_string(v) + " (faces=" + std::to_string(k)
                + ", link nodes=" + std::to_string(nodes)
                + ", degree-one nodes=" + std::to_string(degOne) + ")");

        // Connectedness of the link.
        int start = link.begin()->first;
        std::unordered_map<int, int> seen;
        std::vector<int> stack;
        stack.push_back(start);
        seen[start] = 1;
        int visited = 0;
        while (!stack.empty())
        {
            const int x = stack.back();
            stack.pop_back();
            ++visited;
            for (int y : link[x])
                if (!seen.count(y)) { seen[y] = 1; stack.push_back(y); }
        }
        if (visited != nodes)
            throw std::invalid_argument(
                "ExactGeodesicT: non-manifold vertex at index "
                + std::to_string(v) + " (incident fans are disconnected)");
    }

    static bool validBary(const std::array<double, 3>& b, double& sum)
    {
        for (int i = 0; i < 3; ++i)
            if (!std::isfinite(b[i])) return false;
        sum = b[0] + b[1] + b[2];
        if (std::fabs(sum - 1.0) > 1e-9) return false;
        for (int i = 0; i < 3; ++i)
            if (b[i] < -1e-9 || b[i] > 1.0 + 1e-9) return false;
        return true;
    }

    static std::array<double, 3> normalizeBary(
        const std::array<double, 3>& b, double sum)
    {
        std::array<double, 3> w;
        for (int i = 0; i < 3; ++i)
            w[i] = exact_geodesic_detail::clampd(b[i], 0.0, 1.0);
        const double s = w[0] + w[1] + w[2];
        if (s > 0.0)
            for (int i = 0; i < 3; ++i) w[i] /= s;
        else
            w = {{1.0, 0.0, 0.0}};
        (void)sum;
        return w;
    }

    /// Barycentric coordinates of a 3D point assumed to lie in face fi.
    std::array<double, 3> baryInFace(int fi,
                                     const exact_geodesic_detail::Vec3& x) const
    {
        const FaceSnap& fs = F_[fi];
        const exact_geodesic_detail::Vec3 A = P_[fs.v[0]];
        const exact_geodesic_detail::Vec3 B = P_[fs.v[1]];
        const exact_geodesic_detail::Vec3 C = P_[fs.v[2]];
        const exact_geodesic_detail::Vec3 v0 = B - A;
        const exact_geodesic_detail::Vec3 v1 = C - A;
        const exact_geodesic_detail::Vec3 v2 = x - A;
        const double d00 = exact_geodesic_detail::dot(v0, v0);
        const double d01 = exact_geodesic_detail::dot(v0, v1);
        const double d11 = exact_geodesic_detail::dot(v1, v1);
        const double d20 = exact_geodesic_detail::dot(v2, v0);
        const double d21 = exact_geodesic_detail::dot(v2, v1);
        const double den = d00 * d11 - d01 * d01;
        std::array<double, 3> b{{0.0, 0.0, 0.0}};
        if (std::fabs(den) > 1e-30)
        {
            b[1] = (d11 * d20 - d01 * d21) / den;
            b[2] = (d00 * d21 - d01 * d20) / den;
            b[0] = 1.0 - b[1] - b[2];
        }
        for (int i = 0; i < 3; ++i)
        {
            if (b[i] < -1e-9 && b[i] > -1e-6) b[i] = 0.0;
            if (b[i] < 0.0 && b[i] > -1e-9) b[i] = 0.0;
            if (b[i] > 1.0 && b[i] < 1.0 + 1e-9) b[i] = 1.0;
        }
        const double s = b[0] + b[1] + b[2];
        if (std::fabs(s - 1.0) > 1e-12 && s > 0.0)
            for (int i = 0; i < 3; ++i) b[i] /= s;
        return b;
    }

    exact_geodesic_detail::Vec3 pointOnHE(int h, double s) const
    {
        const HESnap& hh = H_[h];
        const double L = E_[hh.edge].len;
        const double t = (L > 0.0) ? exact_geodesic_detail::clampd(s / L, 0.0, 1.0) : 0.0;
        return P_[hh.from] + (P_[hh.to] - P_[hh.from]) * t;
    }

    int thirdVertexOfFace(int fi, int a, int b) const
    {
        const FaceSnap& fs = F_[fi];
        for (int k = 0; k < 3; ++k)
            if (fs.v[k] != a && fs.v[k] != b) return fs.v[k];
        return -1;
    }

    //----------------------------------------------------------------------
    // Solver
    //----------------------------------------------------------------------
    bool runSolve(SolveData& st, int src)
    {
        const int nv = static_cast<int>(P_.size());
        st.source = src;
        st.vbest.assign(nv, INF);
        st.vseed.assign(nv, INF);
        st.vlink.assign(nv, VLink());
        st.reached.assign(F_.size(), 0);
        st.env.assign(H_.size(), std::vector<Cell>());

        st.vbest[src] = 0.0;
        st.vseed[src] = 0.0;
        st.vlink[src].wid = -1;
        st.vlink[src].s = 0.0;
        seedStar(st, src, 0.0, true);

        int rounds = 0;
        for (;;)
        {
            // Propagate every envelope piece in priority order.  A window
            // that has been fully superseded on its edge envelope by the
            // time it is popped is skipped: the competing windows share the
            // same propagation side and cover every child it could produce.
            while (!st.hpq.empty())
            {
                const HEvt e = st.hpq.top();
                st.hpq.pop();
                if (e.wid < 0 || e.wid >= static_cast<int>(st.win.size()))
                    continue;
                Window& w = st.win[e.wid];
                if (w.propagated) continue;
                w.propagated = true;

                bool onEnvelope = false;
                for (const Cell& c : st.env[w.he])
                {
                    if (c.wid == e.wid) { onEnvelope = true; break; }
                }
                if (!onEnvelope) continue;

                propagate(st, e.wid);
            }

            // Finalize the best vertex candidates and seed the fans of
            // vertices that can genuinely be path turns (boundary corners
            // and saddle vertices).  Convex/flat interior vertices are only
            // recorded for distance/traceback; the wave carries through.
            int reseeded = 0;
            while (!st.vpq.empty())
            {
                const VEvt ve = st.vpq.top();
                st.vpq.pop();
                const int v = ve.v;
                if (v < 0 || v >= nv) continue;
                if (ve.d >= st.vseed[v] - 1e-12) continue;
                st.vseed[v] = ve.d;
                st.vlink[v].wid = ve.wid;
                st.vlink[v].s = ve.s;
                if (isTurnSource(v))
                {
                    seedStar(st, v, ve.d, false);
                    ++reseeded;
                }
            }

            if (reseeded == 0) break;
            if (++rounds > 20000) return false; // defensive; never expected
        }

        // Authoritative vertex distances: best envelope value at each HE end.
        st.finalDist.assign(nv, INF);
        for (int h = 0; h < static_cast<int>(H_.size()); ++h)
        {
            const HESnap& hh = H_[h];
            const double L = E_[hh.edge].len;
            for (const Cell& c : st.env[h])
            {
                const Window& w = st.win[c.wid];
                if (c.lo <= SNAP_EPS)
                    st.finalDist[hh.from] = std::min(
                        st.finalDist[hh.from],
                        exact_geodesic_detail::windowValue(
                            0.0, w.d0, w.rx, w.ry));
                if (c.hi >= L - SNAP_EPS)
                    st.finalDist[hh.to] = std::min(
                        st.finalDist[hh.to],
                        exact_geodesic_detail::windowValue(
                            L, w.d0, w.rx, w.ry));
            }
            for (const Window& w : st.win)
            {
                if (w.he != h) continue;
                if (w.lo <= SNAP_EPS)
                    st.finalDist[hh.from] = std::min(
                        st.finalDist[hh.from],
                        exact_geodesic_detail::windowValue(
                            0.0, w.d0, w.rx, w.ry));
                if (w.hi >= L - SNAP_EPS)
                    st.finalDist[hh.to] = std::min(
                        st.finalDist[hh.to],
                        exact_geodesic_detail::windowValue(
                            L, w.d0, w.rx, w.ry));
            }
        }
        // The source itself has distance zero; the vertex-seeding bookkeeping
        // also records the best endpoint candidate for every reached vertex.
        for (int v = 0; v < nv; ++v)
        {
            if (st.vseed[v] < st.finalDist[v])
                st.finalDist[v] = st.vseed[v];
        }
        st.finalDist[st.source] = 0.0;
        return true;
    }

    void relaxVertex(SolveData& st, int v, double d, int wid, double s)
    {
        if (d < st.vbest[v])
        {
            st.vbest[v] = d;
            st.vpq.push(VEvt{d, v, wid, s});
        }
    }

    /// Seed root windows at every edge opposite V in every face incident to V.
    void seedStar(SolveData& st, int V, double d, bool isSource)
    {
        for (int fi : vFaces_[V])
        {
            const FaceSnap& fs = F_[fi];
            int h = -1;
            for (int k = 0; k < 3; ++k)
            {
                const HESnap& hh = H_[fs.he[k]];
                if (hh.from != V && hh.to != V) { h = fs.he[k]; break; }
            }
            if (h < 0) continue;

            const HESnap& hh = H_[h];
            const double L = E_[hh.edge].len;
            const exact_geodesic_detail::Vec3 A = P_[hh.from];
            const exact_geodesic_detail::Vec3 B = P_[hh.to];
            const exact_geodesic_detail::Vec3 u = (B - A) * (1.0 / L);
            const exact_geodesic_detail::Vec3 w = P_[V] - A;
            const double rx = exact_geodesic_detail::dot(w, u);
            const exact_geodesic_detail::Vec3 perp = w - u * rx;
            const double ry = exact_geodesic_detail::norm(perp);
            if (!(ry > 0.0)) continue; // validated non-degenerate mesh

            Window c;
            c.he = h;
            c.lo = 0.0;
            c.hi = L;
            c.d0 = d;
            c.root = V;
            c.rx = rx;
            c.ry = ry;
            c.parent = -1;
            c.kind = isSource ? 0 : 1;
            submitCandidate(st, c);
        }
    }

    /// Insert a candidate window into its HE's lower envelope, clipping it
    /// to the pieces where it beats the current envelope.  Each surviving
    /// piece becomes a propagated Window record.
    void submitCandidate(SolveData& st, const Window& cand)
    {
        const int h = cand.he;
        const double A = cand.lo;
        const double B = cand.hi;
        if (!(B > A) || h < 0 || h >= static_cast<int>(H_.size())) return;

        st.reached[H_[h].face] = 1;
        std::vector<Cell>& env = st.env[h];

        std::vector<double> pts;
        pts.reserve(64);
        pts.push_back(A);
        pts.push_back(B);

        for (const Cell& cl : env)
        {
            if (cl.hi <= A || cl.lo >= B) continue;
            const double lo = std::max(A, cl.lo);
            const double hi = std::min(B, cl.hi);
            pts.push_back(lo);
            pts.push_back(hi);
            const Window& gw = st.win[cl.wid];
            intersectFunctions(cand, gw, lo, hi, pts);
        }

        std::sort(pts.begin(), pts.end());
        std::vector<double> p;
        p.reserve(pts.size());
        for (double x : pts)
        {
            if (!p.empty() &&
                std::fabs(x - p.back()) <= 1e-11 * std::max(1.0, std::fabs(x)))
                continue;
            p.push_back(x);
        }

        std::vector<Cell> nextEnv;
        nextEnv.reserve(env.size() + p.size() + 4);

        // Preserve parts of existing cells outside the candidate interval,
        // splitting cells that cross A or B.
        for (const Cell& cl : env)
        {
            if (cl.hi <= A || cl.lo >= B)
            {
                nextEnv.push_back(cl);
                continue;
            }
            if (cl.lo < A - 1e-14)
                nextEnv.push_back(Cell{cl.wid, cl.lo, A});
            if (cl.hi > B + 1e-14)
                nextEnv.push_back(Cell{cl.wid, B, cl.hi});
        }

        const double Lh = E_[H_[h].edge].len;
        const int vFrom = H_[h].from;
        const int vTo = H_[h].to;

        for (size_t i = 0; i + 1 < p.size(); ++i)
        {
            const double x0 = p[i];
            const double x1 = p[i + 1];
            if (x1 - x0 < 1e-13) continue;
            const double m = 0.5 * (x0 + x1);

            const double fc = exact_geodesic_detail::windowValue(
                m, cand.d0, cand.rx, cand.ry);
            int bestWid = -1;
            double bestVal = fc;
            for (const Cell& cl : env)
            {
                if (m < cl.lo - 1e-12 || m > cl.hi + 1e-12) continue;
                const Window& gw = st.win[cl.wid];
                const double fg = exact_geodesic_detail::windowValue(
                    m, gw.d0, gw.rx, gw.ry);
                if (fg < bestVal - 1e-12 * std::max(1.0, std::fabs(fg)))
                {
                    bestVal = fg;
                    bestWid = cl.wid;
                }
            }

            if (bestWid < 0)
            {
                Window nw = cand;
                nw.lo = x0;
                nw.hi = x1;
                nw.propagated = false;
                const int wid = static_cast<int>(st.win.size());
                st.win.push_back(nw);
                const double key = exact_geodesic_detail::windowMinimum(
                    x0, x1, nw.d0, nw.rx, nw.ry);
                st.hpq.push(HEvt{key, wid});
                nextEnv.push_back(Cell{wid, x0, x1});

                if (x0 <= SNAP_EPS)
                    relaxVertex(st, vFrom,
                        exact_geodesic_detail::windowValue(
                            0.0, nw.d0, nw.rx, nw.ry), wid, 0.0);
                if (x1 >= Lh - SNAP_EPS)
                    relaxVertex(st, vTo,
                        exact_geodesic_detail::windowValue(
                            Lh, nw.d0, nw.rx, nw.ry), wid, Lh);
            }
            else
            {
                nextEnv.push_back(Cell{bestWid, x0, x1});
            }
        }

        std::sort(nextEnv.begin(), nextEnv.end(),
                  [](const Cell& a, const Cell& b) { return a.lo < b.lo; });
        st.env[h].swap(nextEnv);
    }

    /// All roots of F(s)=G(s) on [lo,hi] for two edge distance functions.
    void intersectFunctions(const Window& f, const Window& g,
                            double lo, double hi,
                            std::vector<double>& roots) const
    {
        const double pf = f.rx;
        const double qf = std::fabs(f.ry);
        const double pg = g.rx;
        const double qg = std::fabs(g.ry);
        // F = dF + sqrt((s-pf)^2+qf^2); G = dG + sqrt((s-pg)^2+qg^2)
        const double k = g.d0 - f.d0; // sqrtA - sqrtB = k
        const double coef = 2.0 * (pg - pf);
        const double cst = pf * pf + qf * qf - pg * pg - qg * qg;

        auto addRoot = [&](double s)
        {
            if (!std::isfinite(s)) return;
            if (s < lo - 1e-10 || s > hi + 1e-10) return;
            roots.push_back(exact_geodesic_detail::clampd(s, lo, hi));
        };

        if (std::fabs(k) < 1e-14)
        {
            if (std::fabs(coef) > 1e-16)
                addRoot(-cst / coef);
            return;
        }

        // (coef*s + cst - k^2)^2 = 4 k^2 ((s-pg)^2 + qg^2)
        const double M0 = cst - k * k;
        const double Aq = coef * coef - 4.0 * k * k;
        const double Bq = 2.0 * coef * M0 + 8.0 * k * k * pg;
        const double Cq = M0 * M0 - 4.0 * k * k * (pg * pg + qg * qg);

        std::vector<double> cand;
        if (std::fabs(Aq) < 1e-18)
        {
            if (std::fabs(Bq) > 1e-18) cand.push_back(-Cq / Bq);
        }
        else
        {
            const double disc = Bq * Bq - 4.0 * Aq * Cq;
            const double scale = std::max(
                1.0, std::max(std::fabs(Bq * Bq), std::fabs(4.0 * Aq * Cq)));
            if (disc >= -1e-12 * scale)
            {
                const double sq = std::sqrt(std::max(0.0, disc));
                cand.push_back((-Bq - sq) / (2.0 * Aq));
                cand.push_back((-Bq + sq) / (2.0 * Aq));
            }
        }

        for (double s : cand)
        {
            if (!std::isfinite(s)) continue;
            const double df = exact_geodesic_detail::windowValue(
                s, f.d0, pf, qf)
                            - exact_geodesic_detail::windowValue(
                                s, g.d0, pg, qg);
            if (std::fabs(df) < 1e-8)
                addRoot(s);
        }
    }

    /// Propagate one envelope piece across its HE's opposite face.
    void propagate(SolveData& st, int wid)
    {
        const Window W = st.win[wid];
        const int h = W.he;
        const HESnap& HH = H_[h];
        const int opp = HH.opp;
        if (opp < 0) return; // boundary edge: nothing to cross

        const int G = H_[opp].face;
        const int vA = HH.from;
        const int vB = HH.to;
        const int vC = thirdVertexOfFace(G, vA, vB);
        if (vC < 0) return;

        const double L = E_[HH.edge].len;
        const double dA = exact_geodesic_detail::distance3(P_[vC], P_[vA]);
        const double dB = exact_geodesic_detail::distance3(P_[vC], P_[vB]);
        double cx = (L * L + dA * dA - dB * dB) / (2.0 * L);
        double ch2 = dA * dA - cx * cx;
        if (ch2 < 0.0) ch2 = 0.0;
        const double ch = std::sqrt(ch2);

        // Coordinates of G's vertices in W's HE frame (entry edge = x axis;
        // the neighbour face unfolds to the y < 0 side).
        auto wcoord = [&](int vid) -> std::pair<double, double>
        {
            if (vid == vA) return std::make_pair(0.0, 0.0);
            if (vid == vB) return std::make_pair(L, 0.0);
            return std::make_pair(cx, -ch);
        };

        const double Rx = W.rx;
        const double Ry = W.ry;

        for (int k = 0; k < 3; ++k)
        {
            const int eChild = F_[G].edge[k];
            if (eChild == HH.edge) continue; // entry edge itself
            const int hc = F_[G].he[k];
            const HESnap& HC = H_[hc];

            const std::pair<double,double> uP = wcoord(HC.from);
            const std::pair<double,double> vP = wcoord(HC.to);
            const double Ux = uP.first, Uy = uP.second;
            const double Vx = vP.first, Vy = vP.second;
            const double Lc = E_[HC.edge].len;
            if (!(Lc > 0.0)) continue;
            const double ux = (Vx - Ux) / Lc;
            const double uy = (Vy - Uy) / Lc;

            // Child frame: x along hc.from->hc.to, +y toward G's third vertex.
            const int vD = thirdVertexOfFace(G, HC.from, HC.to);
            const std::pair<double,double> dP = wcoord(vD);
            double nx = -uy, ny = ux;
            if ((dP.first - Ux) * nx + (dP.second - Uy) * ny < 0.0)
            {
                nx = -nx;
                ny = -ny;
            }

            Window c;
            c.he = hc;
            c.d0 = W.d0;
            c.root = W.root;
            c.rx = (Rx - Ux) * ux + (Ry - Uy) * uy;
            c.ry = (Rx - Ux) * nx + (Ry - Uy) * ny;
            c.parent = wid;
            c.kind = W.kind;
            c.propagated = false;

            // p(s): x coordinate where the ray R -> Q(s) meets the entry
            // edge line y = 0, with Q(s) = U + s*u on the child edge.
            auto pOf = [&](double s) -> double
            {
                const double qx = Ux + s * ux;
                const double qy = Uy + s * uy;
                const double den = qy - Ry;
                if (std::fabs(den) < 1e-14) return qx;
                return (Rx * qy - Ry * qx) / den;
            };

            // Locate the interval of child parameters whose ray crosses the
            // parent interval [W.lo, W.hi].
            std::vector<double> crit;
            crit.push_back(0.0);
            crit.push_back(Lc);
            const double p0 = pOf(0.0);
            const double p1 = pOf(Lc);
            for (int which = 0; which < 2; ++which)
            {
                const double pk = (which == 0 ? W.lo : W.hi);
                if ((p0 - pk) * (p1 - pk) <= 0.0)
                {
                    double a = 0.0, b = Lc;
                    for (int it = 0; it < 60; ++it)
                    {
                        const double mid = 0.5 * (a + b);
                        const double fm = pOf(mid) - pk;
                        const double fa = pOf(a) - pk;
                        if (fm * fa <= 0.0) b = mid;
                        else a = mid;
                    }
                    crit.push_back(0.5 * (a + b));
                }
            }
            std::sort(crit.begin(), crit.end());
            std::vector<double> cc;
            for (double x : crit)
            {
                if (cc.empty() || std::fabs(x - cc.back()) > 1e-12)
                    cc.push_back(x);
            }

            double j0 = Lc, j1 = 0.0;
            bool any = false;
            for (size_t i = 0; i + 1 < cc.size(); ++i)
            {
                const double x0 = cc[i], x1 = cc[i + 1];
                if (x1 - x0 < 1e-13) continue;
                const double pm = pOf(0.5 * (x0 + x1));
                if (pm >= W.lo - 1e-10 && pm <= W.hi + 1e-10)
                {
                    j0 = std::min(j0, x0);
                    j1 = std::max(j1, x1);
                    any = true;
                }
            }
            if (!any || j1 - j0 < 1e-12) continue;
            c.lo = exact_geodesic_detail::clampd(j0, 0.0, Lc);
            c.hi = exact_geodesic_detail::clampd(j1, 0.0, Lc);
            if (c.hi - c.lo < 1e-12) continue;

            submitCandidate(st, c);
        }
    }

    //----------------------------------------------------------------------
    // Trace support
    //----------------------------------------------------------------------
    /// Objective H(s) = window prefix length + straight distance from Q to P.
    static double routeObjective(double s, const Window& w,
                                 double qx, double qy)
    {
        return exact_geodesic_detail::windowValue(
                   s, w.d0, w.rx, w.ry)
             + std::sqrt((s - qx) * (s - qx) + qy * qy);
    }

    /// Unconstrained minimizer of |R-P|+|Q-P| along the edge line (reflection
    /// construction), used only as a candidate for the ternary search.
    static double minimizeSumCandidate(double lo, double hi,
                                       double rx, double ry,
                                       double qx, double qy)
    {
        // Reflect Q across the line when R and Q are on the same side; the
        // straight segment between R and the reflected Q crosses the line
        // at the minimizer.  With signed y coordinates this is uniform.
        const double rys = (ry >= 0.0 ? ry : -ry);
        const double qys = (qy >= 0.0 ? qy : -qy);
        // Place R at y = +rys and Q' at y = -qys (always opposite).
        const double den = rys + qys;
        if (den < 1e-30) return 0.5 * (rx + qx);
        const double s = (rx * qys + qx * rys) / den;
        return exact_geodesic_detail::clampd(s, lo, hi);
    }

    /// Map a point s on child window cw back to its parent HE point.
    bool mapToParent(const SolveData& st, int cwid, double s,
                     double& spOut,
                     exact_geodesic_detail::Vec3& p3Out) const
    {
        const Window& cw = st.win[cwid];
        if (cw.parent < 0) return false;
        const int ph = st.win[cw.parent].he;

        const int h = cw.he;
        const HESnap& HH = H_[h];
        const int G = HH.face;
        const int vA = HH.from, vB = HH.to;
        const int vC = thirdVertexOfFace(G, vA, vB);
        if (vC < 0) return false;
        const double L = E_[HH.edge].len;
        const double dA = exact_geodesic_detail::distance3(P_[vC], P_[vA]);
        const double dB = exact_geodesic_detail::distance3(P_[vC], P_[vB]);
        double cx = (L * L + dA * dA - dB * dB) / (2.0 * L);
        double ch2 = dA * dA - cx * cx;
        if (ch2 < 0.0) ch2 = 0.0;
        const double ch = std::sqrt(ch2);

        // In the child window's own HE frame the owner face G lies on the
        // +y side (the frame axis was chosen toward G's third vertex when
        // the child was created).  The parent edge is another edge of G.
        auto wc = [&](int vid) -> std::pair<double,double>
        {
            if (vid == vA) return std::make_pair(0.0, 0.0);
            if (vid == vB) return std::make_pair(L, 0.0);
            return std::make_pair(cx, ch);
        };

        const HESnap& PH = H_[ph];
        const std::pair<double,double> aP = wc(PH.from);
        const std::pair<double,double> bP = wc(PH.to);
        const double Lp = E_[PH.edge].len;
        const double uxp = (bP.first - aP.first) / Lp;
        const double uyp = (bP.second - aP.second) / Lp;

        const exact_geodesic_detail::Vec2 R(cw.rx, cw.ry);
        const exact_geodesic_detail::Vec2 P(s, 0.0);
        const exact_geodesic_detail::Vec2 U(aP.first, aP.second);
        const exact_geodesic_detail::Vec2 V(bP.first, bP.second);
        exact_geodesic_detail::Vec2 Q;
        if (!exact_geodesic_detail::lineIntersection(R, P, U, V, Q))
            return false;

        spOut = exact_geodesic_detail::clampd(
            (Q.x - aP.first) * uxp + (Q.y - aP.second) * uyp, 0.0, Lp);
        p3Out = pointOnHE(ph, spOut);
        return true;
    }

    struct PathSeg
    {
        exact_geodesic_detail::Vec3 a, b;
        int face;
    };

    /// Walk a window/vertex chain from (curWid,curS,curP) until the source.
    bool walkChain(const SolveData& st, int& curWid, double& curS,
                   exact_geodesic_detail::Vec3& curP,
                   std::vector<PathSeg>& segs) const
    {
        int guard = 0;
        while (guard++ < 200000)
        {
            if (curWid < 0 || curWid >= static_cast<int>(st.win.size()))
                return false;
            const Window& cw = st.win[curWid];

            if (cw.parent < 0)
            {
                const int rv = cw.root;
                if (rv < 0 || rv >= static_cast<int>(P_.size()))
                    return false;
                const exact_geodesic_detail::Vec3 Rpos = P_[rv];
                segs.push_back(PathSeg{curP, Rpos, H_[cw.he].face});

                if (rv == st.source)
                    return true;

                const VLink& lk = st.vlink[rv];
                if (lk.wid < 0 ||
                    lk.wid >= static_cast<int>(st.win.size()))
                    return false;
                curWid = lk.wid;
                curS = lk.s;
                curP = pointOnHE(st.win[curWid].he, curS);
            }
            else
            {
                double sp = 0.0;
                exact_geodesic_detail::Vec3 pp;
                if (!mapToParent(st, curWid, curS, sp, pp))
                    return false;
                segs.push_back(PathSeg{curP, pp, H_[cw.he].face});
                curP = pp;
                curS = sp;
                curWid = cw.parent;
            }
        }
        return false;
    }

    /// Convert in-face segments into SurfacePoint records, duplicating
    /// shared edge/vertex points once per incident face.
    void emitPath(int fid, const std::array<double, 3>& inputBary,
                  const std::vector<PathSeg>& segs,
                  std::vector<SurfacePoint>& out,
                  double& totalLength) const
    {
        std::vector<SurfacePoint> pts;
        pts.reserve(segs.size() * 2 + 1);

        SurfacePoint first;
        first.face = FaceHandle(fid);
        first.bary = inputBary;
        pts.push_back(first);

        totalLength = 0.0;
        for (size_t i = 0; i < segs.size(); ++i)
        {
            const PathSeg& sg = segs[i];
            totalLength += exact_geodesic_detail::distance3(sg.a, sg.b);

            SurfacePoint endRec;
            endRec.face = FaceHandle(sg.face);
            endRec.bary = baryInFace(sg.face, sg.b);
            pts.push_back(endRec);

            if (i + 1 < segs.size() && segs[i + 1].face != sg.face)
            {
                SurfacePoint dup;
                dup.face = FaceHandle(segs[i + 1].face);
                dup.bary = baryInFace(segs[i + 1].face, sg.b);
                pts.push_back(dup);
            }
        }

        // Drop redundant same-face records produced by zero-length opening
        // segments (query exactly on a vertex/edge).  Coincident records on
        // DIFFERENT faces (the required cross-edge pair) are always kept.
        std::vector<SurfacePoint> compact;
        compact.reserve(pts.size());
        for (const SurfacePoint& sp : pts)
        {
            if (!compact.empty() && compact.back().face == sp.face)
            {
                const int fi = sp.face.idx();
                const FaceSnap& fs = F_[fi];
                const Vec3 pb = P_[fs.v[0]] * compact.back().bary[0]
                              + P_[fs.v[1]] * compact.back().bary[1]
                              + P_[fs.v[2]] * compact.back().bary[2];
                const Vec3 pc = P_[fs.v[0]] * sp.bary[0]
                              + P_[fs.v[1]] * sp.bary[1]
                              + P_[fs.v[2]] * sp.bary[2];
                if (exact_geodesic_detail::distance3(pb, pc) < 1e-11)
                    continue;
            }
            compact.push_back(sp);
        }
        out.swap(compact);
    }

    /// Reconstruct the target->source chain for an edge-window candidate.
    bool buildPath(const SolveData& st, int fid,
                   const std::array<double, 3>& inputBary,
                   const exact_geodesic_detail::Vec3& q,
                   int firstH, int firstWid, double firstS,
                   std::vector<SurfacePoint>& out, double& totalLength) const
    {
        std::vector<PathSeg> segs;
        const exact_geodesic_detail::Vec3 pFirst = pointOnHE(firstH, firstS);
        segs.push_back(PathSeg{q, pFirst, fid});

        int curWid = firstWid;
        double curS = firstS;
        exact_geodesic_detail::Vec3 curP = pFirst;
        if (!walkChain(st, curWid, curS, curP, segs))
            return false;

        emitPath(fid, inputBary, segs, out, totalLength);
        return true;
    }

    /// Reconstruct the chain when Q first connects to a face vertex V.
    bool buildVertexPath(const SolveData& st, int fid,
                         const std::array<double, 3>& inputBary,
                         const exact_geodesic_detail::Vec3& q, int V,
                         std::vector<SurfacePoint>& out,
                         double& totalLength) const
    {
        if (V < 0 || V >= static_cast<int>(P_.size())) return false;
        std::vector<PathSeg> segs;
        const exact_geodesic_detail::Vec3 pV = P_[V];
        segs.push_back(PathSeg{q, pV, fid});

        if (V == st.source)
        {
            emitPath(fid, inputBary, segs, out, totalLength);
            return true;
        }

        const VLink& lk = st.vlink[V];
        if (lk.wid < 0 || lk.wid >= static_cast<int>(st.win.size()))
            return false;
        int curWid = lk.wid;
        double curS = lk.s;
        exact_geodesic_detail::Vec3 curP = pointOnHE(st.win[curWid].he, curS);
        if (!walkChain(st, curWid, curS, curP, segs))
            return false;

        emitPath(fid, inputBary, segs, out, totalLength);
        return true;
    }
};

template <class Mesh>
constexpr double ExactGeodesicT<Mesh>::INF;

} // namespace Geodesic
} // namespace OpenMesh

#endif // OPENMESH_TOOLS_GEODESIC_EXACTGEODESICT_HH
