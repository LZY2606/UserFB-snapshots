// Copyright 2011-2026 the Polygon Mesh Processing Library developers.
// SPDX-License-Identifier: MIT

#pragma once

#include <array>
#include <cstddef>
#include <vector>

#include <Eigen/Core>

#include "pmp/surface_mesh.h"

namespace pmp {

//! \addtogroup algorithms
//! @{

//! \brief Intrinsic edge-flip editing session with exact L2 field transfer.
//! \details The session owns a deep copy of the input triangle mesh, including
//! all custom properties, and maintains an intrinsic metric on it. The metric
//! is defined by the 3D edge lengths of the initial mesh: every edge stores
//! the length assigned to it by the intrinsic triangulation, independent of
//! the (frozen) 3D vertex positions.
//!
//! flip() performs an intrinsic edge flip. The two triangles adjacent to the
//! edge are unfolded into a common plane; when the unfolded quadrilateral is
//! strictly convex, the diagonal is flipped and the new edge is assigned the
//! distance between the two opposite vertices measured in that unfolding.
//! The 3D chord length between those vertices is never used.
//!
//! project() transfers a continuous piecewise linear scalar field from the
//! initial surface onto the current intrinsic triangulation by solving the
//! consistent (full) mass-matrix L2 projection
//! \f[
//!   M_{\text{current}}\,u = b,
//! \f]
//! where \f$M_{ij}=\int \phi_i\phi_j\f$ is built from the current linear hat
//! functions and \f$b_i=\int \phi_i\,f_0\f$ pairs them with the field living
//! on the initial surface. All areas and integrals use intrinsic triangles.
//! The right-hand side is evaluated exactly for piecewise linear integrands
//! on the common refinement obtained by intersecting the old and new
//! triangulations: each refinement polygon carries two sets of barycentric
//! coordinates, one for its current face and one for the source triangle it
//! originated from, and every resulting quadratic polynomial is integrated
//! exactly. No lumping, nearest-point, nodal copy, or fixed resampling is
//! involved. The source field always refers to the initial surface, so
//! repeated projections never accumulate diffusion.
class IntrinsicTransfer
{
public:
    //! One polygonal piece of the common refinement of the initial and the
    //! current triangulation, attached to a current face. Every polygon
    //! vertex carries barycentric coordinates with respect to the current
    //! parent face and with respect to the source triangle it came from.
    struct Fragment
    {
        std::array<Vertex, 3> source_vertices{};
        std::vector<std::array<double, 3>> face_bary;
        std::vector<std::array<double, 3>> source_bary;
    };

    //! Construct a session from a triangle \p mesh.
    //! \details The mesh and all of its custom properties are deep copied, so
    //! later changes of the input mesh do not affect the session and vice
    //! versa. The intrinsic metric is initialized with the 3D edge lengths of
    //! the input mesh.
    //! \throw std::invalid_argument if the mesh is not a triangle mesh or if
    //! any of its (non-deleted) triangles is degenerate.
    explicit IntrinsicTransfer(const SurfaceMesh& mesh);

    //! Read-only access to the session's mesh.
    //! \details The mesh reflects all accepted flips; its 3D positions and
    //! custom properties stay attached to their original vertex handles.
    const SurfaceMesh& mesh() const { return mesh_; }

    //! The current intrinsic length of edge \p e.
    //! \throw std::invalid_argument if the handle is invalid or deleted, or
    //! if the stored metric is not finite and positive.
    double edge_length(Edge e) const;

    //! Intrinsically flip edge \p e.
    //! \details The two incident triangles are unfolded into a common plane.
    //! The flip is accepted only when the edge is an interior edge whose
    //! unfolded quadrilateral is non-degenerate and strictly convex and whose
    //! new diagonal does not already exist. On success the connectivity is
    //! flipped using the standard SurfaceMesh slot convention, and the metric
    //! is updated with the unfolded distance of the new diagonal. Vertex
    //! identities, positions, and custom properties are untouched, and the
    //! common refinement used by project() is re-clipped inside the
    //! unfolding.
    //! \return true if the flip was performed, false otherwise. On failure
    //! the mesh connectivity, the metric, the refinement, and the source
    //! surface remain unchanged.
    bool flip(Edge e);

    //! L2-project the source field onto the current triangulation.
    //! \param source_values field values indexed by initial vertex handles;
    //! the array length must equal the initial mesh's vertices_size().
    //! \return projected nodal values in the same handle layout: deleted
    //! vertex slots are zero and isolated living vertices keep their input
    //! value.
    //! \details The source field is the continuous piecewise linear function
    //! defined by the initial triangles and \p source_values. Each connected
    //! component carrying faces is solved independently through a compressed
    //! sparse mass system, so constants are preserved and each component's
    //! integral is conserved.
    //! \throw std::invalid_argument if the array has the wrong size, if a
    //! living vertex has a non-finite value, or if the intrinsic metric has
    //! become invalid. A throw leaves the session usable.
    std::vector<double> project(const std::vector<double>& source_values) const;

private:
    using V2 = Eigen::Vector2d;

    // Check the metric of every living edge before a projection.
    void validate_metric() const;

    // Intrinsic area of a triangle from its three edge lengths.
    static double triangle_area(double l0, double l1, double l2);

    // Unfold the two triangles adjacent to edge e into the plane.
    // On success the four quadrilateral corners are returned with the shared
    // edge v0-v1 on the x-axis: p0 and p1 are its endpoints, pa is the
    // opposite vertex of face0 (above), pb the opposite vertex of face1
    // (below). Returns false when the edge cannot be flipped or the
    // unfolded quadrilateral is not strictly convex.
    bool unfold(Edge e, Face& face0, Face& face1, Vertex& v0, Vertex& v1,
                Vertex& va, Vertex& vb, V2& p0, V2& pa, V2& p1, V2& pb) const;

    // Place a triangle with known side lengths in the plane with edge a-b of
    // length lc on the x-axis; c has distance lb from a and la from b.
    static bool place_triangle(double la, double lb, double lc, V2& a, V2& b,
                               V2& c);

    // Clip a barycentric polygon, given in plane coordinates xy together with
    // source-triangle barycentric coordinates, against the oriented line
    // through a and b. The kept half-plane is the one containing ref.
    static void clip_line(const std::vector<V2>& xy,
                          const std::vector<std::array<double, 3>>& src_bary,
                          const V2& a, const V2& b, const V2& ref,
                          std::vector<V2>& out_xy,
                          std::vector<std::array<double, 3>>& out_src);

    // Barycentric coordinates of point p with respect to triangle (a, b, c).
    static std::array<double, 3> barycentric(const V2& p, const V2& a,
                                             const V2& b, const V2& c);

    // The working mesh: deep copy of the input, modified by accepted flips.
    SurfaceMesh mesh_;

    // Current intrinsic edge length, one slot per mesh edge.
    EdgeProperty<double> length_;

    // Common refinement: source-triangle fragments covering each current
    // face, stored as barycentric polygons with respect to that face. This is
    // the only state needed to evaluate integrals against the initial
    // surface after any number of flips.
    FaceProperty<std::vector<Fragment>> fragments_;

    // Size of the vertex property arrays at construction time. This freezes
    // the handle layout used by project()'s input and output arrays.
    size_t initial_vertices_size_{0};
};

//! @}

} // namespace pmp
