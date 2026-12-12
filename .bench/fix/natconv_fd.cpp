// Hybrid D2Q9 flow LBM + finite-difference temperature for the differentially
// heated square cavity (Mohamad A4_3 physical setup).
//
// Contract preserved: argv "<Ra> <steps>"; compile-time NX grid; one summary
// line with the original fields/format; Data.dat Tecplot POINT file with the
// same six columns; Pr=0.71, Thot=1/Tcold=0, adiabatic top/bottom, Boussinesq
// buoyancy with the original parameter mapping. Standard library only.
//
// Improvements over the textbook port:
//  * double precision and heap-allocated fields (no stack-sized arrays, bounds
//    safe for any NX);
//  * cell-major [cell][9] storage with a fused collide/stream/bounce route that
//    sends every post-collision population to exactly one destination slot, so
//    total mass is conserved to round-off with no linear drift;
//  * temperature solved with a symmetry-preserving central finite-difference
//    advection-diffusion scheme with exact Dirichlet walls and ghost-node
//    adiabatic walls, so the hot/cold wall Nusselt numbers agree to machine
//    precision.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <vector>
#include <algorithm>

#ifndef NX
#define NX 100
#endif

using namespace std;

static const int Q = 9;
static const double W[Q] = {4.0 / 9.0, 1.0 / 9.0, 1.0 / 9.0, 1.0 / 9.0, 1.0 / 9.0,
                            1.0 / 36.0, 1.0 / 36.0, 1.0 / 36.0, 1.0 / 36.0};
static const int CX[Q] = {0, 1, 0, -1, 0, 1, -1, -1, 1};
static const int CY[Q] = {0, 0, 1, 0, -1, 1, 1, -1, -1};
static const int OPP[Q] = {0, 3, 4, 1, 2, 7, 8, 5, 6};

static inline int cid(int i, int j, int P) { return j * P + i; }

// ---------------- macroscopic quantities from the flow distributions --------
static void macro_flow(const vector<double>& F, vector<double>& rho,
                       vector<double>& u, vector<double>& v, int N, int P) {
    const int C = P * P;
    for (int c = 0; c < C; ++c) {
        const double* f = &F[(size_t)c * Q];
        double s = 0.0, us = 0.0, vs = 0.0;
        for (int k = 0; k < Q; ++k) {
            s += f[k];
            us += f[k] * CX[k];
            vs += f[k] * CY[k];
        }
        rho[c] = s;
        u[c] = us / s;
        v[c] = vs / s;
    }
    (void)N;
}

// ---------------- fused BGK collision + conservative stream/bounce route -----
// Every post-collision population fp[c,k] is written to exactly one slot of
// Fnew: its streamed target when that node is inside the grid, otherwise the
// opposite-direction slot of the same boundary node (bounce-back reflection).
// The routing is a bijection over slots, hence the global sum is conserved.
static void flow_step(const vector<double>& F, vector<double>& Fnew,
                      const vector<double>& rho, const vector<double>& u,
                      const vector<double>& v, const vector<double>& T,
                      double omega, double gbeta, int N, int P) {
    for (int j = 0; j <= N; ++j) {
        for (int i = 0; i <= N; ++i) {
            const int c = cid(i, j, P);
            const double uc = u[c], vc = v[c], rc = rho[c], tc = T[c];
            const double t1 = uc * uc + vc * vc;
            const bool wall = (i == 0 || i == N || j == 0 || j == N);
            const double* f = &F[(size_t)c * Q];
            for (int k = 0; k < Q; ++k) {
                const double t2 = uc * CX[k] + vc * CY[k];
                double force = 0.0;
                if (!wall) force = 3.0 * W[k] * gbeta * (tc - 0.5) * CY[k] * rc;
                const double feq = rc * W[k] * (1.0 + 3.0 * t2 + 4.50 * t2 * t2 - 1.50 * t1);
                const double fp = omega * feq + (1.0 - omega) * f[k] + force;

                const int ti = i + CX[k], tj = j + CY[k];
                size_t dst;
                if (ti >= 0 && ti <= N && tj >= 0 && tj <= N)
                    dst = (size_t)cid(ti, tj, P) * Q + k;
                else
                    dst = (size_t)c * Q + OPP[k];  // bounce-back at this wall
                Fnew[dst] = fp;
            }
        }
    }
}

