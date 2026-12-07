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

#include "config.h"

#include <errno.h>

#include "dav1d/dav1d.h"

#include "src/row_event.h"

void (*dav1d_row_test_hook)(void *f, int sby, int sbh) = NULL;

/* Invoke the user callback. Must be called with c->row_lock held; the lock
 * serializes all callbacks of one decoder instance, so events of a single
 * picture are never delivered concurrently. */
static void emit_event(const Dav1dContext *const c,
                       const uint64_t id, const Dav1dPicture *const pic,
                       const enum Dav1dRowEventType type,
                       const int y0, const int y1, const int status)
{
    Dav1dRowEvent ev;
    ev.type = type;
    ev.picture_id = id;
    ev.picture = pic;
    ev.y0 = y0;
    ev.y1 = y1;
    ev.status = status;
    c->row_callback(c->row_cookie, &ev);
}

void dav1d_row_event_begin(Dav1dContext *const c, Dav1dFrameContext *const f) {
    pthread_mutex_lock(&c->row_lock);
    /* snapshot of the output picture: parameters and input attributes are
     * fixed by now, the pixel memory stays valid until the frame exits */
    f->row.pic = f->sr_cur.p;
    f->row.id = c->row_next_id++;
    f->row.next_y = 0;
    f->row.state = 1;
    emit_event(c, f->row.id, &f->row.pic, DAV1D_ROW_BEGIN, 0, 0, 0);
    pthread_mutex_unlock(&c->row_lock);
}

void dav1d_row_event_progress(Dav1dFrameContext *const f, const int stable_y) {
    Dav1dContext *const c = (Dav1dContext *) f->c;
    const int h = f->row.pic.p.h;
    int y = stable_y;
    if (y > h) y = h;

    pthread_mutex_lock(&c->row_lock);
    if (f->row.state == 1 && y > f->row.next_y) {
        emit_event(c, f->row.id, &f->row.pic, DAV1D_ROW_PIXELS,
                   f->row.next_y, y, 0);
        f->row.next_y = y;
    }
    if (f->row.state == 1 && f->row.next_y >= h) {
        f->row.state = 2;
        emit_event(c, f->row.id, &f->row.pic, DAV1D_ROW_END, 0, 0, 0);
    }
    pthread_mutex_unlock(&c->row_lock);
}

void dav1d_row_event_abort(Dav1dFrameContext *const f, int err) {
    Dav1dContext *const c = (Dav1dContext *) f->c;
    if (!c->row_callback) return;
    if (err == -1) // flush sentinel from dav1d_flush()
        err = DAV1D_ERR(ECANCELED);
    else if (err >= 0)
        err = DAV1D_ERR(EINVAL);

    pthread_mutex_lock(&c->row_lock);
    if (f->row.state == 1) {
        f->row.state = 2;
        emit_event(c, f->row.id, &f->row.pic, DAV1D_ROW_ABORT, 0, 0, err);
    }
    pthread_mutex_unlock(&c->row_lock);
}

void dav1d_row_event_show_existing(Dav1dContext *const c,
                                   const Dav1dThreadPicture *const tp)
{
    if (!c->row_callback) return;

    pthread_mutex_lock(&c->row_lock);
    c->row_show.pic = tp->p;
    c->row_show.id = tp->row_id;
    /* the referenced picture is fully decoded, so the whole image can be
     * published at once */
    emit_event(c, c->row_show.id, &c->row_show.pic, DAV1D_ROW_BEGIN, 0, 0, 0);
    emit_event(c, c->row_show.id, &c->row_show.pic, DAV1D_ROW_PIXELS,
               0, tp->p.p.h, 0);
    emit_event(c, c->row_show.id, &c->row_show.pic, DAV1D_ROW_END, 0, 0, 0);
    pthread_mutex_unlock(&c->row_lock);
}
