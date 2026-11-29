#include "SoundTouch.h"
#include <cstdio>
#include <vector>
using namespace soundtouch;
static void run(bool traced){
  const int ch=2; SoundTouch s;
  s.setSampleRate(48000); s.setChannels(ch);
  s.setRate(1.31f); s.setTempo(0.83f);
  s.setSetting(SETTING_USE_QUICKSEEK,0);
  s.setSetting(SETTING_USE_AA_FILTER,1);
  if(traced) s.enableSourceTrace(0);
  const unsigned N=24000;
  std::vector<float> in(N*ch);
  for(unsigned i=0;i<N;++i){ float x=0.25f*((i*1103515245u+12345u)%1009)/1009.f-0.125f;
    for(int c=0;c<ch;++c) in[i*ch+c]=x*((c%2)?-1.f:1.f); }
  unsigned sent=0; std::vector<float> out(8192*ch); std::vector<SourceRow> rows;
  unsigned total=0,totalRows=0;
  while(sent<N){ unsigned n=113; if(n>N-sent)n=N-sent;
    s.putSamples(in.data()+sent*ch,n); sent+=n;
    for(;;){ unsigned g = traced ? s.receiveSamples(out.data(),8192,rows)
                                 : s.receiveSamples(out.data(),8192);
      if(g==0) break; total+=g; if(traced){ totalRows+=(unsigned)rows.size();
        if(g!=(unsigned)rows.size()){ std::printf("MISMATCH g=%u rows=%zu\n",g,rows.size()); return; } } } }
  s.flush();
  for(;;){ unsigned g = traced ? s.receiveSamples(out.data(),8192,rows)
                               : s.receiveSamples(out.data(),8192);
    if(g==0) break; total+=g; if(traced){ totalRows+=(unsigned)rows.size();
      if(g!=(unsigned)rows.size()){ std::printf("MISMATCH flush g=%u rows=%zu\n",g,rows.size()); return; } } }
  std::printf("%s total=%u totalRows=%u storage=%zu\n", traced?"TRACED":"PLAIN ", total, totalRows, traced?s.getTraceStorageTerms():0);
}
int main(){ run(false); run(true); }
