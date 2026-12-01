/*
  timed_wav_demo.c -- Example for the cycle-timed integral renderer.

  Builds a short register "song" (three square-wave notes, a volume
  sweep, a Game Gear routing change and a noise hit), renders it with
  SNG_Timed into interleaved stereo PCM and writes a 16-bit stereo WAV.
  For comparison it also renders the same start with the legacy
  streaming engine so the two models' differences are visible.

  Digital model (sng_timed.h)
  ---------------------------
  Every register write carries an absolute master-clock cycle.  Each
  output frame is the exact average of the chip's digital level over
  its master-cycle interval, computed with integer/rational math:
  long steady tones are summed by periodic blocks and the noise LFSR is
  jumped through precomputed orbit tables, so the cost depends on frame
  and event counts rather than how many native ticks a frame spans.
  There is no first-order smoothing (ch_out), no low-pass and no DC
  removal.

  Legacy model (emu76489.h, quality 0/1)
  -------------------------------------
  A streaming sample-by-sample engine.  Each channel's ch_out is a
  one-pole (half) smoothed level, and quality mode 1 drives a separate
  rate converter; timing accumulates in fixed-point steps.  Fine for
  real-time playback, but it is a filtered approximation rather than an
  exact interval integral and cannot be re-driven offline from sparse
  cycle-stamped writes.

  Run:
    cc -std=c99 -O2 -I . examples/timed_wav_demo.c sng_timed.c \
       emu76489.c -o timed_wav_demo
    ./timed_wav_demo out.wav
  (or via CMake, which provides the timed_wav_demo target)
*/
#include "emu76489.h"
#include "sng_timed.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEMO_CLOCK 3579545u
#define DEMO_RATE  44100u
#define DEMO_SECONDS 4

/* Append one event, growing a simple dynamic array. */
typedef struct {
  SNG_TimedEvent *items;
  size_t count, cap;
} EventList;

static void
ev_push(EventList *l, uint64_t cycle, uint8_t port, uint8_t value)
{
  if (l->count == l->cap) {
    size_t ncap = l->cap ? l->cap * 2 : 32;
    SNG_TimedEvent *p = (SNG_TimedEvent *)
      realloc(l->items, ncap * sizeof(*p));
    if (!p) { fprintf(stderr, "out of memory\n"); exit(2); }
    l->items = p;
    l->cap = ncap;
  }
  l->items[l->count].cycle = cycle;
  l->items[l->count].port = port;
  l->items[l->count].value = value;
  l->count++;
}

static void
ev_tone_freq(EventList *l, uint64_t cycle, int ch, unsigned freq)
{
  ev_push(l, cycle, 0, (uint8_t)(0x80 | (ch << 5) | (freq & 0x0F)));
  ev_push(l, cycle, 0, (uint8_t)((freq >> 4) & 0x3F));
}

static void
ev_volume(EventList *l, uint64_t cycle, int ch, unsigned vol)
{
  ev_push(l, cycle, 0, (uint8_t)(0x90 | (ch << 5) | (vol & 0x0F)));
}

static int
wav_write(const char *path, const int32_t *pcm, unsigned frames)
{
  FILE *f = fopen(path, "wb");
  unsigned data_bytes = frames * 2u * (unsigned) sizeof(int16_t);
  unsigned riff_size = 36u + data_bytes;
  uint32_t sr = DEMO_RATE;
  uint32_t byte_rate = DEMO_RATE * 2u * (unsigned) sizeof(int16_t);
  uint16_t fmt = 1, channels = 2, bps = 16, block_align = 4;
  uint32_t chunk = data_bytes;
  size_t i;

  if (!f)
    return -1;

  fwrite("RIFF", 1, 4, f);
  fwrite(&riff_size, 4, 1, f);
  fwrite("WAVEfmt ", 1, 8, f);
  chunk = 16; fwrite(&chunk, 4, 1, f);
  fwrite(&fmt, 2, 1, f);
  fwrite(&channels, 2, 1, f);
  fwrite(&sr, 4, 1, f);
  fwrite(&byte_rate, 4, 1, f);
  fwrite(&block_align, 2, 1, f);
  fwrite(&bps, 2, 1, f);
  fwrite("data", 1, 4, f);
  fwrite(&data_bytes, 4, 1, f);

  for (i = 0; i < 2u * frames; i++) {
    int32_t v = pcm[i];
    int16_t s;
    if (v > 32767) v = 32767;
    if (v < -32768) v = -32768;
    s = (int16_t) v;
    fwrite(&s, sizeof(s), 1, f);
  }
  return fclose(f);
}

/* Stable sort by cycle so same-cycle writes keep array order (latch
   before its data byte). Insertion sort; the event list is short. */
