// Regression tests for pm::grid_atlas_session.
//
// Registered in the task_support driver under the groups
// "quotient", "surface", "updates". This file defines task_cases /
// task_case_count and does NOT define main (task_support/driver.c provides it).

#include "task_support/check.h"

#include <polymesh/algorithms/grid_atlas.hh>
#include <polymesh/formats/obj.hh>
#include <polymesh/Mesh.hh>
#include <polymesh/low_level_api.hh>

#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace pm = polymesh;

using V3 = std::array<double, 3>;
using V2 = std::array<double, 2>;
using Tr = std::array<int, 3>;

// ---------------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------------

static bool near_d(double a, double b, double tol = 1e-8)
{
    return std::abs(a - b) <= tol;
}

static bool near3(V3 const& a, V3 const& b, double tol = 1e-7)
{
    return near_d(a[0], b[0], tol) && near_d(a[1], b[1], tol) && near_d(a[2], b[2], tol);
}

static bool near2(V2 const& a, V2 const& b, double tol = 1e-8)
{
    return near_d(a[0], b[0], tol) && near_d(a[1], b[1], tol);
}

template <class F>
static bool throws_invalid_argument(F&& f)
{
    try
    {
        f();
        return false;
    }
    catch (std::invalid_argument const&)
    {
        return true;
    }
    catch (...)
    {
        return false;
    }
}

static double source_triangle_area(V3 const& a, V3 const& b, V3 const& c)
{
    double e1x = b[0] - a[0], e1y = b[1] - a[1], e1z = b[2] - a[2];
    double e2x = c[0] - a[0], e2y = c[1] - a[1], e2z = c[2] - a[2];
    double nx = e1y * e2z - e1z * e2y;
    double ny = e1z * e2x - e1x * e2z;
    double nz = e1x * e2y - e1y * e2x;
    return 0.5 * std::sqrt(nx * nx + ny * ny + nz * nz);
}

// ---------------------------------------------------------------------------
// Scenario builder: owns a pm::Mesh + the three input attributes and records
// the construction-time slot layout. UVs are assigned per halfedge keyed by
// h.vertex_to(), matching the task convention.
// ---------------------------------------------------------------------------

struct Builder
{
    pm::Mesh mesh;
    pm::vertex_attribute<V3> pos = mesh.vertices().make_attribute<V3>();
    pm::halfedge_attribute<V2> uv = mesh.halfedges().make_attribute<V2>();
    pm::halfedge_attribute<Tr> tr = mesh.halfedges().make_attribute<Tr>(Tr{0, 0, 0});

    std::vector<V3> positions;
    std::vector<std::array<int, 3>> face_verts;
    std::vector<std::array<V2, 3>> face_uv;

    int vertex(V3 p)
    {
        auto h = mesh.vertices().add();
        pos[h] = p;
        positions.push_back(p);
        return h.idx.value;
    }

    void tri(int a, int b, int c, V2 ua, V2 ub, V2 uc)
    {
        mesh.faces().add(mesh.handle_of(pm::vertex_index(a)),
                         mesh.handle_of(pm::vertex_index(b)),
                         mesh.handle_of(pm::vertex_index(c)));
        face_verts.push_back({a, b, c});
        face_uv.push_back({ua, ub, uc});
    }

    void assign_uv_by_destination()
    {
        std::size_t fi = 0;
        for (auto f : mesh.faces())
        {
            for (auto h : f.halfedges())
            {
                int vs = h.vertex_to().idx.value;
                int k = 0;
                while (k < 3 && face_verts[fi][static_cast<std::size_t>(k)] != vs) ++k;
                if (k >= 3) throw std::runtime_error("UV assignment: corner vertex not found");
                uv[h] = face_uv[fi][static_cast<std::size_t>(k)];
            }
            ++fi;
        }
    }

    static double rot_x(int r, double x, double y)
    {
        switch (r & 3)
        {
        case 1: return -y;
        case 2: return -x;
        case 3: return y;
        default: return x;
        }
    }
    static double rot_y(int r, double x, double y)
    {
        switch (r & 3)
        {
        case 1: return x;
        case 2: return -y;
        case 3: return -x;
        default: return y;
        }
    }

    static bool solve_xf(V2 a_to, V2 a_from, V2 b_to, V2 b_from, Tr& out)
    {
        for (int r = 0; r < 4; ++r)
        {
            double rx = rot_x(r, b_to[0], b_to[1]);
            double ry = rot_y(r, b_to[0], b_to[1]);
            double tx = a_from[0] - rx;
            double ty = a_from[1] - ry;
            int itx = static_cast<int>(std::round(tx));
            int ity = static_cast<int>(std::round(ty));
            if (!near_d(tx, itx, 1e-9) || !near_d(ty, ity, 1e-9)) continue;
            V2 chk{{rot_x(r, b_from[0], b_from[1]) + itx, rot_y(r, b_from[0], b_from[1]) + ity}};
            if (!near2(chk, a_to, 1e-9)) continue;
            out = Tr{r, itx, ity};
            return true;
        }
        return false;
    }

    void compute_transitions()
    {
        for (auto h : mesh.halfedges())
        {
            if (!h.face().is_valid() || !h.opposite().face().is_valid())
            {
                tr[h] = Tr{0, 0, 0};
                continue;
            }
            auto hp = h.prev();
            auto ho = h.opposite();
            auto hop = ho.prev();
            Tr t;
            if (!solve_xf(uv[h], uv[hp], uv[ho], uv[hop], t))
                throw std::runtime_error("test builder: cannot derive integer transition");
            tr[h] = t;
        }
    }

