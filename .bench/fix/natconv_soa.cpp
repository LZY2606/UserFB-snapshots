// SoA-layout experimental variant of the hardened cavity solver.
// F[k*C + c] (direction planes contiguous over cells), FReal storage.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <vector>
#include <cstdint>

#ifndef NX
#define NX 100
#endif
#ifndef FLOW_FLOAT
#define FLOW_FLOAT 1
#endif
#if FLOW_FLOAT
using FReal = float;
#else
using FReal = double;
#endif

using namespace std;

static const int Q = 9;
static const double W[Q] = {4.0 / 9.0, 1.0 / 9.0, 1.0 / 9.0, 1.0 / 9.0, 1.0 / 9.0,
                            1.0 / 36.0, 1.0 / 36.0, 1.0 / 36.0, 1.0 / 36.0};
static const int CX[Q] = {0, 1, 0, -1, 0, 1, -1, -1, 1};
static const int CY[Q] = {0, 0, 1, 0, -1, 1, 1, -1, -1};

static inline int cid(int i, int j, int P) { return j * P + i; }

static void flow_step_soa(vector<FReal>& F, const vector<unsigned char>& wall,
                          vector<double>& rho, vector<double>& u, vector<double>& v,
                          vector<double>& s2, const vector<double>& T,
                          double omega, double gbeta, double rhoo, int N, int P) {
    const int C = P * P;

    // precompute u^2+v^2 per cell for the equilibrium
    for (int c = 0; c < C; ++c) s2[c] = u[c] * u[c] + v[c] * v[c];

    // ---- collision: one contiguous pass per direction plane ---------------
    for (int k = 0; k < Q; ++k) {
        const double wk = W[k], cx = CX[k], cy = CY[k], om = omega, iom = 1.0 - omega;
        FReal* fk = F.data() + (size_t)k * C;
        for (int c = 0; c < C; ++c) {
            const double uc = u[c], vc = v[c], rc = rho[c], tc = T[c];
            const double t2 = uc * cx + vc * cy;
            double force = 0.0;
            if (!wall[c]) force = 3.0 * wk * gbeta * (tc - 0.5) * cy * rc;
            const double feq = rc * wk * (1.0 + 3.0 * t2 + 4.50 * t2 * t2 - 1.50 * s2[c]);
            const double old = static_cast<double>(fk[c]);
            fk[c] = static_cast<FReal>(om * feq + iom * old + force);
        }
    }

    // ---- streaming (in-place, safe shift orders), per direction plane -----
    // k=1 (+x)
    for (int j = 0; j <= N; ++j)
        for (int i = N; i > 0; --i)
            F[(size_t)1 * C + cid(i, j, P)] = F[(size_t)1 * C + cid(i - 1, j, P)];
    // k=3 (-x)
    for (int j = 0; j <= N; ++j)
        for (int i = 0; i < N; ++i)
            F[(size_t)3 * C + cid(i, j, P)] = F[(size_t)3 * C + cid(i + 1, j, P)];
    // k=2 (+y)
    for (int j = N; j > 0; --j)
        for (int i = 0; i <= N; ++i)
            F[(size_t)2 * C + cid(i, j, P)] = F[(size_t)2 * C + cid(i, j - 1, P)];
    // k=5 (+x,+y)
    for (int j = N; j > 0; --j)
        for (int i = N; i > 0; --i)
            F[(size_t)5 * C + cid(i, j, P)] = F[(size_t)5 * C + cid(i - 1, j - 1, P)];
    // k=6 (-x,+y)
    for (int j = N; j > 0; --j)
        for (int i = 0; i < N; ++i)
            F[(size_t)6 * C + cid(i, j, P)] = F[(size_t)6 * C + cid(i + 1, j - 1, P)];
    // k=4 (-y)
    for (int j = 0; j < N; ++j)
        for (int i = 0; i <= N; ++i)
            F[(size_t)4 * C + cid(i, j, P)] = F[(size_t)4 * C + cid(i, j + 1, P)];
    // k=7 (-x,-y)
    for (int j = 0; j < N; ++j)
        for (int i = 0; i < N; ++i)
            F[(size_t)7 * C + cid(i, j, P)] = F[(size_t)7 * C + cid(i + 1, j + 1, P)];
    // k=8 (+x,-y)
    for (int j = 0; j < N; ++j)
        for (int i = N; i > 0; --i)
            F[(size_t)8 * C + cid(i, j, P)] = F[(size_t)8 * C + cid(i - 1, j + 1, P)];

    // ---- bounce-back -------------------------------------------------------
    for (int j = 0; j <= N; ++j) {  // west
        F[(size_t)1 * C + cid(0, j, P)] = F[(size_t)3 * C + cid(0, j, P)];
        F[(size_t)5 * C + cid(0, j, P)] = F[(size_t)7 * C + cid(0, j, P)];
        F[(size_t)8 * C + cid(0, j, P)] = F[(size_t)6 * C + cid(0, j, P)];
    }
    for (int i = 0; i <= N; ++i) {  // north
        F[(size_t)4 * C + cid(i, N, P)] = F[(size_t)2 * C + cid(i, N, P)];
        F[(size_t)8 * C + cid(i, N, P)] = F[(size_t)6 * C + cid(i, N, P)];
        F[(size_t)7 * C + cid(i, N, P)] = F[(size_t)5 * C + cid(i, N, P)];
    }
    for (int i = 0; i <= N; ++i) {  // south
        F[(size_t)2 * C + cid(i, 0, P)] = F[(size_t)4 * C + cid(i, 0, P)];
        F[(size_t)5 * C + cid(i, 0, P)] = F[(size_t)7 * C + cid(i, 0, P)];
        F[(size_t)6 * C + cid(i, 0, P)] = F[(size_t)8 * C + cid(i, 0, P)];
    }
    for (int j = 0; j <= N; ++j) {  // east
        F[(size_t)3 * C + cid(N, j, P)] = F[(size_t)1 * C + cid(N, j, P)];
        F[(size_t)7 * C + cid(N, j, P)] = F[(size_t)5 * C + cid(N, j, P)];
        F[(size_t)6 * C + cid(N, j, P)] = F[(size_t)8 * C + cid(N, j, P)];
    }

    // ---- macros (strided k reduction) + mass -------------------------------
    double mass = 0.0;
    for (int c = 0; c < C; ++c) {
        double s = 0.0, us = 0.0, vs = 0.0;
        for (int k = 0; k < Q; ++k) {
            const double fk = static_cast<double>(F[(size_t)k * C + c]);
            s += fk;
            us += fk * CX[k];
            vs += fk * CY[k];
        }
        rho[c] = s;
        u[c] = us / s;
        v[c] = vs / s;
        mass += s;
    }

    // ---- global mass pinning -----------------------------------------------
    const double mscale = (rhoo * (double)C) / mass;
    if (mscale != 1.0) {
        for (int c = 0; c < C; ++c) rho[c] *= mscale;
        const FReal fs = static_cast<FReal>(mscale);
        for (FReal& x : F) x *= fs;
    }
}

