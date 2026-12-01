/*
  sng_timed.c -- Cycle-timed integral renderer for the SN76489.

  Time model
  ----------
  Master clock cycles are the unit of everything.  Native tick k covers
  master cycles [16k, 16(k+1)); its level is the edge/seed produced by
  the update at boundary 16k.  Register writes carry absolute cycle
  stamps and are applied before that update when they share the
  boundary.  Output frame n covers the exact rational interval
  [n*clock/rate, (n+1)*clock/rate); boundaries are never rounded ahead
  of time, and an event stamped exactly on a boundary belongs to the
  frame on the right.

  Cursor invariant
  ----------------
  At cursor cycle `cur`, edge/tc (tones) and seed/nc (noise) are the
  head state of the native tick containing cur: its level plus the
  down-counter remainder that the next boundary decrements.  Spans
  integrate up to the next event or frame edge; when they stop on a
  tick boundary they leave the pre-decrement head state, so the main
  loop applies same-cycle writes first and then performs exactly one
  boundary update with the fresh register values.

  Cost model
  ----------
  Steady-state spans are never walked tick by tick:
    - tone channels reduce long spans to O(1) periodic block sums over
      the reload counter while keeping the live remainder;
    - the noise LFSR uses precomputed orbit/prefix tables, so any number
      of shifts is an O(1) jump that returns both the end seed and the
      exact high-tick count of the skipped interval.
  Work grows with frame and event counts, not with span length.  All
  allocation happens in SNG_timed_new; render() allocates nothing.

  The register decoder is the shared production one in sng_regs.h.
*/
#include "sng_timed.h"
#include "sng_regs.h"

#include <stdlib.h>
#include <string.h>

#define SNG_TICK_DIV      16u
#define SNG_MAX_FRAMES    4096u
#define SNG_MAX_CYCLES    (UINT64_C(1) << 40)
#define SNG_LFSR_STATES   65536u

struct lfsr_orbit {
  uint32_t  len;        /* orbit length in states */
  uint32_t  cycle_ones; /* high bits emitted during one full orbit */
  uint16_t *st;         /* orbit states, st[0..len-1] */
  uint16_t *pref;       /* prefix high counts, pref[0]=0 */
  uint16_t *pos;        /* state -> orbit index + 1, 0 = unseen */
};

struct sng_timed {
  uint32_t clock;
  uint32_t rate;

  /* timing cursor */
  uint64_t pos;         /* master cycles already rendered */
  uint64_t frame_num;   /* next output frame index */
  uint64_t update_at;   /* aligned cycle with a pending tick update */

  /* chip state */
  struct sng_regs regs;
  uint8_t  gg;
  uint32_t tc[3];       /* tone down-counter remainders */
  uint8_t  edge[3];
  uint16_t seed;
  uint32_t nc;          /* noise down-counter remainder */

  /* noise orbits */
  struct lfsr_orbit white;
  struct lfsr_orbit periodic;

  /* render scratch (kept off the stack) */
  int64_t *acc_l;
  int64_t *acc_r;

  SNG_TimedStats stats;
};

/* ------------------------------------------------------------------ */
/* LFSR orbit tables                                                  */
/* ------------------------------------------------------------------ */

static uint16_t
white_step(uint16_t s)
{
  uint16_t fb = (uint16_t)((s ^ (s >> 3)) & 1u);
  return (uint16_t)((s >> 1) | (fb << 15));
}

static uint16_t
periodic_step(uint16_t s)
{
  return (uint16_t)((s >> 1) | ((s & 1u) << 15));
}

static void
orbit_release(struct lfsr_orbit *o)
{
  free(o->st);
  free(o->pref);
  free(o->pos);
  o->st = o->pref = o->pos = NULL;
}

