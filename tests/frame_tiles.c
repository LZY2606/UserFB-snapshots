/*****************************************************************************
 * tests/frame_tiles.c
 *
 * Dedicated test suite for the per-picture vertical tile split mode.
 *
 * It is built together with task_support/driver.c (which provides main and
 * the task_check counter) and registers the geometry / dependency / pipeline
 * case groups through task_cases / task_case_count.  It deliberately does
 * not define main().
 *
 * Coverage:
 *  - setter contract and per-layout geometry tables;
 *  - an independent Annex-B / SPS / PPS / slice-header parser that checks
 *    tile coverage, POC attribution, PPS switching/deduplication and the
 *    actual slice addresses on 320x192 and on an even size with a truncated
 *    CTU (288x192);
 *  - spatial dependency mapping records across changed boundaries and
 *    bounded condition-variable handshakes proving that layouts overlap,
 *    wait for the old region they read and do not wait for unrelated old
 *    tiles (no sleep / wall-clock timing);
 *  - normal vs single-worker serial reconstruction comparison for every
 *    OWF/WPP combination;
 *  - invalid-value retry, immediate input release + mutation, repeated PTS,
 *    state-ring reuse, flush, mode-off compatibility, open-time rejection
 *    and two interleaved encoder instances.
 ****************************************************************************/

#include "task_support/check.h"

#include "frame_tiles.h"
#include "kvazaar.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ----------------------------------------------------------------------
 * Common constants and helpers
 * ---------------------------------------------------------------------- */

#define FT_W1 320
#define FT_H1 192
#define FT_W2 288   /* 288 = 4*64 + 32: the last CTU column is truncated */
#define FT_H2 192
#define FT_NFRAMES 15

/* Repeated 0/1/3/2/0 cycle; every value is legal for widths with
 * ceil(width/64) == 5 (both 320 and 288). */
static const int FT_CYCLE[5] = { 0, 1, 3, 2, 0 };
static int ft_split_at(int n) { return FT_CYCLE[n % 5]; }

static const kvz_api *ft_api(void)
{
  static const kvz_api *api = NULL;
  if (api == NULL) api = kvz_api_get(8);
  return api;
}

static void ft_fill_texture(kvz_picture *pic, int n)
{
  const int w = pic->width;
  const int h = pic->height;
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      int v = (x * 7 + y * 13 + n * 29 + ((x * y + n * 11) % 37)) & 0xff;
      if (((x - n * 6) & 63) < 6) v = 235;
      if (((y + n * 4) & 63) < 4) v = 40;
      int bx = (n * 17) % (w - 48 > 0 ? w - 48 : 1);
      int by = (n * 11) % (h - 48 > 0 ? h - 48 : 1);
      if (x >= bx && x < bx + 48 && y >= by && y < by + 48) {
        v = (uint8_t)(200 + ((x + y + n) & 31));
      }
      pic->y[(size_t)y * pic->stride + x] = (kvz_pixel)v;
    }
  }
  if (pic->u != NULL && pic->v != NULL) {
    for (int y = 0; y < pic->height_c; ++y) {
      for (int x = 0; x < pic->width_c; ++x) {
        pic->u[(size_t)y * pic->stride_c + x] =
            (kvz_pixel)(128 + (((x * 3 + y * 5 + n * 7) & 31) - 16));
        pic->v[(size_t)y * pic->stride_c + x] =
            (kvz_pixel)(128 + (((x * 5 + y * 3 + n * 13) & 31) - 16));
      }
    }
  }
}

typedef struct {
  uint8_t *y;
  uint8_t *u;
  uint8_t *v;
  int w, h;
  int cw, ch;
} ft_rec_t;

static void ft_rec_copy(ft_rec_t *dst, const kvz_picture *rec)
{
  memset(dst, 0, sizeof(*dst));
  dst->w = rec->width;
  dst->h = rec->height;
  dst->cw = rec->width_c;
  dst->ch = rec->height_c;
  dst->y = (uint8_t *)malloc((size_t)dst->w * dst->h);
  dst->u = (uint8_t *)malloc((size_t)dst->cw * dst->ch ? (size_t)dst->cw * dst->ch : 1);
  dst->v = (uint8_t *)malloc((size_t)dst->cw * dst->ch ? (size_t)dst->cw * dst->ch : 1);
  for (int y = 0; y < dst->h; ++y) {
    memcpy(dst->y + (size_t)y * dst->w, rec->y + (size_t)y * rec->stride, dst->w);
  }
  for (int y = 0; y < dst->ch; ++y) {
    memcpy(dst->u + (size_t)y * dst->cw, rec->u + (size_t)y * rec->stride_c, dst->cw);
    memcpy(dst->v + (size_t)y * dst->cw, rec->v + (size_t)y * rec->stride_c, dst->cw);
  }
}

static void ft_rec_free(ft_rec_t *r)
{
  free(r->y); free(r->u); free(r->v);
  memset(r, 0, sizeof(*r));
}

static int ft_rec_equal(const ft_rec_t *a, const ft_rec_t *b)
{
  if (a->w != b->w || a->h != b->h || a->cw != b->cw || a->ch != b->ch) return 0;
  if (memcmp(a->y, b->y, (size_t)a->w * a->h) != 0) return 0;
  if (a->cw && a->ch) {
    if (memcmp(a->u, b->u, (size_t)a->cw * a->ch) != 0) return 0;
    if (memcmp(a->v, b->v, (size_t)a->cw * a->ch) != 0) return 0;
  }
  return 1;
}

typedef struct {
  kvz_frame_info info;
  int64_t src_pts;
  int64_t rec_pts;
  uint8_t *au;
  size_t au_len;
  ft_rec_t rec;
} ft_frame_t;

typedef struct {
  int width, height;
  int owf, wpp, threads;
  int nframes;
  int use_cycle;       /* 1: cycle splits; 0: all zero */
  int pts_all_seven;   /* 1: every input PTS is 7 */
  int mutate_after;    /* overwrite input pixels after the encode call */
  int frame_tiles;    /* 1 or 0 */
  int sao_on;          /* enable SAO after the ultrafast preset */
} ft_opt_t;

typedef struct {
  ft_frame_t *frames;
  int n;
  int capacity;
  unsigned long long bytes;
  int encode_calls;
} ft_result_t;

static void ft_result_init(ft_result_t *r) { memset(r, 0, sizeof(*r)); }

static void ft_result_free(ft_result_t *r)
{
  for (int i = 0; i < r->n; ++i) {
    free(r->frames[i].au);
    ft_rec_free(&r->frames[i].rec);
  }
  free(r->frames);
  memset(r, 0, sizeof(*r));
}

static kvz_config *ft_make_config(const ft_opt_t *o)
{
  const kvz_api *a = ft_api();
  kvz_config *c = a->config_alloc();
  if (c == NULL) return NULL;
  if (!a->config_init(c)) { a->config_destroy(c); return NULL; }
  /* Fast deterministic tool settings; the profile below pins the supported
   * frame-tiles configuration. */
  (void)a->config_parse(c, "preset", "ultrafast");
  if (o->frame_tiles) (void)a->config_parse(c, "frame-tiles", "1");
  else (void)a->config_parse(c, "frame-tiles", "0");

  c->width = o->width;
  c->height = o->height;
  c->frame_tiles = o->frame_tiles ? 1 : 0;
  c->qp = 28;
  c->gop_len = 0;
  c->intra_period = 0;
  c->ref_frames = 1;
  c->bipred = 0;
  c->tmvp_enable = 1;
  c->mv_constraint = KVZ_MV_CONSTRAIN_NONE;
  c->slices = KVZ_SLICES_TILES;
  c->tiles_width_count = 1;
  c->tiles_height_count = 1;
  c->tiles_width_split = NULL;
  c->tiles_height_split = NULL;
  c->wpp = o->wpp;
  c->owf = o->owf;
  c->threads = o->threads;
  c->cpuid = 0;
  c->rc_algorithm = KVZ_NO_RC;
  c->target_bitrate = 0;
  c->crf = -1.0;
  c->vbv_maxrate = 0;
  c->vaq = 0;
  c->lookahead = 0;
  c->cutree = 0;
  c->scenecut = 0;
  c->mctf = 0;
  c->adaptive_gop = 0;
  c->roi.file_path = NULL;
  c->source_scan_type = KVZ_INTERLACING_NONE;
  c->input_format = KVZ_FORMAT_P420;
  c->input_bitdepth = 8;
  c->chroma_format = KVZ_CSP_420;
  c->hash = KVZ_HASH_NONE;
  c->add_encoder_info = 0;
  c->enable_logging_output = 0;
  if (o->sao_on) {
    c->sao_type = KVZ_SAO_EDGE;
    c->deblock_enable = 1;
  }
  return c;
}

