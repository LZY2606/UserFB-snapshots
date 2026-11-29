#include "SoundTouch.h"
#include <cstdio>
#include <vector>
using namespace soundtouch;
int main(){
  for(float rate:{1.2f,0.8f}) for(float tempo:{0.8f,1.0f}){
    SoundTouch st; st.setSampleRate(48000); st.setChannels(1);
    st.setRate(rate); st.setTempo(tempo);
    st.enableSourceTrace(500);
    std::vector<float> in(300);
    for(int i=0;i<300;++i) in[i]=0.2f;
    st.putSamples(in.data(),300); st.flush();
    std::vector<float> buf(8192); std::vector<SourceRow> rows;
    unsigned n=st.receiveSamples(buf.data(),8192,rows);
    unsigned empty=0; for(auto&r:rows) if(r.empty()) ++empty;
    std::printf("rate=%.1f tempo=%.1f n=%u empty=%u\n",rate,tempo,n,empty);
  }
}