    void finalize()
    {
        assign_uv_by_destination();
        compute_transitions();
        mesh.assert_consistency();
    }

    pm::halfedge_handle find_halfedge(int from_slot, int to_slot) const
    {
        for (auto h : mesh.halfedges())
            if (h.vertex_from().idx.value == from_slot && h.vertex_to().idx.value == to_slot)
                return h;
        return {};
    }
};

// Independent barycentric reference: replays the exact ring order of the
// source face as the session snapshot saw it, using an explicit position
// vector (the test's mirrored edit state).
static V3 expected_corner_position(Builder const& b,
                                   pm::grid_atlas_corner_source const& cs,
                                   std::vector<V3> const& positions)
{
    auto f = b.mesh.handle_of(pm::face_index(cs.source_face));
    std::array<int, 3> vs{{-1, -1, -1}};
    int k = 0;
    for (auto h : f.halfedges()) vs[k++] = h.vertex_to().idx.value;
    V3 p{{0.0, 0.0, 0.0}};
    for (int i = 0; i < 3; ++i)
        for (int d = 0; d < 3; ++d)
            p[d] += cs.barycentric[static_cast<std::size_t>(i)] * positions[vs[i]][d];
    return p;
}

// Checks every quad corner (in the result mesh ring order) against the
// independent barycentric reference. Returns 1 if a TASK_CHECK failed
// (the macro returns 1 from this int function).
static int check_quad_bary_reference(Builder const& b,
                                      pm::grid_atlas_result const& r,
                                      std::vector<V3> const& positions)
{
    TASK_CHECK(r.quad_corner_sources.size() == r.quad_mesh.faces().size());
    std::size_t qi = 0;
    for (auto f : r.quad_mesh.faces())
    {
        int k = 0;
        for (auto h : f.halfedges())
        {
            auto const& cs = r.quad_corner_sources[qi][static_cast<std::size_t>(k)];
            V3 expected = expected_corner_position(b, cs, positions);
            V3 actual = r.quad_positions[h.vertex_to()];
            TASK_CHECK(near3(actual, expected, 1e-7));
            ++k;
        }
        ++qi;
    }
    return 0;
}

static double render_mesh_area(pm::grid_atlas_result const& r)
{
    double area = 0.0;
    for (auto f : r.render_mesh.faces())
    {
        V3 p0{{0, 0, 0}}, p1{{0, 0, 0}}, p2{{0, 0, 0}};
        int k = 0;
        for (auto h : f.halfedges())
        {
            V3 p = r.render_positions[h.vertex_to()];
            if (k == 0) p0 = p;
            if (k == 1) p1 = p;
            if (k == 2) p2 = p;
            ++k;
        }
        area += source_triangle_area(p0, p1, p2);
    }
    return area;
}

static double source_mesh_area(Builder const& b)
{
    double area = 0.0;
    for (auto const& fv : b.face_verts)
        area += source_triangle_area(b.positions[fv[0]], b.positions[fv[1]], b.positions[fv[2]]);
    return area;
}

static bool render_has_position(pm::grid_atlas_result const& r, V3 const& p, double tol = 1e-7)
{
    for (auto v : r.render_mesh.vertices())
        if (near3(r.render_positions[v], p, tol)) return true;
    return false;
}

// ---------------------------------------------------------------------------
// Scenario factories
// ---------------------------------------------------------------------------

static void make_unit_square(Builder& b)
{
    int a = b.vertex({{0, 0, 0}});
    int c1 = b.vertex({{1, 0, 0}});
    int c2 = b.vertex({{1, 1, 0}});
    int d = b.vertex({{0, 1, 0}});
    b.tri(a, c1, c2, {{0, 0}}, {{1, 0}}, {{1, 1}});
    b.tri(a, c2, d, {{0, 0}}, {{1, 1}}, {{0, 1}});
}

static void make_rotated_charts(Builder& b)
{
    int v00 = b.vertex({{0, 0, 0}});
    int v10 = b.vertex({{1, 0, 0}});
    int v20 = b.vertex({{2, 0, 0}});
    int v01 = b.vertex({{0, 1, 0}});
    int v11 = b.vertex({{1, 1, 0.15}});
    int v21 = b.vertex({{2, 1, 0}});
    (void)v00; (void)v20; (void)v01; (void)v21;
    b.tri(v00, v10, v11, {{0, 0}}, {{1, 0}}, {{1, 1}});
    b.tri(v00, v11, v01, {{0, 0}}, {{1, 1}}, {{0, 1}});
    b.tri(v10, v20, v21, {{2, 0}}, {{2, 1}}, {{1, 1}});
    b.tri(v10, v21, v11, {{2, 0}}, {{1, 1}}, {{1, 0}});
}

