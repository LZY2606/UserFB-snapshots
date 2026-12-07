//==============================================================================================
// Refractive connection solver implementation.  See refractive_connector.h.
//==============================================================================================

#include "refractive_connector.h"

#include <algorithm>
#include <cmath>
#include <cstdio>


namespace {

const double kCoordTol      = 1e-9;   // coordinate tolerance for domain checks
const double kResidualTol   = 1e-11;   // Snell tangent residual for a converged root
const double kAngleEps     = 1e-5;   // reject grazing / near-TIR crossings
const double kSingularRatio = 1e-12;   // pivot threshold for the linearised system
const int    kMaxNewtonIter = 80;


struct WindowGeom {
    refractive_window win;
    vec3 n_raw;   // cross(u,v), unnormalised (coordinate conversion uses this)
    vec3 n;       // unit plane normal oriented receiver -> light
    vec3 e1;      // orthonormal tangent basis (e1 x e2 == n)
    vec3 e2;
};


struct Chain {
    int n = 0;
    std::vector<point3> node;   // n+2 nodes: node[0]=receiver, node[1..n]=window points, node[n+1]=light
    std::vector<vec3>   dir;    // n+1 unit segment directions
    std::vector<double> len;   // n+1 segment lengths
};


// Tiny dense matrix (row major) for the <= 4x4 linearised systems.
struct DenseMatrix {
    int rows = 0, cols = 0;
    std::vector<double> a;

    DenseMatrix() {}
    DenseMatrix(int r, int c) : rows(r), cols(c), a(static_cast<size_t>(r) * c, 0.0) {}

