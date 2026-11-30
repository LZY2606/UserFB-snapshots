#include "agg_lcd_text.h"
#include <cstdlib>
#include <cstring>
#include <cassert>
#include <cstdio>

int main() {
    constexpr int w=8, h=8;
    unsigned char rgb[w*h*3]={}, bgr[w*h*3]={}, tiles[w*h*3]={}, gray[w*h*3]={}, mixed[w*h*3]={};
    agg::path_storage path;
    path.move_to(1.4,1); path.line_to(6,1); path.line_to(6,6);
    path.line_to(1.4,6); path.close_polygon();
    const agg::trans_affine identity, skew(1,.06,.03,1,0,0);
    const agg::rgba8 white(255,255,255);
    using R=agg::LcdTextResult;
    assert(agg::render_lcd_text(path,identity,rgb,w,h,3*w,0,0,w,h,false,true,white)==R::lcd);
    assert(agg::render_lcd_text(path,identity,bgr,w,h,3*w,0,0,w,h,true,true,white)==R::lcd);
    const int edge=3*(3*w+1), body=3*(3*w+4);
    assert(rgb[edge] != rgb[edge+2] && rgb[body]==255 && rgb[0]==0);
    for (int i=0;i<w*h;i++) {
        assert(rgb[3*i]==bgr[3*i+2] && rgb[3*i+1]==bgr[3*i+1] && rgb[3*i+2]==bgr[3*i]);
    }
    assert(agg::render_lcd_text(path,identity,tiles,w,h,3*w,0,0,2,h,false,true,white)==R::lcd);
    assert(agg::render_lcd_text(path,identity,tiles,w,h,3*w,2,0,w,h,false,true,white)==R::lcd);
    assert(std::memcmp(rgb,tiles,sizeof rgb)==0);
    assert(agg::render_lcd_text(path,skew,gray,w,h,3*w,0,0,w,h,false,true,white)==R::gray);
    assert(gray[body]>0 && gray[edge]==gray[edge+1] && gray[edge+1]==gray[edge+2]);
    const agg::rgba8 half(255,255,255,128);
    assert(agg::render_lcd_text(path,identity,mixed,w,h,3*w,0,0,w,h,false,true,half)==R::lcd);
    assert(mixed[body]>=186 && mixed[body]<=190 && mixed[body]==mixed[body+1]);
    unsigned char untouched[w*h*3];
    std::memset(untouched,37,sizeof untouched);
    assert(agg::render_lcd_text(path,identity,untouched,w,h,3*w,0,0,w,h,false,false,white)==R::gray);
    for (unsigned char value:untouched) assert(value==37);
    std::puts("FIXED_CONSUMER AGG rgb=swapped tile=same skew=gray");
}
