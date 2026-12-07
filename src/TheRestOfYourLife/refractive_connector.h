#ifndef REFRACTIVE_CONNECTOR_H
#define REFRACTIVE_CONNECTOR_H
//==============================================================================================
// Refractive connection through zero, one or two finite planar windows.
//
// Given a fixed receiver point (a Lambert shading point) and a sampled point on a
// single-sided constant-emission quad light, connect_refractive() solves the polyline
//
//     receiver -> X_0 -> ... -> X_{n-1} -> light_point
//
// where X_i lies on the finite window
//
//     X_i = q_i + a_i * u_i + b_i * v_i,   a_i,b_i in [0,1]
//
// and every crossing satisfies Snell's law for the window's eta_before/eta_after pair.
// The returned domega_darea is the exact scalar Jacobian d(omega at receiver)/d(area on
// the light) of the solved map, including the implicit movement of every window point
// when the light endpoint moves.  transmission is the product of the per-interface
// (1 - Schlick) branch probabilities, matching the white dielectric transport used by
// material.h (no extra eta^2 factor).
//
// All computation is double precision and C++11 standard library only.
//==============================================================================================

#include "rtweekend.h"
#include "hittable.h"

#include <vector>


// One finite refracting window: the planar patch q + a*u + b*v with a,b in [0,1].
// Propagation order (receiver -> light) is the order in which the windows are listed;
// every window plane separates the receiver and the light endpoint.
struct refractive_window {
    point3 q;
    vec3   u;
    vec3   v;
    double eta_before;  // index on the receiver/previous-segment side of this plane
    double eta_after;   // index on the light/next-segment side of this plane
};


// Result of connect_refractive().  On failure valid is false and every numeric field is
// zeroed (points is empty).
struct refractive_connection {
    bool                  valid = false;
    std::vector<point3>   points;          // window crossing points, receiver -> light order
    vec3                  direction;       // unit direction leaving the receiver
    double                domega_darea;    // d omega_receiver / d A_light (>= 0)
    double                transmission;    // product of (1 - Schlick) over the interfaces
};


// Solve the unique non-grazing transmitted connection.  Returns valid == false when no
// in-domain solution exists, the chain is singular/ambiguous, or an input is unusable.
refractive_connection connect_refractive(
    const point3&                       receiver,
    const point3&                       light_point,
    const vec3&                         light_normal,
    const std::vector<refractive_window>& windows
);


// Schlick Fresnel reflectance, identical in form to dielectric::reflectance() in
// material.h.  cosine is the cosine of the incident angle measured against the normal
// oriented along propagation; eta_ratio is eta_before / eta_after.
inline double refractive_schlick_reflectance(double cosine, double eta_ratio) {
    double c = cosine;
    if (c < 0.0) c = 0.0;
    if (c > 1.0) c = 1.0;
    double r0 = (1.0 - eta_ratio) / (1.0 + eta_ratio);
    r0 = r0 * r0;
    return r0 + (1.0 - r0) * std::pow(1.0 - c, 5.0);
}


// Density of the cosine-continuation strategy expressed w.r.t. light area for an
// already solved connection: the receiver cosine pdf (per receiver solid angle) times
// the connection Jacobian (domega/darea) times the discrete all-transmission branch
// probability.  This is the continuation-side pdf used by the balance MIS in camera.
inline double refractive_continuation_area_pdf(
    const refractive_connection& connection,
    const vec3&                   receiver_normal
) {
    if (!connection.valid) return 0.0;
    double cos_receiver = dot(receiver_normal, connection.direction);
    if (cos_receiver <= 0.0) return 0.0;
    return (cos_receiver / pi) * connection.domega_darea * connection.transmission;
}


// Test one open segment A -> B against the original world.hit at the shared ray time.
// A small endpoint margin excludes both endpoints: the surface at the start (the
// receiver itself or the previous window) and the designated far endpoint (the target
// window for a window-ending segment, the quad light for the final segment) are never
// counted as occlusion.  The window geometry stays inside `world`; it is only allowed
// at the endpoint of the segment that ends on it.  Returns true when the open segment
// is unobstructed.
inline bool refractive_open_segment_visible(
    const point3& A, const point3& B, double time, const hittable& world
) {
    vec3 diff = B - A;
    double len = diff.length();
    if (!(len > 1e-12)) return false;
    vec3 dir = diff / len;
    double margin = 1e-6 * std::fmax(1.0, len);
    if (len <= 2.0 * margin) return false;

    hit_record rec;
    ray segment_ray(A, dir, time);
    return !world.hit(segment_ray, interval(margin, len - margin), rec);
}


// Visibility of every segment of a solved connection:
// receiver -> connection.points[i] -> ... -> light_point.
inline bool refractive_connection_visible(
    const point3& receiver,
    const point3& light_point,
    const refractive_connection& connection,
    double time,
    const hittable& world
) {
    if (!connection.valid) return false;

    std::vector<point3> nodes;
    nodes.reserve(connection.points.size() + 2);
    nodes.push_back(receiver);
    for (const point3& p : connection.points) nodes.push_back(p);
    nodes.push_back(light_point);

    for (size_t i = 0; i + 1 < nodes.size(); ++i) {
        if (!refractive_open_segment_visible(nodes[i], nodes[i + 1], time, world))
            return false;
    }
    return true;
}


// Read the emitted radiance at the light endpoint is done by camera (which has the
// complete material type); the geometry/visibility helpers above only need hittable.h.


// Inverse patch coordinates of p relative to a window descriptor (same construction
// as quad::hit).  Returns true when p lies on the finite patch up to a small tolerance.
inline bool refractive_point_in_window(
    const refractive_window& window, const point3& p,
    double coord_tol = 1e-6
) {
    vec3 nraw = cross(window.u, window.v);
    double nraw2 = dot(nraw, nraw);
    if (!(nraw2 > 1e-20)) return false;
    vec3 w = nraw / nraw2;
    vec3 rel = p - window.q;
    double a = dot(w, cross(rel, window.v));
    double b = dot(w, cross(window.u, rel));
    return a >= -coord_tol && a <= 1.0 + coord_tol &&
           b >= -coord_tol && b <= 1.0 + coord_tol;
}


#endif
