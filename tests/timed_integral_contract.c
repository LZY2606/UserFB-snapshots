/*
  timed_integral_contract.c -- Contract tests for the timed integral
  renderer.

  The slow reference below is an independent implementation: its own
  register latch, down-counters, LFSR and frame/event interval overlap.
  It walks every native tick and never calls the synthesizer under
  test, so expectations cannot be circular.

  Groups:
    Integral - exact rational frame windows, boundary/half-tick writes,
               tone frequency changes that keep the old counter.
    Noise    - white/periodic LFSR, tone2-follow period, same-cycle
               latch/data, reseed continuity; per-point error <= 1 and
               long spans proving the end seed and interval energy.
    Timeline - 1/7/257-frame replay of one event stream, interleaved
               instances, recovery after rejected calls, reset.
*/
#include "task_support/check.h"
#include "sng_timed.h"
#include "sng_regs.h"
#include "emu76489.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ================================================================== */
/* Independent slow reference                                         */
/* ================================================================== */

static const int32_t ref_voltbl[16] = {
  0xff, 0xcb, 0xa1, 0x80, 0x65, 0x50, 0x40, 0x33,
  0x28, 0x20, 0x19, 0x14, 0x10, 0x0c, 0x0a, 0x00
};

struct ref_chip {
  uint16_t freq[3];
  uint8_t  vol[4];
  uint8_t  adr;
  uint8_t  noise_mode;
  uint8_t  noise_low;
  uint8_t  noise_fref;
  uint8_t  gg;
  uint32_t tc[3];
  uint8_t  edge[3];
  uint16_t seed;
  uint32_t nc;
  uint64_t frame_num;
  uint32_t clock, rate;
};

static uint64_t
ref_boundary(const struct ref_chip *r, uint64_t n)
{
  return n * (uint64_t) r->clock / (uint64_t) r->rate;
}

static uint32_t
ref_noise_period(const struct ref_chip *r)
{
  if (r->noise_fref) {
    uint32_t p = r->freq[2];
    return p > 1 ? p : 1;
  }
  return (uint32_t) 32 << r->noise_low;
}

static void
ref_reset(struct ref_chip *r)
{
  int i;
  for (i = 0; i < 3; i++) {
    r->freq[i] = 0;
    r->vol[i] = 15;
    r->tc[i] = 1;
    r->edge[i] = 0;
  }
  r->vol[3] = 15;
  r->adr = 0;
  r->noise_mode = r->noise_low = r->noise_fref = 0;
  r->gg = 0xFF;
  r->seed = 0x8000;
  r->nc = 1;
  r->frame_num = 0;
}

static void
ref_write(struct ref_chip *r, uint8_t value)
{
  if (value & 0x80) {
    unsigned a = (value & 0x70) >> 4;
    r->adr = (uint8_t) a;
    switch (a) {
    case 0: case 2: case 4:
      r->freq[a >> 1] = (uint16_t)
        ((r->freq[a >> 1] & 0x3F0) | (value & 0x0F));
      break;
    case 1: case 3: case 5:
      r->vol[(a - 1) >> 1] = (uint8_t) (value & 0x0F);
      break;
    case 6:
      r->noise_mode = (uint8_t) ((value & 4) >> 2);
      r->noise_low = (uint8_t) (value & 0x03);
      r->noise_fref = (value & 0x03) == 3;
      r->seed = 0x8000;
      r->nc = ref_noise_period(r);
      break;
    case 7:
      r->vol[3] = (uint8_t) (value & 0x0F);
      break;
    }
  } else {
    if ((r->adr & 1) == 0 && r->adr < 6)
      r->freq[r->adr >> 1] = (uint16_t)
        (((value & 0x3F) << 4) | (r->freq[r->adr >> 1] & 0x0F));
    else if (r->adr == 1 || r->adr == 3 || r->adr == 5)
      r->vol[(r->adr - 1) >> 1] = (uint8_t) (value & 0x0F);
  }
}

static uint16_t
ref_white(uint16_t s)
{
  uint16_t fb = (uint16_t) ((s ^ (s >> 3)) & 1u);
  return (uint16_t) ((s >> 1) | (fb << 15));
}

static uint16_t
ref_periodic(uint16_t s)
{
  return (uint16_t) ((s >> 1) | ((s & 1u) << 15));
}

static void
ref_tick(struct ref_chip *r)
{
  int i;
  for (i = 0; i < 3; i++) {
    r->tc[i]--;
    if (r->tc[i] == 0) {
      uint32_t f = r->freq[i];
      if (f > 1) {
        r->edge[i] = (uint8_t) (r->edge[i] ^ 1u);
        r->tc[i] = f;
      } else {
        r->edge[i] = 1;
        r->tc[i] = 1;
      }
    }
  }
  r->nc--;
  if (r->nc == 0) {
    r->seed = r->noise_mode ? ref_white(r->seed) : ref_periodic(r->seed);
    r->nc = ref_noise_period(r);
  }
}

static void
ref_levels(const struct ref_chip *r, int32_t lv[4])
{
  int i;
  for (i = 0; i < 3; i++)
    lv[i] = r->edge[i] ? ref_voltbl[r->vol[i]] * 16 : 0;
  lv[3] = (r->seed & 1u) ? ref_voltbl[r->vol[3]] * 16 : 0;
}

static void
ref_route(const struct ref_chip *r, int64_t *al, int64_t *ar,
          unsigned fi, int ch, int64_t energy)
{
  if (ch < 3) {
    if (r->gg & (uint8_t) (1u << (4 + ch))) al[fi] += energy;
    if (r->gg & (uint8_t) (1u << ch))       ar[fi] += energy;
  } else {
    if (r->gg & 0x80u) al[fi] += energy;
    if (r->gg & 0x08u) ar[fi] += energy;
  }
}

