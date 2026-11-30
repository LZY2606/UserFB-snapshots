#include "fixture.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct { unsigned char b[2048]; size_t bit; } bits;
static void bit(bits *w,unsigned n) {
  if(w->bit>=sizeof(w->b)*8) abort();
  w->b[w->bit/8]|=(n&1)<<(7-w->bit%8); ++w->bit;
}
static void put(bits *w,unsigned n,unsigned v) {
  while(n) { --n; bit(w,v>>n); }
}
static void ue(bits *w,unsigned v) {
  unsigned z=0,n=v+1; for(unsigned q=n;q>1;q>>=1) ++z;
  for(unsigned i=0;i<z;++i) bit(w,0); put(w,z+1,n);
}
static void se(bits *w,int v) { ue(w,v<=0?(unsigned)(-2*v):(unsigned)(2*v-1)); }
static void finish(bits *w) { bit(w,1); while(w->bit%8) bit(w,0); }
static void nal(unsigned char *out,size_t cap,size_t *used,unsigned header,bits *w) {
  size_t n=w->bit/8; if(*used+2*n+5>cap) abort();
  out[(*used)++]=0; out[(*used)++]=0; out[(*used)++]=1; out[(*used)++]=header;
  unsigned zeros=0;
  for(size_t i=0;i<n;++i) {
    unsigned v=w->b[i];
    if(zeros>=2 && v<=3) { out[(*used)++]=3; zeros=0; }
    out[(*used)++]=(unsigned char)v; zeros=v==0?zeros+1:0;
  }
  memset(w,0,sizeof(*w));
}
unsigned char starter_sample(size_t i,int mode) {
  return mode?0:(unsigned char)(19+((i*37+i/16*13)%211));
}
size_t starter_stream(unsigned char *out,size_t cap,int mode) {
  bits w={{0},0}; size_t n=0;
  put(&w,8,mode?88:66); put(&w,8,0); put(&w,8,10); ue(&w,0);
  ue(&w,0); ue(&w,2); ue(&w,1); bit(&w,0); ue(&w,0); ue(&w,0);
  bit(&w,1); bit(&w,1); bit(&w,0); bit(&w,0); finish(&w); nal(out,cap,&n,0x67,&w);
  ue(&w,0); ue(&w,0); bit(&w,0); bit(&w,0); ue(&w,0); ue(&w,0); ue(&w,0);
  bit(&w,0); put(&w,2,0); se(&w,0); se(&w,0); se(&w,0);
  bit(&w,1); bit(&w,0); bit(&w,0); finish(&w); nal(out,cap,&n,0x68,&w);
  ue(&w,0); ue(&w,2); ue(&w,0); put(&w,4,0); ue(&w,0);
  bit(&w,0); bit(&w,0); se(&w,0); ue(&w,1); ue(&w,25);
  while(w.bit%8) bit(&w,0);
  for(size_t i=0;i<384;++i) put(&w,8,starter_sample(i,mode));
  finish(&w); nal(out,cap,&n,0x65,&w);
  ue(&w,0); ue(&w,mode?3:0); ue(&w,0); put(&w,4,1);
  bit(&w,0); bit(&w,0); bit(&w,0); se(&w,0);
  if(mode) { bit(&w,1); se(&w,0); }
  ue(&w,1); ue(&w,1); finish(&w); nal(out,cap,&n,0x61,&w);
  return n;
}
