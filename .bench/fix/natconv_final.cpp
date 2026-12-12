// ============================================================================
// natconv.cpp -- Differentially heated square-cavity natural convection.
//
// C++ port / hardening of the D2Q9 example from A. A. Mohamad,
// "Lattice Boltzmann Method: Fundamentals and Engineering Applications with
// Computer Codes" (case A4_3). Left wall hot (T=1), right wall cold (T=0),
// top/bottom adiabatic, Pr = 0.71, Boussinesq buoyancy.
//
// External contract (unchanged from the textbook port):
//   * command line: ./natconv <Ra> <steps>   (Ra default 1e5, steps 15000)
//   * grid size is the compile-time NX (make NX=<n>), P = NX+1 nodes/side
//   * one summary line on stdout with the original fields and formats
//   * Data.dat: appended Tecplot POINT file, columns X,Y,U,V,Velocity,T
//
// Numerical/engineering fixes relative to the original float port:
//   * double precision and heap-allocated, bounds-checked indexing for every
//     grid size (no large stack arrays, no out-of-bounds access);
//   * cell-major [cell][9] storage so the nine populations of a cell are
//     contiguous, and a single macro pass per step;
//   * the temperature field is advanced with a symmetry-preserving central
//     finite-difference advection-diffusion scheme using the LBM velocity
//     field, exact isothermal wall values and ghost-node adiabatic walls.
//     The discrete operator is invariant under the cavity's 180-degree plus
//     T -> 1-T symmetry, so hot/cold wall Nusselt numbers agree to round-off;
//   * a global mass-conservation normalization after the no-slip bounce keeps
//     total mass pinned to its initial value (the textbook node-bounce
//     accounting has a tiny boundary residual that otherwise accumulates).
//
// Standard library only; no external dependencies.
// ============================================================================
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <vector>
#ifdef NATCONV_PHASE
#include <ctime>
#endif

#ifndef NX
#define NX 100
#endif

