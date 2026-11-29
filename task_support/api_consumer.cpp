#include "src/WaveStack.h"
#include <cmath>
#include <complex>
#include <cstdio>
#include <vector>
using namespace al::graphics;
static bool close(double x,double y){return std::isfinite(x)&&std::abs(x-y)<=1e-10;}
int main(){
  std::vector<std::complex<double>> input(16,{1,0});
  WaveStack stack(4,1.0,0.25,input);input[0]={9,9};
  stack.step(0.0,std::vector<WaveMask>{});
  const auto& f=stack.field();auto i=stack.intensity();auto s=stack.stats();
  if(f.size()!=16||i.size()!=16)return 10;
  for(size_t k=0;k<16;++k){
    if(!std::isfinite(f[k].real())||!std::isfinite(f[k].imag())){std::puts("API_REJECT field_nonfinite");return 11;}
    if(!close(f[k].real(),1)||!close(f[k].imag(),0))return 12;
    if(!std::isfinite(i[k])){std::puts("API_REJECT intensity_nonfinite");return 13;}
    if(!close(i[k],1))return 14;
  }
  if(s.fft_passes!=0||s.masked_pixels!=0||s.fragment_visits!=0)return 15;
  ImageData image(4,4);auto pixel=ImageData::makePixel(80,30,10,77);image.fill(pixel);
  stack.modulate(image);
  for(unsigned y=0;y<4;++y)for(unsigned x=0;x<4;++x)if(image.getPixel(x,y)!=pixel)return 16;
  std::puts("API_CONSUMER_COMPLETE field intensity stats modulate");
}
