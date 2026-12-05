#include <polymesh/detail/grid_quotient.hh>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <numeric>
#include <set>
#include <sstream>
#include <stdexcept>
#include <tuple>
#include <utility>
#include <vector>


namespace polymesh::detail::grid_quotient
{

// ===========================================================================
// helpers
// ===========================================================================

namespace
{
[[noreturn]] void reject(std::string const& msg)
{
    throw std::invalid_argument("grid_atlas: " + msg);
}

double eps_scale(double a, double b = 0.0)
{
    return kRelTol * std::max({1.0, std::abs(a), std::abs(b)});
}

struct UF
{
    std::vector<int> parent;
    std::vector<int> size;
    explicit UF(int n) : parent(n), size(n, 1) { std::iota(parent.begin(), parent.end(), 0); }
    int find(int x)
    {
        while (parent[x] != x)
        {
            parent[x] = parent[parent[x]]; // path halving
            x = parent[x];
        }
        return x;
    }
    void unite(int a, int b)
    {
        a = find(a);
        b = find(b);
        if (a == b) return;
        if (size[a] < size[b]) std::swap(a, b);
        parent[b] = a;
        size[a] += size[b];
    }
};

struct LKey
{
    int face = -1;
    int x = 0;
    int y = 0;
    bool operator<(LKey const& o) const
    {
        return std::tie(face, x, y) < std::tie(o.face, o.x, o.y);
    }
    bool operator==(LKey const& o) const { return face == o.face && x == o.x && y == o.y; }
};

std::int64_t pack_ij(int x, int y)
{
    return (static_cast<std::int64_t>(static_cast<std::uint32_t>(x)) << 32) |
           static_cast<std::uint32_t>(y);
}

std::array<int, 4> corner_dx() { return {{0, 1, 1, 0}}; }
std::array<int, 4> corner_dy() { return {{0, 0, 1, 1}}; }

} // namespace

// ---------------------------------------------------------------------------
// math
// ---------------------------------------------------------------------------

V2 xf_apply(Xf const& t, V2 p)
{
    double x = p[0], y = p[1];
    double rx = x, ry = y;
    switch (t.r & 3)
    {
    case 0: rx = x; ry = y; break;       // ( x,  y)
    case 1: rx = -y; ry = x; break;      // (-y,  x)  CCW 90
    case 2: rx = -x; ry = -y; break;     // (-x, -y)
    default: rx = y; ry = -x; break;     // ( y, -x)
    }
    return {{rx + static_cast<double>(t.tx), ry + static_cast<double>(t.ty)}};
}

I2 rotate_i(int r, I2 p)
{
    int x = p[0], y = p[1];
    switch (r & 3)
    {
    case 1: return {{-y, x}};
    case 2: return {{-x, -y}};
    case 3: return {{y, -x}};
    default: return {{x, y}};
    }
}

I2 xf_apply_i(Xf const& t, I2 p)
{
    I2 r = rotate_i(t.r, p);
    return {{r[0] + t.tx, r[1] + t.ty}};
}

Xf xf_inverse(Xf const& t)
{
    Xf inv;
    inv.r = (4 - (t.r & 3)) & 3;
    // inv maps q -> R_{-r}(q - t) = R_inv q - R_inv t
    I2 tt{{t.tx, t.ty}};
    I2 rt = xf_apply_i(inv, tt);
    inv.tx = -rt[0];
    inv.ty = -rt[1];
    return inv;
}

bool xf_equal(Xf const& a, Xf const& b)
{
    return (a.r & 3) == (b.r & 3) && a.tx == b.tx && a.ty == b.ty;
}

Xf xf_compose(Xf const& a, Xf const& b)
{
    // result(p) = a(b(p)) = R_a (R_b p + t_b) + t_a
    Xf c;
    c.r = (a.r + b.r) & 3;
    I2 rb = rotate_i(a.r, I2{{b.tx, b.ty}});
    c.tx = static_cast<int>(static_cast<long long>(a.tx) + rb[0]);
    c.ty = static_cast<int>(static_cast<long long>(a.ty) + rb[1]);
    return c;
}

double v2_cross(V2 const& a, V2 const& b) { return a[0] * b[1] - a[1] * b[0]; }

double v2_sub_cross(V2 const& a, V2 const& b, V2 const& c)
{
    V2 ab{{b[0] - a[0], b[1] - a[1]}};
    V2 ac{{c[0] - a[0], c[1] - a[1]}};
    return v2_cross(ab, ac);
}

bool v2_finite(V2 const& p) { return std::isfinite(p[0]) && std::isfinite(p[1]); }

bool rel_close(double a, double b)
{
    double d = std::abs(a - b);
    return d <= kRelTol * std::max({1.0, std::abs(a), std::abs(b)});
}

bool rel_close(V2 const& a, V2 const& b)
{
    return rel_close(a[0], b[0]) && rel_close(a[1], b[1]);
}

bool snap_integer(double x, int& out)
{
    if (!std::isfinite(x)) return false;
    double nearest = std::round(x);
    double d = std::abs(x - nearest);
    double tol = kRelTol * std::max(1.0, std::abs(x));
    if (d > tol) return false;
    long long iv = static_cast<long long>(nearest);
    if (iv < -kCoordLimit || iv > kCoordLimit) return false;
    out = static_cast<int>(iv);
    return true;
}

namespace
{

// ---------------------------------------------------------------------------
// polygon clipping (Sutherland-Hodgman against one half-plane)
// ---------------------------------------------------------------------------

V2 line_intersect(V2 s, V2 e, V2 n, double c)
{
    double fs = n[0] * s[0] + n[1] * s[1] - c;
    double fe = n[0] * e[0] + n[1] * e[1] - c;
    double den = fs - fe;
    double t = (std::abs(den) < 1e-300) ? 0.0 : fs / den;
    t = std::max(0.0, std::min(1.0, t));
    return {{s[0] + t * (e[0] - s[0]), s[1] + t * (e[1] - s[1])}};
}

std::vector<V2> clip_halfplane(std::vector<V2> poly, V2 n, double c)
{
    std::vector<V2> out;
    if (poly.empty()) return out;
    double scale = std::max(1.0, std::abs(c));
    for (V2 const& p : poly) scale = std::max(scale, std::max(std::abs(p[0]), std::abs(p[1])));
    double eps = 1e-12 * scale; // arithmetic guard only; tolerance snapping is done upfront

    auto inside = [&](V2 const& p) { return n[0] * p[0] + n[1] * p[1] >= c - eps; };

    for (size_t i = 0; i < poly.size(); ++i)
    {
        V2 cur = poly[i];
        V2 prv = poly[(i + poly.size() - 1) % poly.size()];
        bool ic = inside(cur);
        bool ip = inside(prv);
        if (ic)
        {
            if (!ip) out.push_back(line_intersect(prv, cur, n, c));
            out.push_back(cur);
        }
        else if (ip)
        {
            out.push_back(line_intersect(prv, cur, n, c));
        }
    }
    return out;
}

std::vector<V2> clip_cell(V2 tri[3], int ci, int cj)
{
    std::vector<V2> poly{tri[0], tri[1], tri[2]};
    double x0 = static_cast<double>(ci), x1 = x0 + 1.0;
    double y0 = static_cast<double>(cj), y1 = y0 + 1.0;
    poly = clip_halfplane(std::move(poly), V2{{1.0, 0.0}}, x0);
    poly = clip_halfplane(std::move(poly), V2{{-1.0, 0.0}}, -x1);
    poly = clip_halfplane(std::move(poly), V2{{0.0, 1.0}}, y0);
    poly = clip_halfplane(std::move(poly), V2{{0.0, -1.0}}, -y1);

    // de-duplicate consecutive (and wrap-around) near-equal points
    std::vector<V2> clean;
    for (V2 const& p : poly)
    {
        if (clean.empty() || !rel_close(clean.back(), p)) clean.push_back(p);
    }
    while (clean.size() >= 2 && rel_close(clean.front(), clean.back())) clean.pop_back();
    return clean;
}

double polygon_area2(std::vector<V2> const& p)
{
    if (p.size() < 3) return 0.0;
    double a2 = 0.0;
    for (size_t i = 1; i + 1 < p.size(); ++i)
    {
        V2 e1{{p[i][0] - p[0][0], p[i][1] - p[0][1]}};
        V2 e2{{p[i + 1][0] - p[0][0], p[i + 1][1] - p[0][1]}};
        a2 += v2_cross(e1, e2);
    }
    return a2;
}

double point_segment_dist(V2 p, V2 a, V2 b, double& t_out)
{
    V2 e{{b[0] - a[0], b[1] - a[1]}};
    double l2 = e[0] * e[0] + e[1] * e[1];
    double t = (l2 > 0.0) ? ((p[0] - a[0]) * e[0] + (p[1] - a[1]) * e[1]) / l2 : 0.0;
    t_out = std::max(0.0, std::min(1.0, t));
    V2 q{{a[0] + t * e[0], a[1] + t * e[1]}};
    return std::hypot(p[0] - q[0], p[1] - q[1]);
}

/// Returns {axis ('V'|'H'), integer line coordinate} when a-b lies on an
/// integer horizontal/vertical line within the snapping tolerance.
bool integer_axis_line(V2 a, V2 b, char& axis, int& k)
{
    int ix0, ix1, iy0, iy1;
    bool sx0 = snap_integer(a[0], ix0);
    bool sx1 = snap_integer(b[0], ix1);
    bool sy0 = snap_integer(a[1], iy0);
    bool sy1 = snap_integer(b[1], iy1);
    if (sx0 && sx1 && ix0 == ix1)
    {
        axis = 'V';
        k = ix0;
        return true;
    }
    if (sy0 && sy1 && iy0 == iy1)
    {
        axis = 'H';
        k = iy0;
        return true;
    }
    return false;
}

struct EdgeSide
{
    int face = -1;
    int ring = -1;
    int he = -1;
};

struct EdgeBuild
{
    int e = -1;
    std::vector<EdgeSide> sides;
};

struct SourceSeg
{
    int frag = -1;
    int face = -1;
    int e = -1;
    int ep_lo = -1; /// cluster index in canonical (lo slot -> hi slot) order
    int ep_hi = -1;
};

struct SegGroup
{
    int e = -1;
    int ep_lo = -1;
    int ep_hi = -1;
    std::vector<int> segs; // indices into source_segs
};

} // namespace

// ===========================================================================
// main builder
// ===========================================================================

GridQuotient build_grid_quotient(QInput const& in)
{
    if (in.fragment_budget == 0) reject("fragment budget must be greater than zero");
    if (in.faces.empty()) reject("empty source mesh");

    GridQuotient out;
    out.face_vertices.resize(in.faces.size());
    out.face_slots.resize(in.faces.size());

    // ---- halfedge ownership map -------------------------------------------
    std::vector<std::pair<int, int>> he_owner(in.trans.size(), {-1, -1});
    for (int fi = 0; fi < (int)in.faces.size(); ++fi)
    {
        QFace const& f = in.faces[fi];
        out.face_vertices[fi] = {{f.c[0].vertex_slot, f.c[1].vertex_slot, f.c[2].vertex_slot}};
        out.face_slots[fi] = f.face_slot;
        for (int i = 0; i < 3; ++i)
        {
            int h = f.he[i];
            if (h < 0 || h >= (int)in.trans.size()) reject("bad halfedge slot in snapshot");
            if (he_owner[h].first >= 0) reject("halfedge owned by two faces in snapshot");
            he_owner[h] = {fi, i};
        }
    }

    auto trans_at = [&](int h) -> Xf const& {
        if (h < 0 || h >= (int)in.trans.size()) reject("missing transition for halfedge");
        return in.trans[h];
    };

    // ---- per-face snapped UV frames + basic validation --------------------
    struct FaceLive
    {
        QFace const* qf = nullptr;
        std::array<V2, 3> U{};
        double uv_area2 = 0.0;
        int orient_sign = 1;
        int fragments_here = 0;
    };
    std::vector<FaceLive> fl(in.faces.size());

    for (int fi = 0; fi < (int)in.faces.size(); ++fi)
    {
        QFace const& qf = in.faces[fi];
        if (qf.c[0].vertex_slot < 0 || qf.c[1].vertex_slot < 0 || qf.c[2].vertex_slot < 0)
            reject("source face has invalid vertex slot");
        for (int k = 0; k < 3; ++k)
        {
            V2 uv = qf.c[k].uv;
            if (!v2_finite(uv)) reject("non-finite UV coordinate");
            int ix, iy;
            double sx = std::round(uv[0]), sy = std::round(uv[1]);
            if (snap_integer(uv[0], ix)) uv[0] = static_cast<double>(ix);
            if (snap_integer(uv[1], iy)) uv[1] = static_cast<double>(iy);
            (void)sx;
            (void)sy;
            fl[fi].U[k] = uv;
        }
        fl[fi].qf = &qf;
        double a2 = v2_sub_cross(fl[fi].U[0], fl[fi].U[1], fl[fi].U[2]);
        double len_prod = std::hypot(fl[fi].U[1][0] - fl[fi].U[0][0], fl[fi].U[1][1] - fl[fi].U[0][1]) *
                          std::hypot(fl[fi].U[2][0] - fl[fi].U[0][0], fl[fi].U[2][1] - fl[fi].U[0][1]);
        if (std::abs(a2) <= kRelTol * std::max(1.0, len_prod))
            reject("source face UV triangle has zero area");
        fl[fi].uv_area2 = a2;
        fl[fi].orient_sign = (a2 > 0.0) ? 1 : -1;
    }

    // ---- edge table + transition / coincidence / boundary checks ----------
    std::map<int, EdgeBuild> edges;
    for (int fi = 0; fi < (int)in.faces.size(); ++fi)
        for (int i = 0; i < 3; ++i)
        {
            int h = in.faces[fi].he[i];
            edges[h >> 1].e = h >> 1;
            edges[h >> 1].sides.push_back({fi, i, h});
        }

    for (auto& [eid, eb] : edges)
    {
        if (eb.sides.size() > 2) reject("source edge incident to more than two faces");

        for (EdgeSide const& sd : eb.sides)
        {
            Xf const& t = trans_at(sd.he);
            if ((t.r & 3) != t.r || t.r < 0 || t.r > 3) reject("transition rotation r out of 0..3");
            if (std::abs(t.tx) > kCoordLimit || std::abs(t.ty) > kCoordLimit)
                reject("transition translation exceeds 1000000");
        }

        if (eb.sides.size() == 1)
        {
            // boundary term: transition is ignored; boundary UV must sit on a grid line
            EdgeSide const& sd = eb.sides[0];
            FaceLive const& f = fl[sd.face];
            int i = sd.ring;
            V2 p_to = f.U[i];
            V2 p_from = f.U[(i + 2) % 3];
            char axis;
            int k;
            if (!integer_axis_line(p_to, p_from, axis, k))
                reject("boundary edge UV segment is not on an integer grid line");
            continue;
        }

        // interior edge: two sides
        EdgeSide const& A = eb.sides[0];
        EdgeSide const& B = eb.sides[1];
        int hA = A.he, hB = B.he;
        if ((hA ^ 1) != hB) reject("source edge halfedge pairing is inconsistent");

        Xf const& TA = in.trans[hA]; // maps B face UV -> A face UV
        Xf const& TB = in.trans[hB];
        if (!xf_equal(TB, xf_inverse(TA))) reject("reverse transitions are not mutually inverse");

        FaceLive const& fA = fl[A.face];
        FaceLive const& fB = fl[B.face];
        int iA = A.ring, iB = B.ring;

        // endpoint vertex identity across the shared edge
        int a_to = in.faces[A.face].c[iA].vertex_slot;
        int a_from = in.faces[A.face].c[(iA + 2) % 3].vertex_slot;
        int b_to = in.faces[B.face].c[iB].vertex_slot;
        int b_from = in.faces[B.face].c[(iB + 2) % 3].vertex_slot;
        if (!(a_to == b_from && a_from == b_to))
            reject("shared edge endpoint vertices do not match");

        // UV coincidence after applying TA (with relative tolerance)
        V2 uA_to = fA.U[iA];
        V2 uA_from = fA.U[(iA + 2) % 3];
        V2 uB_to = fB.U[iB];
        V2 uB_from = fB.U[(iB + 2) % 3];
        if (!rel_close(xf_apply(TA, uB_to), uA_from) ||
            !rel_close(xf_apply(TA, uB_from), uA_to))
            reject("shared edge UV endpoints do not coincide after transition");
    }

    // ---- vertex holonomy around closed source vertex links ----------------
    for (QVertexRing const& vr : in.vertex_rings)
    {
        if (!vr.interior) continue;
        if (vr.he_ring.size() < 3) reject("vertex link has fewer than three halfedges");
        Xf H{0, 0, 0};
        for (int h : vr.he_ring)
        {
            Xf const& t = trans_at(h);
            H = xf_compose(H, t);
        }
        if (!xf_equal(H, Xf{0, 0, 0}))
            reject("vertex holonomy affine composite is not identity");
    }

    // ---- clip every source triangle into grid fragments --------------------
    for (int fi = 0; fi < (int)in.faces.size(); ++fi)
    {
        FaceLive& f = fl[fi];
        V2 tri[3] = {f.U[0], f.U[1], f.U[2]};

        double minX = std::min({tri[0][0], tri[1][0], tri[2][0]});
        double maxX = std::max({tri[0][0], tri[1][0], tri[2][0]});
        double minY = std::min({tri[0][1], tri[1][1], tri[2][1]});
        double maxY = std::max({tri[0][1], tri[1][1], tri[2][1]});

        int jMin = static_cast<int>(std::floor(minY));
        int jMax = static_cast<int>(std::floor(maxY));
        if (jMin < -kCoordLimit || jMax > kCoordLimit) reject("grid coordinate out of range");

        for (int cj = jMin; cj <= jMax; ++cj)
        {
            if (cj < -kCoordLimit || cj > kCoordLimit) reject("grid coordinate out of range");
            // x-interval of the triangle inside the horizontal strip [cj, cj+1]
            double yLo = static_cast<double>(cj), yHi = yLo + 1.0;
            std::vector<V2> ys;
            for (int k = 0; k < 3; ++k)
            {
                if (tri[k][1] >= yLo - 1e-12 && tri[k][1] <= yHi + 1e-12) ys.push_back(tri[k]);
                V2 a = tri[k], b = tri[(k + 1) % 3];
                for (double yline : {yLo, yHi})
                {
                    if ((a[1] - yline) * (b[1] - yline) <= 0.0 && std::abs(b[1] - a[1]) > 1e-300)
                    {
                        double tt = (yline - a[1]) / (b[1] - a[1]);
                        if (tt >= -1e-12 && tt <= 1.0 + 1e-12)
                            ys.push_back({{a[0] + tt * (b[0] - a[0]), yline}});
                    }
                }
            }
            if (ys.empty()) continue;
            double xL = std::numeric_limits<double>::infinity();
            double xR = -std::numeric_limits<double>::infinity();
            for (V2 const& p : ys)
            {
                xL = std::min(xL, p[0]);
                xR = std::max(xR, p[0]);
            }
            int iMin = static_cast<int>(std::floor(xL));
            int iMax = static_cast<int>(std::floor(xR));
            for (int ci = iMin; ci <= iMax; ++ci)
            {
                if (ci < -kCoordLimit || ci > kCoordLimit) reject("grid coordinate out of range");
                std::vector<V2> poly = clip_cell(tri, ci, cj);
                double a2 = polygon_area2(poly);
                if (std::abs(a2) <= 1e-12) continue; // boundary-only / degenerate clip
                if (a2 < 0.0) std::reverse(poly.begin(), poly.end());

                Fragment fr;
                fr.id = (int)out.fragments.size();
                fr.face = fi;
                fr.ci = ci;
                fr.cj = cj;
                fr.area = 0.5 * std::abs(a2);
                fr.orient_sign = f.orient_sign;

                // source edges of this face: segment corner k -> k+1 uses ring he[(k+1)%3]
                struct FEdge { int e; int slot_lo; int slot_hi; int k; };
                std::array<FEdge, 3> fedges{};
                for (int k = 0; k < 3; ++k)
                {
                    int he = in.faces[fi].he[(k + 1) % 3];
                    int s0 = in.faces[fi].c[k].vertex_slot;
                    int s1 = in.faces[fi].c[(k + 1) % 3].vertex_slot;
                    fedges[k] = {he >> 1, std::min(s0, s1), std::max(s0, s1), k};
                }

                for (V2 const& p : poly)
                {
                    FV fv;
                    fv.uv = p;

                    // barycentric source w.r.t. the snapped UV triangle
                    V2 e1{{f.U[1][0] - f.U[0][0], f.U[1][1] - f.U[0][1]}};
                    V2 e2{{f.U[2][0] - f.U[0][0], f.U[2][1] - f.U[0][1]}};
                    double det = v2_cross(e1, e2);
                    V2 d{{p[0] - f.U[0][0], p[1] - f.U[0][1]}};
                    double b1 = v2_cross(d, e2) / det;
                    double b2 = v2_cross(e1, d) / det;
                    double b0 = 1.0 - b1 - b2;
                    fv.bary = {{b0, b1, b2}};
                    for (double& b : fv.bary) b = std::max(0.0, std::min(1.0, b));
                    double bs = fv.bary[0] + fv.bary[1] + fv.bary[2];
                    if (bs > 0.0) for (double& b : fv.bary) b /= bs;

                    // classify provenance / render key
                    int corner_hit = -1;
                    for (int k = 0; k < 3; ++k)
                        if (rel_close(p, f.U[k])) { corner_hit = k; break; }
                    if (corner_hit >= 0)
                    {
                        fv.key_kind = 0;
                        fv.key_a = in.faces[fi].c[corner_hit].vertex_slot;
                        fv.key_b = -1;
                        fv.bary = {{0.0, 0.0, 0.0}};
                        fv.bary[corner_hit] = 1.0;
                    }
                    else
                    {
                        int best_k = -1;
                        double best_d = std::numeric_limits<double>::infinity();
                        double best_t = 0.0;
                        for (int k = 0; k < 3; ++k)
                        {
                            double t;
                            double d = point_segment_dist(p, f.U[k], f.U[(k + 1) % 3], t);
                            double tol = 1e-10 * std::max({1.0, std::abs(p[0]), std::abs(p[1]),
                                                           std::abs(f.U[k][0]), std::abs(f.U[k][1])});
                            if (d <= tol && d < best_d)
                            {
                                best_d = d;
                                best_k = k;
                                best_t = t;
                            }
                        }
                        if (best_k >= 0)
                        {
                            FEdge const& fe = fedges[best_k];
                            int sK = in.faces[fi].c[best_k].vertex_slot;
                            double tcanon = (sK == fe.slot_lo) ? best_t : 1.0 - best_t;
                            tcanon = std::max(0.0, std::min(1.0, tcanon));
                            fv.key_kind = 1;
                            fv.key_a = fe.e;
                            fv.key_b = -1; // cluster assigned later
                            fv.edge_t = tcanon;
                        }
                        else
                        {
                            int gx, gy;
                            if (!snap_integer(p[0], gx) || !snap_integer(p[1], gy))
                                reject("fragment vertex is neither a source corner, edge cut, nor grid point");
                            fv.key_kind = 2;
                            fv.key_a = fi;
                            fv.key_b = pack_ij(gx, gy);
                        }
                    }
                    fr.v.push_back(fv);
                }

                if (fr.v.size() < 3) reject("clipped fragment has fewer than three vertices");
                out.fragments.push_back(std::move(fr));
                ++f.fragments_here;
                if (f.fragments_here > kMaxCellsPerFace)
                    reject("single source face crosses more than 4096 grid cells");
                if (out.fragments.size() > in.fragment_budget)
                    reject("total fragment budget exceeded");
            }
        }
    }

    if (out.fragments.empty()) reject("partition produced no fragments");

    // ---- cluster edge cut points per source edge --------------------------
    // clusters[e] = ordered canonical positions (t along min-slot -> max-slot)
    std::map<int, std::vector<double>> edge_cluster_t;
    for (auto& [eid, eb] : edges)
    {
        std::vector<double> ts{0.0, 1.0};
        for (Fragment const& fr : out.fragments)
            for (FV const& fv : fr.v)
                if (fv.key_kind == 1 && fv.key_a == eid) ts.push_back(fv.edge_t);
        std::sort(ts.begin(), ts.end());
        std::vector<double> cl;
        for (double t : ts)
        {
            if (cl.empty() || std::abs(t - cl.back()) > 1e-9) cl.push_back(t);
            // else keep the earlier (already clustered) value
        }
        // guarantee exact endpoints
        if (std::abs(cl.front()) > 1e-12) cl.insert(cl.begin(), 0.0);
        if (std::abs(cl.back() - 1.0) > 1e-12) cl.push_back(1.0);
        edge_cluster_t[eid] = std::move(cl);
    }

    auto cluster_index = [&](int e, double t) -> int {
        std::vector<double> const& cl = edge_cluster_t.at(e);
        int best = 0;
        double bd = std::numeric_limits<double>::infinity();
        for (int i = 0; i < (int)cl.size(); ++i)
        {
            double d = std::abs(cl[i] - t);
            if (d < bd) { bd = d; best = i; }
        }
        return best;
    };

    // assign cluster ids to edge-cut FVs and collect source segments
    std::vector<SourceSeg> source_segs;
    std::map<int, std::vector<int>> segs_by_edge;

    for (Fragment& fr : out.fragments)
    {
        QFace const& qf = in.faces[fr.face];
        // face edge info
        std::array<std::tuple<int, int, int>, 3> fe{}; // e, slotK, slotK1
        for (int k = 0; k < 3; ++k)
        {
            int he = qf.he[(k + 1) % 3];
            fe[k] = {he >> 1, qf.c[k].vertex_slot, qf.c[(k + 1) % 3].vertex_slot};
        }
        int m = (int)fr.v.size();
        for (int i = 0; i < m; ++i)
        {
            FV& fa = fr.v[i];
            FV& fb = fr.v[(i + 1) % m];
            if (fa.key_kind == 1) fa.key_b = cluster_index(fa.key_a, fa.edge_t);
            if (fb.key_kind == 1) fb.key_b = cluster_index(fb.key_a, fb.edge_t);

            int seg_e = -1;
            int ep_a = -1, ep_b = -1;
            // determine whether polygon edge (fa,fb) lies along one source edge
            for (int k = 0; k < 3; ++k)
            {
                int e = std::get<0>(fe[k]);
                int sK = std::get<1>(fe[k]);
                int sK1 = std::get<2>(fe[k]);
                int lo = std::min(sK, sK1), hi = std::max(sK, sK1);
                auto endpoint_cluster = [&](FV const& fv) -> int {
                    if (fv.key_kind == 1 && fv.key_a == e) return (int)fv.key_b;
                    if (fv.key_kind == 0)
                    {
                        if (fv.key_a == lo) return 0;
                        if (fv.key_a == hi) return (int)edge_cluster_t.at(e).size() - 1;
                    }
                    return -1;
                };
                int ca = endpoint_cluster(fa);
                int cb = endpoint_cluster(fb);
                if (ca >= 0 && cb >= 0 && ca != cb)
                {
                    // verify both points are actually on this source edge
                    double ta, tb;
                    double da = point_segment_dist(fa.uv, fl[fr.face].U[k], fl[fr.face].U[(k + 1) % 3], ta);
                    double db = point_segment_dist(fb.uv, fl[fr.face].U[k], fl[fr.face].U[(k + 1) % 3], tb);
                    double tol = 1e-10 * 100.0;
                    if (da <= tol && db <= tol)
                    {
                        seg_e = e;
                        ep_a = std::min(ca, cb);
                        ep_b = std::max(ca, cb);
                        break;
                    }
                }
            }
            if (seg_e >= 0)
            {
                SourceSeg sg;
                sg.frag = fr.id;
                sg.face = fr.face;
                sg.e = seg_e;
                sg.ep_lo = ep_a;
                sg.ep_hi = ep_b;
                int idx = (int)source_segs.size();
                source_segs.push_back(sg);
                segs_by_edge[seg_e].push_back(idx);
            }
        }
    }

    // ---- lattice key universe + union-find ---------------------------------
    std::vector<LKey> lkeys;
    auto add_lkey = [&](int face, int x, int y) { lkeys.push_back({face, x, y}); };
    for (Fragment const& fr : out.fragments)
    {
        auto dx = corner_dx();
        auto dy = corner_dy();
        for (int k = 0; k < 4; ++k) add_lkey(fr.face, fr.ci + dx[k], fr.cj + dy[k]);
    }
    std::sort(lkeys.begin(), lkeys.end());
    lkeys.erase(std::unique(lkeys.begin(), lkeys.end(),
                           [](LKey const& a, LKey const& b) { return a == b; }),
                lkeys.end());
    std::map<LKey, int> lkid;
    for (int i = 0; i < (int)lkeys.size(); ++i) lkid[lkeys[i]] = i;
    UF luf((int)lkeys.size());
    UF fuf((int)out.fragments.size());

    auto union_lkey = [&](LKey const& a, LKey const& b) {
        auto ia = lkid.find(a);
        auto ib = lkid.find(b);
        if (ia == lkid.end() || ib == lkid.end()) return; // not a quad corner here
        luf.unite(ia->second, ib->second);
    };

    // ---- match source segments across real shared edges --------------------
    for (auto& [eid, segidxs] : segs_by_edge)
    {
        auto eit = edges.find(eid);
        if (eit == edges.end()) reject("source segment references unknown edge");
        EdgeBuild& eb = eit->second;
        if (eb.sides.size() != 2)
        {
            // boundary source segments have no counterpart; nothing to stitch
            continue;
        }

        // group intervals by endpoint cluster pair
        std::map<std::pair<int, int>, std::vector<int>> groups;
        for (int si : segidxs)
        {
            SourceSeg const& sg = source_segs[si];
            groups[std::make_pair(sg.ep_lo, sg.ep_hi)].push_back(si);
        }

        EdgeSide const& A = eb.sides[0];
        EdgeSide const& B = eb.sides[1];
        Xf const& TA = in.trans[A.he]; // B frame -> A frame

        for (auto& [ep, group] : groups)
        {
            if (group.size() != 2)
                reject("source edge fragment intervals do not pair up across shared edge");
            SourceSeg const& s0 = source_segs[group[0]];
            SourceSeg const& s1 = source_segs[group[1]];
            if (s0.face == s1.face) reject("shared edge intervals come from same face");

            int faceA = A.face, faceB = B.face;
            int fragA = (s0.face == faceA) ? s0.frag : s1.frag;
            int fragB = (s0.face == faceB) ? s0.frag : s1.frag;
            if (s0.face != faceA && s0.face != faceB) reject("segment face not incident to edge");
            if (s1.face != faceA && s1.face != faceB) reject("segment face not incident to edge");

            Fragment& frA = out.fragments[fragA];
            Fragment& frB = out.fragments[fragB];

            I2 cA{{frA.ci, frA.cj}};
            I2 cB{{frB.ci, frB.cj}};

            // does T map the B cell square exactly onto the A cell square?
            auto dx = corner_dx();
            auto dy = corner_dy();
            std::vector<I2> cornersA, cornersBmapped;
            for (int k = 0; k < 4; ++k)
            {
                cornersA.push_back({{cA[0] + dx[k], cA[1] + dy[k]}});
                I2 cb{{cB[0] + dx[k], cB[1] + dy[k]}};
                cornersBmapped.push_back(xf_apply_i(TA, cb));
            }
            std::sort(cornersA.begin(), cornersA.end());
            std::sort(cornersBmapped.begin(), cornersBmapped.end());
            bool same_cell = (cornersA == cornersBmapped);

            if (same_cell)
            {
                fuf.unite(fragA, fragB);
                for (int k = 0; k < 4; ++k)
                {
                    I2 cb{{cB[0] + dx[k], cB[1] + dy[k]}};
                    I2 pa = xf_apply_i(TA, cb);
                    union_lkey({frB.face, cb[0], cb[1]}, {frA.face, pa[0], pa[1]});
                }
            }
            else
            {
                // The shared edge runs along a grid line and the two fragments
                // belong to adjacent quotient cells: nodes must still merge on
                // the grid line (handled by the aligned-edge pass below), but
                // the fragments themselves are different output quads.
                char axis;
                int kline;
                QFace const& qfA = in.faces[faceA];
                int iA = A.ring;
                if (!integer_axis_line(fl[faceA].U[iA], fl[faceA].U[(iA + 2) % 3], axis, kline))
                    reject("cross-chart fragments cannot be assigned to a common grid cell");
            }
        }
    }

    // ---- aligned seam pass: merge lattice nodes along grid-aligned edges --
    for (auto& [eid, eb] : edges)
    {
        if (eb.sides.size() != 2) continue;
        EdgeSide const& A = eb.sides[0];
        EdgeSide const& B = eb.sides[1];
        Xf const& TA = in.trans[A.he];
        FaceLive const& fB = fl[B.face];
        int iB = B.ring;
        V2 pB_to = fB.U[iB];
        V2 pB_from = fB.U[(iB + 2) % 3];
        char axis;
        int kline;
        if (!integer_axis_line(pB_to, pB_from, axis, kline)) continue; // not grid aligned

        int lo, hi;
        if (axis == 'V')
        {
            lo = (int)std::ceil(std::min(pB_to[1], pB_from[1]) - 1e-9);
            hi = (int)std::floor(std::max(pB_to[1], pB_from[1]) + 1e-9);
            for (int q = lo; q <= hi; ++q)
            {
                I2 pb{{kline, q}};
                I2 pa = xf_apply_i(TA, pb);
                union_lkey({B.face, pb[0], pb[1]}, {A.face, pa[0], pa[1]});
            }
        }
        else
        {
            lo = (int)std::ceil(std::min(pB_to[0], pB_from[0]) - 1e-9);
            hi = (int)std::floor(std::max(pB_to[0], pB_from[0]) + 1e-9);
            for (int q = lo; q <= hi; ++q)
            {
                I2 pb{{q, kline}};
                I2 pa = xf_apply_i(TA, pb);
                union_lkey({B.face, pb[0], pb[1]}, {A.face, pa[0], pa[1]});
            }
        }
    }

    // ---- build quad components in deterministic order ---------------------
    std::map<int, std::vector<int>> comps;
    for (Fragment const& fr : out.fragments) comps[fuf.find(fr.id)].push_back(fr.id);

    std::vector<int> roots_sorted;
    for (auto& [root, members] : comps)
    {
        std::sort(members.begin(), members.end());
        roots_sorted.push_back(root);
    }
    std::sort(roots_sorted.begin(), roots_sorted.end(), [&](int r1, int r2) {
        int m1 = comps[r1].front();
        int m2 = comps[r2].front();
        return m1 < m2;
    });

    // compact quotient node classes ordered by smallest lkey id in class
    std::map<int, int> root_to_node; // luf root -> compact node id
    std::vector<int> node_min_lkey;
    for (int li = 0; li < (int)lkeys.size(); ++li)
    {
        int r = luf.find(li);
        auto it = root_to_node.find(r);
        if (it == root_to_node.end())
        {
            int nid = (int)node_min_lkey.size();
            root_to_node[r] = nid;
            node_min_lkey.push_back(li);
        }
        else
        {
            node_min_lkey[it->second] = std::min(node_min_lkey[it->second], li);
        }
    }
    std::vector<int> node_order(node_min_lkey.size());
    for (int n = 0; n < (int)node_min_lkey.size(); ++n) node_order[n] = n;
    std::sort(node_order.begin(), node_order.end(), [&](int a, int b) {
        return node_min_lkey[a] < node_min_lkey[b];
    });
    std::vector<int> node_remap(node_min_lkey.size());
    for (int compact = 0; compact < (int)node_order.size(); ++compact)
        node_remap[node_order[compact]] = compact;
    auto compact_node_of_lkey = [&](LKey const& k) -> int {
        int li = lkid.at(k);
        int r = luf.find(li);
        return node_remap[root_to_node.at(r)];
    };

    // node representative sources (smallest lkey in class)
    out.node_source.resize(node_min_lkey.size());
    for (int compact = 0; compact < (int)node_order.size(); ++compact)
    {
        int nid = node_order[compact];
        int li = node_min_lkey[nid];
        LKey const& lk = lkeys[li];
        FaceLive const& f = fl[lk.face];
        V2 p{{static_cast<double>(lk.x), static_cast<double>(lk.y)}};
        V2 e1{{f.U[1][0] - f.U[0][0], f.U[1][1] - f.U[0][1]}};
        V2 e2{{f.U[2][0] - f.U[0][0], f.U[2][1] - f.U[0][1]}};
        double det = v2_cross(e1, e2);
        V2 d{{p[0] - f.U[0][0], p[1] - f.U[0][1]}};
        double b1 = v2_cross(d, e2) / det;
        double b2 = v2_cross(e1, d) / det;
        double b0 = 1.0 - b1 - b2;
        QuadCornerSource src;
        src.face = lk.face;
        src.bary = {{b0, b1, b2}};
        for (double& b : src.bary) b = std::max(0.0, std::min(1.0, b));
        double bs = src.bary[0] + src.bary[1] + src.bary[2];
        if (bs > 0.0) for (double& b : src.bary) b /= bs;
        out.node_source[compact] = src;
    }

    auto dx = corner_dx();
    auto dy = corner_dy();

    // abstract native halfedge simulation (mirrors pm faces().add order)
    struct NativeSim
    {
        std::map<std::pair<int, int>, int> dir_he;
        std::vector<unsigned char> he_used;
        int next_he = 0;
        int resolve(int u, int v)
        {
            auto key = std::make_pair(u, v);
            auto it = dir_he.find(key);
            if (it != dir_he.end()) return it->second;
            int h0 = next_he++;
            int h1 = next_he++;
            he_used.push_back(0);
            he_used.push_back(0);
            dir_he[std::make_pair(u, v)] = h0;
            dir_he[std::make_pair(v, u)] = h1;
            return h0;
        }
        // quad add(v0,v1,v2,v3) loop order: (v3->v0),(v0->v1),(v1->v2),(v2->v3)
        void check_quad(std::array<int, 4> const& v)
        {
            int pairs[4][2] = {{v[3], v[0]}, {v[0], v[1]}, {v[1], v[2]}, {v[2], v[3]}};
            for (auto& pr : pairs)
            {
                int h = resolve(pr[0], pr[1]);
                if (he_used[h])
                    reject("quotient cannot be expressed by the native pm::Mesh edge model "
                           "(distinct quotient edges share an endpoint pair or directed edge conflict)");
                he_used[h] = 1;
            }
        }
        void check_tri(std::array<int, 3> const& v)
        {
            int pairs[3][2] = {{v[2], v[0]}, {v[0], v[1]}, {v[1], v[2]}};
            for (auto& pr : pairs)
            {
                int h = resolve(pr[0], pr[1]);
                if (he_used[h])
                    reject("render triangulation cannot be expressed by the native pm::Mesh");
                he_used[h] = 1;
            }
        }
    };
    NativeSim quad_sim;   // mirrors quad_mesh assembly
    NativeSim render_sim; // mirrors render_mesh assembly (separate pm::Mesh)

    for (int qi = 0; qi < (int)roots_sorted.size(); ++qi)
    {
        int root = roots_sorted[qi];
        std::vector<int> members = comps[root];
        int rep = members.front();
        Fragment const& fr0 = out.fragments[rep];

        Quad q;
        q.frags = members;
        q.area_sum = 0.0;
        for (int fid : members) q.area_sum += out.fragments[fid].area;

        for (int k = 0; k < 4; ++k)
        {
            LKey lk{fr0.face, fr0.ci + dx[k], fr0.cj + dy[k]};
            q.node[k] = compact_node_of_lkey(lk);
        }

        // four distinct topological vertices
        if (q.node[0] == q.node[1] || q.node[0] == q.node[2] || q.node[0] == q.node[3] ||
            q.node[1] == q.node[2] || q.node[1] == q.node[3] || q.node[2] == q.node[3])
            reject("output grid cell does not have four distinct topological vertices "
                   "(self-glued small period quotient)");

        // complete unit cell: fragment areas in local coordinates sum to 1
        if (std::abs(q.area_sum - 1.0) > 1e-8)
            reject("incomplete grid cell: covered local area is not exactly one unit square");

        quad_sim.check_quad(q.node);

        out.quads.push_back(std::move(q));
        for (int fid : members) out.fragments[fid].quad = qi;
    }

    // ---- render point quotient --------------------------------------------
    using RKeyT = std::tuple<int, std::int64_t, std::int64_t>;
    std::vector<RKeyT> rkeys;
    for (Fragment const& fr : out.fragments)
        for (FV const& fv : fr.v)
            rkeys.push_back({fv.key_kind, fv.key_a, fv.key_b});
    std::sort(rkeys.begin(), rkeys.end());
    rkeys.erase(std::unique(rkeys.begin(), rkeys.end()), rkeys.end());
    std::map<RKeyT, int> rkid;
    for (int i = 0; i < (int)rkeys.size(); ++i) rkid[rkeys[i]] = i;
    out.render_nodes.resize(rkeys.size());
    std::vector<unsigned char> rnode_set(rkeys.size(), 0);

    for (Fragment& fr : out.fragments)
    {
        for (FV& fv : fr.v)
        {
            RKeyT k{fv.key_kind, fv.key_a, fv.key_b};
            fv.rnode = rkid.at(k);
            if (!rnode_set[fv.rnode])
            {
                rnode_set[fv.rnode] = 1;
                out.render_nodes[fv.rnode].face = fr.face;
                out.render_nodes[fv.rnode].bary = fv.bary;
            }
        }
    }

    // ---- render triangulation (fan per convex fragment, oriented to source)
    for (Fragment const& fr : out.fragments)
    {
        int m = (int)fr.v.size();
        for (int k = 1; k + 1 < m; ++k)
        {
            RenderTri rt;
            rt.face = fr.face;
            rt.quad = fr.quad;
            if (fr.orient_sign > 0)
            {
                rt.node = {{fr.v[0].rnode, fr.v[k].rnode, fr.v[k + 1].rnode}};
                rt.uv = {{fr.v[0].uv, fr.v[k].uv, fr.v[k + 1].uv}};
            }
            else
            {
                rt.node = {{fr.v[0].rnode, fr.v[k + 1].rnode, fr.v[k].rnode}};
                rt.uv = {{fr.v[0].uv, fr.v[k + 1].uv, fr.v[k].uv}};
            }
            out.render_tris.push_back(rt);
            render_sim.check_tri(rt.node);
        }
    }

    if (out.quads.empty()) reject("no complete grid cells produced");
    if (out.render_tris.empty()) reject("no render triangles produced");

    out.partition_build_count = 1;
    return out;
}

} // namespace polymesh::detail::grid_quotient
