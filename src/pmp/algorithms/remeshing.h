// Copyright 2011-2020 the Polygon Mesh Processing Library developers.
// SPDX-License-Identifier: MIT

#pragma once

#include "pmp/surface_mesh.h"

namespace pmp {

//! \brief Perform uniform remeshing.
//! \details Performs incremental remeshing based
//! on edge collapse, split, flip, and tangential relaxation.
//! See \cite botsch_2004_remeshing and \cite dunyach_2013_adaptive for details.
//! \param mesh The input mesh, modified in place.
//! \param edge_length The target edge length.
//! \param iterations The number of iterations
//! \param use_projection Use back-projection to the input surface.
//! \pre Input mesh needs to be a triangle mesh.
//! \throw InvalidInputException if the input precondition is violated.
//! \ingroup algorithms
void uniform_remeshing(SurfaceMesh& mesh, Scalar edge_length,
                       unsigned int iterations = 10,
                       bool use_projection = true);

//! \brief Perform adaptive remeshing.
//! \details Performs incremental remeshing based
//! on edge collapse, split, flip, and tangential relaxation.
//! See \cite botsch_2004_remeshing and \cite dunyach_2013_adaptive for details.
//! \param mesh The input mesh, modified in place.
//! \param min_edge_length The minimum edge length.
//! \param max_edge_length The maximum edge length.
//! \param approx_error The maximum approximation error.
//! \param iterations The number of iterations.
//! \param use_projection Use back-projection to the input surface.
//! \pre Input mesh needs to be a triangle mesh.
//! \throw InvalidInputException if the input precondition is violated.
//! \ingroup algorithms
void adaptive_remeshing(SurfaceMesh& mesh, Scalar min_edge_length,
                        Scalar max_edge_length, Scalar approx_error,
                        unsigned int iterations = 10,
                        bool use_projection = true);

//! \brief Perform anisotropic, tensor-driven remeshing.
//! \details Incremental remeshing driven by a symmetric positive definite
//! metric tensor field stored in the vertex property \c "v:metric" as
//! Matrix<Scalar,3,3> values, expressed in world coordinates. The metric
//! length of an edge \f$ d \f$ is
//! \f$ \sqrt{d^T ((M_0+M_1)/2) d} \f$: edges longer than \c 4/3 are split,
//! edges shorter than \c 4/5 are considered for collapse.
//!
//! The input mesh and its tensor field are frozen at the beginning of the
//! call into a reference surface. New and moved vertices are projected onto
//! this reference surface and their metrics are interpolated from the
//! reference triangle containing them using barycentric coordinates, and
//! written back to \c "v:metric". The reference surface is never replaced by
//! the repeatedly interpolated current mesh.
//!
//! Edge flips are accepted only if they strictly improve the worst metric
//! quality of the two incident triangles; tangential smoothing minimizes the
//! sum of squared metric edge lengths using the frozen neighbor field, and
//! every geometric edit is rejected if it would create a degenerate or
//! inverted face. Boundary and feature polylines (including \c "v:selected",
//! \c "v:feature" and \c "e:feature" constraints) are preserved.
//! \param mesh The input mesh, modified in place. Must provide a \c "v:metric"
//! vertex property of finite, symmetric positive definite 3x3 matrices.
//! \param iterations The number of iterations. With zero iterations only the
//! input validation is performed, without changing topology, coordinates or
//! properties.
//! \pre Input mesh needs to be a triangle mesh with a valid \c "v:metric".
//! \throw InvalidInputException if the input precondition is violated.
//! \ingroup algorithms
void anisotropic_remeshing(SurfaceMesh& mesh,
                           unsigned int iterations = 10);

} // namespace pmp
