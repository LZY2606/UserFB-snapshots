// svbts: chunked archive of signed 32-bit sensor samples.
//
// Each flush coming from a gateway becomes one chunk. A chunk stores its
// samples as zigzag-encoded deltas (relative to the chunk's first sample)
// packed with StreamVByte, so every chunk can be decoded on its own.
//
// Archive layout (all integers little endian):
//   "SVTS" | u32 version (1) | u32 chunk count
//   per chunk: u32 sample count | i32 base | u32 payload bytes | payload
//
// Flush log layout (input of `pack`): repeated  u32 n | n x i32
//
// usage:
//   svbts pack <flushlog> <archive>
//   svbts scan <archive>              prints: samples sum min max
//   svbts dump <archive> <out.i32>    writes every sample as i32
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "streamvbyte.h"
#include "streamvbyte_zigzag.h"

#define SVTS_VERSION 1u
#define SVTS_MAX_CHUNK (1u << 24)

static void die(const char *msg, const char *arg) {
  fprintf(stderr, "svbts: %s%s%s\n", msg, arg ? ": " : "", arg ? arg : "");
  exit(1);
}

static uint32_t rd_u32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

static void wr_u32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
  p[2] = (uint8_t)(v >> 16);
  p[3] = (uint8_t)(v >> 24);
}

static uint8_t *read_file(const char *path, size_t *len) {
  FILE *f = fopen(path, "rb");
  if (!f)
    die("cannot open", path);
  if (fseek(f, 0, SEEK_END) != 0)
    die("cannot seek", path);
  long sz = ftell(f);
  if (sz < 0)
    die("cannot size", path);
  rewind(f);
  uint8_t *buf = malloc(sz > 0 ? (size_t)sz : 1);
  if (!buf)
    die("out of memory", NULL);
  if (sz > 0 && fread(buf, 1, (size_t)sz, f) != (size_t)sz)
    die("short read", path);
  fclose(f);
  *len = (size_t)sz;
  return buf;
}

/* ---------------------------------------------------------------- pack */

static int cmd_pack(const char *logpath, const char *outpath) {
  size_t len;
  uint8_t *log = read_file(logpath, &len);
  FILE *out = fopen(outpath, "wb");
  if (!out)
    die("cannot create", outpath);

  uint8_t hdr[12];
  memcpy(hdr, "SVTS", 4);
  wr_u32(hdr + 4, SVTS_VERSION);
  wr_u32(hdr + 8, 0);
  fwrite(hdr, 1, sizeof hdr, out);

  uint32_t chunks = 0;
  size_t pos = 0;
  while (pos < len) {
    if (len - pos < 4)
      die("truncated flush log", logpath);
    uint32_t n = rd_u32(log + pos);
    pos += 4;
    if (n > SVTS_MAX_CHUNK || (size_t)n * 4 > len - pos)
      die("bad flush record", logpath);
    int32_t *vals = malloc((size_t)n * 4 + 4);
    uint32_t *zz = malloc((size_t)n * 4 + 4);
    uint8_t *payload = malloc(streamvbyte_max_compressedbytes(n));
    if (!vals || !zz || !payload)
      die("out of memory", NULL);
    for (uint32_t i = 0; i < n; i++)
      vals[i] = (int32_t)rd_u32(log + pos + 4 * (size_t)i);
    pos += (size_t)n * 4;

    int32_t base = n ? vals[0] : 0;
    zigzag_delta_encode(vals, zz, n, base);
    size_t nbytes = streamvbyte_encode(zz, n, payload);

    uint8_t ch[12];
    wr_u32(ch, n);
    wr_u32(ch + 4, (uint32_t)base);
    wr_u32(ch + 8, (uint32_t)nbytes);
    fwrite(ch, 1, sizeof ch, out);
    fwrite(payload, 1, nbytes, out);
    chunks++;
    free(vals);
    free(zz);
    free(payload);
  }
  wr_u32(hdr + 8, chunks);
  if (fseek(out, 8, SEEK_SET) != 0)
    die("cannot seek", outpath);
  fwrite(hdr + 8, 1, 4, out);
  if (fclose(out) != 0)
    die("write failed", outpath);
  free(log);
  return 0;
}

/* ---------------------------------------------------------------- read */

typedef void (*chunk_fn)(const int32_t *vals, uint32_t n, void *ctx);

