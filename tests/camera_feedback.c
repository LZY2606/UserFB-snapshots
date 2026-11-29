/*
 * Regression tests for the Camera Compensation parameter of the Baltan
 * and Vertigo feedback filters and for the shared translation estimator.
 *
 * Registered through task_cases[]/task_case_count for task_support/driver.c
 * in the groups "motion", "feedback" and "compatibility".
 */

#include "task_support/check.h"
#include "task_support/host.h"
#include "camera_motion.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

#define TW 64
#define TH 48
#define TPIX (TW * TH)

/* ------------------------------------------------------------------ */
/* synthetic scenes                                                    */
/* ------------------------------------------------------------------ */

/* multi-frequency texture, defined for any integer coordinates so a
 * moving camera can be simulated by pure shifts of a fixed scene */
static uint32_t scene_texel(int x, int y)
{
  unsigned ux = (unsigned)x;
  unsigned uy = (unsigned)y;
  unsigned r = (ux * 29u + uy * 7u) & 255u;
  unsigned g = (ux * 5u + uy * 43u) & 255u;
  unsigned b = (ux * ux * 3u + uy * 31u) & 255u;
  unsigned a = 128u + ((ux + uy * 3u) & 127u);
  return (a << 24) | (b << 16) | (g << 8) | r;
}

static void scene_frame(uint32_t *p, int offx, int offy)
{
  unsigned x, y;
  for (y = 0; y < TH; y++)
    for (x = 0; x < TW; x++)
      p[y * TW + x] = scene_texel((int)x - offx, (int)y - offy);
}

static void checker_frame(uint32_t *p, int offx, int offy)
{
  unsigned x, y;
  for (y = 0; y < TH; y++)
    for (x = 0; x < TW; x++) {
      unsigned v = (((unsigned)((int)x - offx) + (unsigned)((int)y - offy)) & 1u) ? 255u : 0u;
      p[y * TW + x] = 0xff000000u | (v << 16) | (v << 8) | v;
    }
}

/* stripes with period 2 along x only */
static void xstripes_frame(uint32_t *p, int offx)
{
  unsigned x, y;
  for (y = 0; y < TH; y++)
    for (x = 0; x < TW; x++) {
      unsigned v = ((unsigned)((int)x - offx) & 1u) ? 255u : 0u;
      p[y * TW + x] = 0xff000000u | (v << 16) | (v << 8) | v;
    }
}

/* stripes with period 2 along y only */
static void ystripes_frame(uint32_t *p, int offy)
{
  unsigned x, y;
  for (y = 0; y < TH; y++)
    for (x = 0; x < TW; x++) {
      unsigned v = ((unsigned)((int)y - offy) & 1u) ? 255u : 0u;
      p[y * TW + x] = 0xff000000u | (v << 16) | (v << 8) | v;
    }
}

static void const_frame(uint32_t *p, uint32_t v)
{
  unsigned i;
  for (i = 0; i < TPIX; i++)
    p[i] = v;
}

static void scrambled_frame(uint32_t *p)
{
  unsigned x, y;
  for (y = 0; y < TH; y++)
    for (x = 0; x < TW; x++)
      p[y * TW + x] = scene_texel((int)(y * 3 + 11), (int)(x * 7 + 5));
}

/* ground-truth shift: dst(x, y) = src(x - dx, y - dy), zero filled */
static void shift_frame(const uint32_t *src, uint32_t *dst, int dx, int dy)
{
  int x, y;
  for (y = 0; y < TH; y++)
    for (x = 0; x < TW; x++) {
      int sx = x - dx, sy = y - dy;
      dst[y * TW + x] =
        (sx >= 0 && sx < TW && sy >= 0 && sy < TH) ? src[sy * TW + sx] : 0u;
    }
}

/* same reverse sampling the plugins apply to their feedback */
static void shift_buf(uint32_t *dst, const uint32_t *src, int dx, int dy)
{
  shift_frame(src, dst, dx, dy);
}

/* offset sequences: forward and backward integer camera motion */
static int offseq_baltan(unsigned f)
{
  if (f < 21) return (int)f;          /* +1 per frame */
  if (f < 41) return (int)(40 - f);   /* -1 per frame */
  return (int)(f - 40);               /* +1 per frame */
}

static int offseq_tri(unsigned f)
{
  int r = (int)(f % 8);
  return r < 4 ? r : 8 - r;           /* +1 x4, -1 x4, ... */
}

/* ------------------------------------------------------------------ */
/* reference models of the compensated recurrences                     */
/* ------------------------------------------------------------------ */

