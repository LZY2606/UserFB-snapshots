#include "Iir.h"
#include <cmath>
#include <cstdio>
int main() {
    Iir::Butterworth::LowPass<4> low; Iir::Butterworth::HighPass<4> high;
    low.setup(48000.0,2000.0); high.setup(48000.0,2000.0);
    double lo=0, hi=0;
    for (int i=0;i<1024;++i) { lo=low.filter(1.0); hi=high.filter(1.0); }
    if (!(std::abs(lo-1.0)<1e-8 && std::abs(hi)<1e-8)) return 1;
    low.reset(); high.reset();
    double a=low.filter(1.0), b=high.filter(1.0);
    if (!(a>0 && a<b && b<1)) return 2;
    const double original[2][6] = {
        {.19, .17, .09, 1.0, -.45, .08},
        {.35, -.21, .07, 1.0, -.12, -.17}
    };
    const double reversed[2][6] = {
        {.35, -.21, .07, 1.0, -.12, -.17},
        {.19, .17, .09, 1.0, -.45, .08}
    };
    using Chain = Iir::Custom::SOSCascade<2, Iir::TransposedDirectFormII>;
    Chain first(original), second(reversed), live(original), control(original);
    for (int i = 0; i < 32; ++i) {
        const double input = i == 0 ? 1.0 : ((i % 7) - 3) / 9.0;
        if (std::abs(first.filter(input)-second.filter(input)) > 1e-12) return 3;
        if (live.filter(input) != control.filter(input)) return 4;
    }
    live.setup(reversed);
    if (std::abs(live.filter(.25)-control.filter(.25)) < 1e-5) return 5;
    std::puts("SOS_SOURCE cold_reorder_equal=1 live_setup_transient=1");
    std::puts("BASELINE_OK");
}
