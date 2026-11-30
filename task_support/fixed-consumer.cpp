#include "core/glyph-mipmap.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>

int main() {
    using namespace msdfgen;
    Shape shape;
    auto &c=shape.addContour();
    c.addEdge(EdgeHolder(Point2(0,0),Point2(0,1)));
    c.addEdge(EdgeHolder(Point2(0,1),Point2(1,1)));
    c.addEdge(EdgeHolder(Point2(1,1),Point2(1,0)));
    c.addEdge(EdgeHolder(Point2(1,0),Point2(0,0)));
    edgeColoringSimple(shape,3);
    std::vector<float> a(4*4*6,-17), b(2*2*4,-17), c1(4,-17);
    const std::vector<GlyphMipTarget> levels={
      {a.data(),a.size(),24,1,0,4,4}, {b.data(),b.size(),8,0,0,2,2}, {c1.data(),c1.size(),4,0,0,1,1}
    };
    assert(generateGlyphMips(shape,0,0,2,2,2,FILL_NONZERO,levels));
    assert(std::fabs(c1[3]-.25f)<.016f && std::isfinite(c1[0]));
    assert(std::fabs(previewGlyphMip(levels,.5,.5,2,2)-.25f)<.016f);
    for(int y=0;y<4;y++) for(int x=0;x<24;x++)
        if(x<4 || x>=20) assert(a[24*y+x]==-17);
    auto invalid=levels;
    invalid[2].capacity=3;
    const auto prior=a;
    assert(!generateGlyphMips(shape,0,0,2,2,2,FILL_NONZERO,invalid));
    assert(a==prior);
    std::puts("FIXED_CONSUMER msdfgen coverage=.25 neighbors=untouched");
}
