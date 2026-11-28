// Copyright 2011-2026 the Polygon Mesh Processing Library developers.
// SPDX-License-Identifier: MIT

// Contract cases for pmp::IntrinsicTransfer.
//
// Every numeric reference below is derived independently of the
// implementation: either from an exact analytic (rational) small example or
// by reassembling the consistent mass matrix directly from the intrinsic
// edge lengths. The accepted tolerances are 1e-9 for nodal values, the
// relative mass-system residual, and per-component integral errors.

#include "task_support/check.h"

#include "pmp/algorithms/intrinsic_transfer.h"

#include <array>
#include <cmath>
#include <limits>
#include <vector>

using namespace pmp;

namespace {

constexpr double kTol = 1e-9;

double heron(double l0, double l1, double l2)
{
    const double s = l0 + l1 + l2;
    const double arg = s * (s - 2.0 * l0) * (s - 2.0 * l1) * (s - 2.0 * l2);
    return 0.25 * std::sqrt(std::max(0.0, arg));
}

double edge_len(const IntrinsicTransfer& t, Vertex a, Vertex b)
{
    return t.edge_length(t.mesh().find_edge(a, b));
}

// Intrinsic area of a current face, independently computed from lengths.
double face_area(const IntrinsicTransfer& t, Face f)
{
    std::array<Vertex, 3> v{};
    int k = 0;
    for (auto x : t.mesh().vertices(f))
        v[k++] = x;
    const double l0 = edge_len(t, v[0], v[1]);
    const double l1 = edge_len(t, v[1], v[2]);
    const double l2 = edge_len(t, v[2], v[0]);
    return heron(l0, l1, l2);
}

// Intrinsic area of the triangle formed by three mutually connected
// vertices, computed directly from its intrinsic edge lengths.
double face_area_at(const IntrinsicTransfer& t, Vertex a, Vertex b,
                    Vertex c)
{
    return heron(edge_len(t, a, b), edge_len(t, b, c), edge_len(t, c, a));
}

// Integral of a nodal P1 field over the current intrinsic surface, evaluated
// independently as the sum of area times the centroid value per triangle.
double field_integral(const IntrinsicTransfer& t,
                      const std::vector<double>& u)
{
    double total = 0.0;
    for (auto f : t.mesh().faces())
    {
        std::array<Vertex, 3> v{};
        int k = 0;
        for (auto x : t.mesh().vertices(f))
            v[k++] = x;
        const double area = face_area(t, f);
        total += area * (u[v[0].idx()] + u[v[1].idx()] + u[v[2].idx()]) / 3.0;
    }
    return total;
}

// Build a diamond: A=(-1,0), B=(1,0), C=(0,1), D=(0,-1), with the A-B
// diagonal present, i.e. triangles (A,B,C) and (A,D,B).
struct Diamond
{
    SurfaceMesh mesh;
    Vertex a, b, c, d;
};

Diamond make_diamond()
{
    Diamond g;
    g.a = g.mesh.add_vertex(Point(-1, 0, 0));
    g.b = g.mesh.add_vertex(Point(1, 0, 0));
    g.c = g.mesh.add_vertex(Point(0, 1, 0));
    g.d = g.mesh.add_vertex(Point(0, -1, 0));
    g.mesh.add_triangle(g.a, g.b, g.c);
    g.mesh.add_triangle(g.a, g.d, g.b);
    return g;
}

} // namespace

// ---------------------------------------------------------------------------
// metric group
// ---------------------------------------------------------------------------

