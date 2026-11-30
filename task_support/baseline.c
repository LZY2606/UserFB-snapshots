#include "g722_codec.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#define CHECK(x) do {if(!(x)){fprintf(stderr,"baseline:%d %s\n",__LINE__,#x);return 1;}}while(0)
int main(void) {
  int16_t input[1600],whole[1600],fragment[1600];
  uint8_t bytes[1600],splitbytes[1600];
  for(int i=0;i<1600;i++) input[i]=(int16_t)(8000*sin(i*0.05)+1900*cos(i*0.19));
  int rates[]={48000,56000,64000};
  for(int r=0;r<3;r++) for(int small=0;small<2;small++) {
    int options=small?G722_SAMPLE_RATE_8000:0;
    G722_ENC_CTX *e=g722_encoder_new(rates[r],options), *e2=g722_encoder_new(rates[r],options);
    G722_DEC_CTX *d=g722_decoder_new(rates[r],options), *d2=g722_decoder_new(rates[r],options);
    CHECK(e && e2 && d && d2);
    int count=g722_encode(e,input,1600,bytes), written=0;
    for(int pos=0;pos<1600;pos+=40) written+=g722_encode(e2,input+pos,40,splitbytes+written);
    CHECK(count==(small?1600:800) && written==count && memcmp(bytes,splitbytes,count)==0);
    int n=g722_decode(d,bytes,count,whole), m=0;
    for(int pos=0;pos<count;) {int block=count-pos<7?count-pos:7; m+=g722_decode(d2,bytes+pos,block,fragment+m);pos+=block;}
    CHECK(n==1600 && m==n && memcmp(whole,fragment,n*sizeof(int16_t))==0);
    uint64_t energy=0; uint32_t hash=2166136261u;
    for(int i=0;i<n;i++) {energy+=(int64_t)whole[i]*whole[i]; hash=(hash^(uint16_t)whole[i])*16777619u;}
    CHECK(energy>1000000);
    printf("G722_BASELINE rate=%d output=%d bytes=%d samples=%d energy=%llu hash=%08x\n",rates[r],small?8000:16000,count,n,(unsigned long long)energy,hash);
    g722_encoder_destroy(e);g722_encoder_destroy(e2);g722_decoder_destroy(d);g722_decoder_destroy(d2);
  }
  puts("G722_BASELINE_OK paths=6"); return 0;
}
