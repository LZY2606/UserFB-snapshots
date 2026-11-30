// Copyright 2011-2020 the Polygon Mesh Processing Library contributors.
// SPDX-License-Identifier: MIT

#include "pmp/algorithms/remeshing.h"

#include <Eigen/Dense>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <numbers>
#include <vector>

#include "pmp/algorithms/barycentric_coordinates.h"
#include "pmp/algorithms/distance_point_triangle.h"
#include "pmp/algorithms/normals.h"
#include "pmp/bounding_box.h"

namespace pmp {
namespace {

using Metric = Matrix<Scalar, 3, 3>;

// ---------------------------------------------------------------------------
// KD-tree over the triangles of the frozen reference surface.
// ---------------------------------------------------------------------------

class ReferenceKdTree
{
public:
    explicit ReferenceKdTree(const SurfaceMesh& mesh,
                             unsigned int max_faces = 10,
                             unsigned int max_depth = 30)
    {
        const auto points = mesh.get_vertex_property<Point>("v:point");
        face_points_.reserve(mesh.n_faces());
        for (const auto& f : mesh.faces())
        {
            auto v = mesh.vertices(f);
            const auto& p0 = points[*v];
            ++v;
            const auto& p1 = points[*v];
            ++v;
            const auto& p2 = points[*v];
            face_points_.push_back({p0, p1, p2});
        }

        root_ = new Node();
        root_->faces.reserve(mesh.n_faces());
        for (const auto& f : mesh.faces())
            root_->faces.push_back(f);
        build_recurse(root_, max_faces, max_depth);
    }

    ~ReferenceKdTree() { delete root_; }

    struct Nearest
    {
        Scalar dist{std::numeric_limits<Scalar>::max()};
        Face face;
        Point point;
    };

    Nearest nearest(const Point& p) const
    {
        Nearest data;
        nearest_recurse(root_, p, data);
        return data;
    }

private:
    struct Node
    {
        ~Node()
        {
            delete left;
            delete right;
        }

        unsigned char axis{0};
        Scalar split{0};
        std::vector<Face> faces;
        Node* left{nullptr};
        Node* right{nullptr};
    };

    void build_recurse(Node* node, unsigned int max_handles,
                       unsigned int depth)
    {
        if (depth == 0 || node->faces.size() <= max_handles)
            return;

        BoundingBox bbox;
        for (const auto& f : node->faces)
        {
            const auto& pos = face_points_[f.idx()];
            bbox += pos[0];
            bbox += pos[1];
            bbox += pos[2];
        }

        Point bb = bbox.max() - bbox.min();
        Scalar length = bb[0];
        int axis = 0;
        if (bb[1] > length)
            length = bb[(axis = 1)];
        if (bb[2] > length)
            length = bb[(axis = 2)];

        const Scalar split = bbox.center()[axis];

        auto* left = new Node();
        auto* right = new Node();
        left->faces.reserve(node->faces.size() / 2);
        right->faces.reserve(node->faces.size() / 2);

        for (const auto& f : node->faces)
        {
            const auto& pos = face_points_[f.idx()];
            bool l = false, r = false;
            for (int k = 0; k < 3; ++k)
            {
                if (pos[k][axis] <= split)
                    l = true;
                else
                    r = true;
            }
            if (l)
                left->faces.push_back(f);
            if (r)
                right->faces.push_back(f);
        }

        if (left->faces.empty() || right->faces.empty() ||
            left->faces.size() == node->faces.size() ||
            right->faces.size() == node->faces.size())
        {
            node->faces.shrink_to_fit();
            delete left;
            delete right;
            return;
        }

        node->axis = static_cast<unsigned char>(axis);
        node->split = split;
        node->left = left;
        node->right = right;
        node->faces.shrink_to_fit();
        build_recurse(node->left, max_handles, depth - 1);
        build_recurse(node->right, max_handles, depth - 1);
    }

    void nearest_recurse(const Node* node, const Point& point,
                         Nearest& data) const
    {
        if (!node->left)
        {
            for (const auto& f : node->faces)
            {
                const auto& pos = face_points_[f.idx()];
                Point nearest_point;
                Scalar d = dist_point_triangle(point, pos[0], pos[1], pos[2],
                                                nearest_point);
                // deterministic tie-break: keep the smallest initial face id
                if (d < data.dist ||
                    (std::fabs(d - data.dist) <=
                         Scalar(1e-12) *
                             std::max(Scalar(1), data.dist) &&
                     (!data.face.is_valid() || f.idx() < data.face.idx())))
                {
                    data.dist = d;
                    data.face = f;
                    data.point = nearest_point;
                }
            }
        }
        else
        {
            const Scalar dist = point[node->axis] - node->split;
            if (dist <= 0.0)
            {
                nearest_recurse(node->left, point, data);
                if (std::fabs(dist) < data.dist)
                    nearest_recurse(node->right, point, data);
            }
            else
            {
                nearest_recurse(node->right, point, data);
                if (std::fabs(dist) < data.dist)
                    nearest_recurse(node->left, point, data);
            }
        }
    }