static int
orbit_build(struct lfsr_orbit *o, uint16_t seed,
            uint16_t (*step)(uint16_t), int build_pos)
{
  uint32_t i, cap;
  uint16_t s = seed;

  o->len = 0;
  o->cycle_ones = 0;

  if (!build_pos) {
    /* Small orbit: measure its length first, then allocate exactly.
       orbit_index falls back to a linear scan for these. */
    cap = 0;
    do {
      s = step(s);
      if (++cap >= SNG_LFSR_STATES)
        return -1;
    } while (s != seed);
    o->pos = NULL;
  } else {
    cap = SNG_LFSR_STATES;
    o->pos = (uint16_t *) calloc(cap, sizeof(uint16_t));
    if (!o->pos)
      return -1;
  }

  o->st = (uint16_t *) malloc(cap * sizeof(uint16_t));
  o->pref = (uint16_t *) malloc((cap + 1) * sizeof(uint16_t));
  if (!o->st || !o->pref) {
    orbit_release(o);
    return -1;
  }

  o->pref[0] = 0;
  i = 0;
  s = seed;
  if (build_pos) {
    while (!o->pos[s]) {
      o->pos[s] = (uint16_t)(i + 1);
      o->st[i] = s;
      o->pref[i + 1] = (uint16_t)(o->pref[i] + (s & 1u));
      s = step(s);
      if (++i >= cap) {
        orbit_release(o);
        return -1;
      }
    }
    if (s != seed) { /* seed must sit on the orbit being walked */
      orbit_release(o);
      return -1;
    }
  } else {
    do {
      o->st[i] = s;
      o->pref[i + 1] = (uint16_t)(o->pref[i] + (s & 1u));
      s = step(s);
      i++;
    } while (s != seed && i < cap);
    if (s != seed) {
      orbit_release(o);
      return -1;
    }
  }

  o->len = i;
  o->cycle_ones = o->pref[i];
  return 0;
}

static uint32_t
orbit_index(const struct lfsr_orbit *o, uint16_t seed)
{
  if (o->pos)
    return (uint32_t) o->pos[seed] - 1u;
  /* Small orbits allocate no position table; scan their few states. */
  uint32_t i;
  for (i = 0; i < o->len; i++)
    if (o->st[i] == seed)
      return i;
  return 0; /* unreachable: every live seed lies on a built orbit */
}

/*
  Jump m shifts from `seed`.  Returns the seed after the m shifts and,
  in *high, the number of high states among the m emitted states (the
  states reached after shifts 1..m).  O(1) via orbit prefix sums.
*/
static uint16_t
orbit_jump(const struct lfsr_orbit *o, uint16_t seed, uint64_t m,
           uint64_t *high)
{
  uint64_t i, q, r, start, end;

  i = orbit_index(o, seed);
  q = m / o->len;
  r = m % o->len;
  start = (i + 1) % o->len;
  end = start + r;

  if (end <= o->len)
    *high = q * (uint64_t) o->cycle_ones +
            (o->pref[end] - o->pref[start]);
  else
    *high = q * (uint64_t) o->cycle_ones +
            (o->pref[o->len] - o->pref[start]) +
            o->pref[end - o->len];

  return o->st[(i + r) % o->len];
}

/* ------------------------------------------------------------------ */
/* Lifecycle                                                          */
/* ------------------------------------------------------------------ */

SNG_Timed *
SNG_timed_new(uint32_t clock, uint32_t rate)
{
  SNG_Timed *t;

  if (clock < 1000000u || clock > 1000000000u)
    return NULL;
  if (rate < 8000u || rate > 192000u)
    return NULL;

  t = (SNG_Timed *) calloc(1, sizeof(*t));
  if (!t)
    return NULL;

  t->clock = clock;
  t->rate = rate;

  if (orbit_build(&t->white, 0x8000, white_step, 1) ||
      orbit_build(&t->periodic, 0x8000, periodic_step, 0)) {
    free(t);
    return NULL;
  }

  t->acc_l = (int64_t *) malloc(SNG_MAX_FRAMES * sizeof(int64_t));
  t->acc_r = (int64_t *) malloc(SNG_MAX_FRAMES * sizeof(int64_t));
  if (!t->acc_l || !t->acc_r) {
    orbit_release(&t->white);
    orbit_release(&t->periodic);
    free(t->acc_l);
    free(t->acc_r);
    free(t);
    return NULL;
  }

  SNG_timed_reset(t);
  return t;
}

void
SNG_timed_reset(SNG_Timed *t)
{
  int i;
  if (!t)
    return;

  sng_regs_reset(&t->regs);
  t->gg = 0xFF;
  for (i = 0; i < 3; i++) {
    t->tc[i] = 1;
    t->edge[i] = 0;
  }
  t->seed = 0x8000;
  t->nc = 1;

  t->pos = 0;
  t->frame_num = 0;
  t->update_at = UINT64_MAX;
  memset(&t->stats, 0, sizeof(t->stats));
}

void
SNG_timed_delete(SNG_Timed *t)
{
  if (!t)
    return;
  orbit_release(&t->white);
  orbit_release(&t->periodic);
  free(t->acc_l);
  free(t->acc_r);
  free(t);
}

void
SNG_timed_stats(const SNG_Timed *t, SNG_TimedStats *out)
{
  if (out)
    *out = t->stats;
}

