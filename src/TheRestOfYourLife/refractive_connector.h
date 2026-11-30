#ifndef REFRACTIVE_CONNECTOR_H
#define REFRACTIVE_CONNECTOR_H
//==============================================================================================
// Refractive connection sampling for "Ray Tracing: The Rest of Your Life".
//
// Given a Lambertian receiver point and a sample point on a quad area light, this module finds
// the polyline from the receiver to the light point that refracts through zero, one, or two
// planar windows (Snell's law at every window), and evaluates the measurement quantities needed
// to use that polyline for next-event estimation:
//
//   - direction:     the unit direction the connection leaves the receiver,
//   - domega_darea:  the solid angle at the receiver per unit world area at the light endpoint,
//                    including the implicit motion of the window connection points as the light
//                    endpoint moves over the light surface (not a bare 1/distance^2 term),
//   - transmission:  the product of (1 - Schlick) Fresnel transmission factors over all window
//                    crossings, matching the branch probabilities of the dielectric material.
//
// All computation is done in double precision. Only the unique non-grazing transmission
// solution is considered; singular or degenerate connections are rejected (valid == false and
// all numeric fields are zeroed).
//==============================================================================================

#include "rtweekend.h"

#include <vector>


// A finite planar refractive window. The window domain is the parallelogram
// q + a*u + b*v with a,b in [0,1]. eta_before / eta_after are the refractive indices on the
// receiver side and the light side of the interface, respectively (each in [1,2]), in the
// order the windows are traversed from receiver to light.
struct refractive_window {
    point3 q;
    vec3 u;
    vec3 v;
    double eta_before = 1.0;
    double eta_after  = 1.0;
};


struct refractive_connection {
    bool valid = false;
    std::vector<point3> points;     // connection points on the windows, in propagation order
    vec3 direction = vec3(0,0,0);   // unit direction from the receiver toward the first vertex
    double domega_darea = 0.0;      // solid angle at receiver per unit area at the light point
    double transmission = 0.0;      // product of (1 - Schlick) over all window crossings
};


// Solves the refractive connection from `receiver` to `light_point` (a point on the single
// sided quad light whose outward normal is `light_normal`) through `windows` (0 to 2 windows,
// in propagation order). With no windows this reduces to the ordinary area-light geometry
// term cos_light / distance^2. Returns valid == false (with zeroed numeric fields) when no
// non-grazing transmission solution through the finite windows exists.
refractive_connection connect_refractive(
    const point3& receiver,
    const point3& light_point,
    const vec3& light_normal,
    const std::vector<refractive_window>& windows);


#endif
