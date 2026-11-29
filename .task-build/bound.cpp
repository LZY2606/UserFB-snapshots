#include "SoundTouch.h"
#include <cstdio>
#include <vector>
using namespace soundtouch;
static size_t peakAt(unsigned blocks, float rate) {
  SoundTouch s;
  s.setSampleRate(48000); s.setChannels(2);
  s.setRate(rate); s.setTempo(0.83f);
  s.setSetting(SETTING_USE_AA_FILTER, 1);
  s.enableSourceTrace(0);
  std::vector<float> in(113 * 2), out(512 * 2);
  std::vector<SourceRow> rows;
  size_t peak = 0;
  for (unsigned b = 0; b < blocks; ++b) {
    for (auto &v : in) v = 0.2f;
    s.putSamples(in.data(), 113);
    for (;;) { if (!s.receiveSamples(out.data(), 512, rows)) break; }
    size_t t = s.getTraceStorageTerms();
    if (t > peak) peak = t;
  }
  return peak;
}
int main() {
  for (float rate : {0.73f, 1.31f})
    for (unsigned blocks : {200u, 800u, 3000u})
      std::printf("rate=%.2f blocks=%u peak=%zu\n", rate, blocks, peakAt(blocks, rate));
}