    Node* root_{nullptr};
    std::vector<std::array<Point, 3>> face_points_;
};

// ---------------------------------------------------------------------------
// Anisotropic, tensor-driven remeshing.
// ---------------------------------------------------------------------------

class AnisotropicRemeshing
{
public:
    explicit AnisotropicRemeshing(SurfaceMesh& mesh)
        : mesh_(mesh), points_(mesh.vertex_property<Point>("v:point"))
    {
        if (!mesh_.is_triangle_mesh())
            throw InvalidInputException("Input is not a triangle mesh!");

        metric_ = mesh_.get_vertex_property<Metric>("v:metric");
        if (!metric_)
            throw InvalidInputException(
                "Missing vertex property \"v:metric\" of type Matrix<Scalar,3,3>!");

        validate_input();

        has_feature_vertices_ = mesh_.has_vertex_property("v:feature");
        has_feature_edges_ = mesh_.has_edge_property("e:feature");
    }

    void run(unsigned int iterations)
    {
        // zero iterations: validation only, no edits of any kind
        if (iterations == 0)
            return;

        vertex_normals(mesh_);
        vnormal_ = mesh_.vertex_property<Point>("v:normal");

        preprocessing();

        for (unsigned int i = 0; i < iterations; ++i)
        {
            split_long_edges();
            vertex_normals(mesh_);
            collapse_short_edges();
            flip_edges();
            tangential_smoothing(5);
        }

        remove_caps();
        postprocessing();
    }

private:
    // -- validation --------------------------------------------------------

    void validate_input() const
    {
        for (auto v : mesh_.vertices())
        {
            const Point& p = points_[v];
            for (int k = 0; k < 3; ++k)
                if (!std::isfinite(p[k]))
                    throw InvalidInputException(
                        "Non-finite vertex coordinate in input mesh!");

            const Metric& m = metric_[v];
            Scalar scale(1);
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                {
                    if (!std::isfinite(m(i, j)))
                        throw InvalidInputException(
                            "Non-finite entry in \"v:metric\"!");
                    scale = std::max(scale, std::fabs(m(i, j)));
                }

            // symmetry
            for (int i = 0; i < 3; ++i)
                for (int j = i + 1; j < 3; ++j)
                    if (std::fabs(m(i, j) - m(j, i)) >
                        Scalar(1e-10) * scale)
                        throw InvalidInputException(
                            "Non-symmetric matrix in \"v:metric\"!");

            // positive definiteness via LDL^T factorization
            Eigen::Matrix<Scalar, 3, 3> A;
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                    A(i, j) = Scalar(0.5) * (m(i, j) + m(j, i));

            Eigen::LDLT<Eigen::Matrix<Scalar, 3, 3>> ldlt(A);
            if (ldlt.info() != Eigen::Success)
                throw InvalidInputException(
                    "Non positive-definite matrix in \"v:metric\"!");

            const auto diag = ldlt.vectorD();
            const Scalar tol = Scalar(1e-12) * scale;
            for (int k = 0; k < 3; ++k)
                if (!(diag(k) > tol))
                    throw InvalidInputException(
                        "Non positive-definite matrix in \"v:metric\"!");
        }
    }

    // -- setup -------------------------------------------------------------

    void preprocessing()
    {
        vfeature_ = mesh_.vertex_property<bool>("v:feature", false);
        efeature_ = mesh_.edge_property<bool>("e:feature", false);
        vlocked_ = mesh_.add_vertex_property<bool>("v:locked", false);
        elocked_ = mesh_.add_edge_property<bool>("e:locked", false);

        // lock unselected vertices if a (non-empty) selection exists
        auto vselected = mesh_.get_vertex_property<bool>("v:selected");
        if (vselected)
        {
            bool has_selection = false;
            for (auto v : mesh_.vertices())
                if (vselected[v])
                {
                    has_selection = true;
                    break;
                }

            if (has_selection)
            {
                for (auto v : mesh_.vertices())
                    vlocked_[v] = !vselected[v];
                for (auto e : mesh_.edges())
                    elocked_[e] =
                        vlocked_[mesh_.vertex(e, 0)] ||
                        vlocked_[mesh_.vertex(e, 1)];
            }
        }

        // lock feature corners
        for (auto v : mesh_.vertices())
        {
            if (vfeature_[v])
            {
                int c = 0;
                for (auto h : mesh_.halfedges(v))
                    if (efeature_[mesh_.edge(h)])
                        ++c;
                if (c != 2)
                    vlocked_[v] = true;
            }
        }

        // freeze the input surface and its tensor field. this reference is
        // kept for the whole run and is never replaced by the working mesh.
        refmesh_ = std::make_shared<SurfaceMesh>();
        *refmesh_ = mesh_;
        vertex_normals(*refmesh_);
        refpoints_ = refmesh_->vertex_property<Point>("v:point");
        refnormals_ = refmesh_->vertex_property<Point>("v:normal");
        refmetrics_ = refmesh_->vertex_property<Metric>("v:metric");

        kd_tree_ = std::make_unique<ReferenceKdTree>(*refmesh_, 0);
    }

