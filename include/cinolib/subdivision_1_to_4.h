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
#ifndef CINO_SUBDIVISION_1_TO_4_H
#define CINO_SUBDIVISION_1_TO_4_H

#include <cinolib/meshes/trimesh.h>

namespace cinolib
{

// Optional, purely informational description of where the elements of a
// subdivided mesh come from. Passing a report to subdivision_1_to_4 does not
// change the mesh that is produced: it only records the lineage of the actual
// output elements, in the actual output order (including the effect of the
// deletions and id swaps performed by the production routine).
//
// For every vertex of the output mesh:
//   - old vertices have is_midpoint == false and parent_point == their own id
//     (parent_edge_v0 == parent_edge_v1 == parent_point).
//   - edge midpoints have is_midpoint == true, parent_edge_v0/parent_edge_v1
//     are the endpoints of the original edge that was split, and parent_point
//     is parent_edge_v0 (the lower numbered endpoint of that edge).
//
// For every polygon of the output mesh, face_parents contains the id of the
// original polygon it was generated from.
//
struct SubdivisionVertexParent
{
    bool is_midpoint   = false;
    uint parent_point  = 0;
    uint parent_edge_v0 = 0;
    uint parent_edge_v1 = 0;
};

struct SubdivisionParentReport
{
    std::vector<SubdivisionVertexParent> vertices;     // indexed by output vertex id
    std::vector<uint>                    face_parents; // indexed by output polygon id
};

// Splits each mesh triangle into 4 subtriangles, splitting mesh edges at their midpoint
//
template<class M, class V, class E, class P>
CINO_INLINE
void subdivision_1_to_4(Trimesh<M,V,E,P> & m,
                        SubdivisionParentReport * parent_report = nullptr);

}

#ifndef  CINO_STATIC_LIB
#include "subdivision_1_to_4.cpp"
#endif

#endif // CINO_SUBDIVISION_1_TO_4_H
