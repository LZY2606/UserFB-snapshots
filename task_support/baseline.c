#include <faac.h>
#include "frame.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#define REQUIRE(c) do { if (!(c)) { fprintf(stderr,"failed line %d: %s\n",__LINE__,#c); return 1; } } while(0)
int main(void) {
  faac_params p;
  faac_params_init(&p,sizeof(p));
  p.sample_rate=48000; p.num_channels=2; p.object_type=FAAC_OBJ_LOW;
  p.input_format=FAAC_INPUT_16BIT; p.output_format=FAAC_STREAM_ADTS;
  p.joint_mode=FAAC_JOINT_MS; p.use_pns=true; p.use_tns=false;
  p.quant_quality=35;
  faac_encoder *e=NULL;
  REQUIRE(faac_encoder_open(&p,&e)==FAAC_OK);
  faac_encoder_info info={0}; info.struct_size=sizeof(info);
  REQUIRE(faac_encoder_get_info(e,&info)==FAAC_OK);
  REQUIRE(info.frame_samples==1024 && info.sample_rate==48000);
  uint8_t *out=malloc(info.max_output_bytes); REQUIRE(out);
  int16_t pcm[2048]; uint32_t seed=137, bytes=0; unsigned frames=0,total=0,pns_pairs=0,shared=0;
  uint64_t digest=1469598103934665603ULL;
  FILE *fp=fopen(".task-build/baseline.aac","wb"); REQUIRE(fp);
  for(unsigned step=0;step<80;step++) {
    for(unsigned i=0;i<1024;i++) {
      seed=seed*1664525U+1013904223U;
      int16_t v=(int16_t)((int)(seed>>19)-4096);
      pcm[2*i]=v; pcm[2*i+1]=v/2;
    }
    REQUIRE(faac_encoder_encode(e,pcm,2048,out,info.max_output_bytes,&bytes)==FAAC_OK);
    if(bytes) {
      faacEncStruct *core=(faacEncStruct*)e;
      for(int b=0;b<core->coderInfo[0].bandcnt;b++) {
        if(core->coderInfo[0].book[b]==13 && core->coderInfo[1].book[b]==13) {pns_pairs++;shared+=core->elements[0].msInfo.ms_used[b]!=0;}
      }
      REQUIRE(bytes>=7 && out[0]==255 && (out[1]&0xf6)==0xf0);
      unsigned length=((out[3]&3U)<<11)|(out[4]<<3)|(out[5]>>5);
      REQUIRE(length==bytes && ((out[2]>>2)&15)==3);
      REQUIRE((((out[2]&1)<<2)|(out[3]>>6))==2);
      REQUIRE(fwrite(out,1,bytes,fp)==bytes);
      for(unsigned j=0;j<bytes;j++){digest^=out[j];digest*=1099511628211ULL;}
      total+=bytes;frames++;
    }
  }
  for(unsigned i=0;i<32;i++) {
    REQUIRE(faac_encoder_encode(e,NULL,0,out,info.max_output_bytes,&bytes)==FAAC_OK);
    if(!bytes) break;
    REQUIRE(i<31 && bytes>=7);
    unsigned length=((out[3]&3U)<<11)|(out[4]<<3)|(out[5]>>5);
    REQUIRE(length==bytes);
    REQUIRE(fwrite(out,1,bytes,fp)==bytes);
    for(unsigned j=0;j<bytes;j++){digest^=out[j];digest*=1099511628211ULL;}
    total+=bytes;frames++;
  }
  REQUIRE(pns_pairs>0 && shared==0);
  REQUIRE(frames>=80 && frames<=85 && total>1000);
  REQUIRE(fclose(fp)==0);
  printf("FAAC_BASELINE frames=%u bytes=%u hash=%llu rate=%u channels=2 pns_pairs=%u shared=%u\n",frames,total,(unsigned long long)digest,info.sample_rate,pns_pairs,shared);
  REQUIRE(faac_encoder_close(&e)==FAAC_OK);free(out);return 0;
}