    void postprocessing()
    {
        mesh_.remove_vertex_property(vlocked_);
        mesh_.remove_edge_property(elocked_);
        if (!has_feature_vertices_)
            mesh_.remove_vertex_property(vfeature_);
        if (!has_feature_edges_)
            mesh_.remove_edge_property(efeature_);
    }

    // -- metric primitives -------------------------------------------------

    Scalar edge_length(Vertex v0, Vertex v1) const
    {
        const Point d = points_[v1] - points_[v0];
        const Metric m = Scalar(0.5) * (metric_[v0] + metric_[v1]);
        Scalar q = dot(d, m * d);
        if (!(q > 0.0))
            q = 0.0;
        return std::sqrt(q);
    }

    bool is_too_long(Vertex v0, Vertex v1) const
    {
        return edge_length(v0, v1) > Scalar(4.0 / 3.0);
    }

    bool is_too_short(Vertex v0, Vertex v1) const
    {
        return edge_length(v0, v1) < Scalar(4.0 / 5.0);
    }

    // metric triangle quality in [0,1], 1 for a metric-equilateral triangle
    Scalar triangle_quality(Vertex va, Vertex vb, Vertex vc) const
    {
        const Metric m =
            Scalar(1.0 / 3.0) *
            (metric_[va] + metric_[vb] + metric_[vc]);
        const Point d01 = points_[vb] - points_[va];
        const Point d02 = points_[vc] - points_[va];
        const Point d12 = points_[vc] - points_[vb];

        const Scalar l0 = dot(d01, m * d01);
        const Scalar l1 = dot(d02, m * d02);
        const Scalar l2 = dot(d12, m * d12);
        const Scalar denom = l0 + l1 + l2;
        if (!(denom > 0.0))
            return std::numeric_limits<Scalar>::lowest();

        const Scalar g12 = dot(d01, m * d02);
        const Scalar area2_sq = std::max(Scalar(0), l0 * l1 - g12 * g12);
        const Scalar area = Scalar(0.5) * std::sqrt(area2_sq);

        return Scalar(4.0) * std::numbers::sqrt3_v<Scalar> * area / denom;
    }

    std::array<Vertex, 3> face_vertices(Face f) const
    {
        auto v = mesh_.vertices(f);
        std::array<Vertex, 3> result{*v, *(++v), *(++v)};
        return result;
    }

    // Euclidean face normal from current positions
    Point face_normal(Vertex va, Vertex vb, Vertex vc) const
    {
        return cross(points_[vb] - points_[va],
                     points_[vc] - points_[va]);
    }

    Point face_normal_points(const Point& a, const Point& b,
                             const Point& c) const
    {
        return cross(b - a, c - a);
    }

    // normal magnitude below this threshold counts as a degenerate face
    Scalar degeneracy_threshold_points(const Point& a, const Point& b,
                                        const Point& c) const
    {
        const Scalar l2 =
            sqrnorm(b - a) + sqrnorm(c - b) + sqrnorm(a - c);
        return Scalar(1e-12) * std::max(Scalar(1e-20), l2);
    }

    // -- reference projection / tensor transport ---------------------------

    struct Projection
    {
        Point point;
        Point normal;
        Metric metric;
    };

    Projection project_point(const Point& p) const
    {
        const auto nn = kd_tree_->nearest(p);
        auto fv = refmesh_->vertices(nn.face);
        const Vertex r0 = *fv;
        const Vertex r1 = *(++fv);
        const Vertex r2 = *(++fv);

        Point b = barycentric_coordinates(nn.point, refpoints_[r0],
                                          refpoints_[r1], refpoints_[r2]);
        // guard against tiny negative barycentric weights
        for (int k = 0; k < 3; ++k)
            b[k] = std::max(Scalar(0), b[k]);
        const Scalar sum = b[0] + b[1] + b[2];
        if (sum > 0)
            b *= Scalar(1) / sum;
        else
            b = Point(1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0);

        Projection result;
        result.point = nn.point;
        result.normal = normalize(refnormals_[r0] * b[0] +
                                  refnormals_[r1] * b[1] +
                                  refnormals_[r2] * b[2]);
        result.metric = refmetrics_[r0] * b[0] + refmetrics_[r1] * b[1] +
                        refmetrics_[r2] * b[2];
        // symmetrize to avoid numerical drift
        result.metric =
            Scalar(0.5) * (result.metric + transpose(result.metric));
        return result;
    }

