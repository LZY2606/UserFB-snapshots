#include "xvid.h"
#include "sequence.h"
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
enum {W=64,H=64,N=6,SIZE=W*H*3/2};
static unsigned char snapshots[N][SIZE];
static int captured;
static void need(int ok,const char *what){if(!ok){fprintf(stderr,"XVID_SEQUENCE_FAIL %s\n",what);exit(5);}}
static void planes(xvid_image_t *im,unsigned char *buf){im->csp=XVID_CSP_PLANAR;im->plane[0]=buf;im->plane[1]=buf+W*H;im->plane[2]=buf+W*H+W*H/4;im->stride[0]=W;im->stride[1]=im->stride[2]=W/2;}
static int capture(void *handle,int opt,void *p1,void *p2){
 (void)handle;
 if(opt==XVID_PLG_INFO){((xvid_plg_info_t*)p1)->flags=0;return 0;}
 if(opt==XVID_PLG_CREATE){*(void**)p2=NULL;return 0;}
 if(opt==XVID_PLG_AFTER){xvid_plg_data_t *d=p1;need(d->frame_num>=0&&d->frame_num<N,"plugin frame");unsigned char *dst=snapshots[d->frame_num];for(int p=0;p<3;++p){int w=p?W/2:W,h=p?H/2:H;for(int y=0;y<h;++y)memcpy(dst+y*w,(unsigned char*)d->current.plane[p]+y*d->current.stride[p],w);dst+=w*h;}++captured;}
 return 0;
}
int task_sequence(unsigned flags,void (*observe)(void *,int)){
 xvid_gbl_init_t g={0};g.version=XVID_VERSION;g.cpu_flags=XVID_CPU_FORCE;need(xvid_global(NULL,XVID_GBL_INIT,&g,NULL)==0,"global");
 captured=0;memset(snapshots,0,sizeof snapshots);
 xvid_enc_plugin_t plugin={capture,NULL};xvid_enc_create_t c={0};c.version=XVID_VERSION;c.width=W;c.height=H;c.profile=0xf5;c.fincr=1;c.fbase=25;c.max_key_interval=1000;c.max_bframes=0;c.num_threads=1;c.num_slices=2;c.num_plugins=1;c.plugins=&plugin;
 need(xvid_encore(NULL,XVID_ENC_CREATE,&c,NULL)==0,"encoder create");if(observe)observe(c.handle,0);
 xvid_dec_create_t dc={0};dc.version=XVID_VERSION;dc.width=W;dc.height=H;need(xvid_decore(NULL,XVID_DEC_CREATE,&dc,NULL)==0,"decoder create");
 unsigned char input[SIZE],decoded[SIZE];unsigned char *stream=malloc(262144);need(stream!=NULL,"stream");
 uint64_t bytes=0,hash=1469598103934665603ULL,sse=0;int outputs=0,inter=0;
 for(int n=0;n<N;++n){for(int p=0;p<3;++p){int w=p?W/2:W,h=p?H/2:H,off=p==0?0:(p==1?W*H:W*H+W*H/4);for(int y=0;y<h;++y)for(int x=0;x<w;++x)input[off+y*w+x]=(unsigned char)((x*17+y*11+p*43+((x/7+y/9+n)%3)*79+n*7)&255);}
  xvid_enc_frame_t f={0};xvid_enc_stats_t st={0};f.version=st.version=XVID_VERSION;f.bitstream=stream;f.length=262144;f.type=n?XVID_TYPE_PVOP:XVID_TYPE_IVOP;f.quant=9+(n&1);f.vop_flags=XVID_VOP_HALFPEL|XVID_VOP_INTER4V|XVID_VOP_HQACPRED|XVID_VOP_TRELLISQUANT|XVID_VOP_MODEDECISION_RD|flags;f.motion=XVID_ME_ADVANCEDDIAMOND16|XVID_ME_HALFPELREFINE16|XVID_ME_HALFPELREFINE8|XVID_ME_CHROMA_PVOP;planes(&f.input,input);
  int len=xvid_encore(c.handle,XVID_ENC_ENCODE,&f,&st);need(len>0&&len<262144,"encode");bytes+=(unsigned)len;need(captured==n+1,"capture count");if(n)need(st.type==XVID_TYPE_PVOP,"P type");
  int off=0,found=0;
  while(off<len){xvid_dec_frame_t df={0};xvid_dec_stats_t ds={0};df.version=ds.version=XVID_VERSION;df.bitstream=stream+off;df.length=len-off;df.general=XVID_LOWDELAY;planes(&df.output,decoded);int used=xvid_decore(dc.handle,XVID_DEC_DECODE,&df,&ds);need(used>0&&used<=len-off,"decode progress");off+=used;if(ds.type>0){need(!found,"one decoded frame");found=1;++outputs;if(ds.type==XVID_TYPE_PVOP)++inter;need(memcmp(decoded,snapshots[n],SIZE)==0,"encoder decoder pixels");for(int i=0;i<SIZE;++i){hash=(hash^decoded[i])*1099511628211ULL;int d=(int)input[i]-decoded[i];sse+=(uint64_t)(d*d);}}}
  need(found,"decoded frame");if(observe)observe(c.handle,n+1);
 }
 need(outputs==N&&inter==N-1&&sse>0&&bytes>100,"content");
 printf("BASELINE_XVID frames=%d inter=%d bytes=%"PRIu64" sse=%"PRIu64" hash=%"PRIx64"\n",outputs,inter,bytes,sse,hash);
 need(xvid_encore(c.handle,XVID_ENC_DESTROY,NULL,NULL)==0,"encoder destroy");need(xvid_decore(dc.handle,XVID_DEC_DESTROY,NULL,NULL)==0,"decoder destroy");free(stream);return 0;
}
