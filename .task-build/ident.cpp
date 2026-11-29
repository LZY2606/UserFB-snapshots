#include "SoundTouch.h"
#include <cstdio>
#include <vector>
using namespace soundtouch;
int main(){
  const int ch=2; const unsigned N=18000;
  std::vector<float> in(N*ch); uint32_t rng=33;
  for(unsigned i=0;i<N;++i){ rng=rng*1664525u+1013904223u;
    float x=0.3f*sinf(i*0.031f)+0.18f*(float(int(rng>>16)-32768)/32768.f);
    in[i*2]=x; in[i*2+1]=-x; }
  SoundTouch plain,traced;
  for(SoundTouch*s:{&plain,&traced}){ s->setSampleRate(48000);s->setChannels(ch);
    s->setRate(1.31f);s->setTempo(0.83f);s->setSetting(SETTING_USE_AA_FILTER,1);
    s->setSetting(SETTING_USE_QUICKSEEK,1);}
  traced.enableSourceTrace(0);
  plain.putSamples(in.data(),N); traced.putSamples(in.data(),N);
  plain.flush(); traced.flush();
  std::printf("postflush plain=%u traced=%u\n",plain.numSamples(),traced.numSamples());
  std::vector<float> pb(256*ch),tb(256*ch); std::vector<SourceRow> tr;
  int round=0;
  for(;;){ unsigned pn=plain.receiveSamples(pb.data(),256);
    unsigned tnn=traced.receiveSamples(tb.data(),256,tr);
    if(pn!=tnn){ std::printf("MISMATCH round=%d pn=%u tnn=%u\n",round,pn,tnn); return 1;}
    if(pn==0) break; ++round; }
  std::puts("IDENT_OK");
}
