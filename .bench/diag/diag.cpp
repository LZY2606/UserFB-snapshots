// Diagnostic: faithful port of baseline A4_3 in double + wall/flux diagnostics.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>

#ifndef NX
#define NX 64
#endif
#define NP (NX + 1)
using namespace std;

using Real = double;

static void streaming(int n, int m, Real f[9][NP][NP]) {
    int i, j;
    for (j = 0; j <= m; j++) {
        for (i = n; i > 0; i--) f[1][i][j] = f[1][i - 1][j];
        for (i = 0; i <= n - 1; i++) f[3][i][j] = f[3][i + 1][j];
    }
    for (j = m; j > 0; j--) {
        for (i = 0; i <= n; i++) f[2][i][j] = f[2][i][j - 1];
        for (i = n; i > 0; i--) f[5][i][j] = f[5][i - 1][j - 1];
        for (i = 0; i <= n - 1; i++) f[6][i][j] = f[6][i + 1][j - 1];
    }
    for (j = 0; j <= m - 1; j++) {
        for (i = 0; i <= n; i++) f[4][i][j] = f[4][i][j + 1];
        for (i = 0; i <= n - 1; i++) f[7][i][j] = f[7][i + 1][j + 1];
        for (i = n; i > 0; i--) f[8][i][j] = f[8][i - 1][j + 1];
    }
}

static void collision(Real u[NP][NP], Real v[NP][NP], Real f[9][NP][NP],
                      Real rho[NP][NP], Real w[9], Real cx[9], Real cy[9],
                      int n, int m, Real omega, Real th[NP][NP], Real gbeta) {
    Real feq[9][NP][NP];
    Real t1, t2, force;
    int i, j, k;
    const Real tref = 0.5;
    for (i = 0; i <= n; i++) {
        for (j = 0; j <= m; j++) {
            t1 = u[i][j] * u[i][j] + v[i][j] * v[i][j];
            for (k = 0; k <= 8; k++) {
                t2 = u[i][j] * cx[k] + v[i][j] * cy[k];
                force = 3.0 * w[k] * gbeta * (th[i][j] - tref) * cy[k] * rho[i][j];
                if (i == 0 || i == n || j == 0 || j == m) force = 0.0;
                feq[k][i][j] = rho[i][j] * w[k] * (1.0 + 3.0 * t2 + 4.50 * t2 * t2 - 1.50 * t1);
                f[k][i][j] = omega * feq[k][i][j] + (1 - omega) * f[k][i][j] + force;
            }
        }
    }
}

static void collisiont(Real u[NP][NP], Real v[NP][NP], Real g[9][NP][NP],
                       Real th[NP][NP], Real w[9], Real cx[9], Real cy[9],
                       int n, int m, Real omegat) {
    Real feq[9][NP][NP];
    Real t;
    int i, j, k;
    for (j = 0; j <= m; j++) {
        for (i = 0; i <= n; i++) {
            for (k = 0; k <= 8; k++) {
                t = u[i][j] * cx[k] + v[i][j] * cy[k];
                feq[k][i][j] = th[i][j] * w[k] * (1.0 + 3.0 * t);
                g[k][i][j] = omegat * feq[k][i][j] + (1.0 - omegat) * g[k][i][j];
            }
        }
    }
}

static void bounce(Real f[9][NP][NP], int n, int m) {
    int i, j;
    for (j = 0; j <= m; j++) {
        f[1][0][j] = f[3][0][j];
        f[5][0][j] = f[7][0][j];
        f[8][0][j] = f[6][0][j];
    }
    for (i = 0; i <= n; i++) {
        f[4][i][m] = f[2][i][m];
        f[8][i][m] = f[6][i][m];
        f[7][i][m] = f[5][i][m];
    }
    for (i = 0; i <= n; i++) {
        f[2][i][0] = f[4][i][0];
        f[5][i][0] = f[7][i][0];
        f[6][i][0] = f[8][i][0];
    }
    for (j = 0; j <= m; j++) {
        f[3][n][j] = f[1][n][j];
        f[7][n][j] = f[5][n][j];
        f[6][n][j] = f[8][n][j];
    }
}

static void gbound(Real g[9][NP][NP], Real w[9], Real tw, int n, int m) {
    int i, j, k;
    for (j = 0; j <= m; j++) {
        g[1][0][j] = tw * (w[1] + w[3]) - g[3][0][j];
        g[5][0][j] = tw * (w[5] + w[7]) - g[7][0][j];
        g[8][0][j] = tw * (w[8] + w[6]) - g[6][0][j];
    }
    for (j = 0; j <= m; j++) {
        g[6][n][j] = -g[8][n][j];
        g[3][n][j] = -g[1][n][j];
        g[7][n][j] = -g[5][n][j];
    }
    for (i = 1; i <= n - 1; i++)
        for (k = 0; k <= 8; k++) g[k][i][m] = g[k][i][m - 1];
    for (i = 1; i <= n - 1; i++)
        for (k = 0; k <= 8; k++) g[k][i][0] = g[k][i][1];
}

