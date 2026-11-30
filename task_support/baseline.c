#include "samplerate.h"
#include <math.h>
#include <stdio.h>
int main(void) {
  float in[8192*2],out[1024*2]; SRC_DATA d={0}; int i,err;
  double re=0,im=0,amp; SRC_STATE *missing;
  for(i=0;i<8192;i++) {in[2*i]=(float)(0.6*sin(6.283185307179586*.001*i));in[2*i+1]=-in[2*i];}
  d.data_in=in; d.data_out=out;d.input_frames=8192;d.output_frames=1024;d.src_ratio=1.0/16;
  if(src_simple(&d,SRC_SINC_FASTEST,2) || d.input_frames_used!=8192 || d.output_frames_gen!=512) return 1;
  for(i=64;i<448;i++) {re+=out[2*i]*cos(6.283185307179586*.016*i);im+=out[2*i]*sin(6.283185307179586*.016*i);if(fabs(out[2*i]+out[2*i+1])>1e-7) return 2;}
  amp=2*sqrt(re*re+im*im)/(448-64); if(amp<.55 || amp>.65) return 3;
  printf("LEGACY_RESAMPLE_OK input=%ld output=%ld amplitude=%.6f antiphase=ok\n",d.input_frames_used,d.output_frames_gen,amp);
  missing=src_new(5,2,&err);
  printf("HALFBAND_FACTORY state=%s error=%d\n",missing?"present":"absent",err);
  src_delete(missing); return 0;
}