    // full projection: position, normal and metric come from the reference
    void project_to_reference(Vertex v)
    {
        const Projection pr = project_point(points_[v]);
        points_[v] = pr.point;
        vnormal_[v] = pr.normal;
        metric_[v] = pr.metric;
    }

    // metric-only refresh, keeping the current position (feature polylines)
    void transport_metric(Vertex v)
    {
        metric_[v] = project_point(points_[v]).metric;
    }

    // project onto the reference surface, but refuse any target position
    // that would degenerate or invert an incident face; in that case the
    // current position is kept and only the tensor is refreshed.
    void safe_project_to_reference(Vertex v)
    {
        const Projection pr = project_point(points_[v]);

        std::vector<Point> old_normals;
        old_normals.reserve(mesh_.valence(v));
        for (auto f : mesh_.faces(v))
        {
            auto verts = face_vertices(f);
            old_normals.push_back(
                face_normal(verts[0], verts[1], verts[2]));
        }

        if (move_is_valid(v, pr.point, old_normals))
        {
            points_[v] = pr.point;
            vnormal_[v] = pr.normal;
            metric_[v] = pr.metric;
        }
        else
        {
            metric_[v] = pr.metric;
        }
    }

    // -- edge splitting ----------------------------------------------------

    void split_long_edges()
    {
        bool ok = false;
        for (int pass = 0; !ok && pass < 10; ++pass)
        {
            ok = true;
            for (auto e : mesh_.edges())
            {
                Vertex v0 = mesh_.vertex(e, 0);
                Vertex v1 = mesh_.vertex(e, 1);

                if (!elocked_[e] && is_too_long(v0, v1))
                {
                    const bool is_feature = efeature_[e];
                    const bool is_boundary = mesh_.is_boundary(e);

                    // geometric midpoint first, reference field afterwards
                    const Point midpoint =
                        (points_[v0] + points_[v1]) * Scalar(0.5);
                    Vertex vnew = mesh_.add_vertex(midpoint);
                    mesh_.split(e, vnew);

                    vnormal_[vnew] = vertex_normal(mesh_, vnew);

                    if (is_feature)
                    {
                        Edge enew = is_boundary
                                        ? Edge(mesh_.n_edges() - 2)
                                        : Edge(mesh_.n_edges() - 3);
                        efeature_[enew] = true;
                        vfeature_[vnew] = true;
                        // stay on the feature polyline, only fetch the
                        // tensor from the frozen reference field
                        points_[vnew] = midpoint;
                        transport_metric(vnew);
                    }
                    else if (is_boundary)
                    {
                        // boundary vertices stay exactly on the boundary
                        // polyline; only the tensor is transported
                        points_[vnew] = midpoint;
                        transport_metric(vnew);
                    }
                    else
                    {
                        project_to_reference(vnew);
                    }

                    ok = false;
                }
            }
        }
    }

    // -- edge collapse -----------------------------------------------------

    // check that replacing vrem by vkeep keeps every surviving incident
    // face non-degenerate and consistently oriented. The two faces of the
    // collapsed edge are removed by the operation and are skipped.
    bool collapse_geometrically_ok(Vertex vrem, Vertex vkeep) const
    {
        for (auto f : mesh_.faces(vrem))
        {
            auto verts = face_vertices(f);
            bool contains_keep = false;
            for (auto w : verts)
                if (w == vkeep)
                    contains_keep = true;
            if (contains_keep)
                continue; // this face is removed by the collapse

            const Point old_n =
                face_normal(verts[0], verts[1], verts[2]);

            Point q[3];
            for (int k = 0; k < 3; ++k)
                q[k] = (verts[k] == vrem) ? points_[vkeep]
                                          : points_[verts[k]];

            const Point new_n = face_normal_points(q[0], q[1], q[2]);
            if (norm(new_n) <=
                degeneracy_threshold_points(q[0], q[1], q[2]))
                return false;
            if (dot(old_n, new_n) <= 0.0)
                return false;
        }
        return true;
    }

