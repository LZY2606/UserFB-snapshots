#include "qcore.h"
#include <cstdio>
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

int main()
{
    std::mt19937_64 rng(12345);
    std::uniform_real_distribution<double> ru(0.0,1.0);
    for (long long tr = 0; tr <= 30; ++tr) {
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
        if (tr != 30) {
            // consume the same NP pixel draws? No: fuzz generates pixels only after
            // clip oracle; RNG consumption differs. Just print tr30 state.
            continue;
        }
        printf("tr=30 W=%d H=%d vx=%d vy=%d mode=%d\n", W,H,vx,vy,mode);
        for (int i=0;i<3;i++)
            printf(" C%d = (%.6f %.6f %.6f w=%.6f)\n", i, C[i].x,C[i].y,C[i].z,C[i].w);
        q_interval iv[16]; int niv = q_clip_intervals(C, iv);
        printf("niv=%d\n", niv);
        for (int k=0;k<niv;k++) printf(" iv[%d]=[%.12f,%.12f]\n",k,iv[k].a,iv[k].b);
        double px=61.653, py=105.287;
        qpoly E = q_stationary_poly(C, &M, px, py);
        printf("E.deg=%d coeffs:", E.deg);
        for (int i=0;i<=E.deg;i++) printf(" %.6g", E.c[i]);
        printf("\n");
        double bc[6]; q_power_to_bern_interval(&E, 0.0, 1.0, bc);
        printf("bern[0,1]:"); for (int i=0;i<=E.deg;i++) printf(" %.6g", bc[i]); printf("\n");
        // scan E sign on fine grid
        int changes=0; double prev=q_pe(&E,0.0);
        for (int i=1;i<=2000;i++){ double t=i/2000.0, v=q_pe(&E,t); if ((prev<0)!=(v<0)) {printf("sign change near t=%.5f E=%.6g\n",t,v); changes++;} prev=v; }
        printf("sign changes=%d\n", changes);
        double roots[20]; int nr=0;
        q_isolate_rec(&E, 0.0, 1.0, 0, roots, &nr, 20);
        printf("isolated nr=%d:", nr); for (int i=0;i<nr;i++) printf(" %.12f", roots[i]); printf("\n");
        qbest a = q_solve(C,&M,iv,niv,px,py);
        printf("solve t=%.12f d2=%.12f\n", a.t, a.d2);
        return 0;
    }
    printf("not found\n");
    return 0;
}
