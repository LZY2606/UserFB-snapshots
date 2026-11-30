#include <assert.h>
#include <stdio.h>
#include <math.h>
#define OLIVEC_IMPLEMENTATION
#include "olive.c"

int main(void) {
    uint32_t screen[6 * 6] = {0};
    uint32_t texture[] = {0xff2c51ddu};
    Olivec_Canvas target = olivec_canvas(screen, 6, 6, 6);
    Olivec_Canvas src = olivec_canvas(texture, 1, 1, 1);
    olivec_triangle3uv(target, 1, 1, 5, 1, 1, 5, 0, 0, 0, 0, 0, 0, 1, 1, 1, src);
    assert(screen[2 * 6 + 2] == texture[0] && screen[5 * 6 + 5] == 0);
    Olivec_Canvas view = olivec_subcanvas(target, 3, 3, 2, 2);
    assert(view.stride == 6 && view.width == 2 && view.height == 2);
    olivec_fill(view, 0xff112233u);
    assert(screen[21] == 0xff112233u && screen[28] == 0xff112233u);
    assert(screen[29] == 0 && screen[34] == 0);
    printf("BASELINE olive texture=%08x subcanvas_stride=%zu write=%08x\n",
           (unsigned)screen[14], view.stride, (unsigned)screen[21]);
    return 0;
}
