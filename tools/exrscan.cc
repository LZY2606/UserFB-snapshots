// exrscan: load each EXR given on the command line through the public
// TinyEXR API (ParseEXRVersionFromMemory / ParseEXRHeaderFromMemory /
// LoadEXRImageFromMemory) and print one line per file:
//
//   <name> ret=<code> w=<w> h=<h> tiles=<n> inflate_calls=<n> inflate_bytes=<n> cpu_ms=<t> fnv=<hash>
//
// inflate_* counts every zlib uncompress() the decoder issues for that file
// (bytes = requested output size).  fnv hashes the decoded pixels (and tile
// coordinates for tiled images) so two decodes can be compared.
#include <zlib.h>

#include <sys/resource.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static unsigned long long g_calls = 0, g_bytes = 0;

extern "C" int exrscan_uncompress(Bytef *dst, uLongf *dst_len, const Bytef *src,
                                  uLong src_len) {
  g_calls++;
  g_bytes += *dst_len;
  return uncompress(dst, dst_len, src, src_len);
}
#define uncompress exrscan_uncompress

#define TINYEXR_USE_MINIZ 0
#define TINYEXR_USE_THREAD 0
#define TINYEXR_USE_OPENMP 0
#define TINYEXR_IMPLEMENTATION
#include "tinyexr.h"

static double cpu_ms() {
  struct rusage ru;
  getrusage(RUSAGE_SELF, &ru);
  return ru.ru_utime.tv_sec * 1e3 + ru.ru_utime.tv_usec / 1e3 +
         ru.ru_stime.tv_sec * 1e3 + ru.ru_stime.tv_usec / 1e3;
}

static void fnv(unsigned long long *h, const void *p, size_t n) {
  const unsigned char *b = static_cast<const unsigned char *>(p);
  for (size_t i = 0; i < n; i++) {
    *h ^= b[i];
    *h *= 1099511628211ULL;
  }
}

static size_t type_size(int t) {
  return t == TINYEXR_PIXELTYPE_HALF ? 2 : 4;
}

static unsigned long long hash_image(const EXRHeader &hdr, const EXRImage &img,
                                     int *ntiles) {
  unsigned long long h = 1469598103934665603ULL;
  *ntiles = 0;
  for (const EXRImage *lv = &img; lv; lv = lv->next_level) {
    fnv(&h, &lv->level_x, sizeof(int));
    fnv(&h, &lv->level_y, sizeof(int));
    if (lv->tiles) {
      for (int t = 0; t < lv->num_tiles; t++) {
        const EXRTile &tile = lv->tiles[t];
        (*ntiles)++;
        fnv(&h, &tile.offset_x, sizeof(int));
        fnv(&h, &tile.offset_y, sizeof(int));
        fnv(&h, &tile.width, sizeof(int));
        fnv(&h, &tile.height, sizeof(int));
        if (!tile.images) continue;
        for (int c = 0; c < hdr.num_channels; c++) {
          size_t es = type_size(hdr.pixel_types[c]);
          for (int y = 0; y < tile.height; y++)
            fnv(&h, tile.images[c] + es * size_t(y) * size_t(hdr.tile_size_x),
                es * size_t(tile.width));
        }
      }
    } else if (lv->images) {
      for (int c = 0; c < lv->num_channels; c++)
        fnv(&h, lv->images[c],
            type_size(hdr.pixel_types[c]) * size_t(lv->width) * size_t(lv->height));
    }
  }
  return h;
}

static std::vector<unsigned char> slurp(const char *path) {
  std::vector<unsigned char> d;
  FILE *f = fopen(path, "rb");
  if (!f) return d;
  unsigned char buf[65536];
  size_t n;
  while ((n = fread(buf, 1, sizeof(buf), f)) > 0) d.insert(d.end(), buf, buf + n);
  fclose(f);
  return d;
}

int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s file.exr...\n", argv[0]);
    return 2;
  }
  unsigned long long tot_bytes = 0, tot_calls = 0;
  double tot_ms = 0;
  for (int i = 1; i < argc; i++) {
    std::vector<unsigned char> data = slurp(argv[i]);
    const char *name = strrchr(argv[i], '/');
    name = name ? name + 1 : argv[i];
    g_calls = g_bytes = 0;
    double t0 = cpu_ms();
    int ret = TINYEXR_ERROR_INVALID_FILE;
    int w = 0, h = 0, ntiles = 0;
    unsigned long long hash = 0;
    EXRVersion ver;
    EXRHeader hdr;
    InitEXRHeader(&hdr);
    if (!data.empty() &&
        (ret = ParseEXRVersionFromMemory(&ver, data.data(), data.size())) == TINYEXR_SUCCESS &&
        (ret = ParseEXRHeaderFromMemory(&hdr, &ver, data.data(), data.size(), NULL)) == TINYEXR_SUCCESS) {
      EXRImage img;
      InitEXRImage(&img);
      ret = LoadEXRImageFromMemory(&img, &hdr, data.data(), data.size(), NULL);
      if (ret == TINYEXR_SUCCESS) {
        w = img.width;
        h = img.height;
        hash = hash_image(hdr, img, &ntiles);
        FreeEXRImage(&img);
      }
      FreeEXRHeader(&hdr);
    }
    double ms = cpu_ms() - t0;
    printf("%s ret=%d w=%d h=%d tiles=%d inflate_calls=%llu inflate_bytes=%llu cpu_ms=%.1f fnv=%016llx\n",
           name, ret, w, h, ntiles, g_calls, g_bytes, ms, hash);
    fflush(stdout);
    tot_bytes += g_bytes;
    tot_calls += g_calls;
    tot_ms += ms;
  }
  printf("TOTAL files=%d inflate_calls=%llu inflate_bytes=%llu cpu_ms=%.1f\n", argc - 1,
         tot_calls, tot_bytes, tot_ms);
  return 0;
}