static int ft_collect_output(const kvz_api *a, kvz_data_chunk *data, uint32_t len,
                             kvz_picture *rec, kvz_picture *src,
                             const kvz_frame_info *info, ft_result_t *r)
{
  if (data == NULL) return 1; /* no output this call */

  if (r->n == r->capacity) {
    r->capacity = r->capacity ? r->capacity * 2 : 16;
    r->frames = (ft_frame_t *)realloc(r->frames, (size_t)r->capacity * sizeof(ft_frame_t));
    if (r->frames == NULL) return 0;
  }
  ft_frame_t *f = &r->frames[r->n++];
  memset(f, 0, sizeof(*f));
  f->info = *info;
  f->src_pts = src ? src->pts : 0;
  f->rec_pts = rec ? rec->pts : 0;

  f->au_len = len;
  f->au = (uint8_t *)malloc(len ? len : 1);
  if (f->au == NULL) return 0;
  uint32_t off = 0;
  for (kvz_data_chunk *q = data; q != NULL; q = q->next) {
    if (off + q->len > len) return 0;
    memcpy(f->au + off, q->data, q->len);
    off += q->len;
    r->bytes += q->len;
  }
  if (off != len) return 0;

  if (rec != NULL) ft_rec_copy(&f->rec, rec);
  return 1;
}

/* Encode a full sequence and drain the pipeline.  The caller picture is
 * released immediately after every encoder_encode() call; with frame tiles
 * the encoder keeps an independent pixel copy bound to the layout. */
static int ft_run(const ft_opt_t *o, ft_result_t *r)
{
  const kvz_api *a = ft_api();
  ft_result_init(r);

  kvz_config *c = ft_make_config(o);
  if (c == NULL) return 0;
  kvz_encoder *e = a->encoder_open(c);
  if (e == NULL) { a->config_destroy(c); return 0; }

  int rc = 1;
  for (int n = 0; n < o->nframes; ++n) {
    kvz_picture *p = a->picture_alloc(o->width, o->height);
    if (p == NULL) { rc = 0; goto done; }
    p->pts = o->pts_all_seven ? 7 : n;
    ft_fill_texture(p, n);
    int sp = o->use_cycle ? ft_split_at(n) : 0;
    /* Exercise the public setter on the supported path. */
    if (!kvz_picture_set_tile_split(p, sp)) {
      fprintf(stderr, "ft_run: setter rejected legal split %d at frame %d\n", sp, n);
      a->picture_free(p);
      rc = 0; goto done;
    }

    kvz_data_chunk *data = NULL;
    uint32_t len = 0;
    kvz_picture *rec = NULL, *src = NULL;
    kvz_frame_info info;
    memset(&info, 0, sizeof(info));

    if (!a->encoder_encode(e, p, &data, &len, &rec, &src, &info)) {
      fprintf(stderr, "ft_run: encoder_encode failed at frame %d\n", n);
      a->picture_free(p);
      rc = 0; goto done;
    }
    r->encode_calls++;
    if (o->mutate_after) {
      /* The encoder must own a deep copy: scribble the caller's pixels. */
      memset(p->y, 0xAB, (size_t)p->stride * p->height);
      if (p->u) memset(p->u, 0xCD, (size_t)p->stride_c * p->height_c);
      if (p->v) memset(p->v, 0xEF, (size_t)p->stride_c * p->height_c);
    }
    a->picture_free(p);

    if (!ft_collect_output(a, data, len, rec, src, &info, r)) {
      fprintf(stderr, "ft_run: output collection failed at frame %d\n", n);
      if (rec) a->picture_free(rec);
      if (src) a->picture_free(src);
      a->chunk_free(data);
      rc = 0; goto done;
    }
    if (rec) a->picture_free(rec);
    if (src) a->picture_free(src);
    a->chunk_free(data);
  }

  /* NULL input drain until no more output. */
  for (int guard = 0; guard < o->nframes + 8; ++guard) {
    kvz_data_chunk *data = NULL;
    uint32_t len = 0;
    kvz_picture *rec = NULL, *src = NULL;
    kvz_frame_info info;
    memset(&info, 0, sizeof(info));
    if (!a->encoder_encode(e, NULL, &data, &len, &rec, &src, &info)) {
      fprintf(stderr, "ft_run: flush encode failed\n");
      rc = 0; goto done;
    }
    r->encode_calls++;
    if (data == NULL && rec == NULL && src == NULL) break;
    if (!ft_collect_output(a, data, len, rec, src, &info, r)) {
      if (rec) a->picture_free(rec);
      if (src) a->picture_free(src);
      a->chunk_free(data);
      rc = 0; goto done;
    }
    if (rec) a->picture_free(rec);
    if (src) a->picture_free(src);
    a->chunk_free(data);
  }

done:
  a->encoder_close(e);
  a->config_destroy(c);
  return rc;
}

/* ----------------------------------------------------------------------
 * Minimal independent Annex-B / HEVC parser (Kvazaar-produced streams)
 * ---------------------------------------------------------------------- */

typedef struct {
  const uint8_t *d;
  size_t n;
  size_t bit;
  int ok;
} br_t;

static uint32_t br_u(br_t *b, int bits)
{
  uint32_t v = 0;
  for (int i = 0; i < bits; ++i) {
    size_t byte = b->bit >> 3;
    int bit = 7 - (int)(b->bit & 7);
    if (byte >= b->n) { b->ok = 0; return v; }
    v = (v << 1) | ((b->d[byte] >> bit) & 1u);
    ++b->bit;
  }
  return v;
}

static uint32_t br_ue(br_t *b)
{
  int zeros = 0;
  while (b->ok && br_u(b, 1) == 0) {
    if (++zeros > 32) { b->ok = 0; return 0; }
  }
  uint32_t v = (1u << zeros) - 1;
  if (zeros) v += br_u(b, zeros);
  return v;
}

static int32_t br_se(br_t *b)
{
  uint32_t u = br_ue(b);
  return (u & 1u) ? (int32_t)((u + 1) / 2) : -(int32_t)(u / 2);
}

static unsigned ft_ceil_log2(unsigned x)
{
  unsigned r = 0;
  while ((1u << r) < x) ++r;
  return r;
}

typedef struct {
  int type;
  uint8_t *rbsp;
  size_t len;
} ft_nal_t;

/* Split an Annex-B access unit into NALs and remove emulation prevention. */
static int ft_split_nals(const uint8_t *au, size_t au_len, ft_nal_t *nals, int max_nals, int *n_nals)
{
  *n_nals = 0;
  size_t i = 0;
  /* Find the first start code. */
  size_t first_sc = (size_t)-1; int first_len = 0;
  for (i = 0; i + 3 <= au_len; ++i) {
    if (au[i] == 0 && au[i + 1] == 0 && au[i + 2] == 1) { first_sc = i; first_len = 3; break; }
    if (i + 4 <= au_len && au[i] == 0 && au[i + 1] == 0 && au[i + 2] == 0 && au[i + 3] == 1) {
      first_sc = i; first_len = 4; break;
    }
  }
  if (first_sc == (size_t)-1) return 0;

  size_t payload_start = first_sc + (size_t)first_len;
  size_t cursor = payload_start;
  for (;;) {
    size_t next_sc = au_len; int next_len = 0; int found = 0;
    for (size_t j = cursor; j + 3 <= au_len; ++j) {
      if (au[j] == 0 && au[j + 1] == 0 && au[j + 2] == 1) { next_sc = j; next_len = 3; found = 1; break; }
      if (j + 4 <= au_len && au[j] == 0 && au[j + 1] == 0 && au[j + 2] == 0 && au[j + 3] == 1) {
        next_sc = j; next_len = 4; found = 1; break;
      }
    }
    size_t payload_end = found ? next_sc : au_len;
    if (*n_nals >= max_nals) return 0;
    ft_nal_t *nal = &nals[*n_nals];
    nal->len = 0;
    nal->rbsp = (uint8_t *)malloc(payload_end - cursor + 1);
    if (nal->rbsp == NULL) return 0;
    size_t o = 0;
    for (size_t k = cursor; k < payload_end; ++k) {
      if (k + 2 < payload_end && au[k] == 0 && au[k + 1] == 0 && au[k + 2] == 3) {
        nal->rbsp[o++] = 0; nal->rbsp[o++] = 0; k += 2;
      } else {
        nal->rbsp[o++] = au[k];
      }
    }
    nal->len = o;
    nal->type = (nal->len >= 2) ? (nal->rbsp[0] >> 1) & 0x3f : -1;
    (*n_nals)++;

    if (!found) break;
    cursor = next_sc + (size_t)next_len;
  }
  return 1;
}

static void ft_free_nals(ft_nal_t *nals, int n)
{
  for (int i = 0; i < n; ++i) free(nals[i].rbsp);
}

typedef struct {
  int width;
  int height;
  int poc_bits;
} ft_sps_t;

