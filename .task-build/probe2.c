/* scratch probe 2: explore production GMC prediction semantics */
#include "xvidcore/src/motion/gmc.h"
#include "xvidcore/src/image/image.h"
#include <stdio.h>
#include <string.h>

static int W = 40, H = 24; /* 40 not power of two, 24 not either */

static void fill(IMAGE *im, int stride)
{
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            im->y[y*stride+x] = (uint8_t)(17*x + 23*y + ((x*y)>>3));
    for (int y = 0; y < H/2; y++)
        for (int x = 0; x < W/2; x++) {
            im->u[y*(stride/2)+x] = (uint8_t)(31*x + 7*y + 5);
            im->v[y*(stride/2)+x] = (uint8_t)(11*x + 29*y + 9);
        }
    image_setedges(im, stride, H + 2*EDGE_SIZE, W, H, 0);
}

int main(void)
{
    xvid_gbl_init_t g = {0}; g.version = XVID_VERSION; g.cpu_flags = XVID_CPU_FORCE;
    xvid_global(NULL, XVID_GBL_INIT, &g, NULL);

    int ew = W + 2*EDGE_SIZE, eh = H + 2*EDGE_SIZE;
    IMAGE ref; image_create(&ref, ew, eh);
    fill(&ref, ew);

    /* translation by 1/4 pel exactly: accuracy 1 -> duv[0].x = 1 */
    for (int acc = 0; acc <= 3; acc++) {
        WARPPOINTS wp; memset(&wp, 0, sizeof wp);
        wp.duv[0].x = 1;
        NEW_GMC_DATA d;
        generate_GMCparameters(1, acc, &wp, W, H, &d);
        uint8_t out[16*32];
        memset(out, 0xcd, sizeof out);
        d.predict_16x16(&d, out, ref.y, 16, ew, 0, 0, 0);
        printf("acc=%d Uo=%d quad=%d ", acc, d.Uo, 1 << acc);
        for (int x = 0; x < 6; x++) printf("%d ", out[x]);
        printf("\n");
    }
    printf("ref row0: ");
    for (int x = 0; x < 8; x++) printf("%d ", ref.y[x]);
    printf("\n");

    /* nearest/truncation check on offsets with known ramp */
    /* translation by duv=1 at acc=0 means half-pel shift? */
    return 0;
}
