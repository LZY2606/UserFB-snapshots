#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <string>
#include "TinyMPGDecoder.h"

using namespace tinympg;

static std::vector<uint8_t> readFile(const char* path) {
  FILE* f = fopen(path, "rb");
  if (!f) { perror(path); exit(2); }
  fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
  std::vector<uint8_t> d(n);
  if (fread(d.data(), 1, n, f) != (size_t)n) { fprintf(stderr, "short read\n"); exit(2); }
  fclose(f); return d;
}

struct Collected { std::vector<std::vector<uint8_t>> frames; int w=0,h=0; };

static void onFrame(TinyMPGDecoder<>& dec, void* ud) {
  Collected* c = (Collected*)ud;
  c->w = dec.width(); c->h = dec.height();
  size_t fb = (size_t)dec.width()*dec.height() + 2*(size_t)(dec.width()/2)*(dec.height()/2);
  std::vector<uint8_t> buf(fb);
  size_t got = dec.toYUV420(buf.data(), buf.size());
  if (got != fb) { fprintf(stderr, "toYUV420 wrote %zu expected %zu\n", got, fb); exit(3); }
  c->frames.push_back(std::move(buf));
}

static int compare(const std::vector<uint8_t>& got, const std::vector<uint8_t>& want, int* maxDiffOut, double* meanOut) {
  int mx = 0; long long sum = 0;
  for (size_t i=0;i<got.size();i++){ int d=abs((int)got[i]-(int)want[i]); if(d>mx)mx=d; sum+=d; }
  *maxDiffOut = mx; *meanOut = (double)sum/(double)got.size();
  return 0;
}

int main(int argc, char** argv) {
  if (argc < 3) { fprintf(stderr, "usage: %s stream.m2v ref.yuv [chunk]\n", argv[0]); return 2; }
  std::vector<uint8_t> stream = readFile(argv[1]);
  std::vector<uint8_t> ref = readFile(argv[2]);
  int chunkMode = argc > 3 ? atoi(argv[3]) : 0;  // 0=full, else chunk size pattern base

  TinyMPGDecoder<> dec;
  Collected col;
  dec.setCallback(onFrame, &col);

  TinyMPGDecoder<>::Status st;
  if (chunkMode == 0) {
    st = dec.write(stream.data(), stream.size(), true);
  } else {
    size_t i = 0; int pat = 0;
    int sizes[3] = {1,3,7};
    while (i < stream.size()) {
      size_t n = (chunkMode == 2) ? (size_t)1 : (size_t)sizes[pat % 3];
      pat++;
      if (n > stream.size()-i) n = stream.size()-i;
      bool last = (i + n == stream.size());
      st = dec.write(stream.data()+i, n, last);
      if (dec.hasError()) break;
      i += n;
    }
  }
  printf("status=%d frames=%zu size=%dx%d hasError=%d lastStatus=%d\n",
         (int)st, col.frames.size(), col.w, col.h, dec.hasError(), (int)dec.lastStatus());
  if (dec.hasError()) return 1;
  size_t frameBytes = col.frames.empty()?0:col.frames[0].size();
  size_t expectFrames = ref.size() / frameBytes;
  printf("ref bytes=%zu frameBytes=%zu refFrames=%zu\n", ref.size(), frameBytes, expectFrames);
  int bad = 0;
  for (size_t f=0; f<col.frames.size() && f<expectFrames; f++) {
    int mx; double mean;
    compare(col.frames[f], std::vector<uint8_t>(ref.data()+f*frameBytes, ref.data()+(f+1)*frameBytes), &mx, &mean);
    printf("frame %zu: maxDiff=%d meanDiff=%.4f %s\n", f, mx, mean, (mx<=4 && mean<=0.3)? "OK":"FAIL");
    if (mx > 4 || mean > 0.3) bad++;
  }
  if (col.frames.size() != expectFrames) { printf("FRAME COUNT MISMATCH\n"); bad++; }
  return bad ? 1 : 0;
}
