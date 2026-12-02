#include "fixture.h"
#include "core/cenc.h"
static size_t locate(const uint8_t*b,size_t n,const char*t){
 for(size_t i=4;i+4<=n;i++)if(!memcmp(b+i,t,4))return i-4;
 return n;
}
int main(void){
 const char *path=".task-build/api-cenc.mp4";
 struct sink sink={fopen(path,"wb"),0,0};REQUIRE(sink.fp);
 lsmash_root_t*r=lsmash_create_root();REQUIRE(r);
 lsmash_file_parameters_t f;params(&f,&sink,0);REQUIRE(lsmash_set_file(r,&f));
 lsmash_movie_parameters_t m;lsmash_initialize_movie_parameters(&m);m.timescale=1000;REQUIRE(lsmash_set_movie_parameters(r,&m)==0);
 uint32_t t=lsmash_create_track(r,ISOM_MEDIA_HANDLER_TYPE_AUDIO_TRACK);REQUIRE(t);
 lsmash_track_parameters_t tp;lsmash_initialize_track_parameters(&tp);REQUIRE(lsmash_set_track_parameters(r,t,&tp)==0);
 lsmash_media_parameters_t mp;lsmash_initialize_media_parameters(&mp);mp.timescale=48000;REQUIRE(lsmash_set_media_parameters(r,t,&mp)==0);
 lsmash_audio_summary_t*a=(void*)lsmash_create_summary(LSMASH_SUMMARY_TYPE_AUDIO);REQUIRE(a);
 a->sample_type=ISOM_CODEC_TYPE_MP4A_AUDIO;a->aot=MP4A_AUDIO_OBJECT_TYPE_AAC_LC;a->frequency=48000;a->channels=2;a->sample_size=16;a->samples_in_frame=1024;a->max_au_length=8;
 REQUIRE(lsmash_setup_AudioSpecificConfig(a)==0);int e=lsmash_add_sample_entry(r,t,a);lsmash_cleanup_summary((void*)a);REQUIRE(e>0);
 uint8_t kid[16];memset(kid,0x51,sizeof(kid));REQUIRE(lsmash_set_cenc_protection(r,t,e,kid)==0);REQUIRE(lsmash_set_cenc_protection(r,t,e,kid)==0);
 REQUIRE(lsmash_create_fragment_movie(r)==0);
 for(unsigned i=0;i<2;i++){
  lsmash_sample_t*s=lsmash_create_sample(8);REQUIRE(s);memset(s->data,(int)(0xa0+i),8);s->index=e;s->dts=s->cts=i*1024;s->prop.ra_flags=ISOM_SAMPLE_RANDOM_ACCESS_FLAG_SYNC;
  lsmash_cenc_sample_info_t info;memset(&info,0,sizeof(info));memset(info.iv,(int)(0x20+i),8);
  REQUIRE(lsmash_append_cenc_sample(r,t,s,&info)==0);memset(&info,0xef,sizeof(info));
 }
 REQUIRE(lsmash_flush_pooled_samples(r,t,1024)==0);REQUIRE(lsmash_finish_movie(r,NULL)==0);lsmash_destroy_root(r);REQUIRE(fclose(sink.fp)==0);
 FILE*in=fopen(path,"rb");REQUIRE(in);REQUIRE(fseek(in,0,SEEK_END)==0);long sz=ftell(in);REQUIRE(sz>0 && sz<1048576);rewind(in);
 uint8_t*b=malloc((size_t)sz);REQUIRE(b);size_t n=(size_t)sz;REQUIRE(fread(b,1,n,in)==n);REQUIRE(fclose(in)==0);
 size_t moof=locate(b,n,"moof"),senc=locate(b,n,"senc"),saiz=locate(b,n,"saiz"),saio=locate(b,n,"saio"),tenc=locate(b,n,"tenc");
 REQUIRE(locate(b,n,"enca")<n && locate(b,n,"sinf")<n && locate(b,n,"frma")<n && locate(b,n,"schm")<n);
 REQUIRE(moof<n && senc+32<=n && saiz+17<=n && saio+20<=n && tenc+12<=n);
 uint32_t ts=be32(b+tenc);REQUIRE(ts>=16 && tenc+ts<=n);for(unsigned k=0;k<16;k++)REQUIRE(b[tenc+ts-16+k]==0x51);
 REQUIRE(be32(b+senc+8)==0 && be32(b+senc+12)==2);
 for(unsigned i=0;i<2;i++)for(unsigned k=0;k<8;k++)REQUIRE(b[senc+16+i*8+k]==0x20+i);
 REQUIRE(be32(b+saiz+8)==0 && be32(b+saiz+13)==2);
 if(b[saiz+12])REQUIRE(b[saiz+12]==8);else {REQUIRE(saiz+19<=n);REQUIRE(b[saiz+17]==8 && b[saiz+18]==8);}
 REQUIRE(be32(b+saio+12)==1);uint64_t off;
 if(b[saio+8]==0)off=be32(b+saio+16);else {REQUIRE(b[saio+8]==1 && saio+24<=n);off=((uint64_t)be32(b+saio+16)<<32)|be32(b+saio+20);}
 REQUIRE(off==(uint64_t)(senc+16-moof));free(b);puts("API_CONSUMER cenc protected_entry=1 samples=2 aux_identity_and_offset_verified");return 0;
}
