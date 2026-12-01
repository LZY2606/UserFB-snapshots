#include <OpenMesh/Core/Mesh/TriMesh_ArrayKernelT.hh>
#include <OpenMesh/Tools/Geodesic/ExactGeodesicT.hh>
#include <cstdio>
#include <cmath>
#include <chrono>
#include <cstdlib>

struct DT : OpenMesh::DefaultTraits { typedef OpenMesh::Vec3d Point; typedef OpenMesh::Vec3d Normal; };
using Mesh = OpenMesh::TriMesh_ArrayKernelT<DT>;
using Geo = OpenMesh::Geodesic::ExactGeodesicT<Mesh>;

static Mesh buildGrid(int W,int H,bool flip){
    Mesh m;
    std::vector<std::vector<OpenMesh::VertexHandle>> g(W+1,std::vector<OpenMesh::VertexHandle>(H+1));
    for(int i=0;i<=W;++i) for(int j=0;j<=H;++j) g[i][j]=m.add_vertex(Mesh::Point(i*1.0,j*1.0,0));
    for(int i=0;i<W;++i) for(int j=0;j<H;++j){
        auto a=g[i][j],b=g[i+1][j],c=g[i+1][j+1],d=g[i][j+1];
        if(!flip){m.add_face(a,b,c);m.add_face(a,c,d);} else {m.add_face(a,b,d);m.add_face(b,c,d);}
    }
    return m;
}
int main(int argc,char**argv){
    setvbuf(stdout,nullptr,_IONBF,0);
    int W=argc>1?atoi(argv[1]):10; int flip=argc>2?atoi(argv[2]):0;
    Mesh m=buildGrid(W,W,flip);
    printf("built W=%d faces=%d verts=%d\n",W,m.n_faces(),m.n_vertices());
    Geo g(m);
    auto t0=std::chrono::steady_clock::now();
    bool ok=g.solve(m.vertex_handle(0));
    auto t1=std::chrono::steady_clock::now();
    double ms=std::chrono::duration<double,std::milli>(t1-t0).count();
    double maxErr=0;
    for(int i=0;i<m.n_vertices();++i){auto p=m.point(m.vertex_handle(i));double eu=hypot(p[0],p[1]);
        maxErr=std::max(maxErr,fabs(g.distance(m.vertex_handle(i))-eu));}
    printf("solve ok=%d %.1fms win=%zu maxErr=%.2e\n",ok,ms,g.debugWindowCount(),maxErr);
    return 0;
}