// Walks every chunk of an archive held in memory and hands the decoded
// samples to fn. Returns 0 on success, -1 on a malformed archive.
static int for_each_chunk(const uint8_t *buf, size_t len, chunk_fn fn,
                          void *ctx) {
  if (len < 12 || memcmp(buf, "SVTS", 4) != 0)
    return -1;
  if (rd_u32(buf + 4) != SVTS_VERSION)
    return -1;
  uint32_t chunks = rd_u32(buf + 8);
  size_t pos = 12;
  for (uint32_t c = 0; c < chunks; c++) {
    if (len - pos < 12)
      return -1;
    uint32_t n = rd_u32(buf + pos);
    int32_t base = (int32_t)rd_u32(buf + pos + 4);
    uint32_t nbytes = rd_u32(buf + pos + 8);
    pos += 12;
    if (n > SVTS_MAX_CHUNK || nbytes > len - pos)
      return -1;
    const uint8_t *payload = buf + pos;
    if (!streamvbyte_validate_stream(payload, nbytes, n))
      return -1;

    uint32_t *zz = malloc((size_t)n * 4 + 4);
    int32_t *vals = malloc((size_t)n * 4 + 4);
    if (!zz || !vals)
      die("out of memory", NULL);
    size_t used = streamvbyte_decode_unpadded(payload, zz, n);
    if (used != nbytes) {
      free(zz);
      free(vals);
      return -1;
    }
    zigzag_delta_decode(zz, vals, n, base);
    fn(vals, n, ctx);
    free(zz);
    free(vals);
    pos += nbytes;
  }
  return pos == len ? 0 : -1;
}

struct scan_ctx {
  uint64_t samples;
  int64_t sum;
  int32_t min, max;
};

static void scan_chunk(const int32_t *vals, uint32_t n, void *p) {
  struct scan_ctx *s = p;
  int64_t sum = 0;
  int32_t mn = s->min, mx = s->max;
  for (uint32_t i = 0; i < n; i++) {
    sum += vals[i];
    mn = vals[i] < mn ? vals[i] : mn;
    mx = vals[i] > mx ? vals[i] : mx;
  }
  s->samples += n;
  s->sum += sum;
  s->min = mn;
  s->max = mx;
}

static int cmd_scan(const char *path) {
  size_t len;
  uint8_t *buf = read_file(path, &len);
  struct scan_ctx s = {0, 0, INT32_MAX, INT32_MIN};
  if (for_each_chunk(buf, len, scan_chunk, &s) != 0)
    die("corrupt archive", path);
  if (s.samples == 0)
    printf("0 0 - -\n");
  else
    printf("%llu %lld %d %d\n", (unsigned long long)s.samples,
           (long long)s.sum, s.min, s.max);
  free(buf);
  return 0;
}

struct dump_ctx {
  FILE *out;
};

static void dump_chunk(const int32_t *vals, uint32_t n, void *p) {
  struct dump_ctx *d = p;
  uint8_t tmp[4096];
  uint32_t i = 0;
  while (i < n) {
    uint32_t k = 0;
    for (; i < n && k + 4 <= sizeof tmp; i++, k += 4)
      wr_u32(tmp + k, (uint32_t)vals[i]);
    fwrite(tmp, 1, k, d->out);
  }
}

static int cmd_dump(const char *path, const char *outpath) {
  size_t len;
  uint8_t *buf = read_file(path, &len);
  struct dump_ctx d;
  d.out = fopen(outpath, "wb");
  if (!d.out)
    die("cannot create", outpath);
  if (for_each_chunk(buf, len, dump_chunk, &d) != 0) {
    fclose(d.out);
    remove(outpath);
    die("corrupt archive", path);
  }
  if (fclose(d.out) != 0)
    die("write failed", outpath);
  free(buf);
  return 0;
}

int main(int argc, char **argv) {
  if (argc == 4 && strcmp(argv[1], "pack") == 0)
    return cmd_pack(argv[2], argv[3]);
  if (argc == 3 && strcmp(argv[1], "scan") == 0)
    return cmd_scan(argv[2]);
  if (argc == 4 && strcmp(argv[1], "dump") == 0)
    return cmd_dump(argv[2], argv[3]);
  fprintf(stderr, "usage: svbts pack <flushlog> <archive>\n"
                  "       svbts scan <archive>\n"
                  "       svbts dump <archive> <out.i32>\n");
  return 2;
}
