#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <theora/theoraenc.h>
#include <theora/theoradec.h>
#define REQUIRE(x) do {if(!(x)){fprintf(stderr,"baseline line=%d failed: %s\n",__LINE__,#x);return 1;}}while(0)
int main(void){
 th_info i,di;th_comment c,dc;th_setup_info *setup=NULL;th_dec_ctx *d;th_enc_ctx *e;
 th_ycbcr_buffer y,out;ogg_packet p;unsigned char pixels[64*64*3/2];
 int f,k,h,frames=0,nonempty=0;long bytes=0;uint64_t checksum=0;ogg_int64_t gp;
 th_info_init(&i);th_info_init(&di);th_comment_init(&c);th_comment_init(&dc);
 i.frame_width=i.pic_width=64;i.frame_height=i.pic_height=64;i.fps_numerator=25;i.fps_denominator=1;
 i.aspect_numerator=i.aspect_denominator=1;i.pixel_fmt=TH_PF_420;i.target_bitrate=40000;i.quality=0;i.keyframe_granule_shift=4;
 e=th_encode_alloc(&i);REQUIRE(e!=NULL);
 for(h=0;th_encode_flushheader(e,&c,&p)>0;h++) REQUIRE(th_decode_headerin(&di,&dc,&setup,&p)>=0);
 REQUIRE(h==3);d=th_decode_alloc(&di,setup);REQUIRE(d!=NULL);th_setup_free(setup);
 y[0].data=pixels;y[0].width=y[0].height=y[0].stride=64;
 for(k=1;k<3;k++){y[k].data=pixels+4096+(k-1)*1024;y[k].width=y[k].height=y[k].stride=32;}
 for(f=0;f<24;f++){
  for(k=0;k<4096;k++)pixels[k]=(unsigned char)((k*7+(k/64)*13+f*9)^((k+f*11)>>3));
  memset(pixels+4096,128,2048);REQUIRE(th_encode_ycbcr_in(e,y)==0);
  REQUIRE(th_encode_packetout(e,f==23,&p)>0);REQUIRE(p.bytes>=0);bytes+=p.bytes;nonempty+=p.bytes>0;
  REQUIRE(th_decode_packetin(d,&p,&gp)>=0);REQUIRE(th_decode_ycbcr_out(d,out)==0);
  REQUIRE(out[0].width==64&&out[0].height==64);for(k=0;k<64;k++)checksum=checksum*33+out[0].data[k*out[0].stride+(f%64)];frames++;
 }
 REQUIRE(frames==24&&bytes>0&&nonempty>1&&checksum!=0);
 printf("THEORA_BASELINE frames=%d coded=%d bytes=%ld checksum=%llu\n",frames,nonempty,bytes,(unsigned long long)checksum);
 th_decode_free(d);th_encode_free(e);th_comment_clear(&c);th_comment_clear(&dc);th_info_clear(&i);th_info_clear(&di);return 0;
}
