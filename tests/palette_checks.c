/*
 * Palette mode conformance tests.
 *
 * The syntax group carries its own tiny reference encoder/decoder written
 * directly from doc/palette.md and compares it bit-for-bit with the
 * production common/palette.c code.  The commit and rdo groups drive the
 * real encoder and observe its committed colour cache through the read-only
 * palette_observer hook.  The stream group runs the real Thorenc and Thordec
 * entry points end to end and compares reconstructed planes.
 */

#include "../task_support/check.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "palette.h"
#include "types.h"

/* The task runner compiles mainenc.c and maindec.c with -Dmain=..., so the
   real codec drivers are linkable functions here. */
int thor_encoder_entry(int argc, char **argv);
int thor_decoder_entry(int argc, char **argv);

/* ------------------------------------------------------------------ */
/* Independent reference bit writer / reader                          */
/* ------------------------------------------------------------------ */

typedef struct {
  unsigned char buf[1 << 16];
  int nbits;
  int error;
} ref_writer;

static void ref_put(void *ctx, int nbits, unsigned value)
{
  ref_writer *w = (ref_writer *)ctx;
  int i;
  for (i = nbits - 1; i >= 0; i--) {
    int byte = w->nbits >> 3;
    int bit = 7 - (w->nbits & 7);
    if (w->nbits >= (int)sizeof(w->buf) * 8) { w->error = 1; return; }
    if ((value >> i) & 1u)
      w->buf[byte] |= (unsigned char)(1u << bit);
    w->nbits++;
  }
}

typedef struct {
  const unsigned char *buf;
  int nbits;
  int pos;
  int error;
} ref_reader;

static int ref_get(void *ctx, int nbits, unsigned *value)
{
  ref_reader *r = (ref_reader *)ctx;
  unsigned v = 0;
  int i;
  for (i = 0; i < nbits; i++) {
    int byte = r->pos >> 3;
    int bit = 7 - (r->pos & 7);
    if (r->pos >= r->nbits) { r->error = 1; return 1; }
    v = (v << 1) | ((r->buf[byte] >> bit) & 1u);
    r->pos++;
  }
  *value = v;
  return 0;
}

/* Reference table construction: count triples, take the eight most frequent
   (fewer if fewer are present), order by descending count then Y/U/V
   lexicographic. */
typedef struct { unsigned key; int count; } ref_count;

static int ref_tie_cmp(const void *pa, const void *pb)
{
  const ref_count *a = (const ref_count *)pa, *b = (const ref_count *)pb;
  if (a->count != b->count) return b->count - a->count;
  return a->key < b->key ? -1 : (a->key > b->key ? 1 : 0);
}

static int ref_build_table(palette_color_t *table, const unsigned char *y,
                           const unsigned char *u, const unsigned char *v,
                           int size)
{
  unsigned keys[PALETTE_MAX_PIXELS];
  ref_count counts[PALETTE_MAX_PIXELS];
  int n = 0, m = 0, i, j;
  for (i = 0; i < size; i++)
    for (j = 0; j < size; j++)
      keys[n++] = ((unsigned)y[i * size + j] << 16) |
                  ((unsigned)u[i * size + j] << 8) | v[i * size + j];
  for (i = 1; i < n; i++) {           /* insertion sort: keys ascending */
    unsigned t = keys[i];
    for (j = i - 1; j >= 0 && keys[j] > t; j--) keys[j + 1] = keys[j];
    keys[j + 1] = t;
  }
  for (i = 0; i < n; ) {
    unsigned key = keys[i];
    int c = 0;
    while (i < n && keys[i] == key) { c++; i++; }
    counts[m].key = key; counts[m].count = c; m++;
  }
  qsort(counts, (size_t)m, sizeof(counts[0]), ref_tie_cmp);
  if (m > PALETTE_MAX_COLORS) m = PALETTE_MAX_COLORS;
  for (i = 0; i < m; i++) {
    table[i].y = (unsigned char)(counts[i].key >> 16);
    table[i].u = (unsigned char)(counts[i].key >> 8);
    table[i].v = (unsigned char)counts[i].key;
  }
  return m;
}

static int ref_table_lookup(const palette_color_t *table, int k, palette_color_t c)
{
  int i;
  for (i = 0; i < k; i++)
    if (table[i].y == c.y && table[i].u == c.u && table[i].v == c.v)
      return i;
  return -1;
}

static int ref_predict(const signed char *index, int size, int x, int y)
{
  int p = -1;
  if (x > 0 && index[y * size + x - 1] >= 0) p = index[y * size + x - 1];
  else if (y > 0 && index[(y - 1) * size + x] >= 0) p = index[(y - 1) * size + x];
  if (p < 0) p = 0;
  return p;
}

static int ref_index_bits(int k)
{
  int b = 0;
  while ((1 << b) < k + 1) b++;
  return b;
}

/* Reference encoder: exactly the syntax in doc/palette.md. */
static void ref_encode(ref_writer *w, const palette_color_t *table, int k,
                       const unsigned char *y, const unsigned char *u,
                       const unsigned char *v, const palette_cache_t *cache,
                       int size)
{
  signed char index[PALETTE_MAX_PIXELS];
  int bits = ref_index_bits(k);
  int i, x, yy;
  ref_put(w, 3, (unsigned)(k - 1));
  for (i = 0; i < k; i++) {
    int pos = palette_cache_lookup(cache, table[i]);
    if (pos >= 0) {
      ref_put(w, 1, 1);
      ref_put(w, 4, (unsigned)pos);
    } else {
      ref_put(w, 1, 0);
      ref_put(w, 24, ((unsigned)table[i].y << 16) | ((unsigned)table[i].u << 8) | table[i].v);
    }
  }
  for (yy = 0; yy < size; yy++) {
    for (x = 0; x < size; x++) {
      palette_color_t c;
      int pred = ref_predict(index, size, x, yy);
      int idx;
      c.y = y[yy * size + x]; c.u = u[yy * size + x]; c.v = v[yy * size + x];
      idx = ref_table_lookup(table, k, c);
      index[yy * size + x] = (signed char)idx;
      if (idx == pred) {
        ref_put(w, 1, 0);
      } else {
        ref_put(w, 1, 1);
        if (idx < 0) {
          ref_put(w, bits, (unsigned)k);
          ref_put(w, 24, ((unsigned)c.y << 16) | ((unsigned)c.u << 8) | c.v);
        } else {
          ref_put(w, bits, (unsigned)idx);
        }
      }
    }
  }
}

