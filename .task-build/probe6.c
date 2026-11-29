/* scratch probe 6: translation scale across acc for 1pt vs 2pt */
#include "xvidcore/src/motion/gmc.h"
#include "xvidcore/src/image/image.h"
#include <stdio.h>
#include <string.h>
int main(void){
  xvid_gbl_init_t g={0};g.version=XVID_VERSION;g.cpu_flags=XVID_CPU_FORCE;
  xvid_global(NULL,XVID_GBL_INIT,&g,NULL);
  int W=40,H=24,ew=W+2*EDGE_SIZE,eh=H+2*EDGE_SIZE;
  IMAGE ref;image_create(&ref,ew,eh);
  for(int y=0;y<H;y++)for(int x=0;x<W;x++)ref.y[y*ew+x]=(uint8_t)(17*x);
  image_setedges(&ref,ew,eh,W,H,0);
  for(int np=1;np<=2;np++)
  for(int acc=0;acc<4;acc++)
  for(int dv=1;dv<=2;dv++){
    WARPPOINTS wp;memset(&wp,0,sizeof wp); wp.duv[0].x=dv;
    NEW_GMC_DATA d;generate_GMCparameters(np,acc,&wp,W,H,&d);
    uint8_t o[16*64];memset(o,0xee,sizeof o);
    d.predict_16x16(&d,o,ref.y,16,ew,0,0,0);
    /* ramp 17/px; estimate shift*16 */
    printf("np=%d acc=%d dv=%d Uo=%d first=%d shift16=%d\n",np,acc,dv,d.Uo,o[0],(o[0]*16)/17);
  }
  return 0;
}