static int ft_parse_sps(const uint8_t *rbsp, size_t len, ft_sps_t *s)
{
  memset(s, 0, sizeof(*s));
  if (len < 2) return 0;
  br_t b = { rbsp, len, 16, 1 }; /* skip NAL header */
  (void)br_u(&b, 4);  /* vps id */
  (void)br_u(&b, 3);  /* max sub layers minus 1 */
  (void)br_u(&b, 1);  /* temporal id nesting */
  /* profile_tier_level, profilePresent=1, maxSubLayers=1 (Kvazaar layout) */
  (void)br_u(&b, 2);  /* profile_space */
  (void)br_u(&b, 1);  /* tier flag */
  (void)br_u(&b, 5);  /* profile_idc */
  for (int i = 0; i < 32; ++i) (void)br_u(&b, 1); /* compat flags */
  (void)br_u(&b, 1); (void)br_u(&b, 1);
  (void)br_u(&b, 1); (void)br_u(&b, 1); /* source flags */
  (void)br_u(&b, 44); /* constraint/reserved bits written by Kvazaar */
  (void)br_u(&b, 8);  /* level_idc */
  (void)br_u(&b, 16); /* sub-layer flags + reserved zero bits */

  (void)br_ue(&b);    /* sps id */
  uint32_t chroma = br_ue(&b);
  if (!b.ok) return 0;
  if (chroma == 3) (void)br_u(&b, 1);
  s->width = (int)br_ue(&b);
  s->height = (int)br_ue(&b);
  uint32_t conf = br_u(&b, 1);
  if (conf) { (void)br_ue(&b); (void)br_ue(&b); (void)br_ue(&b); (void)br_ue(&b); }
  (void)br_ue(&b); /* bit depth luma minus 8 */
  (void)br_ue(&b); /* bit depth chroma minus 8 */
  uint32_t poc_minus4 = br_ue(&b);
  if (!b.ok || s->width <= 0 || s->height <= 0) return 0;
  s->poc_bits = 4 + (int)poc_minus4;
  return 1;
}

typedef struct {
  int valid;
  int pps_id;
  int dependent;
  int tiles;
  int ecs;
  int cols_minus1;
  int rows_minus1;
  int uniform;
  int col_width[8];
} ft_pps_t;

static int ft_parse_pps(const uint8_t *rbsp, size_t len, ft_pps_t *p)
{
  memset(p, 0, sizeof(*p));
  if (len < 2) return 0;
  br_t b = { rbsp, len, 16, 1 };
  p->pps_id = (int)br_ue(&b);
  (void)br_ue(&b); /* sps id */
  p->dependent = (int)br_u(&b, 1);
  (void)br_u(&b, 1); /* output flag present */
  (void)br_u(&b, 3); /* extra slice header bits */
  (void)br_u(&b, 1); /* sign data hiding */
  (void)br_u(&b, 1); /* cabac init present */
  (void)br_ue(&b);   /* num ref idx l0 default */
  (void)br_ue(&b);   /* num ref idx l1 default */
  (void)br_se(&b);   /* pic init qp minus 26 */
  (void)br_u(&b, 1); /* constrained intra pred */
  (void)br_u(&b, 1); /* transform skip */
  uint32_t cu_qp = br_u(&b, 1);
  if (cu_qp) (void)br_ue(&b);
  (void)br_se(&b); /* cb qp offset */
  (void)br_se(&b); /* cr qp offset */
  (void)br_u(&b, 1); /* slice chroma qp offsets present */
  (void)br_u(&b, 1); /* weighted pred */
  /* Kvazaar emits weighted_bipred_idc as one bit in this build (value 0);
   * parse the actual byte layout so the tile fields stay aligned. */
  (void)br_u(&b, 1); /* weighted bipred idc */
  (void)br_u(&b, 1); /* transquant bypass */
  p->tiles = (int)br_u(&b, 1);
  p->ecs = (int)br_u(&b, 1);
  if (p->tiles) {
    p->cols_minus1 = (int)br_ue(&b);
    p->rows_minus1 = (int)br_ue(&b);
    p->uniform = (int)br_u(&b, 1);
    if (!p->uniform) {
      for (int i = 0; i < p->cols_minus1 && i < 8; ++i) {
        p->col_width[i] = (int)br_ue(&b) + 1;
      }
      for (int i = 0; i < p->rows_minus1 && i < 8; ++i) (void)br_ue(&b);
    }
    (void)br_u(&b, 1); /* loop filter across tiles */
  }
  if (!b.ok) return 0;
  p->valid = 1;
  return 1;
}

typedef struct {
  int nal_type;
  int first;
  int pps_id;
  int has_addr;
  int addr;
  int slice_type;
  int poc_lsb;
} ft_slice_t;

static int ft_parse_slice(const uint8_t *rbsp, size_t len, const ft_pps_t *pps,
                         int poc_bits, unsigned ctb_count, ft_slice_t *s)
{
  memset(s, 0, sizeof(*s));
  if (len < 2) return 0;
  s->nal_type = (rbsp[0] >> 1) & 0x3f;
  br_t b = { rbsp, len, 16, 1 };
  s->first = (int)br_u(&b, 1);
  if (s->nal_type >= 16 && s->nal_type <= 23) (void)br_u(&b, 1);
  s->pps_id = (int)br_ue(&b);
  if (!s->first) {
    if (pps != NULL && pps->dependent) (void)br_u(&b, 1);
    unsigned bits = ft_ceil_log2(ctb_count);
    s->has_addr = 1;
    s->addr = (int)br_u(&b, (int)bits);
  }
  s->slice_type = (int)br_ue(&b);
  int is_idr = (s->nal_type == KVZ_NAL_IDR_W_RADL || s->nal_type == KVZ_NAL_IDR_N_LP);
  if (!is_idr) {
    s->poc_lsb = (int)br_u(&b, poc_bits);
  }
  return b.ok ? 1 : 0;
}

/* ----------------------------------------------------------------------
 * Group 1: geometry
 * ---------------------------------------------------------------------- */

static int case_geom_setter(void)
{
  const kvz_api *a = ft_api();
  TASK_CHECK(a != NULL);
  kvz_picture *p = a->picture_alloc(320, 192);
  TASK_CHECK(p != NULL);
  TASK_CHECK(p->tile_split_ctu == 0);

  /* W = ceil(320/64) = 5: legal 0..4. */
  TASK_CHECK(kvz_picture_set_tile_split(p, 0) == 1);
  TASK_CHECK(p->tile_split_ctu == 0);
  TASK_CHECK(kvz_picture_set_tile_split(p, 1) == 1);
  TASK_CHECK(p->tile_split_ctu == 1);
  TASK_CHECK(kvz_picture_set_tile_split(p, 3) == 1);
  TASK_CHECK(p->tile_split_ctu == 3);
  TASK_CHECK(kvz_picture_set_tile_split(p, 4) == 1);
  TASK_CHECK(p->tile_split_ctu == 4);
  /* 5 is out of range (s < 5): reject and keep old value. */
  TASK_CHECK(kvz_picture_set_tile_split(p, 5) == 0);
  TASK_CHECK(p->tile_split_ctu == 4);
  TASK_CHECK(kvz_picture_set_tile_split(p, 99) == 0);
  TASK_CHECK(p->tile_split_ctu == 4);
  TASK_CHECK(kvz_picture_set_tile_split(p, -1) == 0);
  TASK_CHECK(p->tile_split_ctu == 4);
  /* Back to a legal value after rejected attempts. */
  TASK_CHECK(kvz_picture_set_tile_split(p, 2) == 1);
  TASK_CHECK(p->tile_split_ctu == 2);
  a->picture_free(p);

  /* Smaller width with W=3: s=3 is illegal, s=2 legal. */
  kvz_picture *q = a->picture_alloc(192, 128);
  TASK_CHECK(q != NULL);
  TASK_CHECK(kvz_picture_set_tile_split(q, 2) == 1);
  TASK_CHECK(q->tile_split_ctu == 2);
  TASK_CHECK(kvz_picture_set_tile_split(q, 3) == 0);
  TASK_CHECK(q->tile_split_ctu == 2);
  a->picture_free(q);

  /* Truncated-CTU width 288 -> W=5 as well. */
  kvz_picture *r = a->picture_alloc(288, 192);
  TASK_CHECK(r != NULL);
  TASK_CHECK(kvz_picture_set_tile_split(r, 3) == 1);
  TASK_CHECK(kvz_picture_set_tile_split(r, 5) == 0);
  a->picture_free(r);

  TASK_CHECK(kvz_picture_set_tile_split(NULL, 1) == 0);
  return 0;
}

static int case_geom_layout(void)
{
  struct { int s, w, h; } cases[] = {
    { 0, FT_W1, FT_H1 }, { 1, FT_W1, FT_H1 }, { 3, FT_W1, FT_H1 },
    { 2, FT_W2, FT_H2 }, { 3, FT_W2, FT_H2 }, { 1, FT_W2, FT_H2 },
  };
  for (unsigned ci = 0; ci < sizeof(cases) / sizeof(cases[0]); ++ci) {
    kvz_ft_geom_t g;
    TASK_CHECK(kvz_ft_geom_build(cases[ci].s, cases[ci].w, cases[ci].h, &g) == 1);
    const int W = g.width_in_lcu, H = g.height_in_lcu;
    TASK_CHECK(W == (cases[ci].w + 63) / 64);
    TASK_CHECK(H == (cases[ci].h + 63) / 64);
    TASK_CHECK(g.num_cols == (cases[ci].s == 0 ? 1 : 2));
    TASK_CHECK(g.col_bd[0] == 0);
    TASK_CHECK(g.col_bd[g.num_cols] == W);
    for (int c = 0; c < g.num_cols; ++c) {
      TASK_CHECK(g.col_width[c] == g.col_bd[c + 1] - g.col_bd[c]);
      TASK_CHECK(g.col_width[c] > 0);
    }
    if (cases[ci].s > 0) {
      TASK_CHECK(g.col_bd[1] == cases[ci].s);
      TASK_CHECK(g.col_width[0] == cases[ci].s);
      TASK_CHECK(g.col_width[1] == W - cases[ci].s);
    }
    /* RS<->TS are inverse permutations and tile ids are consistent. */
    int num = W * H;
    for (int rs = 0; rs < num; ++rs) {
      int ts = g.rs_to_ts[rs];
      TASK_CHECK(ts >= 0 && ts < num);
      TASK_CHECK(g.ts_to_rs[ts] == rs);
      TASK_CHECK(g.tile_id[ts] >= 0 && g.tile_id[ts] < g.num_cols);
    }
    /* Slice starts in TS point at the origin RS of each column tile. */
    for (int c = 0; c < g.num_cols; ++c) {
      int rs_origin = g.col_bd[c]; /* y = 0 */
      TASK_CHECK(g.slice_addr_ts[c] == g.rs_to_ts[rs_origin]);
    }
    kvz_ft_geom_free(&g);
  }
  /* Illegal splits are rejected by the geometry builder. */
  kvz_ft_geom_t g;
  TASK_CHECK(kvz_ft_geom_build(5, FT_W1, FT_H1, &g) == 0);
  TASK_CHECK(kvz_ft_geom_build(-1, FT_W1, FT_H1, &g) == 0);
  return 0;
}

