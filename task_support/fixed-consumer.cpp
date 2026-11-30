#include "poly2tri/common/surface_field.h"
#include "poly2tri/poly2tri.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>

int main() {
    p2t::Point p[4]={{0,0},{2,0},{2,2},{0,2}};
    std::vector<p2t::Point*> loop={p,p+1,p+2,p+3};
    p2t::CDT cdt(loop);
    cdt.Triangulate();
    auto mesh=cdt.GetTriangles();
    assert(mesh.size()==2);
    std::vector<p2t::SurfaceFace> data;
    for(auto *t:mesh) {
        p2t::SurfaceFace face={};
        face.triangle=t;
        for(int corner=0;corner<3;corner++) {
            auto *point=t->GetPoint(corner);
            face.corners[corner]={2*point->x-3*point->y+1,2,-3};
        }
        data.push_back(face);
    }
    p2t::SurfaceField field;
    std::size_t badFace=99; int badEdge=-1;
    assert(field.build(data,badFace,badEdge));
    for(std::size_t i=0;i<mesh.size();i++) {
        p2t::SurfaceJet z={};
        assert(field.sample(i,1,1,z));
        assert(std::abs(z.value)<1e-8&&std::abs(z.dx-2)<1e-8&&std::abs(z.dy+3)<1e-8);
    }
    for(auto &v:data[1].corners) v.value+=1;
    assert(!field.build(data,badFace,badEdge));
    assert(badFace<2 && badEdge>=0 && badEdge<3);
    p2t::SurfaceJet retained={};
    assert(field.sample(0,1,1,retained) && std::abs(retained.value)<1e-8);
    int edge=-1;
    for(int e=0;e<3;e++) if(mesh[0]->GetNeighbor(e)==mesh[1]) edge=e;
    assert(edge>=0);
    const auto *u=mesh[0]->GetPoint((edge+1)%3), *v=mesh[0]->GetPoint((edge+2)%3);
    const double nx=v->y-u->y,ny=u->x-v->x;
    mesh[0]->MarkConstrainedEdge(edge);
    bool reverse=false;
    for(int e=0;e<3;e++) if(mesh[1]->GetNeighbor(e)==mesh[0]) {mesh[1]->MarkConstrainedEdge(e);reverse=true;}
    assert(reverse);
    for(std::size_t k=0;k<data.size();k++) for(int j=0;j<3;j++) {
        const auto *point=mesh[k]->GetPoint(j);
        const double multiplier=k==0?1.:3.;
        data[k].corners[j]={multiplier*(nx*(point->x-u->x)+ny*(point->y-u->y)),multiplier*nx,multiplier*ny};
    }
    assert(field.build(data,badFace,badEdge));
    p2t::SurfaceJet j0={},j1={};
    assert(field.sample(0,1,1,j0) && field.sample(1,1,1,j1));
    assert(std::abs(j0.value)<1e-8 && std::abs(j1.value)<1e-8);
    assert(std::abs(j0.dx-nx)<1e-8&&std::abs(j0.dy-ny)<1e-8);
    assert(std::abs(j1.dx-3*nx)<1e-8&&std::abs(j1.dy-3*ny)<1e-8);
    std::puts("FIXED_CONSUMER Poly2Tri shared value/gradient; rejected conflict without overwrite");
}
