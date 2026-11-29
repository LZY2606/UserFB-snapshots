#include "SoundTouch.h"
#include <cstdio>
#include <vector>
using namespace soundtouch;
int main() {
  for (float rate : {0.73f, 1.31f}) {
    SoundTouch s;
    s.setSampleRate(48000); s.setChannels(2);
    s.setRate(rate); s.setTempo(0.83f);
    s.setSetting(SETTING_USE_AA_FILTER, 1);
    s.enableSourceTrace(0);
    std::vector<float> in(113 * 2), out(512 * 2);
    std::vector<SourceRow> rows;
    size_t maxTerms = 0;
    for (unsigned total = 0; total < 300000; total += 113) {
      for (auto &v : in) v = 0.2f;
      s.putSamples(in.data(), 113);
      for (;;) {
        unsigned g = s.receiveSamples(out.data(), 512, rows);
        if (!g) break;
      }
      size_t t = s.getTraceStorageTerms();
      if (t > maxTerms) maxTerms = t;
    }
    std::printf("rate=%.2f maxTerms during stream=%zu final=%zu\n",
                rate, maxTerms, s.getTraceStorageTerms());
  }
}