static void temperature_step(const vector<double>& T, vector<double>& Tnew,
                             const vector<double>& u, const vector<double>& v,
                             double alpha, int N, int P) {
    for (int j = 1; j < N; ++j)
        for (int i = 1; i < N; ++i) {
            const int c = cid(i, j, P);
            const double lap =
                T[cid(i + 1, j, P)] - 2.0 * T[c] + T[cid(i - 1, j, P)] +
                T[cid(i, j + 1, P)] - 2.0 * T[c] + T[cid(i, j - 1, P)];
            const double adv =
                u[c] * 0.5 * (T[cid(i + 1, j, P)] - T[cid(i - 1, j, P)]) +
                v[c] * 0.5 * (T[cid(i, j + 1, P)] - T[cid(i, j - 1, P)]);
            Tnew[c] = T[c] + alpha * lap - adv;
        }
    for (int i = 1; i < N; ++i) {
        const int c = cid(i, 0, P);
        const double lapx = T[cid(i + 1, 0, P)] - 2.0 * T[c] + T[cid(i - 1, 0, P)];
        const double lapy = 2.0 * (T[cid(i, 1, P)] - T[c]);
        const double advx = u[c] * 0.5 * (T[cid(i + 1, 0, P)] - T[cid(i - 1, 0, P)]);
        Tnew[c] = T[c] + alpha * (lapx + lapy) - advx;
    }
    for (int i = 1; i < N; ++i) {
        const int c = cid(i, N, P);
        const double lapx = T[cid(i + 1, N, P)] - 2.0 * T[c] + T[cid(i - 1, N, P)];
        const double lapy = 2.0 * (T[cid(i, N - 1, P)] - T[c]);
        const double advx = u[c] * 0.5 * (T[cid(i + 1, N, P)] - T[cid(i - 1, N, P)]);
        Tnew[c] = T[c] + alpha * (lapx + lapy) - advx;
    }
    for (int j = 0; j <= N; ++j) {
        Tnew[cid(0, j, P)] = 1.0;
        Tnew[cid(N, j, P)] = 0.0;
    }
}