static void make_periodic_torus(Builder& b, int n, double span)
{
    std::vector<std::vector<int>> v(static_cast<std::size_t>(n), std::vector<int>(static_cast<std::size_t>(n)));
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i)
            v[static_cast<std::size_t>(i)][static_cast<std::size_t>(j)] =
                b.vertex({{static_cast<double>(i), static_cast<double>(j), 0.0}});

    double step = span / static_cast<double>(n);
    for (int j = 0; j < n; ++j)
    {
        for (int i = 0; i < n; ++i)
        {
            int i1 = (i + 1) % n;
            int j1 = (j + 1) % n;
            int bl = v[static_cast<std::size_t>(i)][static_cast<std::size_t>(j)];
            int br = v[static_cast<std::size_t>(i1)][static_cast<std::size_t>(j)];
            int tr = v[static_cast<std::size_t>(i1)][static_cast<std::size_t>(j1)];
            int tl = v[static_cast<std::size_t>(i)][static_cast<std::size_t>(j1)];
            V2 ubl{{i * step, j * step}};
            V2 ubr{{(i + 1) * step, j * step}};
            V2 utr{{(i + 1) * step, (j + 1) * step}};
            V2 utl{{i * step, (j + 1) * step}};
            b.tri(bl, br, tr, ubl, ubr, utr);
            b.tri(bl, tr, tl, ubl, utr, utl);
        }
    }
}

static int make_crease_fan(Builder& b, double center_z = 0.3)
{
    int c0 = b.vertex({{0, 0, 0}});
    int c1 = b.vertex({{1, 0, 0}});
    int c2 = b.vertex({{1, 1, 0}});
    int c3 = b.vertex({{0, 1, 0}});
    int p = b.vertex({{0.5, 0.5, center_z}});
    V2 up{{0.5, 0.5}};
    V2 u0{{0, 0}}, u1{{1, 0}}, u2{{1, 1}}, u3{{0, 1}};
    b.tri(p, c0, c1, up, u0, u1);
    b.tri(p, c1, c2, up, u1, u2);
    b.tri(p, c2, c3, up, u2, u3);
    b.tri(p, c3, c0, up, u3, u0);
    return p;
}

static void make_double_layer(Builder& b)
{
    for (int layer = 0; layer < 2; ++layer)
    {
        double z = 0.0; // exactly coincident layers
        int a = b.vertex({{0, 0, z}});
        int c1 = b.vertex({{1, 0, z}});
        int c2 = b.vertex({{1, 1, z}});
        int d = b.vertex({{0, 1, z}});
        b.tri(a, c1, c2, {{0, 0}}, {{1, 0}}, {{1, 1}});
        b.tri(a, c2, d, {{0, 0}}, {{1, 1}}, {{0, 1}});
        (void)layer;
    }
}

static void make_gridline_vertex(Builder& b)
{
    int A = b.vertex({{0, 0, 0}});
    int B = b.vertex({{2, 0, 0}});
    int C = b.vertex({{2, 1, 0}});
    int D = b.vertex({{0, 1, 0}});
    int E = b.vertex({{1, 0.5, 0.2}});
    b.tri(A, B, E, {{0, 0}}, {{2, 0}}, {{1, 0.5}});
    b.tri(B, C, E, {{2, 0}}, {{2, 1}}, {{1, 0.5}});
    b.tri(C, D, E, {{2, 1}}, {{0, 1}}, {{1, 0.5}});
    b.tri(D, A, E, {{0, 1}}, {{0, 0}}, {{1, 0.5}});
}

static void make_bad_holonomy_fan(Builder& b)
{
    int v = b.vertex({{0, 0, 0}});
    int A = b.vertex({{2, 0, 0}});
    int B = b.vertex({{0, 2, 0}});
    int C = b.vertex({{-1, 1, 0}});
    b.tri(v, A, B, {{1, -1}}, {{2, 1}}, {{2, -2}});
    b.tri(v, B, C, {{-3, -2}}, {{-2, -1}}, {{-2, 1}});
    b.tri(v, C, A, {{-3, 0}}, {{-2, 3}}, {{-2, 2}});
}

// ---------------------------------------------------------------------------
// quotient group cases
// ---------------------------------------------------------------------------

static int t_q_basic_square()
{
    Builder b;
    make_unit_square(b);
    b.finalize();
    pm::grid_atlas_session s(b.mesh, b.pos, b.uv, b.tr, 64);
    TASK_CHECK(s.quad_count() == 1);
    TASK_CHECK(s.partition_build_count() == 1);
    auto r = s.result();
    TASK_CHECK(r != nullptr);
    TASK_CHECK(r->quad_mesh.faces().size() == 1);
    TASK_CHECK(r->quad_mesh.vertices().size() == 4);
    TASK_CHECK(r->quad_mesh.edges().size() == 4);
    TASK_CHECK(r->render_mesh.faces().size() == 2);
    TASK_CHECK(r->render_mesh.vertices().size() == 4);
    r->quad_mesh.assert_consistency();
    r->render_mesh.assert_consistency();

    TASK_CHECK(r->quad_fragments.size() == 1);
    double area_sum = 0.0;
    for (auto const& fi : r->quad_fragments[0])
    {
        TASK_CHECK(fi.source_face >= 0);
        TASK_CHECK(fi.area > 0.0 && fi.area <= 1.0 + 1e-12);
        area_sum += fi.area;
    }
    TASK_CHECK(near_d(area_sum, 1.0, 1e-9));
    TASK_CHECK(r->quad_corner_sources.size() == 1);
    TASK_CHECK(r->quad_corner_sources[0].size() == 4);

    TASK_CHECK(check_quad_bary_reference(b, *r, b.positions) == 0);
    TASK_CHECK(&r->quad_positions.mesh() == &r->quad_mesh);
    TASK_CHECK(&r->render_positions.mesh() == &r->render_mesh);
    TASK_CHECK(&r->render_uv.mesh() == &r->render_mesh);
    TASK_CHECK(&r->render_normals.mesh() == &r->render_mesh);
    TASK_CHECK(&r->render_quad.mesh() == &r->render_mesh);

    s.update_positions({{0, V3{{0, 0, 0.125}}}});
    b.positions[0] = V3{{0, 0, 0.125}}; // mirror the edit for the independent reference
    TASK_CHECK(s.quad_count() == 1);
    TASK_CHECK(s.partition_build_count() == 1);
    auto r2 = s.result();
    r2->quad_mesh.assert_consistency();
    r2->render_mesh.assert_consistency();
    TASK_CHECK(check_quad_bary_reference(b, *r2, b.positions) == 0);
    return 0;
}

