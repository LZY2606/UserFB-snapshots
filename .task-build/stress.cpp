#include <OpenMesh/Core/Mesh/TriMesh_ArrayKernelT.hh>
#include <OpenMesh/Tools/Geodesic/ExactGeodesicT.hh>
#include <cstdio>
#include <cmath>
#include <vector>
#include <array>
#include <random>
#include <chrono>

struct DT : OpenMesh::DefaultTraits { typedef OpenMesh::Vec3d Point; typedef OpenMesh::Vec3d Normal; };
using Mesh = OpenMesh::TriMesh_ArrayKernelT<DT>;
using Geo = OpenMesh::Geodesic::ExactGeodesicT<Mesh>;
using VH = Mesh::VertexHandle; using FH = Mesh::FaceHandle;

static int failures=0;
#define CHECK(cond) do{ if(!(cond)){printf("FAIL %s:%d %s\n",__FILE__,__LINE__,#cond);++failures;} }while(0)

static OpenMesh::Vec3d spPos(const Mesh& m,const Geo::SurfacePoint& sp){
    auto it=m.cfv_iter(sp.face); auto p0=m.point(*it);++it; auto p1=m.point(*it);++it; auto p2=m.point(*it);
    return p0*sp.bary[0]+p1*sp.bary[1]+p2*sp.bary[2];
}

// jittered planar grid; diagMode: 0 all-A,1 all-B,2 random per cell
static Mesh buildJitterGrid(int W,int H,double cell,double jitter,unsigned seed,int diagMode){
    std::mt19937 rng(seed);
    Mesh m;
    std::vector<std::vector<VH>> g(W+1,std::vector<VH>(H+1));
    for(int i=0;i<=W;++i) for(int j=0;j<=H;++j){
        double x=i*cell, y=j*cell;
        if(i>0&&i<W&&j>0&&j<H){ x+=(rng()/4294967295.0-0.5)*2*jitter*cell; y+=(rng()/4294967295.0-0.5)*2*jitter*cell; }
        g[i][j]=m.add_vertex(Mesh::Point(x,y,0));
    }
    for(int i=0;i<W;++i) for(int j=0;j<H;++j){
        VH a=g[i][j],b=g[i+1][j],c=g[i+1][j+1],d=g[i][j+1];
        int flip;
        if(diagMode==0) flip=0; else if(diagMode==1) flip=1; else flip=(rng()&1);
        if(!flip){ m.add_face(a,b,c); m.add_face(a,c,d); }
        else { m.add_face(a,b,d); m.add_face(b,c,d); }
    }
    return m;
}

int main(){
    using clk=std::chrono::steady_clock;
    // scale + correctness on regular grid with mixed diagonals
    for(int W=6;W<=20;W+=7){
        int H=W;
        Mesh m=buildJitterGrid(W,H,1.0,0.0,1234,2);
        Geo g(m);
        VH s=m.vertex_handle(0);
        auto t0=clk::now();
        bool ok=g.solve(s);
        auto t1=clk::now();
        double ms=std::chrono::duration<double,std::milli>(t1-t0).count();
        CHECK(ok);
        double maxErr=0; int n=m.n_vertices();
        for(int i=0;i<n;++i){ auto p=m.point(m.vertex_handle(i)); double eu=hypot(p[0],p[1]);
            double d=g.distance(m.vertex_handle(i)); maxErr=std::max(maxErr,fabs(d-eu)); }
        printf("[grid %dx%d faces=%d] solve=%.1fms win=%zu maxEuclidErr=%.2e\n",W,H,m.n_faces(),ms,g.debugWindowCount(),maxErr);
        CHECK(maxErr<1e-8);
    }
    // jittered grids, several seeds/diag modes: vertex distances + random traces
    std::mt19937 rng(999);
    for(int rep=0;rep<6;++rep){
        int W=8,H=6;
        Mesh m=buildJitterGrid(W,H,1.0,0.25,1000+rep, rep%3);
        Geo g(m); CHECK(g.solve(m.vertex_handle(0)));
        double maxErr=0;
        for(int i=0;i<m.n_vertices();++i){ auto p=m.point(m.vertex_handle(i)); double eu=hypot(p[0],p[1]);
            maxErr=std::max(maxErr,fabs(g.distance(m.vertex_handle(i))-eu)); }
        CHECK(maxErr<1e-7);
        // random bary queries in random faces
        for(int q=0;q<40;++q){
            int fi=rng()%m.n_faces(); FH f(fi);
            auto it=m.cfv_iter(f); VH v[3]; int k=0; for(;it.is_valid();++it) v[k++]=*it;
            double r1=rng()/4294967295.0, r2=rng()/4294967295.0;
            double b1=1-r1, b2=r1*(1-r2), b3=r1*r2; // uniform-ish bary
            std::array<double,3> b{{b1,b2,b3}};
            std::vector<Geo::SurfacePoint> path; double len=-1;
            if(!g.trace(f,b,path,len)){ printf("trace false rep%d q%d face%d\n",rep,q,fi); ++failures; continue; }
            auto p0=m.point(v[0]),p1=m.point(v[1]),p2=m.point(v[2]);
            OpenMesh::Vec3d Q=p0*b1+p1*b2+p2*b3;
            double expect=sqrt(Q[0]*Q[0]+Q[1]*Q[1]);
            double sum=0,maxDup=0; int bad=0;
            for(size_t i=0;i+1<path.size();++i){ auto a=spPos(m,path[i]),c=spPos(m,path[i+1]); double dd=(a-c).norm(); sum+=dd;
                if(path[i].face!=path[i+1].face){ if(dd>maxDup)maxDup=dd; if(dd>1e-8)++bad; } }
            if(fabs(len-expect)>1e-6 || fabs(sum-len)>1e-9 || bad || maxDup>1e-8){
                printf("TRACE BAD rep%d q%d fi%d len=%.10f expect=%.10f sum=%.10f bad=%d maxDup=%.2e n=%zu\n",
                       rep,q,fi,len,expect,sum,bad,maxDup,path.size()); ++failures;
            }
        }
        printf("[jitter rep%d mode%d] maxVtxErr=%.2e windows=%zu traces=40 ok\n",rep,rep%3,maxErr,g.debugWindowCount());
    }
    printf("STRESS failures=%d\n",failures);
    return failures?1:0;
}