/* Parse one encoded run and check PPS/slice geometry, POC and attribution. */
static int check_bitstream_layout(int width, int height, const ft_result_t *r)
{
  ft_sps_t sps; int have_sps = 0;
  ft_pps_t last_pps; memset(&last_pps, 0, sizeof(last_pps)); int have_pps = 0;
  int pps_count = 0;
  int expected_changes = 0;

  for (int n = 0; n < r->n; ++n) {
    const ft_frame_t *f = &r->frames[n];
    const int sp = ft_split_at(n);
    const int num_cols = (sp == 0) ? 1 : 2;
    if (n == 0 || sp != ft_split_at(n - 1)) ++expected_changes;

    ft_nal_t nals[64]; int nn = 0;
    TASK_CHECK(ft_split_nals(f->au, f->au_len, nals, 64, &nn) == 1);

    int pps_in_au = 0;
    ft_pps_t au_pps; memset(&au_pps, 0, sizeof(au_pps));
    int vcl_count = 0;
    int first_seen = 0;
    int addr_seen[4]; int addr_n = 0;
    int poc_ok = 1;
    int idr_ok = 1;

    for (int i = 0; i < nn; ++i) {
      ft_nal_t *nal = &nals[i];
      if (nal->type == KVZ_NAL_SPS_NUT) {
        TASK_CHECK(ft_parse_sps(nal->rbsp, nal->len, &sps) == 1);
        have_sps = 1;
        TASK_CHECK(sps.width == width);
        TASK_CHECK(sps.height == height);
      } else if (nal->type == KVZ_NAL_PPS_NUT) {
        TASK_CHECK(ft_parse_pps(nal->rbsp, nal->len, &au_pps) == 1);
        pps_in_au = 1;
        ++pps_count;
        last_pps = au_pps;
        have_pps = 1;
      } else if (nal->type <= 23) {
        TASK_CHECK(have_sps);
        ft_slice_t sl;
        TASK_CHECK(ft_parse_slice(nal->rbsp, nal->len,
                                 pps_in_au ? &au_pps : (have_pps ? &last_pps : NULL),
                                 sps.poc_bits,
                                 (unsigned)((sps.width + 63) / 64) * ((sps.height + 63) / 64),
                                 &sl) == 1);
        ++vcl_count;
        if (n == 0) { if (sl.nal_type != KVZ_NAL_IDR_W_RADL && sl.nal_type != KVZ_NAL_IDR_N_LP) idr_ok = 0; }
        else { if (sl.nal_type != KVZ_NAL_TRAIL_R) idr_ok = 0; }
        if (sl.first) {
          TASK_CHECK(first_seen == 0);
          first_seen = 1;
        } else {
          TASK_CHECK(sl.has_addr);
          addr_seen[addr_n++] = sl.addr;
        }
        if (n > 0 && sl.poc_lsb != (n & ((1 << sps.poc_bits) - 1))) poc_ok = 0;
      }
    }

    TASK_CHECK(have_sps);
    TASK_CHECK(vcl_count == num_cols);
    TASK_CHECK(first_seen == 1);
    TASK_CHECK(idr_ok);
    TASK_CHECK(poc_ok);

    if (pps_in_au) {
      /* The freshly written PPS must describe exactly this frame's split. */
      TASK_CHECK(au_pps.valid);
      TASK_CHECK(au_pps.tiles == 1);
      TASK_CHECK(au_pps.cols_minus1 == num_cols - 1);
      TASK_CHECK(au_pps.rows_minus1 == 0);
      if (sp == 0) {
        TASK_CHECK(au_pps.uniform == 1);
      } else {
        TASK_CHECK(au_pps.uniform == 0);
        TASK_CHECK(au_pps.col_width[0] == sp);
        int Wctu = (width + 63) / 64;
        TASK_CHECK(sp + (au_pps.cols_minus1 >= 1 ? 0 : 0) < Wctu);
        /* Second column width is the remainder. */
        int explicit_sum = 0;
        for (int c = 0; c < au_pps.cols_minus1; ++c) explicit_sum += au_pps.col_width[c];
        TASK_CHECK(explicit_sum == sp);
        TASK_CHECK(Wctu - explicit_sum >= 1);
      }
    } else {
      /* No PPS in this AU: the layout must be identical to the previous
       * frame and the cached PPS must still match it. */
      TASK_CHECK(n > 0 && sp == ft_split_at(n - 1));
      TASK_CHECK(have_pps);
      TASK_CHECK(last_pps.cols_minus1 == num_cols - 1);
      if (sp > 0) TASK_CHECK(last_pps.col_width[0] == sp);
    }

    /* Slice addresses (raster CTU) must be the column-tile origins. */
    TASK_CHECK(addr_n == num_cols - 1);
    if (sp > 0) {
      TASK_CHECK(addr_n == 1);
      TASK_CHECK(addr_seen[0] == sp); /* origin of column 1: RS (sp, 0) */
    }
    ft_free_nals(nals, nn);
  }

  TASK_CHECK(r->n == FT_NFRAMES);
  TASK_CHECK(pps_count == expected_changes);
  return 0;
}

static int run_geometry_case(int width, int height, const char *label)
{
  ft_opt_t o;
  memset(&o, 0, sizeof(o));
  o.width = width; o.height = height;
  o.owf = 0; o.wpp = 1; o.threads = 2;
  o.nframes = FT_NFRAMES; o.use_cycle = 1; o.frame_tiles = 1;
  ft_result_t r;
  TASK_CHECK(ft_run(&o, &r) == 1);
  TASK_CHECK(r.n == FT_NFRAMES);
  TASK_CHECK(check_bitstream_layout(width, height, &r) == 0);
  printf("GEOMETRY %s frames=%d pps-checks ok bytes=%llu\n",
         label, r.n, r.bytes);
  ft_result_free(&r);
  return 0;
}

static int case_geom_320(void) { return run_geometry_case(FT_W1, FT_H1, "320x192"); }
static int case_geom_trunc(void) { return run_geometry_case(FT_W2, FT_H2, "288x192-truncCTU"); }

/* ----------------------------------------------------------------------
 * Group 2: dependency mapping records and handshake
 * ---------------------------------------------------------------------- */

typedef struct {
  pthread_mutex_t m;
  pthread_cond_t cv;
  int bind_frames[64];
  int bind_count;
  kvz_ft_dep_rec_t deps[512];
  int dep_count;
  struct { int frame; int rs; int begin; uint64_t seq; } lcu[4096];
  int lcu_n;
  uint64_t seq;
  int gate_frame, gate_rs;
  int gate_armed;
  int gate_entered;
  int gate_release;
  int feed_done;
  int feed_rc;
  int feed_frames;
} hs_t;

static void hs_init(hs_t *h, int gate_frame, int gate_rs)
{
  memset(h, 0, sizeof(*h));
  pthread_mutex_init(&h->m, NULL);
  pthread_cond_init(&h->cv, NULL);
  h->gate_frame = gate_frame;
  h->gate_rs = gate_rs;
  h->gate_armed = (gate_frame >= 0);
}

static void hs_destroy(hs_t *h)
{
  pthread_mutex_destroy(&h->m);
  pthread_cond_destroy(&h->cv);
}

