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
#ifndef CINO_MULTIRES_DETAIL_H
#define CINO_MULTIRES_DETAIL_H

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <memory>
#include <numeric>
#include <vector>

#include <cinolib/cino_inline.h>
#include <cinolib/geometry/vec_mat.h>
#include <cinolib/meshes/trimesh.h>
#include <cinolib/subdivision_1_to_4.h>
#include <cinolib/detail/multires_projection.h>

namespace cinolib
{

// Lineage of a single vertex produced by one 1-to-4 subdivision step.
// For an old vertex is_new == false and parent_vert holds its own id.
// For a new edge midpoint is_new == true, parent_vert is -1 and
// edge_endpoint0/edge_endpoint1 are the (unordered) endpoints of the parent
// edge; the midpoint is exactly their 1/2 interpolation.
struct SubdivisionVertexLineage
{
    bool is_new            = false;
    int  parent_vert       = -1;  // old vertex id, or -1 for a midpoint
    uint edge_endpoint0    = 0;   // parent edge endpoints, midpoint vertices only
    uint edge_endpoint1    = 0;
};

// Full parentage report for one subdivision step, indexed with the *output*
// element ids, i.e. the ids that survive the actual removal/swap sequence of
// subdivision_1_to_4. Every output face references the input face it was
// generated from in parent_face.
struct SubdivisionReport
{
    std::vector<SubdivisionVertexLineage> verts;
    std::vector<uint>                     parent_face;
};

namespace multires_detail_internal
{

// Fills a parentage report for the 1-to-4 subdivision of m. The actual
// connectivity mutation is delegated to the stock subdivision_1_to_4; the
// report is built by replaying the routine's deterministic edge-midpoint,
// face-creation and face-deletion/swap sequence and is validated against the
// resulting mesh, so it always reflects the real output numbering rather than
// an invented face ordering.
template<class M, class V, class E, class P>
CINO_INLINE
void subdivision_1_to_4_tracked(Trimesh<M,V,E,P>                  & m,
                                std::shared_ptr<SubdivisionReport>   report)
{
    uint nv = m.num_verts();
    uint ne = m.num_edges();
    uint np = m.num_polys();

    report->verts.assign(nv + ne, SubdivisionVertexLineage());

    // old vertices keep their own id as parent
    for(uint vid = 0; vid < nv; ++vid)
    {
        report->verts[vid].is_new      = false;
        report->verts[vid].parent_vert = int(vid);
    }

    // parent edge of every midpoint (midpoint k will be created at vertex nv+k,
    // in edge id order, exactly as subdivision_1_to_4 does)
    for(uint eid = 0; eid < ne; ++eid)
    {
        std::vector<uint> ep = m.edge_vert_ids(eid);
        SubdivisionVertexLineage info;
        info.is_new         = true;
        info.parent_vert    = -1;
        info.edge_endpoint0 = ep[0];
        info.edge_endpoint1 = ep[1];
        report->verts[nv + eid] = info;
    }

    // four child faces per input face, in the stock creation order and with
    // the stock vertex ordering. This only reads m; it performs no mutation.
    struct ChildRecord
    {
        uint parent_pid;
        uint child_vids[3];
    };
    std::vector<ChildRecord> children;
    children.reserve(4 * np);

    for(uint pid = 0; pid < np; ++pid)
    {
        auto v = m.poly_verts_id(pid);
        if(!m.poly_verts_are_CCW(pid, v[1], v[0])) std::swap(v[1], v[0]);

        int e01 = m.edge_id(v[0], v[1]); assert(e01 >= 0);
        int e12 = m.edge_id(v[1], v[2]); assert(e12 >= 0);
        int e02 = m.edge_id(v[0], v[2]); assert(e02 >= 0);

        uint v01 = nv + uint(e01);
        uint v12 = nv + uint(e12);
        uint v02 = nv + uint(e02);

        uint tri[4][3] =
        {
            { v[0], v01, v02 },
            { v01,  v12, v02 },
            { v01, v[1], v12 },
            { v02,  v12, v[2] }
        };
        for(uint t = 0; t < 4; ++t)
            children.push_back({ pid, { tri[t][0], tri[t][1], tri[t][2] } });
    }

    // the connectivity itself is produced by the original entry point
    subdivision_1_to_4(m);
    assert(m.num_polys() == 4 * np);

    // replay the removal/swap sequence. poly_remove swaps the removed face
    // with the last surviving one, so the final output numbering is a
    // permutation of the newly created faces; reproduce that permutation.
    uint total_polys = np + 4 * np;
    std::vector<int> current_owner(total_polys, -1); // child index per face slot
    for(uint k = np; k < total_polys; ++k) current_owner[k] = int(k - np);

    for(uint pid = np; pid-- > 0; ) // deleted from np-1 down to 0
    {
        uint last = total_polys - 1;
        if(pid != last) current_owner[pid] = current_owner[last];
        current_owner.pop_back();
        --total_polys;
    }

    report->parent_face.resize(4 * np);
    for(uint out_pid = 0; out_pid < 4 * np; ++out_pid)
    {
        assert(current_owner[out_pid] >= 0);
        const ChildRecord & rec = children[uint(current_owner[out_pid])];
        report->parent_face[out_pid] = rec.parent_pid;

        // validate that the face actually living at out_pid has the recorded
        // vertices of the child generated by the stock routine
        std::vector<uint> live = m.poly_verts_id(out_pid);
        assert(live.size() == 3);
        for(uint k = 0; k < 3; ++k)
            assert(std::find(live.begin(), live.end(), rec.child_vids[k]) != live.end());
    }
}

} // namespace multires_detail_internal

// Drop-in replacement for the classic entry point: when report != nullptr it
// additionally fills the parentage report; the mesh result is identical to
// the legacy call (same connectivity, attributes and ordering).
template<class M, class V, class E, class P>
CINO_INLINE
void subdivision_1_to_4(Trimesh<M,V,E,P>                   & m,
                        std::shared_ptr<SubdivisionReport>   report)
{
    if(!report)
    {
        subdivision_1_to_4(m); // legacy entry point, behavior untouched
        return;
    }
    *report = SubdivisionReport();
    multires_detail_internal::subdivision_1_to_4_tracked(m, report);
}

// Offline, window/GPU free multiresolution editing session.
//
// The session owns independent snapshots of every level, so the source mesh
// can be released right after construction. Level 0 is the input coarse mesh
// and level L is the finest one. All level connectivities are generated with
// the stock subdivision_1_to_4 routine. Rest geometry is the midpoint
// interpolation of the input mesh, details start at zero.
//
// Analysis projects a fine high-resolution model onto the hierarchy with
// mass-weighted sparse least squares. Editing replaces the coarsest level
// and re-synthesizes the fine surface while transporting the stored local
// detail along with it.
//
// This header does not pull in its .cpp: the implementation is a separate
// translation unit that must be linked once into the consuming program.
class MultiresDetail
{
    public:

