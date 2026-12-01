#include <OpenMesh/Core/Mesh/TriMesh_ArrayKernelT.hh>
#include <OpenMesh/Tools/Geodesic/ExactGeodesicT.hh>
#include <cstdio>
#include <cmath>
#include <array>
#include <vector>
struct DT:OpenMesh::DefaultTraits{typedef OpenMesh::Vec3d Point;typedef OpenMesh::Vec3d Normal;};
using Mesh=OpenMesh::TriMesh_ArrayKernelT<DT>;
using Geo=OpenMesh::Geodesic::ExactGeodesicT<Mesh>;
static int F=0;
#define CK(c) do{if(!(c)){printf("FAIL %s:%d %s\n",__FILE__,__LINE__,#c);++F;}}while(0)
int main(){
    // 6x4 grid, vertex index = i*(H+1)+j with H=4
    int W=6,H=4;
    Mesh m;
    std::vector<std::vector<Mesh::VertexHandle>> g(W+1,std::vector<Mesh::VertexHandle>(H+1));
    for(int i=0;i<=W;++i)for(int j=0;j<=H;++j)g[i][j]=m.add_vertex(Mesh::Point(i*1.0,j*1.0,0));
    for(int i=0;i<W;++i)for(int j=0;j<H;++j){auto a=g[i][j],b=g[i+1][j],c=g[i+1][j+1],d=g[i][j+1];
        if((i+j)&1){m.add_face(a,b,c);m.add_face(a,c,d);}else{m.add_face(a,b,d);m.add_face(b,c,d);}}
    int sources[2]={2*(H+1)+1, 3*(H+1)+0}; // interior (2,1), boundary bottom (3,0)
    const char* names[2]={"interior(2,1)","boundary(3,0)"};
    for(int s=0;s<2;++s){
        Geo geo(m);
        auto sv=m.vertex_handle(sources[s]);
        CK(geo.solve(sv));
        double maxErr=0;
        double sx=m.point(sv)[0], sy=m.point(sv)[1];
        for(int i=0;i<m.n_vertices();++i){auto p=m.point(m.vertex_handle(i));
            double eu=hypot(p[0]-sx,p[1]-sy);
            maxErr=std::max(maxErr,fabs(geo.distance(m.vertex_handle(i))-eu));}
        printf("[%s] maxErr=%.2e win=%zu\n",names[s],maxErr,geo.debugWindowCount());
        CK(maxErr<1e-8);
        // trace a random interior face centroid and compare euclid to source
        for(int f=0;f<m.n_faces();f+=5){
            auto it=m.cfv_iter(Mesh::FaceHandle(f));
            auto p0=m.point(*it);++it;auto p1=m.point(*it);++it;auto p2=m.point(*it);
            std::array<double,3> b{{1.0/3,1.0/3,1.0/3}};
            auto q=p0/3+p1/3+p2/3;
            double eu=hypot(q[0]-sx,q[1]-sy);
            std::vector<Geo::SurfacePoint> path;double len=-1;
            CK(geo.trace(Mesh::FaceHandle(f),b,path,len));
            CK(fabs(len-eu)<1e-7);
            double sum=0,maxDup=0;int bad=0;
            auto pos=[&](const Geo::SurfacePoint&sp){auto jt=m.cfv_iter(sp.face);auto a=m.point(*jt);++jt;auto bb=m.point(*jt);++jt;auto c=m.point(*jt);return a*sp.bary[0]+bb*sp.bary[1]+c*sp.bary[2];};
            for(size_t i=0;i+1<path.size();++i){auto a=pos(path[i]),b2=pos(path[i+1]);double d=(a-b2).norm();sum+=d;
                if(path[i].face!=path[i+1].face){maxDup=std::max(maxDup,d);if(d>1e-8)++bad;}}
            CK(fabs(sum-len)<1e-9 && bad==0 && maxDup<=1e-8);
        }
    }
    printf("SRCProbe failures=%d\n",F);
    return F?1:0;
}
