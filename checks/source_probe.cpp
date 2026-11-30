#include <cassert>
#include <cmath>
#include <cstdio>
#include "Butterworth.h"
int main() {
    Butterworth b; std::vector<Biquad> coefficients; double gain=0;
    assert(b.loPass(48000,1800,0,4,coefficients,gain));
    assert(coefficients.size()==2 && std::isfinite(gain) && gain>0);
    float x[40]{}, a[40]{}, c[40]{};
    x[0]=1;
    auto* once = new BiquadChain(2);
    auto* split = new BiquadChain(2);
    once->processBiquad(x,a,1,40,coefficients.data());
    split->processBiquad(x,c,1,17,coefficients.data());
    split->processBiquad(x+17,c+17,1,23,coefficients.data());
    assert(std::abs(a[1])>0);
    for(int j=0;j<40;j++) assert(a[j]==c[j] && std::isfinite(a[j]));
    std::puts("baseline ok");
}