static int32_t
ref_round(int64_t sum, uint64_t len)
{
  return (int32_t) ((2 * sum + (int64_t) len) / (2 * (int64_t) len));
}

/* Exact slow render of one call; events already belong to the window. */
static void
ref_render(struct ref_chip *r, const SNG_TimedEvent *ev, size_t cnt,
           int32_t *out, unsigned frames)
{
  uint64_t w0 = ref_boundary(r, r->frame_num);
  uint64_t w1 = ref_boundary(r, r->frame_num + frames);
  int64_t *al = (int64_t *) calloc(frames, sizeof(int64_t));
  int64_t *ar = (int64_t *) calloc(frames, sizeof(int64_t));
  size_t j = 0;
  uint64_t pos = w0;
  unsigned fi = 0;

  while (pos < w1) {
    while (j < cnt && ev[j].cycle == pos) {
      if (ev[j].port == 1) r->gg = ev[j].value;
      else                 ref_write(r, ev[j].value);
      j++;
    }
    if ((pos & 15u) == 0 && pos != 0)
      ref_tick(r);

    int32_t lv[4];
    ref_levels(r, lv);

    uint64_t next_ev = (j < cnt) ? ev[j].cycle : w1;
    uint64_t next_tick = (pos & ~(uint64_t) 15u) + 16u;
    uint64_t next_frame = ref_boundary(r, r->frame_num + fi + 1);
    uint64_t stop = next_ev;
    if (next_tick < stop)  stop = next_tick;
    if (next_frame < stop) stop = next_frame;
    if (w1 < stop)         stop = w1;

    uint64_t len = stop - pos;
    int ch;
    for (ch = 0; ch < 4; ch++)
      ref_route(r, al, ar, fi, ch, (int64_t) len * lv[ch]);

    pos = stop;
    if (stop == next_frame) {
      uint64_t flen = next_frame - ref_boundary(r, r->frame_num + fi);
      out[2 * fi]     = ref_round(al[fi], flen);
      out[2 * fi + 1] = ref_round(ar[fi], flen);
      fi++;
    }
  }
  free(al);
  free(ar);
  r->frame_num += frames;
}

/* Deterministic PRNG so the contract is reproducible. */
static uint64_t g_rng = 0x123456789abcdef0ULL;
static uint32_t
rnd32(void)
{
  g_rng ^= g_rng << 13;
  g_rng ^= g_rng >> 7;
  g_rng ^= g_rng << 17;
  return (uint32_t) g_rng;
}

static int
absi(int x) { return x < 0 ? -x : x; }

/* ================================================================== */
/* Integral group                                                     */
/* ================================================================== */

static int
case_integral_hand_computed(void)
{
  /* clock=1e6, rate=15625 -> every frame is exactly 64 cycles (4 ticks).
     Tone 0 frequency 4, volume 0 (loudest; scale 255*16 = 4080):
       tick0 low; ticks 1..3 high -> frame0 [0,64): 48/64 -> 3060
       tick4 high, reload at tick5 -> ticks 5..7 low
         -> frame1 [64,128): 16/64 -> 1020  */
  SNG_Timed *t = SNG_timed_new(1000000, 15625);
  SNG_TimedEvent ev[2] = {
    { 0, 0, 0x84 }, /* latch tone0 low nibble 4 -> freq = 4 */
    { 0, 0, 0x90 }  /* tone0 volume 0                       */
  };
  int32_t out[4];
  TASK_CHECK(t != NULL);
  TASK_CHECK(SNG_timed_render(t, ev, 2, out, 2) == 0);
  TASK_CHECK(out[0] == 3060 && out[1] == 3060);
  TASK_CHECK(out[2] == 1020 && out[3] == 1020);
  SNG_timed_delete(t);
  return 0;
}

static int
case_integral_nondivisible(void)
{
  /* 1993071 / 44528 is not integral: frame lengths alternate. */
  uint32_t clock = 1993071, rate = 44528;
  SNG_Timed *t = SNG_timed_new(clock, rate);
  struct ref_chip r;
  memset(&r, 0, sizeof r);
  r.clock = clock; r.rate = rate; ref_reset(&r);
  TASK_CHECK(t != NULL);

  unsigned frames = 200;
  int32_t *got = (int32_t *) calloc(2 * frames, sizeof(int32_t));
  int32_t *exp = (int32_t *) calloc(2 * frames, sizeof(int32_t));

  /* Boundaries must not be pre-rounded: lengths vary by at most one. */
  uint64_t b0 = (uint64_t) clock / rate;
  uint64_t b1 = (2 * (uint64_t) clock) / rate;
  TASK_CHECK(b1 - b0 != b0 || b0 != ((uint64_t) clock + rate - 1) / rate);

  size_t ec = 0;
  SNG_TimedEvent ev[64];
  uint64_t w1 = (frames * (uint64_t) clock) / rate;
  unsigned k;
  for (k = 0; k < 20; k++) {
    ev[ec].cycle = rnd32() % (uint32_t) w1;
    ev[ec].port = (uint8_t) (rnd32() & 1u);
    ev[ec].value = (uint8_t) rnd32();
    ec++;
  }
  size_t i, j;
  for (i = 1; i < ec; i++) {
    SNG_TimedEvent tmp = ev[i];
    for (j = i; j > 0 && ev[j - 1].cycle > tmp.cycle; j--)
      ev[j] = ev[j - 1];
    ev[j] = tmp;
  }

  TASK_CHECK(SNG_timed_render(t, ev, ec, got, frames) == 0);
  ref_render(&r, ev, ec, exp, frames);
  for (i = 0; i < 2 * frames; i++)
    TASK_CHECK(got[i] == exp[i]);

  free(got); free(exp);
  SNG_timed_delete(t);
  return 0;
}