    void collapse_short_edges()
    {
        bool ok = false;
        for (int pass = 0; !ok && pass < 10; ++pass)
        {
            ok = true;

            for (auto e : mesh_.edges())
            {
                if (mesh_.is_deleted(e) || elocked_[e])
                    continue;

                Halfedge h10 = mesh_.halfedge(e, 0);
                Halfedge h01 = mesh_.halfedge(e, 1);
                Vertex v0 = mesh_.to_vertex(h10);
                Vertex v1 = mesh_.to_vertex(h01);

                if (!is_too_short(v0, v1))
                    continue;

                bool b0 = mesh_.is_boundary(v0);
                bool b1 = mesh_.is_boundary(v1);
                bool l0 = vlocked_[v0];
                bool l1 = vlocked_[v1];
                bool f0 = vfeature_[v0];
                bool f1 = vfeature_[v1];
                bool hcol01 = true, hcol10 = true;

                // boundary rules
                if (b0 && b1)
                {
                    if (!mesh_.is_boundary(e))
                        continue;
                }
                else if (b0)
                    hcol01 = false;
                else if (b1)
                    hcol10 = false;

                // locked rules
                if (l0 && l1)
                    continue;
                else if (l0)
                    hcol01 = false;
                else if (l1)
                    hcol10 = false;

                // feature rules
                if (f0 && f1)
                {
                    if (!efeature_[e])
                        continue;

                    Halfedge h0 = mesh_.prev_halfedge(h01);
                    Halfedge h1 = mesh_.next_halfedge(h10);
                    if (efeature_[mesh_.edge(h0)] ||
                        efeature_[mesh_.edge(h1)])
                        hcol01 = false;
                    h0 = mesh_.prev_halfedge(h10);
                    h1 = mesh_.next_halfedge(h01);
                    if (efeature_[mesh_.edge(h0)] ||
                        efeature_[mesh_.edge(h1)])
                        hcol10 = false;
                }
                else if (f0)
                    hcol01 = false;
                else if (f1)
                    hcol10 = false;

                // topological rules
                const bool collapse_ok = mesh_.is_collapse_ok(h01);
                if (hcol01)
                    hcol01 = collapse_ok;
                if (hcol10)
                    hcol10 = collapse_ok;

                if (hcol01 && hcol10)
                {
                    if (mesh_.valence(v0) < mesh_.valence(v1))
                        hcol10 = false;
                    else
                        hcol01 = false;
                }

                // hcol10: v1 collapses into v0; hcol01: v0 into v1
                if (hcol10)
                    try_collapse(h10, v1, v0, hcol10);
                else if (hcol01)
                    try_collapse(h01, v0, v1, hcol01);

                if (hcol10 || hcol01)
                    ok = false;
            }
        }

        mesh_.garbage_collection();
    }

    // vrem is removed, vkeep survives. the flag is cleared when the extra
    // metric/geometry checks reject the collapse.
    void try_collapse(Halfedge h, Vertex vrem, Vertex vkeep, bool& allowed)
    {
        // tensor the survivor would carry after the collapse
        const Metric candidate_metric =
            project_point(points_[vkeep]).metric;

        // metric lengths of all edges incident to the survivor afterwards
        for (auto vv : mesh_.vertices(vrem))
        {
            if (vv == vkeep)
                continue;
            const Point d = points_[vv] - points_[vkeep];
            const Metric m =
                Scalar(0.5) * (candidate_metric + metric_[vv]);
            Scalar q = dot(d, m * d);
            if (q > sqr(Scalar(4.0 / 3.0)))
            {
                allowed = false;
                return;
            }
        }

        if (!collapse_geometrically_ok(vrem, vkeep))
        {
            allowed = false;
            return;
        }

        mesh_.collapse(h);
        metric_[vkeep] = candidate_metric;
    }

    static Scalar sqr(Scalar x) { return x * x; }

    // -- edge flipping -----------------------------------------------------

    // quality of a hypothetical triangle with the given cyclic ordering
    Scalar hypothetical_quality(const std::array<Vertex, 3>& verts,
                                int permutation) const
    {
        static constexpr int perms[2][3] = {{0, 1, 2}, {0, 2, 1}};
        const auto& p = perms[permutation];
        const Vertex a = verts[p[0]];
        const Vertex b = verts[p[1]];
        const Vertex c = verts[p[2]];
        const Metric m =
            Scalar(1.0 / 3.0) * (metric_[a] + metric_[b] + metric_[c]);
        const Point d01 = points_[b] - points_[a];
        const Point d02 = points_[c] - points_[a];
        const Point d12 = points_[c] - points_[b];
        const Scalar l0 = dot(d01, m * d01);
        const Scalar l1 = dot(d02, m * d02);
        const Scalar l2 = dot(d12, m * d12);
        const Scalar denom = l0 + l1 + l2;
        if (!(denom > 0.0))
            return std::numeric_limits<Scalar>::lowest();
        const Scalar g12 = dot(d01, m * d02);
        const Scalar area2_sq = std::max(Scalar(0), l0 * l1 - g12 * g12);
        const Scalar area = Scalar(0.5) * std::sqrt(area2_sq);
        return Scalar(4.0) * std::numbers::sqrt3_v<Scalar> * area / denom;
    }

