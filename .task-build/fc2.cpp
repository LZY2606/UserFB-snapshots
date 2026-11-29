#include "SoundTouch.h"
#include <cstdio>
#include <vector>
using namespace soundtouch;
static void run(bool traced){
  SoundTouch s; s.setSampleRate(48000); s.setChannels(1); s.setRate(1.1f);
  if(traced) s.enableSourceTrace(0);
  std::vector<float> a(100,0.2f), b(20000,0.2f), out(8192);
  std::vector<SourceRow> rows;
  s.putSamples(a.data(),100);
  s.putSamples(b.data(),20000);
  std::printf("%s preflush ready=%u\n",traced?"T ":"P ",s.numSamples());
  s.flush();
  std::printf("%s postflush ready=%u\n",traced?"T ":"P ",s.numSamples());
  unsigned n = traced ? s.receiveSamples(out.data(),8192,rows)
                      : s.receiveSamples(out.data(),8192);
  std::printf("%s got=%u\n",traced?"T ":"P ",n);
}
int main(){ run(false); run(true); }
