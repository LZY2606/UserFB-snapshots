/*
 * PartitionSearchExample - a small, host-runnable C++ example for the
 * optional exhaustive partition-motion coding added to TinyH264's software
 * encoder (SoftwareEncoder/TinyH264Encoder::setPartitionSearch, see
 * docs/partition-search.md for the complete search-rule description).
 *
 * It generates a tiny non-flat 64x64 YUV 4:2:0 sequence with different
 * motion in the four 8x8 quadrants, encodes one I-frame followed by several
 * P-frames WITH partition search enabled (fixed QP, a +/-6 pixel integer-pel
 * window), decodes the result with the same library's TinyH264Decoder,
 * and reports how many macroblocks used the P_16x8/P_8x16/P_8x8 shapes.
 * It uses only the public TinyH264Encoder/TinyH264Decoder API - no
 * internal headers, no asset files.
 *
 * Build (from the repository root; the partition decision engine lives in
 * src/encoder/h264_partition_search.cpp and must be linked in):
 *
 *   c++ -std=c++17 -O2 -I. -Isrc \
 *     examples/PartitionSearchExample/partition_search_example.cpp \
 *     src/encoder/h264_partition_search.cpp \
 *     -o /tmp/partition_search_example
 *   /tmp/partition_search_example
 *
 * On an Arduino/ESP32 build the same calls work inside a .ino sketch that
 * includes <TinyH264Encoder.h> (the Arduino/ESP-IDF build compiles every
 * .cpp under src/ automatically, including h264_partition_search.cpp).
 * The ESP32-P4 hardware backend rejects setPartitionSearch(true) (returns
 * false); call setUseHardware(false) first to use this software path.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <vector>

#include "TinyH264Decoder.h"
#include "TinyH264Encoder.h"

using namespace tinyh264;

namespace {
constexpr int kWidth = 64;
constexpr int kHeight = 64;
constexpr int kFrames = 6;  // 1 I-frame + 5 P-frames

uint8_t clamp255(int v) { return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v)); }

// Deterministic non-flat luma pattern with four distinct quadrant levels
// and fine structure, plus non-constant chroma.
void makePattern(std::vector<uint8_t>& y, std::vector<uint8_t>& u,
                 std::vector<uint8_t>& v) {
  y.assign((size_t)kWidth * kHeight, 0);
  u.assign((size_t)(kWidth / 2) * (kHeight / 2), 128);
  v.assign((size_t)(kWidth / 2) * (kHeight / 2), 128);
  for (int yy = 0; yy < kHeight; ++yy) {
    for (int xx = 0; xx < kWidth; ++xx) {
      int q = (xx / 16) + 4 * (yy / 16);  // 4x4 macroblock grid
      int base = 40 + (q * 37) % 170;
      int fine = ((xx * 7 + yy * 11 + ((xx ^ yy) * 3)) & 31) - 15;
      y[(size_t)yy * kWidth + xx] = clamp255(base + fine);
    }
  }
  for (int cy = 0; cy < kHeight / 2; ++cy) {
    for (int cx = 0; cx < kWidth / 2; ++cx) {
      u[(size_t)cy * (kWidth / 2) + cx] =
          clamp255(128 + ((cx * 13 + cy * 7) & 31) - 16);
      v[(size_t)cy * (kWidth / 2) + cx] =
          clamp255(128 + ((cx * 5 + cy * 17) & 31) - 16);
    }
  }
}

// Moves the previous frame by a per-8x8-quadrant integer motion field
// (TL +2,+2; TR -2,+2; BL +2,-2; BR -2,-2), edge-replicated, so the
// partition search has unmistakable top/bottom/left/right/four-quadrant
// motion to partition around.
void shiftFrame(const std::vector<uint8_t>& py,
                const std::vector<uint8_t>& pu,
                const std::vector<uint8_t>& pv, int frame,
                std::vector<uint8_t>& y, std::vector<uint8_t>& u,
                std::vector<uint8_t>& v) {
  y.resize((size_t)kWidth * kHeight);
  u.resize((size_t)(kWidth / 2) * (kHeight / 2));
  v.resize((size_t)(kWidth / 2) * (kHeight / 2));
  for (int yy = 0; yy < kHeight; ++yy) {
    for (int xx = 0; xx < kWidth; ++xx) {
      int qx = (xx / 8) & 1, qy = (yy / 8) & 1;
      static const int mxTab[4] = {2, -2, 2, -2};
      static const int myTab[4] = {2, 2, -2, -2};
      int q = qy * 2 + qx;
      int mx = mxTab[q] + (frame & 1);  // alternate +/-3 on odd frames
      int my = myTab[q];
      int sx = xx + mx;
      int sy = yy + my;
      sx = sx < 0 ? 0 : (sx >= kWidth ? kWidth - 1 : sx);
      sy = sy < 0 ? 0 : (sy >= kHeight ? kHeight - 1 : sy);
      y[(size_t)yy * kWidth + xx] = py[(size_t)sy * kWidth + sx];
    }
  }
  for (int cy = 0; cy < kHeight / 2; ++cy) {
    for (int cx = 0; cx < kWidth / 2; ++cx) {
      int qx = (cx * 2 / 8) & 1, qy = (cy * 2 / 8) & 1;
      static const int mxTab[4] = {2, -2, 2, -2};
      static const int myTab[4] = {2, 2, -2, -2};
      int q = qy * 2 + qx;
      int sx = cx + mxTab[q] / 2;
      int sy = cy + myTab[q] / 2;
      sx = sx < 0 ? 0 : (sx >= kWidth / 2 ? kWidth / 2 - 1 : sx);
      sy = sy < 0 ? 0 : (sy >= kHeight / 2 ? kHeight / 2 - 1 : sy);
      u[(size_t)cy * (kWidth / 2) + cx] =
          pu[(size_t)sy * (kWidth / 2) + sx];
      v[(size_t)cy * (kWidth / 2) + cx] =
          pv[(size_t)sy * (kWidth / 2) + sx];
    }
  }
}

struct DecodeReport {
  int frames = 0;
  int partitionMbs = 0;  // MBs whose mb_type is 1/2/3 on the last frame
};

void reportCallback(TinyH264Decoder<>& dec, void* userData) {
  DecodeReport* rep = static_cast<DecodeReport*>(userData);
  ++rep->frames;
  // Inspect the just-decoded picture's saved partition list via the
  // decoder's metadata table (public accessor added with this feature).
  const MbInfoTable& info = dec.mbInfoTable();
  int mbW = dec.width() / 16, mbH = dec.height() / 16;
  int partitionMbs = 0;
  for (int my = 0; my < mbH; ++my) {
    for (int mx = 0; mx < mbW; ++mx) {
      const MacroblockInfo& mb = info.at(mx, my);
      for (int i = 0; i < mb.numPartitions; ++i) {
        uint8_t t = mb.partitions[i].mbType;
        if (t == kPL0_L0_16x8 || t == kPL0_L0_8x16 || t == kP8x8) {
          ++partitionMbs;
          break;
        }
      }
    }
  }
  rep->partitionMbs = partitionMbs;
}
}  // namespace

int main() {
  TinyH264Encoder<> encoder;
  encoder.setSize(kWidth, kHeight);
  encoder.setQp(24);                  // fixed QP for this example
  encoder.setMotionSearchRange(6);    // +/-6 integer-pel window
  if (!encoder.setPartitionSearch(true)) {
    printf("setPartitionSearch(true) was rejected (hardware backend?)\n");
    return 1;
  }
  printf("partition search enabled: %s\n",
         encoder.partitionSearch() ? "yes" : "no");

  std::vector<uint8_t> frameY, frameU, frameV;
  std::vector<uint8_t> previousY, previousU, previousV;
  std::vector<uint8_t> bitstream(1 << 20);
  size_t totalBytes = 0;

  for (int f = 0; f < kFrames; ++f) {
    if (f == 0) {
      makePattern(frameY, frameU, frameV);
    } else {
      shiftFrame(previousY, previousU, previousV, f, frameY, frameU, frameV);
    }
    size_t n = encoder.encodeFrame(frameY.data(), frameU.data(), frameV.data(),
                                   bitstream.data() + totalBytes,
                                   bitstream.size() - totalBytes);
    if (n == 0) {
      printf("encodeFrame(%d) failed\n", f);
      return 1;
    }
    totalBytes += n;
    printf("frame %d encoded: %zu bytes (lastQp=%d)\n", f, n,
           encoder.lastQp());
    previousY = frameY;
    previousU = frameU;
    previousV = frameV;
  }

  TinyH264Decoder<> decoder;
  DecodeReport report;
  decoder.setCallback(reportCallback, &report);
  decoder.write(bitstream.data(), totalBytes);
  if (decoder.hasError() || report.frames != kFrames) {
    printf("decode failed: error=%d frames=%d/%d\n",
           (int)decoder.hasError(), report.frames, kFrames);
    return 1;
  }
  printf("decoded %d frames OK; last picture used partition shapes in %d "
         "of %d macroblocks\n",
         report.frames, report.partitionMbs, (kWidth / 16) * (kHeight / 16));
  printf("PartitionSearchExample: OK (%zu stream bytes)\n", totalBytes);
  return 0;
}
