#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <assert.h>
#include <x264.h>
static FILE *bits,*trace;
static unsigned outputs,fillers,bframes,idrs;
static size_t bytes;
static double max_cost_error;
static void save(x264_nal_t *n,int count,int length,const x264_picture_t *out){
 int i,sum=0;
 if(!length){assert(!count);return;}
 assert(length>0&&count>0);
 for(i=0;i<count;i++){assert(n[i].i_payload>0);sum+=n[i].i_payload;assert(fwrite(n[i].p_payload,1,n[i].i_payload,bits)==(size_t)n[i].i_payload);fillers+=n[i].i_type==12;idrs+=n[i].i_type==5;}
 assert(sum==length);bytes+=sum;
 fprintf(trace,"%u %lld %lld %.17g %.17g %.17g %.17g\n",outputs,(long long)out->i_pts,(long long)out->i_dts,out->hrd_timing.cpb_initial_arrival_time,out->hrd_timing.cpb_final_arrival_time,out->hrd_timing.cpb_removal_time,out->hrd_timing.dpb_output_time);
 {double e=fabs((out->hrd_timing.cpb_final_arrival_time-out->hrd_timing.cpb_initial_arrival_time)*256000.0-sum*8.0);if(e>max_cost_error)max_cost_error=e;}
 bframes+=IS_X264_TYPE_B(out->i_type);outputs++;
}
int main(int argc,char **argv){
 x264_param_t p;x264_picture_t in,out;x264_t *h;x264_nal_t *nal;int nn,r,f,x,y,c;
 char bpath[4096],tpath[4096];int observe=argc==3&&!strcmp(argv[2],"observe");
 assert(argc>=2);assert(snprintf(bpath,sizeof bpath,"%s.264",argv[1])>0);assert(snprintf(tpath,sizeof tpath,"%s.tsv",argv[1])>0);
 bits=fopen(bpath,"wb");trace=fopen(tpath,"w");assert(bits&&trace);
 assert(x264_param_default_preset(&p,"ultrafast",NULL)==0);
 p.i_width=96;p.i_height=64;p.i_bitdepth=8;p.i_csp=X264_CSP_I420;
 p.i_fps_num=30000;p.i_fps_den=1001;p.i_timebase_num=1001;p.i_timebase_den=30000;p.b_vfr_input=0;
 p.i_threads=2;p.b_sliced_threads=0;p.i_sync_lookahead=0;p.rc.i_lookahead=8;
 p.i_bframe=3;p.i_bframe_adaptive=0;p.i_bframe_pyramid=X264_B_PYRAMID_NORMAL;p.i_frame_reference=3;
 p.i_keyint_max=24;p.i_keyint_min=24;p.i_scenecut_threshold=0;p.b_open_gop=0;
 p.b_aud=1;p.b_repeat_headers=1;p.b_annexb=1;p.i_log_level=X264_LOG_ERROR;
 p.rc.i_rc_method=X264_RC_ABR;p.rc.i_bitrate=256;p.rc.i_vbv_max_bitrate=256;p.rc.i_vbv_buffer_size=256;p.rc.f_vbv_buffer_init=0.9;p.rc.b_filler=1;p.i_nal_hrd=X264_NAL_HRD_CBR;
 h=x264_encoder_open(&p);assert(h);assert(x264_picture_alloc(&in,X264_CSP_I420,96,64)==0);
 for(f=0;f<72;f++){
  for(c=0;c<3;c++)for(y=0;y<(c?32:64);y++)for(x=0;x<(c?48:96);x++)
   in.img.plane[c][y*in.img.i_stride[c]+x]=(uint8_t)(f<48?(c?128:40):(c?128+((x+y+f)&15):(x*13+y*7+f*11+71)&255));
  in.i_pts=f;in.i_type=X264_TYPE_AUTO;r=x264_encoder_encode(h,&nal,&nn,&in,&out);assert(r>=0);save(nal,nn,r,&out);
 }
 while(x264_encoder_delayed_frames(h)){r=x264_encoder_encode(h,&nal,&nn,NULL,&out);assert(r>=0);save(nal,nn,r,&out);}
 assert(outputs==72&&fillers>0&&bframes>0&&idrs>=3);
 assert(fclose(bits)==0&&fclose(trace)==0);x264_picture_clean(&in);x264_encoder_close(h);
 if(!observe)assert(max_cost_error<1e-5);
 printf("X264_BASELINE frames=%u bytes=%zu filler_nals=%u bframes=%u idr_slices=%u cost_error_bits=%.9g observe=%d\n",outputs,bytes,fillers,bframes,idrs,max_cost_error,observe);
 puts("X264_BASELINE_OK");return 0;
}
