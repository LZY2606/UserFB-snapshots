/* See COPYING file for copyright and license details. */

#include <ebur128.h>
#include <ebur128_dialog.h>

#include <math.h>
#include <stdlib.h>

/* Number of 100 ms blocks that make up a 400 ms gating window. */
#define DIALOG_BLOCKS_PER_WINDOW 4
/* Relative gate: 10 LU below the ungated mean. */
#define DIALOG_RELATIVE_GATE_FACTOR 0.1

struct ebur128_dialog {
  /* Handles the BS.1770 K-weighting filters and the window energy math. */
  ebur128_state* meas;
  unsigned channels;
  unsigned rate;
  unsigned min_percent;
  unsigned long frames_in_100ms;
  /* Dialogue frame counts of the last four 100 ms blocks, ring indexed by
   * completed block number modulo DIALOG_BLOCKS_PER_WINDOW. */
  unsigned long dialog_ring[DIALOG_BLOCKS_PER_WINDOW];
  /* Dialogue flags counted inside the block currently being filled. */
  unsigned long block_dialog;
  /* Frames already written into the current partial block. */
  unsigned long block_pos;
  /* Number of completed 100 ms blocks. */
  unsigned long blocks_done;
  /* Energies of the windows that passed the coverage criterion. */
  double* selected_energy;
  size_t selected_count;
  size_t selected_cap;
};

ebur128_dialog*
ebur128_dialog_create(unsigned channels, unsigned rate, unsigned min_percent) {
  ebur128_dialog* st;

  if ((channels != 1 && channels != 2) ||
      (rate != 44100 && rate != 48000) || min_percent > 100) {
    return NULL;
  }

  st = (ebur128_dialog*) calloc(1, sizeof(*st));
  if (!st) {
    return NULL;
  }

  /* MODE_M gives the K-weighting filters and the 400 ms momentary window
   * without maintaining any integrated-loudness block list of its own. */
  st->meas = ebur128_init(channels, rate, EBUR128_MODE_M);
  if (!st->meas) {
    free(st);
    return NULL;
  }

  st->channels = channels;
  st->rate = rate;
  st->min_percent = min_percent;
  /* Must match the library's own rounding of 100 ms. */
  st->frames_in_100ms = ((unsigned long) rate + 5) / 10;
  return st;
}

void ebur128_dialog_destroy(ebur128_dialog* st) {
  if (!st) {
    return;
  }
  ebur128_destroy(&st->meas);
  free(st->selected_energy);
  free(st);
}

/* A 400 ms window just closed. Decide coverage and, when selected, record
 * its energy measured from the complete (dialogue and non-dialogue alike)
 * sound. */
static int ebur128_dialog_close_window(ebur128_dialog* st) {
  unsigned long dialog_frames = 0;
  unsigned long window_frames;
  size_t i;
  double loudness;
  double energy;
  int error;

  for (i = 0; i < DIALOG_BLOCKS_PER_WINDOW; ++i) {
    dialog_frames += st->dialog_ring[i];
  }
  window_frames =
      st->frames_in_100ms * DIALOG_BLOCKS_PER_WINDOW;

  /* Inclusive coverage ratio. */
  if (dialog_frames * 100UL <
      (unsigned long) st->min_percent * window_frames) {
    return EBUR128_SUCCESS;
  }

  /* Purely observational: reads the last 400 ms of the ring buffer and does
   * not alter the filters or any bookkeeping. */
  error = ebur128_loudness_momentary(st->meas, &loudness);
  if (error) {
    return -1;
  }
  /* -HUGE_VAL maps to zero energy through pow(); such windows fail the
   * absolute gate during the query. */
  energy = pow(10.0, (loudness + 0.691) / 10.0);

  if (st->selected_count == st->selected_cap) {
    size_t new_cap = st->selected_cap ? st->selected_cap * 2 : 16;
    double* grown =
        (double*) realloc(st->selected_energy, new_cap * sizeof(double));
    if (!grown) {
      return -1;
    }
    st->selected_energy = grown;
    st->selected_cap = new_cap;
  }
  st->selected_energy[st->selected_count++] = energy;
  return EBUR128_SUCCESS;
}

int ebur128_dialog_add(ebur128_dialog* st,
                       const double* interleaved,
                       const unsigned char* flags,
                       size_t frames) {
  size_t i;
  size_t done = 0;

  if (!st || !interleaved || !flags) {
    return -1;
  }
  if (frames == 0) {
    return 0;
  }

  /* Validate the whole block before consuming anything, so a rejected call
   * leaves filters and window bookkeeping untouched. */
  for (i = 0; i < frames; ++i) {
    if (flags[i] > 1) {
      return -1;
    }
  }

  while (done < frames) {
    size_t space =
        (size_t) (st->frames_in_100ms - st->block_pos);
    size_t take = frames - done;
    int error;

    if (take > space) {
      take = space;
    }

    for (i = 0; i < take; ++i) {
      st->block_dialog += flags[done + i];
    }

    error = ebur128_add_frames_double(st->meas,
                                      interleaved + done * st->channels,
                                      take);
    if (error) {
      return -1;
    }

    st->block_pos += (unsigned long) take;
    done += take;

    if (st->block_pos == st->frames_in_100ms) {
      st->dialog_ring[st->blocks_done % DIALOG_BLOCKS_PER_WINDOW] =
          st->block_dialog;
      st->block_dialog = 0;
      st->block_pos = 0;
      ++st->blocks_done;

      /* The first window closes once 400 ms of programme clock have been
       * seen; shorter tails are never settled. */
      if (st->blocks_done >= DIALOG_BLOCKS_PER_WINDOW &&
          ebur128_dialog_close_window(st)) {
        return -1;
      }
    }
  }

  return 0;
}

int ebur128_dialog_query(const ebur128_dialog* st,
                         double* lufs,
                         size_t* selected,
                         size_t* gated) {
  double absolute_gate = pow(10.0, (-70.0 + 0.691) / 10.0);
  double absolute_sum = 0.0;
  double relative_sum = 0.0;
  double relative_threshold;
  size_t absolute_count = 0;
  size_t gated_count = 0;
  size_t i;

  if (!st || !lufs) {
    return -1;
  }

  if (selected) {
    *selected = st->selected_count;
  }

  for (i = 0; i < st->selected_count; ++i) {
    if (st->selected_energy[i] >= absolute_gate) {
      absolute_sum += st->selected_energy[i];
      ++absolute_count;
    }
  }

  if (absolute_count == 0) {
    *lufs = -HUGE_VAL;
    if (gated) {
      *gated = 0;
    }
    return 0;
  }

  relative_threshold =
      absolute_sum / (double) absolute_count * DIALOG_RELATIVE_GATE_FACTOR;

  for (i = 0; i < st->selected_count; ++i) {
    if (st->selected_energy[i] >= absolute_gate &&
        st->selected_energy[i] >= relative_threshold) {
      relative_sum += st->selected_energy[i];
      ++gated_count;
    }
  }

  if (gated_count == 0) {
    *lufs = -HUGE_VAL;
  } else {
    *lufs = 10.0 * log10(relative_sum / (double) gated_count) - 0.691;
  }
  if (gated) {
    *gated = gated_count;
  }
  return 0;
}