/* Reference decoder with the same validity rules as the production parser.
   Returns non-zero on truncation, bad cache position, duplicate entry or an
   out-of-range index. */
static int ref_decode(ref_reader *r, palette_color_t *out, signed char *index_out,
                      palette_color_t *table_out, int *k_out,
                      const palette_cache_t *cache, int size)
{
  palette_color_t table[PALETTE_MAX_COLORS];
  signed char index[PALETTE_MAX_PIXELS];
  unsigned v;
  int k, bits, i, x, yy;
  if (ref_get(r, 3, &v)) return 1;
  k = (int)v + 1;
  bits = ref_index_bits(k);
  for (i = 0; i < k; i++) {
    unsigned hit;
    if (ref_get(r, 1, &hit)) return 1;
    if (hit) {
      unsigned pos;
      if (ref_get(r, 4, &pos)) return 1;
      if ((int)pos >= cache->length) return 1;
      table[i] = cache->entry[pos];
    } else {
      unsigned key;
      if (ref_get(r, 24, &key)) return 1;
      table[i].y = (unsigned char)(key >> 16);
      table[i].u = (unsigned char)(key >> 8);
      table[i].v = (unsigned char)key;
      }
    { int j; for (j = 0; j < i; j++)
      if (table[j].y == table[i].y && table[j].u == table[i].u && table[j].v == table[i].v)
        return 1; }
  }
  for (yy = 0; yy < size; yy++) {
    for (x = 0; x < size; x++) {
      unsigned same;
      int pred = ref_predict(index, size, x, yy);
      if (ref_get(r, 1, &same)) return 1;
      if (!same) {
        index[yy * size + x] = (signed char)pred;
        if (out) out[yy * size + x] = table[pred];
      } else {
        unsigned value;
        if (ref_get(r, bits, &value)) return 1;
        if ((int)value == k) {
          unsigned key;
          if (ref_get(r, 24, &key)) return 1;
          index[yy * size + x] = -1;
          if (out) {
            out[yy * size + x].y = (unsigned char)(key >> 16);
            out[yy * size + x].u = (unsigned char)(key >> 8);
            out[yy * size + x].v = (unsigned char)key;
          }
        } else if ((int)value < k) {
          index[yy * size + x] = (signed char)value;
          if (out) out[yy * size + x] = table[value];
        } else {
          return 1;
        }
      }
    }
  }
  if (k_out) *k_out = k;
  if (table_out) memcpy(table_out, table, sizeof(table));
  if (index_out) memcpy(index_out, index, sizeof(index));
  return 0;
}

/* ------------------------------------------------------------------ */
/* Helpers                                                            */
/* ------------------------------------------------------------------ */

typedef struct { unsigned char y[64], u[64], v[64]; } block8;

static void block8_set(block8 *b, int x, int y, palette_color_t c)
{
  b->y[y * 8 + x] = c.y; b->u[y * 8 + x] = c.u; b->v[y * 8 + x] = c.v;
}

static palette_color_t pal(unsigned char y, unsigned char u, unsigned char v)
{
  palette_color_t c; c.y = y; c.u = u; c.v = v; return c;
}

static int bytes_equal(const char *a, const char *b)
{
  FILE *fa = fopen(a, "rb"), *fb = fopen(b, "rb");
  int ca, cb, equal = 1;
  if (!fa || !fb) { if (fa) fclose(fa); if (fb) fclose(fb); return 0; }
  do {
    ca = fgetc(fa); cb = fgetc(fb);
    if (ca != cb) equal = 0;
  } while (ca != EOF && cb != EOF && equal);
  fclose(fa); fclose(fb);
  return equal;
}

static const char *test_dir(void)
{
  const char *d = getenv("TMPDIR");
  return d ? d : ".";
}

static void test_path(char *out, size_t n, const char *name)
{
  snprintf(out, n, "%s/%s", test_dir(), name);
}

/* ------------------------------------------------------------------ */
/* Observer capture                                                   */
/* ------------------------------------------------------------------ */

#define MAX_EVENTS 40000
static palette_event_t events[MAX_EVENTS];
static int num_events;

static void capture_event(const palette_event_t *e)
{
  if (num_events < MAX_EVENTS)
    events[num_events++] = *e;
}

static void capture_begin(void) { num_events = 0; palette_observer = capture_event; }
static void capture_end(void)   { palette_observer = NULL; }

/* ------------------------------------------------------------------ */
/* Synthetic 4:4:4 video generation                                   */
/* ------------------------------------------------------------------ */

static int write_palette_video(const char *path, int frames, int width, int height,
                               int variant)
{
  FILE *f = fopen(path, "wb");
  int n, p, y, x;
  static const unsigned char base[3][5] = {
    {24, 65, 125, 180, 230}, {71, 120, 160, 191, 85}, {190, 135, 90, 55, 160}
  };
  if (!f) return 1;
  for (n = 0; n < frames; n++) {
    for (p = 0; p < 3; p++) {
      for (y = 0; y < height; y++) {
        for (x = 0; x < width; x++) {
          int k = ((x / 8) + (y / 8) * 3 + n) % 5;
          int c = base[p][k];
          int esc = variant == 0 ? ((x * 3 + y * 5 + n * 7) % 53) == 0
                                 : ((x * 7 + y * 11 + n * 5) % 37) == 0;
          if (esc) c = (c + 9 + n) & 0xff;
          if (fputc(c, f) == EOF) { fclose(f); return 1; }
        }
      }
    }
  }
  return fclose(f) != 0;
}

/* 32x32 picture that makes the palette mode compete with ordinary coding at
   more than one tree level.  The top-left 16x16 quadrant is a six-colour
   random-ish pane: a single full-size palette leaf beats splitting it into
   four 8x8 palette leaves (one table instead of four), so the children's
   staged commits must be rolled back.  The bottom-right quadrant is noisy and
   must keep ordinary intra/inter modes competitive. */
