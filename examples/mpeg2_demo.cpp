// mpeg2_demo.cpp - end-to-end MPEG-2 playback check for TinyMPGDecoder.
//
// Reads task_support/fixtures/progressive.m2v (a 64x48, 10-picture I/P/B
// MPEG-2 elementary stream using non-linear qscale, the second intra VLC
// table and 10-bit DC precision), feeds it through the SAME public
// TinyMPGDecoder::write() chunked path a live/container-demuxed caller
// would use (arbitrary chunk boundaries, isLastChunk=false until the final
// chunk), collects the display-order I420 frames via the frame callback,
// checks every pixel against the independently decoded
// progressive-ref.yuv oracle (per-sample abs diff <= 4, per-frame mean
// abs diff <= 0.3 - the task's external-material tolerance), and writes the
// ten tightly-packed I420 frames to .task-build/mpeg2-decoded.yuv.
//
// Prints the single success line
//   MPEG2_DEMO frames=10 size=64x48 PIXELS_OK
// only when all ten complete frames pass; exits non-zero otherwise.
//
// Build (see task_support/demo.sh):
//   c++ -std=c++17 -O2 -Isrc -Isrc/decoder examples/mpeg2_demo.cpp \
//       $(find src -name '*.cpp') -o .task-build/demo
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#include "TinyMPGDecoder.h"

using namespace tinympg;

namespace {

constexpr int kExpectedFrames = 10;
constexpr int kExpectedWidth = 64;
constexpr int kExpectedHeight = 48;
constexpr int kMaxSampleDiff = 4;
constexpr double kMaxMeanDiff = 0.3;
constexpr size_t kChunkBytes = 128;  // deliberately smaller than any unit

/// Locates the repository root whether the process cwd is the repo root
/// (task_support/demo.sh runs the binary that way) or the binary is launched
/// from elsewhere: the built executable lives in <repo>/.task-build/.
std::string repoRoot() {
  if (FILE* f = fopen("task_support/fixtures/progressive.m2v", "rb")) {
    fclose(f);
    return ".";
  }
#if defined(__APPLE__)
  char exePath[4096];
  uint32_t size = sizeof(exePath);
  if (_NSGetExecutablePath(exePath, &size) == 0) {
    char resolved[4096];
    if (realpath(exePath, resolved) != nullptr) {
      std::string p = resolved;
      for (int up = 0; up < 4; ++up) {
        size_t slash = p.find_last_of('/');
        if (slash == std::string::npos) break;
        p.resize(slash);
        std::string probe = p + "/task_support/fixtures/progressive.m2v";
        if (FILE* f = fopen(probe.c_str(), "rb")) {
          fclose(f);
          return p;
        }
      }
    }
  }
#endif
  return ".";
}

std::vector<uint8_t> readFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    std::fprintf(stderr, "mpeg2_demo: cannot open %s\n", path.c_str());
    std::exit(2);
  }
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)),
                              std::istreambuf_iterator<char>());
}

bool writeFile(const std::string& path, const std::vector<uint8_t>& data) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) return false;
  out.write(reinterpret_cast<const char*>(data.data()), (std::streamsize)data.size());
  return out.good();
}

struct FrameSink {
  std::vector<std::vector<uint8_t>> frames;
  int width = 0;
  int height = 0;
  bool packFailed = false;
};

void onFrame(TinyMPGDecoder<>& dec, void* userData) {
  FrameSink* sink = static_cast<FrameSink*>(userData);
  sink->width = dec.width();
  sink->height = dec.height();
  size_t frameBytes = (size_t)dec.width() * dec.height() +
                      2 * (size_t)(dec.width() / 2) * (dec.height() / 2);
  std::vector<uint8_t> packed(frameBytes);
  size_t written = dec.toYUV420(packed.data(), packed.size());
  if (written != frameBytes) {
    sink->packFailed = true;
    return;
  }
  sink->frames.push_back(std::move(packed));
}