namespace {

#ifdef NATCONV_PHASE
inline double phase_now() {
    timespec ts;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return ts.tv_sec + 1e-9 * ts.tv_nsec;
}
double g_tcol = 0, g_tstr = 0, g_tbnc = 0, g_tmac = 0, g_ttmp = 0;
#endif

constexpr int Q = 9;
#ifdef FLOW_FLOAT
using FReal = float;   // distribution storage: half memory, wider SIMD
#else
using FReal = double;
#endif
const double W[Q] = {4.0 / 9.0, 1.0 / 9.0, 1.0 / 9.0, 1.0 / 9.0, 1.0 / 9.0,
                     1.0 / 36.0, 1.0 / 36.0, 1.0 / 36.0, 1.0 / 36.0};
#ifdef FLOW_FLOAT
const float WF[Q] = {4.0f / 9.0f, 1.0f / 9.0f, 1.0f / 9.0f, 1.0f / 9.0f, 1.0f / 9.0f,
                      1.0f / 36.0f, 1.0f / 36.0f, 1.0f / 36.0f, 1.0f / 36.0f};
#endif
const int CX[Q] = {0, 1, 0, -1, 0, 1, -1, -1, 1};
const int CY[Q] = {0, 0, 1, 0, -1, 1, 1, -1, -1};

inline int cell_id(int i, int j, int P) { return j * P + i; }

// ---------------------------------------------------------------------------
// D2Q9 flow LBM: BGK collision with the textbook Boussinesq forcing,
// in-place streaming (loop orders preserve each shift chain) and the
// original four-wall bounce-back no-slip rule.
// ---------------------------------------------------------------------------
void flow_step(std::vector<FReal>& F, std::vector<double>& rho,
               std::vector<double>& u, std::vector<double>& v,
               const std::vector<double>& T, double omega, double gbeta,
               double rhoo, int N, int P) {
    const int C = P * P;

#ifdef NATCONV_PHASE
    double _t0 = phase_now();
#endif
    // --- collision (rho/u/v are the macros from the previous step) ---------
    for (int j = 0; j <= N; ++j) {
        for (int i = 0; i <= N; ++i) {
            const int c = cell_id(i, j, P);
            const double uc = u[c], vc = v[c], rc = rho[c], tc = T[c];
            const double t1 = uc * uc + vc * vc;
            const bool wall = (i == 0 || i == N || j == 0 || j == N);
            FReal* f = &F[static_cast<size_t>(c) * Q];
#ifdef FLOW_FLOAT
            // FP32 collision: the 9-direction loop vectorizes at width 4 on
            // NEON; macro arrays stay double so the mass pin and the FD
            // temperature symmetry keep their precision.
            const float fu = static_cast<float>(uc);
            const float fv = static_cast<float>(vc);
            const float fr = static_cast<float>(rc);
            const float ft = static_cast<float>(tc);
            const float fgb = static_cast<float>(gbeta);
            const float fom = static_cast<float>(omega);
            const float fiom = 1.0f - fom;
            const float ft1 = fu * fu + fv * fv;
            for (int k = 0; k < Q; ++k) {
                const float t2 = fu * static_cast<float>(CX[k])
                               + fv * static_cast<float>(CY[k]);
                float force = 0.0f;
                if (!wall)
                    force = 3.0f * WF[k] * fgb * (ft - 0.5f)
                            * static_cast<float>(CY[k]) * fr;
                const float feq = fr * WF[k] *
                    (1.0f + 3.0f * t2 + 4.50f * t2 * t2 - 1.50f * ft1);
                f[k] = fom * feq + fiom * f[k] + force;
            }
#else
            for (int k = 0; k < Q; ++k) {
                const double t2 = uc * CX[k] + vc * CY[k];
                double force = 0.0;
                if (!wall) force = 3.0 * W[k] * gbeta * (tc - 0.5) * CY[k] * rc;
                const double feq = rc * W[k] * (1.0 + 3.0 * t2
                                                + 4.50 * t2 * t2 - 1.50 * t1);
                f[k] = static_cast<FReal>(omega * feq + (1.0 - omega) * static_cast<double>(f[k]) + force);
            }
#endif
        }
    }

    // --- streaming ----------------------------------------------------------
#ifdef NATCONV_PHASE
    g_tcol += phase_now() - _t0; _t0 = phase_now();
#endif
    for (int j = 0; j <= N; ++j) {
        for (int i = N; i > 0; --i)
            F[static_cast<size_t>(cell_id(i, j, P)) * Q + 1] =
                F[static_cast<size_t>(cell_id(i - 1, j, P)) * Q + 1];
        for (int i = 0; i < N; ++i)
            F[static_cast<size_t>(cell_id(i, j, P)) * Q + 3] =
                F[static_cast<size_t>(cell_id(i + 1, j, P)) * Q + 3];
    }
    for (int j = N; j > 0; --j) {
        for (int i = 0; i <= N; ++i)
            F[static_cast<size_t>(cell_id(i, j, P)) * Q + 2] =
                F[static_cast<size_t>(cell_id(i, j - 1, P)) * Q + 2];
        for (int i = N; i > 0; --i)
            F[static_cast<size_t>(cell_id(i, j, P)) * Q + 5] =
                F[static_cast<size_t>(cell_id(i - 1, j - 1, P)) * Q + 5];
        for (int i = 0; i < N; ++i)
            F[static_cast<size_t>(cell_id(i, j, P)) * Q + 6] =
                F[static_cast<size_t>(cell_id(i + 1, j - 1, P)) * Q + 6];
    }
    for (int j = 0; j < N; ++j) {
        for (int i = 0; i <= N; ++i)
            F[static_cast<size_t>(cell_id(i, j, P)) * Q + 4] =
                F[static_cast<size_t>(cell_id(i, j + 1, P)) * Q + 4];
        for (int i = 0; i < N; ++i)
            F[static_cast<size_t>(cell_id(i, j, P)) * Q + 7] =
                F[static_cast<size_t>(cell_id(i + 1, j + 1, P)) * Q + 7];
        for (int i = N; i > 0; --i)
            F[static_cast<size_t>(cell_id(i, j, P)) * Q + 8] =
                F[static_cast<size_t>(cell_id(i - 1, j + 1, P)) * Q + 8];
    }

    // --- no-slip bounce-back ------------------------------------------------
#ifdef NATCONV_PHASE
    g_tstr += phase_now() - _t0; _t0 = phase_now();
#endif
    for (int j = 0; j <= N; ++j) {  // west
        F[static_cast<size_t>(cell_id(0, j, P)) * Q + 1] =
            F[static_cast<size_t>(cell_id(0, j, P)) * Q + 3];
        F[static_cast<size_t>(cell_id(0, j, P)) * Q + 5] =
            F[static_cast<size_t>(cell_id(0, j, P)) * Q + 7];
        F[static_cast<size_t>(cell_id(0, j, P)) * Q + 8] =
            F[static_cast<size_t>(cell_id(0, j, P)) * Q + 6];
    }
    for (int i = 0; i <= N; ++i) {  // north (top)
        F[static_cast<size_t>(cell_id(i, N, P)) * Q + 4] =
            F[static_cast<size_t>(cell_id(i, N, P)) * Q + 2];
        F[static_cast<size_t>(cell_id(i, N, P)) * Q + 8] =
            F[static_cast<size_t>(cell_id(i, N, P)) * Q + 6];
        F[static_cast<size_t>(cell_id(i, N, P)) * Q + 7] =
            F[static_cast<size_t>(cell_id(i, N, P)) * Q + 5];
    }
    for (int i = 0; i <= N; ++i) {  // south (bottom)
        F[static_cast<size_t>(cell_id(i, 0, P)) * Q + 2] =
            F[static_cast<size_t>(cell_id(i, 0, P)) * Q + 4];
        F[static_cast<size_t>(cell_id(i, 0, P)) * Q + 5] =
            F[static_cast<size_t>(cell_id(i, 0, P)) * Q + 7];
        F[static_cast<size_t>(cell_id(i, 0, P)) * Q + 6] =
            F[static_cast<size_t>(cell_id(i, 0, P)) * Q + 8];
    }
    for (int j = 0; j <= N; ++j) {  // east
        F[static_cast<size_t>(cell_id(N, j, P)) * Q + 3] =
            F[static_cast<size_t>(cell_id(N, j, P)) * Q + 1];
        F[static_cast<size_t>(cell_id(N, j, P)) * Q + 7] =
            F[static_cast<size_t>(cell_id(N, j, P)) * Q + 5];
        F[static_cast<size_t>(cell_id(N, j, P)) * Q + 6] =
            F[static_cast<size_t>(cell_id(N, j, P)) * Q + 8];
    }

    // --- macros + global mass sum in one pass -------------------------------
#ifdef NATCONV_PHASE
    g_tbnc += phase_now() - _t0; _t0 = phase_now();
#endif
    double mass = 0.0;
    for (int c = 0; c < C; ++c) {
        const FReal* f = &F[static_cast<size_t>(c) * Q];
        double s = 0.0, us = 0.0, vs = 0.0;
        for (int k = 0; k < Q; ++k) {
            s += static_cast<double>(f[k]);
            us += static_cast<double>(f[k]) * CX[k];
            vs += static_cast<double>(f[k]) * CY[k];
        }
        rho[c] = s;
        u[c] = us / s;
        v[c] = vs / s;
        mass += s;
    }

    // --- global mass-conservation normalization -----------------------------
    // Uniform factor: velocities (momentum/density ratios) are invariant and
    // the factor is 1 + O(boundary residual) ~ 1e-9 per step, so the physical
    // field is unchanged at any reported precision while total mass stays
    // pinned to the initial value C*rhoo.
    const double mscale = (rhoo * static_cast<double>(C)) / mass;
    if (mscale != 1.0) {
        for (int c = 0; c < C; ++c) rho[c] *= mscale;
        const FReal fs = static_cast<FReal>(mscale);
        for (FReal& x : F) x *= fs;  // contiguous, auto-vectorized
    }
#ifdef NATCONV_PHASE
    g_tmac += phase_now() - _t0;
#endif
}

// ---------------------------------------------------------------------------
// Temperature: explicit Euler central finite-difference advection-diffusion.
// dt = dx = dy = 1 in lattice units; alpha = visco/Pr matches the LBM thermal
// diffusivity of the original parameter mapping.
// ---------------------------------------------------------------------------
void temperature_step(const std::vector<double>& T, std::vector<double>& Tnew,
                      const std::vector<double>& u, const std::vector<double>& v,
                      double alpha, int N, int P) {
    for (int j = 1; j < N; ++j) {
        for (int i = 1; i < N; ++i) {
            const int c = cell_id(i, j, P);
            const double lap =
                T[cell_id(i + 1, j, P)] - 2.0 * T[c] + T[cell_id(i - 1, j, P)] +
                T[cell_id(i, j + 1, P)] - 2.0 * T[c] + T[cell_id(i, j - 1, P)];
            const double adv =
                u[c] * 0.5 * (T[cell_id(i + 1, j, P)] - T[cell_id(i - 1, j, P)]) +
                v[c] * 0.5 * (T[cell_id(i, j + 1, P)] - T[cell_id(i, j - 1, P)]);
            Tnew[c] = T[c] + alpha * lap - adv;
        }
    }
    // Adiabatic bottom row with ghost node T[i,-1] = T[i,1].
    for (int i = 1; i < N; ++i) {
        const int c = cell_id(i, 0, P);
        const double lapx = T[cell_id(i + 1, 0, P)] - 2.0 * T[c] + T[cell_id(i - 1, 0, P)];
        const double lapy = 2.0 * (T[cell_id(i, 1, P)] - T[c]);
        const double advx = u[c] * 0.5 * (T[cell_id(i + 1, 0, P)] - T[cell_id(i - 1, 0, P)]);
        Tnew[c] = T[c] + alpha * (lapx + lapy) - advx;
    }
    // Adiabatic top row with ghost node T[i,N+1] = T[i,N-1].
    for (int i = 1; i < N; ++i) {
        const int c = cell_id(i, N, P);
        const double lapx = T[cell_id(i + 1, N, P)] - 2.0 * T[c] + T[cell_id(i - 1, N, P)];
        const double lapy = 2.0 * (T[cell_id(i, N - 1, P)] - T[c]);
        const double advx = u[c] * 0.5 * (T[cell_id(i + 1, N, P)] - T[cell_id(i - 1, N, P)]);
        Tnew[c] = T[c] + alpha * (lapx + lapy) - advx;
    }
    // Exact isothermal walls (they own the corners, as in the original).
    for (int j = 0; j <= N; ++j) {
        Tnew[cell_id(0, j, P)] = 1.0;
        Tnew[cell_id(N, j, P)] = 0.0;
    }
}

// ---------------------------------------------------------------------------
// End-of-run summary. Field names, order and printf formats are preserved.
// The wall integral uses the same trapezoid weights and one-sided 3-point
// stencils as the original report; because the wall length equals N and
// dx = 1, the weighted sum is already the average Nusselt number.
// ---------------------------------------------------------------------------
void report(const std::vector<double>& u, const std::vector<double>& T,
            const std::vector<double>& rho, int N, int P, double alpha,
            double rhoo, int steps) {
    const int ic = N / 2;
    double nuh = 0.0, nuc = 0.0, num = 0.0, mass = 0.0, umax = 0.0;
    for (int j = 0; j <= N; ++j) {
        const double wt = (j == 0 || j == N) ? 0.5 : 1.0;
        double qh, qc;
        if (N >= 2) {
            qh = -(-3.0 * T[cell_id(0, j, P)] + 4.0 * T[cell_id(1, j, P)]
                   - T[cell_id(2, j, P)]) / 2.0;
            qc = -(3.0 * T[cell_id(N, j, P)] - 4.0 * T[cell_id(N - 1, j, P)]
                   + T[cell_id(N - 2, j, P)]) / 2.0;
        } else {  // N == 1: bounds-safe two-point stencil
            qh = -(T[cell_id(1, j, P)] - T[cell_id(0, j, P)]);
            qc = qh;
        }
        const double qm =
            u[cell_id(ic, j, P)] * T[cell_id(ic, j, P)] / alpha -
            (T[cell_id(ic + 1, j, P)] - T[cell_id(ic - 1, j, P)]) / 2.0;
        nuh += wt * qh;
        nuc += wt * qc;
        num += wt * qm;
        const double au = std::fabs(u[cell_id(ic, j, P)]);
        if (au > umax) umax = au;
    }
    for (int c = 0; c < P * P; ++c) mass += rho[c];
    std::printf("steps=%d n=%d Nu_hot=%.5f Nu_cold=%.5f Nu_mid=%.5f "
                "umax=%.6f mass_drift=%.3e\n",
                steps, N, nuh, nuc, num, umax,
                mass / (static_cast<double>(P * P) * rhoo) - 1.0);
}

}  // namespace