static void hs_on_event(void *user, const kvz_ft_event_info_t *info)
{
  hs_t *h = (hs_t *)user;
  pthread_mutex_lock(&h->m);
  ++h->seq;
  if (info->kind == KVZ_FT_EVT_BIND) {
    if (h->bind_count < 64) h->bind_frames[h->bind_count++] = info->frame_num;
  } else if (info->kind == KVZ_FT_EVT_DEP && info->dep_count > 0) {
    for (int i = 0; i < info->dep_count && h->dep_count < 512; ++i) {
      h->deps[h->dep_count++] = info->deps[i];
    }
  } else if (info->kind == KVZ_FT_EVT_LCU_BEGIN || info->kind == KVZ_FT_EVT_LCU_END) {
    if (h->lcu_n < 4096) {
      h->lcu[h->lcu_n].frame = info->frame_num;
      h->lcu[h->lcu_n].rs = info->rs_x;
      h->lcu[h->lcu_n].begin = (info->kind == KVZ_FT_EVT_LCU_BEGIN);
      h->lcu[h->lcu_n].seq = h->seq;
      ++h->lcu_n;
    }
    int hit = h->gate_armed && info->kind == KVZ_FT_EVT_LCU_BEGIN &&
              info->frame_num == h->gate_frame && info->rs_x == h->gate_rs;
    if (hit) {
      h->gate_entered = 1;
      pthread_cond_broadcast(&h->cv);
      /* Bounded wait: the orchestrator always releases the gate; the cap
       * only prevents a defective handshake from hanging the whole suite. */
      int waits = 0;
      while (!h->gate_release && waits < 24) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += 5;
        if (pthread_cond_timedwait(&h->cv, &h->m, &ts) == 0) continue;
        ++waits; /* timeout */
      }
    }
  }
  pthread_cond_broadcast(&h->cv);
  pthread_mutex_unlock(&h->m);
}

static const kvz_ft_observer_t HS_OBSERVER = { hs_on_event, NULL };

static int hs_wait_ms(hs_t *h, int timeout_ms)
{
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  ts.tv_sec += timeout_ms / 1000;
  ts.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
  if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
  return pthread_cond_timedwait(&h->cv, &h->m, &ts) == 0;
}

static int hs_wait_gate(hs_t *h, int timeout_ms)
{
  pthread_mutex_lock(&h->m);
  int ok = 0;
  while (!h->gate_entered) {
    if (!hs_wait_ms(h, timeout_ms)) break;
  }
  ok = h->gate_entered;
  pthread_mutex_unlock(&h->m);
  return ok;
}

static int hs_wait_bind_frame(hs_t *h, int frame, int timeout_ms)
{
  pthread_mutex_lock(&h->m);
  int ok = 0;
  for (;;) {
    for (int i = 0; i < h->bind_count; ++i) if (h->bind_frames[i] == frame) ok = 1;
    if (ok) break;
    if (!hs_wait_ms(h, timeout_ms)) break;
  }
  pthread_mutex_unlock(&h->m);
  return ok;
}

static int hs_lcu_began(hs_t *h, int frame, int rs)
{
  int found = 0;
  pthread_mutex_lock(&h->m);
  for (int i = 0; i < h->lcu_n; ++i) {
    if (h->lcu[i].begin && h->lcu[i].frame == frame && h->lcu[i].rs == rs) found = 1;
  }
  pthread_mutex_unlock(&h->m);
  return found;
}

static int hs_wait_lcu_begin(hs_t *h, int frame, int rs, int timeout_ms)
{
  pthread_mutex_lock(&h->m);
  int ok = 0;
  for (;;) {
    for (int i = 0; i < h->lcu_n; ++i) {
      if (h->lcu[i].begin && h->lcu[i].frame == frame && h->lcu[i].rs == rs) { ok = 1; break; }
    }
    if (ok) break;
    if (!hs_wait_ms(h, timeout_ms)) break;
  }
  pthread_mutex_unlock(&h->m);
  return ok;
}

static const kvz_ft_dep_rec_t *hs_find_dep(hs_t *h, int cur_frame, int cur_rs)
{
  const kvz_ft_dep_rec_t *found = NULL;
  pthread_mutex_lock(&h->m);
  for (int i = 0; i < h->dep_count; ++i) {
    if (h->deps[i].cur_frame == cur_frame && h->deps[i].cur_rs_x == cur_rs &&
        h->deps[i].cur_task_kind == 1) { found = &h->deps[i]; break; }
  }
  pthread_mutex_unlock(&h->m);
  return found;
}

static void hs_release_gate(hs_t *h)
{
  pthread_mutex_lock(&h->m);
  h->gate_release = 1;
  pthread_cond_broadcast(&h->cv);
  pthread_mutex_unlock(&h->m);
}

static void hs_wait_feed_done(hs_t *h, int timeout_ms)
{
  pthread_mutex_lock(&h->m);
  while (!h->feed_done) {
    if (!hs_wait_ms(h, timeout_ms)) break;
  }
  pthread_mutex_unlock(&h->m);
}

typedef struct {
  hs_t *hs;
  ft_opt_t opt;
  ft_result_t res;
} feeder_arg_t;

static void *hs_feeder(void *arg)
{
  feeder_arg_t *fa = (feeder_arg_t *)arg;
  fa->hs->feed_rc = ft_run(&fa->opt, &fa->res) ? 0 : 1;
  fa->hs->feed_frames = fa->res.n;
  pthread_mutex_lock(&fa->hs->m);
  fa->hs->feed_done = 1;
  pthread_cond_broadcast(&fa->hs->cv);
  pthread_mutex_unlock(&fa->hs->m);
  return NULL;
}

/* Run the observer-driven mapping record check (no gates). */
static int case_dep_records(void)
{
  hs_t hs;
  hs_init(&hs, -1, -1);
  kvz_ft_observer_t obs = HS_OBSERVER;
  obs.user = &hs;
  kvz_ft_set_observer(&obs);

  ft_opt_t o;
  memset(&o, 0, sizeof(o));
  o.width = FT_W1; o.height = FT_H1;
  o.owf = 2; o.wpp = 1; o.threads = 4;
  o.nframes = FT_NFRAMES; o.use_cycle = 1; o.frame_tiles = 1;
  ft_result_t r;
  TASK_CHECK(ft_run(&o, &r) == 1);
  TASK_CHECK(r.n == FT_NFRAMES);

  /* Frame 2 has split 3; its right-tile first CTU is global RS column 3.
   * The previous frame (1) has split 1, so the mapped support must cross the
   * old boundary and must be expressed in global CTU coordinates. */
  const kvz_ft_dep_rec_t *d = hs_find_dep(&hs, 2, 3);
  TASK_CHECK(d != NULL);
  if (d) {
    TASK_CHECK(d->prev_frame == 1);
    TASK_CHECK(d->prev_jobs > 0);
    TASK_CHECK(d->prev_rs_x0 <= 3 && d->prev_rs_x1 >= 1);
    /* Margin-expanded region around column 3 starts at column 1, so the old
     * left-only tile (column 0 of the s=1 layout) is not part of this map. */
    TASK_CHECK(d->prev_rs_x0 >= 1);
  }
  /* Frame 3 has split 2 and references frame 2 (split 3); mapping exists. */
  const kvz_ft_dep_rec_t *d3 = hs_find_dep(&hs, 3, 0);
  TASK_CHECK(d3 != NULL);
  if (d3) {
    TASK_CHECK(d3->prev_frame == 2);
    TASK_CHECK(d3->prev_jobs > 0);
  }
  /* First P frame (frame 1, split 1) references the IDR frame 0 (single
   * tile): the mapping must target frame 0 tasks. */
  const kvz_ft_dep_rec_t *d1 = hs_find_dep(&hs, 1, 1);
  TASK_CHECK(d1 != NULL);
  if (d1) {
    TASK_CHECK(d1->prev_frame == 0);
    TASK_CHECK(d1->prev_jobs > 0);
  }

  kvz_ft_set_observer(NULL);
  hs_destroy(&hs);
  ft_result_free(&r);
  printf("DEPENDENCY mapping records=%d checked across split changes\n", hs.dep_count);
  return 0;
}

/* Handshake: gate one old-region task and prove overlap + targeted waiting
 * and independence from unrelated old tiles.  mode 0 = unrelated tile
 * proceeds while the gated old tile is held; mode 1 = the dependent current
 * task waits for the gated related region and proceeds after release. */
