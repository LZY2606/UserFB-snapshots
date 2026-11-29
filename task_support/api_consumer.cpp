#include <StftPitchShift/TimeWarp.h>
#include <cmath>
#include <iostream>
#include <vector>
int main(){
 using namespace stftpitchshift;
 TimeWarp p(512,128,48000,std::vector<TimeAnchor>{{0,0},{1024,1024}});
 std::vector<double> in(1024,0),out(4096,123);size_t sent=0,received=0;bool done=false;
 for(int turns=0;!done&&turns<256;++turns){
  auto r=p.process(std::span<const double>(in).subspan(sent),out,true);
  if(r.consumed>1024-sent||r.produced>out.size())return 10;
  for(size_t i=0;i<r.produced;++i)if(!std::isfinite(out[i])||std::abs(out[i])>1e-12){std::cerr<<"API_PCM_FINITE_ZERO\n";return 11;}
  sent+=r.consumed;received+=r.produced;done=r.done;
 }
 if(!done||sent!=1024||received!=1024||p.inputFrames()!=1024||p.outputFrames()!=1024)return 12;
 p.reset();if(p.inputFrames()!=0||p.outputFrames()!=0)return 13;
 std::cout<<"API_CONSUMER_OK zero_frames="<<received<<'\n';
}
