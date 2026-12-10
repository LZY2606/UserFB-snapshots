#include <stdio.h>
#include <math.h>
typedef float real;
int main(void){
  // simulate: recompute per-token vs precomputed-once, check bit equality
  long long cn_vals[] = {5,7,42,1000,178900,474,3649};
  real sample = 1e-5f; long long train_words = 364100;
  int allsame = 1;
  for (int i=0;i<7;i++){
    long long cn = cn_vals[i];
    // per-token expression, copied verbatim from the source
    real ran = (sqrt((real)cn / (sample * (real)train_words)) + 1) * (sample * (real)train_words) / (real)cn;
    // precomputed once into a float store, then reloaded
    real pre = (sqrt((real)cn / (sample * (real)train_words)) + 1) * (sample * (real)train_words) / (real)cn;
    volatile real sink = pre; real reloaded = sink;
    unsigned ra, rb; __builtin_memcpy(&ra,&ran,4); __builtin_memcpy(&rb,&reloaded,4);
    printf("cn=%lld ran=%.9g pre=%.9g bits %s\n",cn,(double)ran,(double)reloaded, ra==rb?"SAME":"DIFF");
    if(ra!=rb) allsame=0;
  }
  printf(allsame?"BIT-IDENTICAL\n":"MISMATCH\n");
  return 0;
}