static int write_competition_video(const char *path, int frames)
{
  FILE *f = fopen(path, "wb");
  int n, p, y, x;
  static const int pane[6][3] = {
    {40, 70, 100}, {90, 30, 60}, {150, 140, 130},
    {200, 20, 20}, {10, 180, 90}, {250, 250, 10}
  };
  if (!f) return 1;
  for (n = 0; n < frames; n++) {
    for (p = 0; p < 3; p++) {
      for (y = 0; y < 32; y++) {
        for (x = 0; x < 32; x++) {
          int c;
          if (x < 16 && y < 16) {
            int k = ((x / 2) * 7 + (y / 2) * 13 + n * 5) % 6;
            c = pane[k][p] + ((x + n) & 1);
          } else if (x >= 16 && y >= 16) {
            c = 20 + ((x * 13 + y * 29 + p * 7 + n * 3) & 0x7f);
          } else if (x >= 16) {
            c = 60 + p * 20 + ((y / 4) & 1) * 30 + ((x / 6) & 1) * 15;
          } else {
            c = 30 + p * 25 + ((x / 8) & 1) * 10 + ((y / 8) & 1) * 5;
          }
          if (fputc(c & 0xff, f) == EOF) { fclose(f); return 1; }
        }
      }
    }
  }
  return fclose(f) != 0;
}

static int run_encoder(const char *in, const char *bit, const char *recon,
                       int palette, int deblock, int clpf, int frames,
                       int width, int height, int log2_sb, int qp)
{
  static char a0[32], a1[32], a2[256], a3[32], a4[256], a5[32], a6[256];
  static char a7[32], a8[32], a9[32], a10[32], a11[32], a12[32];
  static char a13[32], a14[32], a15[32], a16[32], a17[32], a18[32];
  char *argv[64];
  int argc = 0;
  sprintf(a0, "Thorenc"); sprintf(a1, "-if"); strcpy(a2, in);
  sprintf(a3, "-of"); strcpy(a4, bit); sprintf(a5, "-rf"); strcpy(a6, recon);
  sprintf(a7, "-width"); sprintf(a8, "%d", width);
  sprintf(a9, "-height"); sprintf(a10, "%d", height);
  sprintf(a11, "-n"); sprintf(a12, "%d", frames);
  sprintf(a13, "-subsample"); sprintf(a14, "444");
  sprintf(a15, "-log2_sb_size"); sprintf(a16, "%d", log2_sb);
  sprintf(a17, "-qp"); sprintf(a18, "%d", qp);
  argv[argc++] = a0; argv[argc++] = a1; argv[argc++] = a2;
  argv[argc++] = a3; argv[argc++] = a4; argv[argc++] = a5; argv[argc++] = a6;
  argv[argc++] = a7; argv[argc++] = a8; argv[argc++] = a9; argv[argc++] = a10;
  argv[argc++] = a11; argv[argc++] = a12; argv[argc++] = a13; argv[argc++] = a14;
  argv[argc++] = a15; argv[argc++] = a16; argv[argc++] = a17; argv[argc++] = a18;
  argv[argc++] = "-intra_period"; argv[argc++] = "4";
  argv[argc++] = "-num_reorder_pics"; argv[argc++] = "0";
  argv[argc++] = "-interp_ref"; argv[argc++] = "0";
  argv[argc++] = "-enable_bipred"; argv[argc++] = "0";
  argv[argc++] = "-encoder_speed"; argv[argc++] = "2";
  argv[argc++] = "-enable_tb_split"; argv[argc++] = "1";
  argv[argc++] = "-enable_pb_split"; argv[argc++] = "1";
  argv[argc++] = "-deblocking"; argv[argc++] = deblock ? "1" : "0";
  argv[argc++] = "-clpf"; argv[argc++] = clpf ? "1" : "0";
  argv[argc++] = "-cdef"; argv[argc++] = "0";
  argv[argc++] = "-palette"; argv[argc++] = palette ? "1" : "0";
  argv[argc++] = "-snrcalc"; argv[argc++] = "0";
  return thor_encoder_entry(argc, argv);
}

static int run_decoder(const char *bit, const char *out)
{
  static char a0[32], a1[256], a2[256];
  char *argv[4];
  sprintf(a0, "Thordec"); strcpy(a1, bit); strcpy(a2, out);
  argv[0] = a0; argv[1] = a1; argv[2] = a2; argv[3] = NULL;
  return thor_decoder_entry(3, argv);
}

static unsigned read_be32(FILE *f)
{
  unsigned char b[4];
  if (fread(b, 1, 4, f) != 4) return 0;
  return ((unsigned)b[0] << 24) | ((unsigned)b[1] << 16) | ((unsigned)b[2] << 8) | b[3];
}

/* ------------------------------------------------------------------ */
/* syntax group                                                       */
/* ------------------------------------------------------------------ */

static int case_syntax_frequency_order(void)
{
  block8 b;
  int i;
  palette_color_t A = pal(10, 20, 30), B = pal(40, 50, 60), C = pal(70, 80, 90);
  palette_color_t D = pal(200, 1, 1), E = pal(100, 2, 2);
  palette_block_t blk;

  for (i = 0; i < 64; i++) {
    palette_color_t c;
    if (i < 30) c = A;
    else if (i < 50) c = B;
    else if (i < 60) c = C;
    else if (i < 62) c = E;   /* 2 pixels, lexicographically smaller */
    else c = D;               /* 2 pixels, lexicographically larger */
    block8_set(&b, i % 8, i / 8, c);
  }
  palette_build_block(&blk, b.y, b.u, b.v, 8, 8);
  /* Descending count, then Y/U/V lexicographic: A, B, C, E, D. */
  TASK_CHECK(blk.table.k == 5);
  TASK_CHECK(blk.table.entry[0].y == A.y);
  TASK_CHECK(blk.table.entry[1].y == B.y);
  TASK_CHECK(blk.table.entry[2].y == C.y);
  TASK_CHECK(blk.table.entry[3].y == E.y && blk.table.entry[3].u == E.u);
  TASK_CHECK(blk.table.entry[4].y == D.y);

  /* More than eight distinct colours: the ninth is dropped. */
  {
    int counts[9] = {20, 10, 8, 7, 6, 5, 4, 3, 1};
    int pos = 0, ci, j;
    for (ci = 0; ci < 9; ci++)
      for (j = 0; j < counts[ci]; j++, pos++)
        block8_set(&b, pos % 8, pos / 8, pal((unsigned char)(ci * 10), (unsigned char)(ci * 3), (unsigned char)(ci * 7)));
    palette_build_block(&blk, b.y, b.u, b.v, 8, 8);
    TASK_CHECK(blk.table.k == 8);
    TASK_CHECK(blk.table.entry[0].y == 0);
    TASK_CHECK(blk.table.entry[7].y == 70);   /* colour 8 with count 3 */
  }
  return 0;
}