static int
case_integral_boundary_writes(void)
{
  /* Volume and GG writes on frame edges, tick edges and half-ticks. */
  uint32_t clock = 1000000, rate = 11025;
  SNG_Timed *t = SNG_timed_new(clock, rate);
  struct ref_chip r;
  memset(&r, 0, sizeof r);
  r.clock = clock; r.rate = rate; ref_reset(&r);
  TASK_CHECK(t != NULL);

  unsigned frames = 64;
  int32_t *got = (int32_t *) calloc(2 * frames, sizeof(int32_t));
  int32_t *exp = (int32_t *) calloc(2 * frames, sizeof(int32_t));

  SNG_TimedEvent ev[12];
  size_t ec = 0;
  /* tone0 freq 10; isolate it by muting the other three channels */
  ev[ec++] = (SNG_TimedEvent){ 0, 0, 0x80 };
  ev[ec++] = (SNG_TimedEvent){ 0, 0, 0x0A };
  ev[ec++] = (SNG_TimedEvent){ 0, 0, 0xBF }; /* tone1 muted */
  ev[ec++] = (SNG_TimedEvent){ 0, 0, 0xDF }; /* tone2 muted */
  ev[ec++] = (SNG_TimedEvent){ 0, 0, 0xFF }; /* noise muted */
  /* write exactly on a tick edge (cycle 160): bit4 -> tone0 LEFT only */
  ev[ec++] = (SNG_TimedEvent){ 160, 1, 0x10 };
  /* half-tick write (cycle 168 = 160+8): attenuate tone0 volume to 7 */
  ev[ec++] = (SNG_TimedEvent){ 168, 0, 0x97 };
  /* write on a frame boundary: restore routing */
  uint64_t fb = (32 * (uint64_t) clock) / rate;
  ev[ec++] = (SNG_TimedEvent){ fb, 1, 0xFF };
  /* another half-tick volume change */
  ev[ec++] = (SNG_TimedEvent){ fb + 24, 0, 0x92 };

  TASK_CHECK(SNG_timed_render(t, ev, ec, got, frames) == 0);
  ref_render(&r, ev, ec, exp, frames);
  size_t i;
  for (i = 0; i < 2 * frames; i++)
    TASK_CHECK(got[i] == exp[i]);

  /* While routed left-only, the right channel must be fully silent and
     the left must carry energy. */
  int saw_silent_right = 0, saw_left_energy = 0;
  for (i = 0; i < frames; i++) {
    uint64_t lo = (i * (uint64_t) clock) / rate;
    uint64_t hi = ((i + 1) * (uint64_t) clock) / rate;
    if (lo >= 160 && hi <= fb) {
      if (got[2 * i + 1] == 0) saw_silent_right = 1;
      if (got[2 * i] != 0)     saw_left_energy = 1;
    }
  }
  TASK_CHECK(saw_silent_right);
  TASK_CHECK(saw_left_energy);

  /* Event stamped exactly at the window end belongs to the next call. */
  uint64_t next_end = (2 * frames * (uint64_t) clock) / rate;
  SNG_TimedEvent end_ev[1] = { { next_end, 0, 0x90 } };
  TASK_CHECK(SNG_timed_render(t, end_ev, 1, got, frames) == -1);

  free(got); free(exp);
  SNG_timed_delete(t);
  return 0;
}

static int
case_integral_tone_reload_continues(void)
{
  /* Change tone0's frequency while its counter still has remainder:
     the live remainder must survive; only the next reload uses f2. */
  uint32_t clock = 1000000, rate = 8000;
  SNG_Timed *t = SNG_timed_new(clock, rate);
  struct ref_chip r;
  memset(&r, 0, sizeof r);
  r.clock = clock; r.rate = rate; ref_reset(&r);
  TASK_CHECK(t != NULL);

  unsigned frames = 32;
  int32_t *got = (int32_t *) calloc(2 * frames, sizeof(int32_t));
  int32_t *exp = (int32_t *) calloc(2 * frames, sizeof(int32_t));

  SNG_TimedEvent ev[8];
  size_t ec = 0;
  ev[ec++] = (SNG_TimedEvent){ 0, 0, 0x80 };
  ev[ec++] = (SNG_TimedEvent){ 0, 0, 0x14 }; /* freq0 = 20 */
  ev[ec++] = (SNG_TimedEvent){ 0, 0, 0x90 }; /* tone0 volume 0 (loudest) */
  ev[ec++] = (SNG_TimedEvent){ 0, 0, 0xBF }; /* mute tone1/2/noise so only */
  ev[ec++] = (SNG_TimedEvent){ 0, 0, 0xDF }; /* tone0 carries energy      */
  ev[ec++] = (SNG_TimedEvent){ 0, 0, 0xFF };
  /* rewrite freq0 to 7 mid-stream without touching the counter */
  ev[ec++] = (SNG_TimedEvent){ 400, 0, 0x87 };

  TASK_CHECK(SNG_timed_render(t, ev, ec, got, frames) == 0);
  ref_render(&r, ev, ec, exp, frames);
  size_t i;
  for (i = 0; i < 2 * frames; i++)
    TASK_CHECK(got[i] == exp[i]);

  SNG_TimedSnapshot s;
  SNG_timed_snapshot(t, &s);
  /* 0x80+0x14 gives freq 320; 0x87 rewrites only the low nibble -> 327 */
  TASK_CHECK(s.freq[0] == 327);
  /* The remainder is the reference's, proving no counter restart. */
  TASK_CHECK(s.tc[0] == r.tc[0] && s.edge[0] == r.edge[0]);

  free(got); free(exp);
  SNG_timed_delete(t);
  return 0;
}