typedef struct {
  uint32_t planes[32][TPIX];
  int plane;
  uint32_t prev[TPIX];
  int have_prev;
  int last_comp;
  uint32_t tmp[TPIX];
} baltan_model_t;

static void baltan_model_update(baltan_model_t *m, const uint32_t *in,
                                uint32_t *out, int comp)
{
  int restart = (comp != m->last_comp);
  int tdx = 0, tdy = 0;
  int cf, plane;
  unsigned i;

  if (comp && !m->have_prev)
    restart = 1;
  if (comp && !restart) {
    if (f0r_camera_translation(m->prev, in, TW, TH, &tdx, &tdy)) {
      int p;
      for (p = 0; p < 32; p++) {
        shift_buf(m->tmp, m->planes[p], tdx, tdy);
        memcpy(m->planes[p], m->tmp, sizeof(m->tmp));
      }
    } else {
      restart = 1;
    }
  }
  if (restart) {
    memset(m->planes, 0, sizeof(m->planes));
    m->plane = 0;
  }
  if (comp) {
    memcpy(m->prev, in, sizeof(m->prev));
    m->have_prev = 1;
  } else {
    m->have_prev = 0;
  }
  m->last_comp = comp;

  plane = m->plane;
  for (i = 0; i < TPIX; i++)
    m->planes[plane][i] = (in[i] & 0xfcfcfc) >> 2;
  cf = plane & 7;
  for (i = 0; i < TPIX; i++) {
    out[i] = (in[i] & 0xFF000000)
      | (m->planes[cf][i] + m->planes[cf + 8][i]
         + m->planes[cf + 16][i] + m->planes[cf + 24][i]);
    m->planes[plane][i] = (out[i] & 0xfcfcfc) >> 2;
  }
  m->plane = (plane + 1) & 31;
}

typedef struct {
  uint32_t buf[2][TPIX];
  int cur;
  int initialized;
  double phase;
  uint32_t prev[TPIX];
  int have_prev;
  int last_comp;
  uint32_t tmp[TPIX];
} vertigo_model_t;

static void vertigo_model_update(vertigo_model_t *m, const uint32_t *in,
                                 uint32_t *out, int comp)
{
  unsigned int w = TW;
  unsigned int h = TH;
  int x = TW / 2;
  int y = TH / 2;
  int xc = x * x;
  int yc = y * y;
  double zoomrate = 1.01;
  double tfactor = (xc + yc) * zoomrate;
  uint32_t *dst = out;
  const uint32_t *src = in;
  uint32_t *p;
  uint32_t v;
  uint32_t alpha;
  int ox, oy;
  int i;
  double vx, vy;
  double dizz;
  int fdx, fdy, sx, sy;
  int restart = (comp != m->last_comp);
  int tdx = 0, tdy = 0;

  if (comp && !m->have_prev)
    restart = 1;
  if (comp && !restart) {
    if (f0r_camera_translation(m->prev, in, TW, TH, &tdx, &tdy)) {
      shift_buf(m->tmp, m->buf[m->cur], tdx, tdy);
      memcpy(m->buf[m->cur], m->tmp, sizeof(m->tmp));
    } else {
      restart = 1;
    }
  }
  if (restart) {
    memcpy(m->buf[0], in, sizeof(m->buf[0]));
    memcpy(m->buf[1], in, sizeof(m->buf[1]));
    m->phase = 0.0;
    m->initialized = 1;
  }
  if (comp) {
    memcpy(m->prev, in, sizeof(m->prev));
    m->have_prev = 1;
  } else {
    m->have_prev = 0;
  }
  m->last_comp = comp;

  dizz = sin(m->phase) * 10 + sin(m->phase * 1.9 + 5) * 5;

  if (!m->initialized) {
    memcpy(m->buf[0], in, sizeof(m->buf[0]));
    memcpy(m->buf[1], in, sizeof(m->buf[1]));
    m->initialized = 1;
  }

  if (w > h) {
    if (dizz >= 0) {
      if (dizz > x) dizz = x;
      vx = (x * (x - dizz) + yc) / tfactor;
    } else {
      if (dizz < -x) dizz = -x;
      vx = (x * (x + dizz) + yc) / tfactor;
    }
    vy = (dizz * y) / tfactor;
  } else {
    if (dizz >= 0) {
      if (dizz > y) dizz = y;
      vx = (xc + y * (y - dizz)) / tfactor;
    } else {
      if (dizz < -y) dizz = -y;
      vx = (xc + y * (y + dizz)) / tfactor;
    }
    vy = (dizz * x) / tfactor;
  }

  fdx = vx * 65536;
  fdy = vy * 65536;
  sx = (-vx * x + vy * y + x + cos(m->phase * 5) * 2) * 65536;
  sy = (-vx * y - vy * x + y + sin(m->phase * 6) * 2) * 65536;

  m->phase += 0.02;
  if (m->phase > 5700000)
    m->phase = 0;

  p = m->buf[1 - m->cur];
  for (y = h; y > 0; y--) {
    ox = sx;
    oy = sy;
    for (x = w; x > 0; x--) {
      i = (oy >> 16) * w + (ox >> 16);
      if (i < 0) i = 0;
      if (i >= (int)(w * h)) i = (int)(w * h) - 1;
      v = m->buf[m->cur][i] & 0xfcfcff;
      alpha = *src & 0xff000000;
      v = (v * 3) + ((*src++) & 0xfcfcff);
      *dst++ = (v >> 2) | alpha;
      *p++ = (v >> 2);
      ox += fdx;
      oy += fdy;
    }
    sx -= fdy;
    sy += fdx;
  }
  m->cur = 1 - m->cur;
}

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */

