/* Trace every io callback read for the peek scenario. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "blosc2.h"
#include "blosc2/blosc2-stdio.h"

static long nreads;
static int64_t nbytes_read;

static int64_t tracing_read(void **ptr, int64_t size, int64_t nitems, int64_t position, void *stream) {
  int64_t want = size * nitems;
  int64_t r = blosc2_stdio_read(ptr, size, nitems, position, stream);
  int64_t got = r > 0 ? r * size : 0;
  nreads++;
  nbytes_read += got;
  fprintf(stderr, "READ #%ld pos=%lld want=%lld (size=%lld nitems=%lld) -> ret=%lld got=%lld  total=%lld\n",
          nreads, (long long)position, (long long)want, (long long)size, (long long)nitems,
          (long long)r, (long long)got, (long long)nbytes_read);
  return r;
}

int main(int argc, char **argv) {
  if (argc < 2) { fprintf(stderr, "usage: trace_peek <file> [mid]\n"); return 2; }
  const char *path = argv[1];
  int do_mid = argc > 2;

  blosc2_init();
  blosc2_io_cb io;
  memset(&io, 0, sizeof(io));
  io.id = BLOSC2_IO_REGISTERED;
  io.name = "counting";
  io.is_allocation_necessary = true;
  io.open = blosc2_stdio_open;
  io.close = blosc2_stdio_close;
  io.size = blosc2_stdio_size;
  io.write = blosc2_stdio_write;
  io.read = tracing_read;
  io.truncate = blosc2_stdio_truncate;
  io.destroy = blosc2_stdio_destroy;
  blosc2_register_io_cb(&io);
  blosc2_io udio = {.id = BLOSC2_IO_REGISTERED, .name = "counting", .params = NULL};

  struct stat st;
  stat(path, &st);
  fprintf(stderr, "file size = %lld\n", (long long)st.st_size);
  blosc2_schunk *schunk = blosc2_schunk_open_udio(path, &udio);
  if (schunk == NULL) { fprintf(stderr, "cannot open %s\n", path); return 1; }
  fprintf(stderr, "== opened: nchunks=%lld nbytes=%lld typesize=%d chunksize=%d\n",
          (long long)schunk->nchunks, (long long)schunk->nbytes, schunk->typesize, schunk->chunksize);

  int64_t nitems = schunk->nbytes / schunk->typesize;
  int32_t head[20], tail[20];
  int rc = blosc2_schunk_get_slice_buffer(schunk, 0, 20, head);
  fprintf(stderr, "== head slice rc=%d\n", rc);
  rc = blosc2_schunk_get_slice_buffer(schunk, nitems - 20, nitems, tail);
  fprintf(stderr, "== tail slice rc=%d\n", rc);
  if (do_mid) {
    int32_t mid[20];
    int64_t spots[4] = { nitems/4, nitems/2 - 10, nitems/2 + 10, 3*nitems/4 };
    for (int i = 0; i < 4; i++) {
      rc = blosc2_schunk_get_slice_buffer(schunk, spots[i], spots[i] + 20, mid);
      fprintf(stderr, "== mid slice at %lld rc=%d first=%d\n", (long long)spots[i], rc, mid[0]);
    }
  }
  uint8_t *unit;
  int32_t unit_len;
  rc = blosc2_vlmeta_get(schunk, "unit", &unit, &unit_len);
  fprintf(stderr, "== vlmeta rc=%d len=%d\n", rc, unit_len);
  if (rc >= 0) free(unit);
  blosc2_schunk_free(schunk);
  fprintf(stderr, "TOTAL read calls: %ld  bytes: %lld\n", nreads, (long long)nbytes_read);
  blosc2_destroy();
  return 0;
}