// Initial metric equals the 3D edge lengths; after an intrinsic flip the new
// diagonal carries the unfolded distance, not the 3D chord.
static int metric_unfolding_vs_chord()
{
    // 3D tent: two triangles folded along edge a-c.
    SurfaceMesh m;
    auto a = m.add_vertex(Point(-1, 0, 0));
    auto b = m.add_vertex(Point(0, 1, 0));
    auto c = m.add_vertex(Point(1, 0, 0));
    auto d = m.add_vertex(Point(0, 0, 1));
    m.add_triangle(a, b, c);
    m.add_triangle(a, c, d);

    IntrinsicTransfer t(m);
    const Edge e = m.find_edge(a, c);
    TASK_CHECK(std::abs(t.edge_length(e) - 2.0) < kTol);

    const double chord = norm(m.position(b) - m.position(d));
    TASK_CHECK(std::abs(chord - std::sqrt(2.0)) < kTol);

    TASK_CHECK(t.flip(e));
    // Unfolding produces a planar square: the new diagonal has length 2,
    // which differs from the 3D chord sqrt(2).
    TASK_CHECK(std::abs(t.edge_length(e) - 2.0) < kTol);
    TASK_CHECK(std::abs(t.edge_length(e) - chord) > 0.5);
    // The same edge slot now connects the two former opposite vertices.
    TASK_CHECK(t.mesh().find_edge(b, d) == e);
    // Other quadrilateral sides keep their intrinsic lengths.
    TASK_CHECK(std::abs(edge_len(t, a, b) - std::sqrt(2.0)) < kTol);
    TASK_CHECK(std::abs(edge_len(t, b, c) - std::sqrt(2.0)) < kTol);
    TASK_CHECK(std::abs(edge_len(t, c, d) - std::sqrt(2.0)) < kTol);
    TASK_CHECK(std::abs(edge_len(t, d, a) - std::sqrt(2.0)) < kTol);
    return 0;
}

// A folded (reflex) unfolded quadrilateral cannot be flipped: the new
// diagonal is rejected and mesh, metric and source stay untouched.
static int metric_folded_quadrilateral()
{
    SurfaceMesh m;
    auto a = m.add_vertex(Point(0, 0, 0));
    auto b = m.add_vertex(Point(1, 0, 0));
    auto c = m.add_vertex(Point(-0.5, 0.1, 0));
    auto d = m.add_vertex(Point(0.3, -0.2, 0));
    m.add_triangle(a, b, c);
    m.add_triangle(a, d, b);

    IntrinsicTransfer t(m);
    const Edge e = m.find_edge(a, b);
    const double before = t.edge_length(e);
    const size_t faces_before = t.mesh().n_faces();

    TASK_CHECK(!t.flip(e));
    TASK_CHECK(!t.mesh().find_edge(c, d).is_valid());
    TASK_CHECK(t.mesh().n_faces() == faces_before);
    TASK_CHECK(t.edge_length(e) == before);
    // The shared edge still joins its original endpoints.
    TASK_CHECK(t.mesh().find_edge(a, b).is_valid());
    return 0;
}

// Boundary edges, invalid/deleted handles, and already-present diagonals are
// all rejected without side effects.
static int metric_rejected_handles()
{
    auto g = make_diamond();
    IntrinsicTransfer t(g.mesh);

    TASK_CHECK(!t.flip(Edge()));       // invalid handle
    TASK_CHECK(!t.flip(Edge(99999)));  // out of range
    TASK_CHECK(!t.flip(g.mesh.find_edge(g.a, g.c))); // boundary edge
    TASK_CHECK(!t.flip(g.mesh.find_edge(g.b, g.c))); // boundary edge

    // Existing-diagonal case: connect the two vertices opposite an interior
    // edge by a separate triangle fan, so the flipped diagonal already
    // exists and the flip is rejected topologically.
    SurfaceMesh m2;
    auto p = m2.add_vertex(Point(0, 0, 0));
    auto q = m2.add_vertex(Point(1, 0, 0));
    auto r = m2.add_vertex(Point(0, 1, 0));
    auto s2 = m2.add_vertex(Point(1, 1, 0));
    auto w = m2.add_vertex(Point(2, 0.5, 0));
    m2.add_triangle(p, q, r);
    m2.add_triangle(p, r, s2);
    m2.add_triangle(q, w, s2); // introduces the edge q-s2 (the new diagonal)
    IntrinsicTransfer t2(m2);
    TASK_CHECK(!m2.is_flip_ok(m2.find_edge(p, r)));
    TASK_CHECK(!t2.flip(m2.find_edge(p, r)));

    // Deleted edge.
    SurfaceMesh& mm = const_cast<SurfaceMesh&>(t.mesh());
    const Edge deleted = g.mesh.find_edge(g.b, g.c);
    mm.delete_edge(deleted);
    TASK_CHECK(!t.flip(deleted));
    bool threw = false;
    try
    {
        (void)t.edge_length(deleted);
    }
    catch (const std::invalid_argument&)
    {
        threw = true;
    }
    TASK_CHECK(threw);
    return 0;
}

