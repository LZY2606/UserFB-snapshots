/*
 * Copyright (C) 2026 libass contributors
 *
 * This file is part of libass.
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#ifndef LIBASS_CONTEXT_WRAP_H
#define LIBASS_CONTEXT_WRAP_H

#include "ass.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Contextual (global-optimization) line wrapping for events carrying the
 * optional {\zbr} breakpoint tag.  See task_support/context-wrap-contract.md
 * and README.md for the full rules and fallback boundaries.
 *
 * The feature is opt-in per renderer and defaults to disabled
 * (see ass_set_contextual_wrap_enabled() in ass.h).
 */

/* Contract limits. */
#define ASS_CW_MAX_CHARS     256   /* decoded logical characters per event */
#define ASS_CW_MAX_CUTS      64    /* internal break candidates before cluster filtering */
#define ASS_CW_MAX_LINES     (ASS_CW_MAX_CHARS + 1)

struct render_context;

/*
 * Record a canonical top-level {\zbr} override block while parsing an event.
 * The recorded value is the index of the next logical glyph, i.e. the
 * boundary between the preceding and following logical characters.
 * Nested tags (inside {\t(...)}) are not standalone markers.
 */
void ass_cw_parse_begin(struct render_context *state);
void ass_cw_note_marker(struct render_context *state, int nested);
void ass_cw_markers_free(struct render_context *state);

/* Release renderer-owned introspection state. */
void ass_cw_renderer_done(ASS_Renderer *renderer);

/*
 * Run the contextual wrap planner and, on success, install the selected
 * lines' own independently shaped glyphs into state->text_info together
 * with the linebreak flags and line count.
 *
 * Returns 1 when the new path took over the event (the caller still runs
 * glyph retrieval, whitespace trimming and measurement), or 0 when the
 * event is out of scope / planning failed; the caller must then run the
 * legacy pipeline on the untouched parsed glyph array.
 */
int ass_context_wrap_apply(struct render_context *state, double max_text_width);

/*
 * Introspection snapshot of the most recent contextual layout on a renderer.
 * The pointer is owned by the renderer and remains valid until the next
 * contextual layout or renderer destruction.  It contains plain integers
 * only (no glyph pointers), so it is safe to read from tests.
 */
typedef struct ass_cw_interval {
    int lo;        /* first backbone glyph index of the shaped interval */
    int hi;        /* one past the last backbone glyph index */
    int width26;   /* measured advance in 26.6 fixed point, edge spaces excluded */
} AssCwInterval;

typedef struct ass_cw_debug {
    int active;              /* 1 if the new path handled the last eligible event */
    int fallback_reason;     /* 0 = handled; otherwise ASS_CW_FALLBACK_* */
    int n_chars;             /* text_info->length seen by the planner */
    int W26;                 /* available width quantized to 26.6 */
    int n_segments;          /* hard segments separated by explicit \N */
    int n_cuts_raw;          /* internal candidates before cluster filtering */
    int n_cuts_legal;        /* candidates after cluster-internal filtering */
    int n_lines;             /* selected line count */
    uint64_t cost;           /* minimized sum of squared residual widths */
    int n_chosen;            /* length of the chosen logical breakpoint sequence */
    int chosen[ASS_CW_MAX_CUTS + 2];
    int chosen_kind[ASS_CW_MAX_CUTS + 2];  /* 0 = zbr marker, 1 = ASCII space run */
    int line_lo[ASS_CW_MAX_LINES];
    int line_hi[ASS_CW_MAX_LINES];
    int line_width[ASS_CW_MAX_LINES];
    int n_intervals;         /* distinct candidate intervals shaped this layout */
    AssCwInterval *intervals;
} AssCwDebug;

#define ASS_CW_FALLBACK_DISABLED        0
#define ASS_CW_FALLBACK_NO_MARKER       1
#define ASS_CW_FALLBACK_TOO_MANY_CHARS  2
#define ASS_CW_FALLBACK_TOO_MANY_CUTS   3
#define ASS_CW_FALLBACK_BIDI_CONTROL    4
#define ASS_CW_FALLBACK_DRAWING         5
#define ASS_CW_FALLBACK_KARAOKE         6
#define ASS_CW_FALLBACK_SCROLL          7
#define ASS_CW_FALLBACK_VERTICAL        8
#define ASS_CW_FALLBACK_BAD_WIDTH        9
#define ASS_CW_FALLBACK_EMPTY_SEGMENT  10
#define ASS_CW_FALLBACK_SHAPER          11
#define ASS_CW_FALLBACK_ALLOC           12
#define ASS_CW_FALLBACK_OVERFLOW        13
#define ASS_CW_FALLBACK_SHAPE           14

const AssCwDebug *ass_cw_debug_get(ASS_Renderer *renderer);

#ifdef __cplusplus
}
#endif

#endif /* LIBASS_CONTEXT_WRAP_H */
