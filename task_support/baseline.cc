#include "exhaleDecl.h"
#include <vector>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <cstdint>
struct Data { std::vector<unsigned char> asc; std::vector<std::vector<unsigned char> > au; };
Data encode() {
  std::vector<int32_t> pcm(2048);
  std::vector<unsigned char> out(65536),config(128);
  ExhaleEncAPI *enc=exhaleCreate(pcm.data(),out.data(),48000,2,1024,4,3,true,false);
  if(!enc)throw std::runtime_error("create");
  uint32_t n=0;
  if(exhaleInitEncoder(enc,config.data(),&n)||n==0||n>config.size())throw std::runtime_error("init");
  Data result; result.asc.assign(config.begin(),config.begin()+n);
  for(int f=0;f<24;f++){
    for(int s=0;s<1024;s++)for(int c=0;c<2;c++){
      int t=f*1024+s;
      int value=((t/(13+c*6))%2?1:-1)*(1<<19);
      if(f%5==2 && s<40+c*20)value=(s%2?1:-1)*(1<<22);
      pcm[s*2+c]=value;
    }
    unsigned bytes=f?exhaleEncodeFrame(enc):exhaleEncodeLookahead(enc);
    if(bytes<=2||bytes>out.size())throw std::runtime_error("encode");
    result.au.emplace_back(out.begin(),out.begin()+bytes);
  }
  exhaleDelete(enc);return result;
}
int main(){try{
  Data a=encode(),b=encode();
  if(a.asc!=b.asc||a.au!=b.au||a.au.size()!=24)throw std::runtime_error("determinism");
  size_t bytes=0,independent=0,preroll=0;
  std::ofstream cfg(".task-build/baseline.asc",std::ios::binary),au(".task-build/baseline.au",std::ios::binary);
  cfg.write((char*)a.asc.data(),a.asc.size());
  for(auto &v:a.au){bytes+=v.size();independent+=(v[0]&128)!=0;preroll+=(v[0]&64)!=0;
    uint32_t n=v.size();for(int k=0;k<4;k++)au.put((n>>(8*k))&255);au.write((char*)v.data(),v.size());}
  if(bytes<500||independent<4||preroll<2||!cfg||!au)throw std::runtime_error("output");
  std::cout<<"EXHALE_BASELINE aus=24 deterministic=1 bytes="<<bytes<<" independent="<<independent<<" preroll="<<preroll<<" PASS\n";
  return 0;
}catch(const std::exception&e){std::cerr<<e.what()<<"\n";return 1;}}
