/*
 * Picture-parallelism demo for libde265.
 *
 * Usage: picture_parallel_demo <raw-h265-file>
 *
 * Decodes the same stream twice with de265_set_picture_parallelism() set to
 * 1 (original one-picture-at-a-time path) and 2 (dual-picture scheduling),
 * using a small fixed worker pool, and compares the full per-frame pixel
 * summaries and PTS sequences. The process exits 0 only when both runs agree.
 *
 * This example uses only the public de265 C API.
 */

#include "libde265/de265.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr uint64_t kFnvOffset = 14695981039346656037ull;
constexpr uint64_t kFnvPrime = 1099511628211ull;

struct FrameSummary {
  uint64_t pixel_hash = kFnvOffset; // per-frame FNV-1a over the visible planes
  de265_PTS pts = 0;
  int width = 0;
  int height = 0;
};

struct SequenceSummary {
  int frames = 0;
  uint64_t stream_hash = kFnvOffset; // continuous FNV over all frames
  std::vector<FrameSummary> items;
};

std::vector<unsigned char> read_file(const char* path)
{
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return {};
  }
  return std::vector<unsigned char>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

// Split Annex-B start codes so each NAL can be pushed with its own PTS
// (the NAL's index), making the PTS check meaningful despite reordering.
std::vector<std::vector<unsigned char>> split_nals(const std::vector<unsigned char>& b)
{
  struct Sc { size_t sc; size_t payload; };
  std::vector<Sc> nals;
  for (size_t i = 0; i + 3 < b.size();) {
    if (b[i] == 0 && b[i + 1] == 0) {
      if (b[i + 2] == 1) { nals.push_back({i, i + 3}); i += 3; continue; }
      if (b[i + 2] == 0 && i + 4 < b.size() && b[i + 3] == 1) {
        nals.push_back({i, i + 4}); i += 4; continue;
      }
    }
    ++i;
  }

  std::vector<std::vector<unsigned char>> out;
  for (size_t k = 0; k < nals.size(); k++) {
    size_t end = (k + 1 < nals.size()) ? nals[k + 1].sc : b.size();
    out.emplace_back(b.begin() + nals[k].payload, b.begin() + end);
  }
  return out;
}

uint64_t hash_plane(const de265_image* img, int channel, uint64_t h)
{
  int stride = 0;
  int w = de265_get_image_width(img, channel);
  int hgt = de265_get_image_height(img, channel);
  const unsigned char* plane = de265_get_image_plane(img, channel, &stride);
  if (!plane || w <= 0 || hgt <= 0) return h;

  for (int y = 0; y < hgt; y++) {
    const unsigned char* row = plane + static_cast<size_t>(y) * stride;
    for (int x = 0; x < w; x++) {
      h ^= row[x];
      h *= kFnvPrime;
    }
  }
  return h;
}

