/* scratch: generate a GMC S-VOP stream using library IVOP encoding + library VOL writer,
   then hand-written S-VOP with MBCoding. */
#include "xvidcore/src/xvid.h"
#include "xvidcore/src/encoder.h"
#include "xvidcore/src/decoder.h"
#include "xvidcore/src/bitstream/bitstream.h"
#include "xvidcore/src/bitstream/mbcoding.h"
#include "xvidcore/src/utils/mbfunctions.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
int xvid_global(void*,int,void*,void*);
#define W 40
#define H 26
int main(void){
  xvid_gbl_init_t g={0};g.version=XVID_VERSION;g.cpu_flags=XVID_CPU_FORCE;
  xvid_global(NULL,XVID_GBL_INIT,&g,NULL);
  /* Use library encoder to emit I VOL+VOP. */
  xvid_enc_create_t ec={0};ec.version=XVID_VERSION;ec.width=W;ec.height=H;
  ec.profile=XVID_PROFILE_AS_L4;ec.fincr=1;ec.fbase=25;ec.max_key_interval=100;
  ec.max_bframes=0;ec.num_threads=1;
  xvid_encore(NULL,XVID_ENC_CREATE,&ec,NULL);
  static unsigned char in[W*H*3/2], bits[1<<16];
  for(int i=0;i<W*H*3/2;i++) in[i]=(unsigned char)((i*7+3)&255);
  xvid_enc_frame_t fr={0};xvid_enc_stats_t st={0};
  fr.version=st.version=XVID_VERSION;fr.vol_flags=XVID_VOL_GMC;
  fr.vop_flags=XVID_VOP_HALFPEL;fr.input.csp=XVID_CSP_I420;
  fr.input.plane[0]=in;fr.input.stride[0]=W;fr.type=XVID_TYPE_IVOP;fr.quant=4;
  fr.bitstream=bits;fr.length=sizeof(bits)-64;
  int n=xvid_encore(ec.handle,XVID_ENC_ENCODE,&fr,&st);
  printf("enc n=%d type=%d\n",n,st.type);
  FILE*f=fopen(".task-build/libstream.m4v","wb");fwrite(bits,1,n,f);fclose(f);
  /* decode and print sprite fields */
  xvid_dec_create_t dc={0};dc.version=XVID_VERSION;dc.width=W;dc.height=H;
  xvid_decore(NULL,XVID_DEC_CREATE,&dc,NULL);
  static unsigned char out[W*H*3/2];
  xvid_dec_frame_t df={0};xvid_dec_stats_t ds={0};
  df.version=ds.version=XVID_VERSION;df.general=XVID_LOWDELAY;df.output.csp=XVID_CSP_I420;
  df.output.plane[0]=out;df.output.stride[0]=W;
  df.bitstream=bits;df.length=n;
  int u=xvid_decore(dc.handle,XVID_DEC_DECODE,&df,&ds);
  DECODER*dec=(DECODER*)dc.handle;
  printf("used=%d type=%d sprite_enable=%d pts=%d acc=%d wh=%ux%u ver=%d\n",u,ds.type,
    dec->sprite_enable,dec->sprite_warping_points,dec->sprite_warping_accuracy,dec->width,dec->height,dec->ver_id);
  return 0;
}
