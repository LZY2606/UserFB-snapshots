/*
pngheap: decode PNG files with lodepng and report heap usage of each decode.

Build (see the Makefile target `heapcheck`): lodepng.cpp is compiled with
-DLODEPNG_NO_COMPILE_ALLOCATORS and the allocator functions below are linked in,
so every lodepng_malloc / lodepng_realloc / lodepng_free goes through a counter.

Accounting rules:
  - calls: number of lodepng_malloc + lodepng_realloc calls during one decode
  - peak : highest number of live bytes during one decode; a realloc that grows a
           block counts the old and the new block together at that moment, a
           realloc that shrinks does not.

Output, one line per file:
  <file> err=<code> w=<w> h=<h> peak=<bytes> calls=<n> in=<file bytes>
The decode uses the PNG's own color type (no color conversion).
*/
#include "../lodepng.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static size_t g_cur = 0, g_peak = 0, g_calls = 0;
static const size_t HDR = 16;
static const size_t MAGIC = 0x5ead5eedu;

static void bump(size_t v) { if(v > g_peak) g_peak = v; }

void* lodepng_malloc(size_t size) {
  unsigned char* p;
  g_calls++;
  if(size > ((size_t)1 << 31)) return 0;
  p = (unsigned char*)malloc(size + HDR);
  if(!p) return 0;
  ((size_t*)p)[0] = size;
  ((size_t*)p)[1] = MAGIC;
  g_cur += size;
  bump(g_cur);
  return p + HDR;
}

void* lodepng_realloc(void* ptr, size_t new_size) {
  unsigned char* base;
  size_t old;
  if(!ptr) return lodepng_malloc(new_size);
  g_calls++;
  if(new_size > ((size_t)1 << 31)) return 0;
  base = (unsigned char*)ptr - HDR;
  if(((size_t*)base)[1] != MAGIC) { fprintf(stderr, "pngheap: foreign pointer in realloc\n"); abort(); }
  old = ((size_t*)base)[0];
  if(new_size > old) bump(g_cur + new_size);
  base = (unsigned char*)realloc(base, new_size + HDR);
  if(!base) return 0;
  ((size_t*)base)[0] = new_size;
  g_cur = g_cur - old + new_size;
  bump(g_cur);
  return base + HDR;
}

void lodepng_free(void* ptr) {
  unsigned char* base;
  if(!ptr) return;
  base = (unsigned char*)ptr - HDR;
  if(((size_t*)base)[1] != MAGIC) { fprintf(stderr, "pngheap: foreign pointer in free\n"); abort(); }
  g_cur -= ((size_t*)base)[0];
  ((size_t*)base)[1] = 0;
  free(base);
}

static unsigned char* readfile(const char* path, size_t* size) {
  FILE* f = fopen(path, "rb");
  unsigned char* buf;
  long n;
  if(!f) return 0;
  fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
  buf = (unsigned char*)malloc(n > 0 ? (size_t)n : 1);
  if(n > 0 && fread(buf, 1, (size_t)n, f) != (size_t)n) { free(buf); fclose(f); return 0; }
  fclose(f);
  *size = (size_t)n;
  return buf;
}

int main(int argc, char** argv) {
  int i;
  size_t total_peak = 0, total_calls = 0;
  for(i = 1; i < argc; i++) {
    size_t insize = 0;
    unsigned char* in = readfile(argv[i], &insize);
    unsigned char* out = 0;
    unsigned w = 0, h = 0, err;
    LodePNGState state;
    if(!in) { printf("%s unreadable\n", argv[i]); continue; }
    lodepng_state_init(&state);
    state.decoder.color_convert = 0;
    g_peak = g_cur; g_calls = 0;
    err = lodepng_decode(&out, &w, &h, &state, in, insize);
    printf("%s err=%u w=%u h=%u peak=%lu calls=%lu in=%lu\n", argv[i], err, w, h,
           (unsigned long)g_peak, (unsigned long)g_calls, (unsigned long)insize);
    total_peak += g_peak; total_calls += g_calls;
    lodepng_free(out);
    lodepng_state_cleanup(&state);
    free(in);
  }
  printf("TOTAL peak_sum=%lu calls=%lu\n", (unsigned long)total_peak, (unsigned long)total_calls);
  return 0;
}