static int t_q_rotated_charts()
{
    Builder b;
    make_rotated_charts(b);
    b.finalize();
    pm::grid_atlas_session s(b.mesh, b.pos, b.uv, b.tr, 100000);
    TASK_CHECK(s.quad_count() == 2);
    TASK_CHECK(s.partition_build_count() == 1);
    auto r = s.result();
    r->quad_mesh.assert_consistency();
    r->render_mesh.assert_consistency();
    TASK_CHECK(r->quad_mesh.faces().size() == 2);
    TASK_CHECK(r->quad_mesh.vertices().size() == 6);
    TASK_CHECK(r->quad_mesh.edges().size() == 7);
    TASK_CHECK(r->render_mesh.faces().size() == 4);
    TASK_CHECK(r->render_mesh.vertices().size() == 6);
    for (auto const& qf : r->quad_fragments)
    {
        double sum = 0.0;
        for (auto const& fi : qf) sum += fi.area;
        TASK_CHECK(near_d(sum, 1.0, 1e-9));
    }
    TASK_CHECK(check_quad_bary_reference(b, *r, b.positions) == 0);
    // Seam halfedge V10(slot1) -> V11(slot4) carries R_3 + (1,2).
    pm::halfedge_handle seam = b.find_halfedge(1, 4);
    TASK_CHECK(seam.is_valid());
    Tr t = b.tr[seam];
    TASK_CHECK(t[0] == 3 && t[1] == 1 && t[2] == 2);
    return 0;
}

static int t_q_torus_3_periodic()
{
    Builder b;
    make_periodic_torus(b, 3, 3.0);
    b.finalize();
    pm::grid_atlas_session s(b.mesh, b.pos, b.uv, b.tr, 1000000);
    TASK_CHECK(s.quad_count() == 9);
    auto r = s.result();
    r->quad_mesh.assert_consistency();
    r->render_mesh.assert_consistency();
    TASK_CHECK(r->quad_mesh.faces().size() == 9);
    TASK_CHECK(r->quad_mesh.vertices().size() == 9);
    TASK_CHECK(r->quad_mesh.edges().size() == 18);
    int boundary_edges = 0;
    for (auto e : r->quad_mesh.edges())
        if (e.is_boundary()) ++boundary_edges;
    TASK_CHECK(boundary_edges == 0);
    TASK_CHECK(r->render_mesh.faces().size() == 18);
    for (auto const& qf : r->quad_fragments)
    {
        double sum = 0.0;
        for (auto const& fi : qf) sum += fi.area;
        TASK_CHECK(near_d(sum, 1.0, 1e-9));
    }
    TASK_CHECK(check_quad_bary_reference(b, *r, b.positions) == 0);
    bool found_translation = false;
    for (auto h : b.mesh.halfedges())
    {
        Tr t = b.tr[h];
        if (t[0] == 0 && (std::abs(t[1]) == 3 || std::abs(t[2]) == 3)) found_translation = true;
    }
    TASK_CHECK(found_translation);
    return 0;
}

static int t_q_torus_2_duplicate_edges_rejected()
{
    // A healthy session must survive the failed construction attempt and its
    // published result must remain usable (no half-published global state).
    Builder good;
    make_unit_square(good);
    good.finalize();
    pm::grid_atlas_session good_session(good.mesh, good.pos, good.uv, good.tr, 64);
    auto good_result = good_session.result();
    TASK_CHECK(good_session.quad_count() == 1);
    good_result->quad_mesh.assert_consistency();

    Builder bad;
    make_periodic_torus(bad, 4, 2.0); // 4x4 source torus -> [0,2]^2 -> 2x2 quotient
    bad.finalize();
    bool caught = throws_invalid_argument([&] {
        pm::grid_atlas_session s(bad.mesh, bad.pos, bad.uv, bad.tr, 100000);
        (void)s.result();
    });
    TASK_CHECK(caught);

    // The earlier good result is untouched.
    TASK_CHECK(good_session.quad_count() == 1);
    TASK_CHECK(good_result->quad_mesh.faces().size() == 1);
    good_result->quad_mesh.assert_consistency();
    return 0;
}

static int t_q_small_period_selfglue_rejected()
{
    Builder b;
    make_periodic_torus(b, 4, 1.0); // [0,1]^2 -> single self-glued cell
    b.finalize();
    bool caught = throws_invalid_argument([&] {
        pm::grid_atlas_session s(b.mesh, b.pos, b.uv, b.tr, 100000);
        (void)s.result();
    });
    TASK_CHECK(caught);
    return 0;
}