static int open_plugin(struct host *h, int k, f0r_instance_t *inst)
{
  const char *paths[] = {".task-build/baltan.so", ".task-build/vertigo.so"};
  if (!host_open(h, paths[k]))
    return 0;
  *inst = h->create(TW, TH);
  return *inst != 0;
}

static int comp_index(int k)
{
  return k == 0 ? 0 : 2;
}

/* ------------------------------------------------------------------ */
/* motion group                                                        */
/* ------------------------------------------------------------------ */

static int case_translation_direction(void)
{
  static const int shifts[][2] = {
    {0, 0}, {1, 0}, {-1, 0}, {0, 1}, {0, -1},
    {2, -3}, {-4, 4}, {4, 4}, {-3, -2}, {4, -4}
  };
  uint32_t prev[TPIX], cur[TPIX];
  unsigned s;

  scene_frame(prev, 0, 0);
  for (s = 0; s < sizeof(shifts) / sizeof(shifts[0]); s++) {
    int dx = shifts[s][0], dy = shifts[s][1];
    int gx = 99, gy = 99;
    shift_frame(prev, cur, dx, dy);
    TASK_CHECK(f0r_camera_translation(prev, cur, TW, TH, &gx, &gy) == 1);
    TASK_CHECK(gx == dx && gy == dy);
  }
  return 0;
}

static int case_tie_break(void)
{
  uint32_t prev[TPIX], cur[TPIX];
  int gx = 99, gy = 99;

  /* x-stripes shifted by (1, 0): every odd dx matches regardless of
   * dy, so (0, 0) loses; among the minimal |dx|+|dy| candidates
   * (-1, 0) and (1, 0) the dx tie-break must pick (-1, 0). */
  xstripes_frame(prev, 0);
  xstripes_frame(cur, 1);
  TASK_CHECK(f0r_camera_translation(prev, cur, TW, TH, &gx, &gy) == 1);
  TASK_CHECK(gx == -1 && gy == 0);

  /* y-stripes shifted by (0, 1): the dy tie-break must pick
   * (0, -1) over (0, 1). */
  ystripes_frame(prev, 0);
  ystripes_frame(cur, 1);
  gx = gy = 99;
  TASK_CHECK(f0r_camera_translation(prev, cur, TW, TH, &gx, &gy) == 1);
  TASK_CHECK(gx == 0 && gy == -1);

  /* identical frames: smallest |dx|+|dy| wins, that is (0, 0) */
  gx = gy = 99;
  TASK_CHECK(f0r_camera_translation(prev, prev, TW, TH, &gx, &gy) == 1);
  TASK_CHECK(gx == 0 && gy == 0);
  return 0;
}

static int case_untrusted(void)
{
  uint32_t prev[TPIX], cur[TPIX];
  int gx, gy;

  /* flat scene: luma range below 16 */
  const_frame(prev, 0xff808080u);
  const_frame(cur, 0xff808080u);
  gx = gy = 99;
  TASK_CHECK(f0r_camera_translation(prev, cur, TW, TH, &gx, &gy) == 0);
  TASK_CHECK(gx == 0 && gy == 0);

  /* unrelated frames: average difference above 12 */
  scene_frame(prev, 0, 0);
  scrambled_frame(cur);
  gx = gy = 99;
  TASK_CHECK(f0r_camera_translation(prev, cur, TW, TH, &gx, &gy) == 0);
  TASK_CHECK(gx == 0 && gy == 0);

  /* either dimension below 9 */
  gx = gy = 99;
  TASK_CHECK(f0r_camera_translation(prev, cur, 8, TH, &gx, &gy) == 0);
  TASK_CHECK(gx == 0 && gy == 0);
  gx = gy = 99;
  TASK_CHECK(f0r_camera_translation(prev, cur, TW, 8, &gx, &gy) == 0);
  TASK_CHECK(gx == 0 && gy == 0);
  return 0;
}

