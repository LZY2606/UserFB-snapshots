#pragma once
#include "ISound.h"
#include "IReader.h"
#include "sequence/Sequence.h"
#include "sequence/SequenceEntry.h"
#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>
namespace fixture {
struct Counters { int reads=0,seeks=0,maxRequest=0; };
inline float value(int n,int c) {
  return c==0 ? float(.12+.00003*(n%401)) : float(-.09-.00002*(n%277));
}
class Reader : public aud::IReader {
  int p=0; aud::Specs specs; std::shared_ptr<Counters> count;
public:
  Reader(aud::Specs s,std::shared_ptr<Counters> c):specs(s),count(c){}
  bool isSeekable()const override{return true;}
  void seek(int x)override{p=x;count->seeks++;}
  int getLength()const override{return 16384;}
  int getPosition()const override{return p;}
  aud::Specs getSpecs()const override{return specs;}
  void read(int& n,bool& eos,aud::sample_t* out)override{
    count->reads++;count->maxRequest=std::max(count->maxRequest,n);
    n=std::max(0,std::min(n,16384-p));
    for(int i=0;i<n;i++)for(int c=0;c<int(specs.channels);c++)out[i*specs.channels+c]=value(p+i,c);
    p+=n;eos=p>=16384;
  }
};
class Sound : public aud::ISound {
  aud::Specs specs;
public:
  std::shared_ptr<Counters> count=std::make_shared<Counters>();
  explicit Sound(aud::Specs s={48000,aud::CHANNELS_STEREO}):specs(s){}
  std::shared_ptr<aud::IReader> createReader()override{return std::make_shared<Reader>(specs,count);}
};
inline std::vector<float> read(std::shared_ptr<aud::IReader> r,int n){
  std::vector<float> a(n*r->getSpecs().channels);bool eos=false;int got=n;r->read(got,eos,a.data());
  if(got!=n)throw std::runtime_error("short Sequence read");return a;
}
}