SequenceSummary run_mode(const std::vector<unsigned char>& bytes, int mode, int workers)
{
  SequenceSummary sum;

  de265_decoder_context* d = de265_new_decoder();
  if (!d) {
    std::fprintf(stderr, "de265_new_decoder failed\n");
    return sum;
  }

  if (workers > 0) {
    de265_error err = de265_start_worker_threads(d, workers);
    if (err != DE265_OK) {
      std::fprintf(stderr, "de265_start_worker_threads failed: %s\n",
                   de265_get_error_text(err));
      de265_free_decoder(d);
      return sum;
    }
  }

  de265_error err = de265_set_picture_parallelism(d, mode);
  if (err != DE265_OK) {
    std::fprintf(stderr, "set_picture_parallelism(%d) failed: %s\n",
                 mode, de265_get_error_text(err));
    de265_free_decoder(d);
    return sum;
  }

  // Push NAL by NAL with PTS = NAL index so PTS propagation through reorder
  // is observable.
  auto nals = split_nals(bytes);
  for (size_t i = 0; i < nals.size(); i++) {
    de265_error e = de265_push_NAL(d, nals[i].data(), static_cast<int>(nals[i].size()),
                                  static_cast<de265_PTS>(i), nullptr);
    if (e != DE265_OK) {
      std::fprintf(stderr, "push_NAL %zu failed: %s\n", i, de265_get_error_text(e));
      de265_free_decoder(d);
      return sum;
    }
  }
  de265_flush_data(d);

  int more = 1;
  for (int loops = 0; loops < 5000000 && more; ++loops) {
    err = de265_decode(d, &more);

    const de265_image* img;
    while ((img = de265_get_next_picture(d)) != nullptr) {
      FrameSummary fs;
      fs.pts = de265_get_image_PTS(img);
      fs.width = de265_get_image_width(img, 0);
      fs.height = de265_get_image_height(img, 0);
      fs.pixel_hash = kFnvOffset;
      for (int c = 0; c < 3; c++) {
        fs.pixel_hash = hash_plane(img, c, fs.pixel_hash);
        sum.stream_hash = hash_plane(img, c, sum.stream_hash);
      }
      sum.items.push_back(fs);
      ++sum.frames;
    }

    if (err == DE265_ERROR_WAITING_FOR_INPUT_DATA) break;
    if (err != DE265_OK && err != DE265_ERROR_IMAGE_BUFFER_FULL) {
      std::fprintf(stderr, "decode error mode=%d: %s\n", mode, de265_get_error_text(err));
      de265_free_decoder(d);
      return sum;
    }
  }

  std::printf("PICTURE_PARALLEL_DEMO mode=%d workers=%d frames=%d pixel_fnv=%016llx\n",
              mode, workers, sum.frames,
              static_cast<unsigned long long>(sum.stream_hash));

  de265_free_decoder(d);
  return sum;
}

bool summaries_equal(const SequenceSummary& a, const SequenceSummary& b)
{
  if (a.frames != b.frames || a.items.size() != b.items.size()) {
    std::printf("frame count mismatch: %d vs %d\n", a.frames, b.frames);
    return false;
  }
  if (a.stream_hash != b.stream_hash) {
    std::printf("stream pixel hash mismatch: %016llx vs %016llx\n",
                (unsigned long long)a.stream_hash, (unsigned long long)b.stream_hash);
    return false;
  }
  for (size_t i = 0; i < a.items.size(); i++) {
    const FrameSummary& x = a.items[i];
    const FrameSummary& y = b.items[i];
    if (x.pixel_hash != y.pixel_hash || x.pts != y.pts ||
        x.width != y.width || x.height != y.height) {
      std::printf("frame %zu mismatch: hash %016llx/%016llx pts %lld/%lld\n",
                  i,
                  (unsigned long long)x.pixel_hash, (unsigned long long)y.pixel_hash,
                  (long long)x.pts, (long long)y.pts);
      return false;
    }
  }
  return true;
}

} // namespace

int main(int argc, char** argv)
{
  if (argc != 2) {
    std::fprintf(stderr, "usage: %s <raw-h265-file>\n", argv[0]);
    return 2;
  }

  std::vector<unsigned char> bytes = read_file(argv[1]);
  if (bytes.empty()) {
    std::fprintf(stderr, "cannot read input: %s\n", argv[1]);
    return 2;
  }

  unsigned hw = std::thread::hardware_concurrency();
  int workers = hw > 0 ? static_cast<int>(hw) : 4;
  if (workers < 2) workers = 2;
  if (workers > 8) workers = 8;

  SequenceSummary sequential = run_mode(bytes, 1, workers);
  SequenceSummary parallel = run_mode(bytes, 2, workers);

  if (sequential.frames == 0 || parallel.frames == 0) {
    std::fprintf(stderr, "decoding produced no frames\n");
    return 1;
  }

  if (!summaries_equal(sequential, parallel)) {
    std::puts("PICTURE_PARALLEL_DEMO MISMATCH");
    return 1;
  }

  std::puts("PICTURE_PARALLEL_DEMO_COMPLETE modes=1,2 pixels_and_pts_equal=1");
  return 0;
}