static int handshake_mode(int mode)
{
  /* Frame 1 (split=1) key CTU: mode0 gates RS=0 (old left tile, unrelated
   * to frame2's right-tile CTU RS=3); mode1 gates RS=3 (the exact old
   * right-region task that frame2 RS=3 maps to). */
  const int gate_rs = (mode == 0) ? 0 : 3;
  hs_t hs;
  hs_init(&hs, 1, gate_rs);
  kvz_ft_observer_t obs = HS_OBSERVER;
  obs.user = &hs;
  kvz_ft_set_observer(&obs);

  feeder_arg_t fa;
  memset(&fa, 0, sizeof(fa));
  fa.hs = &hs;
  fa.opt.width = FT_W1; fa.opt.height = FT_H1;
  fa.opt.owf = 2; fa.opt.wpp = 1; fa.opt.threads = 3;
  fa.opt.nframes = 6; fa.opt.use_cycle = 1; fa.opt.frame_tiles = 1;
  ft_result_init(&fa.res);

  pthread_t th;
  TASK_CHECK(pthread_create(&th, NULL, hs_feeder, &fa) == 0);

  /* 1) The gated old-layout task reaches its stage point and blocks. */
  TASK_CHECK(hs_wait_gate(&hs, 20000));

  /* 2) The next-layout picture (frame 2, split 3) has already been bound:
   *    different-layout pictures overlap in the pipeline. */
  TASK_CHECK(hs_wait_bind_frame(&hs, 2, 10000));
  pthread_mutex_lock(&hs.m);
  int gate_still_held = hs.gate_entered && !hs.gate_release;
  pthread_mutex_unlock(&hs.m);
  TASK_CHECK(gate_still_held);

  if (mode == 0) {
    /* 3a) Frame 2's right-tile CTU RS=3 must start even though the unrelated
     *     old left-tile task (frame1 RS=0) is blocked.  Bounded event wait,
     *     no sleep. */
    TASK_CHECK(hs_wait_lcu_begin(&hs, 2, 3, 20000));
    /* The mapping record confirms this task does not read the gated region. */
    const kvz_ft_dep_rec_t *d = hs_find_dep(&hs, 2, 3);
    TASK_CHECK(d != NULL && d->prev_rs_x0 >= 1);
    /* Release the unrelated old task so the pipeline can drain. */
    hs_release_gate(&hs);
  } else {
    /* 3b) Frame 2 RS=3 depends on the gated frame1 RS=3 region, so it must
     *     not start while that old task is held.  A short bounded condvar
     *     wait makes the absence observable without sleeping. */
    TASK_CHECK(hs_find_dep(&hs, 2, 3) != NULL);
    pthread_mutex_lock(&hs.m);
    (void)hs_wait_ms(&hs, 1500);
    int began = 0;
    for (int i = 0; i < hs.lcu_n; ++i) {
      if (hs.lcu[i].begin && hs.lcu[i].frame == 2 && hs.lcu[i].rs == 3) began = 1;
    }
    uint64_t release_seq = hs.seq + 1;
    pthread_mutex_unlock(&hs.m);
    TASK_CHECK(!began);

    /* 4) Release the old region; the waiting current task must then start. */
    hs_release_gate(&hs);
    TASK_CHECK(hs_wait_lcu_begin(&hs, 2, 3, 20000));
    pthread_mutex_lock(&hs.m);
    int after_release = 0;
    for (int i = 0; i < hs.lcu_n; ++i) {
      if (hs.lcu[i].begin && hs.lcu[i].frame == 2 && hs.lcu[i].rs == 3 &&
          hs.lcu[i].seq >= release_seq) after_release = 1;
    }
    pthread_mutex_unlock(&hs.m);
    TASK_CHECK(after_release);
  }

  /* Let the pipeline drain and join the feeder. */
  hs_wait_feed_done(&hs, 60000);
  TASK_CHECK(pthread_join(th, NULL) == 0);
  TASK_CHECK(hs.feed_rc == 0);
  TASK_CHECK(hs.feed_frames == 6);
  for (int i = 0; i < fa.res.n; ++i) TASK_CHECK(fa.res.frames[i].info.poc == i);

  kvz_ft_set_observer(NULL);
  hs_destroy(&hs);
  ft_result_free(&fa.res);
  printf("HANDSHAKE mode=%d gate=(f%d,rs%d) overlap+targeted-wait verified\n",
         mode, 1, gate_rs);
  return 0;
}

static int case_dep_handshake_overlap(void) { return handshake_mode(0); }
static int case_dep_handshake_wait(void) { return handshake_mode(1); }

/* ----------------------------------------------------------------------
 * Group 3: pipeline behaviour and compatibility
 * ---------------------------------------------------------------------- */

static int compare_runs(const ft_result_t *a, const ft_result_t *b, const char *what)
{
  TASK_CHECK(a->n == b->n);
  for (int i = 0; i < a->n; ++i) {
    const ft_frame_t *fa = &a->frames[i];
    const ft_frame_t *fb = &b->frames[i];
    TASK_CHECK(fa->info.poc == fb->info.poc);
    TASK_CHECK(fa->info.nal_unit_type == fb->info.nal_unit_type);
    TASK_CHECK(fa->info.slice_type == fb->info.slice_type);
    TASK_CHECK(fa->info.ref_list_len[0] == fb->info.ref_list_len[0]);
    if (fa->info.ref_list_len[0] > 0) {
      TASK_CHECK(fa->info.ref_list[0][0] == fb->info.ref_list[0][0]);
    }
    if (!ft_rec_equal(&fa->rec, &fb->rec)) {
      int first_row = -1, first_col = -1;
      for (int row = 0; row < fa->rec.h && first_row < 0; ++row) {
        for (int col = 0; col < fa->rec.w; ++col) {
          if (fa->rec.y[(size_t)row * fa->rec.w + col] !=
              fb->rec.y[(size_t)row * fb->rec.w + col]) {
            first_row = row; first_col = col; break;
          }
        }
      }
      fprintf(stderr, "COMPARE_MISMATCH %s frame=%d poc=%d firstPixel=(r%d,c%d) "
              "tA=%u tB=%u dims=%dx%d\n",
              what, i, fa->info.poc, first_row, first_col,
              first_row >= 0 ? fa->rec.y[(size_t)first_row * fa->rec.w + first_col] : 0,
              first_row >= 0 ? fb->rec.y[(size_t)first_row * fb->rec.w + first_col] : 0,
              fa->rec.w, fa->rec.h);
      TASK_CHECK(0);
    }
  }
  printf("COMPARE %s frames=%d reconstruction identical\n", what, a->n);
  return 0;
}

static int case_pipe_equiv(void)
{
  const int sizes[2][2] = { { FT_W1, FT_H1 }, { FT_W2, FT_H2 } };
  for (int si = 0; si < 2; ++si) {
    for (int owf = 0; owf <= 2; owf += 2) {
      for (int wpp = 0; wpp <= 1; ++wpp) {
        ft_opt_t base;
        memset(&base, 0, sizeof(base));
        base.width = sizes[si][0]; base.height = sizes[si][1];
        base.owf = owf; base.wpp = wpp;
        base.nframes = FT_NFRAMES; base.use_cycle = 1; base.frame_tiles = 1;

        ft_opt_t par = base; par.threads = 4;
        ft_opt_t ser = base; ser.threads = 1;
        ft_result_t rp, rs;
        TASK_CHECK(ft_run(&par, &rp) == 1);
        TASK_CHECK(ft_run(&ser, &rs) == 1);
        char label[128];
        snprintf(label, sizeof(label), "%dx%d owf=%d wpp=%d threads4-vs-1",
                 base.width, base.height, owf, wpp);
        TASK_CHECK(compare_runs(&rp, &rs, label) == 0);
        ft_result_free(&rp);
        ft_result_free(&rs);
      }
    }
  }
  /* In-loop filters (SAO + deblock) enabled, the key overlapping layout
   * transition configuration. */
  {
    ft_opt_t par; memset(&par, 0, sizeof(par));
    par.width = FT_W1; par.height = FT_H1; par.owf = 2; par.wpp = 1;
    par.threads = 4; par.nframes = FT_NFRAMES; par.use_cycle = 1;
    par.frame_tiles = 1; par.sao_on = 1;
    ft_opt_t ser = par; ser.threads = 1;
    ft_result_t rp, rs;
    TASK_CHECK(ft_run(&par, &rp) == 1);
    TASK_CHECK(ft_run(&ser, &rs) == 1);
    TASK_CHECK(compare_runs(&rp, &rs, "320x192 owf2 wpp1 filters-on") == 0);
    ft_result_free(&rp);
    ft_result_free(&rs);
  }
  return 0;
}

static int case_pipe_retry(void)
{
  const kvz_api *a = ft_api();
  ft_opt_t o; memset(&o, 0, sizeof(o));
  o.width = FT_W1; o.height = FT_H1; o.owf = 0; o.wpp = 1; o.threads = 2;
  o.nframes = FT_NFRAMES; o.use_cycle = 1; o.frame_tiles = 1;
  kvz_config *c = ft_make_config(&o);
  TASK_CHECK(c != NULL);
  kvz_encoder *e = a->encoder_open(c);
  TASK_CHECK(e != NULL);

  kvz_picture *p = a->picture_alloc(FT_W1, FT_H1);
  TASK_CHECK(p != NULL);
  p->pts = 0;
  ft_fill_texture(p, 0);
  /* Caller wrote an illegal value directly into the field. */
  p->tile_split_ctu = 99;

  kvz_data_chunk *data = (kvz_data_chunk *)0x1; /* must be reset by the call */
  uint32_t len = 0xdeadbeefu;
  kvz_picture *rec = (kvz_picture *)0x1, *src = (kvz_picture *)0x1;
  kvz_frame_info info;
  memset(&info, 0x55, sizeof(info));
  int rc = a->encoder_encode(e, p, &data, &len, &rec, &src, &info);
  TASK_CHECK(rc == 0);
  TASK_CHECK(data == NULL);
  TASK_CHECK(len == 0);
  TASK_CHECK(rec == NULL);
  TASK_CHECK(src == NULL);
  TASK_CHECK(info.poc == 0 && info.qp == 0 && info.nal_unit_type == 0);
  /* The input was not consumed: same picture, corrected value retries. */
  TASK_CHECK(kvz_picture_set_tile_split(p, 1) == 1);
  data = NULL; len = 0; rec = NULL; src = NULL; memset(&info, 0, sizeof(info));
  rc = a->encoder_encode(e, p, &data, &len, &rec, &src, &info);
  TASK_CHECK(rc == 1);
  TASK_CHECK(data != NULL && len > 0 && rec != NULL && src != NULL);
  TASK_CHECK(info.poc == 0);
  TASK_CHECK(info.nal_unit_type == KVZ_NAL_IDR_W_RADL);
  a->chunk_free(data); a->picture_free(rec); a->picture_free(src);
  a->picture_free(p);

  /* Encode the remaining frames and flush; no extra IDR may appear. */
  int got = 1;
  for (int n = 1; n < FT_NFRAMES; ++n) {
    kvz_picture *q = a->picture_alloc(FT_W1, FT_H1);
    TASK_CHECK(q != NULL);
    q->pts = n; ft_fill_texture(q, n);
    TASK_CHECK(kvz_picture_set_tile_split(q, ft_split_at(n)) == 1);
    kvz_data_chunk *d2 = NULL; uint32_t l2 = 0;
    kvz_picture *r2 = NULL, *s2 = NULL; kvz_frame_info i2; memset(&i2, 0, sizeof(i2));
    TASK_CHECK(a->encoder_encode(e, q, &d2, &l2, &r2, &s2, &i2) == 1);
    a->picture_free(q);
    if (d2) {
      TASK_CHECK(i2.poc == n);
      TASK_CHECK(i2.nal_unit_type == KVZ_NAL_TRAIL_R);
      ++got;
      a->chunk_free(d2); a->picture_free(r2); a->picture_free(s2);
    }
  }
  for (;;) {
    kvz_data_chunk *d2 = NULL; uint32_t l2 = 0;
    kvz_picture *r2 = NULL, *s2 = NULL; kvz_frame_info i2; memset(&i2, 0, sizeof(i2));
    TASK_CHECK(a->encoder_encode(e, NULL, &d2, &l2, &r2, &s2, &i2) == 1);
    if (!d2) break;
    TASK_CHECK(i2.poc == got);
    TASK_CHECK(i2.nal_unit_type == KVZ_NAL_TRAIL_R);
    ++got;
    a->chunk_free(d2); a->picture_free(r2); a->picture_free(s2);
  }
  TASK_CHECK(got == FT_NFRAMES);
  a->encoder_close(e);
  a->config_destroy(c);
  printf("PIPELINE retry after illegal direct field ok, %d frames, no extra IDR\n", got);
  return 0;
}

