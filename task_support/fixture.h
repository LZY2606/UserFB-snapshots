#ifndef TASK_FRAG_FIXTURE_H
#define TASK_FRAG_FIXTURE_H
#include "lsmash.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#define REQUIRE(x) do { if (!(x)) { fprintf(stderr,"baseline line %d: %s\n",__LINE__,#x); return 1; } } while(0)
struct sink { FILE *fp; unsigned calls; uint64_t bytes; };
static int emit(void *opaque,uint8_t *buf,int size) {
    struct sink *s=opaque; ++s->calls;
    size_t n=fwrite(buf,1,(size_t)size,s->fp); s->bytes+=n;
    return n==(size_t)size ? size : -1;
}
static void params(lsmash_file_parameters_t *p,struct sink *s,int index) {
    memset(p,0,sizeof(*p));
    p->mode=LSMASH_FILE_MODE_WRITE|LSMASH_FILE_MODE_BOX|LSMASH_FILE_MODE_FRAGMENTED|
            LSMASH_FILE_MODE_INITIALIZATION|LSMASH_FILE_MODE_MEDIA;
    if(index) p->mode|=LSMASH_FILE_MODE_INDEX;
    p->opaque=s; p->write=emit; p->seek=NULL;
    p->major_brand=ISOM_BRAND_TYPE_ISO6;
    p->max_chunk_duration=0.01; p->max_async_tolerance=2.0;
    p->max_chunk_size=1048576; p->max_read_size=1048576;
}
static uint32_t add_video(lsmash_root_t *root) {
 uint32_t track=lsmash_create_track(root,ISOM_MEDIA_HANDLER_TYPE_VIDEO_TRACK);
 lsmash_track_parameters_t tp;lsmash_initialize_track_parameters(&tp);
 tp.display_width=16<<16;tp.display_height=16<<16;
 if(!track || lsmash_set_track_parameters(root,track,&tp)<0)return 0;
 lsmash_media_parameters_t media;lsmash_initialize_media_parameters(&media);media.timescale=1000;
 if(lsmash_set_media_parameters(root,track,&media)<0)return 0;
 lsmash_video_summary_t *v=(lsmash_video_summary_t*)lsmash_create_summary(LSMASH_SUMMARY_TYPE_VIDEO);
 if(!v)return 0;
 v->sample_type=ISOM_CODEC_TYPE_AVC1_VIDEO;v->width=16;v->height=16;
 lsmash_codec_specific_t *c=lsmash_create_codec_specific_data(LSMASH_CODEC_SPECIFIC_DATA_TYPE_ISOM_VIDEO_H264,LSMASH_CODEC_SPECIFIC_FORMAT_STRUCTURED);
 if(!c)return 0;
 lsmash_h264_specific_parameters_t *avc=c->data.structured;avc->lengthSizeMinusOne=3;
 const uint8_t sps[]={0x67,0x42,0xc0,0x0a,0xda,0x7b,0x01,0x10,0,0,3,0,0x10,0,0,3,3,0xc0,0xf1,0x22,0x6a};
 const uint8_t pps[]={0x68,0xce,0x0f,0xc8};
 if(lsmash_append_h264_parameter_set(avc,H264_PARAMETER_SET_TYPE_SPS,(void*)sps,sizeof(sps))<0 || lsmash_append_h264_parameter_set(avc,H264_PARAMETER_SET_TYPE_PPS,(void*)pps,sizeof(pps))<0)return 0;
 if(lsmash_add_codec_specific_data((lsmash_summary_t*)v,c)<0)return 0;
 lsmash_destroy_codec_specific_data(c);
 int index=lsmash_add_sample_entry(root,track,(lsmash_summary_t*)v);
 lsmash_cleanup_summary((lsmash_summary_t*)v);
 if(index!=1)return 0;
 return track;
}
static uint32_t be32(const uint8_t *b) {
    return (uint32_t)b[0]<<24 | (uint32_t)b[1]<<16 | (uint32_t)b[2]<<8 | b[3];
}
#endif