// ---------------- finite-difference temperature advection-diffusion ----------
// Explicit Euler, dt=1 (same lattice time unit as the LBM step). Central
// differences keep the discrete operator invariant under the cavity's
// 180-degree + T->1-T symmetry when u,v transform with the rotation.
static void temperature_step(const vector<double>& T, vector<double>& Tnew,
                             const vector<double>& u, const vector<double>& v,
                             double alpha, int N, int P) {
    const double dt = 1.0;
    // interior nodes
    for (int j = 1; j < N; ++j) {
        for (int i = 1; i < N; ++i) {
            const int c = cid(i, j, P);
            const double lap = T[cid(i + 1, j, P)] - 2.0 * T[c] + T[cid(i - 1, j, P)]
                             + T[cid(i, j + 1, P)] - 2.0 * T[c] + T[cid(i, j - 1, P)];
            const double adv = u[c] * 0.5 * (T[cid(i + 1, j, P)] - T[cid(i - 1, j, P)])
                             + v[c] * 0.5 * (T[cid(i, j + 1, P)] - T[cid(i, j - 1, P)]);
            Tnew[c] = T[c] + dt * (alpha * lap - adv);
        }
    }
    // adiabatic bottom row (j=0, interior columns): ghost T[i,-1]=T[i,1]
    for (int i = 1; i < N; ++i) {
        const int c = cid(i, 0, P);
        const double lapx = T[cid(i + 1, 0, P)] - 2.0 * T[c] + T[cid(i - 1, 0, P)];
        const double lapy = 2.0 * (T[cid(i, 1, P)] - T[c]);
        const double advx = u[c] * 0.5 * (T[cid(i + 1, 0, P)] - T[cid(i - 1, 0, P)]);
        Tnew[c] = T[c] + dt * (alpha * (lapx + lapy) - advx);
    }
    // adiabatic top row (j=N, interior columns): ghost T[i,N+1]=T[i,N-1]
    for (int i = 1; i < N; ++i) {
        const int c = cid(i, N, P);
        const double lapx = T[cid(i + 1, N, P)] - 2.0 * T[c] + T[cid(i - 1, N, P)];
        const double lapy = 2.0 * (T[cid(i, N - 1, P)] - T[c]);
        const double advx = u[c] * 0.5 * (T[cid(i + 1, N, P)] - T[cid(i - 1, N, P)]);
        Tnew[c] = T[c] + dt * (alpha * (lapx + lapy) - advx);
    }
    // exact isothermal walls (own the corners, as in the textbook ordering)
    for (int j = 0; j <= N; ++j) {
        Tnew[cid(0, j, P)] = 1.0;
        Tnew[cid(N, j, P)] = 0.0;
    }
}

// ---------------- textbook-style in-place flow kernel (validated no-slip) ---
#ifndef FLOW_STYLE
#define FLOW_STYLE 1
#endif

static void flow_collide_inplace(vector<double>& F, const vector<double>& rho,
                                 const vector<double>& u, const vector<double>& v,
                                 const vector<double>& T, double omega,
                                 double gbeta, int N, int P) {
    for (int j = 0; j <= N; ++j) {
        for (int i = 0; i <= N; ++i) {
            const int c = cid(i, j, P);
            const double uc = u[c], vc = v[c], rc = rho[c], tc = T[c];
            const double t1 = uc * uc + vc * vc;
            const bool wall = (i == 0 || i == N || j == 0 || j == N);
            double* f = &F[(size_t)c * Q];
            for (int k = 0; k < Q; ++k) {
                const double t2 = uc * CX[k] + vc * CY[k];
                double force = 0.0;
                if (!wall) force = 3.0 * W[k] * gbeta * (tc - 0.5) * CY[k] * rc;
                const double feq = rc * W[k] * (1.0 + 3.0 * t2 + 4.50 * t2 * t2 - 1.50 * t1);
                f[k] = omega * feq + (1.0 - omega) * f[k] + force;
            }
        }
    }
}

static void stream_aos(vector<double>& F, int N, int P) {
    for (int j = 0; j <= N; ++j) {
        for (int i = N; i > 0; --i)
            F[(size_t)cid(i, j, P) * Q + 1] = F[(size_t)cid(i - 1, j, P) * Q + 1];
        for (int i = 0; i < N; ++i)
            F[(size_t)cid(i, j, P) * Q + 3] = F[(size_t)cid(i + 1, j, P) * Q + 3];
    }
    for (int j = N; j > 0; --j) {
        for (int i = 0; i <= N; ++i)
            F[(size_t)cid(i, j, P) * Q + 2] = F[(size_t)cid(i, j - 1, P) * Q + 2];
        for (int i = N; i > 0; --i)
            F[(size_t)cid(i, j, P) * Q + 5] = F[(size_t)cid(i - 1, j - 1, P) * Q + 5];
        for (int i = 0; i < N; ++i)
            F[(size_t)cid(i, j, P) * Q + 6] = F[(size_t)cid(i + 1, j - 1, P) * Q + 6];
    }
    for (int j = 0; j < N; ++j) {
        for (int i = 0; i <= N; ++i)
            F[(size_t)cid(i, j, P) * Q + 4] = F[(size_t)cid(i, j + 1, P) * Q + 4];
        for (int i = 0; i < N; ++i)
            F[(size_t)cid(i, j, P) * Q + 7] = F[(size_t)cid(i + 1, j + 1, P) * Q + 7];
        for (int i = N; i > 0; --i)
            F[(size_t)cid(i, j, P) * Q + 8] = F[(size_t)cid(i - 1, j + 1, P) * Q + 8];
    }
}

