/*
 * Copyright © 2026, VideoLAN and dav1d authors
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice, this
 *    list of conditions and the following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 *    this list of conditions and the following disclaimer in the documentation
 *    and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR
 * ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#ifndef DAV1D_SRC_ROW_EVENT_H
#define DAV1D_SRC_ROW_EVENT_H

#include "src/internal.h"

/* Emit DAV1D_ROW_BEGIN for the frame occupying f. Must be called after the
 * output picture was allocated and before any decoding task for this frame
 * can complete a post-filter stage. */
void dav1d_row_event_begin(Dav1dContext *c, Dav1dFrameContext *f);

/* Publish newly stable output rows up to stable_y (luma rows of the final
 * output image). Emits DAV1D_ROW_PIXELS for the not yet published interval
 * and, once the full picture height has been reached, DAV1D_ROW_END.
 * No-op unless the frame is between BEGIN and END/ABORT. */
void dav1d_row_event_progress(Dav1dFrameContext *f, int stable_y);

/* Emit DAV1D_ROW_ABORT with a negative error code if the frame was begun but
 * not finished. err == -1 (internal flush sentinel) is reported as
 * DAV1D_ERR(ECANCELED). */
void dav1d_row_event_abort(Dav1dFrameContext *f, int err);

/* Emit the complete BEGIN/PIXELS/END sequence for a show_existing_frame
 * display of the already fully decoded picture tp->p, using the display
 * occurrence number reserved in tp->row_id. */
void dav1d_row_event_show_existing(Dav1dContext *c, const Dav1dThreadPicture *tp);

/* Reserve a display occurrence number (API thread only). */
static inline uint64_t dav1d_row_event_reserve_id(Dav1dContext *c) {
    return c->row_next_id++;
}

/* Test instrumentation, NULL in normal use. When set, called from the decode
 * paths right before the post-filter chain (deblock/cdef/super-res/LR) of
 * superblock row sby starts executing. Lets tests observe or stall filter
 * progress relative to row event delivery. */
extern void (*dav1d_row_test_hook)(void *f, int sby, int sbh);

#endif /* DAV1D_SRC_ROW_EVENT_H */
