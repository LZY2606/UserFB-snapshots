#include "../task_support/check.h"

#include "ebur128/ebur128.h"
#include "ebur128/ebur128_dialog.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define RATE_48 48000u
#define RATE_44 44100u

typedef struct {
  double lufs;
  size_t selected;
  size_t gated;
} dialog_result;

static double to_energy(double lufs) {
  return pow(10.0, (lufs + 0.691) / 10.0);
}

static double to_lufs(double energy) {
  return 10.0 * log10(energy) - 0.691;
}

static int lufs_equal(double a, double b) {
  if (isinf(a) && a < 0.0) {
    return isinf(b) && b < 0.0;
  }
  if (isinf(b) && b < 0.0) {
    return 0;
  }
  return fabs(a - b) < 1e-9;
}

static unsigned lcg_next(unsigned* state) {
  *state = *state * 1103515245u + 12345u;
  return *state;
}

/* Fills `frames` frames of mono PCM and one flag byte per frame. Amplitudes
 * change at block boundaries, flags follow a deterministic pseudo-random
 * pattern. */
static void gen_mono(double* pcm,
                     unsigned char* flags,
                     size_t frames,
                     unsigned rate,
                     unsigned seed) {
  const size_t block = ((size_t) rate + 5) / 10;
  static const double amps[] = {0.5, 0.001, 0.12, 0.3, 0.05};
  unsigned s = seed;
  size_t i;

  for (i = 0; i < frames; ++i) {
    double amp = amps[(i / block) % (sizeof(amps) / sizeof(amps[0]))];
    pcm[i] = amp * sin(6.283185307179586 * (double) i / 47.0);
    /* Roughly two thirds of the frames are dialogue. */
    flags[i] = (unsigned char) (lcg_next(&s) % 3 != 0);
  }
}

static void gen_stereo(double* pcm,
                       unsigned char* flags,
                       size_t frames,
                       unsigned seed) {
  unsigned s = seed;
  size_t i;

  for (i = 0; i < frames; ++i) {
    double amp = 0.25 + 0.2 * sin(6.283185307179586 * (double) i / 91.0);
    pcm[2 * i] = amp * sin(6.283185307179586 * (double) i / 47.0);
    pcm[2 * i + 1] = 0.7 * amp * sin(6.283185307179586 * (double) i / 53.0);
    flags[i] = (unsigned char) (lcg_next(&s) % 2);
  }
}

static int feed_whole(ebur128_dialog* d,
                      const double* pcm,
                      const unsigned char* flags,
                      size_t frames) {
  return ebur128_dialog_add(d, pcm, flags, frames);
}

/* Feeds the same buffer in deliberately irregular chunks, including chunks
 * smaller than, equal to and larger than one 100 ms block. */
static int feed_irregular(ebur128_dialog* d,
                          const double* pcm,
                          const unsigned char* flags,
                          size_t frames,
                          unsigned channels) {
  static const size_t pattern[] = {1, 4799, 101, 12345, 7, 9999};
  size_t offset = 0;
  size_t k;

  for (k = 0; k < sizeof(pattern) / sizeof(pattern[0]); ++k) {
    size_t take = pattern[k];
    if (take > frames - offset) {
      take = frames - offset;
    }
    if (take == 0) {
      break;
    }
    if (ebur128_dialog_add(d, pcm + offset * channels, flags + offset, take)) {
      return -1;
    }
    offset += take;
  }
  if (offset < frames &&
      ebur128_dialog_add(d, pcm + offset * channels, flags + offset,
                         frames - offset)) {
    return -1;
  }
  return 0;
}

static int query_into(ebur128_dialog* d, dialog_result* r) {
  return ebur128_dialog_query(d, &r->lufs, &r->selected, &r->gated);
}

/* Independent reference: drives a plain momentary measurer and reads one
 * 400 ms energy at every window close, reproducing the coverage rule and the
 * two energy gates. */
