#include "fixture.h"
#include <iostream>
int main(){
  aud::Specs specs{48000,aud::CHANNELS_STEREO};
  auto s=std::make_shared<fixture::Sound>(specs);
  aud::Sequence seq(specs,24,false);auto e=seq.add(s,0,1,0);
  auto r=seq.createQualityReader(aud::ResampleQuality::FASTEST);
  auto a=fixture::read(r,256);
  for(int i=0;i<256;i++)for(int c=0;c<2;c++){
    float got=a[2*i+c],want=fixture::value(i,c);
    if(!std::isfinite(got)||std::abs(got-want)>2e-5){std::cerr<<"BASELINE_PCM_MISMATCH "<<i<<" "<<c<<" "<<got<<" "<<want<<"\n";return 2;}
  }
  r->seek(100);auto b=fixture::read(r,17);
  for(int i=0;i<17;i++)for(int c=0;c<2;c++)if(!std::isfinite(b[2*i+c])||std::abs(b[2*i+c]-fixture::value(i+100,c))>2e-5)return 3;
  std::cout<<"BASELINE_SEQUENCE frames=256 stereo=1 finite=1 seek_suffix=1\n";
}
