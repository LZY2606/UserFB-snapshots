#include "mapbox/earcut_forest.hpp"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <set>

int main() {
    using P=std::array<double,2>;
    const std::vector<std::vector<P>> rings={
      {{2,2},{2,6},{6,6},{6,2}},                         // inside ring 1
      {{0,0},{8,0},{8,8},{0,8},{0,0}},                  // original duplicate closing index
      {{3,3},{5,3},{5,5},{3,5}},                         // island inside ring 0
      {{10,0},{12,0},{12,2},{10,2}}
    };
    std::vector<uint32_t> indices;
    std::vector<mapbox::ForestShell> shells;
    std::size_t bad=999;
    assert(mapbox::triangulate_forest(rings,indices,shells,bad));
    assert(shells.size()==3 && indices.size()%3==0);
    std::set<std::size_t> ids;
    std::size_t expected=0;
    for(const auto &s:shells) {
        assert(s.firstTriangle==expected && s.triangleCount>0);
        ids.insert(s.ring); expected+=s.triangleCount;
    }
    assert(expected==indices.size()/3 && ids==std::set<std::size_t>({1,2,3}));
    std::vector<P> flat;
    for(const auto &ring:rings) flat.insert(flat.end(),ring.begin(),ring.end());
    double area=0;
    for(std::size_t i=0;i<indices.size();i+=3) {
        const auto a=flat.at(indices[i]), b=flat.at(indices[i+1]), c=flat.at(indices[i+2]);
        const double ar=std::abs((b[0]-a[0])*(c[1]-a[1])-(b[1]-a[1])*(c[0]-a[0]))*.5;
        assert(ar>0);
        area+=ar;
    }
    assert(std::abs(area-56)<1e-9);
    auto touching=rings; touching[0][0]={0,2};
    const auto old=indices;
    assert(!mapbox::triangulate_forest(touching,indices,shells,bad));
    assert(indices==old && shells.size()==3 && (bad==0 || bad==1));
    std::puts("FIXED_CONSUMER earcut forest area=56 original-index remap");
}
