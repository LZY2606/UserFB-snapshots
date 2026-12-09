/* heap high-water mark for a whole process: preload it with
 *   macOS: DYLD_INSERT_LIBRARIES=libheappeak.dylib
 *   Linux: LD_PRELOAD=libheappeak.so
 * At exit prints "heap-peak-bytes <n>" to stderr (or appends to $HEAPPEAK_OUT).
 * A request counts toward the peak even when the allocator refuses it. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>

static size_t live, peak;
static void note(size_t live_before, size_t req) {
  size_t want = live_before + req;
  if (want < live_before) want = (size_t)-1;
  if (want > peak) peak = want;
}

#ifdef __APPLE__
#include <malloc/malloc.h>
static size_t usz(void* p) { return p ? malloc_size(p) : 0; }
static void* my_malloc(size_t n) { note(live, n); void* p = malloc(n); live += usz(p); return p; }
static void* my_calloc(size_t c, size_t n) {
  size_t t = (n && c > SIZE_MAX / n) ? SIZE_MAX : c * n;
  note(live, t); void* p = calloc(c, n); live += usz(p); return p; }
static void* my_realloc(void* q, size_t n) {
  size_t old = usz(q); note(live - old, n);
  void* p = realloc(q, n);
  if (p || n == 0) { live -= old; live += usz(p); }
  return p; }
static void my_free(void* p) { live -= usz(p); free(p); }
static int my_posix_memalign(void** r, size_t a, size_t n) {
  note(live, n); int e = posix_memalign(r, a, n); if (!e) live += usz(*r); return e; }
#define INTERPOSE(rep, orig) __attribute__((used)) static struct { const void* r; const void* o; } \
  _interpose_##orig __attribute__((section("__DATA,__interpose"))) = { (const void*)(rep), (const void*)(orig) };
INTERPOSE(my_malloc, malloc)
INTERPOSE(my_calloc, calloc)
INTERPOSE(my_realloc, realloc)
INTERPOSE(my_free, free)
INTERPOSE(my_posix_memalign, posix_memalign)
#else
#include <malloc.h>
extern void* __libc_malloc(size_t); extern void* __libc_calloc(size_t, size_t);
extern void* __libc_realloc(void*, size_t); extern void __libc_free(void*);
static size_t usz(void* p) { return p ? malloc_usable_size(p) : 0; }
void* malloc(size_t n) { note(live, n); void* p = __libc_malloc(n); live += usz(p); return p; }
void* calloc(size_t c, size_t n) {
  size_t t = (n && c > SIZE_MAX / n) ? SIZE_MAX : c * n;
  note(live, t); void* p = __libc_calloc(c, n); live += usz(p); return p; }
void* realloc(void* q, size_t n) {
  size_t old = usz(q); note(live - old, n);
  void* p = __libc_realloc(q, n);
  if (p || n == 0) { live -= old; live += usz(p); }
  return p; }
void free(void* p) { live -= usz(p); __libc_free(p); }
#endif

__attribute__((destructor)) static void report(void) {
  char buf[64]; int len = snprintf(buf, sizeof buf, "heap-peak-bytes %zu\n", peak);
  const char* out = getenv("HEAPPEAK_OUT");
  int fd = out ? open(out, O_WRONLY | O_CREAT | O_APPEND, 0644) : 2;
  if (fd >= 0) { (void)!write(fd, buf, len); if (out) close(fd); }
}
