// Copyright 2011-2026 the Polygon Mesh Processing Library developers.
// SPDX-License-Identifier: MIT

#include "pmp/algorithms/intrinsic_transfer.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

#include <Eigen/Sparse>

namespace pmp {

namespace {

constexpr double kEps = 1e-12;

// Winding of the oriented triangle (a, b, c) in the plane; positive for a
// counter-clockwise triangle.
double cross2(const Eigen::Vector2d& a, const Eigen::Vector2d& b,
              const Eigen::Vector2d& c)
{
    return (b - a).x() * (c - a).y() - (b - a).y() * (c - a).x();
}

} // namespace

IntrinsicTransfer::IntrinsicTransfer(const SurfaceMesh& mesh)
{
    if (!mesh.is_triangle_mesh())
        throw std::invalid_argument(
            "IntrinsicTransfer: input mesh must be a triangle mesh");

    // Deep copy: SurfaceMesh assignment duplicates every property array, so
    // later edits of the input mesh cannot reach the session.
    mesh_ = mesh;
    initial_vertices_size_ = mesh_.vertices_size();

    length_ = mesh_.edge_property<double>("e:intrinsic_length", 0.0);
    fragments_ =
        mesh_.face_property<std::vector<Fragment>>("f:source_fragments");

    // The metric is defined by the initial 3D edge lengths. Every living
    // triangle has to be non-degenerate for the intrinsic machinery.
    for (auto e : mesh_.edges())
    {
        if (mesh_.is_deleted(e))
        {
            length_[e] = 0.0;
            continue;
        }
        const Halfedge h = mesh_.halfedge(e, 0);
        const double l =
            norm(mesh_.position(mesh_.to_vertex(h)) -
                 mesh_.position(mesh_.to_vertex(mesh_.opposite_halfedge(h))));
        if (!std::isfinite(l) || l <= 0.0)
            throw std::invalid_argument(
                "IntrinsicTransfer: non-finite or non-positive edge length");
        length_[e] = l;
    }

    for (auto f : mesh_.faces())
    {
        if (mesh_.is_deleted(f))
        {
            fragments_[f].clear();
            continue;
        }
        std::array<Vertex, 3> tri{};
        int k = 0;
        for (auto v : mesh_.vertices(f))
            tri[k++] = v;
        const double a = length_[mesh_.find_edge(tri[0], tri[1])];
        const double b = length_[mesh_.find_edge(tri[1], tri[2])];
        const double c = length_[mesh_.find_edge(tri[2], tri[0])];
        if (triangle_area(a, b, c) <= std::numeric_limits<double>::min())
            throw std::invalid_argument(
                "IntrinsicTransfer: input triangle is degenerate");

        // Initially the common refinement coincides with the source mesh:
        // each face is one fragment of its own source triangle.
        Fragment frag;
        frag.source_vertices = tri;
        frag.face_bary = {{1.0, 0.0, 0.0}, {0.0, 1.0, 0.0},
                          {0.0, 0.0, 1.0}};
        frag.source_bary = frag.face_bary;
        fragments_[f].push_back(std::move(frag));
    }
}

double IntrinsicTransfer::triangle_area(double l0, double l1, double l2)
{
    if (!std::isfinite(l0) || !std::isfinite(l1) || !std::isfinite(l2) ||
        l0 <= 0.0 || l1 <= 0.0 || l2 <= 0.0)
        return 0.0;

    // Stable Heron formula: order the sides a >= b >= c and evaluate
    //   16 A^2 = (a+(b+c))(c-(a-b))(c+(a-b))(a+(b-c)),
    // which avoids the cancellation of the plain perimeter product on
    // nearly degenerate triangles.
    double s[3] = {l0, l1, l2};
    std::sort(s, s + 3);
    const double a = s[2];
    const double b = s[1];
    const double c = s[0];
    const double arg = (a + (b + c)) * (c - (a - b)) * (c + (a - b)) *
                       (a + (b - c));
    if (!(arg > 0.0))
        return 0.0;
    return 0.25 * std::sqrt(arg);
}

double IntrinsicTransfer::edge_length(Edge e) const
{
    if (!e.is_valid() || !mesh_.is_valid(e) || mesh_.is_deleted(e))
        throw std::invalid_argument(
            "IntrinsicTransfer::edge_length: invalid or deleted edge");
    const double l = length_[e];
    if (!std::isfinite(l) || l <= 0.0)
        throw std::invalid_argument(
            "IntrinsicTransfer::edge_length: metric entry is not positive");
    return l;
}

bool IntrinsicTransfer::place_triangle(double la, double lb, double lc,
                                       Eigen::Vector2d& a,
                                       Eigen::Vector2d& b,
                                       Eigen::Vector2d& c)
{
    // Edge a-b has length lc and is placed on the x-axis. The third vertex
    // c has distance lb from a and la from b.
    if (!(lc > 0.0) || !(la > 0.0) || !(lb > 0.0))
        return false;
    if (la + lb <= lc || la + lc <= lb || lb + lc <= la)
        return false;

    a = Eigen::Vector2d(0.0, 0.0);
    b = Eigen::Vector2d(lc, 0.0);
    const double x = (lb * lb + lc * lc - la * la) / (2.0 * lc);
    double h2 = lb * lb - x * x;
    if (h2 < 0.0 && h2 > -kEps * lb * lb)
        h2 = 0.0;
    if (!(h2 > 0.0))
        return false;
    c = Eigen::Vector2d(x, std::sqrt(h2));
    return true;
}

bool IntrinsicTransfer::unfold(Edge e, Face& face0, Face& face1, Vertex& v0,
                               Vertex& v1, Vertex& va, Vertex& vb,
                               Eigen::Vector2d& p0, Eigen::Vector2d& pa,
                               Eigen::Vector2d& p1, Eigen::Vector2d& pb) const
{
    if (!e.is_valid() || !mesh_.is_valid(e) || mesh_.is_deleted(e))
        return false;
    if (mesh_.is_boundary(e))
        return false;

    const Halfedge h0 = mesh_.halfedge(e, 0);
    const Halfedge h1 = mesh_.halfedge(e, 1);
    face0 = mesh_.face(h0);
    face1 = mesh_.face(h1);
    if (!face0.is_valid() || !face1.is_valid() ||
        mesh_.is_deleted(face0) || mesh_.is_deleted(face1))
        return false;

    // h0 points v0 -> v1; the next halfedges lead to the opposite vertices.
    v0 = mesh_.to_vertex(h0);
    v1 = mesh_.to_vertex(h1);
    const Halfedge ha = mesh_.next_halfedge(h0);
    const Halfedge hb = mesh_.next_halfedge(h1);
    va = mesh_.to_vertex(ha);
    vb = mesh_.to_vertex(hb);
    if (va == vb)
        return false;

    // The flipped diagonal must not already exist.
    if (mesh_.find_halfedge(va, vb).is_valid())
        return false;

    // Side lengths of the two incident triangles, looked up directly by
    // their endpoint pairs so the result cannot depend on halfedge
    // orientation. Triangle face0 is (v0, v1, va), face1 is (v0, v1, vb).
    auto side_length = [&](Vertex a, Vertex b) -> double {
        const Edge ed = mesh_.find_edge(a, b);
        if (!ed.is_valid() || mesh_.is_deleted(ed))
            return -1.0;
        return length_[ed];
    };
    const double l01 = length_[e];
    const double la0 = side_length(va, v0); // |va - v0|
    const double la1 = side_length(va, v1); // |va - v1|
    const double lb0 = side_length(vb, v0); // |vb - v0|
    const double lb1 = side_length(vb, v1); // |vb - v1|
    if (!std::isfinite(l01) || !std::isfinite(la0) || !std::isfinite(la1) ||
        !std::isfinite(lb0) || !std::isfinite(lb1) || l01 <= 0.0 ||
        la0 <= 0.0 || la1 <= 0.0 || lb0 <= 0.0 || lb1 <= 0.0)
        return false;

    // First triangle (v0, v1, va) above the shared edge, which is placed
    // from v0 at the origin to v1 on the positive x-axis.
    Eigen::Vector2d q0, q1, qa;
    if (!place_triangle(la1, la0, l01, q0, q1, qa))
        return false;

    // Second triangle (v0, v1, vb) uses the same shared-edge frame and is
    // reflected below the x-axis, so both triangles share one planar
    // embedding of the quadrilateral.
    Eigen::Vector2d s0, s1, sb;
    if (!place_triangle(lb1, lb0, l01, s0, s1, sb))
        return false;
    sb.y() = -sb.y();

    p0 = q0;
    p1 = q1;
    pa = qa;
    pb = sb;

    // Strict convexity of the cyclic quadrilateral v0 - va - v1 - vb:
    // every turn has to be strict, with a consistent orientation (the
    // ordering is clockwise when the opposite vertex sits above the
    // shared edge, so only equal, non-zero signs are required).
    const double t0 = cross2(p0, pa, p1);
    const double t1 = cross2(pa, p1, pb);
    const double t2 = cross2(p1, pb, p0);
    const double t3 = cross2(pb, p0, pa);
    const double scale =
        std::max({1.0, p0.norm(), p1.norm(), pa.norm(), pb.norm()});
    const double tol = kEps * scale * scale;
    const bool positive = t0 > tol && t1 > tol && t2 > tol && t3 > tol;
    const bool negative = t0 < -tol && t1 < -tol && t2 < -tol && t3 < -tol;
    if (!positive && !negative)
        return false;

    return true;
}

bool IntrinsicTransfer::flip(Edge e)
{
    Face f0, f1;
    Vertex v0, v1, va, vb;
    Eigen::Vector2d p0, pa, p1, pb;
    if (!unfold(e, f0, f1, v0, v1, va, vb, p0, pa, p1, pb))
        return false;

    // Length of the new diagonal in the planar unfolding; the 3D chord
    // length between va and vb is never consulted.
    const double new_length = (pb - pa).norm();
    if (!std::isfinite(new_length) || new_length <= 0.0)
        return false;

    // Pull the fragment polygons of both faces into the common unfolding.
    // Each entry keeps one convex source-triangle polygon with its source
    // barycentric coordinates.
    struct PlacedPolygon
    {
        std::array<Vertex, 3> source_vertices;
        std::vector<Eigen::Vector2d> xy;
        std::vector<std::array<double, 3>> source_bary;
    };
    std::vector<PlacedPolygon> placed;

    // Planar position of each of the four quadrilateral corners.
    auto position_of = [&](Vertex v) -> Eigen::Vector2d {
        if (v == v0)
            return p0;
        if (v == v1)
            return p1;
        if (v == va)
            return pa;
        return pb;
    };

    auto place_face = [&](Face f) {
        std::array<Eigen::Vector2d, 3> q{};
        int k = 0;
        for (auto v : mesh_.vertices(f))
            q[k++] = position_of(v);
        for (const Fragment& frag : fragments_[f])
        {
            PlacedPolygon pp;
            pp.source_vertices = frag.source_vertices;
            pp.xy.reserve(frag.face_bary.size());
            pp.source_bary = frag.source_bary;
            for (const auto& b : frag.face_bary)
                pp.xy.push_back(b[0] * q[0] + b[1] * q[1] + b[2] * q[2]);
            placed.push_back(std::move(pp));
        }
    };
    place_face(f0);
    place_face(f1);

    // The combinatorial flip keeps the edge and face slots. After it, f0
    // and f1 are the two triangles on the new diagonal; read their actual
    // halfedge vertex order so fragment barycentric coordinates line up
    // with the ordering project() uses later.
    mesh_.flip(e);
    length_[e] = new_length;

    auto face_vertices = [&](Face f) {
        std::array<Vertex, 3> tri{};
        int k = 0;
        for (auto v : mesh_.vertices(f))
            tri[k++] = v;
        return tri;
    };
    const std::array<Vertex, 3> ta = face_vertices(f0);
    const std::array<Vertex, 3> tb = face_vertices(f1);

    const std::array<Eigen::Vector2d, 3> qa = {
        position_of(ta[0]), position_of(ta[1]), position_of(ta[2])};
    const std::array<Eigen::Vector2d, 3> qb = {
        position_of(tb[0]), position_of(tb[1]), position_of(tb[2])};

    auto build_fragments =
        [&](const std::array<Eigen::Vector2d, 3>& q) {
            std::vector<Fragment> out;
            for (const PlacedPolygon& pp : placed)
            {
                std::vector<Eigen::Vector2d> poly_xy = pp.xy;
                std::vector<std::array<double, 3>> poly_sb = pp.source_bary;
                std::vector<Eigen::Vector2d> tmp_xy;
                std::vector<std::array<double, 3>> tmp_sb;
                // Clip against the three inward half-planes of the triangle.
                for (int i = 0; i < 3 && !poly_xy.empty(); ++i)
                {
                    const Eigen::Vector2d& a = q[i];
                    const Eigen::Vector2d& b = q[(i + 1) % 3];
                    clip_line(poly_xy, poly_sb, a, b, q[(i + 2) % 3], tmp_xy,
                              tmp_sb);
                    poly_xy.swap(tmp_xy);
                    poly_sb.swap(tmp_sb);
                }
                if (poly_xy.size() < 3)
                    continue;

                Fragment frag;
                frag.source_vertices = pp.source_vertices;
                frag.face_bary.reserve(poly_xy.size());
                frag.source_bary = std::move(poly_sb);
                for (const auto& x : poly_xy)
                    frag.face_bary.push_back(barycentric(x, q[0], q[1], q[2]));
                out.push_back(std::move(frag));
            }
            return out;
        };

    fragments_[f0] = build_fragments(qa);
    fragments_[f1] = build_fragments(qb);
    return true;
}

void IntrinsicTransfer::clip_line(
    const std::vector<Eigen::Vector2d>& xy,
    const std::vector<std::array<double, 3>>& src_bary,
    const Eigen::Vector2d& a, const Eigen::Vector2d& b,
    const Eigen::Vector2d& ref, std::vector<Eigen::Vector2d>& out_xy,
    std::vector<std::array<double, 3>>& out_src)
{
    out_xy.clear();
    out_src.clear();
    if (xy.empty())
        return;

    Eigen::Vector2d n(b.y() - a.y(), a.x() - b.x());
    const double nn = n.norm();
    if (!(nn > 0.0))
        return;
    n /= nn;
    // Orient the normal towards the kept half-plane.
    if (n.dot(ref - a) < 0.0)
        n = -n;
    const double c = n.dot(a);
    const double tol = kEps * std::max(1.0, std::abs(c));

    auto append = [&](const Eigen::Vector2d& p,
                      const std::array<double, 3>& sb) {
        if (!out_xy.empty() && (p - out_xy.back()).norm() <=
                                   kEps * std::max(1.0, p.norm()))
            return;
        out_xy.push_back(p);
        out_src.push_back(sb);
    };

    const size_t m = xy.size();
    for (size_t i = 0; i < m; ++i)
    {
        const Eigen::Vector2d& s = xy[i];
        const Eigen::Vector2d& ept = xy[(i + 1) % m];
        const double ds = n.dot(s) - c;
        const double de = n.dot(ept) - c;
        const bool sin = ds >= -tol;
        const bool ein = de >= -tol;
        if (ein)
        {
            if (!sin)
            {
                const double t = ds / (ds - de);
                Eigen::Vector2d p = s + t * (ept - s);
                std::array<double, 3> sb{};
                for (int k = 0; k < 3; ++k)
                    sb[k] = src_bary[i][k] +
                            t * (src_bary[(i + 1) % m][k] - src_bary[i][k]);
                append(p, sb);
            }
            append(ept, src_bary[(i + 1) % m]);
        }
        else if (sin)
        {
            const double t = ds / (ds - de);
            Eigen::Vector2d p = s + t * (ept - s);
            std::array<double, 3> sb{};
            for (int k = 0; k < 3; ++k)
                sb[k] = src_bary[i][k] +
                        t * (src_bary[(i + 1) % m][k] - src_bary[i][k]);
            append(p, sb);
        }
    }
}

std::array<double, 3>
IntrinsicTransfer::barycentric(const Eigen::Vector2d& p,
                               const Eigen::Vector2d& a,
                               const Eigen::Vector2d& b,
                               const Eigen::Vector2d& c)
{
    const double d = cross2(a, b, c);
    const double l0 = cross2(p, b, c) / d;
    const double l1 = cross2(a, p, c) / d;
    return {l0, l1, 1.0 - l0 - l1};
}

void IntrinsicTransfer::validate_metric() const
{
    for (auto e : mesh_.edges())
    {
        if (mesh_.is_deleted(e))
            continue;
        const double l = length_[e];
        if (!std::isfinite(l) || l <= 0.0)
            throw std::invalid_argument(
                "IntrinsicTransfer: intrinsic metric contains a non-positive "
                "or non-finite edge length");
    }
}

std::vector<double>
IntrinsicTransfer::project(const std::vector<double>& source_values) const
{
    if (source_values.size() != initial_vertices_size_)
        throw std::invalid_argument(
            "IntrinsicTransfer::project: source_values size does not match "
            "the initial vertices_size()");
    for (size_t i = 0; i < source_values.size(); ++i)
    {
        if (!mesh_.is_deleted(Vertex(static_cast<IndexType>(i))) &&
            !std::isfinite(source_values[i]))
            throw std::invalid_argument(
                "IntrinsicTransfer::project: source value is not finite");
    }
    validate_metric();

    const size_t nv = initial_vertices_size_;
    std::vector<double> result(nv, 0.0);

    // Compressed indices for the living, non-isolated vertices, grouped into
    // connected components so each component gets its own mass system.
    std::vector<int> comp_id(nv, -1);
    std::vector<int> local_id(nv, -1);
    std::vector<std::vector<Vertex>> components;
    for (auto v : mesh_.vertices())
    {
        if (mesh_.is_isolated(v) || comp_id[v.idx()] != -1)
            continue;
        const int cid = static_cast<int>(components.size());
        components.emplace_back();
        auto& comp = components.back();
        std::vector<Vertex> stack{v};
        comp_id[v.idx()] = cid;
        while (!stack.empty())
        {
            const Vertex x = stack.back();
            stack.pop_back();
            local_id[x.idx()] = static_cast<int>(comp.size());
            comp.push_back(x);
            for (auto y : mesh_.vertices(x))
            {
                if (comp_id[y.idx()] == -1)
                {
                    comp_id[y.idx()] = cid;
                    stack.push_back(y);
                }
            }
        }
    }

    // Isolated living vertices keep their input values; deleted slots stay 0.
    for (auto v : mesh_.vertices())
    {
        if (!mesh_.is_deleted(v) && mesh_.is_isolated(v))
            result[v.idx()] = source_values[v.idx()];
    }
    if (components.empty())
        return result;

    std::vector<std::vector<Eigen::Triplet<double>>> trips(components.size());
    std::vector<Eigen::VectorXd> rhss(components.size());
    for (size_t c = 0; c < components.size(); ++c)
    {
        rhss[c].setZero(components[c].size());
        trips[c].reserve(12 * components[c].size());
    }

    for (auto f : mesh_.faces())
    {
        std::array<Vertex, 3> cur{};
        int k = 0;
        for (auto v : mesh_.vertices(f))
            cur[k++] = v;

        // Intrinsic planar embedding of the current face.
        const double lc = length_[mesh_.find_edge(cur[0], cur[1])];
        const double lb = length_[mesh_.find_edge(cur[0], cur[2])];
        const double la = length_[mesh_.find_edge(cur[1], cur[2])];
        Eigen::Vector2d q0, q1, q2;
        if (!place_triangle(la, lb, lc, q0, q1, q2))
            throw std::invalid_argument(
                "IntrinsicTransfer: current triangle violates triangle "
                "inequality");
        const double area = 0.5 * std::abs(cross2(q0, q1, q2));

        // ---- Consistent mass matrix of the current hat functions ----
        const double a12 = area / 12.0;
        const double a6 = area / 6.0;
        const int c = comp_id[cur[0].idx()];
        const int i0 = local_id[cur[0].idx()];
        const int i1 = local_id[cur[1].idx()];
        const int i2 = local_id[cur[2].idx()];
        auto& T = trips[c];
        T.emplace_back(i0, i0, a6);
        T.emplace_back(i1, i1, a6);
        T.emplace_back(i2, i2, a6);
        T.emplace_back(i0, i1, a12);
        T.emplace_back(i1, i0, a12);
        T.emplace_back(i0, i2, a12);
        T.emplace_back(i2, i0, a12);
        T.emplace_back(i1, i2, a12);
        T.emplace_back(i2, i1, a12);

        // ---- Right-hand side on the common refinement ----
        // Every fragment is convex (an intersection of triangles), so a fan
        // triangulation from its first vertex covers it exactly. On each
        // subtriangle the current hat function and the source field are both
        // affine, so their product is integrated exactly via the barycentric
        // moments, with no sampling or quadrature approximation.
        for (const Fragment& frag : fragments_[f])
        {
            const size_t m = frag.face_bary.size();
            std::vector<Eigen::Vector2d> xy(m);
            for (size_t j = 0; j < m; ++j)
            {
                const auto& b = frag.face_bary[j];
                xy[j] = b[0] * q0 + b[1] * q1 + b[2] * q2;
            }

            for (size_t j = 1; j + 1 < m; ++j)
            {
                const Eigen::Vector2d t[3] = {xy[0], xy[j], xy[j + 1]};
                const double sub_darea = std::abs(cross2(t[0], t[1], t[2]));
                if (!(sub_darea > 0.0))
                    continue;
                const double sub_area = 0.5 * sub_darea;

                // Values of the current hat functions at the subtriangle
                // corners, in subtriangle barycentric ordering.
                std::array<std::array<double, 3>, 3> phi{};
                for (int q = 0; q < 3; ++q)
                {
                    const auto bc = barycentric(t[q], q0, q1, q2);
                    for (int d = 0; d < 3; ++d)
                        phi[q][d] = bc[d];
                }

                // Source field values at the subtriangle corners, evaluated
                // from the stored source-triangle barycentric coordinates.
                const std::array<size_t, 3> cidx = {0, j, j + 1};
                double fval[3];
                for (int q = 0; q < 3; ++q)
                {
                    const auto& sb = frag.source_bary[cidx[q]];
                    fval[q] =
                        sb[0] * source_values[frag.source_vertices[0].idx()] +
                        sb[1] * source_values[frag.source_vertices[1].idx()] +
                        sb[2] * source_values[frag.source_vertices[2].idx()];
                }

                // Both factors are affine on the subtriangle, so their
                // product is quadratic and is integrated exactly from the
                // barycentric moments  int mu_i mu_j = A/6 (i==j), A/12
                // (i!=j):  int phi_d f = A/12 (2 sum_i p_i f_i +
                // sum_{i!=j} p_i f_j).
                for (int d = 0; d < 3; ++d)
                {
                    double diag = 0.0;
                    double off = 0.0;
                    for (int i = 0; i < 3; ++i)
                    {
                        diag += phi[i][d] * fval[i];
                        for (int q = 0; q < 3; ++q)
                            if (q != i)
                                off += phi[i][d] * fval[q];
                    }
                    rhss[c][local_id[cur[d].idx()]] +=
                        sub_area / 12.0 * (2.0 * diag + off);
                }
            }
        }
    }

    // Assemble and solve one sparse SPD mass system per component.
    for (size_t c = 0; c < components.size(); ++c)
    {
        const int n = static_cast<int>(components[c].size());
        Eigen::SparseMatrix<double> M(n, n);
        M.setFromTriplets(trips[c].begin(), trips[c].end());
        Eigen::SimplicialLDLT<Eigen::SparseMatrix<double>> solver;
        solver.compute(M);
        if (solver.info() != Eigen::Success)
            throw std::invalid_argument(
                "IntrinsicTransfer: failed to factorize the mass matrix");
        const Eigen::VectorXd u = solver.solve(rhss[c]);
        if (solver.info() != Eigen::Success)
            throw std::invalid_argument(
                "IntrinsicTransfer: failed to solve the mass system");
        for (int i = 0; i < n; ++i)
            result[components[c][i].idx()] = u[i];
    }

    return result;
}

} // namespace pmp
