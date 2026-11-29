/* scratch probe 3: vertical subpixel behavior */
#include "xvidcore/src/motion/gmc.h"
#include "xvidcore/src/image/image.h"
#include <stdio.h>
#include <string.h>

static int W = 40, H = 24;
int main(void)
{
    xvid_gbl_init_t g = {0}; g.version = XVID_VERSION; g.cpu_flags = XVID_CPU_FORCE;
    xvid_global(NULL, XVID_GBL_INIT, &g, NULL);
    int ew = W + 2*EDGE_SIZE, eh = H + 2*EDGE_SIZE;
    IMAGE ref; image_create(&ref, ew, eh);
    for (int y=0;y<H;y++) for (int x=0;x<W;x++) ref.y[y*ew+x]=(uint8_t)(23*y + 1*x);
    image_setedges(&ref, ew, eh, W, H, 0);
    printf("col0 rows: %d %d %d %d\n", ref.y[0], ref.y[ew], ref.y[2*ew], ref.y[3*ew]);
    for (int acc=0; acc<=3; acc++) {
        WARPPOINTS wp; memset(&wp,0,sizeof wp);
        wp.duv[0].y = 1;
        NEW_GMC_DATA d; generate_GMCparameters(1, acc, &wp, W, H, &d);
        uint8_t out[16*64]; memset(out,0xee,sizeof out);
        d.predict_16x16(&d, out, ref.y, 16, ew, 0, 0, 0);
        printf("acc=%d Uo=%d Vo=%d Vo>>16=%d out col0: %d %d %d %d\n",
               acc, d.Uo, d.Vo, d.Vo>>16, out[0], out[16], out[32], out[48]);
    }
    /* 2-point: rotation constraint; probe dU/dV */
    WARPPOINTS w2; memset(&w2,0,sizeof w2);
    w2.duv[0].x=0; w2.duv[0].y=0; w2.duv[1].x=4; w2.duv[1].y=0;
    for (int acc=0; acc<=3; acc++) {
        NEW_GMC_DATA d; generate_GMCparameters(2, acc, &w2, W, H, &d);
        printf("2pt acc=%d dU=%d,%d dV=%d,%d Uo=%d Vo=%d Uco=%d Vco=%d\n",
               acc, d.dU[0],d.dU[1],d.dV[0],d.dV[1],d.Uo,d.Vo,d.Uco,d.Vco);
    }
    return 0;
}