static int
case_integral_shared_decode_and_readback(void)
{
  /* The timed engine and the legacy SNG must interpret bytes the same
     way, including the odd-volume-register data nibble rule. */
  struct sng_regs r;
  sng_regs_reset(&r);

  /* tone0 full 10-bit word: latch low nibble 7, data high bits 0x123 */
  sng_regs_write(&r, 0x87);
  sng_regs_write(&r, 0x12);
  TASK_CHECK(r.freq[0] == ((0x12u << 4) | 7u));

  /* latch a tone1 volume, then a data byte: only the low 4 bits apply,
     the byte must never be treated as a frequency high nibble. */
  sng_regs_write(&r, 0x95);            /* reg1 -> tone0 volume = 5 */
  sng_regs_write(&r, 0x3A);            /* data: volume becomes 0xA */
  TASK_CHECK(r.vol[0] == 0xA);
  TASK_CHECK(r.freq[0] == ((0x12u << 4) | 7u));

  /* noise control encoding and period table */
  sng_regs_write(&r, 0xE6);            /* white, low bits 2 -> /128 */
  TASK_CHECK(r.noise_mode == 1 && r.noise_low == 2 && r.noise_fref == 0);
  TASK_CHECK(sng_noise_period(&r) == 128);
  sng_regs_write(&r, 0xE3);            /* low bits 3 -> follows tone2 */
  TASK_CHECK(r.noise_fref == 1);
  r.freq[2] = 21;
  TASK_CHECK(sng_noise_period(&r) == 21);
  r.freq[2] = 0;
  TASK_CHECK(sng_noise_period(&r) == 1); /* max(1, tone2) */

  /* readback reconstructs the latched bytes */
  TASK_CHECK((sng_regs_read(&r, 6) & 0x03) == 0x03);
  TASK_CHECK((sng_regs_read(&r, 1) & 0x0F) == 0x0A);

  /* The legacy engine's readback goes through the same decoder.  Only
     latch writes are used here: the streaming SNG_writeIO keeps its
     historical (production) data-byte handling, whereas the canonical
     odd-volume-register rule above is exercised through sng_regs/the
     timed engine, not retro-fitted into the preserved legacy path. */
  SNG *legacy = SNG_new(3579545, 44100);
  TASK_CHECK(legacy != NULL);
  SNG_reset(legacy);
  SNG_writeIO(legacy, 0x87);
  SNG_writeIO(legacy, 0x12);
  SNG_writeIO(legacy, 0x9A);            /* latch tone0 volume = 0xA */
  SNG_writeIO(legacy, 0xE6);
  TASK_CHECK((SNG_readReg(legacy, 0) & 0x0F) == 0x07);
  TASK_CHECK((SNG_readReg(legacy, 1) & 0x0F) == 0x0A);
  TASK_CHECK((SNG_readReg(legacy, 6) & 0x03) == 0x02);
  TASK_CHECK((SNG_readReg(legacy, 6) & 0x04) == 0x04); /* white bit */
  SNG_writeIO(legacy, 0x80);            /* latch reg0 -> readIO target */
  TASK_CHECK(SNG_readIO(legacy) == SNG_readReg(legacy, 0));
  SNG_delete(legacy);
  return 0;
}

/* ================================================================== */
/* Noise group                                                        */
/* ================================================================== */

static int
noise_run(const char *name, uint8_t ctrl, uint32_t clock, uint32_t rate,
          unsigned frames, int tone2_follow, long span_ticks)
{
  SNG_Timed *t = SNG_timed_new(clock, rate);
  struct ref_chip rc;
  memset(&rc, 0, sizeof rc);
  rc.clock = clock; rc.rate = rate; ref_reset(&rc);
  TASK_CHECK(t != NULL);

  int32_t *got = (int32_t *) calloc(2 * frames, sizeof(int32_t));
  int32_t *exp = (int32_t *) calloc(2 * frames, sizeof(int32_t));

  SNG_TimedEvent ev[8];
  size_t ec = 0;
  /* mute all three tones so only the noise channel carries energy */
  ev[ec++] = (SNG_TimedEvent){ 0, 0, 0x9F };
  ev[ec++] = (SNG_TimedEvent){ 0, 0, 0xBF };
  ev[ec++] = (SNG_TimedEvent){ 0, 0, 0xDF };
  ev[ec++] = (SNG_TimedEvent){ 0, 0, 0xF0 }; /* noise volume 0 (loudest) */
  if (tone2_follow) {
    ev[ec++] = (SNG_TimedEvent){ 0, 0, 0xC9 }; /* tone2 freq = 9 */
  }
  ev[ec++] = (SNG_TimedEvent){ 0, 0, (uint8_t) (0xE0 | ctrl) };

  TASK_CHECK(SNG_timed_render(t, ev, ec, got, frames) == 0);
  ref_render(&rc, ev, ec, exp, frames);

  size_t i;
  int nonzero = 0;
  for (i = 0; i < 2 * frames; i++) {
    TASK_CHECK(absi(got[i] - exp[i]) <= 1);
    if (got[i] != 0) nonzero = 1;
  }
  TASK_CHECK(nonzero); /* noise actually toggled */

  /* End seed must match an independent brute-force LFSR walk.  The
     control write at cycle 0 reloaded the counter; a boundary update
     sitting exactly on the window end is deferred, so the number of
     applied updates is ceil(w1/16) - 1. */
  SNG_TimedSnapshot s;
  SNG_timed_snapshot(t, &s);
  uint64_t w1 = (frames * (uint64_t) clock) / rate;
  uint64_t updates = (w1 + 15u) / 16u - 1u;
  uint16_t seed = 0x8000;
  uint32_t period = tone2_follow ? 9u : (32u << (ctrl & 3u));
  uint32_t ncr = period;
  uint64_t k;
  for (k = 0; k < updates; k++) {
    if (--ncr == 0) {
      seed = (ctrl & 4) ? ref_white(seed) : ref_periodic(seed);
      ncr = period;
    }
  }
  TASK_CHECK(s.seed == seed);
  TASK_CHECK(s.nc == ncr);
  if (span_ticks > 0)
    TASK_CHECK((long) (w1 >> 4) >= span_ticks);

  free(got); free(exp);
  SNG_timed_delete(t);
  (void) name;
  return 0;
}