/// Feeds `data` in fixed small chunks; every chunk except the last uses
/// isLastChunk=false so split start-code units are carried internally and
/// only completed units are parsed (the required streaming path).
TinyMPGDecoder<>::Status feedChunked(TinyMPGDecoder<>& dec, const std::vector<uint8_t>& data) {
  TinyMPGDecoder<>::Status st = TinyMPGDecoder<>::Status::kNeedMoreData;
  size_t off = 0;
  while (off < data.size()) {
    size_t n = std::min(kChunkBytes, data.size() - off);
    bool last = (off + n == data.size());
    st = dec.write(data.data() + off, n, last);
    if (dec.hasError()) return st;
    off += n;
  }
  return st;
}

}  // namespace

int main() {
  std::string root = repoRoot();
  std::string streamPath = root + "/task_support/fixtures/progressive.m2v";
  std::string refPath = root + "/task_support/fixtures/progressive-ref.yuv";
  std::string outPath = root + "/.task-build/mpeg2-decoded.yuv";

  std::vector<uint8_t> stream = readFile(streamPath);
  std::vector<uint8_t> ref = readFile(refPath);

  TinyMPGDecoder<> dec;
  FrameSink sink;
  dec.setCallback(onFrame, &sink);

  TinyMPGDecoder<>::Status st = feedChunked(dec, stream);
  if (dec.hasError()) {
    std::fprintf(stderr, "mpeg2_demo: decode failed status=%d\n", (int)st);
    return 1;
  }
  if (sink.packFailed) {
    std::fprintf(stderr, "mpeg2_demo: YUV pack failed\n");
    return 1;
  }

  const size_t frameBytes = (size_t)kExpectedWidth * kExpectedHeight +
                            2 * (size_t)(kExpectedWidth / 2) * (kExpectedHeight / 2);
  if (sink.frames.size() != (size_t)kExpectedFrames || sink.width != kExpectedWidth ||
      sink.height != kExpectedHeight) {
    std::fprintf(stderr, "mpeg2_demo: expected %d %dx%d frames, got %zu %dx%d\n",
                 kExpectedFrames, kExpectedWidth, kExpectedHeight, sink.frames.size(), sink.width,
                 sink.height);
    return 1;
  }
  if (ref.size() != frameBytes * kExpectedFrames) {
    std::fprintf(stderr, "mpeg2_demo: reference size %zu != %zu\n", ref.size(),
                 frameBytes * kExpectedFrames);
    return 1;
  }

  std::vector<uint8_t> decoded;
  decoded.reserve(frameBytes * kExpectedFrames);
  bool pixelsOk = true;
  for (int f = 0; f < kExpectedFrames; ++f) {
    const std::vector<uint8_t>& got = sink.frames[f];
    const uint8_t* want = ref.data() + (size_t)f * frameBytes;
    int maxDiff = 0;
    long long sumDiff = 0;
    for (size_t i = 0; i < frameBytes; ++i) {
      int d = std::abs((int)got[i] - (int)want[i]);
      if (d > maxDiff) maxDiff = d;
      sumDiff += d;
    }
    double meanDiff = (double)sumDiff / (double)frameBytes;
    std::printf("frame %d: maxDiff=%d meanDiff=%.4f\n", f, maxDiff, meanDiff);
    if (maxDiff > kMaxSampleDiff || meanDiff > kMaxMeanDiff) {
      std::fprintf(stderr, "mpeg2_demo: frame %d outside tolerance (max=%d mean=%.4f)\n", f,
                   maxDiff, meanDiff);
      pixelsOk = false;
    }
    decoded.insert(decoded.end(), got.begin(), got.end());
  }

  if (!writeFile(outPath, decoded)) {
    std::fprintf(stderr, "mpeg2_demo: cannot write %s\n", outPath.c_str());
    return 1;
  }

  if (!pixelsOk) return 1;
  std::printf("MPEG2_DEMO frames=%d size=%dx%d PIXELS_OK\n", kExpectedFrames, kExpectedWidth,
              kExpectedHeight);
  return 0;
}
