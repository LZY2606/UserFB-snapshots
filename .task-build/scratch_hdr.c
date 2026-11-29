/* scratch: parse my stream headers with the library's own reader */
#include "xvidcore/src/xvid.h"
#include "xvidcore/src/decoder.h"
#include "xvidcore/src/bitstream/bitstream.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
int xvid_global(void*,int,void*,void*);
int main(int argc,char**argv){
  FILE*f=fopen(argv[1],"rb"); static unsigned char buf[1<<16];
  int n=fread(buf,1,sizeof buf,f); fclose(f);
  xvid_gbl_init_t g={0};g.version=XVID_VERSION;g.cpu_flags=XVID_CPU_FORCE;
  xvid_global(NULL,XVID_GBL_INIT,&g,NULL);
  xvid_dec_create_t dc={0};dc.version=XVID_VERSION;dc.width=40;dc.height=26;
  xvid_decore(NULL,XVID_DEC_CREATE,&dc,NULL);
  DECODER*dec=(DECODER*)dc.handle;
  /* position bitstream at the VOL start code and let BitstreamReadHeaders run */
  int off=0;
  Bitstream bs; BitstreamInit(&bs, buf+off, n-off);
  int rounding=0,quant=2,ff=0,fb=0,idc=0; WARPPOINTS wp; memset(&wp,0,sizeof wp);
  for(int iter=0;iter<8;iter++){
    int ct=BitstreamReadHeaders(&bs,dec,&rounding,&quant,&ff,&fb,&idc,&wp);
    fprintf(stderr,"iter%d ct=%d sprite_enable=%d pts=%d acc=%d shape=%u wh=%ux%u ver=%d quant=%d fcode=%d round=%d\n",
      iter,ct,dec->sprite_enable,dec->sprite_warping_points,dec->sprite_warping_accuracy,
      dec->shape,dec->width,dec->height,dec->ver_id,quant,ff,rounding);
    if(ct==-1||ct==0) break;
    if(ct>=0) break;
  }
  return 0;
}
