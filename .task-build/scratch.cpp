#include <OpenMesh/Core/Mesh/TriMesh_ArrayKernelT.hh>
#include <OpenMesh/Tools/Geodesic/ExactGeodesicT.hh>
#include <cstdio>
#include <cmath>
#include <vector>
#include <array>

struct DT : OpenMesh::DefaultTraits { typedef OpenMesh::Vec3d Point; typedef OpenMesh::Vec3d Normal; };
using Mesh = OpenMesh::TriMesh_ArrayKernelT<DT>;
using Geo = OpenMesh::Geodesic::ExactGeodesicT<Mesh>;

static int failures = 0;
#define CHECK(cond) do { if(!(cond)){ printf("CHECK FAIL %s:%d %s\n",__FILE__,__LINE__,#cond); ++failures; } } while(0)

static OpenMesh::Vec3d spPos(const Mesh& m, const Geo::SurfacePoint& sp) {
    auto it = m.cfv_iter(sp.face);
    auto p0 = m.point(*it); ++it; auto p1 = m.point(*it); ++it; auto p2 = m.point(*it);
    return p0*sp.bary[0] + p1*sp.bary[1] + p2*sp.bary[2];
}

static void checkPath(const Mesh& m, const std::vector<Geo::SurfacePoint>& path, double len, double expectLen, const char* tag) {
    double sum = 0;
    for (size_t i=0;i+1<path.size();++i) {
        auto a = spPos(m,path[i]); auto b = spPos(m,path[i+1]);
        sum += (a-b).norm();
        // adjacent records: same face OR coincident duplicate
        bool sameFace = path[i].face == path[i+1].face;
        double d = (a-b).norm();
        if (!sameFace && d > 1e-8) {
            printf("[%s] BAD adjacency i=%zu faces %d/%d dist=%.3e\n", tag, i, path[i].face.idx(), path[i+1].face.idx(), d);
            ++failures;
        }
        if (sameFace && (d < -1)) {}
    }
    printf("[%s] n=%zu sumLen=%.12f retLen=%.12f expect=%.12f\n", tag, path.size(), sum, len, expectLen);
    CHECK(fabs(sum-len)<1e-9);
    CHECK(fabs(len-expectLen)<1e-7);
}

int main() {
    {
        Mesh m;
        auto v0=m.add_vertex(Mesh::Point(0,0,0));
        auto v1=m.add_vertex(Mesh::Point(3,0,0));
        auto v2=m.add_vertex(Mesh::Point(3,1,0));
        auto v3=m.add_vertex(Mesh::Point(0,1,0));
        auto f1=m.add_face(v0,v1,v2);
        auto f2=m.add_face(v0,v2,v3);
        Geo geo(m);
        CHECK(geo.solve(v0));
        printf("d(v2)=%.12f exp %.12f  d(v3)=%.12f exp1  d(v1)=%.12f exp3\n",
               geo.distance(v2), sqrt(10.0), geo.distance(v3), geo.distance(v1));
        CHECK(fabs(geo.distance(v2)-sqrt(10.0))<1e-9);
        CHECK(fabs(geo.distance(v3)-1.0)<1e-9);
        CHECK(fabs(geo.distance(v1)-3.0)<1e-9);
        std::array<double,3> b{{1.0/3,1.0/3,1.0/3}};
        std::vector<Geo::SurfacePoint> path; double len=-1;
        CHECK(geo.trace(f1,b,path,len));
        // Q = centroid of f1 = (2, 1/3); straight to source v0=(0,0)
        checkPath(m,path,len,sqrt(37.0)/3.0,"planar-center-f1");
        for (auto& sp: path) { auto p=spPos(m,sp); printf("  rec face=%d bary=(%.6f,%.6f,%.6f) pos=(%.9f,%.9f,%.9f)\n", sp.face.idx(), sp.bary[0],sp.bary[1],sp.bary[2], p[0],p[1],p[2]); }
    }
    printf("failures=%d\n", failures);
    return failures?1:0;
}
