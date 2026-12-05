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
#include <cinolib/subdivision_1_to_4.h>

namespace cinolib
{

// Splits each mesh triangle into 4 subtriangles, splitting mesh edges at their midpoint
//
template<class M, class V, class E, class P>
CINO_INLINE
void subdivision_1_to_4(Trimesh<M,V,E,P> & m,
                        SubdivisionParentReport * parent_report)
{
    uint nv = m.num_verts();
    uint ne = m.num_edges();
    uint np = m.num_polys();

    // Snapshot the endpoints of each original edge, so that the midpoint
    // vertices (which are appended in edge order, at ids nv+edge_id) can be
    // reported with their parent edge.
    std::vector<ipair> parent_edges;
    if(parent_report)
    {
        parent_edges.reserve(ne);
        for(uint eid=0; eid<ne; ++eid)
        {
            parent_edges.push_back(ipair(m.edge_vert_id(eid,0), m.edge_vert_id(eid,1)));
        }
    }

    // add edge midpoints
    for(uint eid=0; eid<ne; ++eid)
    {
        m.vert_add(m.edge_sample_at(eid,0.5));
    }

    // Track the parent (original) polygon of every polygon currently in the
    // mesh. Newly added polygons are appended at the end, exactly like the
    // production poly_add does. The deletions below mutate this array with the
    // same id swaps performed by polys_remove, so that the final content is
    // the lineage of the actual output polygons, in output order.
    std::vector<uint> face_parent;
    if(parent_report)
    {
        face_parent.reserve(np + 4*np);
        for(uint pid=0; pid<np; ++pid) face_parent.push_back(pid);
    }

    // create subtriangles
    for(uint pid=0; pid<np; ++pid)
    {
        auto v = m.poly_verts_id(pid);
        if(!m.poly_verts_are_CCW(pid,v[1],v[0])) std::swap(v[1],v[0]);

        //       v2
        //      /   \
        //   e02 -- e12
        //   /  \   /  \
        // v0 -- e01 -- v1

        int e01 = m.edge_id(v[0],v[1]); assert(e01>=0);
        int e12 = m.edge_id(v[1],v[2]); assert(e12>=0);
        int e02 = m.edge_id(v[0],v[2]); assert(e02>=0);

        uint v01 = nv + e01;
        uint v12 = nv + e12;
        uint v02 = nv + e02;

        m.poly_add(v[0], v01, v02);
        if(parent_report) face_parent.push_back(pid);
        m.poly_add( v01, v12, v02);
        if(parent_report) face_parent.push_back(pid);
        m.poly_add( v01,v[1], v12);
        if(parent_report) face_parent.push_back(pid);
        m.poly_add( v02, v12,v[2]);
        if(parent_report) face_parent.push_back(pid);
    }

    // remove old triangles
    //
    // NOTE: since I am deleting all original triangles, it would probably be
    // more efficient to just rebuild the mesh from scratch. However, I may have
    // custom data attached to the mesh elements that I want to save....
    std::vector<uint> del(np);
    std::iota(del.begin(),del.end(),0);
    m.polys_remove(del);

    if(parent_report)
    {
        // Replicate the id swaps performed by polys_remove (which deletes the
        // original polygons in descending id order, each time swapping the
        // last polygon into the freed slot).
        for(uint i=np; i-->0; )
        {
            uint last = uint(face_parent.size())-1;
            if(i!=last) std::swap(face_parent.at(i), face_parent.at(last));
            face_parent.pop_back();
        }

        parent_report->vertices.assign(nv+ne, SubdivisionVertexParent());
        for(uint vid=0; vid<nv; ++vid)
        {
            parent_report->vertices.at(vid).is_midpoint    = false;
            parent_report->vertices.at(vid).parent_point   = vid;
            parent_report->vertices.at(vid).parent_edge_v0 = vid;
            parent_report->vertices.at(vid).parent_edge_v1 = vid;
        }
        for(uint eid=0; eid<ne; ++eid)
        {
            uint vid0 = parent_edges.at(eid).first;
            uint vid1 = parent_edges.at(eid).second;
            SubdivisionVertexParent & p = parent_report->vertices.at(nv+eid);
            p.is_midpoint    = true;
            p.parent_point   = std::min(vid0,vid1);
            p.parent_edge_v0 = vid0;
            p.parent_edge_v1 = vid1;
        }
        parent_report->face_parents = face_parent;
    }
}

}