static int reference_mono(unsigned rate,
                          unsigned pct,
                          const double* pcm,
                          const unsigned char* flags,
                          size_t frames,
                          dialog_result* out) {
  const size_t block = ((size_t) rate + 5) / 10;
  const size_t window = block * 4;
  const size_t nblocks = frames / block;
  const double abs_gate = to_energy(-70.0);
  ebur128_state* m;
  double* energies = NULL;
  size_t cap = 0;
  size_t count = 0;
  size_t b;
  size_t i;
  double abs_sum = 0.0;
  size_t abs_n = 0;
  double rel_threshold;
  double rel_sum = 0.0;
  size_t gated = 0;

  m = ebur128_init(1, rate, EBUR128_MODE_M);
  if (!m) {
    return -1;
  }

  for (b = 0; b < nblocks; ++b) {
    size_t dialog = 0;
    size_t i;
    double loudness;

    if (ebur128_add_frames_double(m, pcm + b * block, block) !=
        EBUR128_SUCCESS) {
      goto fail;
    }
    if (b < 3) {
      continue;
    }
    for (i = 0; i < window; ++i) {
      dialog += flags[(b - 3) * block + i];
    }
    if (dialog * 100UL < (size_t) pct * window) {
      continue;
    }
    if (ebur128_loudness_momentary(m, &loudness) != EBUR128_SUCCESS) {
      goto fail;
    }
    if (count == cap) {
      double* grown;
      cap = cap ? cap * 2 : 16;
      grown = (double*) realloc(energies, cap * sizeof(double));
      if (!grown) {
        goto fail;
      }
      energies = grown;
    }
    energies[count++] = to_energy(loudness);
  }

  for (i = 0; i < count; ++i) {
    if (energies[i] >= abs_gate) {
      abs_sum += energies[i];
      ++abs_n;
    }
  }

  out->selected = count;
  if (abs_n == 0) {
    out->gated = 0;
    out->lufs = -HUGE_VAL;
    free(energies);
    ebur128_destroy(&m);
    return 0;
  }

  rel_threshold = abs_sum / (double) abs_n * 0.1;
  for (i = 0; i < count; ++i) {
    if (energies[i] >= abs_gate && energies[i] >= rel_threshold) {
      rel_sum += energies[i];
      ++gated;
    }
  }

  out->gated = gated;
  out->lufs = gated ? to_lufs(rel_sum / (double) gated) : -HUGE_VAL;
  free(energies);
  ebur128_destroy(&m);
  return 0;

fail:
  free(energies);
  ebur128_destroy(&m);
  return -1;
}

static int results_equal(const dialog_result* a, const dialog_result* b) {
  return a->selected == b->selected && a->gated == b->gated &&
         lufs_equal(a->lufs, b->lufs);
}

/* One-shot submission versus irregular chunking of the very same signal, at
 * both supported sample rates and in stereo. */
static int case_chunk_equivalence(void) {
  static const struct {
    unsigned rate;
    unsigned channels;
  } configs[] = {
      {RATE_48, 1}, {RATE_44, 1}, {RATE_48, 2},
  };
  size_t cfg;

  for (cfg = 0; cfg < sizeof(configs) / sizeof(configs[0]); ++cfg) {
    unsigned rate = configs[cfg].rate;
    unsigned channels = configs[cfg].channels;
    size_t frames = ((size_t) rate + 5) / 10 * 10;
    double* pcm = (double*) malloc(frames * channels * sizeof(double));
    unsigned char* flags = (unsigned char*) malloc(frames);
    ebur128_dialog* whole = ebur128_dialog_create(channels, rate, 40);
    ebur128_dialog* chunked = ebur128_dialog_create(channels, rate, 40);
    dialog_result rw = {0.0, 0, 0};
    dialog_result rc = {0.0, 0, 0};
    dialog_result ref = {0.0, 0, 0};

    TASK_CHECK(pcm && flags && whole && chunked);
    if (channels == 1) {
      gen_mono(pcm, flags, frames, rate, 17u + cfg);
    } else {
      gen_stereo(pcm, flags, frames, 17u + cfg);
    }

    TASK_CHECK(feed_whole(whole, pcm, flags, frames) == 0);
    TASK_CHECK(feed_irregular(chunked, pcm, flags, frames, channels) == 0);
    TASK_CHECK(query_into(whole, &rw) == 0);
    TASK_CHECK(query_into(chunked, &rc) == 0);
    TASK_CHECK(results_equal(&rw, &rc));
    TASK_CHECK(rw.selected > 0);

    if (channels == 1) {
      TASK_CHECK(reference_mono(rate, 40, pcm, flags, frames, &ref) == 0);
      TASK_CHECK(results_equal(&rw, &ref));
    }

    ebur128_dialog_destroy(whole);
    ebur128_dialog_destroy(chunked);
    free(pcm);
    free(flags);
  }
  return 0;
}

