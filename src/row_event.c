/*
 * Copyright © 2021, VideoLAN and dav1d authors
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
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 * LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND
 * ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "dav1d/dav1d.h"

#include "src/internal.h"
#include "src/picture.h"
#include "src/row_event.h"

/*
 * Every sbrow filter chain (deblock cols/rows, CDEF, super-resolution
 * resize and loop restoration) leaves the last 8 luma rows of the sbrow
 * for the next sbrow's chain: the horizontal edge deblocking at the sbrow
 * boundary and the CDEF / resize / LR overlap strips all reach 8 rows into
 * the previous sbrow. Chroma halves that for 4:2:0 (4 rows).
 *
 * Therefore, once the contiguous chain prefix [0..k] has completed, the
 * rows that can never be touched by any later chain are
 *   (k + 1) * sb_h - 8  (or the full height for the last sbrow).
 * This matches the ordering built into dav1d_filter_sbrow_*() and
 * dav1d_lr_sbrow(), so every published byte is the exact final output byte.
 */
#define ROW_FILTER_TAIL_Y 8

void dav1d_row_init(Dav1dRowDelivery *const r,
                    Dav1dRowCallback cb, void *const cookie)
{
    memset(r, 0, sizeof(*r));
    r->cb = cb;
    r->cookie = cookie;
    r->next_id = 0;
    if (pthread_mutex_init(&r->lock, NULL) == 0)
        r->lock_inited = 1;
}

void dav1d_row_close(Dav1dRowDelivery *const r)
{
    if (r->lock_inited) {
        pthread_mutex_destroy(&r->lock);
        r->lock_inited = 0;
    }
    r->cb = NULL;
    r->cookie = NULL;
}

static void row_invoke_locked(Dav1dRowDelivery *const r,
                             const Dav1dRowEvent *const ev)
{
    /* The lock is held by the caller; this serializes callbacks for all
     * pictures and makes flush/close wait for a callback in progress. */
    r->cb(r->cookie, ev);
}

/* Largest luma row (<= h) that is guaranteed final after the contiguous
 * completed sbrow prefix stored in s. */
static int row_stable_frontier(const Dav1dRowSession *const s)
{
    if (s->contig <= 0)
        return 0;

    const int last = s->contig - 1;
    int y;
    if (last + 1 >= s->sbh) {
        y = s->h;
    } else {
        y = (last + 1) * s->sb_h - ROW_FILTER_TAIL_Y;
        if (y > s->h)
            y = s->h;
        /* Non-final stripe boundaries must land on chroma vertical sample
         * boundaries for 4:2:0 (2 luma rows). The pipeline frontiers are
         * already multiples of 8; this keeps the guarantee for any stream. */
        if (s->layout == DAV1D_PIXEL_LAYOUT_I420)
            y &= ~1;
    }
    if (y < s->pub_y)
        y = s->pub_y;
    return y;
}

static void row_session_reset(Dav1dRowSession *const s)
{
    dav1d_picture_unref_internal(&s->pic);
    free(s->done);
    memset(s, 0, sizeof(*s));
}

int dav1d_row_begin(Dav1dContext *const c, Dav1dFrameContext *const f,
                    const Dav1dPicture *const out_pic)
{
    Dav1dRowDelivery *const r = &c->row;
    if (!r->cb || !out_pic || !out_pic->data[0])
        return 0;

    Dav1dRowSession *const s = &f->row;
    const int words = (f->sbh + 31) >> 5;
    uint32_t *const done = calloc((size_t)words ? (size_t)words : 1,
                                  sizeof(*done));
    if (!done)
        return DAV1D_ERR(ENOMEM);

    pthread_mutex_lock(&r->lock);
    /* A previous session on this frame slot must have been terminated. */
    if (s->active) {
        pthread_mutex_unlock(&r->lock);
        free(done);
        return DAV1D_ERR(EINVAL);
    }

    memset(s, 0, sizeof(*s));
    s->done = done;
    s->done_words = words;
    s->sbh = f->sbh > 0 ? f->sbh : 1;
    s->sb_h = f->sb_step * 4;
    s->h = out_pic->p.h;
    s->layout = out_pic->p.layout;
    s->picture_id = ++r->next_id;
    s->active = 1;

    dav1d_picture_ref(&s->pic, out_pic);

    const Dav1dRowEvent ev = {
        .type = DAV1D_ROW_BEGIN,
        .picture_id = s->picture_id,
        .picture = &s->pic,
        .y0 = 0,
        .y1 = 0,
        .status = 0,
    };
    row_invoke_locked(r, &ev);
    pthread_mutex_unlock(&r->lock);
    return 0;
}

