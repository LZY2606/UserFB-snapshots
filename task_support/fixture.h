/* Fixed input source and sink fixture only; no seek-fence implementation. */
#ifndef TASK_SEEK_FIXTURE_H
#define TASK_SEEK_FIXTURE_H
#include <framework/mlt.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
static int sample_image(mlt_frame frame,uint8_t **image,mlt_image_format *fmt,int *w,int *h,int writable){
 (void)writable;*w=16;*h=8;*fmt=mlt_image_yuv422;
 *image=mlt_pool_alloc(256);if(!*image)return 1;
 int pos=mlt_properties_get_int(MLT_FRAME_PROPERTIES(frame),"sample.position");
 for(int i=0;i<256;i+=2){(*image)[i]=(uint8_t)(16+pos%200);(*image)[i+1]=128;}
 mlt_frame_set_image(frame,*image,256,mlt_pool_release);return 0;
}
static int sample_audio(mlt_frame frame,void **buffer,mlt_audio_format *fmt,int *frequency,int *channels,int *samples){
 mlt_properties props=MLT_FRAME_PROPERTIES(frame);
 int pos=mlt_properties_get_int(props,"sample.position");
 *fmt=mlt_audio_f32le;*frequency=48000;*channels=2;
 int64_t first=mlt_audio_calculate_samples_to_position(30000.0/1001.0,48000,pos);
 if(*samples<0)return 1;
 float *pcm=mlt_pool_alloc((size_t)*samples*2*sizeof(float));if(!pcm)return 1;
 for(int i=0;i<*samples;i++){pcm[2*i]=(float)(first+i);pcm[2*i+1]=-(float)(first+i+1);}
 *buffer=pcm;mlt_frame_set_audio(frame,pcm,*fmt,(size_t)*samples*2*sizeof(float),mlt_pool_release);
 mlt_properties_set_int(props,"sample.requested",*samples);return 0;
}
static int sample_frame(mlt_producer source,mlt_frame *frame,int index){
 (void)index;mlt_position pos=mlt_producer_position(source);
 *frame=mlt_frame_init(MLT_PRODUCER_SERVICE(source));if(!*frame)return 1;
 mlt_frame_set_position(*frame,pos);mlt_properties props=MLT_FRAME_PROPERTIES(*frame);
 mlt_properties_set_position(props,"sample.position",pos);
 mlt_frame_push_get_image(*frame,sample_image);mlt_frame_push_audio(*frame,NULL);mlt_frame_push_audio(*frame,sample_audio);
 mlt_producer_prepare_next(source);return 0;
}
static mlt_profile sample_profile(void){
 mlt_factory_init(".task-build/empty-modules");
 mlt_profile p=calloc(1,sizeof(*p));if(!p)return NULL;
 p->frame_rate_num=30000;p->frame_rate_den=1001;p->width=16;p->height=8;p->progressive=1;
 p->sample_aspect_num=p->sample_aspect_den=1;p->display_aspect_num=2;p->display_aspect_den=1;p->colorspace=601;return p;
}
static mlt_producer sample_source(mlt_profile profile){
 mlt_producer p=mlt_producer_new(profile);if(!p)return NULL;p->get_frame=sample_frame;
 mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(p),"length",1000);mlt_producer_set_in_and_out(p,0,999);mlt_producer_set_speed(p,1);return p;
}
static int sink_start(mlt_consumer c){return mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(c),"sample.running",1);}
static int sink_stop(mlt_consumer c){return mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(c),"sample.running",0);}
static int sink_stopped(mlt_consumer c){return !mlt_properties_get_int(MLT_CONSUMER_PROPERTIES(c),"sample.running");}
static mlt_consumer sample_consumer(mlt_profile profile,mlt_producer source,int mode){
 mlt_consumer c=mlt_consumer_new(profile);if(!c)return NULL;
 mlt_service_set_profile(MLT_CONSUMER_SERVICE(c),profile);c->start=sink_start;c->stop=sink_stop;c->is_stopped=sink_stopped;
 mlt_properties p=MLT_CONSUMER_PROPERTIES(c);mlt_properties_set_int(p,"real_time",mode);mlt_properties_set_int(p,"audio_off",1);
 mlt_properties_set_int(p,"buffer",4);mlt_properties_set_int(p,"prefill",1);mlt_properties_set(p,"mlt_image_format","yuv422");
 if(mlt_consumer_connect(c,MLT_PRODUCER_SERVICE(source))){mlt_consumer_close(c);return NULL;}return c;
}
#endif