// Degenerate input triangles, non-triangle meshes, and bad length queries are
// reported as std::invalid_argument.
static int metric_invalid_construction()
{
    SurfaceMesh degenerate;
    auto a = degenerate.add_vertex(Point(0, 0, 0));
    auto b = degenerate.add_vertex(Point(1, 0, 0));
    auto c = degenerate.add_vertex(Point(2, 0, 0));
    degenerate.add_triangle(a, b, c);
    bool threw = false;
    try
    {
        IntrinsicTransfer bad(degenerate);
    }
    catch (const std::invalid_argument&)
    {
        threw = true;
    }
    TASK_CHECK(threw);

    // A quadrilateral mesh is not a triangle mesh.
    SurfaceMesh polygon;
    auto q0 = polygon.add_vertex(Point(0, 0, 0));
    auto q1 = polygon.add_vertex(Point(1, 0, 0));
    auto q2 = polygon.add_vertex(Point(1, 1, 0));
    auto q3 = polygon.add_vertex(Point(0, 1, 0));
    polygon.add_quad(q0, q1, q2, q3);
    TASK_CHECK(!polygon.is_triangle_mesh());
    bool threw_quad = false;
    try
    {
        IntrinsicTransfer bad2(polygon);
    }
    catch (const std::invalid_argument&)
    {
        threw_quad = true;
    }
    TASK_CHECK(threw_quad);

    auto g = make_diamond();
    IntrinsicTransfer t(g.mesh);
    bool threw2 = false;
    try
    {
        (void)t.edge_length(Edge());
    }
    catch (const std::invalid_argument&)
    {
        threw2 = true;
    }
    TASK_CHECK(threw2);
    return 0;
}

// ---------------------------------------------------------------------------
// projection group
// ---------------------------------------------------------------------------

// Analytic reference on the flipped diamond for the non-affine P1 field
// f = x^2 (nodal values A=B=1, C=D=0). Exact rational results:
//   rhs b = (1/4, 1/4, 5/12, 5/12), solution u = (1, 1, 1/2, 1/2),
//   source integral over the two unit-area triangles = 4/3.
static int projection_diamond_analytic()
{
    auto g = make_diamond();
    IntrinsicTransfer t(g.mesh);
    TASK_CHECK(t.flip(g.mesh.find_edge(g.a, g.b)));

    std::vector<double> source(4, 0.0);
    source[g.a.idx()] = 1.0;
    source[g.b.idx()] = 1.0;
    const auto u = t.project(source);

    TASK_CHECK(std::abs(u[g.a.idx()] - 1.0) < kTol);
    TASK_CHECK(std::abs(u[g.b.idx()] - 1.0) < kTol);
    TASK_CHECK(std::abs(u[g.c.idx()] - 0.5) < kTol);
    TASK_CHECK(std::abs(u[g.d.idx()] - 0.5) < kTol);

    // Independently reassemble the 4x4 consistent mass matrix (each new
    // triangle has intrinsic area 1: diagonal A/6, off-diagonal A/12).
    // Ordering A,B,C,D; triangles (C,A,D) and (C,D,B).
    double M[4][4] = {{0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}};
    auto add_tri = [&](int i, int j, int k) {
        for (int x : {i, j, k})
            for (int y : {i, j, k})
                M[x][y] += (x == y ? 1.0 / 6.0 : 1.0 / 12.0);
    };
    add_tri(2, 0, 3); // (C,A,D)
    add_tri(2, 3, 1); // (C,D,B)

    const double b_exact[4] = {0.25, 0.25, 5.0 / 12.0, 5.0 / 12.0};
    double residual = 0.0;
    double bnorm = 0.0;
    for (int i = 0; i < 4; ++i)
    {
        double row = 0.0;
        for (int j = 0; j < 4; ++j)
            row += M[i][j] * u[j];
        residual += (row - b_exact[i]) * (row - b_exact[i]);
        bnorm += b_exact[i] * b_exact[i];
    }
    TASK_CHECK(std::sqrt(residual) / std::sqrt(bnorm) < kTol);

    // Per-component integral equals the exact source integral 4/3.
    TASK_CHECK(std::abs(field_integral(t, u) - 4.0 / 3.0) < kTol);
    return 0;
}

