// Copyright 2026 the Polygon Mesh Processing Library developers.
// SPDX-License-Identifier: MIT

// Contract tests for the intrinsic edge-flip editing session
// (pmp::IntrinsicTransfer). Numerical assertions are cross-checked against
// independently derived analytic formulas and a self-contained planar
// overlay reference (Sutherland-Hodgman clipping, exact centroid second
// moments, dense Gaussian elimination), never against the production code.

#include "task_support/check.h"

#include <array>
#include <cmath>
#include <limits>
#include <vector>

#include "pmp/algorithms/intrinsic_transfer.h"

using namespace pmp;

namespace {

constexpr double kEps = 1e-9;

double relerr(double got, double expected)
{
    return std::abs(got - expected) /
           std::max(1.0, std::abs(expected));
}

// ---------------------------------------------------------------------------
// Independent planar reference for planar meshes only. It works directly in
// the true 2D coordinates, bypassing every intrinsic-unfolding routine.
// ---------------------------------------------------------------------------
struct V2
{
    double x, y;
};

V2 operator+(const V2& a, const V2& b) { return {a.x + b.x, a.y + b.y}; }
V2 operator-(const V2& a, const V2& b) { return {a.x - b.x, a.y - b.y}; }
V2 operator*(const V2& a, double s) { return {a.x * s, a.y * s}; }

double cross(const V2& a, const V2& b) { return a.x * b.y - a.y * b.x; }
double orient(const V2& a, const V2& b, const V2& c)
{
    return cross(b - a, c - a);
}

std::array<double, 3> bary(const V2& p, const std::array<V2, 3>& t)
{
    const double d = orient(t[0], t[1], t[2]);
    return {orient(p, t[1], t[2]) / d, orient(t[0], p, t[2]) / d,
            orient(t[0], t[1], p) / d};
}

struct Affine
{
    double value;
    V2 grad;
};

std::array<Affine, 3> fit_hats(const V2& c, const std::array<V2, 3>& t)
{
    const V2 ex{1, 0}, ey{0, 1};
    const auto w0 = bary(c, t);
    const auto wx = bary(c + ex, t);
    const auto wy = bary(c + ey, t);
    std::array<Affine, 3> r;
    for (int i = 0; i < 3; ++i)
        r[i] = {w0[i], {wx[i] - w0[i], wy[i] - w0[i]}};
    return r;
}

std::vector<V2> clip(std::vector<V2> poly, const V2& s, const V2& t)
{
    std::vector<V2> out;
    const auto inside = [&](const V2& p) {
        return orient(s, t, p) >= -1e-12;
    };
    const auto intersect = [&](const V2& a, const V2& b) {
        const double r = orient(s, t, a) /
                         (orient(s, t, a) - orient(s, t, b));
        return a + (b - a) * r;
    };
    for (std::size_t i = 0; i < poly.size(); ++i)
    {
        const V2& a = poly[i];
        const V2& b = poly[(i + 1) % poly.size()];
        const bool ia = inside(a), ib = inside(b);
        if (ia && ib)
            out.push_back(b);
        else if (ia && !ib)
            out.push_back(intersect(a, b));
        else if (!ia && ib)
        {
            out.push_back(intersect(a, b));
            out.push_back(b);
        }
    }
    return out;
}

std::vector<double> dense_solve(std::vector<std::vector<double>> A,
                                std::vector<double> b)
{
    const int n = (int)A.size();
    for (int col = 0; col < n; ++col)
    {
        int piv = col;
        for (int r = col + 1; r < n; ++r)
            if (std::abs(A[r][col]) > std::abs(A[piv][col]))
                piv = r;
        std::swap(A[piv], A[col]);
        std::swap(b[piv], b[col]);
        for (int r = col + 1; r < n; ++r)
        {
            const double f = A[r][col] / A[col][col];
            for (int k = col; k < n; ++k)
                A[r][k] -= f * A[col][k];
            b[r] -= f * b[col];
        }
    }
    std::vector<double> x(n, 0.0);
    for (int i = n - 1; i >= 0; --i)
    {
        double s = b[i];
        for (int j = i + 1; j < n; ++j)
            s -= A[i][j] * x[j];
        x[i] = s / A[i][i];
    }
    return x;
}

// Independent L2 projection on a planar mesh whose vertices carry true 2D
// coordinates. current_tris/source_tris are index triples.
struct PlanarReference
{
    std::vector<V2> points;
    std::vector<std::array<int, 3>> source_tris;
    std::vector<std::array<int, 3>> current_tris;
    std::vector<double> field;

