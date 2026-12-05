/********************************************************************************
*  This file is part of CinoLib                                                 *
*  Copyright(C) 2024: Marco Livesu                                              *
*                                                                               *
*  The MIT License                                                              *
*                                                                               *
*  Permission is hereby granted, free of charge, to any person obtaining a      *
*  copy of this software and associated documentation files (the "Software"),   *
*  to deal in the Software without restriction, including without limitation    *
*  the rights to use, copy, modify, merge, publish, distribute, sublicense,     *
*  and/or sell copies of the Software, and to permit persons to whom the        *
*  Software is furnished to do so, subject to the following conditions:         *
*                                                                               *
*  The above copyright notice and this permission notice shall be included in   *
*  all copies or substantial portions of the Software.                          *
*                                                                               *
*  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR   *
*  IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,     *
*  FITNESS FOR A PARTICULAR PURPOSE AND NON INFRINGEMENT. IN NO EVENT SHALL THE *
*  AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER       *
*  LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING      *
*  FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS *
*  IN THE SOFTWARE.                                                             *
*                                                                               *
*  Author(s):                                                                   *
*                                                                               *
*     Marco Livesu (marco.livesu@gmail.com)                                     *
*     http://pers.ge.imati.cnr.it/livesu/                                       *
*                                                                               *
*     Italian National Research Council (CNR)                                   *
*     Institute for Applied Mathematics and Information Technologies (IMATI)    *
*     Via de Marini, 6                                                          *
*     16149 Genoa,                                                              *
*     Italy                                                                     *
*********************************************************************************/
#include <cinolib/multires_detail.h>
#include <cinolib/subdivision_1_to_4.h>
#include <cinolib/detail/multires_projection.h>

#include <Eigen/Core>
#include <Eigen/SparseCore>
#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>
#include <string>
#include <vector>

