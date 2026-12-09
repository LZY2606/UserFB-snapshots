/*
  frame_peek: how much of a frame file gets read to look at a few values, and how
  the reader copes with damaged frames.

    frame_peek make  <file> <nchunks> [noise]
                                        write a contiguous frame of small int32 chunks
                                        (counters, or pseudo-random values with noise)
    frame_peek peek  <file>             open it through a counting io backend, read the
                                        first and last 20 values and a vlmetalayer
    frame_peek smoke <file> <span>      rewrite each 4 bytes in the first <span> bytes and the
                                        last 128 bytes with edge values, then read every
                                        chunk (one child per case)
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include "blosc2.h"
#include "blosc2/blosc2-stdio.h"

static long nreads;
static int64_t nbytes_read;

static int64_t counting_read(void **ptr, int64_t size, int64_t nitems, int64_t position, void *stream) {
  nreads++;
  int64_t r = blosc2_stdio_read(ptr, size, nitems, position, stream);
  if (r > 0) nbytes_read += r * size;
  return r;
}

static int make(const char *path, int64_t nchunks, int noise) {
  blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;
  cparams.typesize = sizeof(int32_t);
  cparams.nthreads = 1;
  cparams.compcode = BLOSC_LZ4;
  blosc2_storage storage = {.contiguous = false, .cparams = &cparams};
  blosc2_schunk *schunk = blosc2_schunk_new(&storage);
  int32_t data[16];
  for (int64_t c = 0; c < nchunks; c++) {
    for (int i = 0; i < 16; i++) {
      uint32_t v = (uint32_t) (c * 16 + i);
      if (noise) { v *= 2654435761U; v ^= v >> 15; v *= 2246822519U; }
      data[i] = (int32_t) v;
    }
    if (blosc2_schunk_append_buffer(schunk, data, sizeof(data)) < 0) return 1;
  }
  blosc2_vlmeta_add(schunk, "unit", (uint8_t *) "kelvin", 6, NULL);
  blosc2_remove_urlpath(path);
  if (blosc2_schunk_to_file(schunk, path) < 0) return 1;
  blosc2_schunk_free(schunk);
  return 0;
}

static int peek(const char *path) {
  blosc2_io_cb io;
  memset(&io, 0, sizeof(io));
  io.id = BLOSC2_IO_REGISTERED;
  io.name = "counting";
  io.is_allocation_necessary = true;
  io.open = blosc2_stdio_open;
  io.close = blosc2_stdio_close;
  io.size = blosc2_stdio_size;
  io.write = blosc2_stdio_write;
  io.read = counting_read;
  io.truncate = blosc2_stdio_truncate;
  io.destroy = blosc2_stdio_destroy;
  blosc2_register_io_cb(&io);
  blosc2_io udio = {.id = BLOSC2_IO_REGISTERED, .name = "counting", .params = NULL};

  struct stat st;
  stat(path, &st);
  blosc2_schunk *schunk = blosc2_schunk_open_udio(path, &udio);
  if (schunk == NULL) {
    fprintf(stderr, "cannot open %s\n", path);
    return 1;
  }
  int64_t nitems = schunk->nbytes / schunk->typesize;
  int32_t head[20], tail[20];
  if (blosc2_schunk_get_slice_buffer(schunk, 0, 20, head) < 0 ||
      blosc2_schunk_get_slice_buffer(schunk, nitems - 20, nitems, tail) < 0) {
    fprintf(stderr, "cannot read values\n");
    return 1;
  }
  uint8_t *unit;
  int32_t unit_len;
  int rc = blosc2_vlmeta_get(schunk, "unit", &unit, &unit_len);
  printf("chunks: %lld  items: %lld  file: %lld bytes\n", (long long) schunk->nchunks, (long long) nitems,
         (long long) st.st_size);
  printf("head: %d %d %d ... tail: ... %d %d  unit: %.*s\n", head[0], head[1], head[2], tail[18], tail[19],
         rc < 0 ? 1 : unit_len, rc < 0 ? "?" : (char *) unit);
  printf("read calls: %ld  bytes read: %lld\n", nreads, (long long) nbytes_read);
  if (rc >= 0) free(unit);
  blosc2_schunk_free(schunk);
  return 0;
}

static int read_all(const char *path) {
  blosc2_schunk *schunk = blosc2_schunk_open(path);
  if (schunk == NULL) return 0;
  int32_t chunksize = schunk->chunksize;
  if (chunksize <= 0 || chunksize > (1 << 24)) { blosc2_schunk_free(schunk); return 0; }
  uint8_t *buf = malloc((size_t) chunksize);
  int64_t per_chunk = schunk->typesize > 0 ? chunksize / schunk->typesize : 0;
  for (int64_t c = 0; c < schunk->nchunks; c++) {
    blosc2_schunk_decompress_chunk(schunk, c, buf, chunksize);
    if (per_chunk >= 4 && schunk->typesize <= 64) {
      blosc2_schunk_get_slice_buffer(schunk, c * per_chunk + 1, c * per_chunk + 4, buf);
    }
  }
  free(buf);
  blosc2_schunk_free(schunk);
  return 0;
}

static int smoke(const char *path, long span) {
  FILE *f = fopen(path, "rb");
  if (f == NULL) return 1;
  fseek(f, 0, SEEK_END);
  long len = ftell(f);
  fseek(f, 0, SEEK_SET);
  uint8_t *orig = malloc((size_t) len);
  if (fread(orig, 1, (size_t) len, f) != (size_t) len) return 1;
  fclose(f);
  static const int32_t edge[] = {0, 1, -1, 32, 0x7fffffff, (int32_t) 0x80000000, 4096, 0x10000000};
  char tmp[4096];
  snprintf(tmp, sizeof(tmp), "%s.smoke", path);
  int bad = 0, ncases = 0;
  for (long k = 0; k < span + 128; k++) {
    long pos = k < span ? k : len - 4 - (k - span);
    if (pos < 0 || pos + 4 > len) continue;
    for (int e = 0; e < 8; e++) {
      int32_t v = edge[e];
      int i = ncases++;
      memcpy(orig + pos, &v, 4);
      f = fopen(tmp, "wb");
      fwrite(orig, 1, (size_t) len, f);
      fclose(f);
      fflush(stdout);
      pid_t pid = fork();
      if (pid == 0) {
        alarm(10);
        read_all(tmp);
        _exit(0);
      }
      int status;
      waitpid(pid, &status, 0);
      if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        printf("case %d (offset %ld <- %d): child died (status 0x%x)\n", i, pos, v, status);
        bad++;
      }
      f = fopen(path, "rb");
      if (fread(orig, 1, (size_t) len, f) != (size_t) len) return 1;
      fclose(f);
    }
  }
  printf("%d cases, %d bad\n", ncases, bad);
  remove(tmp);
  free(orig);
  return 0;
}

int main(int argc, char **argv) {
  if (argc < 3) {
    fprintf(stderr, "usage: %s make <file> <nchunks> [noise] | peek <file> | smoke <file> <span>\n", argv[0]);
    return 2;
  }
  blosc2_init();
  int rc = 2;
  if (strcmp(argv[1], "make") == 0 && argc > 3) rc = make(argv[2], atoll(argv[3]), argc > 4 && strcmp(argv[4], "noise") == 0);
  else if (strcmp(argv[1], "peek") == 0) rc = peek(argv[2]);
  else if (strcmp(argv[1], "smoke") == 0 && argc > 3) rc = smoke(argv[2], atol(argv[3]));
  blosc2_destroy();
  return rc;
}
