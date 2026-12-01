/*
  sng_timed.h -- Offline, cycle-accurate SN76489 integral renderer.

  Unlike the streaming SNG engine (emu76489.h), this path never samples
  a smoothed channel output.  Register writes are stamped with absolute
  master-clock cycles; each output frame is the exact integral of the
  chip's digital level over its master-cycle interval divided by the
  interval length, rounded to the nearest integer.  All timing uses
  integer/rational arithmetic.
*/
#ifndef SNG_TIMED_H
#define SNG_TIMED_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct sng_timed SNG_Timed;

typedef struct {
  uint64_t cycle; /* absolute master-clock cycle since reset */
  uint8_t  port;  /* 0 = register write, 1 = Game Gear routing write */
  uint8_t  value;
} SNG_TimedEvent;

/*
  Create a renderer for a master clock of 1,000,000..1,000,000,000 Hz
  and an output rate of 8,000..192,000 Hz.  Returns NULL on bad
  parameters or allocation failure.  At most 1 MiB is allocated per
  instance, and render() never allocates.
*/
SNG_Timed *SNG_timed_new(uint32_t clock, uint32_t rate);
void       SNG_timed_reset(SNG_Timed *t);
void       SNG_timed_delete(SNG_Timed *t);

/*
  Render `frames` interleaved stereo PCM frames (0..4096).  The events
  cover every write whose cycle lies in the rendered half-open master
  cycle window; the array is not retained.

  Frame n covers [n*clock/rate, (n+1)*clock/rate) in master cycles.
  Returns 0 on success, -1 on any rejected call (bad pointers, unknown
  port, out-of-order or out-of-window events, time overflow); on
  rejection neither the PCM buffer nor the chip state changes.

  frames == 0 with count == 0 is a legal empty call (NULL pointers
  allowed) and advances no state.
*/
int SNG_timed_render(SNG_Timed *t, const SNG_TimedEvent *events,
                     size_t count, int32_t *stereo, unsigned frames);

/*
  Read-only workload counters (test build instrumentation).  They prove
  that long steady-state spans are handled by periodic summation and
  LFSR jumping rather than per-native-tick scanning: ticks_stepped
  counts only the short, explicitly simulated tick fragments.
*/
typedef struct {
  uint64_t ticks_stepped;   /* native ticks actually simulated one by one */
  uint64_t tone_jumps;      /* bulk tone periodic-sum spans */
  uint64_t lfsr_jumps;      /* bulk white-noise LFSR jumps */
  uint64_t lfsr_steps;      /* individual LFSR updates (short spans) */
} SNG_TimedStats;
void SNG_timed_stats(const SNG_Timed *t, SNG_TimedStats *out);

/*
  Read-only snapshot of the live chip state plus the timing cursor.
  Diagnostic/test aid; rendering behavior is unaffected.
*/
typedef struct {
  uint16_t freq[3];
  uint8_t  vol[4];      /* channels 0..2 tones, 3 noise */
  uint8_t  gg;
  uint8_t  adr;
  uint8_t  noise_mode;
  uint32_t tc[3];       /* tone down-counter remainders */
  uint8_t  edge[3];
  uint16_t seed;        /* noise LFSR state */
  uint32_t nc;          /* noise down-counter remainder */
  uint64_t pos;         /* next master cycle to render */
  uint64_t frame_num;   /* next output frame index */
} SNG_TimedSnapshot;
void SNG_timed_snapshot(const SNG_Timed *t, SNG_TimedSnapshot *out);

#ifdef __cplusplus
}
#endif

#endif