    std::vector<double> solve(std::vector<double>& mass_diag_out,
                              double& residual_out) const
    {
        const int n = (int)points.size();
        std::vector<std::vector<double>> M(n, std::vector<double>(n, 0.0));
        std::vector<double> b(n, 0.0);

        for (const auto& ct : current_tris)
        {
            std::array<V2, 3> cur{points[ct[0]], points[ct[1]],
                                  points[ct[2]]};
            for (const auto& st0 : source_tris)
            {
                auto st = st0;
                std::array<V2, 3> src{points[st[0]], points[st[1]],
                                      points[st[2]]};
                if (orient(src[0], src[1], src[2]) < 0)
                {
                    std::swap(src[1], src[2]);
                    std::swap(st[1], st[2]);
                }
                std::vector<V2> poly{cur[0], cur[1], cur[2]};
                for (int k = 0; k < 3; ++k)
                    poly = clip(std::move(poly), src[k], src[(k + 1) % 3]);
                if (poly.size() < 3)
                    continue;
                for (std::size_t k = 1; k + 1 < poly.size(); ++k)
                {
                    std::array<V2, 3> tri{poly[0], poly[k], poly[k + 1]};
                    const double A = 0.5 * std::abs(
                                              orient(tri[0], tri[1], tri[2]));
                    if (A <= 1e-16)
                        continue;
                    const V2 c = (tri[0] + tri[1] + tri[2]) * (1.0 / 3.0);
                    V2 sxx{0, 0};
                    double cxx = 0, cxy = 0, cyy = 0;
                    for (const auto& p : tri)
                    {
                        const V2 d = p - c;
                        cxx += d.x * d.x;
                        cxy += d.x * d.y;
                        cyy += d.y * d.y;
                    }
                    cxx /= 12.0;
                    cxy /= 12.0;
                    cyy /= 12.0;
                    (void)sxx;

                    const auto hats = fit_hats(c, cur);
                    const auto sh = fit_hats(c, src);
                    Affine sf{0, {0, 0}};
                    for (int q = 0; q < 3; ++q)
                    {
                        sf.value += field[st[q]] * sh[q].value;
                        sf.grad = sf.grad + sh[q].grad * field[st[q]];
                    }
                    for (int i = 0; i < 3; ++i)
                    {
                        b[ct[i]] += A * (hats[i].value * sf.value +
                                         hats[i].grad.x *
                                             (cxx * sf.grad.x +
                                              cxy * sf.grad.y) +
                                         hats[i].grad.y *
                                             (cxy * sf.grad.x +
                                              cyy * sf.grad.y));
                        for (int j = 0; j < 3; ++j)
                            M[ct[i]][ct[j]] += A * (
                                hats[i].value * hats[j].value +
                                hats[i].grad.x *
                                    (cxx * hats[j].grad.x +
                                     cxy * hats[j].grad.y) +
                                hats[i].grad.y *
                                    (cxy * hats[j].grad.x +
                                     cyy * hats[j].grad.y));
                    }
                }
            }
        }

        const auto u = dense_solve(M, b);
        double rn = 0, bn = 0;
        for (int i = 0; i < n; ++i)
        {
            double s = -b[i];
            for (int j = 0; j < n; ++j)
                s += M[i][j] * u[j];
            rn += s * s;
            bn += b[i] * b[i];
        }
        residual_out = std::sqrt(rn) / std::sqrt(bn);
        mass_diag_out.assign(n, 0.0);
        for (int i = 0; i < n; ++i)
            mass_diag_out[i] = M[i][i];
        return u;
    }
};

SurfaceMesh make_diamond()
{
    SurfaceMesh m;
    auto a = m.add_vertex(Point(-1, 0, 0));
    auto b = m.add_vertex(Point(0, 1, 0));
    auto c = m.add_vertex(Point(1, 0, 0));
    auto d = m.add_vertex(Point(0, 0, 1));
    m.add_triangle(a, b, c);
    m.add_triangle(a, c, d);
    return m;
}

SurfaceMesh make_grid()
{
    const double coords[3][3][2] = {
        {{0.0, 0.0}, {1.1, 0.2}, {2.3, 0.0}},
        {{0.4, 1.2}, {1.3, 1.0}, {2.1, 1.3}},
        {{-0.1, 2.2}, {1.0, 2.1}, {2.2, 2.3}}};
    SurfaceMesh m;
    std::vector<std::vector<Vertex>> v(3, std::vector<Vertex>(3));
    for (int j = 0; j < 3; ++j)
        for (int i = 0; i < 3; ++i)
            v[i][j] = m.add_vertex(
                Point(coords[i][j][0], coords[i][j][1], 0.0));
    for (int j = 0; j < 2; ++j)
        for (int i = 0; i < 2; ++i)
        {
            m.add_triangle(v[i][j], v[i + 1][j], v[i + 1][j + 1]);
            m.add_triangle(v[i][j], v[i + 1][j + 1], v[i][j + 1]);
        }
    return m;
}

std::vector<std::array<int, 3>> face_triples(const SurfaceMesh& m)
{
    std::vector<std::array<int, 3>> out;
    for (auto f : m.faces())
    {
        std::array<int, 3> t;
        int k = 0;
        for (auto vx : m.vertices(f))
            t[k++] = (int)vx.idx();
        out.push_back(t);
    }
    return out;
}

} // namespace

