#include "Gist.h"
#include <cmath>
#include <cstdio>
#include <vector>
int main() {
    Gist<double> engine(512, 48000);
    std::vector<double> silence(512), tone(512);
    for (int i=0;i<512;++i) tone[i]=std::sin(i*6.283185307179586*12/512);
    engine.processAudioFrame(silence);
    if (engine.rootMeanSquare() != 0 || engine.complexSpectralDifference() != 0) return 1;
    engine.processAudioFrame(tone);
    if (!(std::abs(engine.rootMeanSquare()-std::sqrt(0.5)) < 1e-6)) return 2;
    const auto &s=engine.getMagnitudeSpectrum();
    if (!(s[12]>s[10]*4 && engine.complexSpectralDifference()>0)) return 3;
    std::puts("BASELINE_OK");
}