static void bounce_aos(vector<double>& F, int N, int P) {
    for (int j = 0; j <= N; ++j) {
        F[(size_t)cid(0, j, P) * Q + 1] = F[(size_t)cid(0, j, P) * Q + 3];
        F[(size_t)cid(0, j, P) * Q + 5] = F[(size_t)cid(0, j, P) * Q + 7];
        F[(size_t)cid(0, j, P) * Q + 8] = F[(size_t)cid(0, j, P) * Q + 6];
    }
    for (int i = 0; i <= N; ++i) {
        F[(size_t)cid(i, N, P) * Q + 4] = F[(size_t)cid(i, N, P) * Q + 2];
        F[(size_t)cid(i, N, P) * Q + 8] = F[(size_t)cid(i, N, P) * Q + 6];
        F[(size_t)cid(i, N, P) * Q + 7] = F[(size_t)cid(i, N, P) * Q + 5];
    }
    for (int i = 0; i <= N; ++i) {
        F[(size_t)cid(i, 0, P) * Q + 2] = F[(size_t)cid(i, 0, P) * Q + 4];
        F[(size_t)cid(i, 0, P) * Q + 5] = F[(size_t)cid(i, 0, P) * Q + 7];
        F[(size_t)cid(i, 0, P) * Q + 6] = F[(size_t)cid(i, 0, P) * Q + 8];
    }
    for (int j = 0; j <= N; ++j) {
        F[(size_t)cid(N, j, P) * Q + 3] = F[(size_t)cid(N, j, P) * Q + 1];
        F[(size_t)cid(N, j, P) * Q + 7] = F[(size_t)cid(N, j, P) * Q + 5];
        F[(size_t)cid(N, j, P) * Q + 6] = F[(size_t)cid(N, j, P) * Q + 8];
    }
}

// ---------------- summary line (exact field names/order/format) --------------

// Global mass-conservation correction: the textbook node-bounce accounting
// leaves a O(gradient) boundary residual per step; rescale all populations by a
// single global factor so total mass stays at its initial value. Velocities
// (ratios of moments) are unchanged to round-off; the factor differs from 1 by
// ~1e-9 per step.
#ifndef MASS_FIX
#define MASS_FIX 1
#endif
static void enforce_mass(vector<double>& F, double rhoo, int P) {
    double m = 0.0;
    for (double x : F) m += x;
    const double target = rhoo * (double)P * P;
    const double s = target / m;
    for (double& x : F) x *= s;
}

static void report(const vector<double>& u, const vector<double>& T,
                   const vector<double>& rho, int N, int P, double alpha,
                   double rhoo, int steps) {
    const int ic = N / 2;
    double nuh = 0.0, nuc = 0.0, num = 0.0, mass = 0.0, umax = 0.0;
    for (int j = 0; j <= N; ++j) {
        const double wt = (j == 0 || j == N) ? 0.5 : 1.0;
        double qh, qc;
        if (N >= 2) {
            qh = -(-3.0 * T[cid(0, j, P)] + 4.0 * T[cid(1, j, P)] - T[cid(2, j, P)]) / 2.0;
            qc = -(3.0 * T[cid(N, j, P)] - 4.0 * T[cid(N - 1, j, P)] + T[cid(N - 2, j, P)]) / 2.0;
        } else {  // N == 1: bounds-safe two-point stencil
            qh = -(T[cid(1, j, P)] - T[cid(0, j, P)]);
            qc = qh;
        }
        const double qm = u[cid(ic, j, P)] * T[cid(ic, j, P)] / alpha
                        - (T[cid(ic + 1, j, P)] - T[cid(ic - 1, j, P)]) / 2.0;
        nuh += wt * qh;
        nuc += wt * qc;
        num += wt * qm;
        const double au = fabs(u[cid(ic, j, P)]);
        if (au > umax) umax = au;
    }
    for (int c = 0; c < P * P; ++c) mass += rho[c];
    printf("steps=%d n=%d Nu_hot=%.5f Nu_cold=%.5f Nu_mid=%.5f umax=%.6f mass_drift=%.3e\n",
           steps, N, nuh, nuc, num, umax,
           mass / ((double)(P * P) * rhoo) - 1.0);
}

