/* scratch: decode my hand-built stream through the real decoder and log VOL parse */
#include "xvidcore/src/xvid.h"
#include "xvidcore/src/decoder.h"
#include "xvidcore/src/bitstream/bitstream.h"
#include <stdio.h>
#include <string.h>
int xvid_global(void*,int,void*,void*);
int main(int argc,char**argv){
  FILE*f=fopen(argv[1],"rb"); if(!f){perror("open");return 1;}
  static unsigned char buf[1<<16]; int n=fread(buf,1,sizeof buf,f); fclose(f);
  xvid_gbl_init_t g={0};g.version=XVID_VERSION;g.cpu_flags=XVID_CPU_FORCE;
  xvid_global(NULL,XVID_GBL_INIT,&g,NULL);
  xvid_dec_create_t dc={0};dc.version=XVID_VERSION;dc.width=40;dc.height=26;
  xvid_decore(NULL,XVID_DEC_CREATE,&dc,NULL);
  static unsigned char out[40*26*3/2];
  xvid_dec_frame_t df={0};xvid_dec_stats_t ds={0};
  df.version=ds.version=XVID_VERSION;df.general=XVID_LOWDELAY;df.output.csp=XVID_CSP_I420;
  df.output.plane[0]=out;df.output.stride[0]=40;
  int sc[32],ns=0;
  for(int i=0;i+3<n && ns<32;i++) if(buf[i]==0&&buf[i+1]==0&&buf[i+2]==1) sc[ns++]=i;
  fprintf(stderr,"startcodes:"); for(int i=0;i<ns;i++)fprintf(stderr," %d(%02x)",sc[i],buf[sc[i]+3]); fprintf(stderr,"\n");
  for(int i=0;i<ns;i++){
    int off=sc[i]; int len=(i+1<ns?sc[i+1]:n)-off;
    if(i+1<ns) len = sc[i+1]-off; else len = n-off;
    df.bitstream=buf+off; df.length=len;
    int u=xvid_decore(dc.handle,XVID_DEC_DECODE,&df,&ds);
    fprintf(stderr,"unit %d off=%d len=%d used=%d type=%d sprite_enable=%d pts=%d acc=%d\n",
      i,off,len,u,ds.type,((DECODER*)dc.handle)->sprite_enable,((DECODER*)dc.handle)->sprite_warping_points,
      ((DECODER*)dc.handle)->sprite_warping_accuracy);
  }
  return 0;
}