    void flip_edges()
    {
        bool ok = false;
        for (int pass = 0; !ok && pass < 10; ++pass)
        {
            ok = true;
            for (auto e : mesh_.edges())
            {
                if (elocked_[e] || efeature_[e] || !mesh_.is_flip_ok(e))
                    continue;

                Halfedge h = mesh_.halfedge(e, 0);
                Vertex v0 = mesh_.to_vertex(h);
                Vertex v2 = mesh_.to_vertex(mesh_.next_halfedge(h));
                h = mesh_.halfedge(e, 1);
                Vertex v1 = mesh_.to_vertex(h);
                Vertex v3 = mesh_.to_vertex(mesh_.next_halfedge(h));

                if (vlocked_[v0] || vlocked_[v1] || vlocked_[v2] ||
                    vlocked_[v3])
                    continue;

                // current worst metric quality on the two triangles
                const Scalar q_old =
                    std::min(triangle_quality(v0, v2, v1),
                             triangle_quality(v1, v3, v0));

                // the flipped edge connects v2 and v3; pick the cyclic
                // ordering of each new triangle that preserves orientation
                const Point old_n0 = face_normal(v0, v2, v1);
                const Point old_n1 = face_normal(v1, v3, v0);

                std::array<Vertex, 3> fa{v0, v2, v3};
                std::array<Vertex, 3> fb{v1, v2, v3};

                Point n_a0 = face_normal(fa[0], fa[1], fa[2]);
                Point n_b0 = face_normal(fb[0], fb[1], fb[2]);
                const int perm_a = (dot(n_a0, old_n0) > 0.0) ? 0 : 1;
                const int perm_b = (dot(n_b0, old_n1) > 0.0) ? 0 : 1;

                const Point n_a =
                    (perm_a == 0) ? n_a0
                                  : face_normal(fa[0], fa[2], fa[1]);
                const Point n_b =
                    (perm_b == 0) ? n_b0
                                  : face_normal(fb[0], fb[2], fb[1]);

                // never create degenerate or inverted faces
                const Point pa0 = points_[fa[0]], pa1 = points_[fa[1]],
                            pa2 = points_[fa[2]];
                const Point pb0 = points_[fb[0]], pb1 = points_[fb[1]],
                            pb2 = points_[fb[2]];
                if (norm(n_a) <=
                        degeneracy_threshold_points(pa0, pa1, pa2) ||
                    norm(n_b) <=
                        degeneracy_threshold_points(pb0, pb1, pb2) ||
                    dot(n_a, old_n0) <= 0.0 || dot(n_b, old_n1) <= 0.0)
                    continue;

                const Scalar q_new =
                    std::min(hypothetical_quality(fa, perm_a),
                             hypothetical_quality(fb, perm_b));

                // strict improvement only
                if (q_new > q_old + Scalar(1e-12))
                {
                    mesh_.flip(e);
                    ok = false;
                }
            }
        }
    }

    // -- tangential smoothing ----------------------------------------------

    struct FrozenNeighbor
    {
        Point position;
        Metric edge_metric; // mean tensor of the edge endpoints
        bool on_feature{false};
    };

    bool movable(Vertex v) const
    {
        return !mesh_.is_boundary(v) && !vlocked_[v];
    }

    // check that moving v to new_position leaves all incident faces
    // non-degenerate and oriented like before the move
    bool move_is_valid(Vertex v, const Point& new_position,
                       const std::vector<Point>& old_normals) const
    {
        size_t idx = 0;
        for (auto f : mesh_.faces(v))
        {
            auto verts = face_vertices(f);
            const Point& pa =
                (verts[0] == v) ? new_position : points_[verts[0]];
            const Point& pb =
                (verts[1] == v) ? new_position : points_[verts[1]];
            const Point& pc =
                (verts[2] == v) ? new_position : points_[verts[2]];
            const Point new_n = face_normal_points(pa, pb, pc);

            if (norm(new_n) <=
                degeneracy_threshold_points(pa, pb, pc))
                return false;
            if (dot(old_normals[idx], new_n) <= 0.0)
                return false;
            ++idx;
        }
        return true;
    }

