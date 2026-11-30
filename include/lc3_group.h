/******************************************************************************
 *
 *  Copyright 2024 Google LLC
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
 * LC3 multichannel playout group
 *
 * A group merges independently transported LC3 streams (lanes) into a
 * single interleaved PCM output, driven by absolute frame numbers.
 *
 * Packets are supplied by the caller with `lc3_group_put()`, each tagged
 * with its absolute frame number and lane index. Playback is pulled with
 * `lc3_group_play()`, which emits at most one frame `next` per call.
 *
 * A lane which has no packet for the frame being played is concealed with
 * the decoder PLC of that same lane, while the other lanes keep decoding
 * their own packets. Decoder, PLC and filter states therefore never cross
 * lanes.
 *
 * Up to four frame numbers are retained: `next` to `next + 3`. Packets for
 * later frames are refused.
 *
 * The group is not thread-safe, the caller drives it from one thread.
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
 * Group handle
 */

typedef struct lc3_group lc3_group;


/**
 * Create a playout group
 * channels        Number of lanes, from 1 to 4
 * dt_us           Frame duration in us, standard non-HR mode
 * rate            Sample rate in Hz (standard mode, 8 to 48 KHz)
 * first           Absolute frame number of the first playable frame
 * frame_bytes     Per-lane frame size in bytes
 * return          Group handle, NULL on bad parameters
 *
 * Each entry of `frame_bytes` must be a valid LC3 frame size for the
 * selected configuration. The PCM produced by `lc3_group_play()` is
 * interleaved according to the lane index.
 */
LC3_EXPORT lc3_group *lc3_group_create(
    unsigned channels, int dt_us, int rate, uint64_t first,
    const int *frame_bytes);

/**
 * Submit a packet to a lane
 * group           Group handle
 * frame           Absolute frame number of the packet
 * lane            Lane index
 * packet, bytes   Packet payload, and size in bytes
 * return          0: accepted   -1: rejected
 *
 * The payload is copied. Submitting the exact same packet again for the
 * same frame and lane succeeds without changing the state. A conflicting
 * duplicate, a size mismatch, an already played frame, and a frame out of
 * the `next` to `next + 3` window are all rejected.
 */
LC3_EXPORT int lc3_group_put(
    lc3_group *group, uint64_t frame, unsigned lane,
    const void *packet, size_t bytes);

/**
 * Play the next frame
 * group           Group handle
 * deadline        Deadline of the `next` frame, in the caller time base
 * pcm, capacity   Output buffer, capacity in interleaved samples
 * concealed       Per-lane flags set when PLC produced the samples
 * return          0: nothing to play yet   1: one frame played
 *                 -1: wrong parameters
 *
 * A frame is played once either every lane has its packet, or `deadline`
 * is non-NULL and `*deadline >= next`. Missing lanes are then concealed
 * with their own decoder PLC.
 *
 * `concealed` may be NULL, otherwise it receives one flag per lane. A lane
 * is flagged when it had no packet, and also when its packet was accepted
 * for having a valid size but the decoder itself fell back to PLC.
 *
 * Nothing is played, and the output buffer and decoding history are left
 * untouched, when the frame is not ready, when `capacity` is lower than a
 * full interleaved frame, or on bad parameters.
 *
 * Playback ends after `UINT64_MAX` has been delivered: further calls to
 * `lc3_group_play()` return 0, and `lc3_group_put()` returns -1.
 */
LC3_EXPORT int lc3_group_play(
    lc3_group *group, const uint64_t *deadline,
    int16_t *pcm, size_t capacity, unsigned *concealed);

/**
 * Destroy a playout group
 * group           Group handle, may be NULL
 */
LC3_EXPORT void lc3_group_destroy(lc3_group *group);


#ifdef __cplusplus
}
#endif

#endif /* __LC3_GROUP_H */
