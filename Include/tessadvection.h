/*
** Concentration-only advection over a fixed libtess2 triangle mesh.
**
** The tessellated rooms and holes are treated as an immutable transport
** grid: mass is exchanged across shared triangle edges using an upwind,
** sub-stepped finite volume scheme. The mesh itself is never modified.
*/
#ifndef TESSADVECTION_H
#define TESSADVECTION_H

#include "tesselator.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
** tessAdvect() - transports per-face concentrations over a connected
** triangle mesh for time dt at constant velocity (vx, vy).
**
** mesh must be the output of a 2D tessellation done with
** TESS_CONNECTED_POLYGONS and polySize 3, so each element stores three
** vertex indices followed by three neighbour indices.
** initial/out hold one concentration value per element; the initial mass
** of a face is its concentration times its area. If blocked is non-null it
** holds three flags per element (one per edge, original element ordering);
** a shared edge is sealed when the flag on either side is non-zero.
** Boundary edges (neighbour TESS_UNDEF) always carry zero flux.
**
** The interval is split into max(1, ceil(dt * max(outflow rate / area)))
** equal sub-steps. Each sub-step moves mass h * edgeFlux * upstream
** concentration, evaluating every edge against the old concentrations
** before any face is updated, so total mass is conserved (sealed domain)
** and concentrations stay non-negative.
**
** Returns 1 and writes the new concentrations to out on success. Returns 0
** on invalid parameters, bad adjacency, zero-area faces or when the
** required sub-step count exceeds maxSteps; in that case out is left
** untouched. out may alias initial. dt == 0 copies initial to out.
*/
int tessAdvect( TESStesselator* mesh, const double* initial, const unsigned char* blocked,
				double vx, double vy, double dt, unsigned maxSteps, double* out );

#ifdef __cplusplus
};
#endif

#endif // TESSADVECTION_H
