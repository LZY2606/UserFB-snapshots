#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <theora/theoradec.h>
#include "encint.h"
#define W 64
#define H 64
static void frame(unsigned char*b,int f){int y,x;for(y=0;y<H;y++)for(x=0;x<W;x++)b[y*W+x]=(unsigned char)((x*7+y*3+f*11)^((x+f*5)>>2));memset(b+W*H,128,W*H/2);}
int main(void){th_info info,di;th_comment c,dc;th_setup_info*su=NULL;th_dec_ctx*d;th_enc_ctx*e;th_ycbcr_buffer y,out;ogg_packet op;unsigned char*buf;int f,i;
 th_info_init(&info);th_info_init(&di);th_comment_init(&c);th_comment_init(&dc);
 info.frame_width=info.pic_width=W;info.frame_height=info.pic_height=H;info.fps_numerator=25;info.fps_denominator=1;info.aspect_numerator=1;info.aspect_denominator=1;info.pixel_fmt=TH_PF_420;info.target_bitrate=20000;info.quality=0;info.keyframe_granule_shift=3;
 e=th_encode_alloc(&info);{unsigned kf=8;th_encode_ctl(e,TH_ENCCTL_SET_KEYFRAME_FREQUENCY_FORCE,&kf,sizeof(kf));}
 while(th_encode_flushheader(e,&c,&op)>0)th_decode_headerin(&di,&dc,&su,&op);
 d=th_decode_alloc(&di,su);
 buf=malloc(W*H*3/2);
 for(f=0;f<8;f++){
  int want=(f==2?2:f==5?1:0);
  frame(buf,f);
  y[0].data=buf;y[0].width=y[0].height=y[0].stride=W;
  for(i=1;i<3;i++){y[i].data=buf+W*H+(i-1)*W*H/4;y[i].width=y[i].height=y[i].stride=W/2;}
  if(want){th_encode_ctl(e,TH_ENCCTL_SET_DUP_COUNT,&want,sizeof(want));}
  th_encode_ycbcr_in(e,y);
  while(th_encode_packetout(e,f==7,&op)>0){
   int dr=th_decode_packetin(d,&op,NULL);
   printf("f=%d dup=%d pkt bytes=%d gp=%lld granfr=%lld dec=%d\n",f,want,(int)op.bytes,(long long)op.granulepos,(long long)th_granule_frame(d,op.granulepos),dr);
  }
 }
 free(buf);th_decode_free(d);th_setup_free(su);th_encode_free(e);th_comment_clear(&c);th_comment_clear(&dc);th_info_clear(&info);th_info_clear(&di);return 0;}
