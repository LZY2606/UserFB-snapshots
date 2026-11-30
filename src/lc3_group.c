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

#include <lc3_group.h>

#include <stdlib.h>
#include <string.h>


/**
 * Group limits
 */

#define GROUP_MAX_CHANNELS  4
#define GROUP_WINDOW        4


/**
 * Packet slot
 */

struct group_slot {
    void *data;
};


/**
 * Playout group state
 */

struct lc3_group {
    unsigned channels;
    int dt_us, rate;
    int ns, frame_bytes[GROUP_MAX_CHANNELS];

    lc3_decoder_t decoder[GROUP_MAX_CHANNELS];
    void *decoder_mem[GROUP_MAX_CHANNELS];

    uint64_t next;
    int ended;

    /* Slots indexed by `frame & (GROUP_WINDOW - 1)`, one per lane */
    struct group_slot slot[GROUP_WINDOW][GROUP_MAX_CHANNELS];
};


/**
 * Return the last frame number of the current window
 */
static uint64_t window_last(const struct lc3_group *group)
{
    return group->next > UINT64_MAX - (GROUP_WINDOW - 1) ?
        UINT64_MAX : group->next + (GROUP_WINDOW - 1);
}

/**
 * Release all packets of a slot
 */
static void clear_slot(struct lc3_group *group, unsigned index)
{
    for (unsigned lane = 0; lane < group->channels; ++lane) {
        free(group->slot[index][lane].data);
        group->slot[index][lane].data = NULL;
    }
}

/**
 * Create a playout group
 */
LC3_EXPORT lc3_group *lc3_group_create(
    unsigned channels, int dt_us, int rate, uint64_t first,
    const int *frame_bytes)
{
    if (channels < 1 || channels > GROUP_MAX_CHANNELS ||
            !LC3_CHECK_DT_US(dt_us) || !LC3_CHECK_SR_HZ(rate) ||
            !frame_bytes)
        return NULL;

    int ns = lc3_frame_samples(dt_us, rate);
    unsigned size = lc3_decoder_size(dt_us, rate);

    if (ns <= 0 || size == 0)
        return NULL;

    for (unsigned lane = 0; lane < channels; ++lane)
        if (frame_bytes[lane] < LC3_MIN_FRAME_BYTES ||
                frame_bytes[lane] > LC3_MAX_FRAME_BYTES)
            return NULL;

    struct lc3_group *group = calloc(1, sizeof(struct lc3_group));

    if (!group)
        return NULL;

    group->channels = channels;
    group->dt_us = dt_us;
    group->rate = rate;
    group->ns = ns;
    group->next = first;
    group->ended = 0;

    for (unsigned lane = 0; lane < channels; ++lane) {
        group->frame_bytes[lane] = frame_bytes[lane];

        group->decoder_mem[lane] = malloc(size);
        group->decoder[lane] = group->decoder_mem[lane] ?
            lc3_setup_decoder(dt_us, rate, 0, group->decoder_mem[lane]) : NULL;

        if (!group->decoder[lane]) {
            lc3_group_destroy(group);
            return NULL;
        }
    }

    return group;
}

/**
 * Submit a packet to a lane
 */
LC3_EXPORT int lc3_group_put(lc3_group *group, uint64_t frame, unsigned lane,
    const void *packet, size_t bytes)
{
    if (!group || group->ended || lane >= group->channels ||
            !packet || bytes != (size_t)group->frame_bytes[lane])
        return -1;

    /* Only the `next` to `next + 3` window is accepted, never wrapped */

    if (frame < group->next || frame > window_last(group))
        return -1;

    unsigned index = (unsigned)(frame & (GROUP_WINDOW - 1));
    struct group_slot *slot = &group->slot[index][lane];

    if (slot->data) {
        /* An identical retransmission is accepted as a no-op */
        return memcmp(slot->data, packet, bytes) == 0 ? 0 : -1;
    }

    void *data = malloc(bytes);

    if (!data)
        return -1;

    memcpy(data, packet, bytes);
    slot->data = data;

    return 0;
}

/**
 * Play the next frame
 */
LC3_EXPORT int lc3_group_play(lc3_group *group, const uint64_t *deadline,
    int16_t *pcm, size_t capacity, unsigned *concealed)
{
    if (!group)
        return -1;

    if (group->ended)
        return 0;

    unsigned channels = group->channels;

    if (!pcm || capacity < (size_t)group->ns * channels)
        return -1;

    uint64_t frame = group->next;
    unsigned index = (unsigned)(frame & (GROUP_WINDOW - 1));
    struct group_slot *slot = group->slot[index];

    int complete = 1;

    for (unsigned lane = 0; lane < channels; ++lane)
        complete &= slot[lane].data != NULL;

    if (!complete && (!deadline || *deadline < frame))
        return 0;

    /* --- Decode each lane, concealing the missing ones ---- */

    unsigned mask = 0;
    int stride = (int)channels;

    for (unsigned lane = 0; lane < channels; ++lane) {
        const void *data = slot[lane].data;
        int ret = lc3_decode(group->decoder[lane], data,
            group->frame_bytes[lane], LC3_PCM_FORMAT_S16,
            pcm + lane, stride);

        if (ret < 0)
            return -1;

        mask |= (unsigned)(!data || ret == 1) << lane;
    }

    if (concealed)
        *concealed = mask;

    clear_slot(group, index);

    if (frame == UINT64_MAX)
        group->ended = 1;
    else
        group->next = frame + 1;

    return 1;
}

/**
 * Destroy a playout group
 */
LC3_EXPORT void lc3_group_destroy(lc3_group *group)
{
    if (!group)
        return;

    for (unsigned i = 0; i < GROUP_WINDOW; ++i)
        clear_slot(group, i);

    for (unsigned lane = 0; lane < group->channels; ++lane)
        free(group->decoder_mem[lane]);

    free(group);
}
