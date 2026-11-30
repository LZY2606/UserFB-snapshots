// Task tests for tensor-driven anisotropic remeshing.
// Registered through task_support/check.h; see task_support/driver.c.

#include "task_support/check.h"

#include "pmp/algorithms/barycentric_coordinates.h"
#include "pmp/algorithms/distance_point_triangle.h"
#include "pmp/algorithms/remeshing.h"

#include <cmath>
#include <numbers>
#include <vector>

using namespace pmp;
using Mat = Matrix<Scalar, 3, 3>;

namespace {

constexpr Scalar PI = std::numbers::pi_v<Scalar>;

// build an n*n triangulated square grid in the z=0 plane, spacing h
SurfaceMesh make_grid(int n, Scalar h)
{
    SurfaceMesh mesh;
    std::vector<std::vector<Vertex>> v(n, std::vector<Vertex>(n));
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i)
            v[j][i] = mesh.add_vertex(Point(i * h, j * h, 0));
    for (int j = 0; j + 1 < n; ++j)
        for (int i = 0; i + 1 < n; ++i)
        {
            mesh.add_triangle(v[j][i], v[j][i + 1], v[j + 1][i + 1]);
            mesh.add_triangle(v[j][i], v[j + 1][i + 1], v[j + 1][i]);
        }
    return mesh;
}

Mat diagonal_metric(Scalar a, Scalar b, Scalar c)
{
    Mat m(0);
    m(0, 0) = a;
    m(1, 1) = b;
    m(2, 2) = c;
    return m;
}

Mat rotate_z(const Mat& m, Scalar angle)
{
    const Scalar c = std::cos(angle), s = std::sin(angle);
    Mat r(0);
    r(0, 0) = c;
    r(0, 1) = -s;
    r(1, 0) = s;
    r(1, 1) = c;
    r(2, 2) = 1;
    return r * m * transpose(r);
}

Point rotate_z(const Point& p, Scalar angle)
{
    const Scalar c = std::cos(angle), s = std::sin(angle);
    return Point(c * p[0] - s * p[1], s * p[0] + c * p[1], p[2]);
}

bool finite_point(const Point& p)
{
    return std::isfinite(p[0]) && std::isfinite(p[1]) &&
           std::isfinite(p[2]);
}

bool symmetric(const Mat& m, Scalar tol = Scalar(1e-9))
{
    Scalar scale(1);
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            scale = std::max(scale, std::fabs(m(i, j)));
    for (int i = 0; i < 3; ++i)
        for (int j = i + 1; j < 3; ++j)
            if (std::fabs(m(i, j) - m(j, i)) > tol * scale)
                return false;
    return true;
}

bool positive_definite(const Mat& m)
{
    Scalar e1, e2, e3;
    Point ev1, ev2, ev3;
    if (!symmetric_eigendecomposition(m, e1, e2, e3, ev1, ev2, ev3))
        return false;
    Scalar scale(1);
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            scale = std::max(scale, std::fabs(m(i, j)));
    return std::isfinite(e1) && std::isfinite(e2) && std::isfinite(e3) &&
           e3 > Scalar(1e-10) * scale;
}

Scalar metric_edge_length(const SurfaceMesh& mesh, Edge e,
                          const VertexProperty<Mat>& metric)
{
    const Vertex v0 = mesh.vertex(e, 0);
    const Vertex v1 = mesh.vertex(e, 1);
    const Point d = mesh.position(v1) - mesh.position(v0);
    const Mat m = Scalar(0.5) * (metric[v0] + metric[v1]);
    return std::sqrt(std::max(Scalar(0), dot(d, m * d)));
}

