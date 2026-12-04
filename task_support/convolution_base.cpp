#include "WDL/convoengine.h"
#include <cmath>
#include <cstdio>
int main() {
  WDL_fft_init();
  WDL_ImpulseBuffer impulse;
  if (impulse.SetLength(3)!=3) return 1;
  auto taps=impulse.impulses[0].Get();
  taps[0]=0.2; taps[1]=-0.5; taps[2]=0.25;
  WDL_ConvolutionEngine e;
  e.SetImpulse(&impulse,-1,0,0,true);
  WDL_FFT_REAL data[8]={1.0,0,0,0,0,0,0,0};
  WDL_FFT_REAL* ptrs[1]={data};
  e.Add(ptrs,8,1);
  if(e.Avail(8)!=8) return 2;
  auto out=e.Get()[0];
  for(int j=0;j<3;j++)if(std::fabs(out[j]-taps[j])>1e-6)return 3;
  e.Advance(8);
  std::puts("WDL_IR_IMPULSE_OK"); return 0;
}