/* ------------------------------------------------------------------ */
/* feedback group                                                      */
/* ------------------------------------------------------------------ */

static int case_baltan_planes(void)
{
  struct host h;
  f0r_instance_t inst;
  double one = 1.0;
  static baltan_model_t m;
  uint32_t in[TPIX], out[TPIX], ref[TPIX];
  unsigned f;

  memset(&m, 0, sizeof(m));
  TASK_CHECK(open_plugin(&h, 0, &inst));
  h.set(inst, &one, 0);
  /* 44 frames of forward then backward motion: the plane counter wraps
   * around, so all 32 planes are written, summed and transported */
  for (f = 0; f < 44; f++) {
    scene_frame(in, offseq_baltan(f), 0);
    h.update(inst, f / 25.0, in, out);
    baltan_model_update(&m, in, ref, 1);
    TASK_CHECK(memcmp(out, ref, sizeof(out)) == 0);
  }
  h.destroy(inst);
  host_close(&h);
  return 0;
}

static int case_vertigo_order(void)
{
  struct host h;
  f0r_instance_t inst;
  double one = 1.0;
  static vertigo_model_t m;
  uint32_t in[TPIX], out[TPIX], ref[TPIX];
  unsigned f;

  memset(&m, 0, sizeof(m));
  TASK_CHECK(open_plugin(&h, 1, &inst));
  h.set(inst, &one, 2);
  /* the model transports current_buffer before the rotation/zoom
   * sampling; a pixel-exact match over 44 frames proves the order */
  for (f = 0; f < 44; f++) {
    scene_frame(in, offseq_tri(f), 0);
    h.update(inst, f / 25.0, in, out);
    vertigo_model_update(&m, in, ref, 1);
    TASK_CHECK(memcmp(out, ref, sizeof(out)) == 0);
  }
  h.destroy(inst);
  host_close(&h);
  return 0;
}

static int case_restart_mismatch_flat(void)
{
  static baltan_model_t bm;
  static vertigo_model_t vm;
  uint32_t in[TPIX], out[TPIX], ref[TPIX];
  double one = 1.0;
  unsigned f;
  int k;

  memset(&bm, 0, sizeof(bm));
  memset(&vm, 0, sizeof(vm));
  for (k = 0; k < 2; k++) {
    struct host h;
    f0r_instance_t inst;
    TASK_CHECK(open_plugin(&h, k, &inst));
    h.set(inst, &one, comp_index(k));
    for (f = 0; f < 40; f++) {
      if (f < 12)
        scene_frame(in, (int)f, 0);
      else if (f == 12)
        scrambled_frame(in);            /* mismatch: restart */
      else if (f < 26)
        scene_frame(in, (int)f - 12, 0);
      else if (f < 32)
        const_frame(in, 0xff808080u);   /* low texture: restart */
      else
        scene_frame(in, (int)f - 26, 0);
      h.update(inst, f / 25.0, in, out);
      if (k == 0)
        baltan_model_update(&bm, in, ref, 1);
      else
        vertigo_model_update(&vm, in, ref, 1);
      TASK_CHECK(memcmp(out, ref, sizeof(out)) == 0);
    }
    h.destroy(inst);
    host_close(&h);
  }
  return 0;
}

/* ------------------------------------------------------------------ */
/* compatibility group                                                 */
/* ------------------------------------------------------------------ */

static int case_toggle_switching(void)
{
  static baltan_model_t bm;
  static vertigo_model_t vm;
  uint32_t in[TPIX], out[TPIX], ref[TPIX];
  unsigned f;
  int k;

  memset(&bm, 0, sizeof(bm));
  memset(&vm, 0, sizeof(vm));
  for (k = 0; k < 2; k++) {
    struct host h;
    f0r_instance_t inst;
    TASK_CHECK(open_plugin(&h, k, &inst));
    for (f = 0; f < 40; f++) {
      int comp = (f >= 10 && f < 25);
      double value = comp ? 1.0 : 0.0;
      h.set(inst, &value, comp_index(k));
      scene_frame(in, (int)f, 0);
      h.update(inst, f / 25.0, in, out);
      if (k == 0)
        baltan_model_update(&bm, in, ref, comp);
      else
        vertigo_model_update(&vm, in, ref, comp);
      TASK_CHECK(memcmp(out, ref, sizeof(out)) == 0);
    }
    h.destroy(inst);
    host_close(&h);
  }
  return 0;
}