void dav1d_row_note_sbrow(Dav1dContext *const c, Dav1dFrameContext *const f,
                         const int sby)
{
    Dav1dRowDelivery *const r = &c->row;
    if (!r->cb)
        return;
    /* Once the frame is in error the pixels are not a successful output;
     * the terminal ABORT is emitted by the frame finish/flush path. */
    if (atomic_load_explicit(&f->task_thread.error, memory_order_acquire))
        return;

    Dav1dRowSession *const s = &f->row;

    pthread_mutex_lock(&r->lock);
    if (!s->active || s->terminal_sent) {
        pthread_mutex_unlock(&r->lock);
        return;
    }

    if (sby >= 0 && sby < s->sbh && s->done) {
        s->done[sby >> 5] |= 1U << (sby & 31);
        while (s->contig < s->sbh &&
               (s->done[s->contig >> 5] & (1U << (s->contig & 31))))
        {
            s->contig++;
        }
    }

    const int stable = row_stable_frontier(s);
    if (stable > s->pub_y) {
        const int y0 = s->pub_y;
        const int y1 = stable;
        s->pub_y = y1;
        const Dav1dRowEvent ev = {
            .type = DAV1D_ROW_PIXELS,
            .picture_id = s->picture_id,
            .picture = &s->pic,
            .y0 = y0,
            .y1 = y1,
            .status = 0,
        };
        row_invoke_locked(r, &ev);
    }
    pthread_mutex_unlock(&r->lock);
}

void dav1d_row_frame_finish(Dav1dContext *const c, Dav1dFrameContext *const f,
                            const int res)
{
    Dav1dRowDelivery *const r = &c->row;
    if (!r->cb)
        return;
    Dav1dRowSession *const s = &f->row;

    pthread_mutex_lock(&r->lock);
    if (!s->active || s->terminal_sent) {
        pthread_mutex_unlock(&r->lock);
        return;
    }
    s->terminal_sent = 1;

    if (res == 0) {
        if (s->pub_y < s->h) {
            const Dav1dRowEvent pix = {
                .type = DAV1D_ROW_PIXELS,
                .picture_id = s->picture_id,
                .picture = &s->pic,
                .y0 = s->pub_y,
                .y1 = s->h,
                .status = 0,
            };
            s->pub_y = s->h;
            row_invoke_locked(r, &pix);
        }
        const Dav1dRowEvent end = {
            .type = DAV1D_ROW_END,
            .picture_id = s->picture_id,
            .picture = &s->pic,
            .y0 = 0,
            .y1 = 0,
            .status = 0,
        };
        row_invoke_locked(r, &end);
    } else {
        const Dav1dRowEvent abort = {
            .type = DAV1D_ROW_ABORT,
            .picture_id = s->picture_id,
            .picture = &s->pic,
            .y0 = 0,
            .y1 = 0,
            .status = res < 0 ? res : DAV1D_ERR(EINVAL),
        };
        row_invoke_locked(r, &abort);
    }

    s->active = 0;
    row_session_reset(s);
    pthread_mutex_unlock(&r->lock);
}

void dav1d_row_flush(Dav1dContext *const c)
{
    Dav1dRowDelivery *const r = &c->row;
    if (!r->cb || !r->lock_inited)
        return;

    /* Taking the lock here waits for any callback currently executing on a
     * worker thread (callbacks are issued with the lock held). */
    pthread_mutex_lock(&r->lock);
    for (unsigned n = 0; n < c->n_fc; n++) {
        Dav1dRowSession *const s = &c->fc[n].row;
        if (!s->active || s->terminal_sent)
            continue;
        s->terminal_sent = 1;
        const Dav1dRowEvent abort = {
            .type = DAV1D_ROW_ABORT,
            .picture_id = s->picture_id,
            .picture = &s->pic,
            .y0 = 0,
            .y1 = 0,
            .status = DAV1D_ERR(ECANCELED),
        };
        row_invoke_locked(r, &abort);
        s->active = 0;
        row_session_reset(s);
    }
    pthread_mutex_unlock(&r->lock);
}

void dav1d_row_deliver_existing(Dav1dContext *const c,
                                Dav1dFrameContext *const f,
                                const Dav1dPicture *const pic)
{
    Dav1dRowDelivery *const r = &c->row;
    if (!r->cb || !pic || !pic->data[0])
        return;

    Dav1dRowSession *const s = &f->row;

    pthread_mutex_lock(&r->lock);
    /* A show-existing display is a brand new display occurrence: never reuse
     * the identity or state of the previous (coded) display. */
    if (s->active) {
        pthread_mutex_unlock(&r->lock);
        return;
    }

    memset(s, 0, sizeof(*s));
    s->picture_id = ++r->next_id;
    s->h = pic->p.h;
    s->layout = pic->p.layout;
    s->pub_y = s->h;
    s->active = 1;
    s->terminal_sent = 1; /* the whole sequence is completed inline */
    dav1d_picture_ref(&s->pic, pic);

    const Dav1dRowEvent begin = {
        .type = DAV1D_ROW_BEGIN,
        .picture_id = s->picture_id,
        .picture = &s->pic,
        .y0 = 0, .y1 = 0, .status = 0,
    };
    row_invoke_locked(r, &begin);

    const Dav1dRowEvent pixels = {
        .type = DAV1D_ROW_PIXELS,
        .picture_id = s->picture_id,
        .picture = &s->pic,
        .y0 = 0,
        .y1 = s->h,
        .status = 0,
    };
    row_invoke_locked(r, &pixels);

    const Dav1dRowEvent end = {
        .type = DAV1D_ROW_END,
        .picture_id = s->picture_id,
        .picture = &s->pic,
        .y0 = 0, .y1 = 0, .status = 0,
    };
    row_invoke_locked(r, &end);

    row_session_reset(s);
    pthread_mutex_unlock(&r->lock);
}
