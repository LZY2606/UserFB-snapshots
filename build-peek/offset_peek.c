/* Open big.b2frame embedded after a garbage prefix inside another file, at a
   non-zero offset, through a counting registered I/O callback, and peek. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "blosc2.h"
#include "blosc2/blosc2-stdio.h"

static long nreads;
static int64_t nbytes_read;

static int64_t counting_read(void **ptr, int64_t size, int64_t nitems,
                            int64_t position, void *stream) {
  nreads++;
  int64_t r = blosc2_stdio_read(ptr, size, nitems, position, stream);
  if (r > 0) nbytes_read += r * size;
  return r;
}

int main(int argc, char **argv) {
  if (argc < 3) { fprintf(stderr, "usage: offset_peek <frame> <prefix_bytes>\n"); return 2; }
  const char *frame_path = argv[1];
  int64_t prefix = atoll(argv[2]);
  const char *embed = "embed.bin";

  FILE *fin = fopen(frame_path, "rb");
  if (!fin) { perror("open frame"); return 1; }
  struct stat st;
  stat(frame_path, &st);
  FILE *fout = fopen(embed, "wb");
  if (!fout) { perror("open embed"); return 1; }
  /* garbage prefix */
  unsigned char junk[4096];
  for (size_t i = 0; i < sizeof(junk); i++) junk[i] = (unsigned char) (i * 31 + 7);
  int64_t left = prefix;
  while (left > 0) {
    size_t chunk = left > (int64_t) sizeof(junk) ? sizeof(junk) : (size_t) left;
    fwrite(junk, 1, chunk, fout);
    left -= (int64_t) chunk;
  }
  unsigned char buf[65536];
  size_t n;
  while ((n = fread(buf, 1, sizeof(buf), fin)) > 0) fwrite(buf, 1, n, fout);
  fclose(fin);
  fclose(fout);

  blosc2_init();
  blosc2_io_cb io;
  memset(&io, 0, sizeof(io));
  io.id = BLOSC2_IO_REGISTERED;
  io.name = "counting-offset";
  io.is_allocation_necessary = true;
  io.open = blosc2_stdio_open;
  io.close = blosc2_stdio_close;
  io.size = blosc2_stdio_size;
  io.write = blosc2_stdio_write;
  io.read = counting_read;
  io.truncate = blosc2_stdio_truncate;
  io.destroy = blosc2_stdio_destroy;
  if (blosc2_register_io_cb(&io) != 0) { fprintf(stderr, "register failed\n"); return 1; }
  blosc2_io udio = {.id = BLOSC2_IO_REGISTERED, .name = "counting-offset", .params = NULL};

  blosc2_schunk *s = blosc2_schunk_open_offset_udio(embed, prefix, &udio);
  if (!s) { fprintf(stderr, "embedded open failed\n"); return 1; }
  int64_t nitems = s->nbytes / s->typesize;
  int32_t head[20], tail[20];
  int rc1 = blosc2_schunk_get_slice_buffer(s, 0, 20, head);
  int rc2 = blosc2_schunk_get_slice_buffer(s, nitems - 20, nitems, tail);
  uint8_t *unit = NULL; int32_t ulen = 0;
  int rc3 = blosc2_vlmeta_get(s, "unit", &unit, &ulen);
  int ok = (rc1 == 0 && rc2 == 0 && head[0] == 0 && head[19] == 19 &&
            tail[18] == (int32_t)(nitems - 2) && tail[19] == (int32_t)(nitems - 1) &&
            rc3 >= 0 && ulen == 6 && memcmp(unit, "kelvin", 6) == 0);
  printf("offset=%lld nchunks=%lld rc=%d/%d/%d head0=%d tail19=%d unit=%.*s\n",
         (long long) prefix, (long long) s->nchunks, rc1, rc2, rc3,
         head[0], tail[19], ulen, rc3 >= 0 ? (char *) unit : "?");
  printf("offset peek: reads=%ld bytes=%lld correctness=%s\n", nreads,
         (long long) nbytes_read, ok ? "OK" : "FAIL");
  if (rc3 >= 0) free(unit);
  blosc2_schunk_free(s);
  blosc2_destroy();
  remove(embed);
  return ok ? 0 : 1;
}