// every face is non-degenerate and keeps the original +z orientation
bool faces_valid_oriented(const SurfaceMesh& mesh)
{
    for (auto f : mesh.faces())
    {
        auto v = mesh.vertices(f);
        const Point& a = mesh.position(*v);
        const Point& b = mesh.position(*(++v));
        const Point& c = mesh.position(*(++v));
        const Point n = cross(b - a, c - a);
        if (!finite_point(n))
            return false;
        const Scalar edge_scale =
            sqrnorm(b - a) + sqrnorm(c - b) + sqrnorm(a - c);
        if (sqrnorm(n) <= Scalar(1e-20) * edge_scale)
            return false; // degenerate
        if (n[2] <= 0.0)
            return false; // inverted relative to the input grid
    }
    return true;
}

bool manifold_mesh(const SurfaceMesh& mesh)
{
    // every vertex is incident to at most one boundary fan, and every edge
    // has one or two incident faces (never zero or more than two)
    for (auto v : mesh.vertices())
        if (!mesh.is_manifold(v) || mesh.is_isolated(v))
            return false;
    for (auto e : mesh.edges())
    {
        const bool f0 = mesh.face(mesh.halfedge(e, 0)).is_valid();
        const bool f1 = mesh.face(mesh.halfedge(e, 1)).is_valid();
        if (!f0 && !f1)
            return false;
    }
    return true;
}

bool all_metrics_valid(const SurfaceMesh& mesh,
                       const VertexProperty<Mat>& metric)
{
    for (auto v : mesh.vertices())
    {
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                if (!std::isfinite(metric[v](i, j)))
                    return false;
        if (!symmetric(metric[v]) || !positive_definite(metric[v]))
            return false;
    }
    return true;
}

// snapshot of the geometry needed to prove an invalid call changes nothing
struct MeshSnapshot
{
    size_t n_vertices{0};
    size_t n_faces{0};
    std::vector<Point> positions;
    std::vector<Mat> metrics;

    explicit MeshSnapshot(const SurfaceMesh& mesh)
    {
        n_vertices = mesh.n_vertices();
        n_faces = mesh.n_faces();
        auto metric = mesh.get_vertex_property<Mat>("v:metric");
        positions.reserve(mesh.vertices_size());
        metrics.reserve(mesh.vertices_size());
        for (auto v : mesh.vertices())
        {
            positions.push_back(mesh.position(v));
            metrics.push_back(metric ? metric[v] : Mat(0));
        }
    }

    // NaN-aware component-wise equality (NaN == NaN by design here)
    static bool metrics_equal(const Mat& a, const Mat& b)
    {
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
            {
                const Scalar x = a(i, j), y = b(i, j);
                if (std::isnan(x) || std::isnan(y))
                {
                    if (!(std::isnan(x) && std::isnan(y)))
                        return false;
                }
                else if (x != y)
                {
                    return false;
                }
            }
        return true;
    }

    bool unchanged(const SurfaceMesh& mesh) const
    {
        if (mesh.n_vertices() != n_vertices || mesh.n_faces() != n_faces)
            return false;
        auto metric = mesh.get_vertex_property<Mat>("v:metric");
        size_t i = 0;
        for (auto v : mesh.vertices())
        {
            if (norm(mesh.position(v) - positions[i]) > Scalar(1e-15))
                return false;
            if (metric && !metrics_equal(metric[v], metrics[i]))
                return false;
            ++i;
        }
        return true;
    }
};

// average absolute edge projections, split by dominant world axis
void axis_spacings(const SurfaceMesh& mesh, Scalar& x_spacing,
                   Scalar& y_spacing, size_t& nx, size_t& ny)
{
    Scalar sx = 0, sy = 0;
    nx = ny = 0;
    for (auto e : mesh.edges())
    {
        const Point d = mesh.position(mesh.vertex(e, 1)) -
                        mesh.position(mesh.vertex(e, 0));
        if (std::fabs(d[0]) >= std::fabs(d[1]))
        {
            sx += std::fabs(d[0]);
            ++nx;
        }
        else
        {
            sy += std::fabs(d[1]);
            ++ny;
        }
    }
    x_spacing = nx ? sx / nx : 0;
    y_spacing = ny ? sy / ny : 0;
}

