// Copyright 2026 the Polygon Mesh Processing Library developers.
// SPDX-License-Identifier: MIT

#pragma once

#include <array>
#include <unordered_map>
#include <vector>

#include <Eigen/Core>

#include "pmp/surface_mesh.h"

namespace pmp {

//! \addtogroup algorithms
//! @{

//! \brief Intrinsic edge-flip editing session with L2 field transfer.
//! \details The session owns a deep copy of the input triangle mesh, including
//! all custom properties. Edge flips are performed on the intrinsic metric
//! (defined by the initial three-dimensional edge lengths) rather than on the
//! ambient geometry: the two triangles adjacent to an edge are unfolded into
//! the plane, the diagonal is flipped inside the strictly convex unfolded
//! quadrilateral, and all edge lengths are maintained as intrinsic lengths.
//!
//! A continuous piecewise linear scalar field defined on the initial surface
//! can be transferred to the current connectivity by an L2 projection with a
//! consistent mass matrix,
//! \f[
//!   M_{\text{current}}\,u = b,
//! \f]
//! where \f$M_{ij}=\int \phi_i\phi_j\f$ and
//! \f$b_i=\int \phi_i f_{\text{source}}\f$ are integrated over the intrinsic
//! triangles. Source and current triangulations are overlaid by unfolding,
//! clipped into common convex pieces, and the resulting quadratic integrands
//! are integrated exactly using the two sets of barycentric coordinates.
//!
//! The source field always refers to the initial surface: repeated calls to
//! project() with different fields do not accumulate, and flipping an edge
//! back restores the original field exactly.
//! \ingroup algorithms
class IntrinsicTransfer
{
public:
    //! Construct a session from a triangle mesh.
    //! \details The mesh and all of its properties are deep-copied; subsequent
    //! changes to \p mesh do not affect the session. The intrinsic metric is
    //! initialized with the Euclidean edge lengths of \p mesh.
    //! \throw std::invalid_argument if a live face is not a non-degenerate
    //! triangle, or if a coordinate or initial edge length is not finite.
    explicit IntrinsicTransfer(const SurfaceMesh& mesh);

    //! read-only access to the session's mesh
    const SurfaceMesh& mesh() const { return mesh_; }

    //! \brief Current intrinsic length of edge \p e.
    //! \throw std::invalid_argument if the handle is invalid or deleted.
    double edge_length(Edge e) const;

    //! \brief Intrinsically flip edge \p e.
    //! \details The two adjacent triangles are unfolded into the plane. The
    //! flip succeeds only if they form a strictly convex, non-degenerate
    //! quadrilateral and the new diagonal does not already exist. On success
    //! the edge slot is reused for the new diagonal and its intrinsic length
    //! is the unfolded distance (never the ambient chord length). On failure
    //! the mesh, metric and source information remain unchanged.
    //! \return \c true if the edge was flipped, \c false for boundary edges,
    //! invalid or deleted handles, existing opposite diagonals, or unfolded
    //! quadrilaterals that are not strictly convex.
    bool flip(Edge e);

    //! \brief Project a source field onto the current hat functions.
    //! \details \p source_values is indexed by the initial vertex handles, so
    //! its length must equal the initial vertices_size(). Deleted slots are
    //! ignored on input and reported as zero on output; isolated live vertices
    //! keep their input value. On every face-bearing connected component the
    //! result satisfies \f$M_{\text{current}}u=b\f$, with both operators
    //! integrated exactly on intrinsic triangles. The call does not modify the
    //! session and can be repeated with different source fields.
    //! \throw std::invalid_argument if the array has the wrong length or a
    //! live vertex value is not finite. The session remains usable afterwards.
    std::vector<double> project(
        const std::vector<double>& source_values) const;

private:
    // current mesh (deep copy, no garbage collection is ever performed)
    SurfaceMesh mesh_;

    // current intrinsic edge length, indexed by edge slot (reused on flips)
    EdgeProperty<double> length_;

    // snapshot of the initial triangulation, indexed by face slot
    std::vector<std::array<Vertex, 3>> source_vertices_;

    // intrinsic length of every source edge, per vertex adjacency
    std::vector<std::vector<std::pair<IndexType, double>>>
        source_adjacency_;

    // for each current face, the source faces whose interiors may overlap it;
    // grown as the union of the two face lists at every flip
    FaceProperty<std::vector<Face>> overlap_;

    // initial number of vertex slots (input and output layout of project())
    std::size_t initial_vertices_size_{0};

    // validate the constructor input and snapshot the initial triangulation
    void initialize_();

    // unfold the source patch covered by current face \p f into the plane of
    // the current triangle; returns the planar positions of the face's
    // vertices and the planar position of every involved source vertex
    std::array<Eigen::Vector2d, 3> unfold_source_patch(
        Face f,
        std::unordered_map<IndexType, Eigen::Vector2d>& positions) const;
};

//! @}

} // namespace pmp