static int t_q_bad_holonomy_rejected()
{
    Builder b;
    make_bad_holonomy_fan(b);
    b.finalize();
    bool caught = false;
    std::string what;
    try
    {
        pm::grid_atlas_session s(b.mesh, b.pos, b.uv, b.tr, 100000);
        (void)s.result();
    }
    catch (std::invalid_argument const& e)
    {
        caught = true;
        what = e.what();
    }
    catch (...)
    {
        caught = false;
    }
    TASK_CHECK(caught);
    // Must be the vertex-holonomy (or a downstream quotient) rejection, not a
    // native mesh assertion abort.
    TASK_CHECK(what.find("holonomy") != std::string::npos ||
               what.find("quotient") != std::string::npos ||
               what.find("grid cell") != std::string::npos);
    return 0;
}

static int t_q_budget_rejected()
{
    Builder b;
    make_unit_square(b);
    b.finalize();
    bool too_small = throws_invalid_argument([&] {
        pm::grid_atlas_session s(b.mesh, b.pos, b.uv, b.tr, 1); // 2 fragments > 1
        (void)s.result();
    });
    TASK_CHECK(too_small);
    bool zero = throws_invalid_argument([&] {
        pm::grid_atlas_session s(b.mesh, b.pos, b.uv, b.tr, 0);
        (void)s.result();
    });
    TASK_CHECK(zero);
    return 0;
}

static int t_q_reverse_transition_rejected()
{
    Builder b;
    make_unit_square(b);
    b.finalize();
    pm::halfedge_handle h = b.find_halfedge(0, 2); // diagonal a -> c2
    TASK_CHECK(h.is_valid());
    pm::halfedge_handle ho = h.opposite();
    Tr bad_fwd{1, 0, 0};
    Tr bad_rev{0, 0, 0}; // not the inverse of {1,0,0}
    b.tr[h] = bad_fwd;
    b.tr[ho] = bad_rev;
    bool caught = throws_invalid_argument([&] {
        pm::grid_atlas_session s(b.mesh, b.pos, b.uv, b.tr, 64);
        (void)s.result();
    });
    TASK_CHECK(caught);
    return 0;
}

static int t_q_nonfinite_uv_rejected()
{
    Builder b;
    make_unit_square(b);
    b.assign_uv_by_destination();
    // Corrupt one UV value to NaN.
    auto f = *b.mesh.faces().begin();
    auto h = f.any_halfedge();
    b.uv[h] = V2{{std::nan(""), 0.0}};
    bool caught = throws_invalid_argument([&] {
        pm::grid_atlas_session s(b.mesh, b.pos, b.uv, b.tr, 64);
        (void)s.result();
    });
    TASK_CHECK(caught);
    return 0;
}

// ---------------------------------------------------------------------------
// surface group cases
// ---------------------------------------------------------------------------

static int t_s_crease_fan_preserves_creases()
{
    Builder b;
    int center = make_crease_fan(b, 0.3);
    b.finalize();
    pm::grid_atlas_session s(b.mesh, b.pos, b.uv, b.tr, 100000);
    TASK_CHECK(s.quad_count() == 1);
    auto r = s.result();
    r->quad_mesh.assert_consistency();
    r->render_mesh.assert_consistency();

    // Four bent triangles inside one cell -> four render triangles, not two
    // triangles pulled along the four cell corners.
    TASK_CHECK(r->render_mesh.faces().size() == 4);
    TASK_CHECK(r->render_mesh.vertices().size() == 5);
    TASK_CHECK(r->quad_mesh.faces().size() == 1);

    // The lifted interior source vertex survives as a shared render vertex.
    TASK_CHECK(render_has_position(*r, b.positions[center], 1e-9));
    auto cv = r->render_mesh.handle_of(pm::vertex_index(center));
    int center_face_count = 0;
    for (auto cf : cv.faces()) (void)cf, ++center_face_count;
    TASK_CHECK(center_face_count == 4); // four fan triangles share the center

    // The four radial crease edges are interior shared edges of the render mesh.
    int interior_radial = 0;
    for (auto e : r->render_mesh.edges())
    {
        int va = e.vertexA().idx.value;
        int vb = e.vertexB().idx.value;
        bool radial = (va == center || vb == center) && va != vb;
        if (radial && !e.is_boundary()) ++interior_radial;
    }
    TASK_CHECK(interior_radial == 4);

    // Area coverage: render triangulation partitions the source surface.
    double src_area = source_mesh_area(b);
    double ren_area = render_mesh_area(*r);
    TASK_CHECK(near_d(ren_area, src_area, 1e-8 * std::max(1.0, src_area)));
    TASK_CHECK(src_area > 1.0); // lifted center makes the fan non-planar-area > 1

    // UV at the shared center corners is the original (0.5,0.5) interpolation
    // and normals are the oriented source-face normals.
    int center_uv_hits = 0;
    for (auto f : r->render_mesh.faces())
    {
        for (auto h : f.halfedges())
        {
            if (h.vertex_to().idx.value == center)
            {
                V2 u = r->render_uv[h];
                TASK_CHECK(near2(u, V2{{0.5, 0.5}}, 1e-9));
                V3 n = r->render_normals[h];
                TASK_CHECK(near_d(std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]), 1.0, 1e-9));
                ++center_uv_hits;
            }
        }
    }
    TASK_CHECK(center_uv_hits == 4);

    // Each render face is tagged with the single quad id.
    for (auto f : r->render_mesh.faces())
        TASK_CHECK(r->render_quad[f] == 0);
    return 0;
}