/* A large level step sits in the preceding non-dialogue interval: the K
 * filter transient must remain part of the later windows' energy. Also
 * verifies that an unfinished tail is never settled. */
static int case_level_step_transient(void) {
  const size_t block = ((size_t) RATE_48 + 5) / 10;
  const size_t blocks = 8;
  const size_t frames = block * blocks;
  const size_t tail = 123;
  double* pcm = (double*) malloc(frames * sizeof(double));
  unsigned char* flags = (unsigned char*) malloc(frames);
  unsigned char* tail_flags = (unsigned char*) malloc(tail);
  ebur128_dialog* d = ebur128_dialog_create(1, RATE_48, 50);
  ebur128_dialog* d2 = ebur128_dialog_create(1, RATE_48, 50);
  dialog_result r = {0.0, 0, 0};
  dialog_result r2 = {0.0, 0, 0};
  dialog_result ref = {0.0, 0, 0};
  size_t b;

  TASK_CHECK(pcm && flags && tail_flags && d && d2);
  for (b = 0; b < blocks; ++b) {
    double amp = b == 0 ? 0.9 : b == 1 ? 0.005 : 0.2;
    size_t i;
    for (i = 0; i < block; ++i) {
      size_t k = b * block + i;
      pcm[k] = amp * sin(6.283185307179586 * (double) k / 47.0);
      flags[k] = (unsigned char) (b >= 2);
    }
  }
  memset(tail_flags, 1, tail);

  TASK_CHECK(feed_whole(d, pcm, flags, frames) == 0);
  TASK_CHECK(feed_irregular(d2, pcm, flags, frames, 1) == 0);
  TASK_CHECK(query_into(d, &r) == 0);
  TASK_CHECK(query_into(d2, &r2) == 0);
  TASK_CHECK(results_equal(&r, &r2));
  /* Five overlapping windows, all reaching the 50% coverage or more. */
  TASK_CHECK(r.selected == 5);
  TASK_CHECK(isfinite(r.lufs));

  TASK_CHECK(reference_mono(RATE_48, 50, pcm, flags, frames, &ref) == 0);
  TASK_CHECK(results_equal(&r, &ref));

  /* Partial trailing audio must not create or alter any window. */
  TASK_CHECK(ebur128_dialog_add(d, pcm, tail_flags, tail) == 0);
  TASK_CHECK(query_into(d, &r2) == 0);
  TASK_CHECK(results_equal(&r, &r2));

  ebur128_dialog_destroy(d);
  ebur128_dialog_destroy(d2);
  free(pcm);
  free(flags);
  free(tail_flags);
  return 0;
}

/* Overlapping windows sitting exactly on the coverage threshold: the ratio
 * is inclusive, one missing flag rejects, and 0% selects every window. */
