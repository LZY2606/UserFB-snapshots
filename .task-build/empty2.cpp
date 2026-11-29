#include "SoundTouch.h"
#include <cstdio>
#include <vector>
using namespace soundtouch;
int main(){
  for(unsigned N:{2000u,8000u,16000u}){
    SoundTouch st; st.setSampleRate(48000); st.setChannels(1);
    st.setRate(0.8f); st.setTempo(0.8f);
    st.enableSourceTrace(500);
    std::vector<float> in(N);
    for(unsigned i=0;i<N;++i) in[i]=0.2f;
    st.putSamples(in.data(),N); st.flush();
    std::vector<float> buf(32768); std::vector<SourceRow> rows;
    unsigned n=st.receiveSamples(buf.data(),32768,rows);
    unsigned empty=0,nonempty=0; for(auto&r:rows){ if(r.empty())++empty; else ++nonempty; }
    std::printf("N=%u n=%u empty=%u nonempty=%u\n",N,n,empty,nonempty);
  }
}
