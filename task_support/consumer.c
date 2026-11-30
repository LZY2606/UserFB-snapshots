#include "src/coding/dsp_encoder.h"
#include "src/coding/coding.h"
#include "corpus.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct {STREAMFILE sf;const uint8_t*p;size_t n;} Mem;
static size_t rd(STREAMFILE*s,uint8_t*out,offv_t off,size_t n){Mem*m=(Mem*)s;if(off<0||(uint64_t)off>=m->n)return 0;if(n>m->n-(size_t)off)n=m->n-(size_t)off;memcpy(out,m->p+off,n);return n;}
static unsigned u16(const uint8_t*p){return p[0]*256u+p[1];}
static uint32_t u32(const uint8_t*p){return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3];}
static unsigned addr(unsigned i){return i/14*16+2+i%14;}
static void init(VGMSTREAMCHANNEL*ch,Mem*m,const uint8_t*b,size_t n){memset(ch,0,sizeof(*ch));memset(m,0,sizeof(*m));m->sf.read=rd;m->p=b;m->n=n;ch->streamfile=&m->sf;ch->offset=96;for(int k=0;k<16;k++)ch->adpcm_coef[k]=(int16_t)u16(b+28+k*2);ch->adpcm_history1_16=(int16_t)u16(b+64);ch->adpcm_history2_16=(int16_t)u16(b+66);}
static void decode(VGMSTREAMCHANNEL*ch,int16_t*out,unsigned first,unsigned n){while(n){unsigned take=14-first%14;if(take>n)take=n;decode_ngc_dsp(ch,out,1,(int32_t)first,(int32_t)take);out+=take;first+=take;n-=take;}}
static uint64_t sse(const int16_t*a,const int16_t*b,unsigned n){uint64_t sum=0;for(unsigned i=0;i<n;i++){int64_t d=(int64_t)a[i]-b[i];sum+=(uint64_t)(d*d);}return sum;}
int main(int argc,char**argv){
 int16_t input[DSP_CORPUS_SAMPLES],decoded[DSP_CORPUS_SAMPLES];dsp_corpus(input);
 uint8_t bytes[4096];size_t n=0;
 if(argc==2){FILE*f=fopen(argv[1],"rb");assert(f);n=fread(bytes,1,sizeof(bytes),f);assert(!ferror(f));assert(fgetc(f)==EOF);fclose(f);}
 else {assert(argc==1);assert(dsp_encode_mono(input,DSP_CORPUS_SAMPLES,32000,NULL,17,2000,bytes,sizeof(bytes),&n)==1);}
 assert(n==96+8*((DSP_CORPUS_SAMPLES+13)/14));assert(u32(bytes)==DSP_CORPUS_SAMPLES);assert(u32(bytes+4)==addr(DSP_CORPUS_SAMPLES-1)+1);assert(u32(bytes+8)==32000);assert(u16(bytes+12)==1);assert(u16(bytes+14)==0);assert(u32(bytes+16)==addr(17));assert(u32(bytes+20)==addr(1999));assert(u32(bytes+24)==2);assert(u16(bytes+60)==0);assert(u16(bytes+62)==bytes[96]);assert(u16(bytes+64)==0&&u16(bytes+66)==0);assert(u16(bytes+68)==bytes[96+(17/14)*8]);
 for(unsigned i=74;i<96;i++)assert(bytes[i]==0);
 Mem m;VGMSTREAMCHANNEL ch;init(&ch,&m,bytes,n);decode(&ch,decoded,0,DSP_CORPUS_SAMPLES);
 unsigned used=0;for(size_t i=96;i<n;i+=8){assert((bytes[i]>>4)<8);used|=1u<<(bytes[i]>>4);}unsigned active=0;for(int i=0;i<8;i++)if(used&(1u<<i))active++;assert(active>=3);
 for(int turn=0;turn<3;turn++){
  int16_t loop[1983];ch.adpcm_history1_16=(int16_t)u16(bytes+70);ch.adpcm_history2_16=(int16_t)u16(bytes+72);
  decode(&ch,loop,17,1983);assert(!memcmp(loop,decoded+17,sizeof(loop)));
 }
 assert((int16_t)u16(bytes+70)==decoded[16]);assert((int16_t)u16(bytes+72)==decoded[15]);
 int16_t trained[16],again[16];assert(dsp_train_predictors(input,DSP_CORPUS_SAMPLES,trained)==1);assert(dsp_train_predictors(input,DSP_CORPUS_SAMPLES,again)==1);assert(!memcmp(trained,again,sizeof(trained)));assert(!trained[0]&&!trained[1]);
 unsigned distinct=0;
 for(int i=0;i<8;i++){
  int a=trained[2*i],b=trained[2*i+1];assert(b> -2048&&b<2048&&a+b<2048&&b-a<2048);assert((int16_t)u16(bytes+28+4*i)==a);assert((int16_t)u16(bytes+30+4*i)==b);
  int seen=!(a||b);for(int j=0;j<i;j++)if(a==trained[2*j]&&b==trained[2*j+1])seen=1;if(!seen)distinct++;
 }assert(distinct>=3);
 uint8_t reference[4096];size_t rn=0;const int16_t near_zero[16]={0};int16_t plain[DSP_CORPUS_SAMPLES];
 assert(dsp_encode_mono(input,DSP_CORPUS_SAMPLES,32000,near_zero,-1,-1,reference,sizeof(reference),&rn)==1);
 init(&ch,&m,reference,rn);decode(&ch,plain,0,DSP_CORPUS_SAMPLES);
 uint64_t learned_sse=sse(input,decoded,DSP_CORPUS_SAMPLES),plain_sse=sse(input,plain,DSP_CORPUS_SAMPLES);assert(plain_sse>0);assert(learned_sse*5<=plain_sse*4);
 printf("DSP_CONSUMER_OK samples=%u active=%u learned_sse=%llu baseline_sse=%llu loop_replays=3\n",DSP_CORPUS_SAMPLES,active,(unsigned long long)learned_sse,(unsigned long long)plain_sse);return 0;
}
