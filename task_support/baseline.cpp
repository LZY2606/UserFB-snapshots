#include "PhysicalModeling/resonator.h"
#include <cmath>
#include <cstdio>
int main() {
    daisysp::Resonator low, high;
    low.Init(0.08f, 8, 48000.f); high.Init(0.27f, 8, 48000.f);
    low.SetFreq(170.f); high.SetFreq(340.f);
    double a=0, b=0, distinct=0;
    for (int i=0;i<1024;++i) {
        float x=low.Process(i==0), y=high.Process(i==0);
        if (!std::isfinite(x) || !std::isfinite(y)) return 1;
        a += x*x; b += y*y; distinct += std::abs(x-y);
    }
    if (!(a>1e-6 && b>1e-6 && distinct>1e-4)) return 2;
    std::puts("BASELINE_OK");
}
