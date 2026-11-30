/*
** Semi-Lagrangian free, finite-volume upwind transport on a libtess2
** triangle mesh.  Only the per-face concentrations are updated; the
** mesh and its tesselator output are left untouched.
**
** The mesh must come from tessTesselate() with TESS_CONNECTED_POLYGONS,
** polySize 3 and vertexSize 2, so every element is a triangle followed
** by three neighbour element indices (TESS_UNDEF on boundary edges).
*/

#ifndef TESSADVECTION_H
#define TESSADVECTION_H

#include "tesselator.h"

#ifdef __cplusplus
extern "C" {
#endif

// tessAdvect() - Advect per-face concentrations over a triangle mesh.
// Parameters:
//   mesh - tesselator holding a 2D TESS_CONNECTED_POLYGONS triangle mesh.
//   initial - per-face concentration, one finite non-negative value per
//             element, in tessGetElements() order.  Each face starts with
//             mass concentration * area.
//   blocked - optional (may be NULL).  Three flags per face in element
//             order; a non-zero flag on either side of a shared edge
//             forbids flux through that edge.
//   vx, vy - finite transport velocity components.
//   dt - finite, non-negative total duration.  Zero copies initial to out.
//   maxSteps - budget for the number of equal sub-steps.  The required
//             count is max(1, ceil(dt * max_face(outflow rate / area)));
//             if it exceeds maxSteps the call fails without advancing.
//   out - receives the per-face concentrations after transport; may be
//             the same array as initial.  Left untouched on failure.
// Returns:
//   1 on success, 0 on invalid arguments, degenerate mesh (bad adjacency
//   or zero-area face) or an exceeded sub-step budget.
int tessAdvect( TESStesselator* mesh, const double* initial, const unsigned char* blocked,
				double vx, double vy, double dt, unsigned maxSteps, double* out );

#ifdef __cplusplus
};
#endif

#endif // TESSADVECTION_H