// average edge projections onto a dense direction and its perpendicular
void directional_spacings(const SurfaceMesh& mesh, Scalar angle,
                          Scalar& along, Scalar& perp)
{
    const Scalar c = std::cos(angle), s = std::sin(angle);
    Scalar sa = 0, sp = 0;
    size_t na = 0, np = 0;
    for (auto e : mesh.edges())
    {
        const Point d = mesh.position(mesh.vertex(e, 1)) -
                        mesh.position(mesh.vertex(e, 0));
        const Scalar da = std::fabs(c * d[0] + s * d[1]);
        const Scalar dp = std::fabs(-s * d[0] + c * d[1]);
        if (da >= dp)
        {
            sa += da;
            ++na;
        }
        else
        {
            sp += dp;
            ++np;
        }
    }
    along = na ? sa / na : 0;
    perp = np ? sp / np : 0;
}

// brute-force reference interpolation: metric the frozen reference surface
// defines at point p, using the closest point on the closest initial face
Mat reference_metric_at(const SurfaceMesh& ref, const Point& p)
{
    auto ref_points = ref.get_vertex_property<Point>("v:point");
    auto ref_metric = ref.get_vertex_property<Mat>("v:metric");

    Scalar best = std::numeric_limits<Scalar>::max();
    Face best_face;
    Point best_point;
    for (auto f : ref.faces())
    {
        auto v = ref.vertices(f);
        const Point& p0 = ref_points[*v];
        const Point& p1 = ref_points[*(++v)];
        const Point& p2 = ref_points[*(++v)];
        Point nearest;
        const Scalar d =
            dist_point_triangle(p, p0, p1, p2, nearest);
        if (d < best ||
            (std::fabs(d - best) <=
                 Scalar(1e-12) * std::max(Scalar(1), best) &&
             (!best_face.is_valid() || f.idx() < best_face.idx())))
        {
            best = d;
            best_face = f;
            best_point = nearest;
        }
    }

    auto v = ref.vertices(best_face);
    const Vertex r0 = *v;
    const Vertex r1 = *(++v);
    const Vertex r2 = *(++v);
    Point b = barycentric_coordinates(best_point, ref_points[r0],
                                      ref_points[r1], ref_points[r2]);
    for (int k = 0; k < 3; ++k)
        b[k] = std::max(Scalar(0), b[k]);
    const Scalar sum = b[0] + b[1] + b[2];
    if (sum > 0)
        b *= Scalar(1) / sum;
    return ref_metric[r0] * b[0] + ref_metric[r1] * b[1] +
           ref_metric[r2] * b[2];
}

// ---------------------------------------------------------------------------
// group: metric_direction
// ---------------------------------------------------------------------------

int direction_axis_aligned()
{
    auto mesh = make_grid(5, Scalar(0.5));
    const size_t initial_faces = mesh.n_faces();
    auto metric = mesh.add_vertex_property<Mat>("v:metric");
    for (auto v : mesh.vertices())
        metric[v] = diagonal_metric(100, 1, 1);

    anisotropic_remeshing(mesh, 10);

    TASK_CHECK(manifold_mesh(mesh));
    TASK_CHECK(faces_valid_oriented(mesh));
    TASK_CHECK(all_metrics_valid(mesh, metric));
    TASK_CHECK(mesh.n_faces() > initial_faces);

    Scalar x_spacing, y_spacing;
    size_t nx, ny;
    axis_spacings(mesh, x_spacing, y_spacing, nx, ny);
    TASK_CHECK(nx > 0 && ny > 0);
    // the dense x metric refines edges along x, which must be much shorter
    TASK_CHECK(x_spacing < Scalar(0.4) * y_spacing);

    Scalar max_length = 0;
    for (auto e : mesh.edges())
        max_length = std::max(max_length, metric_edge_length(mesh, e, metric));
    TASK_CHECK(max_length < Scalar(1.7));
    return 0;
}

