#include <assert.h>
#include <stdio.h>
#define NANOSVG_IMPLEMENTATION
#define NANOSVGRAST_IMPLEMENTATION
#include "nanosvg.h"
#include "nanosvgrast.h"

int main(void) {
    char svg[] = "<svg xmlns='http://www.w3.org/2000/svg' width='12' height='8' viewBox='0 0 6 4'><g fill='#ff0000' transform='translate(1,0)'><rect x='1' y='1' width='2' height='2'/></g></svg>";
    NSVGimage *image = nsvgParse(svg, "px", 96);
    NSVGrasterizer *rast = nsvgCreateRasterizer();
    unsigned char rgba[12 * 8 * 4] = {0};
    assert(image && image->shapes && rast && image->width == 12.f && image->height == 8.f);
    nsvgRasterize(rast, image, 0, 0, 1, rgba, 12, 8, 48);
    const unsigned char *inside = &rgba[(3*12+5)*4];
    assert(inside[0] == 255 && inside[1] == 0 && inside[3] == 255 && rgba[3] == 0);
    printf("BASELINE nanosvg viewport=12x8 inherited_red=%u outside_alpha=%u\n", inside[0], rgba[3]);
    nsvgDeleteRasterizer(rast);
    nsvgDelete(image);
    return 0;
}