void
SNG_timed_snapshot(const SNG_Timed *t, SNG_TimedSnapshot *out)
{
  int i;
  if (!out)
    return;
  for (i = 0; i < 3; i++) {
    out->freq[i] = t->regs.freq[i];
    out->tc[i] = t->tc[i];
    out->edge[i] = t->edge[i];
    out->vol[i] = t->regs.vol[i];
  }
  out->vol[3] = t->regs.vol[3];
  out->gg = t->gg;
  out->adr = t->regs.adr;
  out->noise_mode = t->regs.noise_mode;
  out->seed = t->seed;
  out->nc = t->nc;
  out->pos = t->pos;
  out->frame_num = t->frame_num;
}

/* ------------------------------------------------------------------ */
/* Timing                                                             */
/* ------------------------------------------------------------------ */

static uint64_t
frame_boundary(const SNG_Timed *t, uint64_t n)
{
  return (n * (uint64_t) t->clock) / (uint64_t) t->rate;
}

/* ------------------------------------------------------------------ */
/* Single boundary updates (one per reached tick boundary only)       */
/* ------------------------------------------------------------------ */

static void
tone_step(SNG_Timed *t, int ch)
{
  uint32_t f = t->regs.freq[ch];

  if (--t->tc[ch] != 0)
    return;
  if (f > 1) {
    t->edge[ch] = (uint8_t)(t->edge[ch] ^ 1u);
    t->tc[ch] = f;
  } else {
    t->edge[ch] = 1;
    t->tc[ch] = 1;
  }
}

static void
noise_step(SNG_Timed *t)
{
  if (--t->nc != 0)
    return;
  t->seed = t->regs.noise_mode ? white_step(t->seed)
                               : periodic_step(t->seed);
  t->stats.lfsr_steps++;
  t->nc = sng_noise_period(&t->regs);
}

static void
tick_update(SNG_Timed *t)
{
  int ch;
  for (ch = 0; ch < 3; ch++)
    tone_step(t, ch);
  noise_step(t);
  t->stats.ticks_stepped++;
}

/* ------------------------------------------------------------------ */
/* Bulk tone traversal                                                */
/* ------------------------------------------------------------------ */

/*
  Starting from head state (edge e, remainder r) with a fixed frequency
  f, traverse n whole ticks that follow the head.  Return the number of
  those ticks whose edge was high and the head state of the nth tick.
  Counter behaviour matches tone_step() exactly; O(1) in n.
*/
static uint64_t
tone_advance(SNG_Timed *t, int ch, uint64_t n, uint32_t *out_edge,
             uint32_t *out_rem)
{
  uint32_t f = t->regs.freq[ch];
  uint32_t e = t->edge[ch];
  uint32_t r = t->tc[ch];
  uint64_t high;
  uint64_t m;

  if (n == 0) {
    *out_edge = e;
    *out_rem = r;
    return 0;
  }
  t->stats.tone_jumps++;

  /* Ticks before the first reload keep the current edge. */
  m = n < (uint64_t)(r - 1u) ? n : (uint64_t)(r - 1u);
  high = (uint64_t) e * m;
  n -= m;
  r -= (uint32_t) m;
  if (n == 0) {
    /* m-th traversed tick head holds remainder r (m == old r - r). */
    *out_edge = e;
    *out_rem = r;
    return high;
  }

  if (f <= 1) {
    /* The pending reload pins the edge high for every later tick. */
    high += n;
    *out_edge = 1;
    *out_rem = 1;
    return high;
  }

  /*
    The first reload flips to e1; afterwards each run of f ticks flips
    again.  Block j (0-based) holds edge e1 for even j, e for odd j.
  */
  {
    uint32_t e1 = e ^ 1u;
    uint64_t blocks = n / f;
    uint32_t rem = (uint32_t)(n % f);

    high += f * ((blocks + 1) / 2 * (uint64_t) e1 +
                 blocks / 2 * (uint64_t) e);
    if (rem) {
      /* rem ticks inside block `blocks`: its head loads f, so the
         last traversed tick head holds remainder f - rem + 1. */
      uint32_t level = (blocks & 1u) ? e : e1;
      high += (uint64_t) level * rem;
      *out_edge = e ^ (uint32_t)((blocks + 1) & 1u);
      *out_rem = f - rem + 1u;
    } else {
      /* Last tick ends block blocks-1; its head remainder is 1. */
      *out_edge = e ^ (uint32_t)(blocks & 1u);
      *out_rem = 1;
    }
  }
  return high;
}