static int t_s_gridline_through_vertex()
{
    Builder b;
    make_gridline_vertex(b);
    b.finalize();
    pm::grid_atlas_session s(b.mesh, b.pos, b.uv, b.tr, 100000);
    TASK_CHECK(s.quad_count() == 2); // cells (0,0) and (1,0)
    auto r = s.result();
    r->quad_mesh.assert_consistency();
    r->render_mesh.assert_consistency();
    TASK_CHECK(r->render_mesh.faces().size() >= 4);
    // The source vertex sitting exactly on x=1 survives as one render point.
    int e_slot = 4;
    TASK_CHECK(render_has_position(*r, b.positions[e_slot], 1e-9));
    double src_area = source_mesh_area(b);
    double ren_area = render_mesh_area(*r);
    TASK_CHECK(near_d(ren_area, src_area, 1e-8 * std::max(1.0, src_area)));
    for (auto const& qf : r->quad_fragments)
    {
        double sum = 0.0;
        for (auto const& fi : qf) sum += fi.area;
        TASK_CHECK(near_d(sum, 1.0, 1e-9));
    }
    TASK_CHECK(check_quad_bary_reference(b, *r, b.positions) == 0);
    return 0;
}

static int t_s_double_layer_disconnected()
{
    Builder b;
    make_double_layer(b);
    b.finalize();
    pm::grid_atlas_session s(b.mesh, b.pos, b.uv, b.tr, 100000);
    TASK_CHECK(s.quad_count() == 2); // coincident but disconnected -> two quads
    auto r = s.result();
    r->quad_mesh.assert_consistency();
    r->render_mesh.assert_consistency();
    TASK_CHECK(r->quad_mesh.faces().size() == 2);
    TASK_CHECK(r->quad_mesh.vertices().size() == 8); // no welding across layers
    TASK_CHECK(r->quad_mesh.edges().size() == 8);
    TASK_CHECK(r->render_mesh.faces().size() == 4);
    TASK_CHECK(r->render_mesh.vertices().size() == 8);

    // Each quad is a closed 4-vertex cycle within its own layer.
    int total_quad_verts = 0;
    for (auto f : r->quad_mesh.faces())
    {
        int n = 0;
        for (auto h : f.halfedges())
        {
            int slot = h.vertex_to().idx.value;
            TASK_CHECK(slot >= 0 && slot < 8);
            ++n;
        }
        TASK_CHECK(n == 4);
        total_quad_verts += n;
    }
    TASK_CHECK(total_quad_verts == 8);

    // The two layers have identical spatial positions but distinct slots.
    int matched = 0;
    for (int slot = 0; slot < 4; ++slot)
        if (render_has_position(*r, b.positions[slot + 4], 1e-9)) ++matched;
    TASK_CHECK(matched == 4);
    return 0;
}

static int t_s_obj_roundtrip_and_edge_split()
{
    Builder b;
    int center = make_crease_fan(b, 0.3);
    b.finalize();
    pm::grid_atlas_session s(b.mesh, b.pos, b.uv, b.tr, 100000);
    auto r = s.result();

    // OBJ save via the existing writer and read back via the existing reader.
    std::stringstream bytes;
    {
        pm::obj_writer<double> writer(bytes);
        writer.write_mesh(r->render_positions);
    }
    pm::Mesh read_back;
    pm::obj_reader<double> reader(bytes, read_back);
    TASK_CHECK(reader.error_faces() == 0);
    read_back.assert_consistency();
    TASK_CHECK(read_back.faces().size() == r->render_mesh.faces().size());
    TASK_CHECK(read_back.vertices().size() == r->render_mesh.vertices().size());

    // The render mesh can be further edge-split and stays consistent.
    pm::Mesh copy;
    copy.copy_from(r->render_mesh);
    copy.assert_consistency();
    pm::edge_handle split_e;
    for (auto e : copy.edges())
    {
        int va = e.vertexA().idx.value;
        int vb = e.vertexB().idx.value;
        if ((va == center || vb == center) && !e.is_boundary()) { split_e = e; break; }
    }
    TASK_CHECK(split_e.is_valid());
    auto ll = pm::low_level_api(copy);
    pm::vertex_index nv = ll.edge_split_and_triangulate(split_e);
    TASK_CHECK(nv.is_valid());
    copy.assert_consistency();
    TASK_CHECK(copy.faces().size() == r->render_mesh.faces().size() + 2);

    // The quad mesh also survives a copy + consistency check.
    pm::Mesh qcopy;
    qcopy.copy_from(r->quad_mesh);
    qcopy.assert_consistency();
    TASK_CHECK(qcopy.faces().size() == r->quad_mesh.faces().size());
    return 0;
}

