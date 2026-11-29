#include "xvidcore/src/xvid.h"
#include "xvidcore/src/decoder.h"
#include "xvidcore/src/bitstream/bitstream.h"
#include <stdio.h>
#include <string.h>
int xvid_global(void*,int,void*,void*);
int main(int argc,char**argv){
  FILE*f=fopen(argv[1],"rb"); static unsigned char buf[1<<16];
  int n=fread(buf,1,sizeof buf,f); fclose(f);
  xvid_gbl_init_t g={0};g.version=XVID_VERSION;g.cpu_flags=XVID_CPU_FORCE;
  xvid_global(NULL,XVID_GBL_INIT,&g,NULL);
  xvid_dec_create_t dc={0};dc.version=XVID_VERSION;dc.width=40;dc.height=26;
  xvid_decore(NULL,XVID_DEC_CREATE,&dc,NULL);
  DECODER*dec=(DECODER*)dc.handle;
  Bitstream bs; BitstreamInit(&bs, buf, n);
  uint32_t rounding=0,quant=2,ff=0,fb=0,idc=0; WARPPOINTS wp; memset(&wp,0,sizeof wp);
  int ct=BitstreamReadHeaders(&bs,dec,&rounding,&quant,&ff,&fb,&idc,&wp);
  printf("ct=%d ver_id=%d vol_ver? shape=%u interlace=%d sprite_enable=%d pts=%d acc=%d wh=%ux%u quant=%u\n",
    ct,dec->ver_id,dec->shape,dec->interlacing,dec->sprite_enable,dec->sprite_warping_points,
    dec->sprite_warping_accuracy,dec->width,dec->height,quant);
  ct=BitstreamReadHeaders(&bs,dec,&rounding,&quant,&ff,&fb,&idc,&wp);
  printf("2nd ct=%d coding type? sprite_enable=%d\n",ct,dec->sprite_enable);
  return 0;
}
