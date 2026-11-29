#include "rnnoise.h"
#include "task_support/observe.h"
#include <math.h>
#include <stdio.h>
int main(void){DenoiseState*s=rnnoise_create(NULL);float in[480],out[480];double energy=0;unsigned finite=0;if(!s||rnnoise_get_frame_size()!=480)return 1;task_observe_reset();for(int b=0;b<12;b++){for(int n=0;n<480;n++)in[n]=b?1800.f*sinf((float)(b*480+n)*.041f)+(float)(((n*29+b*47)%301)-150):0;float v=rnnoise_process_frame(s,out,in);if(!isfinite(v)||v<0||v>1)return 2;for(int n=0;n<480;n++){if(!isfinite(out[n]))return 3;energy+=(double)out[n]*out[n];finite++;}}if(energy<1||finite!=5760||task_fft_calls()!=36)return 4;printf("BASELINE_RNNOISE_OK frames=%u energy=%.12g finite=1\n",finite,energy);printf("BASELINE_FFT calls=%lu\n",task_fft_calls());rnnoise_destroy(s);return 0;}