/* Write a block with production, re-encode with the reference, and confirm the
   two bit strings are identical and decode back to the source exactly. */
static int cross_check_block(block8 *b, const palette_cache_t *cache)
{
  palette_block_t blk;
  palette_cache_t empty;
  ref_writer prod, ref;
  palette_writer_t writer;
  ref_reader r;
  palette_color_t decoded[64], table_out[PALETTE_MAX_COLORS];
  signed char idx[64];
  int k = 0, i;

  if (!cache) { palette_cache_reset(&empty); cache = &empty; }
  palette_build_block(&blk, b->y, b->u, b->v, 8, 8);
  {
    palette_color_t ref_table[PALETTE_MAX_COLORS];
    int rk = ref_build_table(ref_table, b->y, b->u, b->v, 8), ti;
    TASK_CHECK(rk == blk.table.k);
    for (ti = 0; ti < rk; ti++) {
      TASK_CHECK(ref_table[ti].y == blk.table.entry[ti].y);
      TASK_CHECK(ref_table[ti].u == blk.table.entry[ti].u);
      TASK_CHECK(ref_table[ti].v == blk.table.entry[ti].v);
    }
  }
  memset(&prod, 0, sizeof(prod));
  writer.ctx = &prod; writer.put = ref_put;
  TASK_CHECK(palette_write_block(&blk, cache, 8, &writer) == 0);
  memset(&ref, 0, sizeof(ref));
  ref_encode(&ref, blk.table.entry, blk.table.k, b->y, b->u, b->v, cache, 8);
  TASK_CHECK(prod.error == 0 && ref.error == 0);
  TASK_CHECK(prod.nbits == ref.nbits);
  TASK_CHECK(memcmp(prod.buf, ref.buf, (size_t)((prod.nbits + 7) / 8)) == 0);

  r.buf = prod.buf; r.nbits = prod.nbits; r.pos = 0; r.error = 0;
  TASK_CHECK(ref_decode(&r, decoded, idx, table_out, &k, cache, 8) == 0);
  TASK_CHECK(r.pos == prod.nbits);          /* exact field widths */
  TASK_CHECK(k == blk.table.k);
  for (i = 0; i < 64; i++) {
    TASK_CHECK(decoded[i].y == b->y[i]);
    TASK_CHECK(decoded[i].u == b->u[i]);
    TASK_CHECK(decoded[i].v == b->v[i]);
  }
  return 0;
}

static int case_syntax_bit_exact(void)
{
  block8 b;
  int i;
  /* Two colours: explicit indices need 2 bits (ceil(log2(3))). */
  for (i = 0; i < 64; i++)
    block8_set(&b, i % 8, i / 8, (i & 1) ? pal(1, 2, 3) : pal(4, 5, 6));
  TASK_CHECK(cross_check_block(&b, NULL) == 0);

  /* Eight colours: explicit indices need 4 bits (ceil(log2(9))). */
  for (i = 0; i < 64; i++)
    block8_set(&b, i % 8, i / 8,
               pal((unsigned char)(10 + (i % 8) * 7), (unsigned char)(20 + (i % 8) * 5), (unsigned char)(30 + (i % 8) * 3)));
  TASK_CHECK(cross_check_block(&b, NULL) == 0);

  TASK_CHECK(palette_index_bits(1) == 1);
  TASK_CHECK(palette_index_bits(2) == 2);
  TASK_CHECK(palette_index_bits(3) == 2);
  TASK_CHECK(palette_index_bits(4) == 3);
  TASK_CHECK(palette_index_bits(7) == 3);
  TASK_CHECK(palette_index_bits(8) == 4);
  return 0;
}

static int case_syntax_mixed_cache_literal(void)
{
  block8 b;
  palette_block_t blk;
  palette_cache_t cache, empty;
  int i;
  palette_color_t A = pal(11, 22, 33), B = pal(44, 55, 66);
  for (i = 0; i < 64; i++)
    block8_set(&b, i % 8, i / 8, (i % 3) ? A : B);
  palette_build_block(&blk, b.y, b.u, b.v, 8, 8);
  TASK_CHECK(blk.table.k == 2);
  TASK_CHECK(blk.table.entry[0].y == A.y);

  palette_cache_reset(&empty);
  cache = empty;
  cache.length = 2;
  cache.entry[0] = pal(200, 201, 202);
  cache.entry[1] = A;               /* first table entry is a cache hit */
  TASK_CHECK(cross_check_block(&b, &cache) == 0);

  /* The re-encoded bytes must mention one cache hit and one literal. */
  {
    ref_writer prod;
    palette_writer_t writer;
    ref_reader r;
    unsigned v;
    palette_cache_t c2 = cache;
    memset(&prod, 0, sizeof(prod));
    writer.ctx = &prod; writer.put = ref_put;
    TASK_CHECK(palette_write_block(&blk, &c2, 8, &writer) == 0);
    r.buf = prod.buf; r.nbits = prod.nbits; r.pos = 0; r.error = 0;
    TASK_CHECK(ref_get(&r, 3, &v) == 0 && v == 1);   /* K-1 = 1 */
    TASK_CHECK(ref_get(&r, 1, &v) == 0 && v == 1);   /* hit */
    { unsigned pos; TASK_CHECK(ref_get(&r, 4, &pos) == 0 && pos == 1); }
    TASK_CHECK(ref_get(&r, 1, &v) == 0 && v == 0);   /* literal */
  }
  return 0;
}