namespace cinolib
{

namespace
{

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

void require_finite(const std::vector<vec3d> & v, const char * who)
{
    for(const vec3d & p : v)
    {
        if(!std::isfinite(p.x()) || !std::isfinite(p.y()) || !std::isfinite(p.z()))
        {
            throw std::invalid_argument(std::string(who)+": non-finite vertex position");
        }
    }
}

Eigen::MatrixXd positions_to_matrix(const std::vector<vec3d> & pos)
{
    Eigen::MatrixXd m = Eigen::MatrixXd::Zero(Eigen::Index(pos.size()), 3);
    for(std::size_t i=0; i<pos.size(); ++i)
    {
        m(Eigen::Index(i),0) = pos[i].x();
        m(Eigen::Index(i),1) = pos[i].y();
        m(Eigen::Index(i),2) = pos[i].z();
    }
    return m;
}

std::vector<vec3d> matrix_to_positions(const Eigen::MatrixXd & m)
{
    if(m.cols()!=3) throw std::runtime_error("matrix_to_positions: expected three columns");
    std::vector<vec3d> pos(std::size_t(m.rows()));
    for(Eigen::Index i=0; i<m.rows(); ++i)
    {
        pos[std::size_t(i)] = vec3d(m(i,0), m(i,1), m(i,2));
    }
    return pos;
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

// Adjacency of the vertices of a triangle mesh, assembled directly from the
// connectivity (sorted by vertex id, as required by the anchor definition).
std::vector<std::vector<uint>> vertex_adjacency(const std::vector<std::vector<uint>> & tris,
                                                const uint nv)
{
    std::vector<std::vector<uint>> adj(nv);
    for(const auto & t : tris)
    {
        for(uint i=0; i<3; ++i)
        {
            uint a = t[i];
            uint b = t[(i+1)%3];
            adj[a].push_back(b);
            adj[b].push_back(a);
        }
    }
    for(auto & nbrs : adj)
    {
        std::sort(nbrs.begin(), nbrs.end());
        nbrs.erase(std::unique(nbrs.begin(), nbrs.end()), nbrs.end());
    }
    return adj;
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

// Per-vertex outward normal: normalized sum of the oriented twice-area
// vectors of the incident triangles. Throws if a face is degenerate or the
// sum vanishes.
std::vector<vec3d> vertex_normals(const std::vector<std::vector<uint>> & tris,
                                  const std::vector<vec3d>             & pos)
{
    std::vector<vec3d> sum(pos.size(), vec3d(0,0,0));
    for(const auto & t : tris)
    {
        vec3d a = pos.at(t[0]);
        vec3d b = pos.at(t[1]);
        vec3d c = pos.at(t[2]);
        vec3d cross = (b-a).cross(c-a);
        if(cross.norm()==0.0)
        {
            throw std::runtime_error("MultiresDetail: zero-area triangle in predicted mesh");
        }
        if(!std::isfinite(cross.x()) || !std::isfinite(cross.y()) || !std::isfinite(cross.z()))
        {
            throw std::runtime_error("MultiresDetail: non-finite triangle in predicted mesh");
        }
        for(uint i=0; i<3; ++i) sum.at(t[i]) += cross;
    }
    for(uint i=0; i<sum.size(); ++i)
    {
        if(sum[i].norm()==0.0)
        {
            throw std::runtime_error("MultiresDetail: vertex normal sum is zero");
        }
        sum[i].normalize();
    }
    return sum;
}

std::vector<double> vertex_masses(const std::vector<std::vector<uint>> & tris,
                                  const std::vector<vec3d>             & pos)
{
    std::vector<double> mass(pos.size(), 0.0);
    for(const auto & t : tris)
    {
        vec3d a = pos.at(t[0]);
        vec3d b = pos.at(t[1]);
        vec3d c = pos.at(t[2]);
        double area = 0.5*((b-a).cross(c-a)).norm();
        if(!(area>0.0) || !std::isfinite(area))
        {
            throw std::runtime_error("MultiresDetail: degenerate triangle while computing mass");
        }
        for(uint i=0; i<3; ++i) mass.at(t[i]) += area/3.0;
    }
    return mass;
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

struct LocalFrame
{
    vec3d N;
    vec3d T;
    vec3d B;
};

// Builds the current local frames on a predicted mesh Q. The anchor neighbor
// is fixed (established at construction), but T, B and N are recomputed here
// on `pos`, as required during synthesis.
std::vector<LocalFrame> build_frames(const std::vector<std::vector<uint>> & tris,
                                     const std::vector<vec3d>             & pos,
                                     const std::vector<uint>              & anchor)
{
    std::vector<vec3d> N = vertex_normals(tris, pos);
    std::vector<LocalFrame> frames(pos.size());
    for(uint i=0; i<pos.size(); ++i)
    {
        LocalFrame & f = frames[i];
        f.N = N[i];
        uint a = anchor.at(i);
        vec3d e = pos.at(a) - pos.at(i);
        double elen = e.norm();
        if(elen==0.0)
        {
            throw std::runtime_error("MultiresDetail: zero-length fixed anchor edge");
        }
        vec3d tangent = e - e.dot(f.N)*f.N;
        if(tangent.norm() < 1e-12*elen)
        {
            throw std::runtime_error("MultiresDetail: fixed anchor projects less than 1e-12 of its edge length");
        }
        f.T = tangent;
        f.T.normalize();
        f.B = f.N.cross(f.T);
        f.B.normalize();
    }
    return frames;
}

// Anchor selection on the rest geometry: first incident neighbour (smallest
// vertex id) whose edge has a non-trivial projection on the tangent plane.
std::vector<uint> select_anchors(const std::vector<std::vector<uint>> & adj,
                                 const std::vector<vec3d>             & rest,
                                 const std::vector<vec3d>             & normal)
{
    std::vector<uint> anchor(rest.size());
    for(uint i=0; i<rest.size(); ++i)
    {
        bool found = false;
        for(uint a : adj.at(i))
        {
            vec3d e = rest.at(a) - rest.at(i);
            double elen = e.norm();
            vec3d tangent = e - e.dot(normal.at(i))*normal.at(i);
            if(tangent.norm() >= 1e-12*elen)
            {
                anchor[i] = a;
                found = true;
                break;
            }
        }
        if(!found)
        {
            throw std::runtime_error("MultiresDetail: could not establish a non-degenerate fixed anchor");
        }
    }
    return anchor;
}

}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

struct MultiresDetail::Impl
{
    struct Level
    {
        uint nv = 0;
        std::vector<std::vector<uint>>          tris;
        std::vector<vec3d>                      rest;
        std::vector<double>                     mass;
        std::vector<vec3d>                      detail;    // (dT,dB,dN) per vertex
        std::vector<uint>                       anchor;    // fixed neighbour id
        std::vector<SubdivisionVertexParent>    vparent;   // this level -> previous level
        std::vector<uint>                       fparent;   // this level faces -> previous level
        Eigen::SparseMatrix<double>             P;
        std::unique_ptr<detail::MultiresProjection> proj;
    };

    uint n_levels = 0;
    std::vector<std::unique_ptr<Level>> levels;   // levels[l-1] is level l
    std::vector<std::vector<uint>>      coarse_tris;
    std::vector<vec3d>                  coarse_pos;
    std::shared_ptr<const Trimesh<>>    result;
    std::size_t                         factorizations = 0;

    //::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

    // Builds the interpolation operator of level `l` from its parent report.
    static Eigen::SparseMatrix<double> build_interpolation(const std::vector<SubdivisionVertexParent> & vp,
                                                           const uint nv_fine,
                                                           const uint nv_coarse)
    {
        std::vector<Eigen::Triplet<double>> triplets;
        triplets.reserve(std::size_t(nv_fine)+std::size_t(nv_fine));
        for(uint vid=0; vid<nv_fine; ++vid)
        {
            const SubdivisionVertexParent & p = vp.at(vid);
            if(!p.is_midpoint)
            {
                triplets.emplace_back(Eigen::Index(vid), Eigen::Index(p.parent_point), 1.0);
            }
            else
            {
                triplets.emplace_back(Eigen::Index(vid), Eigen::Index(p.parent_edge_v0), 0.5);
                triplets.emplace_back(Eigen::Index(vid), Eigen::Index(p.parent_edge_v1), 0.5);
            }
        }
        Eigen::SparseMatrix<double> P((Eigen::Index(nv_fine)), Eigen::Index(nv_coarse));
        P.setFromTriplets(triplets.begin(), triplets.end());
        return P;
    }

    //::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

    std::shared_ptr<const Trimesh<>> make_result(const std::vector<vec3d> & pos) const
    {
        auto mesh = std::make_shared<Trimesh<>>(pos, levels.back()->tris);
        mesh->update_normals();
        mesh->update_bbox();
        return std::shared_ptr<const Trimesh<>>(mesh);
    }

    //::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

    // Synthesizes all levels starting from `coarse`, applying the (possibly
    // supplied) details. Every level uses the already detailed result of the
    // previous level as its domain; frames are recomputed on each predicted
    // mesh. Returns only the finest positions.
    std::vector<vec3d> synthesize(const std::vector<vec3d>                        & coarse,
                                  const std::vector<std::vector<vec3d>>            & detail)
    {
        std::vector<vec3d> prev = coarse;
        for(uint l=1; l<=n_levels; ++l)
        {
            Level & lev = *levels[l-1];
            Eigen::MatrixXd C = positions_to_matrix(prev);
            Eigen::MatrixXd Qm = lev.P * C;
            std::vector<vec3d> Q = matrix_to_positions(Qm);
            std::vector<LocalFrame> frames = build_frames(lev.tris, Q, lev.anchor);
            std::vector<vec3d> next(Q.size());
            const std::vector<vec3d> & det = detail.at(l-1);
            for(uint i=0; i<Q.size(); ++i)
            {
                const LocalFrame & f = frames[i];
                const vec3d & d = det.at(i);
                next[i] = Q[i] + f.T*d.x() + f.B*d.y() + f.N*d.z();
            }
            prev.swap(next);
        }
        return prev;
    }
};

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

MultiresDetail::MultiresDetail(const Trimesh<> & source, const uint n_levels)
{
    if(n_levels<1 || n_levels>3)
    {
        throw std::invalid_argument("MultiresDetail: number of levels must be in [1,3]");
    }
    if(source.num_verts()==0 || source.num_polys()==0)
    {
        throw std::invalid_argument("MultiresDetail: empty source mesh");
    }

    impl_ = std::make_unique<Impl>();
    impl_->n_levels = n_levels;

    // Independent snapshot of the source; the caller may release it.
    Trimesh<> cur = source;
    Impl::Level level0;
    level0.nv   = cur.num_verts();
    level0.tris = cur.vector_polys();
    impl_->coarse_tris = level0.tris;
    impl_->coarse_pos  = cur.vector_verts();
    require_finite(impl_->coarse_pos, "MultiresDetail");

    std::vector<vec3d> prev_rest = impl_->coarse_pos;
    uint prev_nv = level0.nv;

    for(uint l=1; l<=n_levels; ++l)
    {
        uint before_nv = cur.num_verts();
        SubdivisionParentReport report;
        subdivision_1_to_4(cur, &report);   // the production connection generator

        if(report.vertices.size()!=cur.num_verts())
        {
            throw std::runtime_error("MultiresDetail: subdivision parent report has the wrong size");
        }

        auto lev = std::make_unique<Impl::Level>();
        lev->nv     = cur.num_verts();
        lev->tris   = cur.vector_polys();
        lev->vparent = report.vertices;
        lev->fparent = report.face_parents;

        // Interpolation operator and rest geometry of this level.
        lev->P    = Impl::build_interpolation(lev->vparent, lev->nv, before_nv);
        lev->rest = matrix_to_positions(Eigen::MatrixXd(lev->P * positions_to_matrix(prev_rest)));

        // Fixed masses and anchors, derived from the rest geometry.
        std::vector<std::vector<uint>> adj = vertex_adjacency(lev->tris, lev->nv);
        std::vector<vec3d> normal = vertex_normals(lev->tris, lev->rest);
        lev->mass   = vertex_masses(lev->tris, lev->rest);
        lev->anchor = select_anchors(adj, lev->rest, normal);
        lev->detail.assign(lev->nv, vec3d(0,0,0)); // initial state: zero detail

        // One numerical factorization per level, done here and never again.
        lev->proj = std::make_unique<detail::MultiresProjection>(lev->P, lev->mass);
        ++impl_->factorizations;

        prev_rest = lev->rest;
        prev_nv   = lev->nv;
        impl_->levels.push_back(std::move(lev));
    }

    // Initial published state: zero detail, so the finest result is the rest mesh.
    std::vector<std::vector<vec3d>> zero_details(n_levels);
    for(uint l=0; l<n_levels; ++l) zero_details[l] = impl_->levels[l]->detail;
    std::vector<vec3d> finest = impl_->synthesize(impl_->coarse_pos, zero_details);
    impl_->result = impl_->make_result(finest);
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

MultiresDetail::~MultiresDetail() = default;

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

void MultiresDetail::analyze(const std::vector<vec3d> & finest)
{
    uint nv = impl_->levels.back()->nv;
    if(finest.size()!=nv)
    {
        throw std::invalid_argument("MultiresDetail::analyze: finest geometry has the wrong number of vertices");
    }
    require_finite(finest, "MultiresDetail::analyze");

    // Scratch state: nothing is published until every level succeeds.
    std::vector<std::vector<vec3d>> new_details(impl_->n_levels);
    std::vector<vec3d> H = finest;
    std::vector<vec3d> new_coarse;

    for(uint l=impl_->n_levels; l>=1; --l)
    {
        Impl::Level & lev = *impl_->levels[l-1];

        // C = argmin_C sum_i m_i ||P C - H||^2
        Eigen::MatrixXd Cm = lev.proj->solve(positions_to_matrix(H));
        std::vector<vec3d> C = matrix_to_positions(Cm);

        // Q = P C and D = H - Q
        std::vector<vec3d> Q = matrix_to_positions(Eigen::MatrixXd(lev.P * positions_to_matrix(C)));
        std::vector<LocalFrame> frames = build_frames(lev.tris, Q, lev.anchor);

        std::vector<vec3d> det(lev.nv);
        for(uint i=0; i<lev.nv; ++i)
        {
            vec3d D = H.at(i) - Q.at(i);
            det[i] = vec3d(D.dot(frames[i].T), D.dot(frames[i].B), D.dot(frames[i].N));
        }
        new_details[l-1] = std::move(det);
        new_coarse = C;
        H = std::move(C);
    }

    // Reconstruction check happens while synthesizing; both must succeed
    // before committing.
    std::vector<vec3d> finest_out = impl_->synthesize(new_coarse, new_details);
    auto new_result = impl_->make_result(finest_out);

    for(uint l=0; l<impl_->n_levels; ++l)
    {
        impl_->levels[l]->detail = new_details[l];
    }
    impl_->coarse_pos = new_coarse;
    impl_->result     = new_result;
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

void MultiresDetail::set_coarse(const std::vector<vec3d> & coarse)
{
    // The coarsest level always keeps the source connectivity, so its vertex
    // count never changes across analyze() calls.
    if(coarse.size()!=impl_->coarse_pos.size())
    {
        throw std::invalid_argument("MultiresDetail::set_coarse: coarse geometry has the wrong number of vertices");
    }
    require_finite(coarse, "MultiresDetail::set_coarse");

    std::vector<std::vector<vec3d>> details(impl_->n_levels);
    for(uint l=0; l<impl_->n_levels; ++l) details[l] = impl_->levels[l]->detail;

    std::vector<vec3d> finest_out = impl_->synthesize(coarse, details);
    auto new_result = impl_->make_result(finest_out);

    impl_->coarse_pos  = coarse;
    impl_->result      = new_result;
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

const std::vector<vec3d> & MultiresDetail::coarse_positions() const
{
    return impl_->coarse_pos;
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

const std::vector<vec3d> & MultiresDetail::details(const uint level) const
{
    if(level<1 || level>impl_->n_levels)
    {
        throw std::invalid_argument("MultiresDetail::details: invalid level");
    }
    return impl_->levels[level-1]->detail;
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

std::shared_ptr<const Trimesh<>> MultiresDetail::result() const
{
    return impl_->result;
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

std::size_t MultiresDetail::factorization_count() const
{
    return impl_->factorizations;
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

uint MultiresDetail::num_levels() const
{
    return impl_->n_levels;
}

}
