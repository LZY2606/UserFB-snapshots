/* Required future-API caller; supplies no motion transport, feedback or QP solver. */
#include "xvid.h"
#include <stdlib.h>
#include "aq_values.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>
enum {W=64,H=48,M=W*H/256,N=6,SIZE=W*H*3/2};
static void require(int ok,const char *where){if(!ok){fprintf(stderr,"TEMPORAL_CONSUMER_FAIL %s\n",where);exit(9);}}
static void image(xvid_image_t *im,unsigned char *b){im->csp=XVID_CSP_PLANAR;im->plane[0]=b;im->plane[1]=b+W*H;im->plane[2]=b+W*H+W*H/4;im->stride[0]=W;im->stride[1]=im->stride[2]=W/2;}
static void read_stats(void *e,uint64_t accepted,uint64_t encoded){
 xvid_temporal_aq_stats_t s={0},t={0};double u[M],v[M];unsigned char q[M],r[M];
 require(xvid_temporal_aq_get(e,&s,u,q,M)==1,"get");require(task_aq_values_valid(&s,u,q,M),"finite values and mass");
 require(s.accepted==accepted&&s.encoded==encoded,"input identity");
 require(xvid_temporal_aq_get(e,&t,v,r,M)==1,"read twice");
 require(s.accepted==t.accepted&&s.encoded==t.encoded&&s.analyses==t.analyses&&s.frame_index==t.frame_index&&s.pending==t.pending,"stable counts");
 require(s.feedback_mass==t.feedback_mass&&s.propagated_mass==t.propagated_mass&&s.projection_cost==t.projection_cost,"stable scalar values");
 require(memcmp(u,v,sizeof u)==0&&memcmp(q,r,sizeof q)==0,"stable arrays");
 if(encoded)require(s.analyses>0,"production analysis");
 require(xvid_temporal_aq_get(e,&t,NULL,NULL,0)==1,"stats only");
 unsigned char before[sizeof t];memcpy(before,&t,sizeof t);memcpy(v,u,sizeof u);memcpy(r,q,sizeof q);
 require(xvid_temporal_aq_get(NULL,&t,v,r,M)==0,"null handle");
 require(xvid_temporal_aq_get(e,NULL,v,r,M)==0,"null stats");
 require(xvid_temporal_aq_get(e,&t,v,r,M-1)==0,"short arrays");
 require(memcmp(&t,before,sizeof t)==0&&memcmp(v,u,sizeof u)==0&&memcmp(r,q,sizeof q)==0,"invalid read unchanged");
}
static unsigned decoded_frames;static uint64_t decoded_hash=1469598103934665603ULL;
static void decode(void *d,unsigned char *stream,int len){
 int off=0,found=0;unsigned char out[SIZE];
 while(off<len){xvid_dec_frame_t f={0};xvid_dec_stats_t s={0};f.version=s.version=XVID_VERSION;f.bitstream=stream+off;f.length=len-off;f.general=XVID_LOWDELAY;image(&f.output,out);int used=xvid_decore(d,XVID_DEC_DECODE,&f,&s);require(used>0&&used<=len-off,"decode progress");off+=used;if(s.type>0){require(!found,"one decoded frame");found=1;++decoded_frames;for(int i=0;i<SIZE;++i)decoded_hash=(decoded_hash^out[i])*1099511628211ULL;}}
 require(found,"decoded content");
}
int main(void){
 xvid_gbl_init_t g={0};g.version=XVID_VERSION;g.cpu_flags=XVID_CPU_FORCE;require(xvid_global(NULL,XVID_GBL_INIT,&g,NULL)==0,"global");
 xvid_enc_create_t c={0};c.version=XVID_VERSION;c.width=W;c.height=H;c.fincr=1;c.fbase=25;c.max_key_interval=1000;c.num_threads=1;c.num_slices=1;c.profile=0xf5;c.global=XVID_GLOBAL_TEMPORAL_AQ;
 require(xvid_encore(NULL,XVID_ENC_CREATE,&c,NULL)==0,"create");read_stats(c.handle,0,0);
 xvid_dec_create_t d={0};d.version=XVID_VERSION;d.width=W;d.height=H;require(xvid_decore(NULL,XVID_DEC_CREATE,&d,NULL)==0,"decoder");
 unsigned char input[SIZE];unsigned char *stream=malloc(262144);require(stream!=NULL,"buffer");uint64_t outputs=0,bytes=0;
 for(int n=0;n<N;++n){for(int p=0;p<3;++p){int w=p?W/2:W,h=p?H/2:H,off=p==0?0:(p==1?W*H:W*H+W*H/4);for(int y=0;y<h;++y)for(int x=0;x<w;++x)input[off+y*w+x]=(unsigned char)(((x+n)*3+y*5+((x+n)/8%2)*91+p*37)&255);}
  xvid_enc_frame_t f={0};xvid_enc_stats_t s={0};f.version=s.version=XVID_VERSION;f.bitstream=stream;f.length=262144;f.type=n?XVID_TYPE_PVOP:XVID_TYPE_IVOP;f.quant=12;f.vop_flags=XVID_VOP_HALFPEL|XVID_VOP_MODEDECISION_RD;f.motion=XVID_ME_ADVANCEDDIAMOND16|XVID_ME_HALFPELREFINE16;image(&f.input,input);
  int len=xvid_encore(c.handle,XVID_ENC_ENCODE,&f,&s);require(n<2?len==0:len>0,"two frame lookahead");memset(input,0,sizeof input);
  if(len>0){++outputs;bytes+=(unsigned)len;decode(d.handle,stream,len);}read_stats(c.handle,n+1,outputs);
 }
 int ended=0;for(int n=0;n<4;++n){xvid_enc_frame_t f={0};xvid_enc_stats_t s={0};f.version=s.version=XVID_VERSION;f.input.csp=XVID_CSP_NULL;f.bitstream=stream;f.length=262144;int len=xvid_encore(c.handle,XVID_ENC_ENCODE,&f,&s);if(len==XVID_ERR_END){ended=1;break;}require(len>0,"flush tail");++outputs;bytes+=(unsigned)len;decode(d.handle,stream,len);read_stats(c.handle,N,outputs);}
 require(ended&&outputs==N&&decoded_frames==N&&bytes>100&&decoded_hash!=1469598103934665603ULL,"complete stream");read_stats(c.handle,N,N);
 require(xvid_encore(c.handle,XVID_ENC_DESTROY,NULL,NULL)==0,"destroy");require(xvid_decore(d.handle,XVID_DEC_DESTROY,NULL,NULL)==0,"decoder destroy");free(stream);puts("TEMPORAL_AQ_CONSUMER_COMPLETE");return 0;
}