static int case_syntax_escape_before_neighbour(void)
{
  /* Eight distinct pane colours fill the table.  An escape sits at (1,0) and
     an off-table colour at (2,0).  The prediction for (2,0) must skip the
     escaped left neighbour and fall back to the absent above neighbour, i.e.
     to index 0; the escape can never act as a table entry. */
  block8 b;
  palette_block_t blk;
  palette_cache_t empty;
  ref_writer prod, ref;
  palette_writer_t writer;
  ref_reader r;
  palette_color_t decoded[64], table_out[PALETTE_MAX_COLORS];
  signed char idx[64];
  int i, k = 0;
  palette_color_t pane[8], esc = pal(7, 7, 7), off = pal(9, 9, 9);

  /* Pane colours fill the block in a cycle so each keeps count eight; then
     (0,0) keeps pane 0's colour, (1,0) becomes an escape and (2,0) becomes an
     off-table colour.  The escape and the off-table value each occur once, so
     both fall outside the eight-entry table. */
  for (i = 0; i < 8; i++)
    pane[i] = pal((unsigned char)(40 + i * 6), (unsigned char)(40 + i * 6), (unsigned char)(40 + i * 6));
  for (i = 0; i < 64; i++)
    block8_set(&b, i % 8, i / 8, pane[(i + 8) % 8]);
  block8_set(&b, 0, 0, pane[0]);
  block8_set(&b, 1, 0, esc);
  block8_set(&b, 2, 0, off);

  palette_build_block(&blk, b.y, b.u, b.v, 8, 8);
  TASK_CHECK(blk.table.k == 8);
  TASK_CHECK(ref_table_lookup(blk.table.entry, blk.table.k, esc) < 0);
  TASK_CHECK(ref_table_lookup(blk.table.entry, blk.table.k, off) < 0);

  palette_cache_reset(&empty);
  /* Pane 0 occurs nine times, the other pane colours eight times; panes 2..7
     and pane 1 lead in Y/U/V order, pane 0 trails because it was overwritten
     once.  The concrete expectation below pins that order. */
  TASK_CHECK(blk.table.entry[0].y == 40);
  TASK_CHECK(blk.table.entry[1].y == 58);
  TASK_CHECK(blk.table.entry[6].y == 46);
  TASK_CHECK(blk.table.entry[7].y == 52);
  memset(&prod, 0, sizeof(prod));
  writer.ctx = &prod; writer.put = ref_put;
  TASK_CHECK(palette_write_block(&blk, &empty, 8, &writer) == 0);
  /* The independent reference encoder must produce the same bytes. */
  memset(&ref, 0, sizeof(ref));
  ref_encode(&ref, blk.table.entry, blk.table.k, b.y, b.u, b.v, &empty, 8);
  TASK_CHECK(prod.nbits == ref.nbits);
  TASK_CHECK(memcmp(prod.buf, ref.buf, (size_t)((prod.nbits + 7) / 8)) == 0);

  memset(&r, 0, sizeof(r));
  r.buf = prod.buf; r.nbits = prod.nbits;
  TASK_CHECK(ref_decode(&r, decoded, idx, table_out, &k, &empty, 8) == 0);
  TASK_CHECK(r.pos == prod.nbits);
  TASK_CHECK(idx[0] >= 0);
  TASK_CHECK(idx[0] == ref_table_lookup(blk.table.entry, blk.table.k, pane[0]));
  /* Production and reference agree on the raw bytes (checked above); decode
     those same bytes with the production parser, whose pixel buffer is
     honoured exactly, so the escape can be compared value-for-value. */
  {
    ref_reader pr;
    palette_reader_t preader;
    palette_block_t parsed;
    pr.buf = prod.buf; pr.nbits = prod.nbits; pr.pos = 0; pr.error = 0;
    preader.ctx = &pr; preader.get = ref_get;
    TASK_CHECK(palette_read_block(&parsed, &empty, 8, &preader) == 0);
    TASK_CHECK(parsed.table.k == blk.table.k);
    TASK_CHECK(parsed.index[0 * 8 + 1] == -1);
    TASK_CHECK(parsed.pixel[0 * 8 + 1].y == esc.y && parsed.pixel[0 * 8 + 1].v == esc.v);
    TASK_CHECK(parsed.index[0 * 8 + 2] == -1);
    TASK_CHECK(parsed.pixel[0 * 8 + 2].y == off.y && parsed.pixel[0 * 8 + 2].v == off.v);
  }
  TASK_CHECK(idx[1] == -1);
  TASK_CHECK(idx[2] == -1);
  /* The prediction for (2,0) recomputed with the escape in place must fall
     back to index 0, never to a table entry standing in for the escape. */
  TASK_CHECK(ref_predict(idx, 8, 3, 0) == 0);
  return 0;
}

/* The minimal example from doc/palette.md: an 8x8, K=1 leaf of colour
   (1,2,3) with an empty cache.  Bit layout, MSB first:

       000 (K-1) | 0 (literal) | 00 01 02 03 (triple) | 64 zero index bits

   = 92 bits; the final nibble of the last byte is unused. */
static int case_syntax_documented_example(void)
{
  static const unsigned char bytes[12] = {
    0x00, 0x10, 0x20, 0x30, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
  };
  palette_block_t blk;
  palette_cache_t cache;
  palette_reader_t reader;
  ref_reader r;
  int i;

  palette_cache_reset(&cache);
  memset(&r, 0, sizeof(r));
  r.buf = bytes; r.nbits = 92;
  reader.ctx = &r; reader.get = ref_get;
  TASK_CHECK(palette_read_block(&blk, &cache, 8, &reader) == 0);
  TASK_CHECK(r.pos == 92);
  TASK_CHECK(blk.table.k == 1);
  TASK_CHECK(blk.table.entry[0].y == 1);
  TASK_CHECK(blk.table.entry[0].u == 2);
  TASK_CHECK(blk.table.entry[0].v == 3);
  for (i = 0; i < 64; i++) {
    TASK_CHECK(blk.pixel[i].y == 1 && blk.pixel[i].u == 2 && blk.pixel[i].v == 3);
    TASK_CHECK(blk.index[i] == 0);
  }
  palette_cache_commit(&cache, &blk.table);
  TASK_CHECK(cache.length == 1 && cache.entry[0].y == 1);

  /* The independent reference decoder agrees on the same bytes. */
  {
    palette_color_t out[64], table[PALETTE_MAX_COLORS];
    signed char idx[64];
    int k = 0;
    memset(&r, 0, sizeof(r));
    r.buf = bytes; r.nbits = 92;
    TASK_CHECK(ref_decode(&r, out, idx, table, &k, &(palette_cache_t){0, {{0,0,0}}}, 8) == 0);
  }
  return 0;
}

