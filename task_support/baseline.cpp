#include "DspFilters/Dsp.h"
#include <cassert>
#include <cmath>
#include <cstdio>
int main(){
    Dsp::SimpleFilter<Dsp::Butterworth::LowPass<8>,1> f;
    f.setup(5,48000.0,3200.0);
    double x[256];
    for(auto &s:x) s=0.5;
    double *p[]={x};
    f.process(256,p);
    assert(std::fabs(x[0]-0.5)>0.1);
    assert(std::isfinite(x[255]) && std::fabs(x[255]-0.5)<1e-6);
    std::printf("DSPFILTERS_BASELINE lowpass_steady=%.1f finite=%d\n",x[255],(int)std::isfinite(x[255]));
}
