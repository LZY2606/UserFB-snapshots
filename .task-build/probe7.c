/* scratch probe 7: read DECODER handle state after public decode */
#include "xvidcore/src/xvid.h"
#include "xvidcore/src/decoder.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#define W 48
#define H 32
int main(void){
  xvid_gbl_init_t g={0};g.version=XVID_VERSION;g.cpu_flags=XVID_CPU_FORCE;
  if(xvid_global(NULL,XVID_GBL_INIT,&g,NULL)){puts("init fail");return 1;}
  static unsigned char in[W*H*3/2], out[W*H*3/2], bits[W*H*8];
  for(int i=0;i<W*H*3/2;i++) in[i]=(unsigned char)(i*7+3);
  xvid_enc_create_t ec={0};ec.version=XVID_VERSION;ec.width=W;ec.height=H;
  ec.profile=XVID_PROFILE_AS_L4;ec.fincr=1;ec.fbase=25;ec.max_key_interval=100;
  ec.max_bframes=0;ec.num_threads=1;
  if(xvid_encore(NULL,XVID_ENC_CREATE,&ec,NULL)){puts("enc create fail");return 1;}
  xvid_dec_create_t dc={0};dc.version=XVID_VERSION;dc.width=W;dc.height=H;
  if(xvid_decore(NULL,XVID_DEC_CREATE,&dc,NULL)){puts("dec create fail");return 1;}
  xvid_enc_frame_t fr={0};xvid_enc_stats_t st={0};
  fr.version=st.version=XVID_VERSION;fr.vol_flags=XVID_VOL_GMC;
  fr.vop_flags=XVID_VOP_HALFPEL;fr.input.csp=XVID_CSP_I420;
  fr.input.plane[0]=in;fr.input.stride[0]=W;fr.type=XVID_TYPE_IVOP;fr.quant=4;
  fr.bitstream=bits;fr.length=sizeof(bits)-64;
  int n=xvid_encore(ec.handle,XVID_ENC_ENCODE,&fr,&st);
  printf("encoded=%d st.type=%d\n",n,st.type);
  memset(bits+n,0,64);
  { FILE*f=fopen(".task-build/probe7.m4v","wb"); fwrite(bits,1,n,f); fclose(f); }
  xvid_dec_frame_t df={0};xvid_dec_stats_t ds={0};
  df.version=ds.version=XVID_VERSION;df.general=XVID_LOWDELAY;
  df.bitstream=bits;df.length=n;df.output.csp=XVID_CSP_I420;
  df.output.plane[0]=out;df.output.stride[0]=W;
  int pos=0, loops=0, used=0;
  while(pos<n){ df.bitstream=bits+pos; df.length=n-pos; used=xvid_decore(dc.handle,XVID_DEC_DECODE,&df,&ds);
    printf("loop used=%d dstype=%d pos=%d\n",used,ds.type,pos); if(used<=0)break; pos+=used; if(++loops>10)break; if(ds.type>0)break; }
  DECODER *dec=(DECODER*)dc.handle;
  printf("visible output[0..7]: "); for(int i=0;i<8;i++)printf("%d ",out[i]); printf("\n");
  printf("refn0 y[0..7]:        "); for(int i=0;i<8;i++)printf("%d ",dec->refn[0].y[i]); printf("\n");
  printf("refn0 y[W-4..W+3]:    "); for(int i=W-4;i<W+4;i++)printf("%d ",dec->refn[0].y[i]); printf("\n");
  printf("mbs[0].mode=%d mvs0=%d,%d amv=%d,%d mcsel=%d\n",dec->last_mbs[0].mode,
         dec->last_mbs[0].mvs[0].x,dec->last_mbs[0].mvs[0].y,
         dec->last_mbs[0].amv.x,dec->last_mbs[0].amv.y,(int)dec->last_mbs[0].mcsel);
  printf("mbw=%u mbh=%u ew=%u\n",dec->mb_width,dec->mb_height,dec->edged_width);
  return 0;
}
