#include "AmbisonicBinauralizer.h"
#include "BFormat.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#define CHECK(x) do {if(!(x)){std::fprintf(stderr,"baseline failed: %s\n",#x);return 1;}}while(0)
int main(){
 spaudio::AmbisonicBinauralizer b;
 unsigned taps=0; CHECK(b.Configure(1,true,48000,64,taps,"",false));
 CHECK(taps>1 && taps<4096);
 spaudio::BFormat in; CHECK(in.Configure(1,true,64));
 float l[64],r[64];float* out[]={l,r};double energy=0,difference=0;
 for(unsigned block=0;block<64;block++){
  in.Reset();
  if(block==0){in.GetChannelPointer(0)[0]=0.25f;in.GetChannelPointer(1)[17]=0.5f;in.GetChannelPointer(3)[33]=-0.25f;}
  b.Process(&in,out,64);
  for(unsigned i=0;i<64;i++){CHECK(std::isfinite(l[i])&&std::isfinite(r[i])); energy+=double(l[i])*l[i]+double(r[i])*r[i];difference+=std::abs(l[i]-r[i]);}
 }
 CHECK(energy>1e-7 && energy<100 && difference>1e-5);
 std::printf("BINAURAL_BASELINE samples=4096 taps=%u energy=%.9g stereo_difference=%.9g PASS\n",taps,energy,difference);
 return 0;
}
