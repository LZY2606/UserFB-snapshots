#include "SoundTouch.h"
#include <cassert>
#include <cstdio>
#include <stdexcept>
#include <vector>
using namespace soundtouch;
int main(){
  { SoundTouch s; s.setSampleRate(48000); s.setChannels(1);
    s.enableSourceTrace(1000); s.enableSourceTrace(7777);
    std::vector<float> in(20000,0.2f), out(4096);
    std::vector<SourceRow> rows;
    s.putSamples(in.data(),20000); s.flush();
    unsigned n=s.receiveSamples(out.data(),4096,rows);
    uint64_t mn=~0ull; for(auto&r:rows) for(auto&w:r) if(w.frame<mn)mn=w.frame;
    assert(mn>=7777); std::puts("re-enable replaces firstFrame: OK");
  }
  { SoundTouch s; s.setSampleRate(48000); s.setChannels(1); s.setRate(1.1f);
    s.enableSourceTrace(0);
    std::vector<float> in(100,0.2f); s.putSamples(in.data(),100);
    bool threw=false; try{s.setRate(1.9f);}catch(const std::logic_error&){threw=true;}
    assert(threw);
    // incremental drain (realistic schedule), then more input + flush
    std::vector<float> in2(20000,0.2f),out(512); std::vector<SourceRow> rows;
    unsigned sent=0; unsigned total=0;
    while(sent<20000){ unsigned n=113; if(n>20000-sent)n=20000-sent;
      s.putSamples(in2.data()+sent,n); sent+=n;
      while(s.receiveSamples(out.data(),512,rows)) total+=rows.size(); }
    s.flush();
    while(s.receiveSamples(out.data(),512,rows)) total+=rows.size();
    assert(total>0); std::printf("lock preserved state; produced %u frames: OK\n",total);
  }
  { SoundTouch s; s.setSampleRate(48000); s.setChannels(1);
    std::vector<float> out(8); std::vector<SourceRow> rows;
    bool threw=false; try{s.receiveSamples(out.data(),4,rows);}catch(const std::logic_error&){threw=true;}
    assert(threw); std::puts("off-trace new overload throws logic_error: OK");
  }
  std::puts("FINAL_CHECK_OK");
}
