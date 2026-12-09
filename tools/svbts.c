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

// The statistical scan below decodes the stream in place and folds each sample
// into the running summary without materialising an output array. The vector
// decoder looks at up to 16 bytes at a time, so the archive buffer carries
// STREAMVBYTE_PADDING readable bytes past the last payload byte.
#if defined(__aarch64__) &&                                                      \
    (!defined(__BYTE_ORDER__) || (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)) && \
    defined(__ARM_NEON) && !defined(SVBTS_SCALAR_ONLY)
#define SVBTS_NEON 1
#include <arm_neon.h>
#endif

#define SVTS_VERSION 1u
#define SVTS_MAX_CHUNK (1u << 24)
#define SVBTS_SCAN_SLACK STREAMVBYTE_PADDING

// Bytes of data described by one StreamVByte control byte. Two bits per
// value, each value taking 1 + code bytes. Equivalent to lengthTable[key] but
// keeps the scan independent of the library's private tables.
static inline uint32_t length_of_key(uint8_t key) {
  return 4 + (key & 3) + ((key >> 2) & 3) + ((key >> 4) & 3) + (key >> 6);
}

// Data bytes described by 32 bits of keys (16 samples, four control bytes).
// Sums the 2-bit widths of all sixteen values plus the 16 minimum bytes.
static inline uint32_t length_of_4keys(uint32_t word) {
  // Sum four 2-bit fields per nibble: at most 4*3 = 12, still fits a nibble.
  uint32_t s = (word & 0x33333333u) + ((word >> 2) & 0x33333333u);
  s = (s & 0x0F0F0F0Fu) + ((s >> 4) & 0x0F0F0F0Fu);
  // Each byte now holds the sum of its eight fields (<= 24).
  s = (s & 0x00FF00FFu) + ((s >> 8) & 0x00FF00FFu);
  s = (s & 0x0000FFFFu) + (s >> 16);
  return 16 + s;
}

// Number of data bytes a chunk with n values, packed into keylen keys, must
// hold. The final key describes only the n % 4 trailing values, so its unused
// slots are masked out. This is the same test streamvbyte_validate_stream
// performs, done while decoding so no second pass over the keys is needed.
static uint64_t stream_data_bytes(const uint8_t *keys, uint32_t n) {
  uint64_t used = (n + 3) / 4;   // control bytes themselves
  uint32_t full = n / 4;
  uint32_t k = 0;
  for (; k + 4 <= full; k += 4) {
    uint32_t word;
    memcpy(&word, keys + k, 4);
    used += length_of_4keys(word);
  }
  for (; k < full; k++)
    used += length_of_key(keys[k]);
  uint32_t rem = n % 4;
  if (rem) {
    uint8_t key = keys[full] & (uint8_t)((1u << (2 * rem)) - 1u);
    // The masked slots read as width 1; drop the bytes they would add.
    used += length_of_key(key) - (4 - rem);
  }
  return used;
}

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

// Reads a whole file into memory. The buffer is padded with SVBTS_SCAN_SLACK
// readable zero bytes so `scan` can use 16-byte vector loads right up to the
// last payload byte; the padding is never interpreted as archive data.
static uint8_t *read_file(const char *path, size_t *len, size_t slack) {
  FILE *f = fopen(path, "rb");
  if (!f)
    die("cannot open", path);
  if (fseek(f, 0, SEEK_END) != 0)
    die("cannot seek", path);
  long sz = ftell(f);
  if (sz < 0)
    die("cannot size", path);
  rewind(f);
  if ((size_t)sz > SIZE_MAX - slack)
    die("file too large", path);
  size_t cap = (size_t)sz + slack;
  uint8_t *buf = malloc(cap ? cap : 1);
  if (!buf)
    die("out of memory", NULL);
  if (sz > 0 && fread(buf, 1, (size_t)sz, f) != (size_t)sz)
    die("short read", path);
  fclose(f);
  memset(buf + (size_t)sz, 0, slack);
  *len = (size_t)sz;
  return buf;
}

/* ---------------------------------------------------------------- pack */