int direction_rotated_offdiagonal()
{
    const Scalar angle = Scalar(35) * PI / Scalar(180);

    auto rotated = make_grid(5, Scalar(0.5));
    auto m_rot = rotated.add_vertex_property<Mat>("v:metric");
    const Mat base = diagonal_metric(100, 1, 1);
    for (auto v : rotated.vertices())
    {
        rotated.position(v) = rotate_z(rotated.position(v), angle);
        m_rot[v] = rotate_z(base, angle);
    }

    // the rotated tensor really is non-diagonal
    bool has_offdiagonal = false;
    for (auto v : rotated.vertices())
        if (std::fabs(m_rot[v](0, 1)) > Scalar(0.1))
            has_offdiagonal = true;
    TASK_CHECK(has_offdiagonal);

    anisotropic_remeshing(rotated, 10);

    TASK_CHECK(manifold_mesh(rotated));
    TASK_CHECK(faces_valid_oriented(rotated));
    TASK_CHECK(all_metrics_valid(rotated, m_rot));

    Scalar along, perp;
    directional_spacings(rotated, angle, along, perp);
    TASK_CHECK(along < Scalar(0.4) * perp);

    // rotating model and tensor must give the same sampling as the
    // axis-aligned setup (same counts and same directional spacings)
    auto aligned = make_grid(5, Scalar(0.5));
    auto m_alg = aligned.add_vertex_property<Mat>("v:metric");
    for (auto v : aligned.vertices())
        m_alg[v] = base;
    anisotropic_remeshing(aligned, 10);

    TASK_CHECK(rotated.n_vertices() == aligned.n_vertices());
    TASK_CHECK(rotated.n_faces() == aligned.n_faces());

    Scalar ax, ay;
    size_t nx, ny;
    axis_spacings(aligned, ax, ay, nx, ny);
    TASK_CHECK(std::fabs(along - ax) <= Scalar(1e-9));
    TASK_CHECK(std::fabs(perp - ay) <= Scalar(1e-9));
    return 0;
}

// ---------------------------------------------------------------------------
// group: metric_transport
// ---------------------------------------------------------------------------

int transport_varying_field()
{
    auto mesh = make_grid(5, Scalar(0.5));
    auto metric = mesh.add_vertex_property<Mat>("v:metric");
    for (auto v : mesh.vertices())
    {
        const Scalar t = mesh.position(v)[0] / Scalar(2); // 0..1
        metric[v] = diagonal_metric(4 + 96 * t, 1, 1);
    }
    const size_t initial_faces = mesh.n_faces();

    anisotropic_remeshing(mesh, 10);

    TASK_CHECK(mesh.n_faces() != initial_faces);
    TASK_CHECK(manifold_mesh(mesh));
    TASK_CHECK(faces_valid_oriented(mesh));
    TASK_CHECK(all_metrics_valid(mesh, metric));

    // barycentric interpolation of the frozen field cannot leave its range
    for (auto v : mesh.vertices())
    {
        TASK_CHECK(metric[v](0, 0) >= Scalar(4) - Scalar(1e-9));
        TASK_CHECK(metric[v](0, 0) <= Scalar(100) + Scalar(1e-9));
        TASK_CHECK(std::fabs(metric[v](0, 1)) <= Scalar(1e-9));
    }
    return 0;
}