// Constants are preserved and linear fields are reproduced exactly.
static int projection_constant_and_linear()
{
    auto g = make_diamond();
    IntrinsicTransfer t(g.mesh);
    TASK_CHECK(t.flip(g.mesh.find_edge(g.a, g.b)));

    std::vector<double> constant(4, 3.0);
    const auto uc = t.project(constant);
    for (double x : uc)
        TASK_CHECK(std::abs(x - 3.0) < kTol);
    // Total area of the diamond is 2.
    TASK_CHECK(std::abs(field_integral(t, uc) - 6.0) < kTol);

    // f = 2x - 3y + 1, an affine field: L2 projection must be exact.
    std::vector<double> lin(4);
    lin[g.a.idx()] = 2 * (-1) + 1;
    lin[g.b.idx()] = 2 * (1) + 1;
    lin[g.c.idx()] = -3 * (1) + 1;
    lin[g.d.idx()] = -3 * (-1) + 1;
    const auto ul = t.project(lin);
    for (size_t i = 0; i < 4; ++i)
        TASK_CHECK(std::abs(ul[i] - lin[i]) < kTol);
    return 0;
}

// On a generic non-symmetric intrinsic triangulation the solved vector
// satisfies the assembled consistent mass system to a small relative
// residual, and a globally linear field is reproduced node by node.
static int projection_generic_residual()
{
    SurfaceMesh m;
    auto A = m.add_vertex(Point(-1, 0, 0));
    auto B = m.add_vertex(Point(1, 0, 0));
    auto C = m.add_vertex(Point(0, 1, 0));
    auto D = m.add_vertex(Point(0, -1, 0));
    auto O = m.add_vertex(Point(0.13, 0.07, 0));
    m.add_triangle(A, O, C);
    m.add_triangle(O, B, C);
    m.add_triangle(A, D, O);
    m.add_triangle(O, D, B);
    IntrinsicTransfer t(m);
    TASK_CHECK(t.flip(m.find_edge(A, O)));

    // Globally affine field f = 2x - 3y + 1: its L2 projection onto any
    // linear space containing the field is the field itself.
    std::vector<double> s(5);
    for (auto v : m.vertices())
    {
        const auto& p = m.position(v);
        s[v.idx()] = 2.0 * p[0] - 3.0 * p[1] + 1.0;
    }
    const auto u = t.project(s);
    double nodal_err = 0.0;
    for (size_t i = 0; i < 5; ++i)
        nodal_err = std::max(nodal_err, std::abs(u[i] - s[i]));
    TASK_CHECK(nodal_err < kTol);

    // Independently reassemble the consistent mass matrix from intrinsic
    // lengths and check the relative residual M u = b, with b = M s (the
    // exact right-hand side for a field already in the finite-element space).
    const int n = 5;
    std::vector<std::vector<double>> M(n, std::vector<double>(n, 0.0));
    double total_area = 0.0;
    for (auto f : t.mesh().faces())
    {
        std::array<Vertex, 3> v{};
        int k = 0;
        for (auto x : t.mesh().vertices(f))
            v[k++] = x;
        const double area = face_area(t, f);
        total_area += area;
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                M[v[i].idx()][v[j].idx()] +=
                    area * (i == j ? 1.0 / 6.0 : 1.0 / 12.0);
    }
    TASK_CHECK(std::abs(total_area - 2.0) < kTol);

    double residual2 = 0.0;
    double rhs2 = 0.0;
    for (int i = 0; i < n; ++i)
    {
        double mu = 0.0;
        double ms = 0.0;
        for (int j = 0; j < n; ++j)
        {
            mu += M[i][j] * u[j];
            ms += M[i][j] * s[j];
        }
        residual2 += (mu - ms) * (mu - ms);
        rhs2 += ms * ms;
    }
    TASK_CHECK(std::sqrt(residual2) / std::sqrt(rhs2) < kTol);

    // A non-affine field still conserves the independently integrated
    // source integral.
    std::vector<double> q(5);
    for (auto v : m.vertices())
    {
        const auto& p = m.position(v);
        q[v.idx()] = p[0] * p[0] - 0.5 * p[1] * p[1] + 2.0 * p[0];
    }
    double source_integral = 0.0;
    for (auto f : m.faces())
    {
        std::array<Vertex, 3> v{};
        int k = 0;
        for (auto x : m.vertices(f))
            v[k++] = x;
        const double area =
            0.5 * norm(cross(m.position(v[1]) - m.position(v[0]),
                             m.position(v[2]) - m.position(v[0])));
        source_integral +=
            area * (q[v[0].idx()] + q[v[1].idx()] + q[v[2].idx()]) / 3.0;
    }
    const auto uq = t.project(q);
    TASK_CHECK(std::abs(field_integral(t, uq) - source_integral) < kTol);
    return 0;
}

