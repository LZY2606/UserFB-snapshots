#include "fixture.h"
#include <stdio.h>
#define CHECK(x) do{if(!(x)){fprintf(stderr,"BASELINE_FAIL line=%d\n",__LINE__);return 1;}}while(0)
int main(void){
 mlt_profile profile=sample_profile();CHECK(profile);
 int modes[]={0,-1,-2};
 for(int i=0;i<3;i++){
  mlt_producer source=sample_source(profile);CHECK(source);mlt_consumer c=sample_consumer(profile,source,modes[i]);CHECK(c);
  CHECK(mlt_consumer_start(c)==0);
  for(int n=0;n<3;n++){
   mlt_frame f=mlt_consumer_rt_frame(c);CHECK(f);CHECK(mlt_frame_get_position(f)==n);
   uint8_t *img=NULL;mlt_image_format fmt=mlt_image_yuv422;int w=16,h=8;
   CHECK(mlt_frame_get_image(f,&img,&fmt,&w,&h,0)==0);CHECK(img&&img[0]==16+n);mlt_frame_close(f);
  }
  CHECK(mlt_consumer_stop(c)==0);mlt_consumer_close(c);mlt_producer_close(source);
  printf("MLT_LEGACY_MODE_OK mode=%d frames=0,1,2 pixels=16,17,18\n",modes[i]);
 }
 mlt_producer source=sample_source(profile);CHECK(source);
 mlt_playlist list=mlt_playlist_new(profile);CHECK(list);CHECK(mlt_playlist_append_io(list,source,100,119)==0);
 mlt_tractor inner=mlt_tractor_new(),outer=mlt_tractor_new();CHECK(inner&&outer);
 mlt_service_set_profile(MLT_TRACTOR_SERVICE(inner),profile);mlt_service_set_profile(MLT_TRACTOR_SERVICE(outer),profile);
 CHECK(mlt_tractor_set_track(inner,MLT_PLAYLIST_PRODUCER(list),0)==0);CHECK(mlt_tractor_set_track(outer,MLT_TRACTOR_PRODUCER(inner),0)==0);
 CHECK(mlt_producer_seek(MLT_TRACTOR_PRODUCER(outer),7)==0);
 mlt_frame f=NULL;CHECK(mlt_service_get_frame(MLT_TRACTOR_SERVICE(outer),&f,0)==0);CHECK(f);
 uint8_t *img=NULL;mlt_image_format fmt=mlt_image_yuv422;int w=16,h=8;CHECK(mlt_frame_get_image(f,&img,&fmt,&w,&h,0)==0);CHECK(img&&img[0]==123);mlt_frame_close(f);
 mlt_tractor_close(outer);mlt_tractor_close(inner);mlt_playlist_close(list);mlt_producer_close(source);
 source=sample_source(profile);CHECK(source);CHECK(mlt_producer_seek(source,10)==0);
 CHECK(mlt_service_get_frame(MLT_PRODUCER_SERVICE(source),&f,0)==0&&f);
 void *pcm=NULL;mlt_audio_format af=mlt_audio_f32le;int rate=48000,channels=2,samples=1602;
 CHECK(mlt_frame_get_audio(f,&pcm,&af,&rate,&channels,&samples)==0);CHECK(pcm&&samples==1602);
 CHECK(((float*)pcm)[0]==16016.0f&&((float*)pcm)[3202]==17617.0f);
 CHECK(mlt_audio_calculate_samples_to_position(30000.0/1001.0,48000,10)==16016);
 CHECK(mlt_audio_calculate_samples_to_position(30000.0/1001.0,48000,11)==17618);
 mlt_frame_close(f);mlt_producer_close(source);mlt_profile_close(profile);mlt_factory_close();
 puts("MLT_SEEK_START_OK nested_source=107 pcm=16016..17617 samples=1602");return 0;
}