// ---------------------------------------------------------------------------
// metric group
// ---------------------------------------------------------------------------
static int metric_intrinsic_lengths_and_rejected_flips()
{
    SurfaceMesh m = make_diamond();
    IntrinsicTransfer it(m);

    // initial metric equals the three-dimensional edge lengths
    for (auto e : m.edges())
    {
        const double chord =
            norm(m.position(m.vertex(e, 0)) - m.position(m.vertex(e, 1)));
        TASK_CHECK(relerr(it.edge_length(e), chord) < kEps);
    }

    const Vertex a(0), b(1), c(2), d(3);
    const Edge inner = it.mesh().find_edge(a, c);

    // unfolded diagonal is exactly 2, never the ambient chord sqrt(2)
    TASK_CHECK(it.flip(inner));
    const double chord = norm(m.position(b) - m.position(d));
    TASK_CHECK(relerr(it.edge_length(inner), 2.0) < kEps);
    TASK_CHECK(std::abs(it.edge_length(inner) - chord) > 0.1);
    // the edge slot is reused for the new diagonal b-d
    TASK_CHECK(it.mesh().find_edge(b, d) == inner);
    TASK_CHECK(!it.mesh().find_edge(a, c).is_valid());

    // boundary edges cannot flip and keep their length
    const Edge boundary = it.mesh().find_edge(a, b);
    TASK_CHECK(it.mesh().is_boundary(boundary));
    const double blen = it.edge_length(boundary);
    TASK_CHECK(!it.flip(boundary));
    TASK_CHECK(relerr(it.edge_length(boundary), blen) < kEps);

    // invalid and default-constructed handles are rejected
    TASK_CHECK(!it.flip(Edge()));
    TASK_CHECK(!it.flip(Edge(999999)));
    bool threw = false;
    try
    {
        (void)it.edge_length(Edge(999999));
    }
    catch (const std::invalid_argument&)
    {
        threw = true;
    }
    TASK_CHECK(threw);

    // the edge b-d is now present and occupies the reused edge slot
    TASK_CHECK(it.mesh().find_edge(b, d).is_valid());
    TASK_CHECK(std::abs(it.edge_length(inner) - 2.0) < kEps);
    return 0;
}

