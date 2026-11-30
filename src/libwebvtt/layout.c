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

#include <webvtt/layout.h>
#include "cue_internal.h"

/**
 * An explicit 'line' setting is recorded via the cue flags: the stored
 * line value alone cannot tell 'auto' (WEBVTT_AUTO) apart from an
 * explicit line of -1.
 */
static int
cue_has_explicit_line( const webvtt_cue *cue )
{
  return ( cue->flags & CUE_HAVE_LINE ) != 0;
}

typedef struct
placed_rect_t {
  double x, y, w, h;
} placed_rect;

/* Touching edges does not count as intersecting. */
static int
rects_intersect( const placed_rect *a, const placed_rect *b )
{
  return a->x < b->x + b->w && b->x < a->x + a->w
      && a->y < b->y + b->h && b->y < a->y + a->h;
}

/**
 * Map a box given in the cue's local axes (inline axis along the text
 * direction, block axis along the line-growth direction) back into the
 * viewport's coordinate space.
 */
static placed_rect
local_to_viewport( webvtt_vertical_type writing,
                   double viewport_x, double viewport_y,
                   double viewport_width,
                   double inline_start, double block_start,
                   double inline_size, double block_size )
{
  placed_rect r;
  switch( writing ) {
    case WEBVTT_VERTICAL_LR:
      r.x = viewport_x + block_start;
      r.y = viewport_y + inline_start;
      r.w = block_size;
      r.h = inline_size;
      break;
    case WEBVTT_VERTICAL_RL:
      r.x = viewport_x + viewport_width - block_start - block_size;
      r.y = viewport_y + inline_start;
      r.w = block_size;
      r.h = inline_size;
      break;
    case WEBVTT_HORIZONTAL:
    default:
      r.x = viewport_x + inline_start;
      r.y = viewport_y + block_start;
      r.w = inline_size;
      r.h = block_size;
      break;
  }
  return r;
}