static void
ev_sort(EventList *l)
{
  size_t i;
  for (i = 1; i < l->count; i++) {
    SNG_TimedEvent key = l->items[i];
    size_t j = i;
    while (j > 0 && l->items[j - 1].cycle > key.cycle) {
      l->items[j] = l->items[j - 1];
      j--;
    }
    l->items[j] = key;
  }
}

int
main(int argc, char **argv)
{
  const char *path = argc > 1 ? argv[1] : "timed_track.wav";
  unsigned total = DEMO_RATE * DEMO_SECONDS;
  uint64_t span_cycles = ((uint64_t) total * DEMO_CLOCK) / DEMO_RATE;
  EventList ev = { 0, 0, 0 };
  SNG_Timed *timed;
  int32_t *pcm;
  unsigned done = 0;
  size_t cursor = 0;
  int rc = 0;

  /* Three ascending notes on tone 0 with a volume ramp, panned hard
     left then restored, plus a short white-noise hit on the right. */
  static const unsigned notes[3] = { 440, 554, 659 }; /* Hz-ish targets */
  unsigned n;
  for (n = 0; n < 3; n++) {
    uint64_t start = span_cycles * n / 3;
    /* SN76489 tone register ~ clock/(32*f) */
    unsigned reg = DEMO_CLOCK / (32u * notes[n]);
    if (reg > 1023) reg = 1023;
    ev_tone_freq(&ev, start, 0, reg);
    ev_volume(&ev, start, 0, 2);
    /* attenuate halfway through each note */
    ev_volume(&ev, start + (span_cycles / 3) / 2, 0, 8);
  }
  /* Game Gear: route tone 0 to the left speaker for the first half. */
  ev_push(&ev, 0, 1, 0x10);
  ev_push(&ev, span_cycles / 2, 1, 0x11); /* tone0 both, noise right */

  /* White noise burst during the final note, noise channel only. */
  ev_push(&ev, span_cycles * 2 / 3, 0, 0xE4); /* white, /512 divider */
  ev_volume(&ev, span_cycles * 2 / 3, 3, 4);
  ev_volume(&ev, span_cycles * 2 / 3 + span_cycles / 12, 3, 15);

  timed = SNG_timed_new(DEMO_CLOCK, DEMO_RATE);
  if (!timed) { fprintf(stderr, "SNG_timed_new failed\n"); return 1; }
  pcm = (int32_t *) calloc(2u * total, sizeof(int32_t));
  if (!pcm) { fprintf(stderr, "out of memory\n"); return 1; }

  ev_sort(&ev);

  /* Render in <=4096-frame calls, feeding only each window's events. */
  while (done < total) {
    unsigned nf = total - done;
    uint64_t w1;
    size_t start_cursor = cursor;
    if (nf > 4096) nf = 4096;
    w1 = ((uint64_t) (done + nf) * DEMO_CLOCK) / DEMO_RATE;
    while (cursor < ev.count && ev.items[cursor].cycle < w1)
      cursor++;
    if (SNG_timed_render(timed, ev.items + start_cursor,
                         cursor - start_cursor, pcm + 2u * done, nf)) {
      fprintf(stderr, "render failed at frame %u\n", done);
      rc = 1;
      goto out;
    }
    done += nf;
  }

  if (wav_write(path, pcm, total)) {
    fprintf(stderr, "cannot write %s\n", path);
    rc = 1;
    goto out;
  }
  printf("wrote %u stereo frames (%u s) to %s\n",
         total, DEMO_SECONDS, path);

  /* Legacy quality-1 streaming engine over the first 2048 samples, for
     a side-by-side model comparison (its own smoothed/ch_out output). */
  {
    SNG *legacy = SNG_new(DEMO_CLOCK, DEMO_RATE);
    int32_t v[2];
    long legacy_energy = 0;
    int i;
    SNG_reset(legacy);
    SNG_set_quality(legacy, 1);
    SNG_writeIO(legacy, 0x80);
    SNG_writeIO(legacy, (DEMO_CLOCK / (32u * 440u)) >> 4);
    SNG_writeIO(legacy, 0x90);
    for (i = 0; i < 2048; i++) {
      SNG_calc_stereo(legacy, v);
      legacy_energy += (long) v[0] * v[0] + (long) v[1] * v[1];
    }
    printf("legacy quality=1 first 2048 frames energy=%ld (one-pole "
           "smoothed streaming output)\n", legacy_energy);
    SNG_delete(legacy);
  }
  puts("timed model: exact per-frame digital-level integrals, no "
       "smoothing/low-pass/DC removal, O(frames+events) cost");

out:
  free(pcm);
  free(ev.items);
  SNG_timed_delete(timed);
  return rc;
}