static int metric_reflex_quadrilateral_rejected()
{
    // concave (reflex) but non-degenerate quadrilateral
    SurfaceMesh m;
    auto A = m.add_vertex(Point(0, 0, 0));
    auto B = m.add_vertex(Point(4, 0, 0));
    auto C = m.add_vertex(Point(-1, 1, 0));
    auto D = m.add_vertex(Point(-1, -1, 0));
    m.add_triangle(A, B, C);
    m.add_triangle(B, A, D);
    IntrinsicTransfer it(m);

    const Edge e = m.find_edge(A, B);
    const double len = it.edge_length(e);
    TASK_CHECK(!it.flip(e));
    TASK_CHECK(relerr(it.edge_length(e), len) < kEps);
    TASK_CHECK(it.mesh().n_faces() == 2 && it.mesh().n_edges() == 5);

    // closed tetrahedral patch: the opposite diagonal 1-3 already exists,
    // so flipping edge 0-2 must be refused
    SurfaceMesh tet;
    auto t0 = tet.add_vertex(Point(0, 0, 0));
    auto t1 = tet.add_vertex(Point(1, 0, 0));
    auto t2 = tet.add_vertex(Point(0, 1, 0));
    auto t3 = tet.add_vertex(Point(0, 0, 1));
    tet.add_triangle(t0, t1, t2);
    tet.add_triangle(t0, t2, t3);
    tet.add_triangle(t0, t3, t1);
    tet.add_triangle(t1, t3, t2);
    IntrinsicTransfer titt(tet);
    const Edge e02 = tet.find_edge(t0, t2);
    TASK_CHECK(tet.find_edge(t1, t3).is_valid());
    TASK_CHECK(!titt.flip(e02));
    TASK_CHECK(tet.find_edge(t0, t2).is_valid());
    return 0;
}

static int metric_vertex_and_property_identity_preserved()
{
    SurfaceMesh m = make_diamond();
    auto vtag = m.add_vertex_property<int>("v:weight", 0);
    for (auto vx : m.vertices())
        vtag[vx] = (int)vx.idx() + 100;
    auto etag = m.add_edge_property<double>("e:weight", 2.5);
    auto ftag = m.add_face_property<int>("f:weight", 7);

    IntrinsicTransfer it(m);
    const Edge e = it.mesh().find_edge(Vertex(0), Vertex(2));
    it.flip(e);

    // no vertex slot changes; positions and custom vertex data are intact
    TASK_CHECK(it.mesh().n_vertices() == 4);
    for (auto vx : it.mesh().vertices())
    {
        TASK_CHECK(norm(it.mesh().position(vx) - m.position(vx)) < 1e-15);
        TASK_CHECK(it.mesh().get_vertex_property<int>("v:weight")[vx] ==
                   (int)vx.idx() + 100);
    }
    TASK_CHECK(it.mesh().has_edge_property("e:weight"));
    TASK_CHECK(it.mesh().has_face_property("f:weight"));
    TASK_CHECK(std::abs(it.mesh().get_edge_property<double>("e:weight")[e] -
                        2.5) < 1e-15);
    TASK_CHECK(it.mesh().get_face_property<int>("f:weight")[
                   *it.mesh().faces_begin()] == 7);
    return 0;
}

// ---------------------------------------------------------------------------
// projection group
// ---------------------------------------------------------------------------
static int projection_matches_independent_planar_reference()
{
    SurfaceMesh m = make_grid();
    const auto source_tris = face_triples(m);
    IntrinsicTransfer it(m);
    it.flip(it.mesh().find_edge(Vertex(4), Vertex(0)));
    it.flip(it.mesh().find_edge(Vertex(4), Vertex(8)));

    std::vector<double> field(m.vertices_size());
    PlanarReference ref;
    ref.points.resize(m.vertices_size());
    for (auto vx : m.vertices())
    {
        const double x = m.position(vx)[0], y = m.position(vx)[1];
        field[vx.idx()] = x * x + 0.7 * y * y - 0.4 * x * y + 1.3;
        ref.points[vx.idx()] = {x, y};
    }
    ref.source_tris = source_tris;
    ref.current_tris = face_triples(it.mesh());
    ref.field = field;

    double residual = 0;
    std::vector<double> mass_diag;
    const auto expected = ref.solve(mass_diag, residual);
    TASK_CHECK(residual < kEps); // independent system consistency
    (void)mass_diag;

    const auto got = it.project(field);
    TASK_CHECK(got.size() == m.vertices_size());
    for (std::size_t i = 0; i < got.size(); ++i)
        TASK_CHECK(relerr(got[i], expected[i]) < kEps);
    return 0;
}

