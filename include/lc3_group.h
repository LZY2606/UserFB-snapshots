/******************************************************************************
 *
 *  Copyright 2022 Google LLC
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at:
 *
 *  http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 *
 ******************************************************************************/

/**
 * Multi-track LC3 playout group
 *
 * Drives one LC3 decoder per channel (lane) on a single absolute frame
 * clock. Packets are submitted out of order per lane; playout only advances
 * the frame given by the group clock, so decoder and PLC states of every
 * lane stay aligned on the same frame numbers. A lane holding a packet is
 * decoded from it, and only the lanes missing a packet are concealed.
 */

#ifndef __LC3_GROUP_H
#define __LC3_GROUP_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>
#include <stddef.h>

#include "lc3.h"


/**
 * Opaque playout group handle
 */

typedef struct lc3_group lc3_group;


/**
 * Create a playout group
 * channels        Number of lanes, between 1 and 4
 * dt_us           Frame duration in us, 7500 or 10000 (standard non-HR)
 * rate            Sample rate in Hz, 8000, 16000, 24000, 32000 or 48000
 * first           Absolute frame number playout starts at
 * frame_bytes     Per-lane packet size in bytes, each one a legal standard
 *                 non-HR LC3 frame size (20 to 400 bytes)
 * return          Group handle, NULL on bad parameters
 *
 * Only the four frame numbers `next` to `next + 3` may be held at any time,
 * `next` being the next frame number due for playout, initially `first`.
 */

LC3_EXPORT lc3_group *lc3_group_create(
    unsigned channels, int dt_us, int rate,
    uint64_t first, const int *frame_bytes);


/**
 * Submit a packet
 * g               Group handle
 * frame           Absolute frame number of the packet
 * lane            Channel index, from 0 to channels - 1
 * packet, bytes   Packet bitstream and size in bytes, the payload is copied
 *                 and `bytes` must match the configured size of the lane
 * return          0 on success, -1 on bad parameters, expired frame number,
 *                 frame outside of the 4-entry window, wrong size, or a
 *                 conflicting packet already stored for the slot
 *
 * An exact duplicate (same bytes) of an already stored packet succeeds and
 * leaves the state untouched. Submission is rejected once the group reached
 * its end state, and frame numbers never wrap around.
 */

LC3_EXPORT int lc3_group_put(lc3_group *g, uint64_t frame, unsigned lane,
    const void *packet, size_t bytes);


/**
 * Play at most the single frame due next
 * g               Group handle
 * deadline        Absolute frame clock value; when non-NULL and `*deadline`
 *                 reaches the next frame number, missing lanes are concealed.
 *                 NULL, or a deadline before the next frame, holds playout
 * pcm             Interleaved output PCM, `channels` samples per frame sample
 * capacity_samples Capacity of `pcm`, in samples
 * concealed       Bit mask of the lanes actually concealed (bit 0 = lane 0);
 *                 a valid packet whose decoder reports PLC operated is set
 * return          1 when a frame was played, 0 when nothing is due yet or
 *                 the group ended, -1 on bad parameters or insufficient
 *                 capacity
 *
 * Returning 0 or -1 never alters the output buffer nor the decoder history.
 * Frames received ahead of time never make playout jump past `next`.
 */

LC3_EXPORT int lc3_group_play(lc3_group *g, const uint64_t *deadline,
    int16_t *pcm, size_t capacity_samples, unsigned *concealed);


/**
 * Deliver the end of stream marker
 * g               Group handle
 * frame           Must be UINT64_MAX
 * return          0 on success, -1 on bad parameters or after end state
 *
 * Once delivered, playout stops (play reports 0) and further packet
 * submissions are rejected.
 */

LC3_EXPORT int lc3_group_deliver(lc3_group *g, uint64_t frame);


/**
 * Release a playout group
 */

LC3_EXPORT void lc3_group_destroy(lc3_group *g);


#ifdef __cplusplus
}
#endif

#endif /* __LC3_GROUP_H */