int transport_matches_reference_interpolation()
{
    auto mesh = make_grid(5, Scalar(0.5));
    auto metric = mesh.add_vertex_property<Mat>("v:metric");
    for (auto v : mesh.vertices())
    {
        const Scalar t = mesh.position(v)[0] / Scalar(2);
        metric[v] = diagonal_metric(4 + 96 * t, 1 + 2 * t, 1);
        metric[v](0, 1) = metric[v](1, 0) = Scalar(0.3) * t;
    }

    // freeze the exact input surface the implementation must use
    SurfaceMesh reference = mesh;
    const size_t initial_vertices = mesh.n_vertices();

    // original boundary vertices intentionally keep their initial tensor;
    // every other vertex is (re)interpolated from the frozen reference
    std::vector<Point> original_boundary;
    auto ref_points = reference.get_vertex_property<Point>("v:point");
    for (auto v : reference.vertices())
        if (reference.is_boundary(v))
            original_boundary.push_back(ref_points[v]);

    anisotropic_remeshing(mesh, 3);

    TASK_CHECK(mesh.n_vertices() > initial_vertices); // splits happened
    TASK_CHECK(faces_valid_oriented(mesh));

    // every written tensor equals interpolation on the frozen reference
    // surface at the vertex position (new, split and moved vertices alike)
    for (auto v : mesh.vertices())
    {
        const Point& p = mesh.position(v);
        bool is_original_boundary = false;
        for (const auto& q : original_boundary)
            if (norm(p - q) <= Scalar(1e-12))
                is_original_boundary = true;
        if (is_original_boundary)
            continue;

        const Mat expected = reference_metric_at(reference, p);
        Scalar scale(1);
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                scale = std::max(scale, std::fabs(expected(i, j)));
        Scalar diff = 0;
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                diff = std::max(diff,
                                 std::fabs(metric[v](i, j) - expected(i, j)));
        TASK_CHECK(diff <= Scalar(1e-8) * scale);
    }
    return 0;
}

int transport_multi_round_stable()
{
    // repeated editing rounds must keep sampling driven by a frozen field:
    // running again stays manifold, oriented and inside the field bounds.
    // the second call re-freezes the current mesh as its own reference, so
    // splits and collapses may both occur; the invariants, not the counts,
    // must survive.
    auto mesh = make_grid(6, Scalar(0.4));
    auto metric = mesh.add_vertex_property<Mat>("v:metric");
    for (auto v : mesh.vertices())
    {
        const Scalar t = mesh.position(v)[1] / Scalar(2);
        metric[v] = diagonal_metric(1 + 30 * t, 50 - 40 * t, 1);
    }

    anisotropic_remeshing(mesh, 4);
    const size_t faces_after_4 = mesh.n_faces();
    TASK_CHECK(faces_after_4 > 0);
    anisotropic_remeshing(mesh, 4);

    TASK_CHECK(manifold_mesh(mesh));
    TASK_CHECK(faces_valid_oriented(mesh));
    TASK_CHECK(all_metrics_valid(mesh, metric));
    TASK_CHECK(mesh.n_faces() > 0);
    for (auto v : mesh.vertices())
    {
        TASK_CHECK(metric[v](0, 0) >= Scalar(1) - Scalar(1e-9) &&
                   metric[v](0, 0) <= Scalar(31) + Scalar(1e-9));
        TASK_CHECK(metric[v](1, 1) >= Scalar(10) - Scalar(1e-9) &&
                   metric[v](1, 1) <= Scalar(50) + Scalar(1e-9));
    }
    return 0;
}

// ---------------------------------------------------------------------------
// group: metric_compat
// ---------------------------------------------------------------------------

int compat_uniform_ignores_tensor()
{
    auto a = make_grid(5, Scalar(0.5));
    auto b = make_grid(5, Scalar(0.5));
    auto ma = a.add_vertex_property<Mat>("v:metric");
    auto mb = b.add_vertex_property<Mat>("v:metric");
    for (auto v : a.vertices())
    {
        ma[v] = diagonal_metric(100, 1, 1);
        mb[v] = diagonal_metric(1, 100, 1);
    }

    uniform_remeshing(a, Scalar(0.3), 2, true);
    uniform_remeshing(b, Scalar(0.3), 2, true);

    TASK_CHECK(a.n_vertices() == b.n_vertices());
    TASK_CHECK(a.n_faces() == b.n_faces());
    TASK_CHECK(a.n_faces() > 32);
    Scalar delta = 0;
    for (auto v : a.vertices())
        delta += norm(a.position(v) - b.position(v));
    TASK_CHECK(delta == 0);
    return 0;
}

