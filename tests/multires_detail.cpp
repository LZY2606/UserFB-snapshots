#include "task_support/check.h"

#include <cinolib/multires_detail.h>
#include <cinolib/meshes/trimesh.h>
#include <cinolib/subdivision_1_to_4.h>

#include <Eigen/Dense>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <set>
#include <vector>

using namespace cinolib;

namespace
{

const double EPS = 1e-9;

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::
// mesh builders
//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

// open, regularly triangulated grid sheet (with boundary)
Trimesh<> make_grid(uint nx, uint ny, double sx = 2.0, double sy = 2.0)
{
    std::vector<vec3d> verts;
    for(uint j = 0; j <= ny; ++j)
        for(uint i = 0; i <= nx; ++i)
            verts.emplace_back(sx * double(i) / double(nx) - 0.5 * sx,
                               sy * double(j) / double(ny) - 0.5 * sy, 0.0);
    std::vector<std::vector<uint>> polys;
    auto vid = [&](uint i, uint j) { return j * (nx + 1) + i; };
    for(uint j = 0; j < ny; ++j)
        for(uint i = 0; i < nx; ++i)
        {
            polys.push_back({ vid(i, j), vid(i + 1, j),     vid(i + 1, j + 1) });
            polys.push_back({ vid(i, j), vid(i + 1, j + 1), vid(i,     j + 1) });
        }
    return Trimesh<>(verts, polys);
}

// closed shell with mixed vertex valences
Trimesh<> make_octahedron()
{
    std::vector<vec3d> v =
    {
        vec3d( 1, 0, 0), vec3d(-1, 0, 0), vec3d(0, 1, 0),
        vec3d(0,-1, 0), vec3d(0, 0, 1), vec3d(0, 0,-1)
    };
    std::vector<std::vector<uint>> f =
    {
        {4,0,2},{4,2,1},{4,1,3},{4,3,0},
        {5,2,0},{5,1,2},{5,3,1},{5,0,3}
    };
    return Trimesh<>(v, f);
}

// two disconnected open components
Trimesh<> make_two_components()
{
    Trimesh<> a = make_grid(3, 3, 1.0, 1.0);
    Trimesh<> b = make_grid(2, 2, 1.0, 1.0);

    std::vector<vec3d> verts = a.vector_verts();
    uint offset = uint(verts.size());
    for(vec3d p : b.vector_verts()) verts.push_back(p + vec3d(5.0, 5.0, 0.0));

    std::vector<std::vector<uint>> polys = a.vector_polys();
    for(const auto & f : b.vector_polys())
        polys.push_back({ f[0] + offset, f[1] + offset, f[2] + offset });
    return Trimesh<>(verts, polys);
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::
// independent small dense weighted least squares kernel
//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

struct DenseLevel
{
    Eigen::MatrixXd P;                 // nf x nc midpoint interpolation
    Eigen::VectorXd masses;           // nf lumped masses
    std::vector<vec3d> rest_fine;
};

DenseLevel build_dense_level(const Trimesh<> & coarse, const Trimesh<> & fine,
                             const std::shared_ptr<SubdivisionReport> & report)
{
    uint nf = fine.num_verts();
    uint nc = coarse.num_verts();
    DenseLevel dl;
    dl.P = Eigen::MatrixXd::Zero(long(nf), long(nc));
    dl.masses = Eigen::VectorXd::Zero(long(nf));
    dl.rest_fine = fine.vector_verts();

    for(uint i = 0; i < nf; ++i)
    {
        const auto & info = report->verts[i];
        if(!info.is_new) dl.P(long(i), long(info.parent_vert)) = 1.0;
        else
        {
            dl.P(long(i), long(info.edge_endpoint0)) = 0.5;
            dl.P(long(i), long(info.edge_endpoint1)) = 0.5;
        }
    }
    for(uint pid = 0; pid < fine.num_polys(); ++pid)
    {
        const auto & f = fine.vector_polys()[pid];
        vec3d a2 = (fine.vert(f[1]) - fine.vert(f[0])).cross(fine.vert(f[2]) - fine.vert(f[0]));
        double third = 0.5 * a2.norm() / 3.0;
        for(uint k = 0; k < 3; ++k) dl.masses(long(f[k])) += third;
    }
    return dl;
}

// C = argmin sum_i m_i ||P C - H||^2, solved with a standalone dense LDLT.
Eigen::MatrixXd dense_project(const DenseLevel & dl, const std::vector<vec3d> & H)
{
    uint nf = uint(dl.rest_fine.size());
    Eigen::MatrixXd Hm(long(nf), 3);
    for(uint i = 0; i < nf; ++i)
        for(uint k = 0; k < 3; ++k) Hm(long(i), long(k)) = H[i][k];

    Eigen::MatrixXd M = dl.masses.asDiagonal();
    Eigen::MatrixXd A = dl.P.transpose() * M * dl.P;
    Eigen::MatrixXd b = dl.P.transpose() * M * Hm;
    return A.ldlt().solve(b);
}

double dense_orthogonality(const DenseLevel & dl,
                           const std::vector<vec3d> & H,
                           const std::vector<vec3d> & Q)
{
    uint nf = uint(dl.rest_fine.size());
    Eigen::MatrixXd Hm(long(nf), 3), Qm(long(nf), 3);
    for(uint i = 0; i < nf; ++i)
        for(uint k = 0; k < 3; ++k)
        {
            Hm(long(i), long(k)) = H[i][k];
            Qm(long(i), long(k)) = Q[i][k];
        }
    Eigen::MatrixXd M = dl.masses.asDiagonal();
    double num = (dl.P.transpose() * M * (Hm - Qm)).norm();
    double den = (dl.P.transpose() * M * Hm).norm();
    return den > 0.0 ? num / den : num;
}

std::vector<vec3d> eigen_to_vecs(const Eigen::MatrixXd & X)
{
    std::vector<vec3d> out(uint(X.rows()));
    for(uint i = 0; i < out.size(); ++i)
        out[i] = vec3d(X(long(i), 0), X(long(i), 1), X(long(i), 2));
    return out;
}

double max_distance(const std::vector<vec3d> & a, const std::vector<vec3d> & b)
{
    double e = 0.0;
    for(uint i = 0; i < a.size(); ++i) e = std::max(e, (a[i] - b[i]).norm());
    return e;
}

// Rodrigues rotation about an arbitrary unit axis, applied by hand.
vec3d rotate(const vec3d & v, const vec3d & axis, double angle)
{
    double c = std::cos(angle), s = std::sin(angle);
    return v * c + axis.cross(v) * s + axis * axis.dot(v) * (1.0 - c);
}

} // anonymous namespace

//============================================================================
// LINEAGE
//============================================================================

static int lineage_open_patch()
{
    Trimesh<> base = make_grid(4, 3);
    uint nv = base.num_verts(), ne = base.num_edges(), np = base.num_polys();

    Trimesh<> stock = base;
    subdivision_1_to_4(stock);

    auto report = std::make_shared<SubdivisionReport>();
    Trimesh<> tracked = base;
    subdivision_1_to_4(tracked, report);

    TASK_CHECK(tracked.num_verts() == stock.num_verts());
    TASK_CHECK(tracked.num_polys() == stock.num_polys());
    TASK_CHECK(report->verts.size() == tracked.num_verts());
    TASK_CHECK(report->parent_face.size() == tracked.num_polys());

    // output connectivity is the stock one, face by face
    bool same = true;
    for(uint p = 0; p < stock.num_polys(); ++p)
    {
        auto a = stock.poly_verts_id(p), b = tracked.poly_verts_id(p);
        std::sort(a.begin(), a.end());
        std::sort(b.begin(), b.end());
        if(a != b) same = false;
    }
    TASK_CHECK(same);

    // vertex lineage and independent midpoint interpolation
    uint n_new = 0;
    bool mid_ok = true, old_ok = true;
    for(uint i = 0; i < tracked.num_verts(); ++i)
    {
        const auto & info = report->verts[i];
        if(info.is_new)
        {
            ++n_new;
            TASK_CHECK(info.parent_vert == -1);
            vec3d expect = 0.5 * (base.vert(info.edge_endpoint0) + base.vert(info.edge_endpoint1));
            if((tracked.vert(i) - expect).norm() > 1e-12) mid_ok = false;
            TASK_CHECK(base.edge_id(info.edge_endpoint0, info.edge_endpoint1) >= 0);
        }
        else
        {
            if(uint(info.parent_vert) != i) old_ok = false;
        }
    }
    TASK_CHECK(n_new == ne);
    TASK_CHECK(mid_ok);
    TASK_CHECK(old_ok);
    TASK_CHECK(nv + ne == tracked.num_verts());

    // parent face coverage: every input face parents exactly four outputs
    std::vector<uint> cover(np, 0);
    bool child_ok = true;
    for(uint p = 0; p < tracked.num_polys(); ++p)
    {
        uint pf = report->parent_face[p];
        cover[pf]++;
        auto pv = base.vector_polys()[pf];
        std::set<uint> allowed(pv.begin(), pv.end());
        for(uint k = 0; k < 3; ++k)
            for(uint j = k + 1; j < 3; ++j)
                allowed.insert(nv + uint(base.edge_id(pv[k], pv[j])));
        for(uint vid : tracked.vector_polys()[p])
            if(!allowed.count(vid)) child_ok = false;
    }
    bool cover_ok = true;
    for(uint c : cover) if(c != 4) cover_ok = false;
    TASK_CHECK(cover_ok);
    TASK_CHECK(child_ok);

    // legacy call keeps working unchanged
    Trimesh<> legacy = base;
    subdivision_1_to_4(legacy);
    TASK_CHECK(legacy.num_verts() == tracked.num_verts());
    TASK_CHECK(legacy.num_polys() == tracked.num_polys());
    return 0;
}

static int lineage_closed_shell()
{
    Trimesh<> base = make_octahedron();

    Trimesh<> stock = base;
    subdivision_1_to_4(stock);
    auto report = std::make_shared<SubdivisionReport>();
    Trimesh<> tracked = base;
    subdivision_1_to_4(tracked, report);

    bool same = true;
    for(uint p = 0; p < stock.num_polys(); ++p)
    {
        auto a = stock.poly_verts_id(p), b = tracked.poly_verts_id(p);
        std::sort(a.begin(), a.end());
        std::sort(b.begin(), b.end());
        if(a != b) same = false;
    }
    TASK_CHECK(same);

    // every edge of the base yields exactly one midpoint whose endpoints match
    std::set<std::pair<uint,uint>> seen;
    for(uint i = 0; i < tracked.num_verts(); ++i)
    {
        const auto & info = report->verts[i];
        if(!info.is_new) continue;
        uint a = std::min(info.edge_endpoint0, info.edge_endpoint1);
        uint b = std::max(info.edge_endpoint0, info.edge_endpoint1);
        seen.insert({ a, b });
        vec3d expect = 0.5 * (base.vert(a) + base.vert(b));
        TASK_CHECK((tracked.vert(i) - expect).norm() < 1e-12);
    }
    TASK_CHECK(seen.size() == base.num_edges());

    std::vector<uint> cover(base.num_polys(), 0);
    for(uint pf : report->parent_face) cover[pf]++;
    bool cover_ok = true;
    for(uint c : cover) if(c != 4) cover_ok = false;
    TASK_CHECK(cover_ok);
    return 0;
}

static int lineage_two_levels()
{
    Trimesh<> base = make_grid(3, 3);

    // two stock subdivisions
    Trimesh<> stock = base;
    subdivision_1_to_4(stock);
    subdivision_1_to_4(stock);

    // two tracked subdivisions, reports from both steps
    Trimesh<> tracked = base;
    auto r1 = std::make_shared<SubdivisionReport>();
    subdivision_1_to_4(tracked, r1);
    auto r2 = std::make_shared<SubdivisionReport>();
    subdivision_1_to_4(tracked, r2);

    TASK_CHECK(tracked.num_polys() == stock.num_polys());
    TASK_CHECK(tracked.num_verts() == stock.num_verts());
    bool same = true;
    for(uint p = 0; p < stock.num_polys(); ++p)
    {
        auto a = stock.poly_verts_id(p), b = tracked.poly_verts_id(p);
        std::sort(a.begin(), a.end());
        std::sort(b.begin(), b.end());
        if(a != b) same = false;
    }
    TASK_CHECK(same);

    // second level report still gives full four-child parent coverage
    std::vector<uint> cover2(uint(tracked.num_polys() / 4), 0);
    TASK_CHECK(r2->parent_face.size() == tracked.num_polys());
    for(uint pf : r2->parent_face) cover2[pf]++;
    bool cover_ok = true;
    for(uint c : cover2) if(c != 4) cover_ok = false;
    TASK_CHECK(cover_ok);
    return 0;
}

//============================================================================
// ANALYSIS
//============================================================================

static int analysis_open_patch()
{
    Trimesh<> base = make_grid(5, 4);
    MultiresDetail session(base, 1);
    TASK_CHECK(session.factorization_count() == 1);
    TASK_CHECK(session.num_levels() == 1);

    std::vector<vec3d> rest = session.result()->vector_verts();
    std::vector<vec3d> high(rest.size());
    for(uint i = 0; i < rest.size(); ++i)
    {
        const vec3d & p = rest[i];
        double bump = 0.1 * std::cos(2.5 * p.x()) * std::sin(2.0 * p.y());
        double slide = 0.04 * std::sin(3.0 * p.y());
        high[i] = p + vec3d(slide, 0.0, bump);
    }
    session.analyze(high);

    // reconstruction within the required unit-scale tolerance
    TASK_CHECK(max_distance(session.result()->vector_verts(), high) <= EPS);

    // non zero detail was actually produced
    double dmax = 0.0;
    for(const vec3d & d : session.details(1)) dmax = std::max(dmax, d.norm());
    TASK_CHECK(dmax > 1e-4);

    // independent dense weighted least squares cross check
    auto report = std::make_shared<SubdivisionReport>();
    Trimesh<> fine = base;
    subdivision_1_to_4(fine, report);
    DenseLevel dl = build_dense_level(base, fine, report);
    Eigen::MatrixXd Cdense = dense_project(dl, high);
    auto coarse_dense = eigen_to_vecs(Cdense);
    TASK_CHECK(max_distance(coarse_dense, session.coarse_positions()) < 1e-10);

    auto Qdense = eigen_to_vecs(dl.P * Cdense);
    TASK_CHECK(dense_orthogonality(dl, high, Qdense) < EPS);
    TASK_CHECK(session.factorization_count() == 1); // factorization reused
    return 0;
}

static int analysis_closed_irregular_aba()
{
    Trimesh<> base = make_octahedron();
    MultiresDetail session(base, 2);
    TASK_CHECK(session.factorization_count() == 2);

    std::vector<vec3d> rest = session.result()->vector_verts();
    auto sculpt = [&](double k)
    {
        std::vector<vec3d> h(rest.size());
        for(uint i = 0; i < rest.size(); ++i)
        {
            const vec3d & p = rest[i];
            double radial = 0.2 * std::sin(k * p.x() + 1.3) * std::cos(1.7 * p.y());
            h[i] = p + p * radial + vec3d(0.02 * std::sin(k * p.z()), 0.0, 0.0);
        }
        return h;
    };
    std::vector<vec3d> A = sculpt(1.0);
    std::vector<vec3d> B = sculpt(2.5);

    // independent two-level dense analysis chain, fine -> coarse
    Trimesh<> m0 = base;
    auto rep1 = std::make_shared<SubdivisionReport>();
    Trimesh<> f1 = m0;
    subdivision_1_to_4(f1, rep1);
    auto rep2 = std::make_shared<SubdivisionReport>();
    Trimesh<> f2 = f1;
    subdivision_1_to_4(f2, rep2);

    // level 2: project the fine model onto level 1
    DenseLevel dl2 = build_dense_level(f1, f2, rep2);
    Eigen::MatrixXd H1 = dense_project(dl2, A);
    TASK_CHECK(dense_orthogonality(dl2, A, eigen_to_vecs(dl2.P * H1)) < EPS);

    // level 1: project the level-1 result onto the coarse mesh
    DenseLevel dl1 = build_dense_level(m0, f1, rep1);
    Eigen::MatrixXd C0 = dense_project(dl1, eigen_to_vecs(H1));
    TASK_CHECK(dense_orthogonality(dl1, eigen_to_vecs(H1), eigen_to_vecs(dl1.P * C0)) < EPS);

    session.analyze(A);
    TASK_CHECK(max_distance(session.result()->vector_verts(), A) <= EPS);
    TASK_CHECK(max_distance(session.coarse_positions(), eigen_to_vecs(C0)) < 1e-9);

    // details on both levels are non zero and level indexing is 1-based
    TASK_CHECK(session.details(1).size() == f1.num_verts());
    TASK_CHECK(session.details(2).size() == f2.num_verts());
    double d1 = 0, d2 = 0;
    for(const vec3d & d : session.details(1)) d1 = std::max(d1, d.norm());
    for(const vec3d & d : session.details(2)) d2 = std::max(d2, d.norm());
    TASK_CHECK(d1 > 0.0 && d2 > 0.0);

    std::vector<vec3d> saved_coarse = session.coarse_positions();
    std::vector<vec3d> saved_d1 = session.details(1);
    std::vector<vec3d> saved_d2 = session.details(2);

    session.analyze(B);
    TASK_CHECK(max_distance(session.result()->vector_verts(), B) <= EPS);
    TASK_CHECK(max_distance(session.result()->vector_verts(), A) > 1e-4);

    // A/B/A: analyzing A again restores the exact earlier decomposition
    session.analyze(A);
    TASK_CHECK(max_distance(session.result()->vector_verts(), A) <= EPS);
    TASK_CHECK(max_distance(session.coarse_positions(), saved_coarse) < 1e-10);
    TASK_CHECK(max_distance(session.details(1), saved_d1) < 1e-10);
    TASK_CHECK(max_distance(session.details(2), saved_d2) < 1e-10);
    TASK_CHECK(session.factorization_count() == 2);
    return 0;
}

static int analysis_multi_component()
{
    Trimesh<> base = make_two_components();
    TASK_CHECK(base.num_polys() == 2 * 9 + 2 * 4);
    MultiresDetail session(base, 1);

    std::vector<vec3d> rest = session.result()->vector_verts();
    std::vector<vec3d> high(rest.size());
    for(uint i = 0; i < rest.size(); ++i)
    {
        const vec3d & p = rest[i];
        high[i] = p + vec3d(0.0, 0.0, 0.08 * std::sin(2.0 * p.x()) * std::cos(2.0 * p.y()));
    }
    session.analyze(high);
    TASK_CHECK(max_distance(session.result()->vector_verts(), high) <= EPS);

    // components stay disconnected and the result keeps the real connectivity
    TASK_CHECK(session.result()->num_polys() == 4 * base.num_polys());
    TASK_CHECK(session.result()->mesh_is_manifold());
    double dmax = 0.0;
    for(const vec3d & d : session.details(1)) dmax = std::max(dmax, d.norm());
    TASK_CHECK(dmax > 0.0);
    return 0;
}

static int analysis_sparse_storage_and_reuse()
{
    Trimesh<> base = make_grid(26, 26); // 1352 coarse triangles
    TASK_CHECK(base.num_polys() > 1000);

    auto report = std::make_shared<SubdivisionReport>();
    Trimesh<> fine = base;
    subdivision_1_to_4(fine, report);
    uint nf = fine.num_verts(), nc = base.num_verts();

    std::vector<MultiresProjection::Row> rows(nf);
    std::vector<double> masses(nf, 0.0);
    for(uint i = 0; i < nf; ++i)
    {
        const auto & info = report->verts[i];
        if(!info.is_new)
        {
            rows[i].col0 = uint(info.parent_vert);
            rows[i].col1 = rows[i].col0;
            rows[i].w0 = 1.0;
        }
        else
        {
            rows[i].col0 = info.edge_endpoint0;
            rows[i].col1 = info.edge_endpoint1;
            rows[i].w0 = rows[i].w1 = 0.5;
        }
    }
    for(uint pid = 0; pid < fine.num_polys(); ++pid)
    {
        const auto & f = fine.vector_polys()[pid];
        vec3d a2 = (fine.vert(f[1]) - fine.vert(f[0])).cross(fine.vert(f[2]) - fine.vert(f[0]));
        double third = 0.5 * a2.norm() / 3.0;
        for(uint k = 0; k < 3; ++k) masses[f[k]] += third;
    }

    MultiresProjection proj(rows, masses);
    TASK_CHECK(proj.factorization_count() == 1);

    // storage stays sparse: far fewer non zeros than a dense nf*nc matrix
    uint nnz = proj.matrix_non_zeros();
    TASK_CHECK(nnz > 0);
    TASK_CHECK(nnz < 20 * nc);
    TASK_CHECK(double(nnz) < 0.05 * double(nf) * double(nc));

    std::vector<vec3d> H(nf);
    for(uint i = 0; i < nf; ++i) H[i] = fine.vert(i) + vec3d(0.0, 0.0, 0.05 * std::sin(i));
    auto c1 = proj.project(H);
    auto c2 = proj.project(H);
    TASK_CHECK(proj.factorization_count() == 1); // reused, never re-factored
    TASK_CHECK(max_distance(c1, c2) == 0.0);
    auto Q = proj.predict(c1);
    TASK_CHECK(proj.weighted_orthogonality(H, Q) < EPS);

    // session level factorization is also reused across analyze / edit
    MultiresDetail session(base, 1);
    session.analyze(H);
    TASK_CHECK(session.factorization_count() == 1);
    auto pulled = session.coarse_positions();
    for(vec3d & p : pulled) p += vec3d(0.1, 0.0, 0.0);
    session.set_coarse(pulled);
    TASK_CHECK(session.factorization_count() == 1);
    return 0;
}

static int analysis_three_levels_components()
{
    Trimesh<> base = make_octahedron();
    MultiresDetail session(base, 3);
    TASK_CHECK(session.num_levels() == 3);
    TASK_CHECK(session.factorization_count() == 3);

    std::vector<vec3d> rest = session.result()->vector_verts();
    std::vector<vec3d> high(rest.size());
    for(uint i = 0; i < rest.size(); ++i)
    {
        const vec3d & p = rest[i];
        // radial (normal) bump plus a tangential slide, both present
        double radial = 0.18 * std::sin(2.2 * p.x()) * std::cos(1.4 * p.y());
        high[i] = p + p * radial
                + vec3d(0.06 * std::cos(2.0 * p.z()),
                        0.05 * std::sin(1.7 * p.x() + p.y()), 0.0);
    }
    session.analyze(high);
    TASK_CHECK(max_distance(session.result()->vector_verts(), high) <= EPS);
    TASK_CHECK(session.factorization_count() == 3);

    // every level stores detail carrying both tangential (T/B) and normal (N) parts
    for(uint l = 1; l <= 3; ++l)
    {
        double max_tan = 0.0, max_nrm = 0.0;
        for(const vec3d & d : session.details(l))
        {
            max_tan = std::max(max_tan, std::sqrt(d.x() * d.x() + d.y() * d.y()));
            max_nrm = std::max(max_nrm, std::abs(d.z()));
        }
        TASK_CHECK(max_tan > 1e-6);
        TASK_CHECK(max_nrm > 1e-6);
    }

    // independent dense cross check of the finest projection
    Trimesh<> f1 = base; auto r1 = std::make_shared<SubdivisionReport>(); subdivision_1_to_4(f1, r1);
    Trimesh<> f2 = f1;   auto r2 = std::make_shared<SubdivisionReport>(); subdivision_1_to_4(f2, r2);
    Trimesh<> f3 = f2;   auto r3 = std::make_shared<SubdivisionReport>(); subdivision_1_to_4(f3, r3);
    DenseLevel dl3 = build_dense_level(f2, f3, r3);
    Eigen::MatrixXd C3 = dense_project(dl3, high);
    TASK_CHECK(dense_orthogonality(dl3, high, eigen_to_vecs(dl3.P * C3)) < EPS);

    // later analyze/set_coarse never re-factor
    session.set_coarse(session.coarse_positions());
    session.analyze(high);
    TASK_CHECK(session.factorization_count() == 3);
    return 0;
}

//============================================================================
// TRANSPORT
//============================================================================

static int transport_rigid_motion()
{
    Trimesh<> base = make_octahedron();
    MultiresDetail session(base, 2);

    std::vector<vec3d> rest = session.result()->vector_verts();
    std::vector<vec3d> high(rest.size());
    for(uint i = 0; i < rest.size(); ++i)
    {
        const vec3d & p = rest[i];
        high[i] = p + vec3d(0.1 * std::sin(2.0 * p.x()),
                            0.05 * std::cos(1.5 * p.y()),
                            0.12 * std::sin(p.z() + 0.7));
    }
    session.analyze(high);
    TASK_CHECK(max_distance(session.result()->vector_verts(), high) <= EPS);

    vec3d axis(1.0, 0.3, -0.2);
    axis.normalize();
    double angle = 0.83;
    vec3d t(2.5, -1.7, 4.1);

    std::vector<vec3d> moved_coarse = session.coarse_positions();
    std::vector<vec3d> expect(high.size());
    for(vec3d & p : moved_coarse) p = rotate(p, axis, angle) + t;
    for(uint i = 0; i < high.size(); ++i)
        expect[i] = rotate(high[i], axis, angle) + t;

    std::vector<vec3d> details_before = session.details(2);
    session.set_coarse(moved_coarse);

    // local detail rides the rigid motion: fine output equals R*high + t
    TASK_CHECK(max_distance(session.result()->vector_verts(), expect) < 1e-9);

    // stored local triples are untouched by coarse editing
    TASK_CHECK(max_distance(session.details(2), details_before) == 0.0);

    // result mesh carries unit face normals and a fresh bbox
    bool unit_normals = true;
    for(uint p = 0; p < session.result()->num_polys(); ++p)
        if(std::abs(session.result()->poly_data(p).normal.norm() - 1.0) > 1e-12)
            unit_normals = false;
    TASK_CHECK(unit_normals);
    TASK_CHECK(std::isfinite(session.result()->bbox().min.x()) &&
               std::isfinite(session.result()->bbox().max.z()));
    return 0;
}

static int transport_non_rigid_roundtrip()
{
    Trimesh<> base = make_grid(6, 5);
    MultiresDetail session(base, 2); // two levels, tangential + normal detail

    std::vector<vec3d> rest = session.result()->vector_verts();
    std::vector<vec3d> high(rest.size());
    for(uint i = 0; i < rest.size(); ++i)
    {
        const vec3d & p = rest[i];
        high[i] = p + vec3d(0.05 * std::sin(3.0 * p.y()),
                            0.03 * std::cos(2.0 * p.x()),
                            0.12 * std::cos(2.0 * p.x()) * std::sin(2.5 * p.y()));
    }
    session.analyze(high);
    std::vector<vec3d> original_coarse = session.coarse_positions();
    TASK_CHECK(max_distance(session.result()->vector_verts(), high) <= EPS);

    // genuine non-rigid coarse edit: bend the sheet, detail follows
    std::vector<vec3d> bent = original_coarse;
    for(vec3d & p : bent) p.z() += 0.3 * p.x() * p.x();
    session.set_coarse(bent);
    std::vector<vec3d> bent_fine = session.result()->vector_verts();
    TASK_CHECK(max_distance(bent_fine, high) > 1e-3); // clearly a new shape
    bool moved = false;
    for(uint i = 0; i < bent_fine.size(); ++i)
        if((bent_fine[i] - high[i]).norm() > 1e-4) moved = true;
    TASK_CHECK(moved);

    // coarse round trip restores the analyzed high model, not merely two
    // matching accessors: compare against the independently stored high mesh
    session.set_coarse(original_coarse);
    TASK_CHECK(max_distance(session.result()->vector_verts(), high) <= EPS);
    TASK_CHECK(session.factorization_count() == 2);
    return 0;
}

static int transport_source_release_and_stale_results()
{
    std::vector<vec3d> fine_after;
    uint fine_polys = 0;
    {
        Trimesh<> base = make_grid(4, 4);
        MultiresDetail session(base, 1);
    } // source released here would happen by scope; emulate explicitly below

    MultiresDetail * session_ptr = nullptr;
    {
        Trimesh<> base = make_grid(4, 4);
        session_ptr = new MultiresDetail(base, 1);
    } // base is destroyed; the session must survive on its own snapshots
    MultiresDetail & session = *session_ptr;

    std::vector<vec3d> rest = session.result()->vector_verts();
    std::vector<vec3d> high(rest.size());
    for(uint i = 0; i < rest.size(); ++i)
        high[i] = rest[i] + vec3d(0.0, 0.0, 0.1 * std::sin(rest[i].x()));
    session.analyze(high);
    session.set_coarse(session.coarse_positions());
    TASK_CHECK(max_distance(session.result()->vector_verts(), high) <= EPS);

    // stale result snapshots never change
    auto stale = session.result();
    std::vector<vec3d> stale_verts = stale->vector_verts();
    fine_polys = stale->num_polys();
    auto pulled = session.coarse_positions();
    for(vec3d & p : pulled) p.z() += 0.5;
    session.set_coarse(pulled);
    TASK_CHECK(max_distance(stale->vector_verts(), stale_verts) == 0.0);
    TASK_CHECK(stale->num_polys() == fine_polys);
    TASK_CHECK(max_distance(session.result()->vector_verts(), stale_verts) > 1e-4);
    fine_after = session.result()->vector_verts();
    TASK_CHECK(fine_after.size() == stale_verts.size());

    delete session_ptr;
    return 0;
}

static int transport_failure_recovery()
{
    Trimesh<> base = make_grid(5, 5);
    MultiresDetail session(base, 1);

    std::vector<vec3d> rest = session.result()->vector_verts();
    std::vector<vec3d> high(rest.size());
    for(uint i = 0; i < rest.size(); ++i)
        high[i] = rest[i] + vec3d(0.0, 0.0, 0.08 * std::cos(2.0 * rest[i].x()));
    session.analyze(high);

    std::vector<vec3d> good_coarse = session.coarse_positions();
    std::vector<vec3d> good_details = session.details(1);
    auto good_result = session.result();
    uint factors = session.factorization_count();

    // invalid arguments: wrong length and non finite values
    bool threw = false;
    try { session.set_coarse(std::vector<vec3d>(good_coarse.size() - 1)); }
    catch(const std::invalid_argument &) { threw = true; }
    TASK_CHECK(threw);

    threw = false;
    try
    {
        std::vector<vec3d> bad = good_coarse;
        bad[0] = vec3d(std::nan(""), 0.0, 0.0);
        session.set_coarse(bad);
    }
    catch(const std::invalid_argument &) { threw = true; }
    TASK_CHECK(threw);

    threw = false;
    try { session.analyze(std::vector<vec3d>(rest.size() + 1, vec3d(0, 0, 0))); }
    catch(const std::invalid_argument &) { threw = true; }
    TASK_CHECK(threw);

    // analyze runtime failure: every fine vertex collapsed to one point makes
    // every predicted face zero area; the whole analysis must roll back
    threw = false;
    try
    {
        std::vector<vec3d> degenerate_fine(rest.size(), vec3d(7.0, -2.0, 1.0));
        session.analyze(degenerate_fine);
    }
    catch(const std::runtime_error &) { threw = true; }
    TASK_CHECK(threw);
    TASK_CHECK(max_distance(session.coarse_positions(), good_coarse) == 0.0);
    TASK_CHECK(max_distance(session.details(1), good_details) == 0.0);
    TASK_CHECK(session.result().get() == good_result.get());
    TASK_CHECK(session.factorization_count() == factors);

    // non finite fine input rejected as invalid_argument
    threw = false;
    try
    {
        std::vector<vec3d> bad = high;
        bad[0].z() = std::numeric_limits<double>::infinity();
        session.analyze(bad);
    }
    catch(const std::invalid_argument &) { threw = true; }
    TASK_CHECK(threw);
    TASK_CHECK(max_distance(session.coarse_positions(), good_coarse) == 0.0);

    // runtime failure: collapse every coarse vertex, zero area prediction
    threw = false;
    try
    {
        std::vector<vec3d> collapsed(good_coarse.size(), vec3d(1.0, 2.0, 3.0));
        session.set_coarse(collapsed);
    }
    catch(const std::runtime_error &) { threw = true; }
    TASK_CHECK(threw);

    // full state preserved after the failure
    TASK_CHECK(max_distance(session.coarse_positions(), good_coarse) == 0.0);
    TASK_CHECK(max_distance(session.details(1), good_details) == 0.0);
    TASK_CHECK(session.result().get() == good_result.get());
    TASK_CHECK(max_distance(session.result()->vector_verts(), good_result->vector_verts()) == 0.0);
    TASK_CHECK(session.factorization_count() == factors);

    // recovery: a valid edit works again and detail still transports
    std::vector<vec3d> shifted = good_coarse;
    for(vec3d & p : shifted) p += vec3d(0.0, 0.2, 0.0);
    session.set_coarse(shifted);
    TASK_CHECK(session.factorization_count() == factors);
    TASK_CHECK(session.result()->num_polys() == good_result->num_polys());

    // illegal level and construction arguments
    threw = false;
    try { (void)session.details(0); }
    catch(const std::invalid_argument &) { threw = true; }
    TASK_CHECK(threw);
    threw = false;
    try { MultiresDetail bad(base, 4); }
    catch(const std::invalid_argument &) { threw = true; }
    TASK_CHECK(threw);

    // degenerate source rejected
    threw = false;
    try
    {
        std::vector<vec3d> v = { vec3d(0,0,0), vec3d(1,0,0), vec3d(2,0,0) };
        Trimesh<> deg(v, std::vector<std::vector<uint>>{ {0,1,2} });
        MultiresDetail bad(deg, 1);
    }
    catch(const std::invalid_argument &) { threw = true; }
    TASK_CHECK(threw);

    // inconsistently oriented closed shell rejected (two adjacent faces wind
    // their shared edge in the same direction)
    threw = false;
    try
    {
        Trimesh<> oct = make_octahedron();
        auto polys = oct.vector_polys();
        std::reverse(polys[0].begin(), polys[0].end());
        Trimesh<> flipped(oct.vector_verts(), polys);
        MultiresDetail bad(flipped, 1);
    }
    catch(const std::invalid_argument &) { threw = true; }
    TASK_CHECK(threw);
    return 0;
}

//============================================================================
// registration
//============================================================================

extern const task_case task_cases[] =
{
    { "lineage",   "open_patch",                lineage_open_patch },
    { "lineage",   "closed_shell",              lineage_closed_shell },
    { "lineage",   "two_levels",                lineage_two_levels },
    { "analysis",  "open_patch",                analysis_open_patch },
    { "analysis",  "closed_irregular_aba",      analysis_closed_irregular_aba },
    { "analysis",  "multi_component",           analysis_multi_component },
    { "analysis",  "sparse_storage_and_reuse",  analysis_sparse_storage_and_reuse },
    { "analysis",  "three_levels_components",   analysis_three_levels_components },
    { "transport", "rigid_motion",              transport_rigid_motion },
    { "transport", "non_rigid_roundtrip",       transport_non_rigid_roundtrip },
    { "transport", "source_release_stale",      transport_source_release_and_stale_results },
    { "transport", "failure_recovery",          transport_failure_recovery },
};

extern const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
