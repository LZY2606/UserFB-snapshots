#include <lc3.h>
#include "task_support/counters.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef TASK_NEW_API
#include <lc3_multi.h>
#endif
#define REQUIRE(x) do{if(!(x)){fprintf(stderr,"CONSUMER_FAIL line=%d expr=%s\n",__LINE__,#x);return 7;}}while(0)
int main(void){
 lc3_encoder_t ref[3];lc3_decoder_t dec[3];void *em[3],*dm[3];
 for(int j=0;j<3;j++){em[j]=calloc(1,lc3_encoder_size(10000,48000));dm[j]=calloc(1,lc3_decoder_size(10000,48000));REQUIRE(em[j]&&dm[j]);ref[j]=lc3_setup_encoder(10000,48000,48000,em[j]);dec[j]=lc3_setup_decoder(10000,48000,48000,dm[j]);REQUIRE(ref[j]&&dec[j]);}
#ifdef TASK_NEW_API
 unsigned size=lc3_multi_encoder_size(10000,48000,48000,3);REQUIRE(size>0);void *mem=calloc(1,size);REQUIRE(mem);lc3_multi_encoder_t ctx=lc3_multi_setup_encoder(10000,48000,48000,3,mem);REQUIRE(ctx);
#endif
 unsigned char expected[3][400],actual[3][402];short pcm[480];float out[480];double energy=0;
 for(int f=0;f<16;f++){
  for(int i=0;i<480;i++){int t=f*480+i;pcm[i]=(short)(4000*sin(t*0.043)+900*cos(t*0.077));if(f%5==2&&i>450)pcm[i]=(short)(i%2?12000:-10000);}
  int nb[3]={f%3?60:120,f%2?120:90,f%4?100:80};
  if(f==8){for(int j=0;j<3;j++)lc3_encoder_disable_ltpf(ref[j]);
#ifdef TASK_NEW_API
   lc3_multi_encoder_disable_ltpf(ctx);lc3_multi_encoder_disable_ltpf(ctx);
#endif
  }
  task_reset_counts();for(int j=0;j<3;j++)REQUIRE(lc3_encode(ref[j],LC3_PCM_FORMAT_S16,pcm,1,nb[j],expected[j])==0);
#ifndef TASK_NEW_API
  REQUIRE(task_mdct_calls==3&&task_ltpf_calls==(f<8?3u:0u));
  if(f==0||f==8)printf("LEGACY_ANALYSIS frame=%d streams=3 mdct=%u ltpf=%u\n",f,task_mdct_calls,task_ltpf_calls);
#else
  struct lc3_multi_output dest[3];memset(actual,173,sizeof actual);for(int j=0;j<3;j++)dest[j]=(struct lc3_multi_output){actual[j]+1,nb[j],400};
  if(f==3){dest[1].capacity=0;task_reset_counts();REQUIRE(lc3_multi_encode(ctx,LC3_PCM_FORMAT_S16,pcm,1,dest)==-1);REQUIRE(task_mdct_calls==0&&task_ltpf_calls==0);for(size_t k=0;k<sizeof actual;k++)REQUIRE(((unsigned char*)actual)[k]==173);dest[1].capacity=400;}
  task_reset_counts();REQUIRE(lc3_multi_encode(ctx,LC3_PCM_FORMAT_S16,pcm,1,dest)==0);
#ifdef TASK_CHECK_SHARED
  if(task_mdct_calls!=1||task_ltpf_calls!=(f<8?1u:0u)){fprintf(stderr,"SHARING_MISMATCH frame=%d mdct=%u ltpf=%u expected_mdct=1 expected_ltpf=%u\n",f,task_mdct_calls,task_ltpf_calls,f<8?1u:0u);return 9;}
#endif
  for(int j=0;j<3;j++){REQUIRE(memcmp(expected[j],actual[j]+1,nb[j])==0);REQUIRE(actual[j][0]==173&&actual[j][nb[j]+1]==173);}
#endif
  for(int j=0;j<3;j++){REQUIRE(lc3_decode(dec[j],expected[j],nb[j],LC3_PCM_FORMAT_FLOAT,out,1)==0);for(int i=0;i<480;i++){REQUIRE(isfinite(out[i]));energy+=out[i]*out[i];}}
 }
 REQUIRE(energy>0.01);for(int j=0;j<3;j++){free(em[j]);free(dm[j]);}
#ifdef TASK_NEW_API
 free(mem);
#ifdef TASK_CHECK_SHARED
 puts("MULTI_SHARED_ANALYSIS_OK streams=3 frames=16");
#else
 puts("MULTI_API_CONTENT_OK streams=3 frames=16");
#endif
#else
 printf("LC3_MULTI_STARTPOINT_OK streams=3 frames=16 energy=%.6f\n",energy);
#endif
 return 0;
}
