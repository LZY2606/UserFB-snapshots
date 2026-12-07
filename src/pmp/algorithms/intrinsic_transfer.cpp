// Copyright 2026 the Polygon Mesh Processing Library developers.
// SPDX-License-Identifier: MIT

#include "pmp/algorithms/intrinsic_transfer.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

#include <Eigen/Sparse>

#include "pmp/algorithms/numerics.h"
#include "pmp/exceptions.h"

namespace pmp {

namespace {

using Vec2 = Eigen::Vector2d;
using Triplets = std::vector<Eigen::Triplet<double>>;

constexpr double kGeomEps = 1e-12;

bool finite_point(const Point& p)
{
    return std::isfinite(p[0]) && std::isfinite(p[1]) &&
           std::isfinite(p[2]);
}

// twice the signed area of a planar triangle
double cross2(const Vec2& a, const Vec2& b)
{
    return a.x() * b.y() - a.y() * b.x();
}

double orient2(const Vec2& a, const Vec2& b, const Vec2& c)
{
    return cross2(b - a, c - a);
}

double triangle_area(const Vec2& a, const Vec2& b, const Vec2& c)
{
    return 0.5 * std::abs(orient2(a, b, c));
}

// area of a triangle from its three edge lengths (numerically stable Heron)
double area_from_lengths(double l0, double l1, double l2)
{
    const double a = std::max(l0, std::max(l1, l2));
    const double c = std::min(l0, std::min(l1, l2));
    const double b = l0 + l1 + l2 - a - c;
    const double value = (a + (b + c)) * (b + c - a) *
                         (a + (b - c)) * (a - (b - c));
    return 0.25 * std::sqrt(std::max(0.0, value));
}

// Lay out a triangle with the given edge lengths in the plane:
// vertex 0 at the origin, vertex 1 on the positive x axis, vertex 2 above.
// Length order: l[0] = |01|, l[1] = |02|, l[2] = |12|.
std::array<Vec2, 3>
layout_from_lengths(const std::array<double, 3>& l)
{
    const double l01 = l[0], l02 = l[1], l12 = l[2];
    std::array<Vec2, 3> p;
    p[0] = Vec2(0.0, 0.0);
    p[1] = Vec2(l01, 0.0);
    const double x =
        (l02 * l02 - l12 * l12 + l01 * l01) / (2.0 * l01);
    const double h2 = std::max(0.0, l02 * l02 - x * x);
    p[2] = Vec2(x, std::sqrt(h2));
    return p;
}

// Position of a vertex at distances \p la from \p a and \p lb from \p b.
// The two solutions are returned on the left and right side of the
// directed line a -> b.
std::pair<Vec2, Vec2> intersect_circles(const Vec2& a, const Vec2& b,
                                        double la, double lb)
{
    const Vec2 dir = b - a;
    const double d = dir.norm();
    const Vec2 u = dir / d;
    const Vec2 n(-u.y(), u.x());
    const double x = (la * la - lb * lb + d * d) / (2.0 * d);
    const double h = std::sqrt(std::max(0.0, la * la - x * x));
    const Vec2 base = a + x * u;
    return {base + h * n, base - h * n};
}

// Barycentric coordinates of \p p with respect to triangle (a, b, c).
Eigen::Vector3d barycentric(const Vec2& p, const Vec2& a, const Vec2& b,
                            const Vec2& c)
{
    const double d = orient2(a, b, c);
    const double l0 = orient2(p, b, c) / d;
    const double l1 = orient2(a, p, c) / d;
    const double l2 = orient2(a, b, p) / d;
    return Eigen::Vector3d(l0, l1, l2);
}

// Intersection of segment a-b with the directed line through s -> t.
Vec2 line_intersection(const Vec2& a, const Vec2& b, const Vec2& s,
                       const Vec2& t)
{
    const Vec2 d = b - a;
    const Vec2 e = t - s;
    const double r = cross2(s - a, e) / cross2(d, e);
    return a + r * d;
}

// Clip a counter-clockwise polygon against the left half-plane of s -> t.
std::vector<Vec2> clip_halfplane(std::vector<Vec2> poly, const Vec2& s,
                                 const Vec2& t, double tol)
{
    std::vector<Vec2> out;
    out.reserve(poly.size() + 1);
    const auto inside = [&](const Vec2& p) {
        return cross2(t - s, p - s) >= -tol;
    };
    for (std::size_t i = 0; i < poly.size(); ++i)
    {
        const Vec2& a = poly[i];
        const Vec2& b = poly[(i + 1) % poly.size()];
        const bool ina = inside(a);
        const bool inb = inside(b);
        if (ina && inb)
        {
            out.push_back(b);
        }
        else if (ina && !inb)
        {
            out.push_back(line_intersection(a, b, s, t));
        }
        else if (!ina && inb)
        {
            out.push_back(line_intersection(a, b, s, t));
            out.push_back(b);
        }
    }
    return out;
}

// Remove consecutive duplicate polygon vertices.
void dedup_polygon(std::vector<Vec2>& poly, double tol)
{
    std::vector<Vec2> tmp;
    tmp.reserve(poly.size());
    for (const auto& p : poly)
    {
        if (tmp.empty() || (p - tmp.back()).norm() > tol)
            tmp.push_back(p);
    }
    if (tmp.size() > 1 && (tmp.front() - tmp.back()).norm() <= tol)
        tmp.pop_back();
    poly.swap(tmp);
}

// Intersect the current triangle with a source triangle, both given
// counter-clockwise. The result is one convex polygon (or empty).
std::vector<Vec2> intersect_triangles(const std::array<Vec2, 3>& cur,
                                      const std::array<Vec2, 3>& src,
                                      double tol)
{
    std::vector<Vec2> poly = {cur[0], cur[1], cur[2]};
    for (int k = 0; k < 3 && poly.size() >= 3; ++k)
        poly = clip_halfplane(std::move(poly), src[k], src[(k + 1) % 3],
                              tol);
    dedup_polygon(poly, tol);
    return poly;
}

// An affine scalar field on the plane, described by its value at the
// centroid of a clipped triangle and its constant gradient.
struct LinearField
{
    double value;
    Vec2 gradient;
};

// Exact integral of the product of two linear fields over a triangle.
// For g(x) = g(c) + grad g . (x - c) and h likewise,
//   int_T g h = A (g(c) h(c) + grad g^T C grad h),
// where int_T (x-c)(x-c)^T = A C with C = (1/12) sum_i (p_i-c)(p_i-c)^T.
double integrate_product(const LinearField& g, const LinearField& h,
                         double area, const Eigen::Matrix2d& moment)
{
    return area *
           (g.value * h.value + g.gradient.dot(moment * h.gradient));
}

// Values and gradients of the three current hat functions and of the
// source field at the centroid of a clipped triangle \p tri, plus the
// triangle area and its normalized second moment matrix.
struct PieceFields
{
    std::array<LinearField, 3> current;
    LinearField source;
    double area;
    Eigen::Matrix2d moment;
};

PieceFields evaluate_piece(const std::array<Vec2, 3>& cur,
                           const std::array<Vec2, 3>& src,
                           const std::array<Vertex, 3>& src_vertices,
                           const std::vector<double>& values,
                           const std::array<Vec2, 3>& tri)
{
    const Vec2 c = (tri[0] + tri[1] + tri[2]) / 3.0;
    const Vec2 ex(1.0, 0.0), ey(0.0, 1.0);

    PieceFields pf;
    pf.area = triangle_area(tri[0], tri[1], tri[2]);

    pf.moment.setZero();
    for (const auto& p : tri)
    {
        const Vec2 d = p - c;
        pf.moment += d * d.transpose();
    }
    pf.moment /= 12.0;

    const Eigen::Vector3d wc = barycentric(c, cur[0], cur[1], cur[2]);
    const Eigen::Vector3d wx =
        barycentric(c + ex, cur[0], cur[1], cur[2]) - wc;
    const Eigen::Vector3d wy =
        barycentric(c + ey, cur[0], cur[1], cur[2]) - wc;
    for (int i = 0; i < 3; ++i)
        pf.current[i] = {wc[i], Vec2(wx[i], wy[i])};

    const Eigen::Vector3d sc = barycentric(c, src[0], src[1], src[2]);
    const Eigen::Vector3d sx =
        barycentric(c + ex, src[0], src[1], src[2]) - sc;
    const Eigen::Vector3d sy =
        barycentric(c + ey, src[0], src[1], src[2]) - sc;

    pf.source.value = 0.0;
    Vec2 grad(0.0, 0.0);
    for (int k = 0; k < 3; ++k)
    {
        const double vk = values[src_vertices[k].idx()];
        pf.source.value += vk * sc[k];
        grad += vk * Vec2(sx[k], sy[k]);
    }
    pf.source.gradient = grad;
    return pf;
}

} // namespace

IntrinsicTransfer::IntrinsicTransfer(const SurfaceMesh& mesh)
    : mesh_(mesh)
{
    if (!mesh_.is_triangle_mesh())
        throw std::invalid_argument(
            "IntrinsicTransfer: input mesh must be a triangle mesh");

    length_ = mesh_.edge_property<double>("intrinsic_transfer:length", 0.0);

    for (auto v : mesh_.vertices())
        if (!finite_point(mesh_.position(v)))
            throw std::invalid_argument(
                "IntrinsicTransfer: non-finite vertex position");

    for (auto e : mesh_.edges())
    {
        const double l =
            norm(mesh_.position(mesh_.vertex(e, 0)) -
                 mesh_.position(mesh_.vertex(e, 1)));
        if (!std::isfinite(l) || l <= 0.0)
            throw std::invalid_argument(
                "IntrinsicTransfer: non-finite or zero edge length");
        length_[e] = l;
    }

    for (auto f : mesh_.faces())
    {
        if (mesh_.valence(f) != 3)
            throw std::invalid_argument(
                "IntrinsicTransfer: input mesh must be a triangle mesh");

        const auto h = mesh_.halfedge(f);
        const double l01 =
            length_[mesh_.edge(mesh_.next_halfedge(h))];
        const double l12 =
            length_[mesh_.edge(mesh_.prev_halfedge(h))];
        const double l20 = length_[mesh_.edge(h)];
        const double area = area_from_lengths(l01, l12, l20);
        const double scale = std::max(l01, std::max(l12, l20));
        if (!(area > kGeomEps * scale * scale))
            throw std::invalid_argument(
                "IntrinsicTransfer: degenerate input triangle");
    }

    initialize_();
}

void IntrinsicTransfer::initialize_()
{
    initial_vertices_size_ = mesh_.vertices_size();

    source_vertices_.resize(mesh_.faces_size());
    source_adjacency_.assign(mesh_.vertices_size(), {});
    overlap_ = mesh_.face_property<std::vector<Face>>(
        "intrinsic_transfer:overlap");

    for (auto e : mesh_.edges())
    {
        const Vertex u = mesh_.vertex(e, 0);
        const Vertex v = mesh_.vertex(e, 1);
        const double l = length_[e];
        source_adjacency_[u.idx()].emplace_back(v.idx(), l);
        source_adjacency_[v.idx()].emplace_back(u.idx(), l);
    }

    for (auto f : mesh_.faces())
    {
        const Halfedge h = mesh_.halfedge(f);
        const Halfedge h1 = mesh_.next_halfedge(h);
        const Halfedge h2 = mesh_.prev_halfedge(h);

        auto& verts = source_vertices_[f.idx()];
        verts[0] = mesh_.to_vertex(h);
        verts[1] = mesh_.to_vertex(h1);
        verts[2] = mesh_.to_vertex(h2);

        overlap_[f] = std::vector<Face>{f};
    }
}

double IntrinsicTransfer::edge_length(Edge e) const
{
    if (!e.is_valid() || !mesh_.is_valid(e) || mesh_.is_deleted(e))
        throw std::invalid_argument(
            "IntrinsicTransfer::edge_length: invalid or deleted edge");
    return length_[e];
}

bool IntrinsicTransfer::flip(Edge e)
{
    if (!e.is_valid() || !mesh_.is_valid(e) || mesh_.is_deleted(e))
        return false;
    if (mesh_.is_boundary(e))
        return false;

    const Halfedge h0 = mesh_.halfedge(e, 0);
    const Halfedge h1 = mesh_.opposite_halfedge(h0);
    const Face fa = mesh_.face(h0);
    const Face fb = mesh_.face(h1);
    if (!fa.is_valid() || !fb.is_valid() || fa == fb)
        return false;

    const Halfedge a1 = mesh_.next_halfedge(h0);
    const Halfedge a2 = mesh_.prev_halfedge(h0);
    const Halfedge b1 = mesh_.next_halfedge(h1);
    const Halfedge b2 = mesh_.prev_halfedge(h1);

    // endpoints of the flipped edge and the two opposite vertices
    const Vertex v2 = mesh_.to_vertex(a1);
    const Vertex v3 = mesh_.to_vertex(b1);

    if (v2 == v3)
        return false;
    if (mesh_.find_halfedge(v2, v3).is_valid())
        return false;

    const double l01 = length_[e];
    const double l12 = length_[mesh_.edge(a1)];
    const double l20 = length_[mesh_.edge(a2)];
    // b1 runs v0->v3, b2 runs v3->v1
    const double l03 = length_[mesh_.edge(b1)];
    const double l13 = length_[mesh_.edge(b2)];

    if (!(area_from_lengths(l01, l12, l20) > 0.0) ||
        !(area_from_lengths(l01, l13, l03) > 0.0))
        return false;

    // Unfold the two triangles into the plane: v0 at the origin, v1 on
    // the positive x axis, the two opposite vertices on opposite sides.
    const Vec2 p0(0.0, 0.0);
    const Vec2 p1(l01, 0.0);
    const auto [p2_left, p2_right] =
        intersect_circles(p0, p1, l20, l12);
    const auto [p3_left, p3_right] =
        intersect_circles(p0, p1, l03, l13);
    const Vec2 p2 = p2_left;
    const Vec2 p3 = p3_right;
    if (!p2.allFinite() || !p3.allFinite())
        return false;

    const double scale =
        std::max(l01, std::max({l12, l20, l03, l13}));
    const double tol = kGeomEps * scale * scale;

    // Strict convexity of the unfolded quadrilateral, traversed
    // counter-clockwise as v0 -> v3 -> v1 -> v2 (v2 above, v3 below).
    if (orient2(p0, p3, p1) <= tol || orient2(p3, p1, p2) <= tol ||
        orient2(p1, p2, p0) <= tol || orient2(p2, p0, p3) <= tol)
        return false;

    const double new_length = (p3 - p2).norm();
    if (!std::isfinite(new_length) || new_length <= 0.0)
        return false;

    // All checks passed: grow the source-face overlap lists, then perform
    // the topological flip reusing the edge slot and update its metric.
    std::vector<Face> merged;
    const auto& list_a = overlap_[fa];
    const auto& list_b = overlap_[fb];
    merged.reserve(list_a.size() + list_b.size());
    for (auto face : list_a)
        merged.push_back(face);
    for (auto face : list_b)
        if (std::find(merged.begin(), merged.end(), face) == merged.end())
            merged.push_back(face);

    mesh_.flip(e);
    length_[e] = new_length;
    overlap_[fa] = merged;
    overlap_[fb] = merged;
    return true;
}

std::array<Vec2, 3> IntrinsicTransfer::unfold_source_patch(
    Face f, std::unordered_map<IndexType, Vec2>& positions) const
{
    const Halfedge h = mesh_.halfedge(f);
    const Vertex cv0 = mesh_.to_vertex(h);
    const Vertex cv1 = mesh_.to_vertex(mesh_.next_halfedge(h));
    const Vertex cv2 = mesh_.to_vertex(mesh_.prev_halfedge(h));

    // h runs cv2->cv0, next(h) runs cv0->cv1, prev(h) runs cv1->cv2
    const std::array<double, 3> cur_lengths = {
        length_[mesh_.edge(mesh_.next_halfedge(h))], // |cv0 cv1|
        length_[mesh_.edge(h)],                      // |cv0 cv2|
        length_[mesh_.edge(mesh_.prev_halfedge(h))]}; // |cv1 cv2|
    const auto layout = layout_from_lengths(cur_lengths);

    positions.clear();
    positions.emplace(cv0.idx(), layout[0]);
    positions.emplace(cv1.idx(), layout[1]);
    positions.emplace(cv2.idx(), layout[2]);

    // Metric-constrained unfolding of the source patch. A vertex is placed
    // from two placed neighbors by circle intersection; when three or more
    // intrinsic distances are available the correct solution is selected
    // by minimizing the metric mismatch, which is decisive and invariant
    // to reflections. Vertices with only two anchors are deferred until
    // no constrained placement remains and then resolved topologically.
    const auto& patch = overlap_[f];

    std::unordered_set<IndexType> patch_vertices;
    for (Face g : patch)
        for (Vertex vx : source_vertices_[g.idx()])
            patch_vertices.insert(vx.idx());

    struct EdgeFaces
    {
        Face faces[2];
    };
    std::unordered_map<unsigned long long, EdgeFaces> edge_faces;
    for (Face g : patch)
    {
        const auto& verts = source_vertices_[g.idx()];
        for (int k = 0; k < 3; ++k)
        {
            IndexType x = verts[k].idx();
            IndexType y = verts[(k + 1) % 3].idx();
            if (x > y)
                std::swap(x, y);
            const auto key =
                (static_cast<unsigned long long>(x) << 32) | y;
            auto& entry = edge_faces[key];
            if (!entry.faces[0].is_valid())
                entry.faces[0] = g;
            else
                entry.faces[1] = g;
        }
    }

    auto source_edge_key = [](IndexType x, IndexType y) {
        if (x > y)
            std::swap(x, y);
        return (static_cast<unsigned long long>(x) << 32) | y;
    };

    // traversal direction of a stored triangle over the edge va-vb
    auto direction = [](const std::array<Vertex, 3>& verts, Vertex va,
                        Vertex vb) {
        for (int k = 0; k < 3; ++k)
        {
            if (verts[k] == va && verts[(k + 1) % 3] == vb)
                return +1;
            if (verts[k] == vb && verts[(k + 1) % 3] == va)
                return -1;
        }
        return 0;
    };

    const std::array<Vertex, 3> current_verts = {cv0, cv1, cv2};

    auto metric_mismatch = [&](IndexType vertex, const Vec2& candidate) {
        double mismatch = 0.0;
        for (const auto& [neighbor, distance] :
             source_adjacency_[vertex])
        {
            const auto it = positions.find(neighbor);
            if (it == positions.end())
                continue;
            mismatch +=
                std::abs((candidate - it->second).norm() - distance);
        }
        return mismatch;
    };

    auto place_vertex = [&](IndexType vm) -> bool {
        std::vector<std::pair<IndexType, Vec2>> anchors;
        for (const auto& [neighbor, distance] : source_adjacency_[vm])
        {
            const auto it = positions.find(neighbor);
            if (it != positions.end())
                anchors.emplace_back(neighbor, it->second);
        }
        if (anchors.size() < 2)
            return false;

        const IndexType u = anchors[0].first;
        const IndexType v = anchors[1].first;
        double la = 0.0, lb = 0.0;
        for (const auto& [neighbor, distance] : source_adjacency_[vm])
        {
            if (neighbor == u)
                la = distance;
            if (neighbor == v)
                lb = distance;
        }
        auto [left, right] =
            intersect_circles(anchors[0].second, anchors[1].second, la,
                              lb);
        const double score_left = metric_mismatch(vm, left);
        const double score_right = metric_mismatch(vm, right);

        bool choose_left;
        if (std::abs(score_left - score_right) >
            kGeomEps * std::max(la, lb))
        {
            choose_left = score_left < score_right;
        }
        else
        {
            // Tie: only the two anchor distances constrain the vertex.
            bool resolved = false;
            choose_left = true;
            const auto eit = edge_faces.find(source_edge_key(u, v));
            if (eit != edge_faces.end())
            {
                for (Face gx : eit->second.faces)
                {
                    if (!gx.is_valid())
                        continue;
                    Vertex w;
                    bool has_w = false;
                    for (Vertex vx : source_vertices_[gx.idx()])
                        if (vx.idx() != u && vx.idx() != v)
                        {
                            w = vx;
                            has_w = true;
                        }
                    if (has_w && w.idx() != vm &&
                        positions.count(w.idx()))
                    {
                        // reflect across the shared edge
                        choose_left = orient2(positions.at(u),
                                              positions.at(v),
                                              positions.at(w.idx())) < 0.0;
                        resolved = true;
                        break;
                    }
                }
            }
            if (!resolved)
            {
                // Boundary edge: decide from the current triangle when
                // both anchors belong to it; otherwise wait.
                bool u_cur = false, v_cur = false;
                Vertex cur_opposite;
                for (Vertex vx : current_verts)
                {
                    if (vx.idx() == u)
                        u_cur = true;
                    else if (vx.idx() == v)
                        v_cur = true;
                    else
                        cur_opposite = vx;
                }
                if (!(u_cur && v_cur))
                    return false;

                int src_dir = 0;
                for (Face gx : patch)
                {
                    const auto& verts = source_vertices_[gx.idx()];
                    bool has_vm = false;
                    for (Vertex vx : verts)
                        if (vx.idx() == vm)
                            has_vm = true;
                    if (!has_vm)
                        continue;
                    src_dir = direction(verts, Vertex(u), Vertex(v));
                    if (src_dir != 0)
                        break;
                }
                const bool opposite =
                    src_dir != direction(current_verts, Vertex(u),
                                         Vertex(v));
                const bool reference_on_left =
                    orient2(positions.at(u), positions.at(v),
                            positions.at(cur_opposite.idx())) >= 0.0;
                choose_left = opposite != reference_on_left;
            }
        }

        positions.emplace(vm, choose_left ? left : right);
        return true;
    };

    // Tier A first: only place vertices with three or more anchors, where
    // the metric score is decisive. Tier B (two-anchor, topological) runs
    // only once no constrained placement remains.
    bool progressed = true;
    while (progressed)
    {
        progressed = false;
        std::vector<IndexType> tier_b;
        for (IndexType vm : patch_vertices)
        {
            if (positions.count(vm))
                continue;
            std::size_t n_anchors = 0;
            for (const auto& [neighbor, distance] :
                 source_adjacency_[vm])
            {
                (void)distance;
                if (positions.count(neighbor))
                    ++n_anchors;
            }
            if (n_anchors >= 3)
            {
                if (place_vertex(vm))
                    progressed = true;
            }
            else if (n_anchors == 2)
            {
                tier_b.push_back(vm);
            }
        }
        if (!progressed)
        {
            for (IndexType vm : tier_b)
                if (!positions.count(vm) && place_vertex(vm))
                    progressed = true;
        }
    }

    return layout;
}

std::vector<double>
IntrinsicTransfer::project(const std::vector<double>& source_values) const
{
    if (source_values.size() != initial_vertices_size_)
        throw std::invalid_argument(
            "IntrinsicTransfer::project: source value array has wrong size");
    for (auto v : mesh_.vertices())
        if (!std::isfinite(source_values[v.idx()]))
            throw std::invalid_argument(
                "IntrinsicTransfer::project: non-finite source value");

    const auto n_slots = mesh_.vertices_size();
    std::vector<int> compressed(n_slots, -1);
    int n_dofs = 0;
    for (auto v : mesh_.vertices())
        if (!mesh_.is_isolated(v))
            compressed[v.idx()] = n_dofs++;

    Triplets triplets;
    Eigen::VectorXd rhs = Eigen::VectorXd::Zero(n_dofs);

    for (auto f : mesh_.faces())
    {
        const Halfedge h = mesh_.halfedge(f);
        const Vertex cv0 = mesh_.to_vertex(h);
        const Vertex cv1 = mesh_.to_vertex(mesh_.next_halfedge(h));
        const Vertex cv2 = mesh_.to_vertex(mesh_.prev_halfedge(h));
        const std::array<Vertex, 3> cur_vertices = {cv0, cv1, cv2};

        std::unordered_map<IndexType, Vec2> positions;
        const auto cur = unfold_source_patch(f, positions);

        double coord_scale = 1.0;
        for (const auto& p : cur)
            coord_scale = std::max(coord_scale, p.cwiseAbs().maxCoeff());
        const double dist_tol = kGeomEps * coord_scale;
        const double area_tol = dist_tol * dist_tol;

        for (Face g : overlap_[f])
        {
            const auto& stored_src = source_vertices_[g.idx()];
            std::array<Vec2, 3> src;
            std::array<Vertex, 3> src_vertices;
            bool complete = true;
            for (int k = 0; k < 3; ++k)
            {
                const auto it = positions.find(stored_src[k].idx());
                if (it == positions.end())
                {
                    complete = false;
                    break;
                }
                src[k] = it->second;
                src_vertices[k] = stored_src[k];
            }
            if (!complete)
                continue;
            if (triangle_area(src[0], src[1], src[2]) <= 0.0)
                continue;

            // Unfolding can reflect a source triangle; reorder both the
            // planar points and the matching vertex handles to CCW before
            // the half-plane clipping (the barycentric mapping stays
            // valid under the matching vertex permutation).
            if (orient2(src[0], src[1], src[2]) < 0.0)
            {
                std::swap(src[1], src[2]);
                std::swap(src_vertices[1], src_vertices[2]);
            }

            const auto poly =
                intersect_triangles(cur, src, dist_tol);
            if (poly.size() < 3)
                continue;

            // fan triangulation of the convex intersection polygon
            for (std::size_t k = 1; k + 1 < poly.size(); ++k)
            {
                const std::array<Vec2, 3> tri = {poly[0], poly[k],
                                                 poly[k + 1]};
                if (triangle_area(tri[0], tri[1], tri[2]) <= area_tol)
                    continue;

                const PieceFields pf = evaluate_piece(
                    cur, src, src_vertices, source_values, tri);

                for (int i = 0; i < 3; ++i)
                {
                    const int ri = compressed[cur_vertices[i].idx()];
                    if (ri < 0)
                        continue;
                    rhs[ri] += integrate_product(
                        pf.current[i], pf.source, pf.area, pf.moment);
                    for (int j = 0; j < 3; ++j)
                    {
                        const int rj = compressed[cur_vertices[j].idx()];
                        if (rj < 0)
                            continue;
                        triplets.emplace_back(
                            ri, rj,
                            integrate_product(pf.current[i],
                                              pf.current[j], pf.area,
                                              pf.moment));
                    }
                }
            }
        }
    }

    SparseMatrix mass(n_dofs, n_dofs);
    mass.setFromTriplets(triplets.begin(), triplets.end());

    Eigen::VectorXd solution = Eigen::VectorXd::Zero(n_dofs);
    if (n_dofs > 0)
    {
        Eigen::SimplicialLDLT<SparseMatrix> solver;
        solver.compute(mass);
        if (solver.info() != Eigen::Success)
            throw SolverException(
                "IntrinsicTransfer::project: failed to factorize mass "
                "matrix");
        solution = solver.solve(rhs);
        if (solver.info() != Eigen::Success)
            throw SolverException(
                "IntrinsicTransfer::project: failed to solve mass system");
    }

    std::vector<double> result(initial_vertices_size_, 0.0);
    for (auto v : mesh_.vertices())
    {
        if (mesh_.is_isolated(v))
            result[v.idx()] = source_values[v.idx()];
        else
            result[v.idx()] = solution[compressed[v.idx()]];
    }
    return result;
}

} // namespace pmp
