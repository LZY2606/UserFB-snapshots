#include <stdio.h>
#include <string.h>
#include "common/global.h"
#include "common/types.h"
#include "common/common_frame.h"
#define W 32
#define H 32
int main(void){
  yuv_frame_t fr; deblock_data_t dd[(W/4)*(H/4)];
  create_yuv_frame_lbd(&fr,W,H,420,0,0,8,8);
  memset(dd,0,sizeof(dd)); int sb=W/4;
  for(int y=0;y<H;y++)for(int x=0;x<W;x++) fr.y[y*fr.stride_y+x]= x<16?30:220;
  /* edge x=16: 4x4 cells columns 3 (p) and 4 (q) */
  for(int y=0;y<H/4;y++){ dd[y*sb+3].mode=MODE_INTRA; dd[y*sb+4].mode=MODE_INTRA; dd[y*sb+3].size=8; dd[y*sb+4].size=8; }
  unsigned before=fr.y[0*fr.stride_y+16];
  deblock_frame_y_lbd(&fr,dd,W,H,51,8,NULL);
  printf("qp51 x16 row0 before=%u after=%u changed=%d\n",before,fr.y[0*fr.stride_y+16],fr.y[0*fr.stride_y+16]!=before);
  return 0;
}