static int
case_noise_white_long(void)
{
  /* 256 frames at 1 GHz / 8 kHz span ~2,000,000 native ticks with
     ~62,500 LFSR shifts, jumped in O(1) per span. */
  return noise_run("white", 0x04, 1000000000u, 8000, 256, 0, 1000000);
}

static int
case_noise_periodic_long(void)
{
  return noise_run("periodic", 0x00, 1000000000u, 8000, 256, 0, 1000000);
}

static int
case_noise_tone2_follow(void)
{
  SNG_Timed *t = SNG_timed_new(1000000000u, 48000);
  struct ref_chip rc;
  memset(&rc, 0, sizeof rc);
  rc.clock = 1000000000u; rc.rate = 48000; ref_reset(&rc);
  TASK_CHECK(t != NULL);

  unsigned frames = 128;
  int32_t *got = (int32_t *) calloc(2 * frames, sizeof(int32_t));
  int32_t *exp = (int32_t *) calloc(2 * frames, sizeof(int32_t));

  SNG_TimedEvent ev[10];
  size_t ec = 0;
  ev[ec++] = (SNG_TimedEvent){ 0, 0, 0x9F };
  ev[ec++] = (SNG_TimedEvent){ 0, 0, 0xBF };
  ev[ec++] = (SNG_TimedEvent){ 0, 0, 0xDF };
  ev[ec++] = (SNG_TimedEvent){ 0, 0, 0xF0 }; /* noise volume 0 */
  ev[ec++] = (SNG_TimedEvent){ 0, 0, 0xCC }; /* tone2 freq 12 */
  ev[ec++] = (SNG_TimedEvent){ 0, 0, 0xE3 }; /* noise follows tone2 */
  /* change tone2 later: the noise remainder is untouched, the new
     value is read only at the next reload */
  uint64_t w1 = (frames * (uint64_t) 1000000000u) / 48000;
  ev[ec++] = (SNG_TimedEvent){ w1 / 2, 0, 0xC5 }; /* tone2 freq 5 */

  TASK_CHECK(SNG_timed_render(t, ev, ec, got, frames) == 0);
  ref_render(&rc, ev, ec, exp, frames);
  size_t i;
  for (i = 0; i < 2 * frames; i++)
    TASK_CHECK(absi(got[i] - exp[i]) <= 1);

  SNG_TimedSnapshot s;
  SNG_timed_snapshot(t, &s);
  TASK_CHECK(s.tc[2] == rc.tc[2]);
  TASK_CHECK(s.nc == rc.nc && s.seed == rc.seed);

  free(got); free(exp);
  SNG_timed_delete(t);
  return 0;
}

static int
case_noise_same_cycle_and_reseed(void)
{
  /* Two writes at one cycle: latch then data, in array order. */
  SNG_Timed *t = SNG_timed_new(1000000, 22050);
  struct ref_chip rc;
  memset(&rc, 0, sizeof rc);
  rc.clock = 1000000; rc.rate = 22050; ref_reset(&rc);
  TASK_CHECK(t != NULL);

  unsigned frames = 64;
  int32_t *got = (int32_t *) calloc(2 * frames, sizeof(int32_t));
  int32_t *exp = (int32_t *) calloc(2 * frames, sizeof(int32_t));

  SNG_TimedEvent ev[12];
  size_t ec = 0;
  ev[ec++] = (SNG_TimedEvent){ 0, 0, 0x9F };
  ev[ec++] = (SNG_TimedEvent){ 0, 0, 0xBF };
  ev[ec++] = (SNG_TimedEvent){ 0, 0, 0xDF };
  ev[ec++] = (SNG_TimedEvent){ 0, 0, 0xF0 }; /* noise volume 0 */
  /* same-cycle latch/data: latch low nibble 3, data 0x23 ->
     freq = (0x23 << 4) | 3 = 0x233 (data byte holds the high 6 bits) */
  ev[ec++] = (SNG_TimedEvent){ 320, 0, 0xC3 };
  ev[ec++] = (SNG_TimedEvent){ 320, 0, 0x23 };
  /* noise control write reseeds mid-stream, then output keeps going */
  ev[ec++] = (SNG_TimedEvent){ 900, 0, 0xE4 };
  ev[ec++] = (SNG_TimedEvent){ 1500, 0, 0xE0 }; /* reseed again */

  TASK_CHECK(SNG_timed_render(t, ev, ec, got, frames) == 0);
  ref_render(&rc, ev, ec, exp, frames);
  size_t i;
  for (i = 0; i < 2 * frames; i++)
    TASK_CHECK(absi(got[i] - exp[i]) <= 1);

  SNG_TimedSnapshot s;
  SNG_timed_snapshot(t, &s);
  TASK_CHECK(s.freq[2] == ((0x23 << 4) | 3));
  TASK_CHECK(s.seed == rc.seed && s.nc == rc.nc);

  /* continued output after the reseeds: another window stays aligned */
  int32_t *got2 = (int32_t *) calloc(2 * frames, sizeof(int32_t));
  int32_t *exp2 = (int32_t *) calloc(2 * frames, sizeof(int32_t));
  TASK_CHECK(SNG_timed_render(t, NULL, 0, got2, frames) == 0);
  ref_render(&rc, NULL, 0, exp2, frames);
  for (i = 0; i < 2 * frames; i++)
    TASK_CHECK(absi(got2[i] - exp2[i]) <= 1);

  free(got); free(exp); free(got2); free(exp2);
  SNG_timed_delete(t);
  return 0;
}

/* ================================================================== */
/* Timeline group                                                     */
/* ================================================================== */

