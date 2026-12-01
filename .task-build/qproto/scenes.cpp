#include "qcore.h"
#include <cstdio>
#include <cmath>
#include <vector>

static qmat vp64()
{
    int W=64,H=64,x=0,y=0;
    double l=x,b=y,r=l+W-0.01,t=b+H-0.01; qmat M;
    for(int i=0;i<16;i++)M.m[i]=0;
    M.m[0]=(r-l)/2; M.m[12]=(l+r)/2;
    M.m[5]=(t-b)/2; M.m[13]=(b+t)/2; M.m[10]=1; M.m[15]=1;
    return M;
}

// w=1 control from screen coords (sx,sy) and ndc z
static qv4 sc(const qmat& M, double sx, double sy, double zn=0.0, double w=1.0)
{
    // Qx = m0*(cx/w)+m12  -> cx = w*(sx - m12)/m0
    qv4 c;
    c.w = w;
    c.x = w*(sx - M.m[12])/M.m[0];
    c.y = w*(sy - M.m[13])/M.m[5];
    c.z = w*zn;
    return c;
}

static void show(const char* name, const qv4 C[3], double width, int W=64, int H=64)
{
    qmat M = vp64();
    q_interval iv[16]; int niv = q_clip_intervals(C, iv);
    printf("=== %s: niv=%d width=%.2f R2=%.4f\n", name, niv, width, (width/2)*(width/2));
    for (int k=0;k<niv;k++) printf("  iv[%d]=[%.6f,%.6f]\n",k,iv[k].a,iv[k].b);
    double R2=(width/2)*(width/2);
    // ASCII map over pixel centers, sample every 2px
    for (int iy=H-1; iy>=0; iy+=2) {
        for (int ix=0; ix<W; ix+=2) {
            double px=ix+0.5, py=iy+0.5;
            qbest a = q_solve(C,&M,iv,niv,px,py);
            qbest b = q_ref(C,&M,iv,niv,px,py);
            char ch = (a.d2 <= R2+1e-12) ? '#' : '.';
            if (fabs(a.t-b.t)>1e-6 && fabs(a.d2-b.d2)>1e-6) ch='X';
            putchar(ch);
        }
        putchar('\n');
    }
    // count covered pixels exactly and compare solver vs ref sets
    long long cov=0, mismatch=0; double worstt=0;
    for (int iy=0; iy<H; ++iy) for (int ix=0; ix<W; ++ix) {
        double px=ix+0.5, py=iy+0.5;
        qbest a=q_solve(C,&M,iv,niv,px,py);
        qbest b=q_ref(C,&M,iv,niv,px,py);
        int ca = a.d2<=R2+1e-12, cb = b.d2<=R2+1e-12;
        if (ca) cov++;
        if (ca!=cb) mismatch++;
        if (ca && fabs(a.t-b.t)>worstt) worstt=fabs(a.t-b.t);
    }
    printf("  covered=%lld coverMismatch=%lld worstDtOnCovered=%.3e\n", cov, mismatch, worstt);
}

int main()
{
    qmat M = vp64();
    { // S1 basic arc screen (8,32)->ctrl(32,56)->(56,32), width2
        qv4 C[3]={ sc(M,8,32), sc(M,32,56), sc(M,56,32) };
        show("S1 basic arc", C, 2.0);
    }
    { // S2 different w, direct homogeneous clip controls
        qv4 C[3]={ {-0.8,-0.2,0,1.0}, {0.0,0.9,0,2.0}, {0.8,-0.2,0,1.5} };
        show("S2 different w", C, 2.0);
    }
    { // S3 endpoints outside x frustum, middle visible
        qv4 C[3]={ {-1.6,0.0,0,1}, {0.0,0.3,0,1}, {1.6,0.0,0,1} };
        show("S3 endpoints outside", C, 2.0);
    }
    { // S4 two segments: hump above y=1 clipped in middle
        qv4 C[3]={ {-0.5,0.2,0,1}, {0.0,2.5,0,1}, {0.5,0.2,0,1} };
        show("S4 two segments", C, 2.0);
    }
    { // S5a interior tangent from inside (max y=1 at t=.5)
        qv4 C[3]={ {-0.5,0.2,0,1}, {0.0,1.8,0,1}, {0.5,0.2,0,1} };
        show("S5a tangent inside", C, 2.0);
    }
    { // S5b isolated tangent from outside (min y=-1 at t=.5, rest below -1)
        qv4 C[3]={ {0.0,-2.0,0,1}, {0.0,0.0,0,1}, {0.0,-2.0,0,1} };
        show("S5b isolated tangent", C, 2.0);
    }
    { // S6 foldback in x
        qv4 C[3]={ {-0.8,-0.5,0,1}, {1.2,0.0,0,1}, {-0.6,0.8,0,1} };
        show("S6 foldback", C, 2.0);
    }
    { // S7 constant point
        qv4 C[3]={ {0.2,0.1,0,1}, {0.2,0.1,0,1}, {0.2,0.1,0,1} };
        show("S7 constant", C, 3.0);
    }
    return 0;
}