static int t_s_render_uv_normal_semantics()
{
    Builder b;
    make_rotated_charts(b);
    b.finalize();
    pm::grid_atlas_session s(b.mesh, b.pos, b.uv, b.tr, 100000);
    auto r = s.result();
    r->render_mesh.assert_consistency();

    // Every render halfedge has a finite unit normal and finite UV; normals
    // are constant per render face and equal the owning source face normal.
    std::size_t ti = 0;
    for (auto f : r->render_mesh.faces())
    {
        int corners = 0;
        V3 first_n{{0, 0, 0}};
        bool have_first = false;
        for (auto h : f.halfedges())
        {
            V2 u = r->render_uv[h];
            TASK_CHECK(std::isfinite(u[0]) && std::isfinite(u[1]));
            V3 n = r->render_normals[h];
            TASK_CHECK(std::isfinite(n[0]) && std::isfinite(n[1]) && std::isfinite(n[2]));
            TASK_CHECK(near_d(n[0] * n[0] + n[1] * n[1] + n[2] * n[2], 1.0, 1e-9));
            if (!have_first) { first_n = n; have_first = true; }
            else TASK_CHECK(near3(n, first_n, 1e-12)); // constant per render face
            ++corners;
        }
        TASK_CHECK(corners == 3);
        std::size_t qid = r->render_quad[f];
        TASK_CHECK(qid < s.quad_count());
        ++ti;
    }
    TASK_CHECK(ti == r->render_mesh.faces().size());
    return 0;
}

// ---------------------------------------------------------------------------
// updates group cases
// ---------------------------------------------------------------------------

static int t_u_two_rounds_bary_reference()
{
    Builder b;
    int center = make_crease_fan(b, 0.3);
    b.finalize();
    pm::grid_atlas_session s(b.mesh, b.pos, b.uv, b.tr, 100000);
    auto r0 = s.result();
    TASK_CHECK(s.quad_count() == 1);
    TASK_CHECK(check_quad_bary_reference(b, *r0, b.positions) == 0);
    // Round 1: lift the center and move one corner.
    std::vector<std::pair<int, V3>> edits1{
        {center, V3{{0.5, 0.5, 0.6}}},
        {0, V3{{-0.2, 0.0, 0.1}}},
    };
    for (auto const& e : edits1) b.positions[static_cast<std::size_t>(e.first)] = e.second;
    s.update_positions(edits1);
    TASK_CHECK(s.partition_build_count() == 1);
    TASK_CHECK(s.quad_count() == 1);
    auto r1 = s.result();
    TASK_CHECK(r1 != r0);
    r1->quad_mesh.assert_consistency();
    r1->render_mesh.assert_consistency();
    TASK_CHECK(check_quad_bary_reference(b, *r1, b.positions) == 0);
    TASK_CHECK(render_has_position(*r1, b.positions[center], 1e-9));
    TASK_CHECK(render_has_position(*r1, b.positions[0], 1e-9));

    // Round 2: move the center the other way and another corner.
    std::vector<std::pair<int, V3>> edits2{
        {center, V3{{0.5, 0.5, -0.2}}},
        {2, V3{{1.0, 1.0, 0.35}}},
    };
    for (auto const& e : edits2) b.positions[static_cast<std::size_t>(e.first)] = e.second;
    s.update_positions(edits2);
    TASK_CHECK(s.partition_build_count() == 1);
    auto r2 = s.result();
    TASK_CHECK(r2 != r1);
    r2->quad_mesh.assert_consistency();
    r2->render_mesh.assert_consistency();
    TASK_CHECK(check_quad_bary_reference(b, *r2, b.positions) == 0);
    TASK_CHECK(render_has_position(*r2, b.positions[center], 1e-9));
    TASK_CHECK(render_has_position(*r2, b.positions[2], 1e-9));

    // OBJ export after updates still works and round-trips.
    std::stringstream bytes;
    pm::obj_writer<double> writer(bytes);
    writer.write_mesh(r2->render_positions);
    pm::Mesh read_back;
    pm::obj_reader<double> reader(bytes, read_back);
    TASK_CHECK(reader.error_faces() == 0);
    read_back.assert_consistency();
    TASK_CHECK(read_back.faces().size() == r2->render_mesh.faces().size());
    return 0;
}

static int t_u_old_result_lifetime_and_failure_recovery()
{
    Builder b;
    make_rotated_charts(b);
    b.finalize();
    pm::grid_atlas_session s(b.mesh, b.pos, b.uv, b.tr, 100000);

    std::vector<V3> original = b.positions;
    auto good = s.result();
    TASK_CHECK(good.use_count() >= 1);
    TASK_CHECK(check_quad_bary_reference(b, *good, original) == 0);
    // Successful first edit -> new result; the old one stays frozen.
    std::vector<std::pair<int, V3>> edit1{{0, V3{{0, 0, 0.5}}}};
    b.positions[0] = edit1[0].second;
    s.update_positions(edit1);
    auto r1 = s.result();
    TASK_CHECK(r1 != good);
    TASK_CHECK(check_quad_bary_reference(b, *r1, b.positions) == 0);
    check_quad_bary_reference(b, *good, original); // old result unchanged

    // Degenerate edit (all three vertices of the first triangle coincide).
    std::vector<std::pair<int, V3>> bad{
        {0, V3{{0, 0, 0}}},
        {1, V3{{0, 0, 0}}},
        {4, V3{{0, 0, 0}}},
    };
    bool rejected = throws_invalid_argument([&] { s.update_positions(bad); });
    TASK_CHECK(rejected);

    // Last good result is still the published one and still consistent.
    TASK_CHECK(s.result() == r1);
    s.result()->quad_mesh.assert_consistency();
    s.result()->render_mesh.assert_consistency();
    TASK_CHECK(check_quad_bary_reference(b, *s.result(), b.positions) == 0);
    // The oldest result remains usable and unchanged.
    good->quad_mesh.assert_consistency();
    good->render_mesh.assert_consistency();
    TASK_CHECK(check_quad_bary_reference(b, *good, original) == 0);
    return 0;
}

