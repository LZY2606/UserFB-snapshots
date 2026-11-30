#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>
#include "mapbox/earcut.hpp"
int main() {
    using P=std::array<double,2>;
    std::vector<std::vector<P>> polygon={
        {{0,0},{8,0},{8,8},{0,8}}, {{2,2},{2,6},{6,6},{6,2}}
    };
    const auto tris=mapbox::earcut<uint32_t>(polygon);
    std::vector<P> flat=polygon[0];
    flat.insert(flat.end(),polygon[1].begin(),polygon[1].end());
    assert(tris.size()==24);
    double area=0;
    for (size_t i=0;i<tris.size();i+=3) {
        const auto a=flat.at(tris[i]),b=flat.at(tris[i+1]),c=flat.at(tris[i+2]);
        area+=std::fabs((b[0]-a[0])*(c[1]-a[1])-(b[1]-a[1])*(c[0]-a[0]))/2;
    }
    assert(area==48);
    std::printf("BASELINE earcut triangles=%zu covered_area=%.0f\n",tris.size()/3,area);
}