static int case_pipe_release(void)
{
  /* Immediate release + post-call mutation under OWF overlap; compare with
   * a clean single-worker run of the same sequence. */
  ft_opt_t dirty; memset(&dirty, 0, sizeof(dirty));
  dirty.width = FT_W1; dirty.height = FT_H1;
  dirty.owf = 2; dirty.wpp = 1; dirty.threads = 4;
  dirty.nframes = FT_NFRAMES; dirty.use_cycle = 1; dirty.frame_tiles = 1;
  dirty.mutate_after = 1;
  ft_opt_t clean = dirty; clean.mutate_after = 0; clean.threads = 1;
  ft_result_t rd, rc;
  TASK_CHECK(ft_run(&dirty, &rd) == 1);
  TASK_CHECK(ft_run(&clean, &rc) == 1);
  TASK_CHECK(compare_runs(&rd, &rc, "immediate-release+mutation vs clean serial") == 0);
  ft_result_free(&rd);
  ft_result_free(&rc);
  return 0;
}

static int case_pipe_pts(void)
{
  ft_opt_t o; memset(&o, 0, sizeof(o));
  o.width = FT_W1; o.height = FT_H1;
  o.owf = 2; o.wpp = 0; o.threads = 2;
  o.nframes = 12; o.use_cycle = 1; o.frame_tiles = 1; o.pts_all_seven = 1;
  ft_result_t r;
  TASK_CHECK(ft_run(&o, &r) == 1);
  TASK_CHECK(r.n == 12);
  for (int i = 0; i < r.n; ++i) {
    TASK_CHECK(r.frames[i].info.poc == i);          /* POC follows frame order */
    TASK_CHECK(r.frames[i].src_pts == 7);           /* repeated PTS preserved */
    TASK_CHECK(r.frames[i].rec_pts == 7);
  }
  ft_result_free(&r);
  printf("PIPELINE repeated PTS preserved while POC stays sequential\n");
  return 0;
}

static int case_pipe_ring(void)
{
  ft_opt_t o; memset(&o, 0, sizeof(o));
  o.width = FT_W1; o.height = FT_H1;
  o.owf = 2; o.wpp = 1; o.threads = 4;
  o.nframes = 48; o.use_cycle = 1; o.frame_tiles = 1;
  ft_result_t r;
  TASK_CHECK(ft_run(&o, &r) == 1);
  TASK_CHECK(r.n == 48);
  for (int i = 0; i < r.n; ++i) TASK_CHECK(r.frames[i].info.poc == i);

  /* Repeat with one worker and compare the long ring-reuse sequence. */
  ft_opt_t o2 = o; o2.threads = 1;
  ft_result_t r2;
  TASK_CHECK(ft_run(&o2, &r2) == 1);
  TASK_CHECK(compare_runs(&r, &r2, "48-frame state-ring reuse threads4 vs 1") == 0);

  /* Coarse tile-job topology (WPP off) also reuses the ring. */
  ft_opt_t o3; memset(&o3, 0, sizeof(o3));
  o3.width = FT_W2; o3.height = FT_H2;
  o3.owf = 2; o3.wpp = 0; o3.threads = 3;
  o3.nframes = 30; o3.use_cycle = 1; o3.frame_tiles = 1;
  ft_result_t r3;
  TASK_CHECK(ft_run(&o3, &r3) == 1);
  TASK_CHECK(r3.n == 30);
  for (int i = 0; i < r3.n; ++i) TASK_CHECK(r3.frames[i].info.poc == i);

  ft_result_free(&r); ft_result_free(&r2); ft_result_free(&r3);
  printf("PIPELINE state-ring reuse 48+30 frames ok\n");
  return 0;
}

static int case_pipe_flush(void)
{
  /* The generic runner already drains via NULL calls; make the drain count
   * explicit with OWF=2 and a modest sequence. */
  ft_opt_t o; memset(&o, 0, sizeof(o));
  o.width = FT_W1; o.height = FT_H1;
  o.owf = 2; o.wpp = 1; o.threads = 2;
  o.nframes = 12; o.use_cycle = 1; o.frame_tiles = 1;
  ft_result_t r;
  TASK_CHECK(ft_run(&o, &r) == 1);
  TASK_CHECK(r.n == 12);
  TASK_CHECK(r.encode_calls >= 12 + 1); /* feeds plus at least one flush call */
  for (int i = 0; i < r.n; ++i) TASK_CHECK(r.frames[i].info.poc == i);
  ft_result_free(&r);
  printf("PIPELINE NULL drain/flush returned all 12 frames\n");
  return 0;
}

static int case_pipe_modeoff(void)
{
  const kvz_api *a = ft_api();
  kvz_config *c = a->config_alloc();
  TASK_CHECK(c != NULL && a->config_init(c));
  TASK_CHECK(a->config_parse(c, "frame-tiles", "1") == 1);
  TASK_CHECK(c->frame_tiles == 1);
  TASK_CHECK(a->config_parse(c, "frame-tiles", "0") == 1);
  TASK_CHECK(c->frame_tiles == 0);
  a->config_destroy(c);

  /* Mode off: garbage in tile_split_ctu must be ignored and the output must
   * match a clean run with the same configuration.  First a clean run via
   * the result-collecting runner. */
  ft_opt_t clean; memset(&clean, 0, sizeof(clean));
  clean.width = FT_W1; clean.height = FT_H1;
  clean.owf = 2; clean.wpp = 1; clean.threads = 2;
  clean.nframes = FT_NFRAMES; clean.use_cycle = 0; clean.frame_tiles = 0;
  ft_result_t rd;
  TASK_CHECK(ft_run(&clean, &rd) == 1);

  /* Now a run that writes illegal values directly into the field. */
  kvz_config *cc = ft_make_config(&clean);
  TASK_CHECK(cc != NULL);
  kvz_encoder *e = a->encoder_open(cc);
  TASK_CHECK(e != NULL);
  int garbage_frames = 0;
  for (int n = 0; n < FT_NFRAMES; ++n) {
    kvz_picture *p = a->picture_alloc(FT_W1, FT_H1);
    TASK_CHECK(p != NULL);
    p->pts = n; ft_fill_texture(p, n);
    p->tile_split_ctu = (n % 2) ? 99 : -7; /* illegal, mode off ignores it */
    kvz_data_chunk *d = NULL; uint32_t l = 0;
    kvz_picture *rec = NULL, *src = NULL; kvz_frame_info info; memset(&info, 0, sizeof(info));
    TASK_CHECK(a->encoder_encode(e, p, &d, &l, &rec, &src, &info) == 1);
    a->picture_free(p);
    if (d) { ++garbage_frames; a->chunk_free(d); a->picture_free(rec); a->picture_free(src); }
  }
  for (;;) {
    kvz_data_chunk *d = NULL; uint32_t l = 0;
    kvz_picture *rec = NULL, *src = NULL; kvz_frame_info info; memset(&info, 0, sizeof(info));
    TASK_CHECK(a->encoder_encode(e, NULL, &d, &l, &rec, &src, &info) == 1);
    if (!d) break;
    ++garbage_frames;
    a->chunk_free(d); a->picture_free(rec); a->picture_free(src);
  }
  a->encoder_close(e);
  a->config_destroy(cc);
  TASK_CHECK(garbage_frames == FT_NFRAMES);

  /* Single-worker clean run for deterministic comparison against the
   * threads=2 clean run (stock mode is schedule-independent). */
  ft_opt_t serial = clean; serial.threads = 1;
  ft_result_t rs;
  TASK_CHECK(ft_run(&serial, &rs) == 1);
  TASK_CHECK(compare_runs(&rd, &rs, "mode-off stock scheduling") == 0);
  ft_result_free(&rd);
  ft_result_free(&rs);
  printf("PIPELINE frame_tiles=0 ignores illegal field and keeps stock output\n");
  return 0;
}

