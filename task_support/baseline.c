#include <rnnoise.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define NEED(v) do{if(!(v)){fprintf(stderr,"baseline:%d: %s\n",__LINE__,#v);exit(1);}}while(0)
static uint32_t rng=17;
static float noise(void){rng=rng*1664525u+1013904223u;return ((int)(rng>>16)-32768)*0.015f;}
int main(void){
  DenoiseState *l=rnnoise_create(),*r=rnnoise_create(),*m=rnnoise_create(),*s=rnnoise_create();NEED(l&&r&&m&&s);
  float a[480],b[480],mid[480],side[480],yl[480],yr[480],ym[480],ys[480];
  double energy=0,difference=0,reference=0; int vad_on=0;
  for(int frame=0;frame<64;frame++){
    for(int i=0;i<480;i++){
      int n=frame*480+i;
      a[i]=frame<48?4000*sinf((float)(2*3.141592653589793*217*n/48000.0))+noise():0;
      b[i]=frame<48?1200*sinf((float)(2*3.141592653589793*333*n/48000.0))+noise():0;
      mid[i]=(a[i]+b[i])*0.7071067811865475f;side[i]=(a[i]-b[i])*0.7071067811865475f;
    }
    float vl=rnnoise_process_frame(l,yl,a),vr=rnnoise_process_frame(r,yr,b);
    rnnoise_process_frame(m,ym,mid);rnnoise_process_frame(s,ys,side);
    NEED(isfinite(vl)&&vl>=0&&vl<=1);NEED(isfinite(vr)&&vr>=0&&vr<=1);if(vl>0.1)vad_on++;
    for(int i=0;i<480;i++){
      NEED(isfinite(yl[i])&&isfinite(yr[i])&&isfinite(ym[i])&&isfinite(ys[i]));
      energy+=yl[i]*yl[i]+yr[i]*yr[i];
      double e=ym[i]-(yl[i]+yr[i])*0.7071067811865475; difference+=e*e; reference+=ym[i]*ym[i];
    }
  }
  NEED(energy>1e6);NEED(reference>1e5);double ratio=sqrt(difference/reference);NEED(ratio>0.01&&ratio<10);
  printf("MONO_PCM energy=%.3f vad_active=%d independent_midside_relative_error=%.6f\n",energy,vad_on,ratio);
  rnnoise_destroy(l);rnnoise_destroy(r);rnnoise_destroy(m);rnnoise_destroy(s);
  puts("BASELINE_RNNOISE_MONO_OK frames=256 finite=1 nonzero=1");return 0;
}
