#include <cassert>
#include <cstdio>
#include "gli/texture2d_array.hpp"
#include "gli/generate_mipmaps.hpp"
int main() {
    gli::texture2d_array a(gli::FORMAT_RGBA8_UNORM_PACK8,{8,4},2,3);
    for(int l=0;l<2;l++) for(int y=0;y<4;y++) for(int x=0;x<8;x++) {
        const gli::u8vec4 v(l==0?255:0,l==1?255:0,0,(x<4)?255:0);
        a.store<gli::u8vec4>({x,y},l,0,v);
    }
    auto m=gli::generate_mipmaps(a,gli::FILTER_LINEAR);
    auto first=m.load<gli::u8vec4>({0,0},0,1);
    auto second=m.load<gli::u8vec4>({0,0},1,1);
    assert(m.layers()==2 && m.levels()==3 && first.r>0 && second.g>0);
    assert(first.g==0 && second.r==0);
    std::puts("baseline ok");
}
