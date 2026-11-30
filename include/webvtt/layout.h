/**
 * Copyright (c) 2013 Mozilla Foundation and Contributors
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are
 * met:
 *
 *  - Redistributions of source code must retain the above copyright
 * notice, this list of conditions and the following disclaimer.
 *  - Redistributions in binary form must reproduce the above copyright
 * notice, this list of conditions and the following disclaimer in the
 * documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
 * A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
 * HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 * SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
 * LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#ifndef __WEBVTT_LAYOUT_H__
# define __WEBVTT_LAYOUT_H__
# include "util.h"
# include "cue.h"

#if defined(__cplusplus) || defined(c_plusplus)
extern "C" {
#endif

/**
 * Box layout for regular (non-region) cues.
 *
 * The renderer keeps ownership of text shaping: it supplies a measurement
 * callback and receives, for every cue active at the requested time, either
 * a drawable rectangle (in the same coordinate space as the supplied
 * viewport) or an unplaced marker. The layout is a pure function of its
 * inputs -- the cue list is never modified and no state is kept between
 * calls, so seeking back to an earlier time reproduces the same boxes.
 */

typedef struct
webvtt_box_metrics_t {
  /**
   * Actual size of the shaped box, in the cue's local axes: the inline axis
   * runs along the text direction, the block axis runs along the direction
   * in which new lines grow.
   */
  double inline_size;
  double block_size;
  /**
   * Normal line advance along the block axis, used to position cues with a
   * non-percentage 'line' setting and to resolve collisions.
   */
  double line_step;
} webvtt_box_metrics;

/**
 * Measure a cue's box. Called on demand, once per active cue, with the
 * cue's writing direction and the inline length it is allowed to use
 * (the cue 'size' setting applied to the viewport inline axis). Return 0
 * on success; any other value marks the cue unplaced.
 */
typedef int ( WEBVTT_CALLBACK *webvtt_measure_box_fn )( void *userdata,
                                                        const webvtt_cue *cue,
                                                        webvtt_vertical_type writing,
                                                        double max_inline,
                                                        webvtt_box_metrics *metrics );

typedef struct
webvtt_cue_box_t {
  const webvtt_cue *cue;
  int placed; /* non-zero: x/y/w/h are valid; zero: cue could not be placed */
  double x, y, w, h;
} webvtt_cue_box;

/**
 * Compute boxes for the cues in 'cues' (in input order) that are active at
 * 'time', i.e. cue->from <= time < cue->until (half-open interval).
 *
 * 'boxes' receives one entry per active cue, in input order. If 'boxes' is
 * NULL or '*box_count' is smaller than the number of active cues, the
 * required count is stored in 'box_count' and WEBVTT_UNFINISHED is
 * returned. On success '*box_count' holds the number of entries written.
 *
 * Placement follows the parsed 'line', 'position', 'size' and 'align'
 * settings for all three writing directions. Cues with an explicit 'line'
 * are placed before 'auto' cues; within a tier, input order is kept. A
 * colliding box is shifted along its block axis in steps of one line step,
 * first towards the viewport midpoint (towards the positive block
 * direction when exactly on it), then the other way. Only positions fully
 * contained in the viewport and not intersecting an already placed box are
 * accepted; touching edges is allowed. A cue for which no position works
 * is reported with placed == 0.
 */
WEBVTT_EXPORT webvtt_status
webvtt_layout_cue_boxes( const webvtt_cue *const *cues, webvtt_uint cue_count,
                         webvtt_timestamp time,
                         double viewport_x, double viewport_y,
                         double viewport_width, double viewport_height,
                         webvtt_measure_box_fn measure, void *userdata,
                         webvtt_cue_box *boxes, webvtt_uint *box_count );

#if defined(__cplusplus) || defined(c_plusplus)
}
#endif

#endif