static int case_alpha_passthrough(void)
{
  uint32_t in[TPIX], out[TPIX];
  double one = 1.0;
  unsigned f, i;
  int k;

  for (k = 0; k < 2; k++) {
    struct host h;
    f0r_instance_t inst;
    TASK_CHECK(open_plugin(&h, k, &inst));
    h.set(inst, &one, comp_index(k));
    for (f = 0; f < 40; f++) {
      int alpha_ok = 1;
      scene_frame(in, (int)f, 0);
      h.update(inst, f / 25.0, in, out);
      for (i = 0; i < TPIX; i++)
        if ((out[i] & 0xff000000u) != (in[i] & 0xff000000u))
          alpha_ok = 0;
      TASK_CHECK(alpha_ok);
    }
    h.destroy(inst);
    host_close(&h);
  }
  return 0;
}

static int case_in_place_update(void)
{
  uint32_t in[TPIX], alias[TPIX], out[TPIX];
  double one = 1.0;
  unsigned f;
  int k;

  for (k = 0; k < 2; k++) {
    struct host h;
    f0r_instance_t a, b;
    TASK_CHECK(open_plugin(&h, k, &a));
    b = h.create(TW, TH);
    TASK_CHECK(b != 0);
    h.set(a, &one, comp_index(k));
    h.set(b, &one, comp_index(k));
    for (f = 0; f < 40; f++) {
      scene_frame(in, (int)f, 0);
      memcpy(alias, in, sizeof(alias));
      h.update(a, f / 25.0, in, out);
      h.update(b, f / 25.0, alias, alias);   /* in == out */
      TASK_CHECK(memcmp(out, alias, sizeof(out)) == 0);
    }
    h.destroy(a);
    h.destroy(b);
    host_close(&h);
  }
  return 0;
}

static int case_instance_isolation(void)
{
  static baltan_model_t bm[2];
  static vertigo_model_t vm[2];
  uint32_t ina[TPIX], inb[TPIX], outa[TPIX], outb[TPIX], ref[TPIX];
  double one = 1.0;
  unsigned f;
  int k;

  memset(bm, 0, sizeof(bm));
  memset(vm, 0, sizeof(vm));
  for (k = 0; k < 2; k++) {
    struct host h;
    f0r_instance_t a, b;
    TASK_CHECK(open_plugin(&h, k, &a));
    b = h.create(TW, TH);
    TASK_CHECK(b != 0);
    h.set(a, &one, comp_index(k));
    h.set(b, &one, comp_index(k));
    for (f = 0; f < 40; f++) {
      /* interleaved instances with different camera motion must not
       * share motion estimates or feedback state */
      scene_frame(ina, (int)f, 0);
      scene_frame(inb, -(int)f, (int)f);
      h.update(a, f / 25.0, ina, outa);
      h.update(b, f / 25.0, inb, outb);
      if (k == 0) {
        baltan_model_update(&bm[0], ina, ref, 1);
        TASK_CHECK(memcmp(outa, ref, sizeof(ref)) == 0);
        baltan_model_update(&bm[1], inb, ref, 1);
        TASK_CHECK(memcmp(outb, ref, sizeof(ref)) == 0);
      } else {
        vertigo_model_update(&vm[0], ina, ref, 1);
        TASK_CHECK(memcmp(outa, ref, sizeof(ref)) == 0);
        vertigo_model_update(&vm[1], inb, ref, 1);
        TASK_CHECK(memcmp(outb, ref, sizeof(ref)) == 0);
      }
    }
    h.destroy(a);
    h.destroy(b);
    host_close(&h);
  }
  return 0;
}

/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
  {"motion", "translation_direction", case_translation_direction},
  {"motion", "tie_break", case_tie_break},
  {"motion", "untrusted", case_untrusted},
  {"feedback", "baltan_planes_forward_backward", case_baltan_planes},
  {"feedback", "vertigo_translate_before_rotate", case_vertigo_order},
  {"feedback", "restart_on_mismatch_and_low_texture", case_restart_mismatch_flat},
  {"compatibility", "toggle_switching", case_toggle_switching},
  {"compatibility", "alpha_passthrough", case_alpha_passthrough},
  {"compatibility", "in_place_update", case_in_place_update},
  {"compatibility", "instance_isolation", case_instance_isolation},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
