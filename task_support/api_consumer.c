#include "fixture.h"
#include "mov-live-reader.h"
struct observed{unsigned count;int reject;};
static int sample(void*o,const mov_live_sample_t*s){
 struct observed*c=o;const uint32_t tracks[]={1,2,2,2,1};const uint64_t dts[]={0,0,960,1440,40};const uint8_t marker[]={1,1,3,4,2};
 REQUIRE(c->count<5 && s && s->data);unsigned n=c->count;REQUIRE(s->track==tracks[n]);REQUIRE(s->timescale==(s->track==1?1000:48000));REQUIRE(s->dts==dts[n] && s->pts==(int64_t)dts[n]);REQUIRE(s->duration==(s->track==1?40:(n==1?960:480)));REQUIRE(s->flags&MOV_AV_FLAG_KEYFREAME);REQUIRE(s->bytes==(s->track==1?8:6));const uint8_t*p=s->data;REQUIRE(p[s->bytes-1]==marker[n]);
 if(c->reject){c->reject=0;return -77;}c->count++;return 0;
}
int main(void){
 struct membuf init={0},f1={0},f2={0},patch={0},late={0};initbuf(&init);fragment(&f1,0,0,1);fragment(&f2,40,960,2);
 mov_live_reader_t*r=mov_live_reader_create(init.data,init.bytes,34,5);REQUIRE(r);
 REQUIRE(mov_live_reader_push(r,f2.data,f2.bytes)==0);REQUIRE(mov_live_reader_push(r,f1.data,f1.bytes)==0);REQUIRE(mov_live_reader_push(r,f2.data,f2.bytes)==0);
 audio_patch(&patch);REQUIRE(mov_live_reader_push(r,patch.data,patch.bytes)==0);REQUIRE(mov_live_reader_push(r,patch.data,patch.bytes)==0);memset(patch.data,0,patch.bytes);
 memset(init.data,0,init.bytes);memset(f1.data,0,f1.bytes);memset(f2.data,0,f2.bytes);
 struct observed c={0,1};REQUIRE(mov_live_reader_pull(r,sample,&c)==0);
 mov_live_watermark_t v={1,80},a={2,1920};REQUIRE(mov_live_reader_advance(r,&v,1)==0);REQUIRE(mov_live_reader_pull(r,sample,&c)==0);REQUIRE(mov_live_reader_advance(r,&a,1)==0);
 int ret=mov_live_reader_pull(r,sample,&c);REQUIRE(ret==-77 && c.count==0);
 for(unsigned i=0;i<4;i++)REQUIRE(mov_live_reader_pull(r,sample,&c)==1);REQUIRE(c.count==4);REQUIRE(mov_live_reader_pull(r,sample,&c)==0);
 REQUIRE(mov_live_reader_finish(r)==0);REQUIRE(mov_live_reader_finish(r)==0);REQUIRE(mov_live_reader_pull(r,sample,&c)==1);REQUIRE(c.count==5);REQUIRE(mov_live_reader_pull(r,sample,&c)==0);
 fragment(&late,80,1920,3);REQUIRE(mov_live_reader_push(r,late.data,late.bytes)<0);REQUIRE(mov_live_reader_advance(r,&v,1)<0);
 mov_live_reader_destroy(r);freebuf(&init);freebuf(&f1);freebuf(&f2);freebuf(&late);freebuf(&patch);puts("API_CONSUMER live tracks=2 samples=5 interior_replacement_suffix_ownership_retry_verified");return 0;
}
