#include "samplerate.h"
#include <stdio.h>
int main(void) {
  float input[64]={0}, output[128]={0}; input[8]=0.5f; input[9]=-0.25f;
  SRC_DATA d={0}; d.data_in=input; d.data_out=output;
  d.input_frames=32; d.output_frames=64; d.src_ratio=1; d.end_of_input=1;
  if(src_simple(&d,SRC_SINC_FASTEST,2) || d.output_frames_gen!=32 || output[8]<0.35f || output[9]>-0.15f)return 1;
  puts("SRC_STEREO_BASELINE_OK"); return 0;
}