int compat_adaptive_ignores_tensor()
{
    auto a = make_grid(5, Scalar(0.5));
    auto b = make_grid(5, Scalar(0.5));
    auto ma = a.add_vertex_property<Mat>("v:metric");
    auto mb = b.add_vertex_property<Mat>("v:metric");
    for (auto v : a.vertices())
    {
        ma[v] = diagonal_metric(100, 1, 1);
        mb[v] = diagonal_metric(1, 100, 1);
    }

    adaptive_remeshing(a, Scalar(0.1), Scalar(1.0), Scalar(0.1), 2, true);
    adaptive_remeshing(b, Scalar(0.1), Scalar(1.0), Scalar(0.1), 2, true);

    TASK_CHECK(a.n_vertices() == b.n_vertices());
    TASK_CHECK(a.n_faces() == b.n_faces());
    Scalar delta = 0;
    for (auto v : a.vertices())
        delta += norm(a.position(v) - b.position(v));
    TASK_CHECK(delta == 0);
    return 0;
}

int compat_zero_iteration_is_validation_only()
{
    auto mesh = make_grid(4, Scalar(0.5));
    auto metric = mesh.add_vertex_property<Mat>("v:metric");
    for (auto v : mesh.vertices())
        metric[v] = diagonal_metric(4, 4, 1);

    const auto properties_before = mesh.vertex_properties();
    const MeshSnapshot snapshot(mesh);

    anisotropic_remeshing(mesh, 0);

    TASK_CHECK(snapshot.unchanged(mesh));
    TASK_CHECK(mesh.vertex_properties() == properties_before);
    TASK_CHECK(!mesh.has_vertex_property("v:normal"));
    TASK_CHECK(!mesh.has_vertex_property("v:locked"));
    return 0;
}

int compat_invalid_inputs_throw_before_edits()
{
    // missing property
    {
        auto mesh = make_grid(3, Scalar(0.5));
        const MeshSnapshot snapshot(mesh);
        bool threw = false;
        try
        {
            anisotropic_remeshing(mesh, 1);
        }
        catch (const InvalidInputException&)
        {
            threw = true;
        }
        TASK_CHECK(threw);
        TASK_CHECK(snapshot.unchanged(mesh));
    }

    // non-finite entry
    {
        auto mesh = make_grid(3, Scalar(0.5));
        auto metric = mesh.add_vertex_property<Mat>("v:metric");
        for (auto v : mesh.vertices())
            metric[v] = diagonal_metric(1, 1, 1);
        metric[Vertex(0)](1, 1) = std::nan("");
        const MeshSnapshot snapshot(mesh);
        bool threw = false;
        try
        {
            anisotropic_remeshing(mesh, 1);
        }
        catch (const InvalidInputException&)
        {
            threw = true;
        }
        TASK_CHECK(threw);
        TASK_CHECK(snapshot.unchanged(mesh));
    }

    // asymmetric matrix
    {
        auto mesh = make_grid(3, Scalar(0.5));
        auto metric = mesh.add_vertex_property<Mat>("v:metric");
        for (auto v : mesh.vertices())
            metric[v] = diagonal_metric(1, 1, 1);
        metric[Vertex(0)](0, 1) = Scalar(0.5);
        const MeshSnapshot snapshot(mesh);
        bool threw = false;
        try
        {
            anisotropic_remeshing(mesh, 1);
        }
        catch (const InvalidInputException&)
        {
            threw = true;
        }
        TASK_CHECK(threw);
        TASK_CHECK(snapshot.unchanged(mesh));
    }

    // non positive-definite matrix
    {
        auto mesh = make_grid(3, Scalar(0.5));
        auto metric = mesh.add_vertex_property<Mat>("v:metric");
        for (auto v : mesh.vertices())
            metric[v] = diagonal_metric(1, 1, 1);
        metric[Vertex(0)] = diagonal_metric(1, -1, 1);
        const MeshSnapshot snapshot(mesh);
        bool threw = false;
        try
        {
            anisotropic_remeshing(mesh, 1);
        }
        catch (const InvalidInputException&)
        {
            threw = true;
        }
        TASK_CHECK(threw);
        TASK_CHECK(snapshot.unchanged(mesh));
    }

    // non-finite coordinate
    {
        auto mesh = make_grid(3, Scalar(0.5));
        auto metric = mesh.add_vertex_property<Mat>("v:metric");
        for (auto v : mesh.vertices())
            metric[v] = diagonal_metric(1, 1, 1);
        mesh.position(Vertex(0))[2] = std::nan("");
        const MeshSnapshot snapshot(mesh);
        bool threw = false;
        try
        {
            anisotropic_remeshing(mesh, 1);
        }
        catch (const InvalidInputException&)
        {
            threw = true;
        }
        TASK_CHECK(threw);
        TASK_CHECK(snapshot.unchanged(mesh));
    }
    return 0;
}

