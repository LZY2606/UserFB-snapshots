#include "plutovg.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static uint32_t paint_at_middle(int mode,int radial) {
    const plutovg_gradient_stop_t stops[]={{0,{1,0,0,1}},{1,{0,0,1,0}}};
    plutovg_surface_t *s=plutovg_surface_create(5,5);
    plutovg_canvas_t *c=plutovg_canvas_create(s);
    plutovg_paint_t *p;
    if (radial)
        p=plutovg_paint_create_radial_gradient_oklch(.5f,2.5f,4,.5f,2.5f,0,PLUTOVG_SPREAD_METHOD_PAD,stops,2,NULL,mode);
    else
        p=plutovg_paint_create_linear_gradient_oklch(.5f,0,4.5f,0,PLUTOVG_SPREAD_METHOD_PAD,stops,2,NULL,mode);
    assert(p&&c);
    plutovg_canvas_set_paint(c,p);plutovg_canvas_paint(c);
    const uint32_t *row=(const uint32_t *)(plutovg_surface_get_data(s)+2*plutovg_surface_get_stride(s));
    uint32_t pixel=row[2];
    plutovg_paint_destroy(p);plutovg_canvas_destroy(c);plutovg_surface_destroy(s);
    return pixel;
}

static void discontinuity(void) {
    const plutovg_gradient_stop_t stops[]={
      {0,{1,0,0,1}},{.5f,{1,0,0,1}},{.5f,{0,1,0,1}},{1,{0,1,0,1}}
    };
    plutovg_surface_t*s=plutovg_surface_create(5,1);
    plutovg_canvas_t*c=plutovg_canvas_create(s);
    plutovg_paint_t*q=plutovg_paint_create_linear_gradient_oklch(.5f,0,4.5f,0,PLUTOVG_SPREAD_METHOD_PAD,stops,4,NULL,0);
    assert(q && c);
    plutovg_canvas_set_paint(c,q); plutovg_canvas_paint(c);
    const uint32_t *px=(const uint32_t *)plutovg_surface_get_data(s);
    assert(((px[1]>>16)&255)>=253 && ((px[1]>>8)&255)<=2);
    assert(((px[2]>>8)&255)>=253 && ((px[2]>>16)&255)<=2);
    plutovg_paint_destroy(q);plutovg_canvas_destroy(c);plutovg_surface_destroy(s);
}

int main(void) {
    for (int r=0;r<2;r++) for(int mode=0;mode<2;mode++) {
        const uint32_t p=paint_at_middle(mode,r);
        const int a=p>>24, red=(p>>16)&255, green=(p>>8)&255, blue=p&255;
        assert(a>=124 && a<=131 && abs(red-a)<=2 && green<=2 && blue<=2);
    }
    discontinuity();
    puts("FIXED_CONSUMER PlutoVG radial/linear midpoint transparent hue");
}
