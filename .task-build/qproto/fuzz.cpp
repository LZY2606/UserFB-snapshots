#include "qcore.h"
#include <cstdio>
#include <cstdint>
#include <random>
#include <cmath>

static qmat make_vp(int x, int y, int W, int H)
{
    double l = x, b = y, r = l + W - 0.01, t = b + H - 0.01;
    qmat M; for (int i=0;i<16;i++) M.m[i]=0;
    M.m[0]=(r-l)/2; M.m[12]=(l+r)/2;
    M.m[5]=(t-b)/2; M.m[13]=(b+t)/2;
    M.m[10]=1; M.m[15]=1;
    return M;
}

static double plane_val(const qv4 C[3], int j, double t)
{
    int ax = j/2, side = j%2;
    double bc[3];
    for (int i=0;i<3;i++) {
        double comp = ax==0?C[i].x:ax==1?C[i].y:C[i].z;
        double w = C[i].w;
        bc[i] = side==0 ? comp+w : w-comp;
    }
    return q_bern(bc, t);
}

int main()
{
    std::mt19937_64 rng(12345);
    std::uniform_real_distribution<double> ru(0.0,1.0);
    const long long trials = 1500;
    long long pixchecks = 0;
    long long interval_hist[Q_MAX_INTERVALS+1] = {0};
    int failures = 0;
    double worst_t = 0, worst_d = 0;
    long long found_two = 0;

    for (long long tr = 0; tr < trials; ++tr) {
        int W = 32 + rng()%224, H = 32 + rng()%224;
        int vx = (int)(rng()%3)-1, vy = (int)(rng()%3)-1;
        qmat M = make_vp(vx, vy, W, H);
        qv4 C[3];
        int mode = rng()%10;
        for (int i=0;i<3;i++) {
            C[i].w = 0.15 + ru(rng)* (mode==1?9.0:3.0);
            double range = (mode==2)? 6.0 : 3.0;
            C[i].x = (ru(rng)*2-1)*range;
            C[i].y = (ru(rng)*2-1)*range;
            C[i].z = (ru(rng)*2-1)*2.0;
        }
        if (mode==3) { qv4 p = C[0]; for (int i=1;i<3;i++) C[i]=p; }
        if (mode==4) { C[1]=C[0]; }
        if (mode==5) {
            C[0].x = -0.6*C[0].w; C[2].x = -0.5*C[2].w; C[1].x = 1.2*C[1].w;
        }

        q_interval iv[Q_MAX_INTERVALS];
        int niv = q_clip_intervals(C, iv);
        interval_hist[niv]++;
        if (niv==2) found_two++;

        const int ND = 4001;
        for (int i=0;i<=ND;i++) {
            double t = (double)i/ND;
            int inside = 1;
            for (int j=0;j<6;j++) if (plane_val(C,j,t) < -1e-9) { inside=0; break; }
            if (inside) {
                int cov = 0;
                for (int k=0;k<niv;k++) if (t >= iv[k].a-1e-9 && t <= iv[k].b+1e-9) cov=1;
                if (!cov) {
                    printf("CLIP MISS tr=%lld t=%.12f niv=%d\n", tr, t, niv);
                    for (int k=0;k<niv;k++) printf("  iv [% .12f,% .12f]\n", iv[k].a, iv[k].b);
                    for (int j=0;j<6;j++) printf("  g%d(t)=%.6g\n", j, plane_val(C,j,t));
                    if (++failures > 10) return 1;
                }
            }
        }
        for (int k=0;k<niv;k++) {
            for (int i=1;i<20;i++) {
                double t = iv[k].a + (iv[k].b-iv[k].a)*i/20.0;
                for (int j=0;j<6;j++) {
                    double v = plane_val(C,j,t);
                    if (v < -1e-8*(1+fabs(v))) {
                        printf("CLIP BAD INTERVAL tr=%lld k=%d j=%d t=%.10f v=%.6g\n", tr,k,j,t,v);
                        if (++failures > 10) return 1;
                    }
                }
            }
        }

        const int NP = 12;
        for (int p=0;p<NP;p++) {
            double px = vx - 6 + ru(rng)*(W+12);
            double py = vy - 6 + ru(rng)*(H+12);
            qbest a = q_solve(C, &M, iv, niv, px, py);
            qbest b = q_ref(C, &M, iv, niv, px, py);
            pixchecks++;
            double dt = fabs(a.t - b.t);
            double dd = fabs(a.d2 - b.d2);
            worst_t = fmax(worst_t, dt);
            worst_d = fmax(worst_d, dd);
            if (dt > 1e-6 && dd > 1e-6) {
                printf("SOLVE MISMATCH tr=%lld px=%.17g py=%.17g niv=%d\n", tr, px, py, niv);
                printf("  vp vx=%d vy=%d W=%d H=%d mode=%d\n", vx,vy,W,H,mode);
                for (int i=0;i<3;i++) printf("  C%d=(%.17g %.17g %.17g w=%.17g)\n",i,C[i].x,C[i].y,C[i].z,C[i].w);
                printf("  M:"); for (int i=0;i<16;i++) printf(" %.17g", M.m[i]); printf("\n");
                printf("  iso : t=%.17f d2=%.17f\n", a.t, a.d2);
                printf("  ref : t=%.17f d2=%.17f\n", b.t, b.d2);
                for (int k=0;k<niv;k++) printf("  iv[%d]=[%.17f,%.17f]\n",k,iv[k].a,iv[k].b);
                for (int k=0;k<niv;k++) {
                    qpoly E = q_stationary_poly(C, &M, px, py);
                    printf("  E[%d].deg=%d c:", k, E.deg);
                    for (int i=0;i<=E.deg;i++) printf(" %.12g", E.c[i]);
                    printf("\n");
                    double bc[6]; q_power_to_bern_interval(&E, iv[k].a, iv[k].b, bc);
                    printf("  bern:"); for (int i=0;i<=E.deg;i++) printf(" %.6g", bc[i]); printf("\n");
                    int changes=0; double prev=q_pe(&E, iv[k].a);
                    for (int i=1;i<=20000;i++){ double t=iv[k].a+(iv[k].b-iv[k].a)*i/20000.0, v=q_pe(&E,t);
                        if ((prev<0)!=(v<0)) { printf("    E sign change ~t=%.12f\n", t); changes++; } prev=v; }
                    double roots[20]; int nr=0; q_isolate_rec(&E, iv[k].a, iv[k].b, 0, roots, &nr, 20);
                    printf("  isolated nr=%d:", nr); for (int i=0;i<nr;i++) printf(" %.15f", roots[i]); printf("\n");
                }
                if (++failures > 3) return 1;
            }
        }
    }
    printf("trials=%lld pixchecks=%lld failures=%d worst_dt=%.3e worst_dd2=%.3e\n",
           trials, pixchecks, failures, worst_t, worst_d);
    printf("interval hist:");
    for (int i=0;i<=Q_MAX_INTERVALS;i++) if (interval_hist[i]) printf(" %d:%lld", i, interval_hist[i]);
    printf("\nfound_two_segments=%lld\n", found_two);
    return failures ? 1 : 0;
}