static int cmd_pack(const char *logpath, const char *outpath) {
  size_t len;
  uint8_t *log = read_file(logpath, &len, 0);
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

/* ---------------------------------------------------------------- scan */

// Statistical summary of a whole archive: sample count, sum, min and max.
struct scan_ctx {
  uint64_t samples;
  int64_t sum;
  int32_t min, max;
};

// A chunk's payload is read in place: the keys first, then the data bytes
// they describe. The scan walks both in step, so no per-chunk sample array
// and no auxiliary decoder state is needed.
struct chunk_cursor {
  const uint8_t *keys;
  const uint8_t *data;
};

// Decodes one value at the data cursor. The 2- and 3-byte reads must start
// from zero so their high bytes are not inherited from the stack.
static inline uint32_t scan_read_value(const uint8_t **data, uint32_t code) {
  uint32_t v;
  switch (code) {
  case 0:
    v = (*data)[0];
    *data += 1;
    return v;
  case 1:
    v = 0;
    memcpy(&v, *data, 2);
    *data += 2;
    return v;
  case 2:
    v = 0;
    memcpy(&v, *data, 3);
    *data += 3;
    return v;
  default:
    memcpy(&v, *data, 4);
    *data += 4;
    return v;
  }
}

static inline uint32_t scan_unzigzag(uint32_t v) {
  return (v >> 1) ^ (0u - (v & 1));
}

static void scan_chunk_scalar(struct chunk_cursor in, uint32_t n, int32_t prev,
                              struct scan_ctx *s) {
  const uint8_t *keys = in.keys;
  const uint8_t *data = in.data;
  int64_t sum = 0;
  int32_t mn = s->min, mx = s->max;
  uint32_t acc = (uint32_t)prev;
  uint32_t i = 0;
  // A key byte covers four samples. Blocks that are all 1-byte deltas are
  // common in smooth data, so give that case a branch of its own.
  for (; i + 4 <= n; i += 4) {
    uint32_t key = *keys++;
    int32_t x;
    if (key == 0) {
      for (int k = 0; k < 4; k++) {
        acc += scan_unzigzag(data[k]);
        x = (int32_t)acc;
        sum += x;
        mn = x < mn ? x : mn;
        mx = x > mx ? x : mx;
      }
      data += 4;
      continue;
    }
    for (int k = 0; k < 4; k++) {
      acc += scan_unzigzag(scan_read_value(&data, (key >> (2 * k)) & 3));
      x = (int32_t)acc;
      sum += x;
      mn = x < mn ? x : mn;
      mx = x > mx ? x : mx;
    }
  }
  // Fewer than four trailing samples share the last, partially used key.
  if (i < n) {
    uint32_t key = *keys;
    for (; i < n; i++) {
      acc += scan_unzigzag(scan_read_value(&data, key & 3));
      key >>= 2;
      int32_t x = (int32_t)acc;
      sum += x;
      mn = x < mn ? x : mn;
      mx = x > mx ? x : mx;
    }
  }
  s->samples += n;
  s->sum += sum;
  s->min = mn;
  s->max = mx;
}

#ifdef SVBTS_NEON
// For each control byte: the byte offset of each of its four values in a
// 16-byte window (out-of-range bytes marked 0xFF, which vqtbl1q reads as
// zero), and the total width in bytes. Built once from the format's own rule.
typedef struct {
  uint8_t shuf[256][16];
  uint8_t len[256];
} svbts_decode_tables;

static svbts_decode_tables svbts_tables;

static void svbts_build_tables(void) {
  for (uint32_t key = 0; key < 256; key++) {
    uint32_t pos = 0;
    for (uint32_t lane = 0; lane < 4; lane++) {
      uint32_t width = 1 + ((key >> (2 * lane)) & 3);
      uint8_t *out = svbts_tables.shuf[key] + 4 * lane;
      for (uint32_t j = 0; j < 4; j++)
        out[j] = (uint8_t)(j < width ? pos + j : 0xFFu);
      pos += width;
    }
    svbts_tables.len[key] = (uint8_t)pos;
  }
}

// Applies one control byte to four 1/2/3/4-byte deltas (loaded from the
// unaligned data cursor) and returns them as four 32-bit zigzag values.
static inline uint32x4_t svbts_unpack4(uint8_t key, const uint8_t **data) {
  uint8x16_t raw = vld1q_u8(*data);
  uint8x16_t shuf = vld1q_u8(svbts_tables.shuf[key]);
  *data += svbts_tables.len[key];
  return vreinterpretq_u32_u8(vqtbl1q_u8(raw, shuf));
}

// Applies one control byte and adds the four deltas to the running 32-bit
// value; the low and high lanes carry the two zigzag-decoded pairs. Returns
// the absolute samples, whose last lane is the new running value.
static inline uint32x4_t svbts_add4(uint8_t key, const uint8_t **data,
                                    uint32x4_t prev) {
  uint32x4_t zz = svbts_unpack4(key, data);
  uint32x4_t odd = vandq_u32(zz, vdupq_n_u32(1));
  uint32x4_t mag = vshrq_n_u32(zz, 1);
  // zigzag: (v >> 1) ^ -(v & 1); the mask is all ones for odd values.
  uint32x4_t delta = veorq_u32(mag, vsubq_u32(vdupq_n_u32(0), odd));
  // Prefix sums within the group, starting from the last value of prev.
  uint32x4_t s = vaddq_u32(delta, vextq_u32(vdupq_n_u32(0), delta, 3));
  s = vaddq_u32(s, vextq_u32(vdupq_n_u32(0), s, 2));
  s = vaddq_u32(s, vdupq_laneq_u32(prev, 3));
  return s;
}

// Runs a chunk through the NEON path, folding samples into the summary. Needs
// STREAMVBYTE_PADDING readable bytes past the end of the payload; chunks whose
// length is not a multiple of four finish in the scalar decoder.
static void scan_chunk_neon(struct chunk_cursor in, uint32_t n, int32_t prev,
                            struct scan_ctx *s) {
  const uint8_t *keys = in.keys;
  const uint8_t *data = in.data;
  uint32_t i = 0;
  uint32x4_t carry = vdupq_n_u32((uint32_t)prev);
  int32x4_t mnv = vdupq_n_s32(s->min);
  int32x4_t mxv = vdupq_n_s32(s->max);
  int64x2_t sum64 = vdupq_n_s64(0);

  // One key word per block: four control bytes, sixteen samples.
  for (; i + 16 <= n; i += 16) {
    uint32_t word;
    memcpy(&word, keys, 4);
    keys += 4;
    uint32x4_t a = svbts_add4((uint8_t)(word), &data, carry);
    uint32x4_t b = svbts_add4((uint8_t)(word >> 8), &data, a);
    uint32x4_t c = svbts_add4((uint8_t)(word >> 16), &data, b);
    uint32x4_t d = svbts_add4((uint8_t)(word >> 24), &data, c);
    carry = vdupq_laneq_u32(d, 3);

    int32x4_t sa = vreinterpretq_s32_u32(a);
    int32x4_t sb = vreinterpretq_s32_u32(b);
    int32x4_t sc = vreinterpretq_s32_u32(c);
    int32x4_t sd = vreinterpretq_s32_u32(d);
    sum64 = vpadalq_s32(sum64, sa);
    sum64 = vpadalq_s32(sum64, sb);
    sum64 = vpadalq_s32(sum64, sc);
    sum64 = vpadalq_s32(sum64, sd);
    mnv = vminq_s32(mnv, vminq_s32(vminq_s32(sa, sb), vminq_s32(sc, sd)));
    mxv = vmaxq_s32(mxv, vmaxq_s32(vmaxq_s32(sa, sb), vmaxq_s32(sc, sd)));
  }
  // Up to three trailing samples come straight from the scalar decoder.
  for (; i + 4 <= n; i += 4) {
    uint32x4_t a = svbts_add4(keys[0], &data, carry);
    keys++;
    carry = vdupq_laneq_u32(a, 3);
    int32x4_t sa = vreinterpretq_s32_u32(a);
    sum64 = vpadalq_s32(sum64, sa);
    mnv = vminq_s32(mnv, sa);
    mxv = vmaxq_s32(mxv, sa);
  }

  s->sum += (int64_t)(vgetq_lane_s64(sum64, 0) + vgetq_lane_s64(sum64, 1));
  s->samples += i;
  s->min = vminvq_s32(mnv);
  s->max = vmaxvq_s32(mxv);
  if (i < n) {
    // Less than four samples remain: let the scalar decoder finish them,
    // continuing from the same running value and summary.
    scan_chunk_scalar((struct chunk_cursor){keys, data}, n - i,
                      (int32_t)vgetq_lane_u32(carry, 3), s);
  }
}
#endif

// Reads the packed archive from buf, keeping one summary over all chunks.
// Returns 0 on success, -1 on a malformed archive. Index bytes are read as
// they are needed: each chunk header is bounds-checked here, and
// stream_data_bytes then proves every key and every data byte it addresses
// lies inside the chunk's payload, before any decoder touches them.
static int scan_archive(const uint8_t *buf, size_t len, struct scan_ctx *s) {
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

    const uint8_t *keys = buf + pos;
    uint32_t keylen = (n + 3) / 4;

    // Reject payloads whose keys do not describe exactly nbytes of data. This
    // is the same check streamvbyte_validate_stream makes, inlined so the
    // scan never needs a second walk over the keys.
    if (keylen > nbytes || stream_data_bytes(keys, n) != nbytes)
      return -1;

    struct chunk_cursor cursor = {keys, keys + keylen};
#ifdef SVBTS_NEON
    scan_chunk_neon(cursor, n, base, s);
#else
    scan_chunk_scalar(cursor, n, base, s);
#endif
    pos += nbytes;
  }
  return pos == len ? 0 : -1;
}

static int cmd_scan(const char *path) {
  size_t len;
  uint8_t *buf = read_file(path, &len, SVBTS_SCAN_SLACK);
  struct scan_ctx s = {0, 0, INT32_MAX, INT32_MIN};
#ifdef SVBTS_NEON
  svbts_build_tables();
#endif
  if (scan_archive(buf, len, &s) != 0)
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
  uint8_t *buf = read_file(path, &len, 0);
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
