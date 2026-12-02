#define NANOSVG_IMPLEMENTATION
#include "src/nanosvg.h"
#define NANOSVGRAST_IMPLEMENTATION
#include "src/nanosvgrast.h"

#include <assert.h>
#include <stdio.h>

int main(void)
{
    char svg[] =
        "<svg xmlns='http://www.w3.org/2000/svg' width='8' height='6' viewBox='0 0 8 6'>"
        "<rect x='0' y='0' width='8' height='6' fill='#224466'/>"
        "<image href='memory:two_colors' x='1' y='1' width='6' height='4'/>"
        "<rect x='5' y='1' width='2' height='3' fill='#ddaa44'/>"
        "</svg>";
    NSVGimage *image = nsvgParse(svg, "px", 96.0f);
    assert(image && image->width == 8.0f && image->height == 6.0f);
    unsigned count = 0;
    for (NSVGshape *shape = image->shapes; shape; shape = shape->next) ++count;
    assert(count == 2);
    NSVGrasterizer *rasterizer = nsvgCreateRasterizer();
    assert(rasterizer);
    unsigned char rgba[8*6*4] = {0};
    nsvgRasterize(rasterizer, image, 0, 0, 1, rgba, 8, 6, 8*4);
    const unsigned char *background = rgba + (2*8+2)*4;
    const unsigned char *front = rgba + (2*8+5)*4;
    assert(background[0]==34 && background[1]==68 && background[2]==102 && background[3]==255);
    assert(front[0]==221 && front[1]==170 && front[2]==68 && front[3]==255);
    printf("image baseline shapes=%u background=%u,%u,%u front=%u,%u,%u\n",
           count,background[0],background[1],background[2],front[0],front[1],front[2]);
    nsvgDeleteRasterizer(rasterizer);
    nsvgDelete(image);
}