int compat_selection_and_boundary_preserved()
{
    const Scalar h = Scalar(0.5);
    auto mesh = make_grid(5, h);
    auto metric = mesh.add_vertex_property<Mat>("v:metric");
    auto selected = mesh.add_vertex_property<bool>("v:selected");
    for (auto v : mesh.vertices())
    {
        metric[v] = diagonal_metric(64, 64, 1);
        // only the interior 2x2 block is editable
        const Point& p = mesh.position(v);
        selected[v] = (p[0] > h + Scalar(1e-9) &&
                       p[0] < 3 * h - Scalar(1e-9) &&
                       p[1] > h + Scalar(1e-9) &&
                       p[1] < 3 * h - Scalar(1e-9));
    }

    // remember locked (unselected) vertex positions
    std::vector<std::pair<Vertex, Point>> locked;
    for (auto v : mesh.vertices())
        if (!selected[v])
            locked.emplace_back(v, mesh.position(v));

    const Scalar extent = 4 * h;
    anisotropic_remeshing(mesh, 6);

    TASK_CHECK(manifold_mesh(mesh));
    TASK_CHECK(faces_valid_oriented(mesh));
    TASK_CHECK(all_metrics_valid(mesh, metric));

    // locked vertices do not move
    for (const auto& [v, p] : locked)
        TASK_CHECK(norm(mesh.position(v) - p) == 0);

    // the boundary polyline is preserved: every boundary vertex stays on
    // the original rectangle and on the z=0 plane
    for (auto v : mesh.vertices())
    {
        if (!mesh.is_boundary(v))
            continue;
        const Point& p = mesh.position(v);
        const bool on_x_side =
            std::fabs(p[0]) <= Scalar(1e-9) ||
            std::fabs(p[0] - extent) <= Scalar(1e-9);
        const bool on_y_side =
            std::fabs(p[1]) <= Scalar(1e-9) ||
            std::fabs(p[1] - extent) <= Scalar(1e-9);
        TASK_CHECK(on_x_side || on_y_side);
        TASK_CHECK(std::fabs(p[2]) <= Scalar(1e-9));
    }
    return 0;
}

