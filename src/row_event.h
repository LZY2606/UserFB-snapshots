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

#ifndef DAV1D_SRC_ROW_EVENT_H
#define DAV1D_SRC_ROW_EVENT_H

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

#include "dav1d/dav1d.h"

struct Dav1dContext;
struct Dav1dFrameContext;
struct Dav1dPicture;

/*
 * Per-instance row delivery configuration and serialization.
 *
 * The lock serializes every user callback invocation (and the session state
 * updates around them), so callbacks for one picture can never run
 * concurrently and a flush/close that takes the lock waits for an in-flight
 * callback to finish.
 */
typedef struct Dav1dRowDelivery {
    Dav1dRowCallback cb;
    void *cookie;
    pthread_mutex_t lock;
    int lock_inited;
    uint64_t next_id; ///< next display occurrence picture_id
} Dav1dRowDelivery;

/*
 * Per-frame (Dav1dFrameContext) row session. Only valid while the frame is
 * being decoded / delivered.
 */
typedef struct Dav1dRowSession {
    int active;          ///< DAV1D_ROW_BEGIN sent, terminal event not yet sent
    int terminal_sent;   ///< exactly one of END/ABORT has been sent
    uint64_t picture_id;
    Dav1dPicture pic;    ///< row-owned reference to the final output picture
    int h;               ///< final output luma height
    int layout;          ///< enum Dav1dPixelLayout
    int sbh;             ///< number of superblock rows
    int sb_h;            ///< luma pixels per superblock row (64 or 128)
    uint32_t *done;      ///< bitmap of sbrows whose full filter chain completed
    int done_words;
    int contig;          ///< number of contiguous completed sbrows from 0
    int pub_y;           ///< luma rows already published (frontier)
} Dav1dRowSession;

void dav1d_row_init(Dav1dRowDelivery *r, Dav1dRowCallback cb, void *cookie);
void dav1d_row_close(Dav1dRowDelivery *r);

/* Start a session for a displayed frame. out_pic is the final output picture
 * (c->out.p for frame threading delay 1, or the show-existing reference).
 * Emits DAV1D_ROW_BEGIN and assigns a fresh picture_id. Returns 0 on success
 * or a negative DAV1D_ERR code on allocation failure. */
int dav1d_row_begin(struct Dav1dContext *c, struct Dav1dFrameContext *f,
                    const struct Dav1dPicture *out_pic);

/* Note that the complete deblock+CDEF+superres+LR chain for sbrow sby has
 * finished. Publishes every newly stable contiguous prefix as PIXELS.
 * Safe to call from worker threads; calls the user callback under the
 * delivery lock. */
void dav1d_row_note_sbrow(struct Dav1dContext *c, struct Dav1dFrameContext *f,
                          int sby);

/* Terminate a session: on res == 0 flush the remaining prefix and emit
 * DAV1D_ROW_END(0); otherwise emit DAV1D_ROW_ABORT(res). Idempotent. */
void dav1d_row_frame_finish(struct Dav1dContext *c, struct Dav1dFrameContext *f,
                            int res);

/* Abort every active session (used by dav1d_flush). Emits one ABORT with a
 * negative code for each BEGIN'ed but unfinished picture. Also synchronizes
 * with callbacks currently executing. */
void dav1d_row_flush(struct Dav1dContext *c);

/* Deliver a complete already-decoded picture as a single display occurrence
 * (show_existing_frame): BEGIN, one PIXELS [0, h), END. Assigns a fresh id. */
void dav1d_row_deliver_existing(struct Dav1dContext *c,
                                struct Dav1dFrameContext *f,
                                const struct Dav1dPicture *pic);

#endif /* DAV1D_SRC_ROW_EVENT_H */
