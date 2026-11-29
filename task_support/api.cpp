#include "fixture.h"
#include "sequence/PlaybackCurve.h"
#include <iostream>
int main(){
  aud::Specs specs{48000,aud::CHANNELS_STEREO};auto s=std::make_shared<fixture::Sound>(specs);
  aud::Sequence seq(specs,24,false);auto e=seq.add(s,0,1,0);
  e->setPlaybackCurve(std::vector<aud::PlaybackPoint>{{0,2},{1,2}});
  auto r=seq.createReader();auto a=fixture::read(r,64);
  for(int i=0;i<64;i++)for(int c=0;c<2;c++){
    float got=a[2*i+c],want=fixture::value(2*i,c);
    if(!std::isfinite(got)||std::abs(got-want)>2e-5){std::cerr<<"API_PCM_REJECT "<<i<<" "<<c<<"\n";return 11;}
  }
  e->clearPlaybackCurve();
  auto b=fixture::read(r,64);
  for(int i=0;i<64;i++)for(int c=0;c<2;c++){
    float got=b[2*i+c],want=fixture::value(64+i,c);
    if(!std::isfinite(got)||std::abs(got-want)>2e-5){std::cerr<<"API_CLEAR_PCM_REJECT "<<i<<" "<<c<<"\n";return 12;}
  }
  std::cout<<"PLAYBACK_API_FINITE_NORMAL\n";
}