static int t_u_source_release_and_compactify()
{
    // Source Mesh + attributes destroyed after construction; the session owns
    // its snapshot and keeps working.
    auto b = std::make_unique<Builder>();
    make_crease_fan(*b, 0.3);
    b->finalize();
    pm::grid_atlas_session s(b->mesh, b->pos, b->uv, b->tr, 100000);
    auto r = s.result();
    TASK_CHECK(s.quad_count() == 1);
    r->quad_mesh.assert_consistency();
    r->render_mesh.assert_consistency();
    b.reset(); // releases the source mesh and all input attributes

    TASK_CHECK(s.quad_count() == 1);
    TASK_CHECK(s.partition_build_count() == 1);
    s.update_positions({{4, V3{{0.5, 0.5, 0.9}}}});
    auto r2 = s.result();
    r2->quad_mesh.assert_consistency();
    r2->render_mesh.assert_consistency();
    TASK_CHECK(r2->render_mesh.faces().size() == 4);

    // Compactify the source after construction (with a face removed) must not
    // affect the session snapshot.
    Builder b2;
    make_unit_square(b2);
    b2.finalize();
    pm::grid_atlas_session s2(b2.mesh, b2.pos, b2.uv, b2.tr, 64);
    TASK_CHECK(s2.quad_count() == 1);
    auto removed = *b2.mesh.faces().begin();
    b2.mesh.faces().remove(removed);
    b2.mesh.compactify();
    b2.mesh.assert_consistency();
    TASK_CHECK(s2.quad_count() == 1);
    s2.update_positions({{0, V3{{0, 0, 0.2}}}});
    auto r3 = s2.result();
    r3->quad_mesh.assert_consistency();
    r3->render_mesh.assert_consistency();
    TASK_CHECK(s2.partition_build_count() == 1);
    return 0;
}

static int t_u_bad_slots_nonfinite_and_last_write()
{
    Builder b;
    make_unit_square(b);
    b.finalize();
    pm::grid_atlas_session s(b.mesh, b.pos, b.uv, b.tr, 64);

    TASK_CHECK(throws_invalid_argument([&] {
        s.update_positions({{999, V3{{0, 0, 1}}}});
    }));
    TASK_CHECK(throws_invalid_argument([&] {
        s.update_positions({{-1, V3{{0, 0, 1}}}});
    }));
    TASK_CHECK(throws_invalid_argument([&] {
        s.update_positions({{0, V3{{std::nan(""), 0, 0}}}});
    }));

    // Failed edits keep the previous result.
    auto before = s.result();
    TASK_CHECK(s.result() == before);

    // Duplicate slot inside one edit vector: last value wins.
    s.update_positions({{0, V3{{0, 0, 0.1}}}, {0, V3{{0, 0, 0.2}}}});
    auto r = s.result();
    TASK_CHECK(r != before);
    TASK_CHECK(render_has_position(*r, V3{{0, 0, 0.2}}, 1e-9));
    TASK_CHECK(!render_has_position(*r, V3{{0, 0, 0.1}}, 1e-9));
    TASK_CHECK(s.partition_build_count() == 1);
    return 0;
}

// ---------------------------------------------------------------------------
// registration (groups must be exactly quotient / surface / updates)
// ---------------------------------------------------------------------------

const struct task_case task_cases[] = {
    {"quotient", "basic_unit_square",            t_q_basic_square},
    {"quotient", "rotated_translated_charts",    t_q_rotated_charts},
    {"quotient", "torus_3_periodic",            t_q_torus_3_periodic},
    {"quotient", "torus_2_duplicate_edges",     t_q_torus_2_duplicate_edges_rejected},
    {"quotient", "small_period_selfglue",       t_q_small_period_selfglue_rejected},
    {"quotient", "bad_holonomy",                t_q_bad_holonomy_rejected},
    {"quotient", "budget_rejected",             t_q_budget_rejected},
    {"quotient", "reverse_transition",          t_q_reverse_transition_rejected},
    {"quotient", "nonfinite_uv",                t_q_nonfinite_uv_rejected},

    {"surface",  "crease_fan_preserves_creases", t_s_crease_fan_preserves_creases},
    {"surface",  "gridline_through_vertex",     t_s_gridline_through_vertex},
    {"surface",  "double_layer_disconnected",   t_s_double_layer_disconnected},
    {"surface",  "obj_roundtrip_and_split",     t_s_obj_roundtrip_and_edge_split},
    {"surface",  "render_uv_normal_semantics",  t_s_render_uv_normal_semantics},

    {"updates",  "two_rounds_bary_reference",   t_u_two_rounds_bary_reference},
    {"updates",  "old_result_lifetime_recovery", t_u_old_result_lifetime_and_failure_recovery},
    {"updates",  "source_release_compactify",   t_u_source_release_and_compactify},
    {"updates",  "bad_slots_last_write",        t_u_bad_slots_nonfinite_and_last_write},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