int compat_feature_corner_constraints()
{
    const Scalar h = Scalar(0.5);
    auto mesh = make_grid(5, h);
    auto metric = mesh.add_vertex_property<Mat>("v:metric");
    auto vfeature = mesh.add_vertex_property<bool>("v:feature", false);
    auto efeature = mesh.add_edge_property<bool>("e:feature", false);
    for (auto v : mesh.vertices())
        metric[v] = diagonal_metric(64, 64, 1);

    // build feature polylines meeting in one corner:
    // (1,1)->(2,1)->(3,1) and (3,1)->(3,2), plus (3,1)->(3,0), so the
    // corner (3,1) has three incident feature edges and is locked; the
    // endpoints have feature valence 1 and are locked as well.
    auto find_vertex = [&](Scalar x, Scalar y) {
        for (auto v : mesh.vertices())
            if (norm(mesh.position(v) - Point(x, y, 0)) <= Scalar(1e-12))
                return v;
        return Vertex();
    };
    const Vertex a = find_vertex(h, h);
    const Vertex b = find_vertex(2 * h, h);
    const Vertex c = find_vertex(3 * h, h);
    const Vertex d = find_vertex(3 * h, 2 * h);
    const Vertex e = find_vertex(3 * h, 0);
    TASK_CHECK(a.is_valid() && b.is_valid() && c.is_valid() &&
               d.is_valid() && e.is_valid());

    for (auto [u, w] : {std::pair(a, b), std::pair(b, c), std::pair(c, d),
                        std::pair(c, e)})
    {
        const Edge edge = mesh.find_edge(u, w);
        TASK_CHECK(edge.is_valid());
        efeature[edge] = true;
        vfeature[u] = true;
        vfeature[w] = true;
    }

    // endpoints and the three-way corner must not move
    const Point pa = mesh.position(a);
    const Point pc = mesh.position(c);
    const Point pd = mesh.position(d);
    const Point pe = mesh.position(e);

    anisotropic_remeshing(mesh, 6);

    TASK_CHECK(manifold_mesh(mesh));
    TASK_CHECK(faces_valid_oriented(mesh));
    TASK_CHECK(all_metrics_valid(mesh, metric));
    TASK_CHECK(norm(mesh.position(a) - pa) == 0);
    TASK_CHECK(norm(mesh.position(c) - pc) == 0);
    TASK_CHECK(norm(mesh.position(d) - pd) == 0);
    TASK_CHECK(norm(mesh.position(e) - pe) == 0);

    // every feature vertex remains in the z=0 surface plane and every
    // feature edge still connects feature vertices (polyline preserved)
    for (auto v : mesh.vertices())
        if (vfeature[v])
            TASK_CHECK(std::fabs(mesh.position(v)[2]) <= Scalar(1e-9));
    for (auto e : mesh.edges())
        if (efeature[e])
        {
            TASK_CHECK(vfeature[mesh.vertex(e, 0)]);
            TASK_CHECK(vfeature[mesh.vertex(e, 1)]);
        }
    return 0;
}

} // namespace

// registry consumed by task_support/driver.c (compiled as C++, so the
// plain C++ linkage of the declarations in task_support/check.h matches)
const task_case task_cases[] = {
    {"metric_direction", "axis_aligned_anisotropy", direction_axis_aligned},
    {"metric_direction", "rotated_offdiagonal_tensor",
     direction_rotated_offdiagonal},

    {"metric_transport", "varying_reference_field", transport_varying_field},
    {"metric_transport", "barycentric_reference_interpolation",
     transport_matches_reference_interpolation},
    {"metric_transport", "multi_round_stability", transport_multi_round_stable},

    {"metric_compat", "uniform_remeshing_ignores_tensor",
     compat_uniform_ignores_tensor},
    {"metric_compat", "adaptive_remeshing_ignores_tensor",
     compat_adaptive_ignores_tensor},
    {"metric_compat", "zero_iteration_validation_only",
     compat_zero_iteration_is_validation_only},
    {"metric_compat", "invalid_inputs_throw_unchanged",
     compat_invalid_inputs_throw_before_edits},
    {"metric_compat", "selection_and_boundary_preserved",
     compat_selection_and_boundary_preserved},
    {"metric_compat", "feature_corner_constraints",
     compat_feature_corner_constraints},
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