static void rhouv(Real f[9][NP][NP], Real rho[NP][NP], Real u[NP][NP],
                  Real v[NP][NP], Real cx[9], Real cy[9], int n, int m) {
    int i, j, k;
    Real ssum, usum, vsum;
    for (j = 0; j <= m; j++)
        for (i = 0; i <= n; i++) {
            ssum = 0.0;
            for (k = 0; k <= 8; k++) ssum += f[k][i][j];
            rho[i][j] = ssum;
        }
    for (i = 0; i <= n; i++)
        for (j = 0; j <= m; j++) {
            usum = vsum = 0.0;
            for (k = 0; k <= 8; k++) {
                usum += f[k][i][j] * cx[k];
                vsum += f[k][i][j] * cy[k];
            }
            u[i][j] = usum / rho[i][j];
            v[i][j] = vsum / rho[i][j];
        }
}

static void tcalcu(Real g[9][NP][NP], Real th[NP][NP], int n, int m) {
    int i, j, k;
    for (j = 0; j <= m; j++)
        for (i = 0; i <= n; i++) {
            Real s = 0.0;
            for (k = 0; k <= 8; k++) s += g[k][i][j];
            th[i][j] = s;
        }
}

static void Q9(Real w[9], Real cx[9], Real cy[9]) {
    int i;
    w[0] = 4.0 / 9.0;
    for (i = 1; i <= 4; i++) w[i] = 1.0 / 9.0;
    for (i = 5; i <= 8; i++) w[i] = 1.0 / 36.0;
    cx[0] = 0; cx[1] = 1; cx[2] = 0; cx[3] = -1; cx[4] = 0;
    cx[5] = 1; cx[6] = -1; cx[7] = -1; cx[8] = 1;
    cy[0] = 0; cy[1] = 0; cy[2] = 1; cy[3] = 0; cy[4] = -1;
    cy[5] = 1; cy[6] = 1; cy[7] = -1; cy[8] = -1;
}

static void init(Real rho[NP][NP], Real th[NP][NP], Real f[9][NP][NP],
                 Real g[9][NP][NP], Real u[NP][NP], Real v[NP][NP],
                 int n, int m, Real rhoo, Real w[9]) {
    int i, j, k;
    for (j = 0; j <= m; j++)
        for (i = 0; i <= n; i++) {
            rho[i][j] = rhoo; u[i][j] = 0.0; v[i][j] = 0.0;
            for (k = 0; k <= 8; k++) f[k][i][j] = w[k] * rho[i][j];
        }
    for (j = 0; j <= m; j++)
        for (i = 0; i <= n; i++) {
            th[i][j] = 0.5;
            for (k = 0; k <= 8; k++) g[k][i][j] = w[k] * th[i][j];
        }
}

