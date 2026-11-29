/* scratch probe: understand production coordinate conventions. Not part of tests. */
#include "xvidcore/src/motion/gmc.h"
#include "xvidcore/src/image/image.h"
#include "xvidcore/src/image/interpolate8x8.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void dump_plane(const char *tag, const uint8_t *p, int stride, int w, int h)
{
    printf("%s\n", tag);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) printf("%3d ", p[y*stride+x]);
        printf("\n");
    }
}

int main(void)
{
    xvid_gbl_init_t g = {0}; g.version = XVID_VERSION; g.cpu_flags = XVID_CPU_FORCE;
    xvid_global(NULL, XVID_GBL_INIT, &g, NULL);
    init_GMC(XVID_CPU_FORCE);

    const int width = 24, height = 16; /* not powers of two */
    /* edged image with legal edges */
    IMAGE ref;
    image_create(&ref, width + 2*EDGE_SIZE, height + 2*EDGE_SIZE);
    int stride = width + 2*EDGE_SIZE;
    /* fill visible with x coordinate; then setedges */
    for (int y = 0; y < height; y++)
        for (int x = 0; x < width; x++)
            ref.y[(y)*stride + x] = (uint8_t)x;
    for (int y = 0; y < height/2; y++)
        for (int x = 0; x < width/2; x++) {
            ref.u[(y)*(stride/2) + x] = (uint8_t)x;
            ref.v[(y)*(stride/2) + x] = (uint8_t)x;
        }
    image_setedges(&ref, stride, height + 2*EDGE_SIZE, width, height, 0);

    WARPPOINTS wp;
    memset(&wp, 0, sizeof(wp));
    wp.duv[0].x = 8; wp.duv[0].y = 0;
    wp.duv[1].x = 0; wp.duv[1].y = 0;
    wp.duv[2].x = 0; wp.duv[2].y = 0;

    for (int a = 0; a <= 3; a++) {
        NEW_GMC_DATA gmc;
        generate_GMCparameters(1, a, &wp, width, height, &gmc);
        printf("acc=%d num_wp=%d Uo=%d Vo=%d Uco=%d Vco=%d\n", a, gmc.num_wp, gmc.Uo, gmc.Vo, gmc.Uco, gmc.Vco);
        uint8_t out[16*64];
        gmc.predict_16x16(&gmc, out, ref.y, stride, stride, 0, 0, 0);
        dump_plane("luma", out, 16, 16, 4);
        uint8_t uo[8*32], vo[8*32];
        gmc.predict_8x8(&gmc, uo, ref.u, vo, ref.v, stride/2, stride/2, 0, 0, 0);
        dump_plane("chroma", uo, 8, 8, 4);
        VECTOR mv; gmc.get_average_mv(&gmc, &mv, 0, 0, 0);
        printf("amv=%d,%d\n", mv.x, mv.y);
    }
    return 0;
}
