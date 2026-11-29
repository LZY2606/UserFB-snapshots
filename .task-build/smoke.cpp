#include "SoundTouch.h"
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>
#include <stdexcept>
using namespace soundtouch;

static std::vector<float> makeInput(unsigned n, int ch) {
  std::vector<float> in(n * ch);
  uint32_t rng = 12345;
  for (unsigned i = 0; i < n; ++i) {
    rng = rng * 1664525u + 1013904223u;
    float x = 0.4f * std::sin(i * 0.031) +
              0.2f * (float(int(rng >> 16) - 32768) / 32768.f);
    for (int c = 0; c < ch; ++c) in[i * ch + c] = x * ((c % 2) ? -1.f : 1.f);
  }
  return in;
}

static double maxReconError(SoundTouch &s, const std::vector<float> &in,
                            int ch, uint64_t firstFrame, unsigned nIn,
                            std::vector<float> &outAll,
                            std::vector<SourceRow> &rowAll) {
  std::vector<float> out(257 * ch);
  std::vector<SourceRow> rows;
  double worst = 0;
  for (;;) {
    unsigned n = s.receiveSamples(out.data(), 257, rows);
    if (n == 0) break;
    if (rows.size() != n) throw std::runtime_error("row count mismatch");
    for (unsigned i = 0; i < n; ++i) {
      for (int c = 0; c < ch; ++c) {
        double acc = 0;
        for (const SourceWeight &w : rows[i]) {
          if (w.frame < firstFrame || w.frame >= firstFrame + nIn)
            throw std::runtime_error("frame out of input range");
          acc += w.weight * in[(w.frame - firstFrame) * ch + c];
        }
        double err = std::fabs(acc - (double)out[i * ch + c]);
        if (err > worst) worst = err;
      }
      outAll.insert(outAll.end(), out.begin() + i * ch,
                    out.begin() + (i + 1) * ch);
      rowAll.push_back(rows[i]);
    }
  }
  return worst;
}

int main() {
  for (int ch : {1, 2, 6})
    for (float rate : {0.73f, 1.31f})
      for (int aa : {0, 1})
        for (int qs : {0, 1}) {
          SoundTouch s;
          s.setSampleRate(48000);
          s.setChannels(ch);
          s.setRate(rate);
          s.setTempo(0.83f);
          s.setSetting(SETTING_USE_QUICKSEEK, qs);
          s.setSetting(SETTING_USE_AA_FILTER, aa);
          s.enableSourceTrace(1000);

          auto in = makeInput(24000, ch);
          unsigned sent = 0;
          int blk = 0;
          std::vector<float> outAll;
          std::vector<SourceRow> rowAll;
          while (sent < 24000) {
            unsigned n = (blk++ % 3 == 0 ? 1 : blk % 3 == 1 ? 7 : 113);
            if (n > 24000 - sent) n = 24000 - sent;
            s.putSamples(in.data() + sent * ch, n);
            sent += n;
            double e = maxReconError(s, in, ch, 1000, 24000, outAll, rowAll);
            if (e > 3e-5) {
              std::printf("HIGH ERROR ch=%d rate=%.2f aa=%d qs=%d e=%.3g\n",
                          ch, rate, aa, qs, e);
              return 2;
            }
          }
          s.flush();
          double e = maxReconError(s, in, ch, 1000, 24000, outAll, rowAll);
          // validate sorted/no dup
          for (auto &r : rowAll) {
            for (size_t i = 1; i < r.size(); ++i)
              if (!(r[i - 1].frame < r[i].frame))
                throw std::runtime_error("row not strictly sorted");
          }
          std::printf("OK ch=%d rate=%.2f aa=%d qs=%d out=%zu err=%.3g terms=%zu\n",
                      ch, rate, aa, qs, outAll.size() / ch, e,
                      s.getTraceStorageTerms());
        }
  std::puts("SMOKE_OK");
}