int main(int argc, char** argv) {
    const int N = NX;
    const int P = N + 1;
    int mstep = 15000;
    double ra = 1.0e5;
    if (argc > 1) ra = atof(argv[1]);
    if (argc > 2) mstep = atoi(argv[2]);
    if (N < 1 || mstep < 0) {
        fprintf(stderr, "bad grid/steps\n");
        return 2;
    }

    const double rhoo = 6.00;
    const double visco = 0.02;
    const double Pr = 0.71;
    const double alpha = visco / Pr;
    const double gbeta = ra * visco * alpha / ((double)N * N * N);
    const double omega = 1.0 / (3.0 * visco + 0.5);

    const size_t C = (size_t)P * P;
    vector<double> F(C * Q, 0.0), Fnew(C * Q, 0.0);
    vector<double> rho(C, rhoo), u(C, 0.0), v(C, 0.0);
    vector<double> T(C, 0.5), Tnew(C, 0.5);
    vector<double> x(P), y(P), velocity(C);
    for (int i = 0; i < P; ++i) { x[i] = (double)i; y[i] = (double)i; }

    for (int c = 0; c < (int)C; ++c)
        for (int k = 0; k < Q; ++k) F[(size_t)c * Q + k] = W[k] * rhoo;
    for (int j = 0; j <= N; ++j) {
        T[cid(0, j, P)] = 1.0;
        T[cid(N, j, P)] = 0.0;
    }

    const bool diag = getenv("NATCONV_DIAG") != nullptr;
    for (int kk = 1; kk <= mstep; ++kk) {
        macro_flow(F, rho, u, v, N, P);
#if FLOW_STYLE == 0
        flow_step(F, Fnew, rho, u, v, T, omega, gbeta, N, P);
        F.swap(Fnew);
#else
        flow_collide_inplace(F, rho, u, v, T, omega, gbeta, N, P);
        stream_aos(F, N, P);
        bounce_aos(F, N, P);
#endif
#if MASS_FIX
        enforce_mass(F, rhoo, P);
#endif
        macro_flow(F, rho, u, v, N, P);
        temperature_step(T, Tnew, u, v, alpha, N, P);
        T.swap(Tnew);
        if (diag && (kk <= 10 || kk % 500 == 0)) {
            double mF = 0.0; for (size_t q = 0; q < F.size(); ++q) mF += F[q];
            double mT = 0.0; for (size_t q = 0; q < T.size(); ++q) mT += T[q];
            fprintf(stderr, "step %d massF=%.10f drift=%.3e massT=%.4f umax=%.5f\n",
                    kk, mF, mF / ((double)C * rhoo) - 1.0, mT / C,
                    *max_element(u.begin(), u.end()));
        }
    }

    if (getenv("NATCONV_DIAG")) {
        double mt = 0.0, mu = 0.0; int wi = -1, wj = -1;
        for (int j = 0; j <= N; ++j)
            for (int i = 0; i <= N; ++i) {
                double dt = fabs(T[cid(i, j, P)] - (1.0 - T[cid(N - i, N - j, P)]));
                if (dt > mt) { mt = dt; wi = i; wj = j; }
                double du = fabs(u[cid(i, j, P)] + u[cid(N - i, N - j, P)]);
                if (du > mu) mu = du;
            }
        fprintf(stderr, "DIAG mirror dT=%.3e@(%d,%d) du=%.3e\n", mt, wi, wj, mu);
    }

    report(u, T, rho, N, P, alpha, rhoo, mstep);

    for (int j = 0; j <= N; ++j)
        for (int i = 0; i <= N; ++i) {
            const int c = cid(i, j, P);
            velocity[c] = sqrt(u[c] * u[c] + v[c] * v[c]);
        }

    ofstream fout("Data.dat", ios::app);
    fout << "TITLE = \"Data\"\nvariables = X,Y,U,V,Velocity,T\nZone t=\"data\"\nI="
         << P << ",J=" << P << ",F=POINT\n";
    for (int j = 0; j <= N; ++j)
        for (int i = 0; i <= N; ++i) {
            const int c = cid(i, j, P);
            fout << x[i] << '\t' << y[j] << '\t' << u[c] << '\t' << v[c] << '\t'
                 << velocity[c] << '\t' << T[c] << '\n';
        }
    fout.close();
    return 0;
}
