#include "ebur128.h"
#include <stdio.h>
#include <math.h>
int main(void) {
  ebur128_state *st=ebur128_init(1,48000,EBUR128_MODE_I);
  if (!st) return 1;
  float pcm[480]; double l=0;
  for (int j=0;j<480;j++) pcm[j]=(float)(0.2*sin(j*0.1308996938995747));
  for (int j=0;j<80;j++) if(ebur128_add_frames_float(st,pcm,480))return 2;
  if (ebur128_loudness_global(st,&l) || !isfinite(l) || l > -10 || l < -30) return 3;
  ebur128_destroy(&st); puts("EBUR128_SINE_GATE_OK"); return 0;
}