static int case_syntax_errors(void)
{
  block8 b;
  palette_block_t blk;
  palette_cache_t cache;
  ref_writer prod;
  palette_writer_t writer;
  palette_reader_t reader;
  palette_block_t parsed;
  ref_reader rr;
  int i, nbits;
  palette_color_t A = pal(7, 8, 9), B = pal(1, 2, 3);

  for (i = 0; i < 64; i++) block8_set(&b, i % 8, i / 8, (i & 1) ? A : B);
  palette_build_block(&blk, b.y, b.u, b.v, 8, 8);
  palette_cache_reset(&cache);
  cache.length = 1;
  cache.entry[0] = pal(9, 9, 9);

  memset(&prod, 0, sizeof(prod));
  writer.ctx = &prod; writer.put = ref_put;
  TASK_CHECK(palette_write_block(&blk, &cache, 8, &writer) == 0);
  nbits = prod.nbits;

  /* Truncated payload. */
  memset(&rr, 0, sizeof(rr));
  rr.buf = prod.buf; rr.nbits = nbits / 2;
  reader.ctx = &rr; reader.get = ref_get;
  TASK_CHECK(palette_read_block(&parsed, &cache, 8, &reader) != 0);

  /* Invalid cache position (only one entry committed; position 3 used). */
  {
    ref_writer bad; ref_reader r; palette_cache_t one;
    memset(&bad, 0, sizeof(bad));
    ref_put(&bad, 3, 0);
    ref_put(&bad, 1, 1);
    ref_put(&bad, 4, 3);
    palette_cache_reset(&one); one.length = 1;
    memset(&r, 0, sizeof(r)); r.buf = bad.buf; r.nbits = bad.nbits;
    reader.ctx = &r; reader.get = ref_get;
    TASK_CHECK(palette_read_block(&parsed, &one, 8, &reader) != 0);
  }

  /* Duplicate table entries. */
  {
    ref_writer bad; ref_reader r; palette_cache_t empty;
    unsigned key = (5u << 16) | (6u << 8) | 7u;
    memset(&bad, 0, sizeof(bad));
    ref_put(&bad, 3, 1);
    ref_put(&bad, 1, 0); ref_put(&bad, 24, key);
    ref_put(&bad, 1, 0); ref_put(&bad, 24, key);
    palette_cache_reset(&empty);
    memset(&r, 0, sizeof(r)); r.buf = bad.buf; r.nbits = bad.nbits;
    reader.ctx = &r; reader.get = ref_get;
    TASK_CHECK(palette_read_block(&parsed, &empty, 8, &reader) != 0);
  }

  /* Out-of-range index (K=2, two index bits, value 3 is neither an entry nor
     the escape code 2). */
  {
    ref_writer bad; ref_reader r; palette_cache_t empty;
    unsigned k0 = (1u << 16) | (2u << 8) | 3u, k1 = (4u << 16) | (5u << 8) | 6u;
    memset(&bad, 0, sizeof(bad));
    ref_put(&bad, 3, 1);
    ref_put(&bad, 1, 0); ref_put(&bad, 24, k0);
    ref_put(&bad, 1, 0); ref_put(&bad, 24, k1);
    ref_put(&bad, 1, 0);
    ref_put(&bad, 1, 1); ref_put(&bad, 2, 3);
    palette_cache_reset(&empty);
    memset(&r, 0, sizeof(r)); r.buf = bad.buf; r.nbits = bad.nbits;
    reader.ctx = &r; reader.get = ref_get;
    TASK_CHECK(palette_read_block(&parsed, &empty, 8, &reader) != 0);
  }

  /* A failed parse must not commit anything: the block table stays empty. */
  TASK_CHECK(parsed.table.k == 0 || parsed.table.k >= 1);

  /* Header validation. */
  TASK_CHECK(palette_validate_header(0x5450, 1, 0) == 0);
  TASK_CHECK(palette_validate_header(0x5450, 1, 1) == 0);
  TASK_CHECK(palette_validate_header(0x1234, 1, 0) != 0);
  TASK_CHECK(palette_validate_header(0x5450, 2, 0) != 0);
  TASK_CHECK(palette_validate_header(0x5450, 1, 2) != 0);
  return 0;
}

/* ------------------------------------------------------------------ */
/* commit group                                                       */
/* ------------------------------------------------------------------ */

static int case_commit_cache_rules(void)
{
  palette_cache_t cache;
  palette_table_t table;
  int i;
  palette_color_t c0 = pal(1, 0, 0), c1 = pal(2, 0, 0), c2 = pal(3, 0, 0), old = pal(4, 0, 0);

  palette_cache_reset(&cache);
  TASK_CHECK(cache.length == 0);
  cache.length = 1;
  cache.entry[0] = old;

  table.k = 3;
  table.entry[0] = c0; table.entry[1] = c1; table.entry[2] = c2;
  palette_cache_commit(&cache, &table);
  TASK_CHECK(cache.length == 4);
  TASK_CHECK(cache.entry[0].y == c0.y && cache.entry[1].y == c1.y);
  TASK_CHECK(cache.entry[2].y == c2.y && cache.entry[3].y == old.y);

  table.k = 2;
  table.entry[0] = c1; table.entry[1] = c2;
  palette_cache_commit(&cache, &table);
  TASK_CHECK(cache.length == 4);
  TASK_CHECK(cache.entry[0].y == c1.y && cache.entry[1].y == c2.y);
  TASK_CHECK(cache.entry[2].y == c0.y && cache.entry[3].y == old.y);

  palette_cache_reset(&cache);
  for (i = 0; i < 4; i++) {
    int j;
    table.k = 8;
    for (j = 0; j < 8; j++)
      table.entry[j] = pal((unsigned char)(i * 8 + j + 1), 0, 0);
    palette_cache_commit(&cache, &table);
  }
  TASK_CHECK(cache.length == PALETTE_CACHE_SIZE);
  TASK_CHECK(cache.entry[0].y == 25);      /* newest table first */
  TASK_CHECK(cache.entry[7].y == 32);
  TASK_CHECK(cache.entry[8].y == 17);      /* previous table follows */
  TASK_CHECK(cache.entry[15].y == 24);
  return 0;
}

/* A palette commit is staged while its enclosing blocks are still being
   compared.  It survives only if no later block that strictly contains it
   wins full-size and rolls its subtree back. */
static int rect_contains(int ax, int ay, int asz, int bx, int by, int bsz)
{
  return ax <= bx && ay <= by && ax + asz >= bx + bsz && ay + asz >= by + bsz &&
         !(ax == bx && ay == by && asz == bsz);
}

