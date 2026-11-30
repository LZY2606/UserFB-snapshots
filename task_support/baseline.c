#include "ebur128/ebur128.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
int main(void){
    ebur128_state *s=ebur128_init(1,48000,EBUR128_MODE_I|EBUR128_MODE_M);
    assert(s);
    double pcm[4800], global, momentary;
    for (int n=0;n<4800;n++) pcm[n]=0.2*sin(6.283185307179586*n/48);
    for (int i=0;i<10;i++) assert(ebur128_add_frames_double(s,pcm,4800)==0);
    assert(ebur128_loudness_global(s,&global)==0 && isfinite(global));
    assert(ebur128_loudness_momentary(s,&momentary)==0 && fabs(momentary-global)<0.02);
    printf("EBU_BASELINE frames=48000 windows=7 finite=%d\n",isfinite(global)!=0);
    ebur128_destroy(&s);
}