    double&       at(int i, int j)       { return a[static_cast<size_t>(i) * cols + j]; }
    double        at(int i, int j) const { return a[static_cast<size_t>(i) * cols + j]; }
};


// Solve A x = b in place-ish (A is copied because elimination mutates it).
bool solve_linear(const DenseMatrix& A_in, const std::vector<double>& b_in,
                  std::vector<double>& x) {
    int n = A_in.rows;
    if (n == 0 || A_in.cols != n || static_cast<int>(b_in.size()) != n) return false;

    DenseMatrix A = A_in;
    std::vector<double> b = b_in;

    for (int col = 0; col < n; ++col) {
        int pivot = col;
        for (int r = col + 1; r < n; ++r)
            if (std::fabs(A.at(r, col)) > std::fabs(A.at(pivot, col))) pivot = r;

        double scale = std::fabs(A.at(pivot, col));
        if (scale < kSingularRatio) return false;
        // Relative pivot check against the largest entry of the column.
        double col_max = 0.0;
        for (int r = 0; r < n; ++r) col_max = std::fmax(col_max, std::fabs(A.at(r, col)));
        if (col_max > 0.0 && scale < kSingularRatio * col_max) return false;

        if (pivot != col) {
            for (int j = 0; j < n; ++j) std::swap(A.at(col, j), A.at(pivot, j));
            std::swap(b[col], b[pivot]);
        }

        for (int r = col + 1; r < n; ++r) {
            double f = A.at(r, col) / A.at(col, col);
            if (f == 0.0) continue;
            A.at(r, col) = 0.0;
            for (int j = col + 1; j < n; ++j) A.at(r, j) -= f * A.at(col, j);
            b[r] -= f * b[col];
        }
    }

    x.assign(n, 0.0);
    for (int i = n - 1; i >= 0; --i) {
        double s = b[i];
        for (int j = i + 1; j < n; ++j) s -= A.at(i, j) * x[j];
        x[i] = s / A.at(i, i);
        if (!std::isfinite(x[i])) return false;
    }
    return true;
}


bool finite_vec(const vec3& v) {
    return std::isfinite(v.x()) && std::isfinite(v.y()) && std::isfinite(v.z());
}


point3 g_point(const WindowGeom& g, double a, double b);


// Build the oriented per-window geometry.  Returns false when a window is degenerate.
bool make_window_geom(const refractive_window& w, const point3& receiver,
                      const point3& light, WindowGeom& g) {
    if (!std::isfinite(w.q.x()) || !std::isfinite(w.q.y()) || !std::isfinite(w.q.z()))
        return false;
    if (!finite_vec(w.u) || !finite_vec(w.v)) return false;
    if (!std::isfinite(w.eta_before) || !std::isfinite(w.eta_after)) return false;
    if (w.eta_before <= 0.0 || w.eta_after <= 0.0) return false;

    vec3 nraw = cross(w.u, w.v);
    double nraw_len = nraw.length();
    if (!(nraw_len > 1e-14)) return false;  // u/v linearly dependent / zero

    vec3 n0 = nraw / nraw_len;
    // Orient the normal toward the light endpoint side; the contract guarantees the
    // plane separates receiver and light in propagation order.
    vec3 n = (dot(n0, light - w.q) >= 0.0) ? n0 : -n0;

    vec3 e1 = unit_vector(w.u);
    if (e1.length_squared() == 0.0 || !finite_vec(e1)) return false;
    vec3 e2 = cross(n, e1);
    double e2_len = e2.length();
    if (!(e2_len > 1e-12)) return false;
    e2 = e2 / e2_len;
    e1 = unit_vector(cross(e2, n));  // re-orthogonalise, keeps e1 x e2 == n

    g.win = w;
    g.n_raw = nraw;
    g.n = n;
    g.e1 = e1;
    g.e2 = e2;
    (void)receiver;
    return true;
}


// Window coordinates (a,b) of a world point using the same inverse as quad::hit.
void point_to_coords(const WindowGeom& g, const point3& p, double& a, double& b) {
    vec3 w = g.n_raw / dot(g.n_raw, g.n_raw);
    vec3 rel = p - g.win.q;
    a = dot(w, cross(rel, g.win.v));
    b = dot(w, cross(g.win.u, rel));
}


// Evaluate the chain for coordinate vector z = (a0,b0,a1,b1,...).
void build_chain(const std::vector<double>& z, const point3& receiver,
                 const point3& light, const std::vector<WindowGeom>& wg, Chain& c) {
    int n = static_cast<int>(wg.size());
    c.n = n;
    c.node.assign(n + 2, receiver);
    c.dir.assign(n + 1, vec3(0, 0, 0));
    c.len.assign(n + 1, 0.0);

    for (int i = 0; i < n; ++i) {
        double a = z[2 * i];
        double b = z[2 * i + 1];
        c.node[i + 1] = g_point(wg[i], a, b);
    }
    c.node[n + 1] = light;

    for (int k = 0; k <= n; ++k) {
        vec3 diff = c.node[k + 1] - c.node[k];
        double l = diff.length();
        c.len[k] = l;
        if (l > 0.0) c.dir[k] = diff / l;
    }
}


point3 g_point(const WindowGeom& g, double a, double b) {
    return g.win.q + (a * g.win.u) + (b * g.win.v);
}


// Tangential Snell residual blocks: F_i = projection of (eb*d_i - ea*d_{i+1})
// onto the window tangent basis.  Zero means vector Snell holds.
void eval_residual(const Chain& c, const std::vector<WindowGeom>& wg,
                   std::vector<double>& f) {
    int n = c.n;
    f.assign(2 * n, 0.0);
    for (int i = 0; i < n; ++i) {
        vec3 g = wg[i].win.eta_before * c.dir[i]
               - wg[i].win.eta_after  * c.dir[i + 1];
        f[2 * i]     = dot(g, wg[i].e1);
        f[2 * i + 1] = dot(g, wg[i].e2);
    }
}


double norm2(const std::vector<double>& f) {
    double s = 0.0;
    for (double x : f) s += x * x;
    return std::sqrt(s);
}


// K(d,len) * v = derivative of unit direction d = (B-A)/len with respect to the
// target point B, applied to vector v:  (I - d d^T) v / len.
vec3 dir_deriv_target_apply(const vec3& d, double len, const vec3& v) {
    return (v - d * dot(d, v)) / len;
}


// Assemble A = dF/dz (2n x 2n) and B = dF/d(alpha,beta) (2n x 2), where the light
// point is L + alpha*t1 + beta*t2 with orthonormal light-plane tangents.
void assemble_jacobian(const Chain& c, const std::vector<WindowGeom>& wg,
                       const vec3& t1, const vec3& t2,
                       DenseMatrix& A, DenseMatrix& B) {
    int n = c.n;
    int m = 2 * n;
    A = DenseMatrix(m, m);
    B = DenseMatrix(m, 2);

    for (int i = 0; i < n; ++i) {
        const WindowGeom& gi = wg[i];
        double eb = gi.win.eta_before;
        double ea = gi.win.eta_after;
        vec3 ev[2] = { gi.e1, gi.e2 };

        for (int rr = 0; rr < 2; ++rr) {
            int row = 2 * i + rr;

            for (int j = 0; j < n; ++j) {
                const WindowGeom& gj = wg[j];
                vec3 cv[2] = { gj.win.u, gj.win.v };
                for (int kk = 0; kk < 2; ++kk) {
                    int col = 2 * j + kk;
                    double entry = 0.0;

                    // X_j = target of segment j (d_j): only block j sees it as target.
                    if (j == i) {
                        // d_i target derivative K_i.
                        vec3 kv = dir_deriv_target_apply(c.dir[i], c.len[i], cv[kk]);
                        entry += eb * dot(ev[rr], kv);

                        // d_{i+1} origin derivative is -K_{i+1}; G has -ea*d_{i+1},
                        // so the combined sign is +ea*K_{i+1}.
                        vec3 ko = dir_deriv_target_apply(c.dir[i + 1], c.len[i + 1], cv[kk]);
                        entry += ea * dot(ev[rr], ko);
                    }

                    // X_{i-1} is the origin of segment i (d_i): d/dX_origin = -K_i.
                    if (i > 0 && j == i - 1) {
                        vec3 kv = dir_deriv_target_apply(c.dir[i], c.len[i], cv[kk]);
                        entry -= eb * dot(ev[rr], kv);
                    }

                    // X_{i+1} is the target of segment i+1 (d_{i+1}): G has -ea*d.
                    if (i + 1 < n && j == i + 1) {
                        vec3 kv = dir_deriv_target_apply(c.dir[i + 1], c.len[i + 1], cv[kk]);
                        entry -= ea * dot(ev[rr], kv);
                    }

                    A.at(row, col) += entry;
                }
            }

            // Light endpoint is the target of the last segment d_n, which is the
            // outgoing segment of interface n-1.
            if (i == n - 1) {
                vec3 k1 = dir_deriv_target_apply(c.dir[i + 1], c.len[i + 1], t1);
                vec3 k2 = dir_deriv_target_apply(c.dir[i + 1], c.len[i + 1], t2);
                B.at(row, 0) = -ea * dot(ev[rr], k1);
                B.at(row, 1) = -ea * dot(ev[rr], k2);
            }
        }
    }
}


// Run damped Newton from z0.  Returns true and fills z_out on convergence.
bool newton_solve(const std::vector<double>& z0, const point3& receiver,
                  const point3& light, const std::vector<WindowGeom>& wg,
                  std::vector<double>& z_out) {
    int m = 2 * static_cast<int>(wg.size());
    std::vector<double> z = z0;
    for (double& x : z) if (!std::isfinite(x)) return false;

    Chain c;
    std::vector<double> f;
    double fnorm = 0.0;

    for (int iter = 0; iter < kMaxNewtonIter; ++iter) {
        build_chain(z, receiver, light, wg, c);
        eval_residual(c, wg, f);
        fnorm = norm2(f);
        if (fnorm < kResidualTol) { z_out = z; return true; }

        vec3 t1(1, 0, 0), t2(0, 1, 0);  // unused for the Newton A assembly
        DenseMatrix A, B;
        assemble_jacobian(c, wg, t1, t2, A, B);

        std::vector<double> rhs(m), delta;
        for (int i = 0; i < m; ++i) rhs[i] = -f[i];
        if (!solve_linear(A, rhs, delta)) return false;

        double step_max = 0.0;
        for (double d : delta) step_max = std::fmax(step_max, std::fabs(d));

        // Backtracking line search on the residual norm.
        double lambda = 1.0;
        bool accepted = false;
        std::vector<double> z_try;
        for (int ls = 0; ls < 40; ++ls) {
            z_try.resize(m);
            for (int i = 0; i < m; ++i) z_try[i] = z[i] + lambda * delta[i];

            Chain c_try;
            std::vector<double> f_try;
            build_chain(z_try, receiver, light, wg, c_try);
            eval_residual(c_try, wg, f_try);
            double ntry = norm2(f_try);

            if (std::isfinite(ntry) && ntry < fnorm * (1.0 - 1e-4 * lambda) + 1e-18) {
                accepted = true;
                break;
            }
            lambda *= 0.5;
        }
        if (!accepted) return false;

        z = z_try;
        if (step_max * lambda < 1e-13 && fnorm < 1e-9) { z_out = z; return true; }
    }

    // Final check after max iterations.
    build_chain(z, receiver, light, wg, c);
    eval_residual(c, wg, f);
    if (norm2(f) < 1e-9) { z_out = z; return true; }
    return false;
}


// Full physical validation of a candidate root: domain, positive lengths, non-grazing
// transmission and an independent scalar Snell re-check.
bool validate_solution(const std::vector<double>& z, const point3& receiver,
                       const point3& light, const std::vector<WindowGeom>& wg,
                       Chain& c_out, double& transmission_out) {
    int n = static_cast<int>(wg.size());
    for (int i = 0; i < n; ++i) {
        double a = z[2 * i], b = z[2 * i + 1];
        if (!std::isfinite(a) || !std::isfinite(b)) return false;
        if (a < -kCoordTol || a > 1.0 + kCoordTol) return false;
        if (b < -kCoordTol || b > 1.0 + kCoordTol) return false;
    }

    build_chain(z, receiver, light, wg, c_out);

    double scale = 1.0;
    scale = std::fmax(scale, (light - receiver).length());
    for (const WindowGeom& g : wg) {
        scale = std::fmax(scale, g.win.u.length());
        scale = std::fmax(scale, g.win.v.length());
    }
    double min_len = 1e-12 * scale;

    for (int k = 0; k <= n; ++k)
        if (!(c_out.len[k] > min_len)) return false;

    double transmission = 1.0;
    for (int i = 0; i < n; ++i) {
        const WindowGeom& g = wg[i];
        double ci = dot(c_out.dir[i], g.n);
        double co = dot(c_out.dir[i + 1], g.n);
        if (ci < kAngleEps || co < kAngleEps) return false;  // grazing / wrong side

        double si = std::sqrt(std::fmax(0.0, 1.0 - ci * ci));
        double so = std::sqrt(std::fmax(0.0, 1.0 - co * co));

        // Independent scalar Snell check: eta_before*sin(theta_in) == eta_after*sin(theta_out).
        double lhs = g.win.eta_before * si;
        double rhs = g.win.eta_after  * so;
        double tol = 1e-7 * std::fmax(1.0, std::fmax(lhs, rhs));
        if (std::fabs(lhs - rhs) > tol) return false;

        // Transmitted branch must be physically reachable (no total internal reflection).
        if (g.win.eta_before * si > g.win.eta_after * (1.0 - 1e-10)) return false;

        double ratio = g.win.eta_before / g.win.eta_after;
        double f = refractive_schlick_reflectance(ci, ratio);
        if (!std::isfinite(f) || f < 0.0 || f > 1.0) return false;
        transmission *= (1.0 - f);
        if (!(transmission > 0.0)) return false;
    }

    transmission_out = transmission;
    return true;
}


// Compute domega_receiver / dA_light for the validated root via implicit
// differentiation of the Snell system.
bool compute_jacobian(const std::vector<double>& z, const Chain& c,
                      const point3& receiver, const vec3& light_normal,
                      const std::vector<WindowGeom>& wg, double& j_out) {
    int n = static_cast<int>(wg.size());
    vec3 nl = unit_vector(light_normal);
    if (!finite_vec(nl) || nl.length_squared() == 0.0) return false;

    vec3 ref = (std::fabs(nl.x()) > 0.9) ? vec3(0, 1, 0) : vec3(1, 0, 0);
    vec3 t1 = unit_vector(cross(ref, nl));
    vec3 t2 = cross(nl, t1);
    t2 = t2 / t2.length();

    double j = 0.0;

    if (n == 0) {
        // Direct segment receiver -> light: J = |(I-d d^T) t1/len x (I-d d^T) t2/len|.
        vec3 d = c.dir[0];
        double len = c.len[0];
        vec3 da = dir_deriv_target_apply(d, len, t1);
        vec3 db = dir_deriv_target_apply(d, len, t2);
        j = cross(da, db).length();
    } else {
        DenseMatrix A, B;
        assemble_jacobian(c, wg, t1, t2, A, B);

        int m = 2 * n;
        std::vector<double> rhs0(m), rhs1(m), dz_a, dz_b;
        for (int i = 0; i < m; ++i) { rhs0[i] = B.at(i, 0); rhs1[i] = B.at(i, 1); }

        std::vector<double> dzd_alpha, dzd_beta;
        if (!solve_linear(A, rhs0, dzd_alpha)) return false;
        if (!solve_linear(A, rhs1, dzd_beta)) return false;
        // z = z(L);  A dz + B dL = 0  ->  dz/d(alpha,beta) = -A^-1 B.
        for (double& x : dzd_alpha) x = -x;
        for (double& x : dzd_beta)  x = -x;

        // d(d_0)/dz: the first departure direction only depends on window point X_0.
        vec3 d0 = c.dir[0];
        double len0 = c.len[0];
        const WindowGeom& g0 = wg[0];

        vec3 dd_alpha(0, 0, 0), dd_beta(0, 0, 0);
        for (int kk = 0; kk < 2; ++kk) {
            vec3 cv = (kk == 0) ? g0.win.u : g0.win.v;
            vec3 dd_dcoord = dir_deriv_target_apply(d0, len0, cv);  // d d0 / d X0 applied to coord vector
            int col = kk;  // window 0 coordinates are columns 0,1
            dd_alpha += dd_dcoord * dzd_alpha[col];
            dd_beta  += dd_dcoord * dzd_beta[col];
        }
        // Other window coordinates influence d0 only through the solved z; the chain
        // linearisation already captured that in dzd_alpha/beta above, but d0 itself has
        // no direct derivative w.r.t. X_j (j>0).  The loop over columns 0,1 is therefore
        // the complete direct contribution; the implicit coupling lives in dzd_*.
        (void)z;
        j = cross(dd_alpha, dd_beta).length();
    }

    if (!std::isfinite(j) || j <= 0.0) return false;
    j_out = j;
    return true;
}


std::vector<std::vector<double>> initial_guesses(const point3& receiver,
                                                  const point3& light,
                                                  const std::vector<WindowGeom>& wg) {
    int n = static_cast<int>(wg.size());
    std::vector<std::vector<double>> starts;

    // (1) Straight R->L line intersection with every plane (coordinate conversion).
    {
        std::vector<double> z(2 * n, 0.5);
        bool ok = true;
        for (int i = 0; i < n; ++i) {
            const WindowGeom& g = wg[i];
            vec3 rl = light - receiver;
            double denom = dot(rl, g.n);
            if (std::fabs(denom) < 1e-14) { ok = false; break; }
            double t = dot(g.win.q - receiver, g.n) / denom;
            point3 x = receiver + t * rl;
            double a, b;
            point_to_coords(g, x, a, b);
            z[2 * i] = a;
            z[2 * i + 1] = b;
        }
        if (ok) starts.push_back(z);
    }

    // (2) Domain centre.
    starts.push_back(std::vector<double>(2 * n, 0.5));

    if (n == 1) {
        // Coarse grid for the single-window case to detect alternate roots.
        double vals[3] = { 0.15, 0.5, 0.85 };
        for (double a : vals)
            for (double b : vals) {
                std::vector<double> z(2);
                z[0] = a; z[1] = b;
                starts.push_back(z);
            }
    } else if (n == 2) {
        // Perturb the straight-line guess around for the two-window case.
        if (!starts.empty()) {
            std::vector<double> base = starts[0];
            double shifts[4] = { -0.25, -0.1, 0.1, 0.25 };
            for (double s : shifts) {
                std::vector<double> z = base;
                for (int i = 0; i < 4; ++i) z[i] += s;
                starts.push_back(z);
            }
            std::vector<double> z2 = base;
            z2[0] += 0.2; z2[1] -= 0.2; z2[2] -= 0.2; z2[3] += 0.2;
            starts.push_back(z2);
        }
    }
    return starts;
}


bool same_root(const std::vector<double>& a, const std::vector<double>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::fabs(a[i] - b[i]) > 1e-6) return false;
    return true;
}


