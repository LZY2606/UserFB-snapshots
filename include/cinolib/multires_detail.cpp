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
*********************************************************************************/
#include <cinolib/multires_detail.h>
#include <cinolib/subdivision_1_to_4.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace cinolib
{

namespace
{

bool all_finite(const std::vector<vec3d> & p)
{
    for(const vec3d & v : p)
        if(!std::isfinite(v.x()) || !std::isfinite(v.y()) || !std::isfinite(v.z()))
            return false;
    return true;
}

// Twice the (oriented) area vector of a triangle.
vec3d triangle_area_vec2(const vec3d & a, const vec3d & b, const vec3d & c)
{
    return (b - a).cross(c - a);
}

// Normalized sum of the twice-area vectors of the incident oriented faces.
// Sets degenerate when a face has zero area or the summed normal vanishes.
vec3d umbrella_normal(const Trimesh<>          & m,
                      const std::vector<vec3d> & pos,
                      uint                       vid,
                      bool                     & degenerate)
{
    vec3d sum(0, 0, 0);
    for(uint pid : m.adj_v2p(vid))
    {
        const std::vector<uint> & f = m.vector_polys().at(pid);
        vec3d a2 = triangle_area_vec2(pos[f[0]], pos[f[1]], pos[f[2]]);
        if(a2.norm_sqrd() <= 0.0) degenerate = true;
        sum += a2;
    }
    if(sum.norm_sqrd() <= 0.0) degenerate = true;
    else sum.normalize();
    return sum;
}

// Fixed anchor neighbor of vid in the rest mesh: the lowest-id adjacent
// vertex whose tangential projection is non zero.
uint pick_anchor(const Trimesh<>          & m,
                 const std::vector<vec3d> & rest_pos,
                 uint                       vid)
{
    std::vector<uint> nbrs = m.adj_v2v(vid);
    std::sort(nbrs.begin(), nbrs.end());

    bool degenerate = false;
    vec3d n = umbrella_normal(m, rest_pos, vid, degenerate);
    (void)degenerate;

    for(uint nbr : nbrs)
    {
        vec3d e = rest_pos[nbr] - rest_pos[vid];
        double len = e.norm();
        vec3d proj = e - n * e.dot(n);
        if(proj.norm() >= 1e-12 * len) return nbr;
    }
    return std::numeric_limits<uint>::max();
}

} // anonymous namespace

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::
// construction
//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

MultiresDetail::MultiresDetail(const Trimesh<> & source, uint levels)
{
    if(levels < 1 || levels > 3)
        throw std::invalid_argument("MultiresDetail: levels must be in [1,3]");
    if(source.num_verts() == 0 || source.num_polys() == 0)
        throw std::invalid_argument("MultiresDetail: source mesh is empty");
    if(!source.mesh_is_manifold())
        throw std::invalid_argument("MultiresDetail: source mesh is not a 2-manifold");

    // consistent orientation: the two faces of every interior edge must
    // traverse that edge in opposite directions (boundary edges are exempt)
    for(uint eid = 0; eid < source.num_edges(); ++eid)
    {
        const std::vector<uint> & faces = source.adj_e2p(eid);
        if(faces.size() != 2) continue;
        uint v0 = source.edge_vert_id(eid, 0);
        uint v1 = source.edge_vert_id(eid, 1);
        auto traverses_v0_v1 = [&](uint pid)
        {
            const std::vector<uint> & f = source.vector_polys().at(pid);
            for(uint k = 0; k < 3; ++k)
                if(f[k] == v0 && f[(k + 1) % 3] == v1) return true;
            return false;
        };
        if(traverses_v0_v1(faces[0]) == traverses_v0_v1(faces[1]))
            throw std::invalid_argument("MultiresDetail: source mesh is not consistently oriented");
    }

    for(uint vid = 0; vid < source.num_verts(); ++vid)
    {
        if(source.adj_v2p(vid).empty())
            throw std::invalid_argument("MultiresDetail: source mesh has isolated vertices");
        if(!std::isfinite(source.vert(vid).x()) ||
           !std::isfinite(source.vert(vid).y()) ||
           !std::isfinite(source.vert(vid).z()))
            throw std::invalid_argument("MultiresDetail: source contains non finite coordinates");
    }
    for(uint pid = 0; pid < source.num_polys(); ++pid)
    {
        if(source.adj_p2v(pid).size() != 3)
            throw std::invalid_argument("MultiresDetail: source mesh is not triangular");
        vec3d a2 = triangle_area_vec2(source.poly_vert(pid, 0),
                                      source.poly_vert(pid, 1),
                                      source.poly_vert(pid, 2));
        if(a2.norm_sqrd() <= 0.0)
            throw std::invalid_argument("MultiresDetail: source contains a degenerate face");
    }

    L = levels;
    coarse_mesh = std::make_unique<Trimesh<>>(source.vector_verts(), source.vector_polys());
    coarse_coords = source.vector_verts();

    build_hierarchy(source);

    // initial state has zero detail; publish the rest finest mesh
    current_result = publish_result(levels_[L - 1].rest->vector_verts());
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

void MultiresDetail::build_hierarchy(const Trimesh<> & source)
{
    levels_.clear();
    levels_.reserve(L);

    Trimesh<> coarse(source.vector_verts(), source.vector_polys());

    for(uint l = 1; l <= L; ++l)
    {
        Level lv;

        std::shared_ptr<SubdivisionReport> report = std::make_shared<SubdivisionReport>();
        Trimesh<> fine = coarse;
        // connectivity actually comes from the stock 1-to-4 routine
        subdivision_1_to_4(fine, report);

        uint nf = fine.num_verts();

        // interpolation rows P_l: identity for old verts, midpoint for new ones
        lv.rows.assign(nf, MultiresProjection::Row());
        for(uint i = 0; i < nf; ++i)
        {
            const SubdivisionVertexLineage & info = report->verts[i];
            MultiresProjection::Row row;
            if(!info.is_new)
            {
                row.col0 = uint(info.parent_vert);
                row.col1 = row.col0;
                row.w0   = 1.0;
                row.w1   = 0.0;
            }
            else
            {
                row.col0 = info.edge_endpoint0;
                row.col1 = info.edge_endpoint1;
                row.w0   = 0.5;
                row.w1   = 0.5;
            }
            lv.rows[i] = row;
        }

        lv.rest = std::make_unique<Trimesh<>>(fine.vector_verts(), fine.vector_polys());

        // fixed lumped masses on the rest fine mesh: sum of incident triangle
        // areas divided by three
        lv.masses.assign(nf, 0.0);
        const std::vector<std::vector<uint>> & fine_polys = lv.rest->vector_polys();
        const std::vector<vec3d> & rest_pos = lv.rest->vector_verts();
        for(uint pid = 0; pid < lv.rest->num_polys(); ++pid)
        {
            const std::vector<uint> & f = fine_polys[pid];
            double area = 0.5 * triangle_area_vec2(rest_pos[f[0]],
                                                   rest_pos[f[1]],
                                                   rest_pos[f[2]]).norm();
            double third = area / 3.0;
            for(uint k = 0; k < 3; ++k) lv.masses[f[k]] += third;
        }

        // fixed anchor neighbors, chosen on the rest mesh once and for all
        lv.anchors.assign(nf, std::numeric_limits<uint>::max());
        for(uint vid = 0; vid < nf; ++vid)
        {
            uint anchor = pick_anchor(*lv.rest, rest_pos, vid);
            if(anchor == std::numeric_limits<uint>::max())
                throw std::runtime_error("MultiresDetail: rest mesh has a vertex without a valid tangent anchor");
            lv.anchors[vid] = anchor;
        }

        // numerical factorization of this level, established exactly once
        lv.projection = std::make_unique<MultiresProjection>(lv.rows, lv.masses);

        lv.detail.assign(nf, vec3d(0, 0, 0));
        levels_.push_back(std::move(lv));

        coarse = std::move(fine);
    }
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::
// synthesis
//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

std::vector<vec3d> MultiresDetail::synthesize(const std::vector<vec3d> & coarse) const
{
    std::vector<vec3d> H = coarse;

    for(uint l = 1; l <= L; ++l)
    {
        const Level & lv = levels_[l - 1];
        const Trimesh<> & fine_mesh = *lv.rest;
        uint nf = fine_mesh.num_verts();

        // prediction on this round's (already detailed) coarse result, never
        // on the rest frame
        std::vector<vec3d> Q = lv.projection->predict(H);

        bool degenerate = false;
        std::vector<vec3d> N(nf), T(nf), B(nf);

        for(uint vid = 0; vid < nf; ++vid)
        {
            vec3d n = umbrella_normal(fine_mesh, Q, vid, degenerate);
            N[vid] = n;

            // re-orthogonalize the fixed anchor edge against the current normal
            uint anchor = lv.anchors[vid];
            vec3d e = Q[anchor] - Q[vid];
            double edge_len = e.norm();
            vec3d t = e - n * e.dot(n);
            double t_len = t.norm();
            if(!(edge_len > 0.0) || t_len < 1e-12 * edge_len)
                throw std::runtime_error("MultiresDetail: anchor tangent projection collapsed");
            t.normalize();
            T[vid] = t;
            B[vid] = n.cross(t);
        }
        if(degenerate)
            throw std::runtime_error("MultiresDetail: predicted mesh has a zero area face or vanishing normal");

        // add the stored local detail back in the current local frame
        std::vector<vec3d> next(nf);
        for(uint vid = 0; vid < nf; ++vid)
        {
            const vec3d & d = lv.detail[vid];
            vec3d D = T[vid] * d.x() + B[vid] * d.y() + N[vid] * d.z();
            next[vid] = Q[vid] + D;
        }
        H = std::move(next);
    }
    return H;
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

std::shared_ptr<Trimesh<>>
MultiresDetail::publish_result(const std::vector<vec3d> & fine_positions) const
{
    const Trimesh<> & fine_mesh = *levels_[L - 1].rest;
    auto out = std::make_shared<Trimesh<>>(fine_positions, fine_mesh.vector_polys());
    out->update_normals();

    // guarantee unit geometric face normals
    for(uint pid = 0; pid < out->num_polys(); ++pid)
    {
        double nrm = out->poly_data(pid).normal.norm();
        if(std::abs(nrm - 1.0) > 1e-12)
            throw std::runtime_error("MultiresDetail: result face normal is not unit length");
    }
    out->update_bbox();
    return out;
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

void MultiresDetail::validate_positions(const std::vector<vec3d> & p, uint expected) const
{
    if(p.size() != expected)
        throw std::invalid_argument("MultiresDetail: wrong number of positions");
    if(!all_finite(p))
        throw std::invalid_argument("MultiresDetail: positions contain non finite values");
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::
// analysis
//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

void MultiresDetail::analyze(const std::vector<vec3d> & finest)
{
    const Trimesh<> & fine_mesh = *levels_[L - 1].rest;
    validate_positions(finest, fine_mesh.num_verts());

    // build the whole new hierarchy on local copies first; nothing is
    // published until every level succeeds
    std::vector<std::vector<vec3d>> new_details(L);
    std::vector<vec3d> H = finest;

    for(uint l = L; l >= 1; --l)
    {
        Level & lv = levels_[l - 1];
        uint nf = lv.rest->num_verts();

        std::vector<vec3d> C = lv.projection->project(H); // reuses the fixed factorization
        std::vector<vec3d> Q = lv.projection->predict(C);

        // weighted orthogonality P^T M D ~ 0, relative tolerance 1e-9
        double ortho = lv.projection->weighted_orthogonality(H, Q);
        if(!(ortho <= 1e-9))
            throw std::runtime_error("MultiresDetail: weighted least squares residual not orthogonal");

        bool degenerate = false;
        std::vector<vec3d> detail(nf, vec3d(0, 0, 0));
        for(uint vid = 0; vid < nf; ++vid)
        {
            vec3d n = umbrella_normal(*lv.rest, Q, vid, degenerate);

            uint anchor = lv.anchors[vid];
            vec3d e = Q[anchor] - Q[vid];
            double edge_len = e.norm();
            vec3d t = e - n * e.dot(n);
            double t_len = t.norm();
            if(!(edge_len > 0.0) || t_len < 1e-12 * edge_len)
                throw std::runtime_error("MultiresDetail: anchor tangent projection collapsed");
            t.normalize();
            vec3d b = n.cross(t);

            vec3d D = H[vid] - Q[vid];
            detail[vid] = vec3d(D.dot(t), D.dot(b), D.dot(n));
        }
        if(degenerate)
            throw std::runtime_error("MultiresDetail: predicted mesh has a zero area face or vanishing normal");

        new_details[l - 1] = std::move(detail);
        H = std::move(C);
    }

    if(H.size() != coarse_coords.size())
        throw std::runtime_error("MultiresDetail: analyzed coarse level has the wrong size");

    // back up state, then verify coarse + details reconstruct the input before
    // committing anything
    std::vector<vec3d> saved_coarse = coarse_coords;
    std::vector<std::vector<vec3d>> saved_details(L);
    for(uint l = 0; l < L; ++l) saved_details[l] = levels_[l].detail;

    coarse_coords = H;
    for(uint l = 0; l < L; ++l) levels_[l].detail = new_details[l];

    std::vector<vec3d> rebuilt;
    try
    {
        rebuilt = synthesize(coarse_coords);
    }
    catch(...)
    {
        coarse_coords = saved_coarse;
        for(uint l = 0; l < L; ++l) levels_[l].detail = saved_details[l];
        throw;
    }

    double max_err = 0.0;
    for(uint i = 0; i < rebuilt.size(); ++i)
        max_err = std::max(max_err, (rebuilt[i] - finest[i]).norm());
    if(!(max_err <= 1e-9))
    {
        coarse_coords = saved_coarse;
        for(uint l = 0; l < L; ++l) levels_[l].detail = saved_details[l];
        throw std::runtime_error("MultiresDetail: analysis failed to reconstruct the input fine mesh");
    }

    // build the published snapshot before committing, so a publish failure
    // also leaves the previously published result untouched
    std::shared_ptr<Trimesh<>> new_result;
    try
    {
        new_result = publish_result(rebuilt);
    }
    catch(...)
    {
        coarse_coords = saved_coarse;
        for(uint l = 0; l < L; ++l) levels_[l].detail = saved_details[l];
        throw;
    }
    current_result = new_result; // commits only on full success
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::
// coarse editing
//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

void MultiresDetail::set_coarse(const std::vector<vec3d> & coarse)
{
    validate_positions(coarse, uint(coarse_coords.size()));

    // synthesize on the candidate coordinates; stored details are untouched,
    // and an exception leaves every piece of session state unchanged
    std::vector<vec3d> fine = synthesize(coarse);
    std::shared_ptr<Trimesh<>> new_result = publish_result(fine);

    coarse_coords = coarse;
    current_result = new_result;
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::
// accessors
//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

std::vector<vec3d> MultiresDetail::coarse_positions() const
{
    return coarse_coords;
}

const std::vector<vec3d> & MultiresDetail::details(uint level) const
{
    if(level < 1 || level > L)
        throw std::invalid_argument("MultiresDetail::details: level must be in [1,num_levels()]");
    return levels_[level - 1].detail;
}

std::shared_ptr<const Trimesh<>> MultiresDetail::result() const
{
    return current_result;
}

uint MultiresDetail::factorization_count() const
{
    uint count = 0;
    for(const Level & lv : levels_) count += lv.projection->factorization_count();
    return count;
}

uint MultiresDetail::num_coarse_verts() const
{
    return uint(coarse_coords.size());
}

uint MultiresDetail::num_fine_verts() const
{
    return levels_[L - 1].rest->num_verts();
}

} // namespace cinolib