    void tangential_smoothing(unsigned int iterations)
    {
        // freeze this round's neighbor field: neighbor handles, their
        // positions and the per-edge mean tensors
        std::vector<std::vector<FrozenNeighbor>> frozen(mesh_.vertices_size());
        for (auto v : mesh_.vertices())
        {
            if (!movable(v))
                continue;
            auto& entry = frozen[v.idx()];
            for (auto h : mesh_.halfedges(v))
            {
                Vertex vv = mesh_.to_vertex(h);
                entry.push_back(
                    {points_[vv],
                     Scalar(0.5) * (metric_[v] + metric_[vv]),
                     efeature_[mesh_.edge(h)]});
            }
        }

        // initial projection: valid normals and reference tensors for
        // vertices introduced by splitting
        for (auto v : mesh_.vertices())
        {
            if (!movable(v))
                continue;
            if (vfeature_[v])
                transport_metric(v);
            else
                safe_project_to_reference(v);
        }

        for (unsigned int it = 0; it < iterations; ++it)
        {
            for (auto v : mesh_.vertices())
            {
                if (!movable(v))
                    continue;

                if (vfeature_[v])
                    smooth_feature_vertex(v, frozen[v.idx()]);
                else
                    smooth_vertex(v, frozen[v.idx()]);
            }
            vertex_normals(mesh_);
        }

        // final projection back onto the reference surface
        for (auto v : mesh_.vertices())
        {
            if (!movable(v))
                continue;
            if (vfeature_[v])
                transport_metric(v);
            else
                safe_project_to_reference(v);
        }
    }

    // regular interior vertex: minimize the sum of squared metric edge
    // lengths against the frozen one-ring, then restrict to the tangent plane
    void smooth_vertex(Vertex v,
                       const std::vector<FrozenNeighbor>& frozen_neighbors)
    {
        Eigen::Matrix<Scalar, 3, 3> A =
            Eigen::Matrix<Scalar, 3, 3>::Zero();
        Eigen::Matrix<Scalar, 3, 1> b = Eigen::Matrix<Scalar, 3, 1>::Zero();

        for (const auto& nb : frozen_neighbors)
        {
            Eigen::Matrix<Scalar, 3, 3> M;
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                    M(i, j) = nb.edge_metric(i, j);
            A += M;
            b += M * Eigen::Matrix<Scalar, 3, 1>(nb.position[0],
                                                 nb.position[1],
                                                 nb.position[2]);
        }

        Eigen::Matrix<Scalar, 3, 1> x;
        Eigen::LDLT<Eigen::Matrix<Scalar, 3, 3>> ldlt(A);
        if (ldlt.info() != Eigen::Success)
        {
            Point c(0);
            for (const auto& nb : frozen_neighbors)
                c += nb.position;
            if (!frozen_neighbors.empty())
                c *= Scalar(1) / static_cast<Scalar>(frozen_neighbors.size());
            x = Eigen::Matrix<Scalar, 3, 1>(c[0], c[1], c[2]);
        }
        else
        {
            x = ldlt.solve(b);
        }

        Point target(x(0), x(1), x(2));
        Point u = target - points_[v];
        const Point n = vnormal_[v];
        u -= n * dot(u, n); // tangential restriction

        apply_backtracked_move(v, u, false);
    }

    // feature vertex: movement is restricted to the feature polyline.
    // the frozen feature neighbors and their per-edge mean tensors give a
    // 1D least-squares target projected onto the polyline tangent.
    void smooth_feature_vertex(
        Vertex v, const std::vector<FrozenNeighbor>& frozen_neighbors)
    {
        Point tangent(0);
        Scalar aa(0), bb(0);
        int count = 0;

        for (const auto& nb : frozen_neighbors)
        {
            if (!nb.on_feature)
                continue;

            const Point d = nb.position - points_[v];
            if (norm(d) <= std::numeric_limits<Scalar>::epsilon())
                continue;

            const Point dir = normalize(d);
            tangent += dir;

            const Metric M = nb.edge_metric;
            const Scalar w = dot(dir, M * dir);
            aa += w;
            bb += w * dot(d, dir);
            ++count;
        }

        if (count < 2 || aa <= 0.0 || norm(tangent) <= 0.0)
            return;

        tangent.normalize();
        Point u = tangent * (bb / aa);
        // restrict the 1D target to the polyline tangent
        u = tangent * dot(u, tangent);

        apply_backtracked_move(v, u, true);
    }

