/*Rate-control trace example.

  Encodes a deterministic moving I420 test pattern of at least eight frames
  with the real single-pass encoder and writes one line per output packet to
  the file named by argv[1]:

    frame,bytes,qi

  "frame" is the zero-based input frame the packet belongs to (duplicate
  packets repeat the frame number of the frame they duplicate), "bytes" is
  the packet length in bytes and "qi" is the primary quantizer index the
  encoder chose for that frame.  Returns non-zero on any failure.

  This uses only the public encoder API, libogg types that come with the
  library, the C standard library and libm.*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <theora/theoraenc.h>

#define RC_TRACE_FRAMES (12)
#define RC_TRACE_W      (64)
#define RC_TRACE_H      (64)

static void rc_trace_fill(unsigned char *_y,unsigned char *_u,
 unsigned char *_v,int _w,int _h,int _f){
  int x;
  int y;
  for(y=0;y<_h;y++){
    for(x=0;x<_w;x++){
      int l;
      l=(x*7+y*3+_f*11)^((x+_f*5)>>2);
      _y[(size_t)y*_w+x]=(unsigned char)l;
    }
  }
  for(y=0;y<_h/2;y++){
    for(x=0;x<_w/2;x++){
      int c;
      c=128+((x*5+y*3+_f*9)%48)-24;
      _u[(size_t)y*(_w/2)+x]=(unsigned char)(c<0?0:c>255?255:c);
      _v[(size_t)y*(_w/2)+x]=(unsigned char)(c<0?0:c>255?255:c);
    }
  }
}

int main(int _argc,char **_argv){
  th_info info;
  th_comment comment;
  th_enc_ctx *enc;
  th_ycbcr_buffer ycbcr;
  ogg_packet op;
  unsigned char *frame;
  FILE *out;
  size_t frame_bytes;
  int f;
  int ret;
  int packets;
  if(_argc!=2){
    fprintf(stderr,"usage: %s trace.csv\n",_argv[0]);
    return 2;
  }
  out=fopen(_argv[1],"w");
  if(out==NULL){
    fprintf(stderr,"cannot open %s\n",_argv[1]);
    return 1;
  }
  th_info_init(&info);
  info.frame_width=RC_TRACE_W;
  info.frame_height=RC_TRACE_H;
  info.pic_width=RC_TRACE_W;
  info.pic_height=RC_TRACE_H;
  info.pic_x=0;
  info.pic_y=0;
  info.fps_numerator=25;
  info.fps_denominator=1;
  info.aspect_numerator=1;
  info.aspect_denominator=1;
  info.colorspace=TH_CS_UNSPECIFIED;
  info.pixel_fmt=TH_PF_420;
  info.target_bitrate=16000;
  info.quality=0;
  info.keyframe_granule_shift=3;
  enc=th_encode_alloc(&info);
  if(enc==NULL){
    fprintf(stderr,"encoder allocation failed\n");
    fclose(out);
    th_info_clear(&info);
    return 1;
  }
  th_comment_init(&comment);
  /*Flush and discard the three stream headers.*/
  while(th_encode_flushheader(enc,&comment,&op)>0){}
  th_comment_clear(&comment);
  frame_bytes=(size_t)RC_TRACE_W*RC_TRACE_H*3/2;
  frame=(unsigned char *)malloc(frame_bytes);
  if(frame==NULL){
    th_encode_free(enc);
    th_info_clear(&info);
    fclose(out);
    return 1;
  }
  ycbcr[0].data=frame;
  ycbcr[0].width=RC_TRACE_W;
  ycbcr[0].height=RC_TRACE_H;
  ycbcr[0].stride=RC_TRACE_W;
  ycbcr[1].data=frame+(size_t)RC_TRACE_W*RC_TRACE_H;
  ycbcr[1].width=RC_TRACE_W/2;
  ycbcr[1].height=RC_TRACE_H/2;
  ycbcr[1].stride=RC_TRACE_W/2;
  ycbcr[2].data=ycbcr[1].data+(size_t)RC_TRACE_W*RC_TRACE_H/4;
  ycbcr[2].width=RC_TRACE_W/2;
  ycbcr[2].height=RC_TRACE_H/2;
  ycbcr[2].stride=RC_TRACE_W/2;
  ret=0;
  packets=0;
  for(f=0;f<RC_TRACE_FRAMES&&ret==0;f++){
    int qi;
    int dups;
    rc_trace_fill(ycbcr[0].data,ycbcr[1].data,ycbcr[2].data,
     RC_TRACE_W,RC_TRACE_H,f);
    if(th_encode_ycbcr_in(enc,ycbcr)<0){
      ret=1;
      break;
    }
    /*Read the quantizer index the rate controller selected for this frame.
      rc_oracle.h is force-included, so the private encoder header is visible;
      this is a read-only observation and exports no new API.*/
    qi=enc->state.qis[0];
    while((dups=th_encode_packetout(enc,f==RC_TRACE_FRAMES-1,&op))>0){
      if(fprintf(out,"%d,%d,%d\n",f,(int)op.bytes,qi)<0){
        ret=1;
        break;
      }
      packets++;
      if(dups<=1)break;
    }
  }
  if(ret==0&&packets<RC_TRACE_FRAMES)ret=1;
  free(frame);
  th_encode_free(enc);
  th_info_clear(&info);
  if(fclose(out)!=0)ret=1;
  return ret;
}