        // levels must be in [1,3]. Throws std::invalid_argument on bad
        // arguments and std::runtime_error if a level cannot be built or a
        // sparse factorization fails.
        MultiresDetail(const Trimesh<> & source, uint levels);

        // Analyzes a fine model (one position per finest-level vertex).
        // Published atomically: on failure the previous coarse positions,
        // details, result and factorization count are all preserved.
        void analyze(const std::vector<vec3d> & finest);

        // Replaces the coarsest level coordinates, keeping every stored
        // detail, and re-synthesizes the fine surface. Atomic as well.
        void set_coarse(const std::vector<vec3d> & coarse);

        std::vector<vec3d> coarse_positions() const;

        // Local detail triples (tangent, bitangent, normal) of the level's
        // fine vertices. level is 1-based and ranges in [1, num_levels()].
        const std::vector<vec3d> & details(uint level) const;

        // Immutable snapshot of the current finest level: real connectivity,
        // unit geometric normals and an up-to-date bbox. Previously returned
        // meshes are never modified by later session operations.
        std::shared_ptr<const Trimesh<>> result() const;

        // Number of numerical factorizations actually performed. Equals the
        // number of levels after construction and never grows afterwards.
        uint factorization_count() const;

        uint num_levels()       const { return L; }
        uint num_coarse_verts() const;
        uint num_fine_verts()   const;

    private:

        struct Level
        {
            std::unique_ptr<Trimesh<>>            rest;      // level l mesh (rest pose)
            std::vector<MultiresProjection::Row>  rows;      // P_l, fine rows -> coarse cols
            std::vector<double>                   masses;    // M_l, one mass per fine vertex
            std::vector<uint>                     anchors;   // one anchor neighbor per fine vert
            std::vector<vec3d>                    detail;    // (dT,dB,dN) per fine vertex
            // owned indirectly because Eigen's sparse factorizations are
            // neither copyable nor movable
            std::unique_ptr<MultiresProjection>   projection;
        };

        uint L = 0;
        std::unique_ptr<Trimesh<>> coarse_mesh;              // level 0 snapshot
        std::vector<Level>         levels_;                  // level l (1..L), index l-1
        std::vector<vec3d>         coarse_coords;            // current coarse positions
        std::shared_ptr<Trimesh<>> current_result;           // published finest snapshot

        void build_hierarchy(const Trimesh<> & source);
        // Re-synthesizes the finest level from coarse positions and the
        // stored local details. Touches no session state and throws on a
        // geometric failure, so callers can publish atomically.
        std::vector<vec3d> synthesize(const std::vector<vec3d> & coarse) const;
        std::shared_ptr<Trimesh<>> publish_result(const std::vector<vec3d> & fine_positions) const;
        void validate_positions(const std::vector<vec3d> & p, uint expected) const;
};

}

// Note: unlike optional upstream header-only APIs, multires_detail.cpp is a
// standalone translation unit and is intentionally NOT included here. Link it
// (together with detail/multires_projection.cpp) exactly once.

#endif // CINO_MULTIRES_DETAIL_H