WEBVTT_EXPORT webvtt_status
webvtt_layout_cue_boxes( const webvtt_cue *const *cues, webvtt_uint cue_count,
                         webvtt_timestamp time,
                         double viewport_x, double viewport_y,
                         double viewport_width, double viewport_height,
                         webvtt_measure_box_fn measure, void *userdata,
                         webvtt_cue_box *boxes, webvtt_uint *box_count )
{
  const webvtt_cue **active = 0;
  webvtt_uint *order = 0;
  placed_rect *placed = 0;
  webvtt_uint n_active = 0, n_placed = 0, capacity, i, j, n;
  webvtt_status status = WEBVTT_SUCCESS;

  if( !box_count || ( cue_count && !cues ) || !measure ) {
    return WEBVTT_INVALID_PARAM;
  }
  capacity = boxes ? *box_count : 0;

  /* Active cues are those whose half-open interval [from, until)
     contains 'time'. */
  for( i = 0; i < cue_count; ++i ) {
    const webvtt_cue *cue = cues[i];
    if( cue && cue->from <= time && time < cue->until ) {
      ++n_active;
    }
  }
  if( !boxes || capacity < n_active ) {
    *box_count = n_active;
    return WEBVTT_UNFINISHED;
  }
  *box_count = n_active;
  if( !n_active ) {
    return WEBVTT_SUCCESS;
  }

  active = (const webvtt_cue **)webvtt_alloc( sizeof(*active) * n_active );
  order = (webvtt_uint *)webvtt_alloc( sizeof(*order) * n_active );
  placed = (placed_rect *)webvtt_alloc( sizeof(*placed) * n_active );
  if( !active || !order || !placed ) {
    status = WEBVTT_OUT_OF_MEMORY;
    goto done;
  }

  n_active = 0;
  for( i = 0; i < cue_count; ++i ) {
    const webvtt_cue *cue = cues[i];
    if( cue && cue->from <= time && time < cue->until ) {
      active[n_active] = cue;
      boxes[n_active].cue = cue;
      boxes[n_active].placed = 0;
      boxes[n_active].x = boxes[n_active].y = 0.0;
      boxes[n_active].w = boxes[n_active].h = 0.0;
      ++n_active;
    }
  }

  /* Placement order: explicit 'line' first, then 'auto'; input order
     within each tier. Works on a private index list -- the caller's cue
     array is never reordered or modified. */
  n = 0;
  for( j = 0; j < n_active; ++j ) {
    if( cue_has_explicit_line( active[j] ) ) {
      order[n++] = j;
    }
  }
  for( j = 0; j < n_active; ++j ) {
    if( !cue_has_explicit_line( active[j] ) ) {
      order[n++] = j;
    }
  }

  for( i = 0; i < n_active; ++i ) {
    webvtt_uint ai = order[i];
    const webvtt_cue *cue = active[ai];
    webvtt_vertical_type writing = cue->settings.vertical;
    double inline_len = ( writing == WEBVTT_HORIZONTAL )
                      ? viewport_width : viewport_height;
    double block_len = ( writing == WEBVTT_HORIZONTAL )
                     ? viewport_height : viewport_width;
    webvtt_uint size = cue->settings.size;
    webvtt_uint position = cue->settings.position;
    webvtt_box_metrics m;
    double is, bs, step, anchor, i0, b0, mid, d1, d2, b = 0.0;
    int found = 0, d1_open = 1, d2_open = 1;
    webvtt_uint k;

    if( size > 100 ) {
      size = 100;
    }
    if( position > 100 ) {
      position = 100;
    }

    if( measure( userdata, cue, writing, inline_len * size / 100.0, &m ) ) {
      continue; /* unmeasurable: leave as unplaced */
    }
    is = m.inline_size < 0.0 ? 0.0 : m.inline_size;
    bs = m.block_size < 0.0 ? 0.0 : m.block_size;
    step = m.line_step;
    if( is > inline_len ) {
      is = inline_len;
    }
    if( step <= 0.0 ) {
      continue; /* no usable line step: cannot place */
    }

    /* Inline axis: 'position' is the anchor on the viewport inline axis;
       start/left, middle and end/right align the box's start, midpoint
       and end to it. */
    anchor = inline_len * position / 100.0;
    switch( cue->settings.align ) {
      case WEBVTT_ALIGN_START:
      case WEBVTT_ALIGN_LEFT:
        i0 = anchor;
        break;
      case WEBVTT_ALIGN_END:
      case WEBVTT_ALIGN_RIGHT:
        i0 = anchor - is;
        break;
      case WEBVTT_ALIGN_MIDDLE:
      default:
        i0 = anchor - is / 2.0;
        break;
    }
    if( i0 < 0.0 ) {
      i0 = 0.0;
    }
    if( i0 + is > inline_len ) {
      i0 = inline_len - is;
    }

    /* Block axis: preferred position. */
    if( !cue_has_explicit_line( cue ) ) {
      /* 'auto' stacks in from the block-axis end. */
      b0 = block_len - bs;
    } else if( !cue->snap_to_lines ) {
      /* Percentage line: fraction of the block length left over after
         subtracting the box. */
      b0 = ( block_len - bs ) * cue->settings.line / 100.0;
    } else if( cue->settings.line >= 0 ) {
      b0 = cue->settings.line * step;
    } else {
      /* Negative line numbers count in from the block-axis end. */
      b0 = block_len + ( cue->settings.line + 1 ) * step - bs;
    }

    /* On collision, search in line steps, first towards the viewport
       midpoint (positive block direction when exactly on it), then the
       other way. */
    mid = block_len / 2.0;
    d1 = ( b0 > mid ) ? -1.0 : 1.0;
    d2 = -d1;
    for( k = 0; ( d1_open || d2_open ) && !found; ++k ) {
      int dir;
      for( dir = 0; dir < 2 && !found; ++dir ) {
        double d = dir == 0 ? d1 : d2;
        double cand;
        placed_rect r;
        webvtt_uint p;
        if( k == 0 && dir == 1 ) {
          break;
        }
        if( ( dir == 0 && !d1_open ) || ( dir == 1 && !d2_open ) ) {
          continue;
        }
        cand = b0 + (double)k * d * step;
        if( cand < 0.0 || cand + bs > block_len ) {
          /* Positions only move further out of range from here. */
          if( dir == 0 ) {
            d1_open = 0;
          } else {
            d2_open = 0;
          }
          continue;
        }
        r = local_to_viewport( writing, viewport_x, viewport_y,
                               viewport_width, i0, cand, is, bs );
        for( p = 0; p < n_placed; ++p ) {
          if( rects_intersect( &r, &placed[p] ) ) {
            break;
          }
        }
        if( p == n_placed ) {
          b = cand;
          found = 1;
        }
      }
    }

    if( found ) {
      placed_rect r = local_to_viewport( writing, viewport_x, viewport_y,
                                         viewport_width, i0, b, is, bs );
      placed[n_placed++] = r;
      boxes[ai].placed = 1;
      boxes[ai].x = r.x;
      boxes[ai].y = r.y;
      boxes[ai].w = r.w;
      boxes[ai].h = r.h;
    }
  }

done:
  webvtt_free( active );
  webvtt_free( order );
  webvtt_free( placed );
  return status;
}