// Bad arguments throw and leave the session usable.
static int projection_bad_arguments()
{
    auto g = make_diamond();
    IntrinsicTransfer t(g.mesh);

    bool threw_size = false;
    try
    {
        (void)t.project(std::vector<double>(3, 1.0));
    }
    catch (const std::invalid_argument&)
    {
        threw_size = true;
    }
    TASK_CHECK(threw_size);

    std::vector<double> bad(4, 1.0);
    bad[g.c.idx()] = std::nan("");
    bool threw_nan = false;
    try
    {
        (void)t.project(bad);
    }
    catch (const std::invalid_argument&)
    {
        threw_nan = true;
    }
    TASK_CHECK(threw_nan);

    bool threw_inf = false;
    bad[g.c.idx()] = std::numeric_limits<double>::infinity();
    try
    {
        (void)t.project(bad);
    }
    catch (const std::invalid_argument&)
    {
        threw_inf = true;
    }
    TASK_CHECK(threw_inf);

    // The session still works after the throws.
    const std::vector<double> one(4, 1.0);
    const auto u = t.project(one);
    for (double x : u)
        TASK_CHECK(std::abs(x - 1.0) < kTol);
    return 0;
}

// ---------------------------------------------------------------------------
// history group
// ---------------------------------------------------------------------------

