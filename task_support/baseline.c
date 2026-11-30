#include "src/coding/coding.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef struct {STREAMFILE sf;const uint8_t*data;size_t size;} Memory;
static size_t read_memory(STREAMFILE*sf,uint8_t*dst,offv_t offset,size_t n) {
 Memory*m=(Memory*)sf;if(offset<0||(uint64_t)offset>=m->size)return 0;
 if(n>m->size-(size_t)offset)n=m->size-(size_t)offset;memcpy(dst,m->data+offset,n);return n;
}
static int floor2048(int64_t x){return x>=0?(int)(x/2048):-(int)((-x+2047)/2048);}
int main(void){
 const uint8_t encoded[16]={0x00,0x12,0x34,0x56,0x78,0x9a,0xbc,0xde,0x10,0x11,0x23,0x45,0x67,0x89,0xab,0xcd};
 Memory memory={0};memory.sf.read=read_memory;memory.data=encoded;memory.size=sizeof(encoded);
 VGMSTREAMCHANNEL ch={0};ch.streamfile=&memory.sf;ch.adpcm_coef[2]=2048;ch.adpcm_history1_16=100;ch.adpcm_history2_16=-50;
 int16_t pcm[28]={0};decode_ngc_dsp(&ch,pcm,1,0,14);decode_ngc_dsp(&ch,pcm+14,1,14,14);
 const int16_t first[14]={1,2,3,4,5,6,7,-8,-7,-6,-5,-4,-3,-2};
 assert(!memcmp(pcm,first,sizeof(first)));
 int64_t h1=-2,h2=-3;
 for(int i=14;i<28;i++){
  int n=(i-14)&1?encoded[8+1+(i-14)/2]&15:encoded[8+1+(i-14)/2]>>4;if(n>=8)n-=16;
  int y=floor2048((int64_t)n*2048+1024+2048*h1);if(y>32767)y=32767;if(y< -32768)y=-32768;
  assert(pcm[i]==y);h2=h1;h1=y;
 }
 assert(ch.adpcm_history1_16==h1&&ch.adpcm_history2_16==h2);
 VGMSTREAMCHANNEL split={0};split.streamfile=&memory.sf;split.adpcm_coef[2]=2048;
 int16_t parts[28]={0};decode_ngc_dsp(&split,parts,1,0,5);decode_ngc_dsp(&split,parts+5,1,5,9);decode_ngc_dsp(&split,parts+14,1,14,3);decode_ngc_dsp(&split,parts+17,1,17,11);
 assert(!memcmp(pcm,parts,sizeof(pcm)));
 assert(dsp_nibbles_to_samples(21)==17);assert(dsp_bytes_to_samples(16,1)==28);
 printf("BASELINE_DSP_OK samples=28 first=%d second_frame=%d last=%d hist=%d,%d\n",pcm[0],pcm[14],pcm[27],ch.adpcm_history1_16,ch.adpcm_history2_16);
 printf("BASELINE_DSP_SPLIT_OK pieces=4 loop_sample=17 nibble=21\n");return 0;
}
