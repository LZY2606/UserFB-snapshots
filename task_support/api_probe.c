#include <framework/mlt_consumer.h>
#include <stdint.h>
#include "fixture.h"
#include <stdio.h>
int main(void){
 int (*api)(mlt_consumer,mlt_position,uint64_t*)=mlt_consumer_seek_fenced;
 mlt_profile p=sample_profile();if(!p)return 1;mlt_producer s=sample_source(p);if(!s)return 2;
 mlt_consumer c=sample_consumer(p,s,0);if(!c)return 3;
 uint64_t g=0;if(api(c,10,&g)!=0||g==0)return 4;
 if(mlt_consumer_start(c)!=0)return 5;
 mlt_frame f=mlt_consumer_rt_frame(c);if(!f)return 6;
 if(mlt_frame_get_position(f)!=10)return 7;
 if((uint64_t)mlt_properties_get_int64(MLT_FRAME_PROPERTIES(f),"consumer.seek_generation")!=g)return 8;
 mlt_frame_close(f);mlt_consumer_stop(c);mlt_consumer_close(c);mlt_producer_close(s);mlt_profile_close(p);mlt_factory_close();
 puts("MLT_SEEK_API_BOUND_OK");return 0;
}
