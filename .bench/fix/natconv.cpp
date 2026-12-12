// Clean reimplementation of the D2Q9 differentially-heated square cavity
// (Mohamad A4_3 case). Same physical model, CLI and output contract;
// double precision, contiguous cell-major storage, bounds-safe heap arrays.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <vector>

#ifndef NX
#define NX 100
#endif

using namespace std;

static const int Q = 9;
static const double W[Q] = {4.0 / 9.0, 1.0 / 9.0, 1.0 / 9.0, 1.0 / 9.0, 1.0 / 9.0,
                            1.0 / 36.0, 1.0 / 36.0, 1.0 / 36.0, 1.0 / 36.0};
static const int CX[Q] = {0, 1, 0, -1, 0, 1, -1, -1, 1};
static const int CY[Q] = {0, 0, 1, 0, -1, 1, 1, -1, -1};

static inline int cid(int i, int j, int P) { return j * P + i; }

// ---------------- flow collision (BGK + Boussinesq forcing, textbook form) ----
static void flow_collision(vector<double>& F, const vector<double>& rho,
                           const vector<double>& u, const vector<double>& v,
                           double omega, const vector<double>& th,
                           double gbeta, int N, int P) {
    for (int j = 0; j <= N; ++j) {
        for (int i = 0; i <= N; ++i) {
            const int c = cid(i, j, P);
            const double uc = u[c], vc = v[c], rc = rho[c], tc = th[c];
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

// ---------------- in-place streaming (orders preserve the shift chain) --------
static void stream(vector<double>& F, int N, int P) {
    // axis links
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

// ---------------- no-slip bounce-back on the four walls -----------------------
static void bounce_flow(vector<double>& F, int N, int P) {
    for (int j = 0; j <= N; ++j) {  // west
        F[(size_t)cid(0, j, P) * Q + 1] = F[(size_t)cid(0, j, P) * Q + 3];
        F[(size_t)cid(0, j, P) * Q + 5] = F[(size_t)cid(0, j, P) * Q + 7];
        F[(size_t)cid(0, j, P) * Q + 8] = F[(size_t)cid(0, j, P) * Q + 6];
    }
    for (int i = 0; i <= N; ++i) {  // north (top)
        F[(size_t)cid(i, N, P) * Q + 4] = F[(size_t)cid(i, N, P) * Q + 2];
        F[(size_t)cid(i, N, P) * Q + 8] = F[(size_t)cid(i, N, P) * Q + 6];
        F[(size_t)cid(i, N, P) * Q + 7] = F[(size_t)cid(i, N, P) * Q + 5];
    }
    for (int i = 0; i <= N; ++i) {  // south (bottom)
        F[(size_t)cid(i, 0, P) * Q + 2] = F[(size_t)cid(i, 0, P) * Q + 4];
        F[(size_t)cid(i, 0, P) * Q + 5] = F[(size_t)cid(i, 0, P) * Q + 7];
        F[(size_t)cid(i, 0, P) * Q + 6] = F[(size_t)cid(i, 0, P) * Q + 8];
    }
    for (int j = 0; j <= N; ++j) {  // east
        F[(size_t)cid(N, j, P) * Q + 3] = F[(size_t)cid(N, j, P) * Q + 1];
        F[(size_t)cid(N, j, P) * Q + 7] = F[(size_t)cid(N, j, P) * Q + 5];
        F[(size_t)cid(N, j, P) * Q + 6] = F[(size_t)cid(N, j, P) * Q + 8];
    }
}

// ---------------- macroscopic density / velocity ----------------------------
static void macro_flow(const vector<double>& F, vector<double>& rho,
                       vector<double>& u, vector<double>& v, int N, int P) {
    const int C = P * P;
    for (int c = 0; c < C; ++c) {
        double s = 0.0;
        const double* f = &F[(size_t)c * Q];
        for (int k = 0; k < Q; ++k) s += f[k];
        rho[c] = s;
    }
    for (int j = 0; j <= N; ++j) {
        for (int i = 0; i <= N; ++i) {
            const int c = cid(i, j, P);
            double us = 0.0, vs = 0.0;
            const double* f = &F[(size_t)c * Q];
            for (int k = 0; k < Q; ++k) {
                us += f[k] * CX[k];
                vs += f[k] * CY[k];
            }
            u[c] = us / rho[c];
            v[c] = vs / rho[c];
        }
    }
}

// ---------------- thermal collision (linear equilibrium, textbook) -----------
static void thermal_collision(vector<double>& G, const vector<double>& th,
                              const vector<double>& u, const vector<double>& v,
                              double omegat, int N, int P) {
    for (int j = 0; j <= N; ++j) {
        for (int i = 0; i <= N; ++i) {
            const int c = cid(i, j, P);
            const double tc = th[c], uc = u[c], vc = v[c];
            const double t1 = uc * uc + vc * vc;
            double* g = &G[(size_t)c * Q];
            for (int k = 0; k < Q; ++k) {
                const double t = uc * CX[k] + vc * CY[k];
                const double geq = tc * W[k] * (1.0 + 3.0 * t + 4.50 * t * t - 1.50 * t1);
                g[k] = omegat * geq + (1.0 - omegat) * g[k];
            }
        }
    }
}

// ---------------- thermal boundary conditions (same types as textbook) -------
// THERM_BC=0: original Mohamad Dirichlet formula + zero-gradient adiabatic copy.
// THERM_BC=1: second-order non-equilibrium extrapolation (NEE) for the two
//   isothermal walls (exactly enforces Tw in the summed temperature), plus
//   the same zero-gradient copy for the adiabatic top/bottom walls.
#ifndef THERM_BC
#define THERM_BC 1
#endif

static inline double g_eq9(double T, double uc, double vc, int k) {
    const double t = uc * CX[k] + vc * CY[k];
    return T * W[k] * (1.0 + 3.0 * t + 4.50 * t * t - 1.50 * (uc * uc + vc * vc));
}

static void thermal_bc(vector<double>& G, const vector<double>& th,
                       const vector<double>& u, const vector<double>& v,
                       double tw, int N, int P) {
#if THERM_BC == 1
    // Isothermal left (i=0, T=tw) and right (i=N, T=0): NEE from the first
    // interior node along the wall normal. Wall velocity is zero (no-slip).
    for (int j = 0; j <= N; ++j) {
        // left wall: fluid neighbour (1,j)
        int b = cid(0, j, P), f = cid(1, j, P);
        double Tf = th[f], uf = u[f], vf = v[f];
        for (int k = 0; k < Q; ++k)
            G[(size_t)b * Q + k] = g_eq9(tw, 0.0, 0.0, k)
                                  + G[(size_t)f * Q + k] - g_eq9(Tf, uf, vf, k);
        // right wall: neighbour (N-1,j), prescribed T=0
        b = cid(N, j, P); f = cid(N - 1, j, P);
        Tf = th[f]; uf = u[f]; vf = v[f];
        for (int k = 0; k < Q; ++k)
            G[(size_t)b * Q + k] = g_eq9(0.0, 0.0, 0.0, k)
                                  + G[(size_t)f * Q + k] - g_eq9(Tf, uf, vf, k);
    }
    // Adiabatic top/bottom: zero-gradient copy of all populations (interior cols).
    for (int i = 1; i < N; ++i)
        for (int k = 0; k < Q; ++k)
            G[(size_t)cid(i, N, P) * Q + k] = G[(size_t)cid(i, N - 1, P) * Q + k];
    for (int i = 1; i < N; ++i)
        for (int k = 0; k < Q; ++k)
            G[(size_t)cid(i, 0, P) * Q + k] = G[(size_t)cid(i, 1, P) * Q + k];
#else
    for (int j = 0; j <= N; ++j) {  // left, T = tw
        G[(size_t)cid(0, j, P) * Q + 1] = tw * (W[1] + W[3]) - G[(size_t)cid(0, j, P) * Q + 3];
        G[(size_t)cid(0, j, P) * Q + 5] = tw * (W[5] + W[7]) - G[(size_t)cid(0, j, P) * Q + 7];
        G[(size_t)cid(0, j, P) * Q + 8] = tw * (W[8] + W[6]) - G[(size_t)cid(0, j, P) * Q + 6];
    }
    for (int j = 0; j <= N; ++j) {  // right, T = 0
        G[(size_t)cid(N, j, P) * Q + 6] = -G[(size_t)cid(N, j, P) * Q + 8];
        G[(size_t)cid(N, j, P) * Q + 3] = -G[(size_t)cid(N, j, P) * Q + 1];
        G[(size_t)cid(N, j, P) * Q + 7] = -G[(size_t)cid(N, j, P) * Q + 5];
    }
    for (int i = 1; i < N; ++i) {  // top adiabatic
        for (int k = 0; k < Q; ++k)
            G[(size_t)cid(i, N, P) * Q + k] = G[(size_t)cid(i, N - 1, P) * Q + k];
    }
    for (int i = 1; i < N; ++i) {  // bottom adiabatic
        for (int k = 0; k < Q; ++k)
            G[(size_t)cid(i, 0, P) * Q + k] = G[(size_t)cid(i, 1, P) * Q + k];
    }
#endif
}

static void thermal_macro(const vector<double>& G, vector<double>& th, int N, int P) {
    const int C = P * P;
    for (int c = 0; c < C; ++c) {
        double s = 0.0;
        const double* g = &G[(size_t)c * Q];
        for (int k = 0; k < Q; ++k) s += g[k];
        th[c] = s;
    }
}

// ---------------- summary line (exact field names/order/format) --------------
static void report(const vector<double>& u, const vector<double>& th,
                   const vector<double>& rho, int N, int P, double alpha,
                   double rhoo, int steps) {
    const int ic = N / 2;
    double nuh = 0.0, nuc = 0.0, num = 0.0, mass = 0.0, umax = 0.0;
    for (int j = 0; j <= N; ++j) {
        const double wt = (j == 0 || j == N) ? 0.5 : 1.0;
        double qh, qc;
        if (N >= 2) {
            qh = -(-3.0 * th[cid(0, j, P)] + 4.0 * th[cid(1, j, P)] - th[cid(2, j, P)]) / 2.0;
            qc = -(3.0 * th[cid(N, j, P)] - 4.0 * th[cid(N - 1, j, P)] + th[cid(N - 2, j, P)]) / 2.0;
        } else {  // N == 1: one-sided two-point stencil (bounds-safe)
            qh = -(th[cid(1, j, P)] - th[cid(0, j, P)]);
            qc = -(th[cid(1, j, P)] - th[cid(0, j, P)]);
        }
        const double qm = u[cid(ic, j, P)] * th[cid(ic, j, P)] / alpha
                        - (th[cid(ic + 1, j, P)] - th[cid(ic - 1, j, P)]) / 2.0;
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
    const double tw = 1.0;
    const double visco = 0.02;
    const double Pr = 0.71;
    const double alpha = visco / Pr;
    const double gbeta = ra * visco * alpha / ((double)N * N * N);
    const double omega = 1.0 / (3.0 * visco + 0.5);
    const double omegat = 1.0 / (3.0 * alpha + 0.5);

    const size_t C = (size_t)P * P;
    vector<double> F(C * Q, 0.0), G(C * Q, 0.0);
    vector<double> rho(C, rhoo), th(C, 0.5), u(C, 0.0), v(C, 0.0);
    vector<double> x(P), y(P), velocity(C);
    for (int i = 0; i < P; ++i) { x[i] = (double)i; y[i] = (double)i; }

    for (int c = 0; c < (int)C; ++c)
        for (int k = 0; k < Q; ++k) F[(size_t)c * Q + k] = W[k] * rhoo;
    for (int c = 0; c < (int)C; ++c)
        for (int k = 0; k < Q; ++k) G[(size_t)c * Q + k] = W[k] * 0.5;

    for (int kk = 1; kk <= mstep; ++kk) {
        flow_collision(F, rho, u, v, omega, th, gbeta, N, P);
        stream(F, N, P);
        bounce_flow(F, N, P);
        macro_flow(F, rho, u, v, N, P);
        thermal_collision(G, th, u, v, omegat, N, P);
        stream(G, N, P);
        thermal_bc(G, th, u, v, tw, N, P);
        thermal_macro(G, th, N, P);
    }

    if (getenv("NATCONV_DIAG")) {
        double mt = 0.0, mu = 0.0;
        int wi = -1, wj = -1;
        for (int j = 0; j <= N; ++j)
            for (int i = 0; i <= N; ++i) {
                double dt = fabs(th[cid(i, j, P)] - (1.0 - th[cid(N - i, N - j, P)]));
                if (dt > mt) { mt = dt; wi = i; wj = j; }
                double du = fabs(u[cid(i, j, P)] + u[cid(N - i, N - j, P)]);
                if (du > mu) mu = du;
            }
        fprintf(stderr, "DIAG mirror_max dT=%.3e at (i=%d,j=%d) T=%.6f mirrorT=%.6f du=%.3e\n",
                mt, wi, wj, th[cid(wi, wj, P)], 1.0 - th[cid(N - wi, N - wj, P)], mu);
        // mirrored wall-flux totals
        double qh_sum = 0, qcm_sum = 0;
        for (int j = 0; j <= N; ++j) {
            double wt = (j == 0 || j == N) ? 0.5 : 1.0;
            double qh = (3.0*th[cid(0,j,P)] - 4.0*th[cid(1,j,P)] + th[cid(2,j,P)]) / 2.0;
            double qcm = (-3.0*th[cid(N,N-j,P)] + 4.0*th[cid(N-1,N-j,P)] - th[cid(N-2,N-j,P)]) / 2.0;
            qh_sum += wt*qh; qcm_sum += wt*qcm;
        }
        fprintf(stderr, "DIAG Nu_hot=%.5f Nu_cold_mirrored=%.5f relDiff=%.3e\n",
                qh_sum, qcm_sum, fabs(qh_sum-qcm_sum)/((qh_sum+qcm_sum)/2));
        {
            double rels[65]; int ord[65];
            for (int j = 0; j <= N; ++j) {
                double qh = (3.0*th[cid(0,j,P)] - 4.0*th[cid(1,j,P)] + th[cid(2,j,P)]) / 2.0;
                double qcm = (-3.0*th[cid(N,N-j,P)] + 4.0*th[cid(N-1,N-j,P)] - th[cid(N-2,N-j,P)]) / 2.0;
                rels[j] = (qh-qcm)/(0.5*(qh+qcm)); ord[j]=j;
            }
            for (int a=0;a<=N;++a) for (int b=a+1;b<=N;++b)
                if (fabs(rels[ord[b]])>fabs(rels[ord[a]])) { int t=ord[a]; ord[a]=ord[b]; ord[b]=t; }
            for (int t=0;t<10;++t) { int j=ord[t];
                double qh = (3.0*th[cid(0,j,P)] - 4.0*th[cid(1,j,P)] + th[cid(2,j,P)]) / 2.0;
                double qcm = (-3.0*th[cid(N,N-j,P)] + 4.0*th[cid(N-1,N-j,P)] - th[cid(N-2,N-j,P)]) / 2.0;
                fprintf(stderr, "  mirror j=%3d cold@%3d qh=%.6f qcm=%.6f rel=%+.3f%%\n", j, N-j, qh, qcm, 100.0*rels[j]);
            }
        }
    }

    report(u, th, rho, N, P, alpha, rhoo, mstep);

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
                 << velocity[c] << '\t' << th[c] << '\n';
        }
    fout.close();
    return 0;
}