// Source fragments survive several adjacent flips, the projection keeps
// referring to the initial surface, and flipping every edge back restores
// the original nodal values.
static int history_multi_flip_transfer()
{
    SurfaceMesh m;
    const int N = 3;
    std::vector<std::vector<Vertex>> v(N);
    auto jitter = [](int i, int j) {
        return 0.07 * ((i * 31 + j * 17) % 5 - 2);
    };
    for (int i = 0; i < N; ++i)
        for (int j = 0; j < N; ++j)
            v[i].push_back(
                m.add_vertex(Point(i + jitter(i, j), j + jitter(j, i), 0)));
    for (int i = 0; i + 1 < N; ++i)
        for (int j = 0; j + 1 < N; ++j)
        {
            m.add_triangle(v[i][j], v[i + 1][j], v[i + 1][j + 1]);
            m.add_triangle(v[i][j], v[i + 1][j + 1], v[i][j + 1]);
        }

    IntrinsicTransfer t(m);
    std::vector<double> s(m.vertices_size());
    for (auto x : m.vertices())
    {
        const auto& p = m.position(x);
        s[x.idx()] = p[0] * p[0] + p[1];
    }
    const double source_integral = field_integral(t, t.project(s));

    const Edge e1 = m.find_edge(v[1][0], v[1][1]);
    TASK_CHECK(t.flip(e1));
    Edge e2;
    bool have_second = false;
    for (auto e : t.mesh().edges())
    {
        if (e == e1 || t.mesh().is_boundary(e) || t.mesh().is_deleted(e))
            continue;
        if (t.flip(e))
        {
            e2 = e;
            have_second = true;
            break;
        }
    }
    TASK_CHECK(have_second);

    const auto u = t.project(s);
    TASK_CHECK(std::abs(field_integral(t, u) - source_integral) < kTol);

    // A linear field stays exact even after the two flips.
    std::vector<double> lin(m.vertices_size());
    for (auto x : m.vertices())
        lin[x.idx()] =
            2.0 * m.position(x)[0] - 3.0 * m.position(x)[1] + 1.0;
    const auto ul = t.project(lin);
    double lin_err = 0.0;
    for (size_t i = 0; i < lin.size(); ++i)
        lin_err = std::max(lin_err, std::abs(ul[i] - lin[i]));
    TASK_CHECK(lin_err < kTol);

    // Flip back in reverse order; the initial field is recovered node by node.
    TASK_CHECK(t.flip(e2));
    TASK_CHECK(t.flip(e1));
    const auto back = t.project(s);
    double back_err = 0.0;
    for (auto x : m.vertices())
        back_err = std::max(back_err,
                            std::abs(back[x.idx()] - s[x.idx()]));
    TASK_CHECK(back_err < kTol);
    return 0;
}

// Repeated projections do not accumulate, and the source can be swapped.
static int history_repeated_and_swapped_source()
{
    auto g = make_diamond();
    IntrinsicTransfer t(g.mesh);
    TASK_CHECK(t.flip(g.mesh.find_edge(g.a, g.b)));

    std::vector<double> s1(4, 0.0);
    s1[g.a.idx()] = s1[g.b.idx()] = 1.0;
    const auto u1a = t.project(s1);
    const auto u1b = t.project(s1);
    for (size_t i = 0; i < 4; ++i)
        TASK_CHECK(u1a[i] == u1b[i]);

    // A different source field on the same session; the earlier projection is
    // not fed back in, so a constant still maps to itself.
    const std::vector<double> s2(4, 7.0);
    const auto u2 = t.project(s2);
    for (double x : u2)
        TASK_CHECK(std::abs(x - 7.0) < kTol);

    // Re-projecting the first field still gives the original answer.
    const auto u1c = t.project(s1);
    for (size_t i = 0; i < 4; ++i)
        TASK_CHECK(u1c[i] == u1a[i]);
    return 0;
}

// Flip and immediate flip-back restores the original field exactly.
static int history_flip_back_identity()
{
    auto g = make_diamond();
    IntrinsicTransfer t(g.mesh);
    std::vector<double> s(4, 0.0);
    s[g.a.idx()] = 1.0;
    s[g.b.idx()] = 1.0;

    const Edge e = g.mesh.find_edge(g.a, g.b);
    TASK_CHECK(t.flip(e));
    TASK_CHECK(t.flip(e)); // same slot, diagonal restored

    const auto u = t.project(s);
    TASK_CHECK(std::abs(u[g.a.idx()] - 1.0) < kTol);
    TASK_CHECK(std::abs(u[g.b.idx()] - 1.0) < kTol);
    TASK_CHECK(std::abs(u[g.c.idx()]) < kTol);
    TASK_CHECK(std::abs(u[g.d.idx()]) < kTol);
    return 0;
}

// ---------------------------------------------------------------------------
// state group
// ---------------------------------------------------------------------------

