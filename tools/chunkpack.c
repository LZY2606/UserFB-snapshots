/*
 * chunkpack - compress a file the way our log shipper does: the input stream
 * hands the compressor at most N bytes per read, so every record batch becomes
 * its own LZSA frame block, cut at the last line break inside the read (matches may
 * still reach back into the previous block).
 *
 * usage: chunkpack [-f1|-f2] [-c <bytes per read>] <input> <output.lzsa>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lib.h"

typedef struct { FILE *f; size_t chunk; } chunk_in_t;

static size_t chunk_read(lzsa_stream_t *s, void *ptr, size_t size) {
   chunk_in_t *c = (chunk_in_t *)s->obj;
   size_t got, k;
   if (size > c->chunk) size = c->chunk;
   got = fread(ptr, 1, size, c->f);
   /* the shipper flushes on record (line) boundaries: hand back whole lines when there are any */
   if (got == size) {
      for (k = got; k > 0 && ((unsigned char *)ptr)[k - 1] != '\n'; k--)
         ;
      if (k > 0 && k < got) {
         fseek(c->f, -(long)(got - k), SEEK_CUR);
         got = k;
      }
   }
   return got;
}
static size_t chunk_write(lzsa_stream_t *s, void *ptr, size_t size) { (void)s; (void)ptr; (void)size; return 0; }
static int chunk_eof(lzsa_stream_t *s) {
   chunk_in_t *c = (chunk_in_t *)s->obj;
   int ch = fgetc(c->f);
   if (ch == EOF) return 1;
   ungetc(ch, c->f);
   return 0;
}
static void chunk_close(lzsa_stream_t *s) { chunk_in_t *c = (chunk_in_t *)s->obj; fclose(c->f); }

int main(int argc, char **argv) {
   int version = 2, i;
   size_t chunk = 512;
   const char *in = NULL, *out = NULL;

   for (i = 1; i < argc; i++) {
      if (!strcmp(argv[i], "-f1")) version = 1;
      else if (!strcmp(argv[i], "-f2")) version = 2;
      else if (!strcmp(argv[i], "-c") && i + 1 < argc) chunk = (size_t)strtoul(argv[++i], NULL, 10);
      else if (!in) in = argv[i];
      else if (!out) out = argv[i];
   }
   if (!in || !out || chunk == 0 || chunk > 65536) {
      fprintf(stderr, "usage: chunkpack [-f1|-f2] [-c <bytes per read, 1-65536>] <input> <output.lzsa>\n");
      return 100;
   }

   chunk_in_t c;
   c.f = fopen(in, "rb");
   c.chunk = chunk;
   if (!c.f) { fprintf(stderr, "error opening '%s'\n", in); return 100; }

   lzsa_stream_t inStream = { &c, chunk_read, chunk_write, chunk_eof, chunk_close };
   lzsa_stream_t outStream;
   if (lzsa_filestream_open(&outStream, out, "wb") < 0) {
      fprintf(stderr, "error opening '%s'\n", out);
      fclose(c.f);
      return 100;
   }

   long long nOriginal = 0, nCompressed = 0;
   int nCommands = 0, nSafeDist = 0;
   lzsa_status_t st = lzsa_compress_stream(&inStream, &outStream, NULL, 0, LZSA_FLAG_FAVOR_RATIO, 0, version, NULL, &nOriginal, &nCompressed, &nCommands, &nSafeDist, NULL);
   outStream.close(&outStream);
   inStream.close(&inStream);
   if (st != LZSA_OK) {
      fprintf(stderr, "compression error %d\n", (int)st);
      return 100;
   }
   fprintf(stdout, "%s: %lld -> %lld bytes, %zu-byte reads, LZSA%d\n", out, nOriginal, nCompressed, chunk, version);
   return 0;
}