static int projection_conserves_per_component_integral()
{
    SurfaceMesh m = make_diamond();
    IntrinsicTransfer it(m);
    it.flip(it.mesh().find_edge(Vertex(0), Vertex(2)));

    const std::vector<double> field{1, 2, 3, 5};
    const auto u = it.project(field);

    // intrinsic total area: two triangles of area 1 each
    auto heron = [](double x, double y, double z) {
        const double s = (x + y + z) / 2;
        return std::sqrt(std::max(0.0, s * (s - x) * (s - y) * (s - z)));
    };
    double source_integral = 0, projected_integral = 0;
    for (auto f : m.faces())
    {
        std::vector<Vertex> sv(m.vertices(f).begin(), m.vertices(f).end());
        double ls[3];
        int k = 0;
        for (auto vx : sv)
            for (auto wx : sv)
                if (wx.idx() > vx.idx())
                    ls[k++] = norm(m.position(vx) - m.position(wx));
        const double A = heron(ls[0], ls[1], ls[2]);
        source_integral += A * (field[sv[0].idx()] + field[sv[1].idx()] +
                                field[sv[2].idx()]) /
                           3.0;
    }
    for (auto f : it.mesh().faces())
    {
        std::vector<Vertex> cv(it.mesh().vertices(f).begin(),
                               it.mesh().vertices(f).end());
        const double A =
            heron(it.edge_length(it.mesh().find_edge(cv[0], cv[1])),
                  it.edge_length(it.mesh().find_edge(cv[1], cv[2])),
                  it.edge_length(it.mesh().find_edge(cv[2], cv[0])));
        projected_integral +=
            A * (u[cv[0].idx()] + u[cv[1].idx()] + u[cv[2].idx()]) / 3.0;
    }
    TASK_CHECK(relerr(projected_integral, source_integral) < kEps);

    // a constant field is reproduced exactly at every live vertex
    const auto one = it.project(
        std::vector<double>(m.vertices_size(), 1.0));
    for (auto vx : it.mesh().vertices())
        TASK_CHECK(std::abs(one[vx.idx()] - 1.0) < kEps);
    return 0;
}

static int projection_deleted_slots_and_isolated_vertices()
{
    SurfaceMesh m = make_diamond();
    const auto iso = m.add_vertex(Point(9, 9, 9));
    const auto dx = m.add_vertex(Point(3, 3, 3));
    const auto dy = m.add_vertex(Point(4, 3, 3));
    const auto dz = m.add_vertex(Point(3, 4, 3));
    const auto df = m.add_triangle(dx, dy, dz);
    m.delete_face(df);
    m.delete_vertex(dx);
    m.delete_vertex(dy);
    m.delete_vertex(dz);
    const auto slots = m.vertices_size();

    IntrinsicTransfer it(m);
    std::vector<double> field(slots, 1.0);
    field[iso.idx()] = 3.5;
    const auto u = it.project(field);

    TASK_CHECK(u.size() == slots);
    TASK_CHECK(std::abs(u[iso.idx()] - 3.5) < kEps);
    for (std::size_t i = 0; i < slots; ++i)
        if (it.mesh().is_deleted(Vertex((IndexType)i)))
            TASK_CHECK(u[i] == 0.0);
    for (auto vx : it.mesh().vertices())
        if (!it.mesh().is_isolated(vx))
            TASK_CHECK(std::abs(u[vx.idx()] - 1.0) < kEps);
    return 0;
}