/* High master cycles of tone channel ch over [a,b). */
static uint64_t
tone_span(SNG_Timed *t, int ch, uint64_t a, uint64_t b)
{
  uint64_t ka = a >> 4;
  uint64_t kb = b >> 4;
  uint64_t head_end = (ka + 1) << 4;
  uint64_t high;
  uint32_t e, r;

  if (a == b)
    return 0;

  if (b <= head_end)
    return t->edge[ch] ? (b - a) : 0;

  /* Partial head tick ka. */
  high = t->edge[ch] ? (head_end - a) : 0;

  /* Whole ticks ka+1 .. kb-1. */
  high += SNG_TICK_DIV * tone_advance(t, ch, kb - ka - 1, &e, &r);
  t->edge[ch] = (uint8_t) e;
  t->tc[ch] = r;

  if (b & 15u) {
    /* Partial tick kb: advance to its head and count the fragment. */
    uint32_t e2, r2;
    high += SNG_TICK_DIV * tone_advance(t, ch, 1, &e2, &r2);
    t->edge[ch] = (uint8_t) e2;
    t->tc[ch] = r2;
    high -= (uint64_t)(SNG_TICK_DIV - (b & 15u)) * e2;
  }
  /*
    If b is tick-aligned the fields stay at the head of tick kb-1:
    the pre-decrement state the main loop updates after applying the
    writes stamped at b.
  */
  return high;
}

/* ------------------------------------------------------------------ */
/* Bulk noise traversal                                               */
/* ------------------------------------------------------------------ */

/*
  Traverse n whole ticks following the noise head.  Returns the high
  tick count and the head state of the nth tick.  LFSR shifts are jumped
  through the orbit tables, so a long span costs O(1) while preserving
  both the end seed and the exact energy of the skipped ticks.
*/
static uint64_t
noise_advance(SNG_Timed *t, uint64_t n, uint16_t *out_seed,
              uint32_t *out_rem)
{
  struct lfsr_orbit *o = t->regs.noise_mode ? &t->white : &t->periodic;
  uint32_t p = sng_noise_period(&t->regs);
  uint16_t s = t->seed;
  uint32_t r = t->nc;
  uint64_t high, m;

  if (n == 0) {
    *out_seed = s;
    *out_rem = r;
    return 0;
  }
  t->stats.lfsr_jumps++;

  /* Ticks before the first shift keep the current seed. */
  m = n < (uint64_t)(r - 1u) ? n : (uint64_t)(r - 1u);
  high = m * (uint64_t)(s & 1u);
  n -= m;
  r -= (uint32_t) m;
  if (n == 0) {
    *out_seed = s;
    *out_rem = r;
    return high;
  }

  /*
    The pending shift starts runs of p ticks per seed.  Full runs cover
    whole LFSR states via orbit_jump; a trailing partial run uses the
    next seed's bit0.
  */
  {
    uint64_t blocks = n / p;
    uint32_t rem = (uint32_t)(n % p);
    uint64_t hb;
    uint16_t sb = orbit_jump(o, s, blocks, &hb);

    high += (uint64_t) p * hb;
    if (rem) {
      uint64_t h1;
      uint16_t s1 = orbit_jump(o, sb, 1, &h1);
      (void) h1;
      high += (uint64_t) rem * (s1 & 1u);
      *out_seed = s1;
      *out_rem = p - rem + 1u;
    } else {
      /* Last tick closes the final full run; head remainder is 1. */
      *out_seed = sb;
      *out_rem = 1;
    }
  }
  return high;
}

/* High master cycles of the noise channel over [a,b). */
static uint64_t
noise_span(SNG_Timed *t, uint64_t a, uint64_t b)
{
  uint64_t ka = a >> 4;
  uint64_t kb = b >> 4;
  uint64_t head_end = (ka + 1) << 4;
  uint64_t high;
  uint16_t s;
  uint32_t r;

  if (a == b)
    return 0;

  if (b <= head_end)
    return (t->seed & 1u) ? (b - a) : 0;

  high = (t->seed & 1u) ? (head_end - a) : 0;

  high += SNG_TICK_DIV * noise_advance(t, kb - ka - 1, &s, &r);
  t->seed = s;
  t->nc = r;

  if (b & 15u) {
    uint16_t s2;
    uint32_t r2;
    high += SNG_TICK_DIV * noise_advance(t, 1, &s2, &r2);
    t->seed = s2;
    t->nc = r2;
    high -= (uint64_t)(SNG_TICK_DIV - (b & 15u)) * (s2 & 1u);
  }
  return high;
}