refractive_connection failed_connection() {
    refractive_connection c;
    c.valid = false;
    c.points.clear();
    c.direction = vec3(0, 0, 0);
    c.domega_darea = 0.0;
    c.transmission = 0.0;
    return c;
}

}  // namespace


refractive_connection connect_refractive(
    const point3&                       receiver,
    const point3&                       light_point,
    const vec3&                         light_normal,
    const std::vector<refractive_window>& windows
) {
    if (!finite_vec(receiver) || !finite_vec(light_point) || !finite_vec(light_normal))
        return failed_connection();
    if (light_normal.length_squared() <= 1e-20) return failed_connection();

    // The feature scope is zero to two windows; the solver itself is generic for any
    // number of planar interfaces.

    // Empty chain: ordinary area-light geometry term.
    if (windows.empty()) {
        vec3 diff = light_point - receiver;
        double r2 = diff.length_squared();
        if (!(r2 > 1e-24)) return failed_connection();
        vec3 d = diff / std::sqrt(r2);
        vec3 nl = unit_vector(light_normal);
        double j = std::fabs(dot(nl, receiver - light_point)) / (r2 * std::sqrt(r2));
        if (!std::isfinite(j) || j <= 0.0) return failed_connection();

        refractive_connection c;
        c.valid = true;
        c.points.clear();
        c.direction = d;
        c.domega_darea = j;
        c.transmission = 1.0;
        return c;
    }

    std::vector<WindowGeom> wg;
    wg.reserve(windows.size());
    for (const refractive_window& w : windows) {
        WindowGeom g;
        if (!make_window_geom(w, receiver, light_point, g)) return failed_connection();
        wg.push_back(g);
    }

    std::vector<std::vector<double>> starts = initial_guesses(receiver, light_point, wg);

    struct Candidate { std::vector<double> z; Chain chain; double transmission; double jacobian; };
    std::vector<Candidate> candidates;

    for (const std::vector<double>& z0 : starts) {
        std::vector<double> z;
        if (!newton_solve(z0, receiver, light_point, wg, z)) continue;

        // Snap tiny boundary overshoots into the domain before validation.
        for (double& x : z) {
            if (x >= -kCoordTol && x < 0.0) x = 0.0;
            if (x > 1.0 && x <= 1.0 + kCoordTol) x = 1.0;
        }

        Chain chain;
        double transmission = 0.0;
        if (!validate_solution(z, receiver, light_point, wg, chain, transmission)) continue;

        double jacobian = 0.0;
        if (!compute_jacobian(z, chain, receiver, light_normal, wg, jacobian)) continue;

        bool duplicate = false;
        for (const Candidate& cand : candidates)
            if (same_root(cand.z, z)) { duplicate = true; break; }
        if (!duplicate) candidates.push_back({ z, chain, transmission, jacobian });
    }

    // The contract asks for the unique non-grazing transmitted solution; ambiguous
    // roots or no root are both reported as failure (singular connections may reject).
    if (candidates.empty()) return failed_connection();
    if (candidates.size() > 1) return failed_connection();

    const Candidate& best = candidates[0];
    refractive_connection c;
    c.valid = true;
    c.points.clear();
    for (int i = 0; i < wg.size(); ++i) c.points.push_back(best.chain.node[i + 1]);
    c.direction = best.chain.dir[0];
    c.domega_darea = best.jacobian;
    c.transmission = best.transmission;
    if (!finite_vec(c.direction) || c.direction.length_squared() < 0.5) return failed_connection();
    return c;
}
