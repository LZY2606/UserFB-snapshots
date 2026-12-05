#include "Analysis/DelayEstimator.h"
#include <cmath>
#include <cstdio>
#include <vector>
int main() {
    dspark::DelayEstimator<float> meter;
    meter.prepare(48000.0,64);
    std::vector<float> a(22000), b(a.size());
    unsigned s=1;
    for (std::size_t i=0;i<a.size();++i) {
        s=1664525u*s+1013904223u;
        a[i]=static_cast<float>(static_cast<int>(s>>16)-32768)/32768.f;
        if(i>=23) b[i]=a[i-23];
    }
    const float* ap[]={a.data()}; const float* bp[]={b.data()};
    meter.push(dspark::AudioBufferView<const float>(ap,1,static_cast<int>(a.size())),
               dspark::AudioBufferView<const float>(bp,1,static_cast<int>(b.size())));
    auto r=meter.estimate();
    if(!r.valid || r.inverted || r.confidence<0.9 || std::abs(r.delaySamples-23.0)>0.05) return 1;
    std::puts("BASELINE_OK");
}