// The session deep-copies the mesh and preserves custom vertex properties;
// mutating the input afterwards has no effect, and flips keep properties and
// vertex identities in place.
static int state_deep_copy_and_properties()
{
    auto g = make_diamond();
    auto tag = g.mesh.add_vertex_property<int>("v:tag", 0);
    tag[g.c] = 42;

    IntrinsicTransfer t(g.mesh);
    g.mesh.position(g.a) = Point(100, 100, 100);
    tag[g.c] = -1;

    TASK_CHECK(norm(t.mesh().position(g.a) - Point(-1, 0, 0)) < 1e-15);
    auto copied = t.mesh().get_vertex_property<int>("v:tag");
    TASK_CHECK(copied[g.c] == 42);

    const size_t n_before = t.mesh().n_vertices();
    const Edge e = g.mesh.find_edge(g.a, g.b);
    TASK_CHECK(t.flip(e));
    TASK_CHECK(t.mesh().n_vertices() == n_before);
    TASK_CHECK(copied[g.c] == 42);
    // Vertex handles and 3D positions are unchanged by the intrinsic flip.
    TASK_CHECK(norm(t.mesh().position(g.c) - Point(0, 1, 0)) < 1e-15);
    return 0;
}

// Deleted slots read back as zero, isolated living vertices keep their input,
// and the array layout follows the initial vertices_size().
static int state_garbage_and_isolated_vertices()
{
    SurfaceMesh m;
    auto z0 = m.add_vertex(Point(20, 20, 0));
    auto z1 = m.add_vertex(Point(21, 20, 0));
    auto z2 = m.add_vertex(Point(20, 21, 0));
    m.add_triangle(z0, z1, z2);

    auto a = m.add_vertex(Point(-1, 0, 0));
    auto b = m.add_vertex(Point(1, 0, 0));
    auto c = m.add_vertex(Point(0, 1, 0));
    auto d = m.add_vertex(Point(0, -1, 0));
    auto iso = m.add_vertex(Point(5, 5, 5));
    m.add_triangle(a, b, c);
    m.add_triangle(a, d, b);
    m.delete_vertex(z0);

    IntrinsicTransfer t(m);
    TASK_CHECK(t.mesh().vertices_size() == 8);

    std::vector<double> s(8, 0.0);
    s[a.idx()] = s[b.idx()] = 1.0;
    s[iso.idx()] = 7.5;
    const auto u = t.project(s);

    TASK_CHECK(u.size() == 8);
    TASK_CHECK(u[z0.idx()] == 0.0); // deleted slot
    TASK_CHECK(u[z1.idx()] == 0.0);
    TASK_CHECK(u[z2.idx()] == 0.0);
    TASK_CHECK(std::abs(u[iso.idx()] - 7.5) < 1e-15);
    // The isolated vertex is not part of any mass system.
    TASK_CHECK(t.mesh().is_isolated(iso));
    return 0;
}