// ---------------------------------------------------------------------------
// history group
// ---------------------------------------------------------------------------
static int history_multiple_adjacent_flips_and_flip_back()
{
    SurfaceMesh m = make_grid();
    const auto source_tris = face_triples(m);
    IntrinsicTransfer it(m);
    const std::pair<int, int> flips[] = {{4, 0}, {4, 8}, {4, 5}};
    for (auto [x, y] : flips)
    {
        Edge e = it.mesh().find_edge(Vertex(x), Vertex(y));
        if (e.is_valid())
            TASK_CHECK(it.flip(e));
    }

    // transfer still matches the independent reference after several flips
    std::vector<double> field(m.vertices_size());
    PlanarReference ref;
    ref.points.resize(m.vertices_size());
    for (auto vx : m.vertices())
    {
        const double x = m.position(vx)[0], y = m.position(vx)[1];
        field[vx.idx()] = x * x - 0.3 * y * y + 0.8 * x * y - 0.6;
        ref.points[vx.idx()] = {x, y};
    }
    ref.source_tris = source_tris;
    ref.current_tris = face_triples(it.mesh());
    ref.field = field;
    double residual = 0;
    std::vector<double> diag;
    const auto expected = ref.solve(diag, residual);
    TASK_CHECK(residual < kEps);
    const auto got = it.project(field);
    for (std::size_t i = 0; i < got.size(); ++i)
        TASK_CHECK(relerr(got[i], expected[i]) < kEps);

    // flip every current internal edge back by reflecting the sequence;
    // the original field must be recovered exactly (P1 reproduction)
    const std::pair<int, int> backs[] = {{1, 7}, {5, 7}, {1, 3}};
    for (auto [x, y] : backs)
    {
        Edge e = it.mesh().find_edge(Vertex(x), Vertex(y));
        if (e.is_valid())
            TASK_CHECK(it.flip(e));
    }
    const auto restored = it.project(field);
    double maxerr = 0;
    for (auto vx : m.vertices())
        maxerr = std::max(maxerr,
                          std::abs(restored[vx.idx()] - field[vx.idx()]));
    TASK_CHECK(maxerr < kEps);
    return 0;
}

static int history_repeated_projection_does_not_accumulate()
{
    SurfaceMesh m = make_diamond();
    IntrinsicTransfer it(m);
    it.flip(it.mesh().find_edge(Vertex(0), Vertex(2)));
    const auto n = m.vertices_size();

    std::vector<double> f1(n), f2(n);
    for (auto vx : m.vertices())
    {
        const auto& p = m.position(vx);
        f1[vx.idx()] = p[0] + 2 * p[1] - p[2];
        f2[vx.idx()] = p[0] * p[0] + 1.0;
    }
    const auto u1a = it.project(f1);
    const auto u2 = it.project(f2);
    const auto u1b = it.project(f1);
    for (std::size_t i = 0; i < n; ++i)
    {
        TASK_CHECK(std::abs(u1a[i] - u1b[i]) < kEps);
        TASK_CHECK(std::abs(u2[i] - u1a[i]) > 1e-6 ||
                   std::abs(f2[i] - f1[i]) < 1e-12);
    }
    return 0;
}

// ---------------------------------------------------------------------------
// state group
// ---------------------------------------------------------------------------
static int state_deep_copy_isolation_and_components()
{
    SurfaceMesh m = make_diamond();
    auto tag = m.add_vertex_property<int>("v:tag", 0);
    for (auto vx : m.vertices())
        tag[vx] = (int)vx.idx() + 1;

    // second, disconnected component
    const auto wa = m.add_vertex(Point(5, 5, 0));
    const auto wb = m.add_vertex(Point(6, 5, 0));
    const auto wc = m.add_vertex(Point(5, 6, 0));
    m.add_triangle(wa, wb, wc);
    const auto iso = m.add_vertex(Point(9, 9, 9));

    IntrinsicTransfer it(m);
    m.position(Vertex(0)) = Point(100, 100, 100); // mutate the source
    tag[Vertex(1)] = -99;

    TASK_CHECK(norm(it.mesh().position(Vertex(0)) - Point(-1, 0, 0)) <
               1e-15);
    TASK_CHECK(it.mesh().get_vertex_property<int>("v:tag")[Vertex(1)] == 2);
    TASK_CHECK(it.mesh().n_vertices() == m.n_vertices());

    // the two face-bearing components are conserved independently
    std::vector<double> field(m.vertices_size(), 0.0);
    field[wa.idx()] = 2;
    field[wb.idx()] = 4;
    field[wc.idx()] = 6;
    field[iso.idx()] = 8;
    const auto u = it.project(field);
    const double component_integral =
        0.5 / 3.0 * (u[wa.idx()] + u[wb.idx()] + u[wc.idx()]);
    TASK_CHECK(relerr(component_integral, 0.5 / 3.0 * 12.0) < kEps);
    TASK_CHECK(std::abs(u[iso.idx()] - 8.0) < kEps);
    for (auto vx : it.mesh().vertices())
        if (vx.idx() < 4)
            TASK_CHECK(std::abs(u[vx.idx()]) < kEps);
    return 0;
}