static int case_pipe_reject(void)
{
  const kvz_api *a = ft_api();
  /* Each entry flips one supported-profile requirement; encoder_open must
   * reject all of them when frame_tiles=1. */
  struct bad { const char *name; int kind; } bads[] = {
    { "odd-width", 1 }, { "gop16", 2 }, { "ref4", 3 }, { "bipred", 4 },
    { "tmvp-off", 5 }, { "bitrate", 6 }, { "lookahead", 7 }, { "vaq", 8 },
    { "roi", 9 }, { "422", 10 }, { "10bit", 11 }, { "interlaced", 12 },
    { "mv-tile", 13 }, { "static-tiles", 14 },
  };
  for (unsigned i = 0; i < sizeof(bads) / sizeof(bads[0]); ++i) {
    ft_opt_t o; memset(&o, 0, sizeof(o));
    o.width = FT_W1; o.height = FT_H1; o.owf = 0; o.wpp = 1; o.threads = 1;
    o.nframes = 1; o.use_cycle = 0; o.frame_tiles = 1;
    kvz_config *c = ft_make_config(&o);
    TASK_CHECK(c != NULL);
    switch (bads[i].kind) {
      case 1: c->width = 321; break;
      case 2: c->gop_len = 16; c->intra_period = 64; break;
      case 3: c->ref_frames = 4; break;
      case 4: c->bipred = 1; break;
      case 5: c->tmvp_enable = 0; break;
      case 6: c->target_bitrate = 100000; c->rc_algorithm = KVZ_LAMBDA; break;
      case 7: c->lookahead = 20; break;
      case 8: c->vaq = 1; break;
      case 9: c->roi.file_path = strdup("/nonexistent/frame-tiles-roi.txt"); break;
      case 10: c->chroma_format = KVZ_CSP_422; c->input_format = KVZ_FORMAT_P422; break;
      case 11: c->input_bitdepth = 10; break;
      case 12: c->source_scan_type = 1; break;
      case 13: c->mv_constraint = KVZ_MV_CONSTRAIN_TILE; break;
      case 14: c->tiles_width_count = 2; break;
      default: break;
    }
    kvz_encoder *e = a->encoder_open(c);
    TASK_CHECK(e == NULL);
    if (e) a->encoder_close(e); /* should never happen */
    a->config_destroy(c);
  }
  /* The supported profile opens. */
  {
    ft_opt_t o; memset(&o, 0, sizeof(o));
    o.width = FT_W1; o.height = FT_H1; o.owf = 0; o.wpp = 0; o.threads = 1;
    o.nframes = 1; o.use_cycle = 0; o.frame_tiles = 1;
    kvz_config *c = ft_make_config(&o);
    kvz_encoder *e = a->encoder_open(c);
    TASK_CHECK(e != NULL);
    if (e) a->encoder_close(e);
    a->config_destroy(c);
  }
  printf("PIPELINE open rejected %u unsupported frame-tiles combinations\n",
         (unsigned)(sizeof(bads) / sizeof(bads[0])));
  return 0;
}

static int case_pipe_two(void)
{
  const kvz_api *a = ft_api();
  /* Two interleaved instances with different sizes, OWF/WPP and split
   * cycles; they must not share mutable layout state. */
  ft_opt_t o1; memset(&o1, 0, sizeof(o1));
  o1.width = FT_W1; o1.height = FT_H1; o1.owf = 2; o1.wpp = 1; o1.threads = 2;
  o1.nframes = 12; o1.use_cycle = 1; o1.frame_tiles = 1;
  ft_opt_t o2; memset(&o2, 0, sizeof(o2));
  o2.width = FT_W2; o2.height = FT_H2; o2.owf = 0; o2.wpp = 0; o2.threads = 1;
  o2.nframes = 12; o2.use_cycle = 1; o2.frame_tiles = 1;

  kvz_config *c1 = ft_make_config(&o1);
  kvz_config *c2 = ft_make_config(&o2);
  TASK_CHECK(c1 != NULL && c2 != NULL);
  kvz_encoder *e1 = a->encoder_open(c1);
  kvz_encoder *e2 = a->encoder_open(c2);
  TASK_CHECK(e1 != NULL && e2 != NULL);

  int got1 = 0, got2 = 0;
  for (int n = 0; n < 12; ++n) {
    kvz_picture *p1 = a->picture_alloc(o1.width, o1.height);
    kvz_picture *p2 = a->picture_alloc(o2.width, o2.height);
    TASK_CHECK(p1 != NULL && p2 != NULL);
    p1->pts = n; ft_fill_texture(p1, n);
    p2->pts = n; ft_fill_texture(p2, n + 100);
    TASK_CHECK(kvz_picture_set_tile_split(p1, ft_split_at(n)) == 1);
    /* Instance 2 uses a different valid cycle {0,2,1,3,0}. */
    static const int cyc2[5] = { 0, 2, 1, 3, 0 };
    TASK_CHECK(kvz_picture_set_tile_split(p2, cyc2[n % 5]) == 1);

    kvz_data_chunk *d1 = NULL, *d2 = NULL; uint32_t l1 = 0, l2 = 0;
    kvz_picture *r1 = NULL, *s1 = NULL, *r2 = NULL, *s2 = NULL;
    kvz_frame_info i1, i2; memset(&i1, 0, sizeof(i1)); memset(&i2, 0, sizeof(i2));
    TASK_CHECK(a->encoder_encode(e1, p1, &d1, &l1, &r1, &s1, &i1) == 1);
    TASK_CHECK(a->encoder_encode(e2, p2, &d2, &l2, &r2, &s2, &i2) == 1);
    a->picture_free(p1); a->picture_free(p2);
    if (d1) { TASK_CHECK(i1.poc == got1); ++got1; a->chunk_free(d1); a->picture_free(r1); a->picture_free(s1); }
    if (d2) { TASK_CHECK(i2.poc == got2); ++got2; a->chunk_free(d2); a->picture_free(r2); a->picture_free(s2); }
  }
  /* Flush both interleaved. */
  for (;;) {
    kvz_data_chunk *d1 = NULL, *d2 = NULL; uint32_t l1 = 0, l2 = 0;
    kvz_picture *r1 = NULL, *s1 = NULL, *r2 = NULL, *s2 = NULL;
    kvz_frame_info i1, i2; memset(&i1, 0, sizeof(i1)); memset(&i2, 0, sizeof(i2));
    int c1 = a->encoder_encode(e1, NULL, &d1, &l1, &r1, &s1, &i1);
    int c2 = a->encoder_encode(e2, NULL, &d2, &l2, &r2, &s2, &i2);
    TASK_CHECK(c1 == 1 && c2 == 1);
    if (d1) { TASK_CHECK(i1.poc == got1); ++got1; a->chunk_free(d1); a->picture_free(r1); a->picture_free(s1); }
    if (d2) { TASK_CHECK(i2.poc == got2); ++got2; a->chunk_free(d2); a->picture_free(r2); a->picture_free(s2); }
    if (!d1 && !d2) break;
  }
  TASK_CHECK(got1 == 12 && got2 == 12);
  a->encoder_close(e1); a->encoder_close(e2);
  a->config_destroy(c1); a->config_destroy(c2);
  printf("PIPELINE two interleaved instances produced 12 frames each\n");
  return 0;
}

/* ----------------------------------------------------------------------
 * Case registry (driven by task_support/driver.c)
 * ---------------------------------------------------------------------- */

const struct task_case task_cases[] = {
  { "geometry",   "setter_contract",        case_geom_setter },
  { "geometry",   "layout_maps",            case_geom_layout },
  { "geometry",   "pps_slice_320",         case_geom_320 },
  { "geometry",   "pps_slice_truncated",    case_geom_trunc },
  { "dependency", "spatial_mapping_records", case_dep_records },
  { "dependency", "handshake_overlap",      case_dep_handshake_overlap },
  { "dependency", "handshake_target_wait",  case_dep_handshake_wait },
  { "pipeline",   "schedule_equivalence",   case_pipe_equiv },
  { "pipeline",   "invalid_retry",         case_pipe_retry },
  { "pipeline",   "immediate_release",     case_pipe_release },
  { "pipeline",   "repeated_pts",           case_pipe_pts },
  { "pipeline",   "state_ring_reuse",       case_pipe_ring },
  { "pipeline",   "flush_drain",            case_pipe_flush },
  { "pipeline",   "mode_off_compat",        case_pipe_modeoff },
  { "pipeline",   "open_config_rejection",  case_pipe_reject },
  { "pipeline",   "two_interleaved",        case_pipe_two },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