static int case_coverage_threshold(void) {
  const size_t block = ((size_t) RATE_48 + 5) / 10;
  const size_t frames = block * 6;
  const size_t window = block * 4;
  double* pcm = (double*) malloc(frames * sizeof(double));
  unsigned char* flags = (unsigned char*) malloc(frames);
  size_t i;
  ebur128_dialog* at = ebur128_dialog_create(1, RATE_48, 50);
  ebur128_dialog* above = ebur128_dialog_create(1, RATE_48, 51);
  ebur128_dialog* any = ebur128_dialog_create(1, RATE_48, 0);
  dialog_result rat = {0.0, 0, 0};
  dialog_result rabove = {0.0, 0, 0};
  dialog_result rany = {0.0, 0, 0};

  TASK_CHECK(pcm && flags && at && above && any);
  for (i = 0; i < frames; ++i) {
    pcm[i] = 0.2 * sin(6.283185307179586 * (double) i / 47.0);
  }
  /* First two blocks fully dialogue, rest non-dialogue. */
  memset(flags, 1, block * 2);
  memset(flags + block * 2, 0, block * 4);
  TASK_CHECK(2 * block * 100UL == (size_t) 50 * window);

  TASK_CHECK(feed_whole(at, pcm, flags, frames) == 0);
  TASK_CHECK(feed_whole(above, pcm, flags, frames) == 0);
  TASK_CHECK(feed_whole(any, pcm, flags, frames) == 0);
  TASK_CHECK(query_into(at, &rat) == 0);
  TASK_CHECK(query_into(above, &rabove) == 0);
  TASK_CHECK(query_into(any, &rany) == 0);

  /* First window: exactly 50% -> selected; later windows fall below. */
  TASK_CHECK(rat.selected == 1);
  TASK_CHECK(isfinite(rat.lufs));
  /* One percentage point more rejects the otherwise identical window. */
  TASK_CHECK(rabove.selected == 0);
  TASK_CHECK(isinf(rabove.lufs) && rabove.lufs < 0.0);
  /* 0% accepts all three completed windows. */
  TASK_CHECK(rany.selected == 3);

  ebur128_dialog_destroy(at);
  ebur128_dialog_destroy(above);
  ebur128_dialog_destroy(any);
  free(pcm);
  free(flags);
  return 0;
}

/* Querying mid-stream must not disturb anything: repeated queries match, and
 * continuing to write afterwards is indistinguishable from one whole feed. */
static int case_query_then_continue(void) {
  const size_t block = ((size_t) RATE_48 + 5) / 10;
  const size_t frames = block * 10;
  const size_t half = block * 6;
  double* pcm = (double*) malloc(frames * sizeof(double));
  unsigned char* flags = (unsigned char*) malloc(frames);
  ebur128_dialog* live = ebur128_dialog_create(1, RATE_48, 33);
  ebur128_dialog* early = ebur128_dialog_create(1, RATE_48, 33);
  ebur128_dialog* whole = ebur128_dialog_create(1, RATE_48, 33);
  dialog_result q1 = {0.0, 0, 0};
  dialog_result q2 = {0.0, 0, 0};
  dialog_result re = {0.0, 0, 0};
  dialog_result rf = {0.0, 0, 0};

  TASK_CHECK(pcm && flags && live && early && whole);
  gen_mono(pcm, flags, frames, RATE_48, 99u);

  TASK_CHECK(feed_whole(live, pcm, flags, half) == 0);
  TASK_CHECK(query_into(live, &q1) == 0);
  TASK_CHECK(query_into(live, &q2) == 0);
  TASK_CHECK(results_equal(&q1, &q2));
  TASK_CHECK(q1.selected > 0);

  TASK_CHECK(feed_whole(early, pcm, flags, half) == 0);
  TASK_CHECK(query_into(early, &re) == 0);
  TASK_CHECK(results_equal(&q1, &re));

  TASK_CHECK(feed_whole(live, pcm + half, flags + half, frames - half) == 0);
  TASK_CHECK(feed_whole(whole, pcm, flags, frames) == 0);
  TASK_CHECK(query_into(live, &q2) == 0);
  TASK_CHECK(query_into(whole, &rf) == 0);
  TASK_CHECK(results_equal(&q2, &rf));

  ebur128_dialog_destroy(live);
  ebur128_dialog_destroy(early);
  ebur128_dialog_destroy(whole);
  free(pcm);
  free(flags);
  return 0;
}

