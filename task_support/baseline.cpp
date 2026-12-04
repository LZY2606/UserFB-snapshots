#define MICROGL_USE_STD_MATH
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <microgl/canvas.h>
#include <microgl/bitmaps/bitmap.h>
#include <microgl/pixel_coders/RGB888_PACKED_32.h>
#include <microgl/samplers/flat_color.h>
static void require(bool ok, const char* s) { if (!ok) { std::fprintf(stderr,"FAIL %s\n",s); std::exit(1); } }
int main() {
    using namespace microgl;
    using C = canvas<bitmap<coder::RGB888_PACKED_32>, CANVAS_OPT_64_BIT_FREE>;
    C c(48,32);
    c.clear({255,255,255,255});
    microtess::path<float,std::vector> path;
    path.moveTo({8,16}).lineTo({40,16});
    sampling::flat_color<> black({0,0,0,255});
    c.drawPathStroke<blendmode::Normal,porterduff::FastSourceOverOnOpaque,false>(
       black, matrix_3x3<float>::identity(), path, 6.f,
       microtess::stroke_cap::round, microtess::stroke_line_join::round,
       4, std::vector<int>{}, 0, 255);
    auto red = [&](int x,int y) { color_t value; coder::RGB888_PACKED_32 coder; coder.decode(c.pixels()[y*48+x],value); return value.r; };
    require(red(20,16)==0,"stroke interior");
    require(red(20,5)==255,"stroke exterior");
    int count=0;
    for(int y=0;y<32;++y) for(int x=0;x<48;++x) if(red(x,y)<128) ++count;
    require(count>=180 && count<=250,"nonempty bounded stroke coverage");
    c.updateClipRect(0,0,16,32);
    c.clear({255,255,255,255});
    c.drawPathStroke<blendmode::Normal,porterduff::FastSourceOverOnOpaque,false>(
       black, matrix_3x3<float>::identity(), path, 6.f,
       microtess::stroke_cap::round, microtess::stroke_line_join::round,
       4, std::vector<int>{}, 0, 255);
    require(red(12,16)==0 && red(20,16)==255,"device clip gates stroke");
    std::printf("BASELINE_STROKE coverage=%d interior=0 exterior=255 clip=ok\n",count);
}
