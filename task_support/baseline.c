#include "fixture.h"
struct observed{unsigned v,a;};
static void got(void*o,uint32_t t,const void*d,size_t n,int64_t pts,int64_t dts,int flags){
 struct observed*c=o;const uint8_t*p=d;REQUIRE(flags&MOV_AV_FLAG_KEYFREAME);REQUIRE(pts==dts);
 if(t==1){REQUIRE(n==8 && p[7]==c->v+1 && dts==40*(int64_t)c->v);c->v++;}
 else {REQUIRE(t==2 && n==4 && p[3]==c->a+1 && dts==20*(int64_t)c->a);c->a++;}
}
int main(void){
 struct membuf b={0};int v,a;fmp4_writer_t*w=setup(&b,&v,&a);REQUIRE(fmp4_writer_init_segment(w)==0);
 for(unsigned i=0;i<2;i++){
  uint8_t vp[8]={0,0,0,4,0x65,0x88,0x84,(uint8_t)(i+1)},ap[4]={0x31,0x42,0x53,(uint8_t)(i+1)};
  REQUIRE(fmp4_writer_write(w,v,vp,8,40*i,40*i,MOV_AV_FLAG_KEYFREAME)==0);
  REQUIRE(fmp4_writer_write(w,a,ap,4,20*i,20*i,MOV_AV_FLAG_KEYFREAME)==0);
 }
 REQUIRE(fmp4_writer_save_segment(w)==0);fmp4_writer_destroy(w);b.pos=0;
 mov_reader_t*r=mov_reader_create(&io,&b);REQUIRE(r);uint8_t out[64];struct observed c={0};int ret;
 while((ret=mov_reader_read(r,out,sizeof(out),got,&c))>0){}REQUIRE(ret==0 && c.v==2 && c.a==2);mov_reader_destroy(r);
 printf("BASELINE writer_reader video=%u audio=%u bytes=%zu native_payload_and_times_verified\n",c.v,c.a,b.bytes);freebuf(&b);return 0;
}
