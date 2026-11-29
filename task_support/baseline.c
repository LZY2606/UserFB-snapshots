#include "fixture.h"
int main(void) {
    const char *path=".task-build/legacy-stream.mp4";
    struct sink sink={fopen(path,"wb"),0,0}; REQUIRE(sink.fp);
    lsmash_root_t *root=lsmash_create_root(); REQUIRE(root);
    lsmash_file_parameters_t p; params(&p,&sink,1);
    REQUIRE(lsmash_set_file(root,&p)==NULL); REQUIRE(sink.calls==0);
    lsmash_destroy_root(root);
    root=lsmash_create_root(); REQUIRE(root); params(&p,&sink,0);
    REQUIRE(lsmash_set_file(root,&p));
    lsmash_movie_parameters_t mv; lsmash_initialize_movie_parameters(&mv);
    mv.timescale=1000; REQUIRE(lsmash_set_movie_parameters(root,&mv)==0);
    uint32_t track=lsmash_create_track(root,ISOM_MEDIA_HANDLER_TYPE_AUDIO_TRACK); REQUIRE(track);
    lsmash_track_parameters_t tp; lsmash_initialize_track_parameters(&tp);
    tp.mode=ISOM_TRACK_ENABLED|ISOM_TRACK_IN_MOVIE|ISOM_TRACK_IN_PREVIEW;
    REQUIRE(lsmash_set_track_parameters(root,track,&tp)==0);
    lsmash_media_parameters_t mp; lsmash_initialize_media_parameters(&mp);
    mp.timescale=48000; REQUIRE(lsmash_set_media_parameters(root,track,&mp)==0);
    lsmash_audio_summary_t *a=(lsmash_audio_summary_t*)lsmash_create_summary(LSMASH_SUMMARY_TYPE_AUDIO);
    REQUIRE(a); a->sample_type=ISOM_CODEC_TYPE_MP4A_AUDIO; a->aot=MP4A_AUDIO_OBJECT_TYPE_AAC_LC;
    a->frequency=48000; a->channels=2; a->sample_size=16; a->samples_in_frame=1024;
    a->max_au_length=4; REQUIRE(lsmash_setup_AudioSpecificConfig(a)==0);
    int entry=lsmash_add_sample_entry(root,track,a); REQUIRE(entry>0);
    lsmash_cleanup_summary((lsmash_summary_t*)a);
    uint32_t video=add_video(root); REQUIRE(video);
    REQUIRE(lsmash_create_fragment_movie(root)==0);
    for(unsigned fragment=0;fragment<2;++fragment) {
        for(unsigned i=0;i<2;++i) {
            unsigned n=fragment*2+i;
            lsmash_sample_t *sample=lsmash_create_sample(4); REQUIRE(sample);
            for(unsigned k=0;k<4;k++) sample->data[k]=(uint8_t)(n*16+k+1);
            sample->dts=sample->cts=n*1024; sample->index=(uint32_t)entry;
            sample->prop.ra_flags=ISOM_SAMPLE_RANDOM_ACCESS_FLAG_SYNC;
            REQUIRE(lsmash_append_sample(root,track,sample)==0);
        }
        lsmash_sample_t *vs=lsmash_create_sample(8); REQUIRE(vs);
        const uint8_t vb[8]={0,0,0,4,0x65,0x88,0x84,0}; memcpy(vs->data,vb,8); vs->data[7]=(uint8_t)fragment;
        vs->index=1;vs->dts=vs->cts=fragment*40;vs->prop.ra_flags=ISOM_SAMPLE_RANDOM_ACCESS_FLAG_SYNC;
        REQUIRE(lsmash_append_sample(root,video,vs)==0);
        REQUIRE(lsmash_flush_pooled_samples(root,video,40)==0);
        REQUIRE(lsmash_flush_pooled_samples(root,track,1024)==0);
        if(fragment==0) REQUIRE(lsmash_create_fragment_movie(root)==0);
    }
    REQUIRE(lsmash_finish_movie(root,NULL)==0);
    lsmash_destroy_root(root); REQUIRE(fclose(sink.fp)==0);
    FILE *in=fopen(path,"rb"); REQUIRE(in);
    unsigned moofs=0,mdats=0,sidx=0,seen=0; uint8_t header[8];
    while(fread(header,1,8,in)==8) {
        uint32_t size=be32(header); REQUIRE(size>=8);
        if(!memcmp(header+4,"moof",4)) ++moofs;
        if(!memcmp(header+4,"sidx",4)) ++sidx;
        if(!memcmp(header+4,"mdat",4)) ++mdats;
        REQUIRE(fseek(in,(long)size-8,SEEK_CUR)==0);
    }
    REQUIRE(fclose(in)==0); REQUIRE(moofs==2 && mdats==2 && sidx==0);
    root=lsmash_create_root(); REQUIRE(root);
    REQUIRE(lsmash_open_file(path,1,&p)==0);
    lsmash_file_t *file=lsmash_set_file(root,&p); REQUIRE(file);
    REQUIRE(lsmash_read_file(file,&p)>=0);
    REQUIRE(lsmash_construct_timeline(root,track)==0);
    REQUIRE(lsmash_get_sample_count_in_media_timeline(root,track)==4);
    for(unsigned i=0;i<4;i++) {
        lsmash_sample_t *sample=lsmash_get_sample_from_media_timeline(root,track,i+1);
        REQUIRE(sample && sample->length==4 && sample->dts==i*1024);
        for(unsigned k=0;k<4;k++) REQUIRE(sample->data[k]==i*16+k+1);
        lsmash_delete_sample(sample);
    }
    REQUIRE(lsmash_construct_timeline(root,video)==0);
    REQUIRE(lsmash_get_sample_count_in_media_timeline(root,video)==2);
    for(unsigned i=0;i<2;i++) {
      lsmash_sample_t *s=lsmash_get_sample_from_media_timeline(root,video,i+1);
      REQUIRE(s && s->length==8 && s->data[7]==i && s->dts==i*40);
      lsmash_delete_sample(s);
    }
    lsmash_destroy_root(root); REQUIRE(lsmash_close_file(&p)==0);
    printf("BASELINE seekless fragments=%u mdat=%u audio_samples=%u video_samples=2 sidx=%u payloads_and_timeline_verified\n",moofs,mdats,4u,sidx);

    return 0;
}
