#include <cassert>
#include <cstdio>
#include <vector>
#include "poly2tri/poly2tri.h"
int main() {
    p2t::Point points[]={{0,0},{6,0},{6,4},{0,4}};
    std::vector<p2t::Point*> polygon;
    for(auto &point:points) polygon.push_back(&point);
    p2t::CDT mesh(polygon);
    mesh.Triangulate();
    auto faces=mesh.GetTriangles();
    int constraints=0,neighbors=0;
    for(auto *face:faces) for(int e=0;e<3;e++) {
        constraints+=face->constrained_edge[e];
        for(auto *other:faces) if(face->GetNeighbor(e)==other) ++neighbors;
    }
    assert(faces.size()==2 && constraints==4 && neighbors==2);
    std::printf("BASELINE Poly2Tri triangles=%zu boundary=%d neighbor_refs=%d\n",faces.size(),constraints,neighbors);
}