// Multiple disconnected components are solved independently: each keeps its
// own constant, and a non-uniform field conserves its integral per component.
static int state_multi_component_isolation()
{
    SurfaceMesh m;
    auto p0 = m.add_vertex(Point(0, 0, 0));
    auto p1 = m.add_vertex(Point(1, 0, 0));
    auto p2 = m.add_vertex(Point(0, 1, 0));
    m.add_triangle(p0, p1, p2); // component 1, area 1/2

    auto q0 = m.add_vertex(Point(0, 0, 5));
    auto q1 = m.add_vertex(Point(2, 0, 5));
    auto q2 = m.add_vertex(Point(0, 2, 5));
    m.add_triangle(q0, q1, q2); // component 2, area 2

    IntrinsicTransfer t(m);

    // Integral of a nodal P1 field restricted to one triangle.
    auto tri_integral = [&](Vertex x, Vertex y, Vertex z,
                            const std::vector<double>& v) {
        const double area = face_area_at(t, x, y, z);
        return area * (v[x.idx()] + v[y.idx()] + v[z.idx()]) / 3.0;
    };

    // Constant fields are preserved on each component independently.
    std::vector<double> cst(6, 0.0);
    cst[p0.idx()] = cst[p1.idx()] = cst[p2.idx()] = 4.0;
    cst[q0.idx()] = cst[q1.idx()] = cst[q2.idx()] = 9.0;
    const auto uc = t.project(cst);
    TASK_CHECK(std::abs(uc[p0.idx()] - 4.0) < kTol);
    TASK_CHECK(std::abs(uc[p2.idx()] - 4.0) < kTol);
    TASK_CHECK(std::abs(uc[q0.idx()] - 9.0) < kTol);
    TASK_CHECK(std::abs(uc[q2.idx()] - 9.0) < kTol);
    // Per-component integrals: 4 * 1/2 = 2 and 9 * 2 = 18.
    TASK_CHECK(std::abs(tri_integral(p0, p1, p2, uc) - 2.0) < kTol);
    TASK_CHECK(std::abs(tri_integral(q0, q1, q2, uc) - 18.0) < kTol);

    // A non-uniform P1 field: projection on an unchanged mesh is the field
    // itself, and each component's integral is conserved separately.
    std::vector<double> s(6, 0.0);
    s[p0.idx()] = 1.0;
    s[p1.idx()] = 2.0;
    s[p2.idx()] = 3.0;
    s[q0.idx()] = -5.0;
    s[q1.idx()] = 7.0;
    s[q2.idx()] = 11.0;
    const auto u = t.project(s);
    for (size_t i = 0; i < 6; ++i)
        TASK_CHECK(std::abs(u[i] - s[i]) < kTol);
    const double src_p = tri_integral(p0, p1, p2, s);
    const double src_q = tri_integral(q0, q1, q2, s);
    TASK_CHECK(std::abs(tri_integral(p0, p1, p2, u) - src_p) < kTol);
    TASK_CHECK(std::abs(tri_integral(q0, q1, q2, u) - src_q) < kTol);
    TASK_CHECK(std::abs(field_integral(t, u) - (src_p + src_q)) < kTol);
    return 0;
}

// A rejected flip leaves connectivity, metric and source surface unchanged,
// so a subsequent projection is identical to the one before the attempt.
static int state_failed_flip_is_atomic()
{
    SurfaceMesh m;
    auto a = m.add_vertex(Point(0, 0, 0));
    auto b = m.add_vertex(Point(1, 0, 0));
    auto c = m.add_vertex(Point(-0.5, 0.1, 0));
    auto d = m.add_vertex(Point(0.3, -0.2, 0));
    m.add_triangle(a, b, c);
    m.add_triangle(a, d, b);

    IntrinsicTransfer t(m);
    std::vector<double> s(4);
    for (auto v : m.vertices())
        s[v.idx()] = m.position(v)[0] * m.position(v)[0];
    const auto before = t.project(s);

    const Edge e = m.find_edge(a, b);
    const double length_before = t.edge_length(e);
    TASK_CHECK(!t.flip(e));
    TASK_CHECK(t.edge_length(e) == length_before);

    const auto after = t.project(s);
    for (size_t i = 0; i < 4; ++i)
        TASK_CHECK(after[i] == before[i]);
    return 0;
}

// ---------------------------------------------------------------------------
// registration
// ---------------------------------------------------------------------------

const struct task_case task_cases[] = {
    {"metric", "unfolding_vs_chord", metric_unfolding_vs_chord},
    {"metric", "folded_quadrilateral", metric_folded_quadrilateral},
    {"metric", "rejected_handles", metric_rejected_handles},
    {"metric", "invalid_construction", metric_invalid_construction},

    {"projection", "diamond_analytic", projection_diamond_analytic},
    {"projection", "constant_and_linear", projection_constant_and_linear},
    {"projection", "generic_residual", projection_generic_residual},
    {"projection", "bad_arguments", projection_bad_arguments},

    {"history", "multi_flip_transfer", history_multi_flip_transfer},
    {"history", "repeated_and_swapped_source",
     history_repeated_and_swapped_source},
    {"history", "flip_back_identity", history_flip_back_identity},

    {"state", "deep_copy_and_properties", state_deep_copy_and_properties},
    {"state", "garbage_and_isolated_vertices",
     state_garbage_and_isolated_vertices},
    {"state", "multi_component_isolation", state_multi_component_isolation},
    {"state", "failed_flip_is_atomic", state_failed_flip_is_atomic},
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