/* Illegal flags are rejected for the whole block and leave the state
 * unchanged; invalid construction arguments and NULL arguments are rejected
 * as well. */
static int case_invalid_input(void) {
  const size_t block = ((size_t) RATE_48 + 5) / 10;
  const size_t frames = block * 6;
  double* pcm = (double*) malloc(frames * sizeof(double));
  unsigned char* flags = (unsigned char*) malloc(frames);
  unsigned char* bad = (unsigned char*) malloc(frames);
  ebur128_dialog* d = ebur128_dialog_create(1, RATE_48, 50);
  ebur128_dialog* clean = ebur128_dialog_create(1, RATE_48, 50);
  dialog_result before = {0.0, 0, 0};
  dialog_result after = {0.0, 0, 0};
  dialog_result expected = {0.0, 0, 0};

  TASK_CHECK(pcm && flags && bad && d && clean);
  gen_mono(pcm, flags, frames, RATE_48, 5u);

  TASK_CHECK(ebur128_dialog_create(0, RATE_48, 50) == NULL);
  TASK_CHECK(ebur128_dialog_create(3, RATE_48, 50) == NULL);
  TASK_CHECK(ebur128_dialog_create(1, 96000, 50) == NULL);
  TASK_CHECK(ebur128_dialog_create(1, RATE_48, 101) == NULL);
  TASK_CHECK(ebur128_dialog_create(2, RATE_44, 101) == NULL);
  TASK_CHECK(ebur128_dialog_create(1, RATE_44, 0) != NULL);
  TASK_CHECK(ebur128_dialog_create(2, RATE_48, 100) != NULL);
  ebur128_dialog_destroy(NULL); /* must be a no-op */

  TASK_CHECK(feed_whole(d, pcm, flags, block * 3) == 0);
  TASK_CHECK(query_into(d, &before) == 0);

  TASK_CHECK(ebur128_dialog_add(NULL, pcm, flags, block) == -1);
  TASK_CHECK(ebur128_dialog_add(d, NULL, flags, block) == -1);
  TASK_CHECK(ebur128_dialog_add(d, pcm, NULL, block) == -1);
  TASK_CHECK(ebur128_dialog_query(NULL, &after.lufs, &after.selected,
                                  &after.gated) == -1);
  TASK_CHECK(ebur128_dialog_query(d, NULL, NULL, NULL) == -1);

  memcpy(bad, flags, frames);
  bad[0] = 2;
  TASK_CHECK(ebur128_dialog_add(d, pcm, bad, frames) == -1);
  bad[0] = (unsigned char) 255;
  TASK_CHECK(ebur128_dialog_add(d, pcm, bad, frames) == -1);
  /* A bad flag in the tail of a block rejects the whole block. */
  bad[0] = 0;
  bad[frames - 1] = 2;
  TASK_CHECK(ebur128_dialog_add(d, pcm, bad, frames) == -1);

  /* State untouched by rejected writes. */
  TASK_CHECK(query_into(d, &after) == 0);
  TASK_CHECK(results_equal(&before, &after));

  /* Valid writes afterwards still match a pristine reference. */
  TASK_CHECK(feed_whole(d, pcm + block * 3, flags + block * 3,
                        block * 3) == 0);
  TASK_CHECK(feed_whole(clean, pcm, flags, frames) == 0);
  TASK_CHECK(query_into(d, &after) == 0);
  TASK_CHECK(query_into(clean, &expected) == 0);
  TASK_CHECK(results_equal(&after, &expected));

  ebur128_dialog_destroy(d);
  ebur128_dialog_destroy(clean);
  free(pcm);
  free(flags);
  free(bad);
  return 0;
}

const struct task_case task_cases[] = {
    {"DialogGate", "chunk_equivalence", case_chunk_equivalence},
    {"DialogGate", "level_step_transient", case_level_step_transient},
    {"DialogGate", "coverage_threshold", case_coverage_threshold},
    {"DialogGate", "query_then_continue", case_query_then_continue},
    {"DialogGate", "invalid_input", case_invalid_input},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