int main(int argc, char **argv) {
    const int n = NX, m = NX;
    int mstep = 40000;
    Real ra = 1e5;
    if (argc > 1) ra = atof(argv[1]);
    if (argc > 2) mstep = atoi(argv[2]);

    static Real f[9][NP][NP], g[9][NP][NP], rho[NP][NP], th[NP][NP];
    static Real w[9], cx[9], cy[9], u[NP][NP], v[NP][NP];
    const Real rhoo = 6.0, tw = 1.0;
    Real visco = 0.02, Pr = 0.71;
    Real alpha = visco / Pr;
    Real gbeta = ra * visco * alpha / ((Real)m * m * m);
    Real omega = 1.0 / (3.0 * visco + 0.5);
    Real omegat = 1.0 / (3.0 * alpha + 0.5);
    Q9(w, cx, cy);
    init(rho, th, f, g, u, v, n, m, rhoo, w);

    for (int kk = 1; kk <= mstep; kk++) {
        collision(u, v, f, rho, w, cx, cy, n, m, omega, th, gbeta);
        streaming(n, m, f);
        bounce(f, n, m);
        rhouv(f, rho, u, v, cx, cy, n, m);
        collisiont(u, v, g, th, w, cx, cy, n, m, omegat);
        streaming(n, m, g);
        gbound(g, w, tw, n, m);
        tcalcu(g, th, n, m);
        if (kk % 20000 == 0) {
            Real mass = 0;
            for (int j = 0; j <= m; j++) for (int i = 0; i <= n; i++) mass += rho[i][j];
            printf("step %d mass_drift=%.3e\n", kk, mass / ((Real)(n + 1) * (m + 1) * rhoo) - 1.0);
        }
    }

    // ---- wall temperature diagnostics ----
    Real t0min = 1e9, t0max = -1e9, tnmin = 1e9, tnmax = -1e9, t0sum = 0, tnsum = 0;
    for (int j = 0; j <= m; j++) {
        t0min = min(t0min, th[0][j]); t0max = max(t0max, th[0][j]); t0sum += th[0][j];
        tnmin = min(tnmin, th[n][j]); tnmax = max(tnmax, th[n][j]); tnsum += th[n][j];
    }
    printf("REALIZED T left : min=%.6f max=%.6f trapez_avg=%.6f\n", t0min, t0max, t0sum - 0.5*(th[0][0]+th[0][m]) / (Real)m);
    printf("REALIZED T right: min=%.6f max=%.6f trapez_avg=%.6f\n", tnmin, tnmax, tnsum - 0.5*(th[n][0]+th[n][m]) / (Real)m);

    // profile samples
    int js[] = {0, 1, m/4, m/2, 3*m/4, m-1, m};
    for (int jj : js) {
        printf("j=%3d  T0=%.6f T1=%.6f T2=%.6f | Tn-2=%.6f Tn-1=%.6f Tn=%.6f | u(mid)=%.6f\n",
               jj, th[0][jj], th[1][jj], th[2][jj], th[n-2][jj], th[n-1][jj], th[n][jj], u[n/2][jj]);
    }

    // ---- Nu variants ----
    Real nuh_cur = 0, nuc_cur = 0, nuh_pres = 0, nuc_pres = 0, nuh_2pt = 0, nuc_2pt = 0;
    for (int j = 0; j <= m; j++) {
        Real wt = (j == 0 || j == m) ? 0.5 : 1.0;
        Real qh_cur = -(-3.0*th[0][j] + 4.0*th[1][j] - th[2][j]) / 2.0;
        Real qc_cur = -(3.0*th[n][j] - 4.0*th[n-1][j] + th[n-2][j]) / 2.0;
        // use prescribed wall values Tw=1 / 0 in the same 3-point stencil
        Real qh_pres = (3.0*1.0 - 4.0*th[1][j] + th[2][j]) / 2.0;
        Real qc_pres = (-3.0*0.0 + 4.0*th[n-1][j] - th[n-2][j]) / 2.0;
        // 2-point one-sided gradient at wall using realized wall T
        Real qh_2 = -(th[1][j] - th[0][j]);
        Real qc_2 = -(th[n][j] - th[n-1][j]);
        nuh_cur += wt*qh_cur; nuc_cur += wt*qc_cur;
        nuh_pres += wt*qh_pres; nuc_pres += wt*qc_pres;
        nuh_2pt += wt*qh_2;  nuc_2pt += wt*qc_2;
    }
    printf("Nu current3pt (realized T) : hot=%.5f cold=%.5f relDiff=%.3e\n", nuh_cur/m, nuc_cur/m,
           fabs(nuh_cur-nuc_cur)/((nuh_cur+nuc_cur)/2));
    printf("Nu 3pt (prescribed Tw)     : hot=%.5f cold=%.5f relDiff=%.3e\n", nuh_pres/m, nuc_pres/m,
           fabs(nuh_pres-nuc_pres)/((nuh_pres+nuc_pres)/2));
    printf("Nu 2pt (realized T)        : hot=%.5f cold=%.5f relDiff=%.3e\n", nuh_2pt/m, nuc_2pt/m,
           fabs(nuh_2pt-nuc_2pt)/((nuh_2pt+nuc_2pt)/2));

    // per-j local flux comparison (3pt)
    printf(" per-j qh vs qc (only |rel|>2%%):\n");
    int shown = 0;
    for (int j = 0; j <= m && shown < 24; j++) {
        Real qh = (3.0*th[0][j] - 4.0*th[1][j] + th[2][j]) / 2.0;
        Real qc = (-3.0*th[n][j] + 4.0*th[n-1][j] - th[n-2][j]) / 2.0;
        Real rel = (qh - qc) / (0.5*(qh + qc));
        if (fabs(rel) > 0.02) {
            printf("  j=%3d qh=%.6f qc=%.6f rel=%+.3f%%\n", j, qh, qc, 100.0*rel);
            shown++;
        }
    }
    // energy balance via mid-plane integrated flux at several i
    for (int ic : {n/4, n/2, 3*n/4}) {
        Real qm = 0;
        for (int j = 0; j <= m; j++) {
            Real wt = (j == 0 || j == m) ? 0.5 : 1.0;
            Real q = u[ic][j]*th[ic][j]/alpha - (th[ic+1][j]-th[ic-1][j])/2.0;
            qm += wt*q;
        }
        printf("mid-flux i=%d: Nu_mid=%.5f\n", ic, qm);
    }
    return 0;
}
