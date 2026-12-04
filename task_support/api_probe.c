#include "config.h"
#include "common.h"
#include "src_halfband.h"
#include "samplerate.h"
#include <stdint.h>
#include <math.h>
#include <stdio.h>
int main(void) {
  float input[128],output[128],scratch[128]; int i,err,steps=0;long accepted=0,generated=0;
  SRC_STATE *s=src_new(SRC_HALFBAND_DECIMATE,2,&err); unsigned factor=99;
  uint64_t a=99,g=99; SRC_DATA d={0};
  if(SRC_HALFBAND_DECIMATE!=5 || !s || err) return 20;
  if(src_decimate_get_position(s,&factor,&a,&g) || factor || a || g) return 21;
  for(i=0;i<64;i++){input[2*i]=1;input[2*i+1]=-.5f;}
  while(accepted<64 || generated<32) {
    d.data_in=input+accepted*2;d.data_out=scratch;d.input_frames=64-accepted;d.output_frames=64;d.end_of_input=1;d.src_ratio=.5;
    if(src_process(s,&d) || ++steps>1000 || d.input_frames_used<0 || d.input_frames_used>64-accepted || d.output_frames_gen<0 || d.output_frames_gen>32-generated) return 22;
    for(i=0;i<d.output_frames_gen*2;i++)output[generated*2+i]=scratch[i];
    accepted+=d.input_frames_used;generated+=d.output_frames_gen;
  }
  if(src_decimate_get_position(s,&factor,&a,&g) || factor!=2 || a!=64 || g!=32) return 23;
  if(output[32]<.8f || fabs(output[33]+.5f*output[32])>2e-6) return 24;
  d.data_in=input;d.input_frames=0;d.data_out=scratch;d.output_frames=64;
  if(src_process(s,&d) || d.output_frames_gen) return 25;
  src_delete(s); puts("DECIMATE_API_PROBE_COMPLETE accepted=64 generated=32"); return 0;
}
