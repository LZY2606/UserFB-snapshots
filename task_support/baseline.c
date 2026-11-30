#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "plutovg.h"
int main(void) {
    plutovg_surface_t *surface=plutovg_surface_create(12,8);
    plutovg_canvas_t *canvas=plutovg_canvas_create(surface);
    const plutovg_gradient_stop_t stops[]={{0,{1,0,0,1}},{1,{0,0,1,1}}};
    plutovg_paint_t *paint=plutovg_paint_create_linear_gradient(0,0,12,0,PLUTOVG_SPREAD_METHOD_PAD,stops,2,0);
    assert(paint && canvas);
    plutovg_canvas_set_paint(canvas,paint);
    plutovg_canvas_clip_rect(canvas,1,1,10,6);
    plutovg_canvas_paint(canvas);
    const unsigned char *bytes=plutovg_surface_get_data(surface);
    const int stride=plutovg_surface_get_stride(surface);
    const uint32_t *row=(const uint32_t *)(bytes+stride*4);
    const unsigned left_red=(row[2]>>16)&255, right_blue=row[9]&255;
    assert(row[0] == 0 && left_red > 180 && right_blue > 180);
    printf("BASELINE PlutoVG left_red=%u right_blue=%u outside_alpha=%u\n",left_red,right_blue,row[0]>>24);
    plutovg_paint_destroy(paint);
    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
}