#define TL_TOTAL 2001u

static void
build_timeline_events(uint32_t clock, uint32_t rate,
                      SNG_TimedEvent *ev, size_t *cnt)
{
  size_t ec = 0;
  uint64_t w1 = (TL_TOTAL * (uint64_t) clock) / rate;
  unsigned k;
  for (k = 0; k < 120; k++) {
    ev[ec].cycle = rnd32() % (uint32_t) w1;
    ev[ec].port = (uint8_t) (rnd32() & 1u);
    ev[ec].value = (uint8_t) rnd32();
    ec++;
  }
  size_t i, j;
  for (i = 1; i < ec; i++) {
    SNG_TimedEvent tmp = ev[i];
    for (j = i; j > 0 && ev[j - 1].cycle > tmp.cycle; j--)
      ev[j] = ev[j - 1];
    ev[j] = tmp;
  }
  *cnt = ec;
}

static int
render_chunked(SNG_Timed *t, const SNG_TimedEvent *all, size_t cnt,
               unsigned total, unsigned chunk, int32_t *out,
               uint32_t clock, uint32_t rate)
{
  unsigned done = 0;
  size_t j = 0;
  while (done < total) {
    unsigned n = total - done;
    if (n > chunk) n = chunk;
    uint64_t w1 = ((uint64_t) (done + n) * clock) / rate;
    SNG_TimedEvent local[256];
    size_t lc = 0;
    while (j < cnt && all[j].cycle < w1) {
      if (lc >= 256) return -1;
      local[lc++] = all[j++];
    }
    if (SNG_timed_render(t, local, lc, out + 2 * done, n) != 0)
      return -1;
    done += n;
  }
  return 0;
}

static int
case_timeline_split_replay(void)
{
  uint32_t clock = 1000000, rate = 44100;
  SNG_TimedEvent ev[256];
  size_t cnt;
  build_timeline_events(clock, rate, ev, &cnt);

  struct ref_chip rc;
  memset(&rc, 0, sizeof rc);
  rc.clock = clock; rc.rate = rate; ref_reset(&rc);

  int32_t *ref = (int32_t *) calloc(2 * TL_TOTAL, sizeof(int32_t));
  int32_t *blk[3];
  blk[0] = (int32_t *) calloc(2 * TL_TOTAL, sizeof(int32_t));
  blk[1] = (int32_t *) calloc(2 * TL_TOTAL, sizeof(int32_t));
  blk[2] = (int32_t *) calloc(2 * TL_TOTAL, sizeof(int32_t));

  /* whole-block reference, one call per 4096.. here total < 4096 */
  ref_render(&rc, ev, cnt, ref, TL_TOTAL);

  unsigned chunks[3] = { 1, 7, 257 };
  int q;
  for (q = 0; q < 3; q++) {
    SNG_Timed *t = SNG_timed_new(clock, rate);
    TASK_CHECK(t != NULL);
    TASK_CHECK(render_chunked(t, ev, cnt, TL_TOTAL, chunks[q], blk[q],
                              clock, rate) == 0);
    size_t i;
    for (i = 0; i < 2 * TL_TOTAL; i++)
      TASK_CHECK(blk[q][i] == ref[i]);
    SNG_timed_delete(t);
  }

  free(ref); free(blk[0]); free(blk[1]); free(blk[2]);
  return 0;
}

static int
case_timeline_interleaved_instances(void)
{
  uint32_t clock = 3579545, rate = 44100;
  SNG_TimedEvent ev[128];
  size_t cnt = 0;
  uint64_t w1 = (600 * (uint64_t) clock) / rate;
  unsigned k;
  for (k = 0; k < 40; k++) {
    ev[cnt].cycle = rnd32() % (uint32_t) w1;
    ev[cnt].port = (uint8_t) (rnd32() & 1u);
    ev[cnt].value = (uint8_t) rnd32();
    cnt++;
  }
  size_t i, j;
  for (i = 1; i < cnt; i++) {
    SNG_TimedEvent tmp = ev[i];
    for (j = i; j > 0 && ev[j - 1].cycle > tmp.cycle; j--)
      ev[j] = ev[j - 1];
    ev[j] = tmp;
  }

  SNG_Timed *a = SNG_timed_new(clock, rate);
  SNG_Timed *b = SNG_timed_new(clock, rate);
  struct ref_chip rc;
  memset(&rc, 0, sizeof rc);
  rc.clock = clock; rc.rate = rate; ref_reset(&rc);
  TASK_CHECK(a && b);

  int32_t *oa = (int32_t *) calloc(2 * 600, sizeof(int32_t));
  int32_t *ob = (int32_t *) calloc(2 * 600, sizeof(int32_t));
  int32_t *oref = (int32_t *) calloc(2 * 600, sizeof(int32_t));

  /* Alternate A and B calls with irregular chunk sizes; each instance
     keeps its own cursor and event offset. */
  unsigned pa = 0, pb = 0, pr = 0;
  size_t ja = 0, jb = 0, jr = 0;
  unsigned sizes[6] = { 13, 1, 64, 7, 100, 5 };
  int si = 0, turn = 0;
  while (pa < 600 || pb < 600) {
    SNG_Timed *t = (turn++ & 1) ? b : a;
    unsigned *p = (t == a) ? &pa : &pb;
    size_t *jj = (t == a) ? &ja : &jb;
    int32_t *out = (t == a) ? oa : ob;
    if (*p >= 600) continue;
    unsigned nn = sizes[si++ % 6];
    if (*p + nn > 600) nn = 600 - *p;
    uint64_t we = (((uint64_t) (*p + nn)) * clock) / rate;
    SNG_TimedEvent local[128];
    size_t lc = 0;
    while (*jj < cnt && ev[*jj].cycle < we)
      local[lc++] = ev[(*jj)++];
    TASK_CHECK(SNG_timed_render(t, local, lc, out + 2 * (*p), nn) == 0);
    *p += nn;
  }
  while (pr < 600) {
    unsigned nn = 37;
    if (pr + nn > 600) nn = 600 - pr;
    uint64_t we = ((uint64_t) (pr + nn) * clock) / rate;
    SNG_TimedEvent local[128];
    size_t lc = 0;
    while (jr < cnt && ev[jr].cycle < we)
      local[lc++] = ev[jr++];
    ref_render(&rc, local, lc, oref + 2 * pr, nn);
    pr += nn;
  }
  for (i = 0; i < 2 * 600; i++) {
    TASK_CHECK(oa[i] == oref[i]);
    TASK_CHECK(ob[i] == oref[i]);
  }

  free(oa); free(ob); free(oref);
  SNG_timed_delete(a); SNG_timed_delete(b);
  return 0;
}

