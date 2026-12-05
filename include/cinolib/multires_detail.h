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
#ifndef CINO_MULTIRES_DETAIL_H
#define CINO_MULTIRES_DETAIL_H

#include <cinolib/meshes/trimesh.h>

#include <cstddef>
#include <memory>
#include <vector>

namespace cinolib
{

/* Offline multi-resolution editing session for triangle meshes.
 *
 * The session owns an independent snapshot of the source mesh (which may be
 * released afterwards) and builds a hierarchy of `n_levels` (1..3) refinement
 * levels by repeatedly running the production subdivision_1_to_4 routine.
 *
 * Geometry conventions
 * --------------------
 * - The finest level is level `n_levels`; level 0 is the current coarse mesh.
 * - P_l is the midpoint interpolation matrix mapping level l-1 to level l:
 *   old vertices carry identity rows, each edge midpoint carries 1/2 on the
 *   two endpoints of its parent edge.
 * - The rest geometry is the coarse mesh interpolated level by level with
 *   these P_l matrices.
 * - The fixed mass m_(l,i) of a vertex is one third of the sum of the areas of
 *   the triangles incident to it in the rest geometry of level l.
 * - Details at level l live in local frames built on the predicted mesh
 *   Q_l = P_l * C: N is the normalized sum of the oriented twice-area vectors
 *   of the incident triangles, the anchor is the first incident neighbour
 *   (by increasing vertex id) whose edge projects non-trivially onto the
 *   tangent plane of the rest mesh, T is the current anchor edge orthogonalized
 *   against N and normalized, B = N x T, and the stored detail is
 *   (D.dot(T), D.dot(B), D.dot(N)).
 *
 * analyze() solves, from the finest level down to the coarsest,
 *     C = argmin_C sum_i m_(l,i) * || P_l C - H_l ||^2
 * and stores the residual D = H_l - P_l C in the local frames of the predicted
 * mesh, so that the coarse level is a genuinely re-solved shape (not a subset
 * of the input ids). set_coarse() replaces the coarse level and re-synthesizes
 * level by level, each level using the already detailed result of the level
 * below. All numerical factorizations are computed once, at construction.
 *
 * Invalid arguments (wrong sizes, invalid level numbers, non-finite values)
 * throw std::invalid_argument. Degenerate predicted geometry or a failed
 * sparse solve throws std::runtime_error. Both analyze() and set_coarse() are
 * atomic: on failure the previously published coarse level, details, result
 * and factorization count are left untouched.
 */
class MultiresDetail
{
    public:

        MultiresDetail(const Trimesh<> & source, const uint n_levels);

        ~MultiresDetail();

        // Disabled: the session owns heavyweight, non-copyable solver state.
        MultiresDetail(const MultiresDetail &) = delete;
        MultiresDetail & operator=(const MultiresDetail &) = delete;

        // Analyzes the given finest-level geometry. On success publishes a new
        // coarse level and a set of details that reconstruct `finest`.
        void analyze(const std::vector<vec3d> & finest);

        // Replaces the current coarse level, keeping all details, and
        // re-synthesizes the hierarchy.
        void set_coarse(const std::vector<vec3d> & coarse);

        // Current coarse-level positions (level 0).
        const std::vector<vec3d> & coarse_positions() const;

        // Details of level `level` in [1, n_levels], one (dT,dB,dN) triple per
        // vertex of that level, stored as the x, y and z components of a vec3d.
        const std::vector<vec3d> & details(const uint level) const;

        // Immutable snapshot of the current finest level (real connectivity,
        // unit geometric normals, up to date bounding box). Previous snapshots
        // are not affected by subsequent operations.
        std::shared_ptr<const Trimesh<>> result() const;

        // Number of numerical sparse factorizations actually performed. It
        // equals n_levels after construction and never grows afterwards.
        std::size_t factorization_count() const;

        uint num_levels() const;

    private:

        struct Impl;
        std::unique_ptr<Impl> impl_;
};

}

#endif // CINO_MULTIRES_DETAIL_H
