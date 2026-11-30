#ifndef TASK_OGG_CHECK_H
#define TASK_OGG_CHECK_H
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "opus.h"
struct capture { unsigned char *data; size_t size; int closes; };
static int capture_write(void *opaque, const unsigned char *p, opus_int32 n) {
  struct capture *c=opaque;
  unsigned char *next;
  if(n<0 || c->size+(size_t)n<c->size) return -1;
  next=realloc(c->data,c->size+(size_t)n);
  if(!next) return -1;
  c->data=next; memcpy(c->data+c->size,p,n); c->size+=n;
  return 0;
}
static int capture_close(void *opaque) { return ++((struct capture*)opaque)->closes!=1; }
static uint64_t le64(const unsigned char *p) {
  uint64_t v=0; int i; for(i=7;i>=0;--i) v=(v<<8)|p[i]; return v;
}
static uint32_t le32(const unsigned char *p) { return (uint32_t)le64((const unsigned char[8]){p[0],p[1],p[2],p[3],0,0,0,0}); }
/* Independent CRC/page reader, then the real Opus decoder. No packer internals. */
static int inspect_ogg(const unsigned char *p,size_t size,uint64_t audible) {
  size_t at=0,used=0; unsigned pages=0,packets=0,eos=0,pre=0;
  uint64_t last=0,decoded=0;
  unsigned char packet[65536]; float pcm[5760*2]; int err;
  OpusDecoder *dec=opus_decoder_create(48000,2,&err);
  if(!dec || err) return 1;
  while(at<size) {
    size_t n,i,j,h,body=0; uint32_t crc=0;
    if(size-at<27 || memcmp(p+at,"OggS",4)) goto bad;
    h=27+p[at+26]; if(size-at<h) goto bad;
    for(i=27;i<h;i++) body+=p[at+i];
    n=h+body; if(size-at<n || le32(p+at+18)!=pages) goto bad;
    for(i=0;i<n;i++) {
      unsigned char b=(i>=22 && i<26)?0:p[at+i];
      crc^=(uint32_t)b<<24;
      for(j=0;j<8;j++) crc=(crc<<1)^((crc&0x80000000U)?0x04c11db7U:0);
    }
    if(crc!=le32(p+at+22)) goto bad;
    j=h;
    for(i=27;i<h;i++) {
      size_t l=p[at+i]; if(used+l>sizeof(packet)) goto bad;
      memcpy(packet+used,p+at+j,l); used+=l; j+=l;
      if(l<255) {
        if(packets==0) { if(used<19 || memcmp(packet,"OpusHead",8) || packet[9]!=2) goto bad; pre=packet[10]+256*packet[11]; }
        else if(packets==1) {if(used<8 || memcmp(packet,"OpusTags",8)) goto bad;}
        else {int got=opus_decode_float(dec,packet,(opus_int32)used,pcm,5760,0); if(got<0) goto bad; decoded+=got;}
        packets++; used=0;
      }
    }
    if(p[at+5]&4) {eos++; last=le64(p+at+6); if(at+n!=size) goto bad;}
    pages++; at+=n;
  }
  if(used || eos!=1 || packets<3 || last<pre || last-pre!=audible || decoded<last) goto bad;
  printf("OGG_OK pages=%u packets=%u decoded=%llu preskip=%u audible=%llu\n",pages,packets,(unsigned long long)decoded,pre,(unsigned long long)(last-pre));
  opus_decoder_destroy(dec); return 0;
bad:
  fprintf(stderr,"OGG_BAD at=%zu packet=%u\n",at,packets); opus_decoder_destroy(dec); return 1;
}
#endif