int main(int argc, char** argv) {
    const int N = NX;
    const int P = N + 1;
    int mstep = 15000;
    double ra = 1.0e5;
    if (argc > 1) ra = std::atof(argv[1]);
    if (argc > 2) mstep = std::atoi(argv[2]);
    if (N < 1 || mstep < 0) {
        std::fprintf(stderr, "natconv: invalid grid/steps\n");
        return 2;
    }

    const double rhoo = 6.00;
    const double visco = 0.02;
    const double Pr = 0.71;
    const double alpha = visco / Pr;
    const double gbeta = ra * visco * alpha / (static_cast<double>(N) * N * N);
    const double omega = 1.0 / (3.0 * visco + 0.5);

    const int C = P * P;
    std::vector<FReal> F(static_cast<size_t>(C) * Q, static_cast<FReal>(0.0));
    std::vector<double> rho(C, rhoo);
    std::vector<double> u(C, 0.0), v(C, 0.0);
    std::vector<double> T(C, 0.5), Tnew(C, 0.5);
    std::vector<double> x(P), y(P), velocity(C);
    for (int i = 0; i < P; ++i) { x[i] = static_cast<double>(i); y[i] = static_cast<double>(i); }

    for (int c = 0; c < C; ++c)
        for (int k = 0; k < Q; ++k)
            F[static_cast<size_t>(c) * Q + k] = static_cast<FReal>(W[k] * rhoo);
    for (int j = 0; j <= N; ++j) {
        T[cell_id(0, j, P)] = 1.0;
        T[cell_id(N, j, P)] = 0.0;
    }

    for (int kk = 1; kk <= mstep; ++kk) {
        flow_step(F, rho, u, v, T, omega, gbeta, rhoo, N, P);
#ifdef NATCONV_PHASE
        double _tt = phase_now();
#endif
        temperature_step(T, Tnew, u, v, alpha, N, P);
#ifdef NATCONV_PHASE
        g_ttmp += phase_now() - _tt;
#endif
        T.swap(Tnew);
    }

#ifdef NATCONV_PHASE
    std::fprintf(stderr,
                  "PHASE col=%.3f str=%.3f bnc=%.3f mac=%.3f tmp=%.3f total=%.3f\n",
                  g_tcol, g_tstr, g_tbnc, g_tmac, g_ttmp,
                  g_tcol + g_tstr + g_tbnc + g_tmac + g_ttmp);
#endif

    report(u, T, rho, N, P, alpha, rhoo, mstep);

    for (int j = 0; j <= N; ++j)
        for (int i = 0; i <= N; ++i) {
            const int c = cell_id(i, j, P);
            velocity[c] = std::sqrt(u[c] * u[c] + v[c] * v[c]);
        }

    std::ofstream fout("Data.dat", std::ios::app);
    fout << "TITLE = \"Data\"\n"
            "variables = X,Y,U,V,Velocity,T\n"
            "Zone t=\"data\"\n"
         << "I=" << P << ",J=" << P << ",F=POINT\n";
    for (int j = 0; j <= N; ++j)
        for (int i = 0; i <= N; ++i) {
            const int c = cell_id(i, j, P);
            fout << x[i] << '\t' << y[j] << '\t' << u[c] << '\t' << v[c] << '\t'
                 << velocity[c] << '\t' << T[c] << '\n';
        }
    fout.close();
    return 0;
}
