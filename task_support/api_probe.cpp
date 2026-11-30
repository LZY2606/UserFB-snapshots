#include "DspFilters/ZeroPhase.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
int main(){
    double x[]={0.375,-0.625,0.375,-0.625,0.375,-0.625};
    assert(Dsp::zeroPhaseButterworth(x,3,2,false,5,48000,1800));
    for(int i=0;i<3;i++){
        assert(std::fabs(x[i*2]-0.375)<1e-8 && std::fabs(x[i*2+1]+0.625)<1e-8);
    }
    assert(Dsp::zeroPhaseButterworth(x,3,2,true,5,48000,1800));
    for(double i:x) assert(std::fabs(i)<1e-8);
    double impulse[1026]={};
    impulse[512]=1;
    for(int i=0;i<513;i++)impulse[2*i+1]=(i%2==0?0.25:-0.25);
    assert(Dsp::zeroPhaseButterworth(impulse,513,2,false,5,48000,3200));
    const double center=impulse[512],neighbor=impulse[510];
    assert(0.01 < center && center < 0.9 && 0.001 < neighbor && neighbor < center);
    for(int i=1;i<=35;i++)assert(std::fabs(impulse[512-2*i]-impulse[512+2*i])<1e-9);
    assert(std::fabs(impulse[513])<1e-4);
    double remains[4]={0.5,1.,-0.5,0.8}, saved[4];
    std::memcpy(saved,remains,sizeof saved);
    assert(!Dsp::zeroPhaseButterworth(remains,4,1,false,3,48000,24000));
    assert(!std::memcmp(saved,remains,sizeof saved));
    std::puts("ZERO_PHASE_OK dc=1 mirrored_impulse=1 invalid_atomic=1");
}