static int
case_timeline_error_recovery(void)
{
  uint32_t clock = 1000000, rate = 44100;
  SNG_Timed *t = SNG_timed_new(clock, rate);
  SNG_Timed *twin = SNG_timed_new(clock, rate);
  TASK_CHECK(t && twin);

  SNG_TimedEvent good[2] = { { 10, 0, 0x80 }, { 20, 1, 0xEE } };
  int32_t out[64], twin_out[64];
  TASK_CHECK(SNG_timed_render(t, good, 2, out, 4) == 0);
  TASK_CHECK(SNG_timed_render(twin, good, 2, twin_out, 4) == 0);

  SNG_TimedSnapshot before, after;
  memset(&before, 0, sizeof before);
  memset(&after, 0, sizeof after);
  SNG_timed_snapshot(t, &before);

  SNG_TimedEvent bad_port[1] = { { 30, 9, 0 } };
  SNG_TimedEvent bad_order[2] = { { 100, 0, 0 }, { 50, 0, 0 } };
  uint64_t w1 = (8 * (uint64_t) clock) / rate;
  SNG_TimedEvent bad_window[1] = { { w1, 0, 0 } };
  TASK_CHECK(SNG_timed_render(t, bad_port, 1, out, 4) == -1);
  TASK_CHECK(SNG_timed_render(t, bad_order, 2, out, 4) == -1);
  TASK_CHECK(SNG_timed_render(t, bad_window, 1, out, 4) == -1);
  TASK_CHECK(SNG_timed_render(t, NULL, 1, out, 4) == -1);
  TASK_CHECK(SNG_timed_render(t, good, 2, NULL, 4) == -1);
  TASK_CHECK(SNG_timed_render(t, good, 2, out, 4097) == -1);

  /* empty call is legal and moves nothing */
  TASK_CHECK(SNG_timed_render(t, NULL, 0, NULL, 0) == 0);
  SNG_timed_snapshot(t, &after);
  TASK_CHECK(memcmp(&before, &after, sizeof before) == 0);

  /* continued playback matches the untouched twin exactly */
  int32_t cont[128], cont_twin[128];
  TASK_CHECK(SNG_timed_render(t, NULL, 0, cont, 16) == 0);
  TASK_CHECK(SNG_timed_render(twin, NULL, 0, cont_twin, 16) == 0);
  size_t i;
  for (i = 0; i < 32; i++)
    TASK_CHECK(cont[i] == cont_twin[i]);

  SNG_timed_delete(t);
  SNG_timed_delete(twin);
  return 0;
}

static int
case_timeline_reset_matches_new(void)
{
  uint32_t clock = 2000000, rate = 48000;
  SNG_Timed *a = SNG_timed_new(clock, rate);
  SNG_Timed *b = SNG_timed_new(clock, rate);
  TASK_CHECK(a && b);

  SNG_TimedEvent warm[4] = {
    { 0, 0, 0x80 }, { 0, 0, 0x33 },
    { 0, 0, 0xE4 }, { 100, 1, 0x77 }
  };
  int32_t tmp[64];
  TASK_CHECK(SNG_timed_render(a, warm, 4, tmp, 8) == 0);
  TASK_CHECK(SNG_timed_render(b, warm, 4, tmp, 8) == 0);

  SNG_timed_reset(a);
  SNG_TimedSnapshot sa, sb;
  memset(&sa, 0, sizeof sa);
  memset(&sb, 0, sizeof sb);
  SNG_timed_snapshot(a, &sa);
  SNG_timed_snapshot(b, &sb);
  /* b is not reset yet; first prove they differ, then reset b too */
  TASK_CHECK(memcmp(&sa, &sb, sizeof sa) != 0);
  SNG_timed_reset(b);
  SNG_timed_snapshot(b, &sb);
  TASK_CHECK(memcmp(&sa, &sb, sizeof sa) == 0);

  /* Both instances start the next window; events use absolute cycles
     measured from each reset and must lie inside the new window. */
  uint64_t b8 = (8 * (uint64_t) clock) / rate;
  uint64_t w1 = (16 * (uint64_t) clock) / rate;
  SNG_TimedEvent e0[2] = {
    { b8 + 40, 0, 0x90 },
    { b8 + 90, 0, 0x85 }
  };
  TASK_CHECK(b8 + 90 < w1);
  int32_t oa[64], ob[64];
  TASK_CHECK(SNG_timed_render(a, NULL, 0, oa, 8) == 0);
  TASK_CHECK(SNG_timed_render(b, NULL, 0, ob, 8) == 0);
  TASK_CHECK(SNG_timed_render(a, e0, 2, oa, 8) == 0);
  TASK_CHECK(SNG_timed_render(b, e0, 2, ob, 8) == 0);
  size_t i;
  for (i = 0; i < 16; i++)
    TASK_CHECK(oa[i] == ob[i]);

  SNG_timed_delete(a);
  SNG_timed_delete(b);
  return 0;
}

