#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "plutovg.h"

int main(void) {
    plutovg_surface_t *surface = plutovg_surface_create(8, 4);
    plutovg_canvas_t *canvas = plutovg_canvas_create(surface);
    assert(canvas);
    plutovg_canvas_save(canvas);
    plutovg_canvas_clip_rect(canvas, 0, 0, 4, 4);
    uint32_t source[2] = {0xffff0000u, 0xff00ff00u};
    plutovg_surface_t *texture = plutovg_surface_create_for_data((unsigned char *)source, 2, 1, 8);
    assert(texture);
    plutovg_paint_t *paint = plutovg_paint_create_texture(texture, PLUTOVG_TEXTURE_TYPE_TILED, 1.f, NULL);
    assert(paint);
    plutovg_canvas_set_paint(canvas, paint);
    plutovg_canvas_fill_rect(canvas, 0, 0, 8, 4);
    plutovg_canvas_restore(canvas);
    uint32_t inside, repeated, outside;
    const unsigned char *data = plutovg_surface_get_data(surface);
    memcpy(&inside, data + 4, 4);
    memcpy(&repeated, data + 12, 4);
    memcpy(&outside, data + 6*4, 4);
    assert(inside == 0xff00ff00u && repeated == inside && outside == 0);
    printf("BASELINE plutovg tiled_argb=%08x repeat=1 outside=%08x\n", (unsigned)inside, (unsigned)outside);
    plutovg_paint_destroy(paint);
    plutovg_surface_destroy(texture);
    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    return 0;
}
