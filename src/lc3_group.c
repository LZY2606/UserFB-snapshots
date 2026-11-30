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

#include <lc3_group.h>

#include <stdlib.h>
#include <string.h>


#define LC3_GROUP_WINDOW         4
#define LC3_GROUP_MAX_CHANNELS   4


/**
 * Multi-track playout group
 *
 * The packet window is a ring of `LC3_GROUP_WINDOW` slots, the slot pointed
 * by `head` always holding the frame number `next`. Each lane owns an
 * independent decoder, all driven on the same frame clock: a lane holding
 * a packet for the current frame is decoded from it, the others are
 * concealed, so decoder and PLC states never drift apart.
 */

struct lc3_group {
    unsigned channels;
    int dt_us, rate;
    int ns;                         /* PCM samples per frame and per lane */
    int frame_bytes[LC3_GROUP_MAX_CHANNELS];
    int max_bytes;

    uint64_t next;                  /* Next frame number due for playout */
    unsigned head;                  /* Ring slot holding `next` */
    bool ended;                     /* End marker delivered */

    void *dec_mem[LC3_GROUP_MAX_CHANNELS];
    lc3_decoder_t decoder[LC3_GROUP_MAX_CHANNELS];

    bool filled[LC3_GROUP_WINDOW][LC3_GROUP_MAX_CHANNELS];
    uint8_t *payload[LC3_GROUP_WINDOW][LC3_GROUP_MAX_CHANNELS];
    uint8_t *pool;
};


/**
 * Create a playout group
 */

LC3_EXPORT lc3_group *lc3_group_create(
    unsigned channels, int dt_us, int rate,
    uint64_t first, const int *frame_bytes)
{
    if (channels < 1 || channels > LC3_GROUP_MAX_CHANNELS ||
            (dt_us != 7500 && dt_us != 10000) ||
            !LC3_CHECK_SR_HZ(rate) || !frame_bytes)
        return NULL;

    for (unsigned l = 0; l < channels; l++) {
        if (frame_bytes[l] < LC3_MIN_FRAME_BYTES ||
            frame_bytes[l] > LC3_MAX_FRAME_BYTES)
            return NULL;
    }

    int ns = lc3_frame_samples(dt_us, rate);
    if (ns <= 0)
        return NULL;

    lc3_group *g = calloc(1, sizeof(*g));
    if (!g)
        return NULL;

    g->channels = channels;
    g->dt_us = dt_us;
    g->rate = rate;
    g->ns = ns;
    g->next = first;

    g->max_bytes = frame_bytes[0];
    for (unsigned l = 0; l < channels; l++) {
        g->frame_bytes[l] = frame_bytes[l];
        g->max_bytes = g->max_bytes > frame_bytes[l] ?
            g->max_bytes : frame_bytes[l];
    }

    g->pool = malloc((size_t)LC3_GROUP_WINDOW * channels * g->max_bytes);
    if (!g->pool)
        goto error;

    for (unsigned s = 0; s < LC3_GROUP_WINDOW; s++)
        for (unsigned l = 0; l < channels; l++)
            g->payload[s][l] =
                g->pool + ((size_t)s * channels + l) * g->max_bytes;

    for (unsigned l = 0; l < channels; l++) {
        unsigned size = lc3_decoder_size(dt_us, rate);
        g->dec_mem[l] = malloc(size);
        if (!g->dec_mem[l])
            goto error;

        g->decoder[l] = lc3_setup_decoder(
            dt_us, rate, 0, g->dec_mem[l]);
        if (!g->decoder[l])
            goto error;
    }

    return g;

error:
    lc3_group_destroy(g);
    return NULL;
}


/**
 * Submit a packet
 */

LC3_EXPORT int lc3_group_put(lc3_group *g, uint64_t frame, unsigned lane,
    const void *packet, size_t bytes)
{
    if (!g || g->ended || !packet || lane >= g->channels ||
            frame == UINT64_MAX || frame < g->next)
        return -1;

    uint64_t offset = frame - g->next;
    if (offset >= LC3_GROUP_WINDOW || (int)bytes != g->frame_bytes[lane])
        return -1;

    unsigned slot = (g->head + (unsigned)offset) % LC3_GROUP_WINDOW;

    if (g->filled[slot][lane]) {
        /* An exact duplicate is a no-op, anything else is a conflict */
        return memcmp(g->payload[slot][lane], packet, bytes) ? -1 : 0;
    }

    memcpy(g->payload[slot][lane], packet, bytes);
    g->filled[slot][lane] = true;

    return 0;
}


/**
 * Play at most the single frame due next
 */

LC3_EXPORT int lc3_group_play(lc3_group *g, const uint64_t *deadline,
    int16_t *pcm, size_t capacity_samples, unsigned *concealed)
{
    if (!g || !pcm || !concealed)
        return -1;

    size_t needed = (size_t)g->ns * g->channels;
    if (capacity_samples < needed)
        return -1;

    /* The end marker stops playout: play reports 0 and put rejects packets */
    if (g->ended)
        return 0;

    unsigned slot = g->head;
    bool complete = true;
    for (unsigned l = 0; l < g->channels; l++)
        complete &= g->filled[slot][l];

    /* A complete frame plays immediately; an incomplete one waits for the
     * deadline to conceal its missing lanes. */
    if (!complete && (!deadline || *deadline < g->next))
        return 0;

    unsigned mask = 0;

    for (unsigned l = 0; l < g->channels; l++) {
        const void *in = g->filled[slot][l] ? g->payload[slot][l] : NULL;
        int ret = lc3_decode(g->decoder[l], in, g->frame_bytes[l],
            LC3_PCM_FORMAT_S16, pcm + l, (int)g->channels);

        if (ret != 0)
            mask |= 1u << l;
    }

    *concealed = mask;

    for (unsigned l = 0; l < g->channels; l++)
        g->filled[slot][l] = false;

    g->head = (g->head + 1) % LC3_GROUP_WINDOW;

    /* Frame numbers never wrap around: the last playable frame ends
     * the group instead of rolling `next` back to 0. */
    if (g->next == UINT64_MAX)
        g->ended = true;
    else
        g->next++;

    return 1;
}


/**
 * Deliver the end of stream marker
 */

LC3_EXPORT int lc3_group_deliver(lc3_group *g, uint64_t frame)
{
    if (!g || frame != UINT64_MAX || g->ended)
        return -1;

    g->ended = true;
    return 0;
}


/**
 * Release a playout group
 */

LC3_EXPORT void lc3_group_destroy(lc3_group *g)
{
    if (!g)
        return;

    for (unsigned l = 0; l < LC3_GROUP_MAX_CHANNELS; l++)
        free(g->dec_mem[l]);

    free(g->pool);
    free(g);
}
