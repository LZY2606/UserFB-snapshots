#include "zita-resampler/vresampler.h"
#include <cmath>
#include <cstdio>
#include <vector>
#define CHECK(x) do{if(!(x)){std::fprintf(stderr,"baseline failed: %s\n",#x);return 1;}}while(0)
int main(){
 VResampler v;CHECK(v.setup(1.,2,32)==0);
 std::vector<float> in(4096),out(2048);
 for(unsigned i=0;i<2048;i++){in[2*i]=0.25f*std::sin(2*3.141592653589793*0.005*i);in[2*i+1]=-0.125f;}
 v.inp_count=2048;v.inp_data=in.data();v.out_count=1024;v.out_data=out.data();CHECK(v.process()==0);CHECK(v.out_count==0);
 double err=0,energy=0;
 for(unsigned i=0;i<1024;i++){
  CHECK(std::isfinite(out[2*i])&&std::isfinite(out[2*i+1]));
  double expected=.25*std::sin(2*3.141592653589793*.005*(i+31));
  err=std::fmax(err,std::fabs(out[2*i]-expected));err=std::fmax(err,std::fabs(out[2*i+1]+.125));
  energy+=double(out[2*i])*out[2*i];
 }
 CHECK(err<3e-4 && energy>1. && v.inpsize()==64);
 CHECK(2048-v.inp_count==1087);
 std::printf("ZITA_BASELINE produced=1024 consumed=%u max_error=%.9g energy=%.9g PASS\n",2048-v.inp_count,err,energy);
}
