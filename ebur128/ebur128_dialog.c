/* See COPYING file for copyright and license details. */

#include "ebur128_dialog.h"
#include "ebur128.h"

#include <math.h>
#include <stdlib.h>

/* A dialog window is 400 ms long and a new window closes every 100 ms, so
 * four consecutive 100 ms chunks make up one window. */
#define DIALOG_CHUNKS_PER_WINDOW 4

/* Energy of the absolute gate. This is the same -70 LUFS boundary that the
 * regular integrated measurement uses. */
static double dialog_absolute_gate_energy(void) {
  return pow(10.0, (-70.0 + 0.691) / 10.0);
}

/* Factor of the relative gate: 10 LU below the mean of the windows that
 * passed the absolute gate. */
static double dialog_relative_gate_factor(void) {
  return pow(10.0, -10.0 / 10.0);
}

struct ebur128_dialog {
  /** Underlying BS.1770 measurement. It owns the K-filter and energy path. */
  ebur128_state* base;
  unsigned int channels;
  unsigned long rate;
  /** Frames in one 100 ms chunk, matching the library's own rounding. */
  size_t frames_in_100ms;
  /** Minimum dialog coverage of a window in percent. */
  unsigned int min_percent;

  /** Frames already accepted into the current 100 ms chunk. */
  size_t chunk_fill;
  /** Dialog frame counts of the last four completed 100 ms chunks. */
  unsigned long long chunk_dialog[DIALOG_CHUNKS_PER_WINDOW];
  /** Ring index of the chunk currently being filled. */
  unsigned int chunk_index;
  /** Number of completed 100 ms chunks. */
  size_t completed_chunks;

  /** Energies of all selected windows, in order of appearance. */
  double* window_energy;
  size_t window_count;
  size_t window_capacity;
};

static int dialog_reserve_window(ebur128_dialog* state) {
  size_t capacity;
  double* grown;

  if (state->window_count < state->window_capacity) {
    return 0;
  }

  capacity = state->window_capacity ? state->window_capacity * 2 : 64;
  if (capacity < state->window_capacity) {
    return -1;
  }
  grown = (double*) realloc(state->window_energy, capacity * sizeof(double));
  if (!grown) {
    return -1;
  }
  state->window_energy = grown;
  state->window_capacity = capacity;
  return 0;
}

/* Called every time a 100 ms chunk has been completed, i.e. exactly when a
 * 400 ms window closes on the programme clock. The momentary loudness covers
 * *all* audio in the window, regardless of the dialog flags. */
static int dialog_close_window(ebur128_dialog* state) {
  unsigned long long dialog_frames = 0;
  unsigned long long window_frames;
  double loudness;
  double energy;
  unsigned int i;

  /* The first windows only exist once 400 ms of audio have been seen. */
  if (state->completed_chunks < DIALOG_CHUNKS_PER_WINDOW) {
    return 0;
  }

  for (i = 0; i < DIALOG_CHUNKS_PER_WINDOW; ++i) {
    dialog_frames += state->chunk_dialog[i];
  }
  window_frames =
      (unsigned long long) DIALOG_CHUNKS_PER_WINDOW * state->frames_in_100ms;

  /* Integer comparison so that a window whose coverage is exactly
   * min_percent still qualifies. */
  if (dialog_frames * 100ULL < (unsigned long long) state->min_percent *
                                   window_frames) {
    return 0;
  }

  if (ebur128_loudness_momentary(state->base, &loudness)) {
    return -1;
  }
  if (loudness == -HUGE_VAL) {
    energy = 0.0;
  } else {
    energy = pow(10.0, (loudness + 0.691) / 10.0);
  }

  if (dialog_reserve_window(state)) {
    return -1;
  }
  state->window_energy[state->window_count++] = energy;
  return 0;
}

ebur128_dialog*
ebur128_dialog_create(unsigned channels, unsigned rate, unsigned min_percent) {
  ebur128_dialog* state;

  if (channels != 1 && channels != 2) {
    return NULL;
  }
  if (rate != 44100 && rate != 48000) {
    return NULL;
  }
  if (min_percent > 100) {
    return NULL;
  }

  state = (ebur128_dialog*) calloc(1, sizeof(ebur128_dialog));
  if (!state) {
    return NULL;
  }

  state->base = ebur128_init(channels, (unsigned long) rate, EBUR128_MODE_M);
  if (!state->base) {
    free(state);
    return NULL;
  }

  state->channels = channels;
  state->rate = (unsigned long) rate;
  state->frames_in_100ms = (state->rate + 5) / 10;
  state->min_percent = min_percent;

  return state;
}

int ebur128_dialog_add(ebur128_dialog* state,
                       const double* interleaved,
                       const unsigned char* flags,
                       size_t frames) {
  size_t consumed = 0;

  if (!state) {
    return -1;
  }
  if (frames > 0 && (!interleaved || !flags)) {
    return -1;
  }

  /* Validate the whole block before accepting any frame. */
  {
    size_t i;
    for (i = 0; i < frames; ++i) {
      if (flags[i] > 1) {
        return -1;
      }
    }
  }

  while (consumed < frames) {
    size_t space = state->frames_in_100ms - state->chunk_fill;
    size_t take = frames - consumed;
    size_t i;

    if (take > space) {
      take = space;
    }

    if (ebur128_add_frames_double(state->base,
                                  interleaved + consumed * state->channels,
                                  take)) {
      return -1;
    }

    for (i = 0; i < take; ++i) {
      state->chunk_dialog[state->chunk_index] += flags[consumed + i];
    }

    consumed += take;
    state->chunk_fill += take;

    if (state->chunk_fill == state->frames_in_100ms) {
      /* The window that just closed still needs the chunk four chunks back,
       * so evaluate it before the ring advances and that slot is recycled. */
      state->completed_chunks++;
      state->chunk_fill = 0;

      if (dialog_close_window(state)) {
        return -1;
      }

      state->chunk_index =
          (state->chunk_index + 1) % DIALOG_CHUNKS_PER_WINDOW;
      state->chunk_dialog[state->chunk_index] = 0;
    }
  }

  return 0;
}

int ebur128_dialog_query(const ebur128_dialog* state,
                         double* lufs,
                         size_t* selected,
                         size_t* gated) {
  double absolute_gate;
  double relative_gate = 0.0;
  double sum = 0.0;
  size_t above_absolute = 0;
  size_t above_relative = 0;
  size_t i;

  if (!state) {
    return -1;
  }

  absolute_gate = dialog_absolute_gate_energy();
  for (i = 0; i < state->window_count; ++i) {
    if (state->window_energy[i] >= absolute_gate) {
      sum += state->window_energy[i];
      ++above_absolute;
    }
  }

  if (above_absolute) {
    relative_gate =
        (sum / (double) above_absolute) * dialog_relative_gate_factor();
    sum = 0.0;
    for (i = 0; i < state->window_count; ++i) {
      if (state->window_energy[i] >= absolute_gate &&
          state->window_energy[i] >= relative_gate) {
        sum += state->window_energy[i];
        ++above_relative;
      }
    }
  }

  if (selected) {
    *selected = state->window_count;
  }
  if (gated) {
    *gated = above_relative;
  }
  if (lufs) {
    if (above_relative) {
      *lufs = 10.0 * log10(sum / (double) above_relative) - 0.691;
    } else {
      *lufs = -HUGE_VAL;
    }
  }

  return 0;
}

void ebur128_dialog_destroy(ebur128_dialog* state) {
  if (!state) {
    return;
  }
  ebur128_destroy(&state->base);
  free(state->window_energy);
  free(state);
}
