#include "refractive_connector.h"

#include <cmath>


namespace {

// Grazing connections (cosine of any involved angle below this) are rejected as singular.
const double kMinCos = 1e-6;
// Minimum segment length along the polyline.
const double kMinSegment = 1e-9;
// Tolerance for the [0,1] window domain test.
const double kDomainTol = 1e-9;


vec3 window_normal(const refractive_window& w) {
    return unit_vector(cross(w.u, w.v));
}


// Planar (a,b) coordinates of p in the window frame q + a*u + b*v.
void window_coords(const refractive_window& w, const point3& p, double& a, double& b) {
    vec3 pq = p - w.q;
    double guu = dot(w.u, w.u);
    double guv = dot(w.u, w.v);
    double gvv = dot(w.v, w.v);
    double det = guu*gvv - guv*guv;
    double ra = dot(pq, w.u);
    double rb = dot(pq, w.v);
    a = (ra*gvv - rb*guv) / det;
    b = (rb*guu - ra*guv) / det;
}


bool window_contains(const refractive_window& w, const point3& p) {
    double a, b;
    window_coords(w, p, a, b);
    return a >= -kDomainTol && a <= 1.0 + kDomainTol
        && b >= -kDomainTol && b <= 1.0 + kDomainTol;
}


// Schlick reflectance, identical to dielectric::reflectance in material.h.
double schlick_reflectance(double cosine, double eta_ratio) {
    double r0 = (1.0 - eta_ratio) / (1.0 + eta_ratio);
    r0 *= r0;
    return r0 + (1.0 - r0) * std::pow(1.0 - cosine, 5);
}


// A unit vector perpendicular to the (unit) vector v.
vec3 any_perp(const vec3& v) {
    vec3 a = (std::fabs(v.x()) < 0.9) ? vec3(1,0,0) : vec3(0,1,0);
    return unit_vector(cross(v, a));
}


// Refraction through a plane, returning the crossing point. `m` is the unit plane normal
// oriented toward the receiver side; the receiver must be strictly on the positive side and
// the target strictly on the negative side. Solves the 1D Snell root problem along the line
// joining the projections of the two endpoints with a safeguarded Newton iteration.
bool solve_window_point(const point3& receiver, const point3& target,
                        const point3& q, const vec3& m,
                        double eta_before, double eta_after, point3& out) {
    double sR = dot(receiver - q, m);
    double sL = dot(target - q, m);
    if (sR <= 0.0 || sL >= 0.0)
        return false;   // the plane does not separate the endpoints

    point3 projR = receiver - sR*m;
    point3 projL = target   - sL*m;
    vec3 span = projL - projR;
    double D = span.length();

    if (D < 1e-13) {
        out = projR;    // normal incidence
        return true;
    }

    double hR = sR;
    double hL = -sL;

    // f(x) = eta_before * sin(theta_in) - eta_after * sin(theta_out), monotonically
    // increasing on [0,D] with f(0) <= 0 <= f(D): a unique root exists.
    auto f = [&](double x) {
        double s_in  = eta_before * x       / std::sqrt(x*x + hR*hR);
        double s_out = eta_after  * (D - x) / std::sqrt((D-x)*(D-x) + hL*hL);
        return s_in - s_out;
    };

    double lo = 0.0, hi = D;
    double x = D * hR / (hR + hL);   // straight-line crossing as the initial guess
    for (int it = 0; it < 200; it++) {
        double fx = f(x);
        if (std::fabs(fx) < 1e-14 * (eta_before + eta_after))
            break;
        double d_in  = hR*hR / std::pow(x*x + hR*hR, 1.5);
        double d_out = hL*hL / std::pow((D-x)*(D-x) + hL*hL, 1.5);
        double dfx = eta_before*d_in + eta_after*d_out;
        if (fx > 0.0) hi = x; else lo = x;
        double xn = x - fx/dfx;
        if (xn <= lo || xn >= hi)
            xn = 0.5 * (lo + hi);
        x = xn;
    }

    out = projR + (x / D) * span;
    return true;
}


// Solid angle at the receiver per unit light area for a solved chain, including the implicit
// motion of every window connection point as the light endpoint moves. Propagates ray
// differentials for two orthonormal perturbations of the initial direction through the plane
// intersections and refractions of the solved path, then measures the area they span on the
// light plane.
//
//   verts:   receiver, window points..., light point          (size nwin+2)
//   normals: oriented window normals (against propagation), then the unit light normal
//   ratios:  eta_before/eta_after per window                  (size nwin)
bool chain_domega_darea(const std::vector<point3>& verts,
                        const std::vector<vec3>& normals,
                        const std::vector<double>& ratios,
                        double& result) {
    size_t nwin = ratios.size();
    size_t nseg = verts.size() - 1;

    std::vector<vec3> d(nseg);
    std::vector<double> t(nseg);
    for (size_t i = 0; i < nseg; i++) {
        d[i] = verts[i+1] - verts[i];
        t[i] = d[i].length();
        if (t[i] < kMinSegment)
            return false;
        d[i] /= t[i];
    }

    vec3 a0 = any_perp(d[0]);
    vec3 b0 = cross(d[0], a0);
    vec3 b1 = any_perp(normals[nwin]);
    vec3 b2 = cross(normals[nwin], b1);

    double j[2][2];
    for (int k = 0; k < 2; k++) {
        vec3 dx(0,0,0);                 // receiver is fixed
        vec3 dd = (k == 0) ? a0 : b0;   // unit perturbation of the initial direction
        for (size_t i = 0; i < nseg; i++) {
            const vec3& m = normals[i];  // plane at the end of segment i
            double denom = dot(m, d[i]);
            double dt = -(dot(m, dx) + t[i]*dot(m, dd)) / denom;
            dx = dx + t[i]*dd + dt*d[i];
            if (i < nwin) {
                // Differential of d_out = ratio*d_in + (ratio*cos_i - cos_t)*m.
                double ratio = ratios[i];
                double ci  = -dot(d[i], m);
                double ct  = -dot(d[i+1], m);
                double dci = -dot(dd, m);
                double dct = (ratio*ratio*ci/ct) * dci;
                dd = ratio*dd + (ratio*dci - dct)*m;
            }
        }
        j[0][k] = dot(dx, b1);
        j[1][k] = dot(dx, b2);
    }

    double det = j[0][0]*j[1][1] - j[0][1]*j[1][0];
    if (!(std::fabs(det) > 1e-14))
        return false;
    result = 1.0 / std::fabs(det);
    return true;
}


bool connect_no_window(const point3& receiver, const point3& light, const vec3& light_n,
                       refractive_connection& conn) {
    vec3 d = light - receiver;
    double t = d.length();
    if (t < kMinSegment)
        return false;
    d /= t;
    double cos_l = -dot(d, light_n);
    if (cos_l < kMinCos)
        return false;
    conn.direction = d;
    conn.domega_darea = cos_l / (t*t);
    conn.transmission = 1.0;
    return true;
}


bool connect_one_window(const point3& receiver, const point3& light, const vec3& light_n,
                        const refractive_window& w, refractive_connection& conn) {
    vec3 n = window_normal(w);
    if (dot(receiver - w.q, n) < 0.0)
        n = -n;   // orient toward the receiver side

    point3 p;
    if (!solve_window_point(receiver, light, w.q, n, w.eta_before, w.eta_after, p))
        return false;
    if (!window_contains(w, p))
        return false;

    vec3 d0 = p - receiver;
    vec3 d1 = light - p;
    double t0 = d0.length();
    double t1 = d1.length();
    if (t0 < kMinSegment || t1 < kMinSegment)
        return false;
    d0 /= t0;
    d1 /= t1;

    double cos_i = -dot(d0, n);
    double cos_t = -dot(d1, n);
    double cos_l = -dot(d1, light_n);
    if (cos_i < kMinCos || cos_t < kMinCos || cos_l < kMinCos)
        return false;

    std::vector<point3> verts;
    verts.push_back(receiver);
    verts.push_back(p);
    verts.push_back(light);
    std::vector<vec3> normals;
    normals.push_back(n);
    normals.push_back(light_n);
    std::vector<double> ratios;
    ratios.push_back(w.eta_before / w.eta_after);

    double domega;
    if (!chain_domega_darea(verts, normals, ratios, domega))
        return false;

    conn.points.push_back(p);
    conn.direction = d0;
    conn.domega_darea = domega;
    conn.transmission = 1.0 - schlick_reflectance(cos_i, ratios[0]);
    return true;
}


bool connect_two_windows(const point3& receiver, const point3& light, const vec3& light_n,
                         const refractive_window& w0, const refractive_window& w1,
                         refractive_connection& conn) {
    vec3 n0 = window_normal(w0);
    if (dot(receiver - w0.q, n0) < 0.0)
        n0 = -n0;
    vec3 n1 = window_normal(w1);
    if (dot(receiver - w1.q, n1) < 0.0)
        n1 = -n1;

    // Each plane must separate the endpoints.
    if (dot(receiver - w0.q, n0) <= 0.0 || dot(light - w0.q, n0) >= 0.0)
        return false;
    if (dot(receiver - w1.q, n1) <= 0.0 || dot(light - w1.q, n1) >= 0.0)
        return false;

    double ratio0 = w0.eta_before / w0.eta_after;
    double ratio1 = w1.eta_before / w1.eta_after;

    // Forward trace: from the receiver along dir0, refracting at both window planes.
    auto trace = [&](const vec3& dir0, point3& p1, vec3& d1, point3& p2, vec3& d2) -> bool {
        double denom0 = dot(dir0, n0);
        if (std::fabs(denom0) < 1e-12)
            return false;
        double t1 = dot(w0.q - receiver, n0) / denom0;
        if (t1 <= 0.0)
            return false;
        p1 = receiver + t1*dir0;
        double ci0 = -dot(dir0, n0);
        if (ci0 <= 0.0 || ratio0*ratio0*(1.0 - ci0*ci0) >= 1.0)
            return false;   // total internal reflection
        d1 = refract(dir0, n0, ratio0);

        double denom1 = dot(d1, n1);
        if (std::fabs(denom1) < 1e-12)
            return false;
        double t2 = dot(w1.q - p1, n1) / denom1;
        if (t2 <= 0.0)
            return false;
        p2 = p1 + t2*d1;
        double ci1 = -dot(d1, n1);
        if (ci1 <= 0.0 || ratio1*ratio1*(1.0 - ci1*ci1) >= 1.0)
            return false;   // total internal reflection
        d2 = refract(d1, n1, ratio1);
        return true;
    };

    // Initial guess: the single-window solution through the first window.
    point3 p_guess;
    vec3 dir0;
    if (solve_window_point(receiver, light, w0.q, n0, w0.eta_before, w0.eta_after, p_guess)
        && (p_guess - receiver).length() > kMinSegment)
        dir0 = unit_vector(p_guess - receiver);
    else
        dir0 = unit_vector(light - receiver);

    // Newton iteration on the initial direction; the residual is the component of
    // (light - p2) perpendicular to the outgoing direction d2.
    double scale = (light - receiver).length();
    point3 p1, p2;
    vec3 d1, d2;
    bool converged = false;
    for (int it = 0; it < 100 && !converged; it++) {
        if (!trace(dir0, p1, d1, p2, d2))
            return false;
        vec3 res = light - p2;
        vec3 a2 = any_perp(d2);
        vec3 b2 = cross(d2, a2);
        double ra = dot(res, a2);
        double rb = dot(res, b2);
        double tol = 1e-10 * (scale > 1.0 ? scale : 1.0);
        if (std::fabs(ra) < tol && std::fabs(rb) < tol) {
            converged = true;
            break;
        }

        vec3 a0 = any_perp(dir0);
        vec3 b0 = cross(dir0, a0);
        const double h = 1e-7;
        double j[2][2];
        for (int k = 0; k < 2; k++) {
            vec3 dp = unit_vector(dir0 + h*((k == 0) ? a0 : b0));
            point3 q1, q2;
            vec3 e1, e2;
            if (!trace(dp, q1, e1, q2, e2))
                return false;
            vec3 res2 = light - q2;
            j[0][k] = (dot(res2, a2) - ra) / h;
            j[1][k] = (dot(res2, b2) - rb) / h;
        }
        double det = j[0][0]*j[1][1] - j[0][1]*j[1][0];
        if (std::fabs(det) < 1e-14)
            return false;
        double alpha = (-ra*j[1][1] + j[0][1]*rb) / det;
        double beta  = (-j[0][0]*rb + ra*j[1][0]) / det;

        // Take the Newton step, backtracking if the trace breaks down.
        double step = 1.0;
        bool accepted = false;
        for (int ls = 0; ls < 30 && !accepted; ls++) {
            vec3 cand = unit_vector(dir0 + step*(alpha*a0 + beta*b0));
            point3 q1, q2;
            vec3 e1, e2;
            if (trace(cand, q1, e1, q2, e2)) {
                dir0 = cand;
                accepted = true;
            } else {
                step *= 0.5;
            }
        }
        if (!accepted)
            return false;
    }
    if (!converged)
        return false;

    // Final validation of the converged chain.
    if (!trace(dir0, p1, d1, p2, d2))
        return false;
    vec3 res = light - p2;
    vec3 perp = res - dot(res, d2)*d2;
    if (perp.length() > 1e-7 * (scale > 1.0 ? scale : 1.0))
        return false;
    double t3 = dot(light - p2, d2);
    if (t3 < kMinSegment)
        return false;
    if ((p1 - receiver).length() < kMinSegment || (p2 - p1).length() < kMinSegment)
        return false;
    if (!window_contains(w0, p1) || !window_contains(w1, p2))
        return false;
    // Propagation order: p1 must lie on the receiver side of plane 1 and p2 beyond plane 0.
    if (dot(p1 - w1.q, n1) <= 0.0 || dot(p2 - w0.q, n0) >= 0.0)
        return false;

    double ci0 = -dot(dir0, n0);
    double ct0 = -dot(d1, n0);
    double ci1 = -dot(d1, n1);
    double ct1 = -dot(d2, n1);
    double cos_l = -dot(d2, light_n);
    if (ci0 < kMinCos || ct0 < kMinCos || ci1 < kMinCos || ct1 < kMinCos || cos_l < kMinCos)
        return false;

    std::vector<point3> verts;
    verts.push_back(receiver);
    verts.push_back(p1);
    verts.push_back(p2);
    verts.push_back(light);
    std::vector<vec3> normals;
    normals.push_back(n0);
    normals.push_back(n1);
    normals.push_back(light_n);
    std::vector<double> ratios;
    ratios.push_back(ratio0);
    ratios.push_back(ratio1);

    double domega;
    if (!chain_domega_darea(verts, normals, ratios, domega))
        return false;

    conn.points.push_back(p1);
    conn.points.push_back(p2);
    conn.direction = dir0;
    conn.domega_darea = domega;
    conn.transmission = (1.0 - schlick_reflectance(ci0, ratio0))
                      * (1.0 - schlick_reflectance(ci1, ratio1));
    return true;
}


}  // namespace


refractive_connection connect_refractive(const point3& receiver, const point3& light_point,
                                         const vec3& light_normal,
                                         const std::vector<refractive_window>& windows) {
    refractive_connection conn;   // zero-initialized numeric fields, valid == false

    if (windows.size() > 2)
        return conn;

    double nl = light_normal.length();
    if (nl < 1e-12)
        return conn;
    vec3 light_n = light_normal / nl;

    for (const auto& w : windows) {
        if (!(w.eta_before >= 1.0 && w.eta_before <= 2.0))
            return conn;
        if (!(w.eta_after >= 1.0 && w.eta_after <= 2.0))
            return conn;
        if (cross(w.u, w.v).length() < 1e-12)
            return conn;   // u/v must be linearly independent
    }

    bool ok = false;
    if (windows.empty())
        ok = connect_no_window(receiver, light_point, light_n, conn);
    else if (windows.size() == 1)
        ok = connect_one_window(receiver, light_point, light_n, windows[0], conn);
    else
        ok = connect_two_windows(receiver, light_point, light_n, windows[0], windows[1], conn);

    if (ok)
        conn.valid = true;
    return conn;
}
