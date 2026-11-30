#include <assert.h>
#include <stdio.h>
#include "src/nanosvg.h"
#include "src/nanosvgrast.h"
int main(void) {
    char svg[] = "<svg width='12' height='12' xmlns='http://www.w3.org/2000/svg'>"
      "<path id='knob' fill='#3366aa' fill-rule='evenodd' d='M1 1 H11 V11 H1 Z M4 4 H8 V8 H4 Z'/></svg>";
    NSVGimage *image = nsvgParse(svg, "px", 96);
    assert(image && image->shapes && image->shapes->paths->next);
    unsigned char pixels[12*12*4];
    NSVGrasterizer *r=nsvgCreateRasterizer();
    assert(r);
    nsvgRasterize(r, image, 0, 0, 1, pixels, 12, 12, 48);
    const unsigned char body=pixels[4*(2*12+2)+3], hole=pixels[4*(6*12+6)+3];
    assert(body == 255 && hole == 0);
    printf("BASELINE NanoSVG paths=2 body_alpha=%u hole_alpha=%u\n", body, hole);
    nsvgDeleteRasterizer(r);
    nsvgDelete(image);
}
