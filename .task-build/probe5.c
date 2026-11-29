/* scratch: determine idct DC scaling (dev only) */
#include "xvidcore/src/xvid.h"
#include "xvidcore/src/dct/idct.h"
#include "xvidcore/src/quant/quant.h"
#include <stdio.h>
#include <string.h>
int xvid_global(void*,int,void*,void*);
int main(void){
  xvid_gbl_init_t g={0};g.version=XVID_VERSION;g.cpu_flags=XVID_CPU_FORCE;
  xvid_global(NULL,XVID_GBL_INIT,&g,NULL);
  for(int d=0; d<=2047; d+= (d<40?4:256)){
    int16_t b[64]; memset(b,0,sizeof b); b[0]=d;
    idct(b);
    printf("dc=%4d -> idct[0]=%4d row=%d %d\n", d, b[0], b[1], b[8]);
  }
  /* dequant intra: qcoeff 128, dcscalar 8, quant=4 */
  int16_t coeff[64], data[64]; memset(coeff,0,sizeof coeff); coeff[0]=128;
  dequant_h263_intra(data, coeff, 4, 8, NULL);
  printf("dequant dc coeff128 q4 -> %d\n", data[0]);
  idct(data); printf("after idct: %d\n", data[0]);
  return 0;
}