static void report(const vector<double>& u, const vector<double>& T,
                   const vector<double>& rho, int N, int P, double alpha,
                   double rhoo, int steps) {
    const int ic = N / 2;
    double nuh = 0, nuc = 0, num = 0, mass = 0, umax = 0;
    for (int j = 0; j <= N; ++j) {
        const double wt = (j == 0 || j == N) ? 0.5 : 1.0;
        double qh, qc;
        if (N >= 2) {
            qh = -(-3.0 * T[cid(0, j, P)] + 4.0 * T[cid(1, j, P)] - T[cid(2, j, P)]) / 2.0;
            qc = -(3.0 * T[cid(N, j, P)] - 4.0 * T[cid(N - 1, j, P)] + T[cid(N - 2, j, P)]) / 2.0;
        } else {
            qh = -(T[cid(1, j, P)] - T[cid(0, j, P)]);
            qc = qh;
        }
        const double qm = u[cid(ic, j, P)] * T[cid(ic, j, P)] / alpha
                        - (T[cid(ic + 1, j, P)] - T[cid(ic - 1, j, P)]) / 2.0;
        nuh += wt * qh; nuc += wt * qc; num += wt * qm;
        const double au = fabs(u[cid(ic, j, P)]);
        if (au > umax) umax = au;
    }
    for (int c = 0; c < P * P; ++c) mass += rho[c];
    printf("steps=%d n=%d Nu_hot=%.5f Nu_cold=%.5f Nu_mid=%.5f umax=%.6f mass_drift=%.3e\n",
           steps, N, nuh, nuc, num, umax, mass / ((double)(P * P) * rhoo) - 1.0);
}

int main(int argc, char** argv) {
    const int N = NX, P = N + 1;
    int mstep = 15000;
    double ra = 1.0e5;
    if (argc > 1) ra = atof(argv[1]);
    if (argc > 2) mstep = atoi(argv[2]);
    if (N < 1 || mstep < 0) return 2;

    const double rhoo = 6.0, visco = 0.02, Pr = 0.71;
    const double alpha = visco / Pr;
    const double gbeta = ra * visco * alpha / ((double)N * N * N);
    const double omega = 1.0 / (3.0 * visco + 0.5);
    const int C = P * P;

    vector<FReal> F((size_t)Q * C, 0);
    vector<unsigned char> wall(C, 0);
    vector<double> rho(C, rhoo), u(C, 0), v(C, 0), s2(C, 0);
    vector<double> T(C, 0.5), Tnew(C, 0.5), x(P), y(P), velocity(C);
    for (int i = 0; i < P; ++i) { x[i] = (double)i; y[i] = (double)i; }
    for (int j = 0; j <= N; ++j)
        for (int i = 0; i <= N; ++i)
            if (i == 0 || i == N || j == 0 || j == N) wall[cid(i, j, P)] = 1;
    for (int c = 0; c < C; ++c)
        for (int k = 0; k < Q; ++k)
            F[(size_t)k * C + c] = (FReal)(W[k] * rhoo);
    for (int j = 0; j <= N; ++j) {
        T[cid(0, j, P)] = 1.0;
        T[cid(N, j, P)] = 0.0;
    }

    for (int kk = 1; kk <= mstep; ++kk) {
        flow_step_soa(F, wall, rho, u, v, s2, T, omega, gbeta, rhoo, N, P);
        temperature_step(T, Tnew, u, v, alpha, N, P);
        T.swap(Tnew);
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