/* ------------------------------------------------------------------ */
/* Mixing and rounding                                                */
/* ------------------------------------------------------------------ */

static int
level_scale(const SNG_Timed *t, int ch)
{
  return (int)(sng_voltbl[t->regs.vol[ch]] * 16);
}

static void
route_add(SNG_Timed *t, unsigned fi, int ch, uint64_t high_cycles)
{
  int64_t energy = (int64_t) high_cycles * level_scale(t, ch);
  uint8_t gg = t->gg;

  if (ch < 3) {
    if (gg & (uint8_t)(1u << (4 + ch)))
      t->acc_l[fi] += energy;
    if (gg & (uint8_t)(1u << ch))
      t->acc_r[fi] += energy;
  } else {
    if (gg & 0x80u)
      t->acc_l[fi] += energy;
    if (gg & 0x08u)
      t->acc_r[fi] += energy;
  }
}

/* All energies are non-negative, so half away from zero rounds up. */
static int32_t
round_avg(int64_t sum, uint64_t len)
{
  return (int32_t)((2 * sum + (int64_t) len) / (2 * (int64_t) len));
}

static void
apply_event(SNG_Timed *t, const SNG_TimedEvent *ev)
{
  if (ev->port == 1) {
    t->gg = ev->value;
    return;
  }
  if (sng_regs_write(&t->regs, ev->value) & SNG_REG_CHANGED_NOISE_CTRL) {
    t->seed = 0x8000;
    t->nc = sng_noise_period(&t->regs);
  }
}

/* ------------------------------------------------------------------ */
/* Render entry point                                                 */
/* ------------------------------------------------------------------ */

int
SNG_timed_render(SNG_Timed *t, const SNG_TimedEvent *events, size_t count,
                 int32_t *stereo, unsigned frames)
{
  uint64_t w0, w1, cur;
  size_t i;
  unsigned fi;

  if (!t)
    return -1;
  if (frames > SNG_MAX_FRAMES)
    return -1;
  if (frames == 0 && count == 0)
    return 0; /* legal empty call: NULL pointers allowed, no movement */
  if (!stereo || (count != 0 && !events))
    return -1;

  w0 = frame_boundary(t, t->frame_num);
  w1 = frame_boundary(t, t->frame_num + frames);
  if (frames == 0 || w1 <= w0 || w0 != t->pos || w1 > SNG_MAX_CYCLES)
    return -1;

  /* Validate the whole batch before mutating anything. */
  {
    uint64_t prev = w0;
    for (i = 0; i < count; i++) {
      const SNG_TimedEvent *ev = &events[i];
      if (ev->port > 1)
        return -1;
      if (ev->cycle < w0 || ev->cycle >= w1)
        return -1;
      if (ev->cycle < prev)
        return -1;
      prev = ev->cycle;
    }
  }

  for (fi = 0; fi < frames; fi++) {
    t->acc_l[fi] = 0;
    t->acc_r[fi] = 0;
  }

  cur = w0;
  i = 0;
  fi = 0;

  while (cur < w1) {
    uint64_t next_stop, seg_end, fb;
    int ch;

    /* Writes stamped at cur take effect, in array order, before the
       boundary update that may share this cycle (possibly one pending
       from the end of the previous render call). */
    while (i < count && events[i].cycle == cur) {
      apply_event(t, &events[i]);
      i++;
    }
    if ((cur & 15u) == 0 && cur == t->update_at) {
      tick_update(t);
      t->update_at = UINT64_MAX;
    }

    next_stop = (i < count) ? events[i].cycle : w1;
    fb = frame_boundary(t, t->frame_num + fi + 1);
    seg_end = next_stop < fb ? next_stop : fb;

    for (ch = 0; ch < 3; ch++)
      route_add(t, fi, ch, tone_span(t, ch, cur, seg_end));
    route_add(t, fi, 3, noise_span(t, cur, seg_end));

    cur = seg_end;
    if ((cur & 15u) == 0)
      t->update_at = cur; /* update deferred until writes are applied */
    if (seg_end == fb) {
      uint64_t lo = frame_boundary(t, t->frame_num + fi);
      uint64_t len = fb - lo;
      stereo[2 * fi] = round_avg(t->acc_l[fi], len);
      stereo[2 * fi + 1] = round_avg(t->acc_r[fi], len);
      fi++;
    }
  }
  /* A pending update at the window end is carried to the next call. */

  t->pos = cur;
  t->frame_num += frames;
  return 0;
}
