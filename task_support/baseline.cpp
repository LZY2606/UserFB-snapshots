#include <cassert>
#include <cstdio>
#include "agg_rasterizer_scanline_aa.h"
#include "agg_renderer_scanline.h"
#include "agg_renderer_base.h"
#include "agg_pixfmt_rgb.h"
#include "agg_scanline_u.h"
int main() {
    unsigned char pixels[8*8*3]={};
    agg::rendering_buffer buf(pixels,8,8,24);
    agg::pixfmt_rgb24 fmt(buf);
    agg::renderer_base<agg::pixfmt_rgb24> r(fmt);
    agg::rasterizer_scanline_aa<> raster;
    agg::scanline_u8 sl;
    raster.move_to_d(1.4,1);raster.line_to_d(6,1);raster.line_to_d(6,6);raster.line_to_d(1.4,6);raster.close_polygon();
    agg::render_scanlines_aa_solid(raster,sl,r,agg::rgba8(255,255,255));
    const int inside=pixels[3*(3*8+3)],edge=pixels[3*(3*8+1)],outside=pixels[0];
    assert(inside==255 && edge>0 && edge<255 && outside==0);
    printf("BASELINE AGG inside=%d edge=%d outside=%d\n",inside,edge,outside);
}