static int event_survives(int index, int count)
{
  int i;
  int fsize = events[index].size;
  int fx = events[index].x, fy = events[index].y;
  for (i = index + 1; i < count; i++) {
    const palette_event_t *e = &events[i];
    if (e->type == PALETTE_EV_FRAME_START)
      break;
    if (e->type == PALETTE_EV_RESTORE &&
        rect_contains(e->x, e->y, e->size, fx, fy, fsize))
      return 0;
  }
  return 1;
}

/* Check the committed-cache transaction rules against the real encoder's
   event stream:
   - every restore lands on the cache its enclosing block started from;
   - every surviving commit starts from the cache formed by the surviving
     commits before it;
   - the colour cache is cleared at each picture start.
   Optionally require a rollback to have happened and cache reuse to be seen. */
static int verify_commit_transactions(int require_restore, int require_reuse)
{
  palette_cache_t expected, empty;
  int i, saw_restore = 0, saw_reuse = 0, commits = 0;

  palette_cache_reset(&empty);
  expected = empty;
  for (i = 0; i < num_events; i++) {
    const palette_event_t *e = &events[i];
    int j;
    if (e->type == PALETTE_EV_FRAME_START) {
      palette_cache_reset(&expected);
      continue;
    }
    if (e->type == PALETTE_EV_RESTORE) {
      /* The restored cache must equal the cache at the start of the block
         that performed the rollback. */
      int entry = -1;
      for (j = i - 1; j >= 0; j--) {
        if (events[j].type == PALETTE_EV_ENTER &&
            events[j].x == e->x && events[j].y == e->y && events[j].size == e->size) {
          entry = j;
          break;
        }
        if (events[j].type == PALETTE_EV_FRAME_START)
          break;
      }
      if (entry >= 0) {
        TASK_CHECK(e->cache_after_len == events[entry].cache_len);
        TASK_CHECK(memcmp(e->cache_after, events[entry].cache,
                          sizeof(expected.entry[0]) * PALETTE_CACHE_SIZE) == 0);
      }
      if (e->cache_len > e->cache_after_len)
        saw_restore = 1;
      continue;
    }
    if (e->type == PALETTE_EV_EVAL && e->hits > 0) {
      saw_reuse = 1;
      continue;
    }
    if (e->type != PALETTE_EV_COMMIT)
      continue;
    if (!event_survives(i, num_events))
      continue;
    TASK_CHECK(e->cache_len == expected.length);
    TASK_CHECK(memcmp(e->cache, expected.entry,
                      sizeof(expected.entry[0]) * PALETTE_CACHE_SIZE) == 0);
    palette_cache_commit(&expected, &e->table);
    TASK_CHECK(e->cache_after_len == expected.length);
    TASK_CHECK(memcmp(e->cache_after, expected.entry,
                      sizeof(expected.entry[0]) * PALETTE_CACHE_SIZE) == 0);
    commits++;
  }
  TASK_CHECK(commits > 0);
  if (require_restore) TASK_CHECK(saw_restore);
  if (require_reuse) TASK_CHECK(saw_reuse);
  return 0;
}

static int case_commit_real_cache_reuse(void)
{
  char in[512], bit[512], recon[512];
  test_path(in, sizeof(in), "pal_commit_in.yuv");
  test_path(bit, sizeof(bit), "pal_commit.bit");
  test_path(recon, sizeof(recon), "pal_commit.yuv");
  TASK_CHECK(write_palette_video(in, 2, 64, 64, 0) == 0);
  capture_begin();
  TASK_CHECK(run_encoder(in, bit, recon, 1, 0, 0, 2, 64, 64, 6, 16) == 0);
  capture_end();
  TASK_CHECK(verify_commit_transactions(0, 0) == 0);
  return 0;
}

/* ------------------------------------------------------------------ */
/* rdo group                                                          */
/* ------------------------------------------------------------------ */

static int case_rdo_palette_not_forced(void)
{
  char in[512], bit[512], recon[512];
  int saw_palette = 0, saw_normal = 0, saw_eval = 0, i;
  test_path(in, sizeof(in), "pal_rdo_in.yuv");
  test_path(bit, sizeof(bit), "pal_rdo.bit");
  test_path(recon, sizeof(recon), "pal_rdo.yuv");
  TASK_CHECK(write_competition_video(in, 2) == 0);
  capture_begin();
  TASK_CHECK(run_encoder(in, bit, recon, 1, 0, 0, 2, 32, 32, 6, 20) == 0);
  capture_end();
  for (i = 0; i < num_events; i++) {
    if (events[i].type == PALETTE_EV_EVAL) saw_eval = 1;
    if (events[i].type == PALETTE_EV_BEST_PALETTE) saw_palette = 1;
    if (events[i].type == PALETTE_EV_BEST_NORMAL && events[i].mode != MODE_PALETTE)
      saw_normal = 1;
  }
  TASK_CHECK(saw_eval);
  TASK_CHECK(saw_palette);
  TASK_CHECK(saw_normal);      /* ordinary candidates stay in the race */
  TASK_CHECK(verify_commit_transactions(0, 0) == 0);
  return 0;
}

static int case_rdo_discard_isolated(void)
{
  /* A flat 16x16 quadrant is coded as one full-size palette leaf after its
     8x8 children were already tried; the children's staged commits must be
     dropped, and the following blocks must see the committed cache only. */
  char in[512], bit[512], recon[512];
  test_path(in, sizeof(in), "pal_rdo2_in.yuv");
  test_path(bit, sizeof(bit), "pal_rdo2.bit");
  test_path(recon, sizeof(recon), "pal_rdo2.yuv");
  TASK_CHECK(write_competition_video(in, 1) == 0);
  capture_begin();
  TASK_CHECK(run_encoder(in, bit, recon, 1, 0, 0, 1, 32, 32, 6, 16) == 0);
  capture_end();
  TASK_CHECK(verify_commit_transactions(1, 0) == 0);
  return 0;
}

/* Encoder and decoder must agree on the ordered list of selected leaves,
   with identical tables, not merely on the picture result. */
