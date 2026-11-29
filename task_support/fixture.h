#ifndef TASK_MOV_FIXTURE_H
#define TASK_MOV_FIXTURE_H
#include "fmp4-writer.h"
#include "mov-reader.h"
#include "mov-format.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#define REQUIRE(x) do {if(!(x)){fprintf(stderr,"fixture line %d: %s\n",__LINE__,#x);exit(1);}}while(0)
struct membuf {uint8_t*data;size_t bytes,pos,cap;};
static int rd(void*o,void*d,uint64_t n){struct membuf*b=o;if(n>b->bytes-b->pos)return -1;memcpy(d,b->data+b->pos,(size_t)n);b->pos+=(size_t)n;return 0;}
static int wr(void*o,const void*d,uint64_t n){struct membuf*b=o;if(n>SIZE_MAX-b->pos)return -1;size_t end=b->pos+(size_t)n;if(end>b->cap){uint8_t*p=realloc(b->data,end+4096);if(!p)return -1;b->data=p;b->cap=end+4096;}memcpy(b->data+b->pos,d,(size_t)n);b->pos=end;if(end>b->bytes)b->bytes=end;return 0;}
static int sk(void*o,int64_t off){struct membuf*b=o;if(off<0)off+=(int64_t)b->bytes;if(off<0 || (uint64_t)off>b->bytes)return -1;b->pos=(size_t)off;return 0;}
static int64_t tl(void*o){return (int64_t)((struct membuf*)o)->pos;}
static const struct mov_buffer_t io={rd,wr,sk,tl};
static void freebuf(struct membuf*b){free(b->data);memset(b,0,sizeof(*b));}
static fmp4_writer_t* setup(struct membuf*b,int*v,int*a){
 fmp4_writer_t*w=fmp4_writer_create(&io,b,MOV_FLAG_SEGMENT);REQUIRE(w);
 const uint8_t avcc[]={1,0x42,0xc0,0x0a,0xff,0xe1,0,21,0x67,0x42,0xc0,0x0a,0xda,0x7b,1,0x10,0,0,3,0,0x10,0,0,3,3,0xc0,0xf1,0x22,0x6a,1,0,4,0x68,0xce,0x0f,0xc8};
 const uint8_t asc[]={0x11,0x90};
 *v=fmp4_writer_add_video(w,MOV_OBJECT_H264,16,16,avcc,sizeof(avcc));REQUIRE(*v>=0);
 *a=fmp4_writer_add_audio(w,MOV_OBJECT_AAC,2,16,48000,asc,sizeof(asc));REQUIRE(*a>=0);return w;
}
static void initbuf(struct membuf*b){int v,a;fmp4_writer_t*w=setup(b,&v,&a);REQUIRE(fmp4_writer_init_segment(w)==0);fmp4_writer_destroy(w);
 /* The production writer uses timescale=1000 for both tracks. This independent
    init fixture changes only the second mdhd to exercise native audio ticks. */
 unsigned seen=0;for(size_t i=4;i+28<=b->bytes;i++)if(!memcmp(b->data+i,"mdhd",4)){
  seen++;if(seen==2){size_t at=i+(b->data[i+4]==1?24:16);REQUIRE(at+4<=b->bytes);b->data[at]=0;b->data[at+1]=0;b->data[at+2]=0xbb;b->data[at+3]=0x80;}
 }REQUIRE(seen==2);b->pos=0;}
static uint32_t be32(const uint8_t*b){return (uint32_t)b[0]<<24|(uint32_t)b[1]<<16|(uint32_t)b[2]<<8|b[3];}
static void u32(struct membuf*b,uint32_t v){uint8_t d[4]={(uint8_t)(v>>24),(uint8_t)(v>>16),(uint8_t)(v>>8),(uint8_t)v};REQUIRE(wr(b,d,4)==0);}
static void u64(struct membuf*b,uint64_t v){u32(b,(uint32_t)(v>>32));u32(b,(uint32_t)v);}
static size_t box(struct membuf*b,const char*t){size_t p=b->pos;u32(b,0);REQUIRE(wr(b,t,4)==0);return p;}
static void endbox(struct membuf*b,size_t p){size_t end=b->pos;b->pos=p;u32(b,(uint32_t)(end-p));b->pos=end;}
/* Independent fixture encoder, no queue, watermarks, deduplication or live implementation. */
static void fragment(struct membuf*b,uint64_t vd,uint64_t ad,uint8_t mark){
 size_t m=box(b,"moof"),mf=box(b,"mfhd");u32(b,0);u32(b,mark);endbox(b,mf);size_t fix[2];
 for(unsigned t=1;t<=2;t++){
  size_t tr=box(b,"traf"),h=box(b,"tfhd");u32(b,0x020000);u32(b,t);endbox(b,h);
  h=box(b,"tfdt");u32(b,0x01000000);u64(b,t==1?vd:ad);endbox(b,h);
  h=box(b,"trun");u32(b,0x01000f01);u32(b,1);fix[t-1]=b->pos;u32(b,0);u32(b,t==1?40:960);u32(b,t==1?8:6);u32(b,0);u32(b,0);endbox(b,h);endbox(b,tr);
 }
 endbox(b,m);size_t media=box(b,"mdat");uint8_t v[8]={0,0,0,4,0x65,0x88,0x84,mark},a[6]={0x31,0x42,0x53,0x64,0x75,mark};REQUIRE(wr(b,v,8)==0);REQUIRE(wr(b,a,6)==0);endbox(b,media);
 size_t end=b->pos;for(unsigned t=0;t<2;t++){b->pos=fix[t];u32(b,(uint32_t)(media+8+(t?8:0)));}b->pos=end;
}
static void audio_patch(struct membuf*b){
 size_t m=box(b,"moof"),h=box(b,"mfhd");u32(b,0);u32(b,9);endbox(b,h);
 size_t tr=box(b,"traf");h=box(b,"tfhd");u32(b,0x020000);u32(b,2);endbox(b,h);
 h=box(b,"tfdt");u32(b,0x01000000);u64(b,960);endbox(b,h);
 h=box(b,"trun");u32(b,0x01000f01);u32(b,2);size_t fix=b->pos;u32(b,0);
 for(unsigned i=0;i<2;i++){u32(b,480);u32(b,6);u32(b,0);u32(b,0);}endbox(b,h);endbox(b,tr);endbox(b,m);
 size_t media=box(b,"mdat");const uint8_t a[12]={0x31,0x42,0x53,0x64,0x75,3,0x31,0x42,0x53,0x64,0x75,4};REQUIRE(wr(b,a,12)==0);endbox(b,media);size_t end=b->pos;b->pos=fix;u32(b,(uint32_t)(media+8));b->pos=end;
}
#endif
