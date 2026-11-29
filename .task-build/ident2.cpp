#include "SoundTouch.h"
#include <cstdio>
#include <vector>
using namespace soundtouch;
int main(){
  for(int ch:{1,2,6}) for(float rate:{0.73f,1.31f}) for(int aa:{0,1}){
  const unsigned N=18000;
  std::vector<float> in((size_t)N*ch); uint32_t rng=31+ch;
  for(unsigned i=0;i<N;++i){ rng=rng*1664525u+1013904223u;
    float x=0.3f*sinf(i*0.031f)+0.18f*(float(int(rng>>16)-32768)/32768.f);
    for(int c=0;c<ch;++c) in[i*ch+c]=x*((c%2)?-1.f:1.f); }
  SoundTouch plain,traced;
  for(SoundTouch*s:{&plain,&traced}){ s->setSampleRate(48000);s->setChannels(ch);
    s->setRate(rate);s->setTempo(0.83f);s->setSetting(SETTING_USE_AA_FILTER,aa);
    s->setSetting(SETTING_USE_QUICKSEEK,1);}
  traced.enableSourceTrace(0);
  unsigned sent=0; int blk=0;
  std::vector<float> pb(97*ch),tb(97*ch); std::vector<SourceRow> tr;
  while(sent<N){ unsigned n=(blk%3==0?1u:blk%3==1?7u:113u); if(n>N-sent)n=N-sent;
    plain.putSamples(in.data()+(size_t)sent*ch,n);
    traced.putSamples(in.data()+(size_t)sent*ch,n); sent+=n; ++blk;
    while(plain.receiveSamples(pb.data(),97)){}
    while(traced.receiveSamples(tb.data(),97,tr)){} }
  plain.flush(); traced.flush();
  if(plain.numSamples()!=traced.numSamples())
    std::printf("POSTFLUSH DIFF ch=%d rate=%.2f aa=%d plain=%u traced=%u\n",ch,rate,aa,plain.numSamples(),traced.numSamples());
  }
  std::puts("done");
}
