#include "SoundTouch.h"
#include <cstdio>
#include <vector>
#include <stdexcept>
using namespace soundtouch;

int main() {
  const int ch = 1;
  SoundTouch s;
  s.setSampleRate(48000);
  s.setChannels(ch);
  s.setRate(1.31f);
  s.setTempo(0.83f);
  s.setSetting(SETTING_USE_QUICKSEEK, 0);
  s.setSetting(SETTING_USE_AA_FILTER, 0);
  s.enableSourceTrace(0);

  std::vector<float> in(4000);
  for (int i = 0; i < 4000; ++i) in[i] = 0.25f * (float)i / 4000.f - 0.125f;
  unsigned sent = 0;
  std::vector<float> out(512);
  std::vector<SourceRow> rows;
  int round = 0;
  while (sent < 4000) {
    unsigned n = 113;
    if (n > 4000 - sent) n = 4000 - sent;
    s.putSamples(in.data() + sent, n);
    sent += n;
    if (round < 3 || round % 10 == 0)
      std::printf("round %d ready=%u unprocessed=%u\n", round, s.numSamples(),
                  s.numUnprocessedSamples());
    unsigned g = s.receiveSamples(out.data(), 512, rows);
    std::printf("round %d put_cum=%u got=%u rows=%zu\n", round++, sent, g, rows.size());
    if (g != rows.size()) throw std::runtime_error("MISMATCH preflush");
  }
  s.flush();
  unsigned n = s.receiveSamples(out.data(), 512, rows);
  std::printf("after flush got=%u rows=%zu\n", n, rows.size());
  if (n != rows.size()) throw std::runtime_error("MISMATCH flush");
  // drain remaining
  for (;;) {
    unsigned g = s.receiveSamples(out.data(), 512, rows);
    if (g == 0) break;
    if (g != rows.size()) throw std::runtime_error("MISMATCH drain");
    std::printf("drain got=%u rows=%zu\n", g, rows.size());
  }
  std::puts("DBG_OK");
  return 0;
}
