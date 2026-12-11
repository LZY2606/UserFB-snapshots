/* Encode one large indexed frame through the cgif API and report memory use.
   usage: bigframe_demo <photo|noise|interlaced> [width height] [out.gif] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/resource.h>
#include "cgif.h"

static uint32_t rs = 77;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }

int main(int argc, char** argv) {
  const char* kind = argc > 1 ? argv[1] : "photo";
  int w = argc > 3 ? atoi(argv[2]) : 4000, h = argc > 3 ? atoi(argv[3]) : 3000;
  const char* path = argc > 4 ? argv[4] : "bigframe_demo.gif";
  int il = !strcmp(kind, "interlaced");
  int c = il ? 64 : 256;
  uint8_t pal[256 * 3];
  for(int i = 0; i < 768; ++i) pal[i] = (uint8_t)(i * 97 + 13);
  uint8_t* img = malloc((size_t)w * h);
  if(!img) return 1;
  for(int y = 0; y < h; ++y) for(int x = 0; x < w; ++x) {
    uint8_t v;
    if(!strcmp(kind, "noise")) v = rnd() % c;
    else if(il) v = (uint8_t)((((x / 12) ^ (y / 9)) + (((rnd() & 15) == 0) ? (rnd() & 7) : 0)) % c);
    else v = (uint8_t)((x * 3 / 16 + y * 5 / 32 + (((rnd() & 15) == 0) ? (rnd() & 3) : 0)) & 255);
    img[(size_t)y * w + x] = v;
  }
  struct rusage ru0, ru1;
  getrusage(RUSAGE_SELF, &ru0);
  CGIF_Config gc; memset(&gc, 0, sizeof gc);
  gc.path = path; gc.width = w; gc.height = h; gc.pGlobalPalette = pal; gc.numGlobalPaletteEntries = c;
  CGIF* g = cgif_newgif(&gc);
  if(!g) return 1;
  CGIF_FrameConfig fc; memset(&fc, 0, sizeof fc);
  fc.pImageData = img; fc.attrFlags = il ? CGIF_FRAME_ATTR_INTERLACED : 0;
  int r1 = cgif_addframe(g, &fc);
  int r2 = cgif_close(g);
  getrusage(RUSAGE_SELF, &ru1);
#ifdef __APPLE__
  double rssMiB = ru1.ru_maxrss / 1048576.0; /* bytes on macOS */
#else
  double rssMiB = ru1.ru_maxrss / 1024.0;    /* KiB on Linux */
#endif
  double imgMiB = (double)w * h / 1048576.0;
  double cpu = (ru1.ru_utime.tv_sec - ru0.ru_utime.tv_sec) + (ru1.ru_utime.tv_usec - ru0.ru_utime.tv_usec) / 1e6
             + (ru1.ru_stime.tv_sec - ru0.ru_stime.tv_sec) + (ru1.ru_stime.tv_usec - ru0.ru_stime.tv_usec) / 1e6;
  printf("%-10s %dx%d  rc=%d/%d  image=%.1f MiB  process max RSS=%.1f MiB (%.1fx image)  encode cpu=%.3fs\n",
         kind, w, h, r1, r2, imgMiB, rssMiB, rssMiB / imgMiB, cpu);
  free(img);
  return (r1 || r2) ? 1 : 0;
}