static int state_exception_safety_and_invalid_construction()
{
    SurfaceMesh m = make_diamond();
    IntrinsicTransfer it(m);

    bool threw = false;
    try
    {
        it.project(std::vector<double>(m.vertices_size() - 1, 1.0));
    }
    catch (const std::invalid_argument&)
    {
        threw = true;
    }
    TASK_CHECK(threw);

    const auto n = m.vertices_size();
    std::vector<double> bad(n, 1.0);
    bad[2] = std::numeric_limits<double>::infinity();
    threw = false;
    try
    {
        it.project(bad);
    }
    catch (const std::invalid_argument&)
    {
        threw = true;
    }
    TASK_CHECK(threw);
    bad[2] = std::nan("");
    threw = false;
    try
    {
        it.project(bad);
    }
    catch (const std::invalid_argument&)
    {
        threw = true;
    }
    TASK_CHECK(threw);

    // the session remains usable after the exceptions
    const auto good = it.project(std::vector<double>(n, 1.0));
    for (double x : good)
        TASK_CHECK(std::abs(x - 1.0) < kEps);

    // degenerate (collinear) input is refused at construction
    bool cthrew = false;
    try
    {
        SurfaceMesh deg;
        auto x = deg.add_vertex(Point(0, 0, 0));
        auto y = deg.add_vertex(Point(1, 0, 0));
        auto z = deg.add_vertex(Point(2, 0, 0));
        deg.add_triangle(x, y, z);
        IntrinsicTransfer dit(deg);
    }
    catch (const std::invalid_argument&)
    {
        cthrew = true;
    }
    TASK_CHECK(cthrew);

    // a non-triangle mesh is refused at construction
    bool qthrew = false;
    try
    {
        SurfaceMesh quad;
        auto q0 = quad.add_vertex(Point(0, 0, 0));
        auto q1 = quad.add_vertex(Point(1, 0, 0));
        auto q2 = quad.add_vertex(Point(1, 1, 0));
        auto q3 = quad.add_vertex(Point(0, 1, 0));
        quad.add_quad(q0, q1, q2, q3);
        IntrinsicTransfer qit(quad);
    }
    catch (const std::invalid_argument&)
    {
        qthrew = true;
    }
    TASK_CHECK(qthrew);
    return 0;
}

// ---------------------------------------------------------------------------
// registration
// ---------------------------------------------------------------------------
const task_case task_cases[] = {
    {"metric", "intrinsic_lengths_and_rejected_flips",
     metric_intrinsic_lengths_and_rejected_flips},
    {"metric", "reflex_quadrilateral_rejected",
     metric_reflex_quadrilateral_rejected},
    {"metric", "vertex_and_property_identity_preserved",
     metric_vertex_and_property_identity_preserved},
    {"projection", "matches_independent_planar_reference",
     projection_matches_independent_planar_reference},
    {"projection", "conserves_per_component_integral",
     projection_conserves_per_component_integral},
    {"projection", "deleted_slots_and_isolated_vertices",
     projection_deleted_slots_and_isolated_vertices},
    {"history", "multiple_adjacent_flips_and_flip_back",
     history_multiple_adjacent_flips_and_flip_back},
    {"history", "repeated_projection_does_not_accumulate",
     history_repeated_projection_does_not_accumulate},
    {"state", "deep_copy_isolation_and_components",
     state_deep_copy_isolation_and_components},
    {"state", "exception_safety_and_invalid_construction",
     state_exception_safety_and_invalid_construction},
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