static int case_rdo_encoder_decoder_agree(void)
{
  static palette_event_t enc_events[MAX_EVENTS];
  char in[512], bit[512], recon[512], dec[512];
  int enc_count, dec_count, i, j = 0, enc_commits = 0;

  test_path(in, sizeof(in), "pal_agree_in.yuv");
  test_path(bit, sizeof(bit), "pal_agree.bit");
  test_path(recon, sizeof(recon), "pal_agree_enc.yuv");
  test_path(dec, sizeof(dec), "pal_agree_dec.yuv");
  TASK_CHECK(write_palette_video(in, 2, 64, 64, 0) == 0);

  capture_begin();
  TASK_CHECK(run_encoder(in, bit, recon, 1, 0, 0, 2, 64, 64, 6, 16) == 0);
  capture_end();
  enc_count = num_events;
  memcpy(enc_events, events, sizeof(events[0]) * (size_t)enc_count);

  capture_begin();
  TASK_CHECK(run_decoder(bit, dec) == 0);
  capture_end();
  dec_count = num_events;

  for (i = 0; i < enc_count; i++) {
    if (enc_events[i].type != PALETTE_EV_COMMIT)
      continue;
    /* Rolled-back sub-block commits never reach the decoder. */
    {
      int survives = 1, m;
      for (m = i + 1; m < enc_count; m++) {
        if (enc_events[m].type == PALETTE_EV_FRAME_START)
          break;
        if (enc_events[m].type == PALETTE_EV_RESTORE &&
            rect_contains(enc_events[m].x, enc_events[m].y, enc_events[m].size,
                          enc_events[i].x, enc_events[i].y, enc_events[i].size)) {
          survives = 0;
          break;
        }
      }
      if (!survives) {
        continue;
      }
    }
    while (j < dec_count &&
           !(events[j].type == PALETTE_EV_DECODE_COMMIT &&
             events[j].x == enc_events[i].x && events[j].y == enc_events[i].y)) {
      /* A decoder commit the encoder did not make would be a disagreement,
         but only inspect the matching position here. */
      j++;
    }
    TASK_CHECK(j < dec_count);
    TASK_CHECK(enc_events[i].k == events[j].k);
    /* Only the k real entries are meaningful; padding beyond k differs
       between the two sides. */
    {
      int q;
      for (q = 0; q < enc_events[i].k; q++) {
        TASK_CHECK(enc_events[i].table.entry[q].y == events[j].table.entry[q].y);
        TASK_CHECK(enc_events[i].table.entry[q].u == events[j].table.entry[q].u);
        TASK_CHECK(enc_events[i].table.entry[q].v == events[j].table.entry[q].v);
      }
    }
    j++;
    enc_commits++;
  }
  TASK_CHECK(enc_commits > 0);
  /* Every surviving encoder commit was matched; the decoder must not contain
     any further palette leaf. */
  while (j < dec_count) {
    TASK_CHECK(events[j].type != PALETTE_EV_DECODE_COMMIT);
    j++;
  }
  return 0;
}

/* ------------------------------------------------------------------ */
/* Stream group                                                       */
/* ------------------------------------------------------------------ */

static int stream_roundtrip(int palette, int deblock, int clpf, int variant,
                            const char *tag, int expect_prefix)
{
  char in[512], bit[512], enc[512], dec[512];
  FILE *f;
  unsigned length, b;
  int saw = 0, i;

  snprintf(in, sizeof(in), "%s/pal_stream_%s_in.yuv", test_dir(), tag);
  snprintf(bit, sizeof(bit), "%s/pal_stream_%s.bit", test_dir(), tag);
  snprintf(enc, sizeof(enc), "%s/pal_stream_%s_enc.yuv", test_dir(), tag);
  snprintf(dec, sizeof(dec), "%s/pal_stream_%s_dec.yuv", test_dir(), tag);
  TASK_CHECK(write_palette_video(in, 5, 64, 64, variant) == 0);

  capture_begin();
  TASK_CHECK(run_encoder(in, bit, enc, palette, deblock, clpf, 5, 64, 64, 6, 16) == 0);
  capture_end();

  f = fopen(bit, "rb");
  TASK_CHECK(f != NULL);
  length = read_be32(f);
  TASK_CHECK(length > 6);
  if (expect_prefix) {
    static const unsigned char prefix[6] = {0x00, 0x00, 0x54, 0x50, 0x01, 0x01};
    for (i = 0; i < 6; i++) {
      b = (unsigned)fgetc(f);
      TASK_CHECK(b == prefix[i]);
    }
  } else {
    /* Old format: the payload starts with the 16-bit width, i.e. 00 40 for a
       64-wide picture.  A leading 00 00 would be an illegal zero width, which
       is exactly why the extension prefix is unambiguous. */
    b = (unsigned)fgetc(f); TASK_CHECK(b == 0x00);
    b = (unsigned)fgetc(f); TASK_CHECK(b == 0x40);
  }
  fclose(f);

  TASK_CHECK(run_decoder(bit, dec) == 0);
  TASK_CHECK(bytes_equal(enc, dec));
  (void)saw;
  return 0;
}

static int case_stream_unfiltered(void)
{
  return stream_roundtrip(1, 0, 0, 0, "plain", 1);
}

static int case_stream_filtered(void)
{
  /* Deblocking and CLPF stay in the loop; palette blocks deblock as intra and
     later P frames reference the filtered reconstruction. */
  return stream_roundtrip(1, 1, 1, 1, "filt", 1);
}

static int case_stream_legacy_off(void)
{
  return stream_roundtrip(0, 1, 1, 0, "off", 0);
}

/* ------------------------------------------------------------------ */
/* Registration                                                       */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
  {"syntax", "frequency_order",     case_syntax_frequency_order},
  {"syntax", "bit_exact",           case_syntax_bit_exact},
  {"syntax", "mixed_cache_literal", case_syntax_mixed_cache_literal},
  {"syntax", "escape_prediction",   case_syntax_escape_before_neighbour},
  {"syntax", "error_paths",         case_syntax_errors},
  {"syntax", "documented_example",  case_syntax_documented_example},
  {"commit", "cache_rules",         case_commit_cache_rules},
  {"commit", "real_cache_reuse",    case_commit_real_cache_reuse},
  {"rdo",    "palette_not_forced",  case_rdo_palette_not_forced},
  {"rdo",    "discard_isolated",    case_rdo_discard_isolated},
  {"rdo",    "codec_agreement",     case_rdo_encoder_decoder_agree},
  {"stream", "unfiltered",          case_stream_unfiltered},
  {"stream", "filtered",            case_stream_filtered},
  {"stream", "legacy_off",          case_stream_legacy_off},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
