/* Verify the paged offset-index reader through the memory-mapped I/O backend
   (is_allocation_necessary=false), with a counting wrapper around the mmap
   read callback.  Checks head/tail/middle values against the counter frame
   produced by tools/frame-peek `make` (item k holds value k). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "blosc2.h"
#include "blosc2/blosc2-stdio.h"

static long nreads;
static int64_t nbytes_read;

static int64_t mmap_counting_read(void **ptr, int64_t size, int64_t nitems,
                                   int64_t position, void *stream) {
  nreads++;
  int64_t r = blosc2_stdio_mmap_read(ptr, size, nitems, position, stream);
  if (r > 0) nbytes_read += r * size;
  return r;
}

static int check_slice(blosc2_schunk *s, int64_t start, int64_t stop, int32_t *buf) {
  int rc = blosc2_schunk_get_slice_buffer(s, start, stop, buf);
  if (rc < 0) { fprintf(stderr, "slice [%lld,%lld) failed rc=%d\n", (long long)start, (long long)stop, rc); return 1; }
  for (int64_t i = start; i < stop; i++) {
    if (buf[i - start] != (int32_t) i) {
      fprintf(stderr, "bad value at item %lld: got %d want %lld\n",
              (long long) i, buf[i - start], (long long) i);
      return 1;
    }
  }
  return 0;
}

int main(int argc, char **argv) {
  if (argc < 2) { fprintf(stderr, "usage: mmap_peek <file>\n"); return 2; }
  const char *path = argv[1];
  blosc2_init();

  blosc2_stdio_mmap mmap_file = BLOSC2_STDIO_MMAP_DEFAULTS;
  mmap_file.mode = "r";

  blosc2_io_cb io;
  memset(&io, 0, sizeof(io));
  io.id = BLOSC2_IO_REGISTERED;
  io.name = "mmap-count";
  io.is_allocation_necessary = false;
  io.open = blosc2_stdio_mmap_open;
  io.close = blosc2_stdio_mmap_close;
  io.size = blosc2_stdio_mmap_size;
  io.write = blosc2_stdio_mmap_write;
  io.read = mmap_counting_read;
  io.truncate = blosc2_stdio_mmap_truncate;
  io.destroy = blosc2_stdio_mmap_destroy;
  if (blosc2_register_io_cb(&io) != 0) { fprintf(stderr, "register failed\n"); return 1; }
  blosc2_io udio = {.id = BLOSC2_IO_REGISTERED, .name = "mmap-count", .params = &mmap_file};

  blosc2_schunk *s = blosc2_schunk_open_udio(path, &udio);
  if (s == NULL) { fprintf(stderr, "open failed\n"); return 1; }
  int64_t nitems = s->nbytes / s->typesize;
  fprintf(stderr, "opened via mmap: nchunks=%lld nitems=%lld\n",
          (long long) s->nchunks, (long long) nitems);

  int32_t buf[64];
  int bad = 0;
  bad |= check_slice(s, 0, 20, buf);
  bad |= check_slice(s, nitems - 20, nitems, buf);
  int64_t spots[4] = {nitems / 4, nitems / 2 - 10, nitems / 2 + 10, 3 * nitems / 4};
  for (int i = 0; i < 4; i++) bad |= check_slice(s, spots[i], spots[i] + 20, buf);

  uint8_t *unit = NULL;
  int32_t unit_len = 0;
  int rc = blosc2_vlmeta_get(s, "unit", &unit, &unit_len);
  if (rc < 0 || unit_len != 6 || memcmp(unit, "kelvin", 6) != 0) {
    fprintf(stderr, "vlmeta bad rc=%d len=%d\n", rc, unit_len);
    bad = 1;
  }
  if (rc >= 0) free(unit);

  blosc2_schunk_free(s);
  blosc2_destroy();
  printf("mmap peek: reads=%ld bytes=%lld correctness=%s\n", nreads,
         (long long) nbytes_read, bad ? "FAIL" : "OK");
  return bad;
}