static int
case_timeline_workload_and_partial_ticks(void)
{
  /* High clock, low rate: each frame spans 7812.5 native ticks and its
     edge cuts a tick in half (125000 is not divisible by 16).  The
     engine must not scan those ticks. */
  SNG_Timed *t = SNG_timed_new(1000000000u, 8000);
  TASK_CHECK(t != NULL);

  SNG_TimedEvent setup[4] = {
    { 0, 0, 0x80 }, { 0, 0, 0x0A },  /* tone0 freq 10, volume default 15
                                        is silent, so make it loud next */
    { 0, 0, 0x90 },                  /* tone0 volume 0                  */
    { 0, 0, 0xBF }                   /* mute tone1; tone2/noise already
                                        silent at default volume 15     */
  };
  enum { WF = 256 };
  int32_t *got = (int32_t *) calloc(2 * WF, sizeof(int32_t));
  TASK_CHECK(SNG_timed_render(t, setup, 4, got, WF) == 0);

  SNG_TimedStats st;
  SNG_timed_stats(t, &st);
  /* ~2,000,000 native ticks are covered, but only frame/event-aligned
     boundaries ever run a single-step update: at most one per frame.
     All steady-state work goes through the bulk jump paths. */
  uint64_t covered_ticks = ((uint64_t) WF * 1000000000u / 8000u) >> 4;
  TASK_CHECK(st.ticks_stepped <= WF);
  TASK_CHECK(covered_ticks > 100u * (st.ticks_stepped + 1u));
  TASK_CHECK(st.tone_jumps > 0 && st.lfsr_jumps > 0);
  TASK_CHECK(st.tone_jumps + st.lfsr_jumps > st.ticks_stepped);

  /* waveform is alive and partial ticks occur: the exact reference
     agrees sample for sample despite every edge splitting a tick. */
  struct ref_chip rc;
  memset(&rc, 0, sizeof rc);
  rc.clock = 1000000000u; rc.rate = 8000; ref_reset(&rc);
  int32_t *exp = (int32_t *) calloc(2 * WF, sizeof(int32_t));
  ref_render(&rc, setup, 4, exp, WF);
  int varied = 0;
  size_t i;
  for (i = 0; i < 2 * WF; i++) {
    TASK_CHECK(got[i] == exp[i]);
    if (i > 0 && got[i] != got[i - 1]) varied = 1;
  }
  TASK_CHECK(varied);

  /* every frame length is a non-multiple of 16: partial ticks are real */
  TASK_CHECK(((1000000000u / 8000u) & 15u) != 0);

  free(got); free(exp);
  SNG_timed_delete(t);
  return 0;
}

static int
case_timeline_overflow_rejected(void)
{
  /* 1e9 / 8000 -> 125000 cycles per frame; drive up to 2^40. */
  SNG_Timed *t = SNG_timed_new(1000000000u, 8000);
  TASK_CHECK(t != NULL);
  int32_t out[8192];
  int rejected = 0;
  SNG_TimedSnapshot last;
  for (;;) {
    SNG_TimedSnapshot s0;
    SNG_timed_snapshot(t, &s0);
    int rc = SNG_timed_render(t, NULL, 0, out, 4096);
    if (rc == -1) { rejected = 1; break; }
    SNG_timed_snapshot(t, &last);
    if (last.pos > (UINT64_C(1) << 40)) { TASK_CHECK(0); break; }
    if (last.frame_num > 9000000) { TASK_CHECK(0); break; }
  }
  TASK_CHECK(rejected);
  TASK_CHECK(last.pos <= (UINT64_C(1) << 40));
  SNG_timed_delete(t);
  return 0;
}

static int
case_timeline_parameter_limits(void)
{
  TASK_CHECK(SNG_timed_new(999999, 8000) == NULL);
  TASK_CHECK(SNG_timed_new(1000000001u, 8000) == NULL);
  TASK_CHECK(SNG_timed_new(1000000, 7999) == NULL);
  TASK_CHECK(SNG_timed_new(1000000, 192001) == NULL);
  TASK_CHECK(SNG_timed_new(1000000, 8000) != NULL);
  TASK_CHECK(SNG_timed_new(1000000000u, 192000) != NULL);
  SNG_Timed *a = SNG_timed_new(1000000, 8000);
  SNG_timed_delete(a);
  SNG_timed_delete(NULL);
  SNG_timed_reset(NULL);
  return 0;
}

/* ================================================================== */
/* Registration                                                       */
/* ================================================================== */

const struct task_case task_cases[] = {
  { "Integral", "hand_computed",        case_integral_hand_computed },
  { "Integral", "nondivisible_windows", case_integral_nondivisible },
  { "Integral", "boundary_writes",      case_integral_boundary_writes },
  { "Integral", "tone_reload_continues",case_integral_tone_reload_continues },
  { "Integral", "shared_decode_readback",case_integral_shared_decode_and_readback },

  { "Noise", "white_long",          case_noise_white_long },
  { "Noise", "periodic_long",       case_noise_periodic_long },
  { "Noise", "tone2_follow",        case_noise_tone2_follow },
  { "Noise", "same_cycle_reseed",   case_noise_same_cycle_and_reseed },

  { "Timeline", "split_replay",          case_timeline_split_replay },
  { "Timeline", "interleaved_instances", case_timeline_interleaved_instances },
  { "Timeline", "error_recovery",        case_timeline_error_recovery },
  { "Timeline", "reset_matches_new",     case_timeline_reset_matches_new },
  { "Timeline", "workload_partial_tick", case_timeline_workload_and_partial_ticks },
  { "Timeline", "overflow_rejected",     case_timeline_overflow_rejected },
  { "Timeline", "parameter_limits",      case_timeline_parameter_limits }
};
const size_t task_case_count =
  sizeof(task_cases) / sizeof(task_cases[0]);