    // try progressively shorter steps; keep the original point if none is
    // legal. feature vertices stay on their polyline and only refresh the
    // tensor, regular vertices are projected onto the reference surface.
    void apply_backtracked_move(Vertex v, Point u, bool on_feature)
    {
        std::vector<Point> old_normals;
        old_normals.reserve(mesh_.valence(v));
        for (auto f : mesh_.faces(v))
        {
            auto verts = face_vertices(f);
            old_normals.push_back(
                face_normal(verts[0], verts[1], verts[2]));
        }

        const Point original = points_[v];
        Scalar alpha(1);
        for (int attempt = 0; attempt < 6; ++attempt)
        {
            const Point candidate = original + alpha * u;
            if (norm(candidate - original) <=
                Scalar(1e-14) * std::max(Scalar(1), norm(original)))
                break;

            if (on_feature)
            {
                if (!move_is_valid(v, candidate, old_normals))
                {
                    alpha *= Scalar(0.5);
                    continue;
                }
                points_[v] = candidate;
                transport_metric(v);
                return;
            }

            const Projection pr = project_point(candidate);
            if (!move_is_valid(v, pr.point, old_normals))
            {
                alpha *= Scalar(0.5);
                continue;
            }
            points_[v] = pr.point;
            vnormal_[v] = pr.normal;
            metric_[v] = pr.metric;
            return;
        }

        // no legal step: keep the original point and tensor
        points_[v] = original;
    }

    // -- cap removal -------------------------------------------------------

    void remove_caps()
    {
        const Scalar aa(std::cos(170.0 * std::numbers::pi / 180.0));

        for (auto e : mesh_.edges())
        {
            if (elocked_[e] || efeature_[e] || !mesh_.is_flip_ok(e))
                continue;

            Halfedge h = mesh_.halfedge(e, 0);
            Vertex va = mesh_.to_vertex(h);
            h = mesh_.next_halfedge(h);
            Vertex vb = mesh_.to_vertex(h);
            h = mesh_.halfedge(e, 1);
            Vertex vc = mesh_.to_vertex(h);
            h = mesh_.next_halfedge(h);
            Vertex vd = mesh_.to_vertex(h);

            const Scalar a0 =
                dot(normalize(points_[va] - points_[vb]),
                    normalize(points_[vc] - points_[vb]));
            const Scalar a1 =
                dot(normalize(points_[va] - points_[vd]),
                    normalize(points_[vc] - points_[vd]));

            if (std::min(a0, a1) >= aa)
                continue;

            const Scalar q_old =
                std::min(triangle_quality(va, vb, vc),
                         triangle_quality(vc, vd, va));

            const Point old_n0 = face_normal(va, vb, vc);
            const Point old_n1 = face_normal(vc, vd, va);
            std::array<Vertex, 3> fa{vb, va, vd};
            std::array<Vertex, 3> fb{vd, vc, vb};

            const Point n_a0 = face_normal(fa[0], fa[1], fa[2]);
            const Point n_b0 = face_normal(fb[0], fb[1], fb[2]);
            const int perm_a = (dot(n_a0, old_n0) > 0.0) ? 0 : 1;
            const int perm_b = (dot(n_b0, old_n1) > 0.0) ? 0 : 1;
            const Point n_a =
                (perm_a == 0) ? n_a0 : face_normal(fa[0], fa[2], fa[1]);
            const Point n_b =
                (perm_b == 0) ? n_b0 : face_normal(fb[0], fb[2], fb[1]);

            const Point pa0 = points_[fa[0]], pa1 = points_[fa[1]],
                        pa2 = points_[fa[2]];
            const Point pb0 = points_[fb[0]], pb1 = points_[fb[1]],
                        pb2 = points_[fb[2]];
            if (norm(n_a) <=
                    degeneracy_threshold_points(pa0, pa1, pa2) ||
                norm(n_b) <=
                    degeneracy_threshold_points(pb0, pb1, pb2) ||
                dot(n_a, old_n0) <= 0.0 || dot(n_b, old_n1) <= 0.0)
                continue;

            const Scalar q_new =
                std::min(hypothetical_quality(fa, perm_a),
                         hypothetical_quality(fb, perm_b));
            if (q_new > q_old + Scalar(1e-12))
                mesh_.flip(e);
        }
    }

    // -- data --------------------------------------------------------------

    SurfaceMesh& mesh_;
    VertexProperty<Point> points_;
    VertexProperty<Point> vnormal_;
    VertexProperty<Metric> metric_;

    bool has_feature_vertices_{false};
    bool has_feature_edges_{false};
    VertexProperty<bool> vfeature_;
    EdgeProperty<bool> efeature_;
    VertexProperty<bool> vlocked_;
    EdgeProperty<bool> elocked_;

    std::shared_ptr<SurfaceMesh> refmesh_;
    VertexProperty<Point> refpoints_;
    VertexProperty<Point> refnormals_;
    VertexProperty<Metric> refmetrics_;
    std::unique_ptr<ReferenceKdTree> kd_tree_;
};

} // namespace

void anisotropic_remeshing(SurfaceMesh& mesh, unsigned int iterations)
{
    AnisotropicRemeshing(mesh).run(iterations);
}

} // namespace pmp
