#include "../task_support/check.h"

#include "lc3.h"
#include "lc3_group.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>


#define GROUP_DT_US      10000
#define GROUP_RATE       16000
#define GROUP_NS         160
#define GROUP_NBYTES     40
#define GROUP_NFRAMES    8
#define GROUP_FIRST      10

#define TWO_PI           6.283185307179586


/* Encode one frame of a lane-specific real waveform */
static int encode_frame(lc3_encoder_t enc, unsigned frame, unsigned lane,
    unsigned char *out)
{
    int16_t pcm[GROUP_NS];

    for (int i = 0; i < GROUP_NS; i++) {
        int idx = (int)frame * GROUP_NS + i;
        double v = lane == 0 ?
            12000.0 * sin(TWO_PI * idx / 23.0) :
             9000.0 * sin(TWO_PI * (idx + 7) / 31.0);
        pcm[i] = (int16_t)v;
    }

    TASK_CHECK(lc3_encode(enc, LC3_PCM_FORMAT_S16, pcm, 1,
        GROUP_NBYTES, out) == 0);
    return 0;
}

/* Drive a reference decoder with the exact same input as a group lane */
static int ref_decode(lc3_decoder_t dec, const void *in, int expect,
    int16_t *out)
{
    int ret = lc3_decode(dec, in, GROUP_NBYTES,
        LC3_PCM_FORMAT_S16, out, 1);
    TASK_CHECK(ret == expect);
    return 0;
}

/* Compare interleaved group output with per-lane reference PCM */
static int match_interleaved(const int16_t *pcm,
    const int16_t *left, const int16_t *right)
{
    for (int i = 0; i < GROUP_NS; i++) {
        TASK_CHECK(pcm[2*i]     == left[i]);
        TASK_CHECK(pcm[2*i + 1] == right[i]);
    }
    return 0;
}

/*
 * Full two-lane playout timeline: early future frame, exact and conflicting
 * duplicates, a missing lane (PLC), a legal-length packet the decoder
 * rejects (PLC), short capacity retry, and late packet rejection. Every
 * played frame is compared against independently driven reference decoders.
 */
static int playout_matches_reference(void)
{
    lc3_encoder_mem_16k_t em0, em1;
    lc3_decoder_mem_16k_t dm0, dm1;

    lc3_encoder_t enc0 = lc3_setup_encoder(
        GROUP_DT_US, GROUP_RATE, GROUP_RATE, &em0);
    lc3_encoder_t enc1 = lc3_setup_encoder(
        GROUP_DT_US, GROUP_RATE, GROUP_RATE, &em1);
    lc3_decoder_t dec0 = lc3_setup_decoder(
        GROUP_DT_US, GROUP_RATE, GROUP_RATE, &dm0);
    lc3_decoder_t dec1 = lc3_setup_decoder(
        GROUP_DT_US, GROUP_RATE, GROUP_RATE, &dm1);
    TASK_CHECK(enc0 && enc1 && dec0 && dec1);

    /* Two distinct real LC3 bitstreams, one per lane */
    unsigned char packets[2][GROUP_NFRAMES][GROUP_NBYTES];
    for (unsigned f = 0; f < GROUP_NFRAMES; f++) {
        TASK_CHECK(encode_frame(enc0, f, 0, packets[0][f]) == 0);
        TASK_CHECK(encode_frame(enc1, f, 1, packets[1][f]) == 0);
    }

    unsigned char garbage[GROUP_NBYTES];
    memset(garbage, 0xA5, sizeof(garbage));

    int caps[2] = { GROUP_NBYTES, GROUP_NBYTES };
    lc3_group *g = lc3_group_create(
        2, GROUP_DT_US, GROUP_RATE, GROUP_FIRST, caps);
    TASK_CHECK(g);

    int16_t pcm[2 * GROUP_NS], ref0[GROUP_NS], ref1[GROUP_NS];
    unsigned mask = 0xABCD;
    uint64_t deadline;

    /* --- A complete future frame arrives ahead of time --- */
    TASK_CHECK(lc3_group_put(g, GROUP_FIRST + 3, 0,
        packets[0][3], GROUP_NBYTES) == 0);
    TASK_CHECK(lc3_group_put(g, GROUP_FIRST + 3, 1,
        packets[1][3], GROUP_NBYTES) == 0);

    /* Playout must not jump past `next`, even with a full future frame */
    TASK_CHECK(lc3_group_play(g, NULL, pcm, 2 * GROUP_NS, &mask) == 0);
    TASK_CHECK(mask == 0xABCD);

    /* Frames beyond next + 3 are refused */
    TASK_CHECK(lc3_group_put(g, GROUP_FIRST + 4, 0,
        packets[0][4], GROUP_NBYTES) == -1);

    /* --- Frame FIRST: duplicates and conflict rules --- */
    TASK_CHECK(lc3_group_put(g, GROUP_FIRST, 0,
        packets[0][0], GROUP_NBYTES) == 0);

    /* Incomplete frame is not due: NULL deadline, or one before next */
    TASK_CHECK(lc3_group_play(g, NULL, pcm, 2 * GROUP_NS, &mask) == 0);
    deadline = GROUP_FIRST - 1;
    TASK_CHECK(lc3_group_play(g, &deadline, pcm, 2 * GROUP_NS, &mask) == 0);
    TASK_CHECK(mask == 0xABCD);

    TASK_CHECK(lc3_group_put(g, GROUP_FIRST, 1,
        packets[1][0], GROUP_NBYTES) == 0);

    /* Exact duplicate is accepted without changing state */
    TASK_CHECK(lc3_group_put(g, GROUP_FIRST, 0,
        packets[0][0], GROUP_NBYTES) == 0);
    /* Conflicting duplicate, wrong length and bad lane are rejected */
    TASK_CHECK(lc3_group_put(g, GROUP_FIRST, 0,
        packets[0][1], GROUP_NBYTES) == -1);
    TASK_CHECK(lc3_group_put(g, GROUP_FIRST, 1,
        packets[1][0], GROUP_NBYTES - 1) == -1);
    TASK_CHECK(lc3_group_put(g, GROUP_FIRST, 7,
        packets[1][0], GROUP_NBYTES) == -1);

    /* A fully assembled frame plays at once, deadline or not */
    TASK_CHECK(lc3_group_play(g, NULL, pcm, 2 * GROUP_NS, &mask) == 1);
    TASK_CHECK(mask == 0);
    TASK_CHECK(ref_decode(dec0, packets[0][0], 0, ref0) == 0);
    TASK_CHECK(ref_decode(dec1, packets[1][0], 0, ref1) == 0);
    TASK_CHECK(match_interleaved(pcm, ref0, ref1) == 0);

    /* --- Frame FIRST+1: lane 1 is missing and gets concealed --- */
    TASK_CHECK(lc3_group_put(g, GROUP_FIRST + 1, 0,
        packets[0][1], GROUP_NBYTES) == 0);

    TASK_CHECK(lc3_group_play(g, NULL, pcm, 2 * GROUP_NS, &mask) == 0);
    deadline = GROUP_FIRST;
    TASK_CHECK(lc3_group_play(g, &deadline, pcm, 2 * GROUP_NS, &mask) == 0);

    deadline = GROUP_FIRST + 1;
    TASK_CHECK(lc3_group_play(g, &deadline, pcm, 2 * GROUP_NS, &mask) == 1);
    TASK_CHECK(mask == (1u << 1));
    TASK_CHECK(ref_decode(dec0, packets[0][1], 0, ref0) == 0);
    TASK_CHECK(ref_decode(dec1, NULL, 1, ref1) == 0);
    TASK_CHECK(match_interleaved(pcm, ref0, ref1) == 0);

    /* --- Frame FIRST+2: legal-length garbage packet, decoder does PLC --- */
    TASK_CHECK(lc3_group_put(g, GROUP_FIRST + 2, 0,
        garbage, GROUP_NBYTES) == 0);
    TASK_CHECK(lc3_group_put(g, GROUP_FIRST + 2, 1,
        packets[1][2], GROUP_NBYTES) == 0);

    /* Short capacity: -1, output and history untouched */
    memset(pcm, 0x5C, sizeof(pcm));
    mask = 0xABCD;
    deadline = GROUP_FIRST + 2;
    TASK_CHECK(lc3_group_play(g, &deadline, pcm,
        2 * GROUP_NS - 1, &mask) == -1);
    TASK_CHECK(mask == 0xABCD);
    for (size_t i = 0; i < sizeof(pcm) / sizeof(pcm[0]); i++)
        TASK_CHECK(pcm[i] == (int16_t)0x5C5C);

    /* Retry with enough capacity succeeds and consumes the frame */
    TASK_CHECK(lc3_group_play(g, &deadline, pcm,
        2 * GROUP_NS, &mask) == 1);
    TASK_CHECK(mask == (1u << 0));
    TASK_CHECK(ref_decode(dec0, garbage, 1, ref0) == 0);
    TASK_CHECK(ref_decode(dec1, packets[1][2], 0, ref1) == 0);
    TASK_CHECK(match_interleaved(pcm, ref0, ref1) == 0);

    /* --- Frame FIRST+3: served from the early submission --- */
    /* A packet landing on an already played frame is late and rejected */
    TASK_CHECK(lc3_group_put(g, GROUP_FIRST + 1, 1,
        packets[1][1], GROUP_NBYTES) == -1);

    deadline = GROUP_FIRST + 3;
    TASK_CHECK(lc3_group_play(g, &deadline, pcm, 2 * GROUP_NS, &mask) == 1);
    TASK_CHECK(mask == 0);
    TASK_CHECK(ref_decode(dec0, packets[0][3], 0, ref0) == 0);
    TASK_CHECK(ref_decode(dec1, packets[1][3], 0, ref1) == 0);
    TASK_CHECK(match_interleaved(pcm, ref0, ref1) == 0);

    /* --- Remaining frames: one more missing lane, then clean frames --- */
    TASK_CHECK(lc3_group_put(g, GROUP_FIRST + 4, 0,
        packets[0][4], GROUP_NBYTES) == 0);
    TASK_CHECK(lc3_group_put(g, GROUP_FIRST + 4, 1,
        packets[1][4], GROUP_NBYTES) == 0);
    deadline = 1000;
    TASK_CHECK(lc3_group_play(g, &deadline, pcm, 2 * GROUP_NS, &mask) == 1);
    TASK_CHECK(mask == 0);
    TASK_CHECK(ref_decode(dec0, packets[0][4], 0, ref0) == 0);
    TASK_CHECK(ref_decode(dec1, packets[1][4], 0, ref1) == 0);
    TASK_CHECK(match_interleaved(pcm, ref0, ref1) == 0);

    /* Lane 0 missing again */
    TASK_CHECK(lc3_group_put(g, GROUP_FIRST + 5, 1,
        packets[1][5], GROUP_NBYTES) == 0);
    deadline = GROUP_FIRST + 5;
    TASK_CHECK(lc3_group_play(g, &deadline, pcm, 2 * GROUP_NS, &mask) == 1);
    TASK_CHECK(mask == (1u << 0));
    TASK_CHECK(ref_decode(dec0, NULL, 1, ref0) == 0);
    TASK_CHECK(ref_decode(dec1, packets[1][5], 0, ref1) == 0);
    TASK_CHECK(match_interleaved(pcm, ref0, ref1) == 0);

    for (unsigned f = 6; f < GROUP_NFRAMES; f++) {
        TASK_CHECK(lc3_group_put(g, GROUP_FIRST + f, 0,
            packets[0][f], GROUP_NBYTES) == 0);
        TASK_CHECK(lc3_group_put(g, GROUP_FIRST + f, 1,
            packets[1][f], GROUP_NBYTES) == 0);
        deadline = GROUP_FIRST + f;
        TASK_CHECK(lc3_group_play(g, &deadline,
            pcm, 2 * GROUP_NS, &mask) == 1);
        TASK_CHECK(mask == 0);
        TASK_CHECK(ref_decode(dec0, packets[0][f], 0, ref0) == 0);
        TASK_CHECK(ref_decode(dec1, packets[1][f], 0, ref1) == 0);
        TASK_CHECK(match_interleaved(pcm, ref0, ref1) == 0);
    }

    /* --- End state: UINT64_MAX delivery stops playout and submissions --- */
    TASK_CHECK(lc3_group_deliver(g, UINT64_MAX) == 0);
    TASK_CHECK(lc3_group_deliver(g, UINT64_MAX) == -1);
    TASK_CHECK(lc3_group_deliver(g, 0) == -1);

    TASK_CHECK(lc3_group_put(g, GROUP_FIRST + GROUP_NFRAMES, 0,
        packets[0][0], GROUP_NBYTES) == -1);
    /* Late packet for a frame already delivered */
    TASK_CHECK(lc3_group_put(g, GROUP_FIRST + GROUP_NFRAMES - 1, 0,
        packets[0][GROUP_NFRAMES - 1], GROUP_NBYTES) == -1);

    deadline = GROUP_FIRST + GROUP_NFRAMES;
    TASK_CHECK(lc3_group_play(g, &deadline, pcm, 2 * GROUP_NS, &mask) == 0);
    TASK_CHECK(lc3_group_play(g, NULL, pcm, 2 * GROUP_NS, &mask) == 0);

    lc3_group_destroy(g);
    return 0;
}

/*
 * Creation and submission parameter validation, plus 1- and 4-lane groups.
 */
static int window_and_parameter_validation(void)
{
    int caps[4] = { GROUP_NBYTES, GROUP_NBYTES, GROUP_NBYTES, GROUP_NBYTES };
    unsigned char packet[GROUP_NBYTES];
    memset(packet, 0, sizeof(packet));

    TASK_CHECK(lc3_group_create(0, GROUP_DT_US, GROUP_RATE, 0, caps) == NULL);
    TASK_CHECK(lc3_group_create(5, GROUP_DT_US, GROUP_RATE, 0, caps) == NULL);
    TASK_CHECK(lc3_group_create(2, 5000, GROUP_RATE, 0, caps) == NULL);
    TASK_CHECK(lc3_group_create(2, GROUP_DT_US, 11025, 0, caps) == NULL);
    TASK_CHECK(lc3_group_create(2, GROUP_DT_US, GROUP_RATE, 0, NULL) == NULL);

    int bad_min[2] = { LC3_MIN_FRAME_BYTES - 1, GROUP_NBYTES };
    int bad_max[2] = { LC3_MAX_FRAME_BYTES + 1, GROUP_NBYTES };
    TASK_CHECK(lc3_group_create(
        2, GROUP_DT_US, GROUP_RATE, 0, bad_min) == NULL);
    TASK_CHECK(lc3_group_create(
        2, GROUP_DT_US, GROUP_RATE, 0, bad_max) == NULL);

    lc3_group *one = lc3_group_create(
        1, GROUP_DT_US, GROUP_RATE, 42, caps);
    TASK_CHECK(one);
    TASK_CHECK(lc3_group_put(one, 42, 0, packet, GROUP_NBYTES) == 0);
    unsigned mask;
    uint64_t deadline = 42;
    int16_t pcm[GROUP_NS];
    TASK_CHECK(lc3_group_play(one, &deadline, pcm, GROUP_NS, &mask) == 1);
    TASK_CHECK(mask == 0);
    lc3_group_destroy(one);

    lc3_group *four = lc3_group_create(
        4, GROUP_DT_US, GROUP_RATE, 0, caps);
    TASK_CHECK(four);
    TASK_CHECK(lc3_group_put(four, 0, 3, packet, GROUP_NBYTES) == 0);
    TASK_CHECK(lc3_group_put(four, 0, 4, packet, GROUP_NBYTES) == -1);
    lc3_group_destroy(four);

    /* 7.5 ms frames at 8 kHz, with distinct legal sizes per lane */
    int caps_75[2] = { 26, LC3_MAX_FRAME_BYTES };
    lc3_group *g75 = lc3_group_create(2, 7500, 8000, 3, caps_75);
    TASK_CHECK(g75);
    TASK_CHECK(lc3_frame_samples(7500, 8000) == 60);

    unsigned char big[LC3_MAX_FRAME_BYTES];
    memset(big, 0, sizeof(big));
    TASK_CHECK(lc3_group_put(g75, 3, 0, packet, 26) == 0);
    TASK_CHECK(lc3_group_put(g75, 3, 0, packet, 27) == -1);
    TASK_CHECK(lc3_group_put(g75, 3, 1, big, LC3_MAX_FRAME_BYTES) == 0);

    uint64_t dl75 = 3;
    int16_t pcm75[2 * 60];
    unsigned mask75;
    TASK_CHECK(lc3_group_play(g75, &dl75, pcm75, 2 * 60, &mask75) == 1);
    TASK_CHECK(mask75 == 0);
    lc3_group_destroy(g75);

    lc3_group *g = lc3_group_create(
        2, GROUP_DT_US, GROUP_RATE, 7, caps);
    TASK_CHECK(g);

    TASK_CHECK(lc3_group_put(NULL, 7, 0, packet, GROUP_NBYTES) == -1);
    TASK_CHECK(lc3_group_put(g, UINT64_MAX, 0, packet, GROUP_NBYTES) == -1);
    TASK_CHECK(lc3_group_play(NULL, NULL, pcm, GROUP_NS, &mask) == -1);
    TASK_CHECK(lc3_group_play(g, NULL, NULL, 2 * GROUP_NS, &mask) == -1);
    TASK_CHECK(lc3_group_play(g, NULL, pcm, 2 * GROUP_NS, NULL) == -1);

    /* The reserved end marker frame number is never a regular slot */
    TASK_CHECK(lc3_group_put(g, 7, 0, packet, GROUP_NBYTES) == 0);
    TASK_CHECK(lc3_group_put(g, 10, 0, packet, GROUP_NBYTES) == 0);
    TASK_CHECK(lc3_group_put(g, 11, 0, packet, GROUP_NBYTES) == -1);

    lc3_group_destroy(g);
    lc3_group_destroy(NULL);
    return 0;
}

/*
 * Frame numbers do not wrap: the last playable frame ends the group, and
 * the end marker stops playout even when a frame is still buffered.
 */
static int end_state_and_no_wrap(void)
{
    int caps[2] = { GROUP_NBYTES, GROUP_NBYTES };
    unsigned char packet[GROUP_NBYTES];
    memset(packet, 0x33, sizeof(packet));

    /* Group starting one frame before the frame number space ends */
    lc3_group *g = lc3_group_create(
        2, GROUP_DT_US, GROUP_RATE, UINT64_MAX - 1, caps);
    TASK_CHECK(g);

    TASK_CHECK(lc3_group_put(g, UINT64_MAX - 1, 0,
        packet, GROUP_NBYTES) == 0);
    TASK_CHECK(lc3_group_put(g, UINT64_MAX - 1, 1,
        packet, GROUP_NBYTES) == 0);
    TASK_CHECK(lc3_group_put(g, UINT64_MAX, 0,
        packet, GROUP_NBYTES) == -1);

    uint64_t deadline = UINT64_MAX - 1;
    int16_t pcm[2 * GROUP_NS];
    unsigned mask;
    TASK_CHECK(lc3_group_play(g, &deadline,
        pcm, 2 * GROUP_NS, &mask) == 1);

    /* next is now UINT64_MAX: the empty frame can still be concealed once,
     * after which the group ends instead of rolling the clock back to 0 */
    deadline = UINT64_MAX;
    TASK_CHECK(lc3_group_play(g, &deadline,
        pcm, 2 * GROUP_NS, &mask) == 1);
    TASK_CHECK(mask == 3u);
    TASK_CHECK(lc3_group_play(g, &deadline,
        pcm, 2 * GROUP_NS, &mask) == 0);
    TASK_CHECK(lc3_group_put(g, UINT64_MAX - 1, 0,
        packet, GROUP_NBYTES) == -1);
    lc3_group_destroy(g);

    /* End marker stops playout at once, even with a frame buffered */
    g = lc3_group_create(2, GROUP_DT_US, GROUP_RATE, 5, caps);
    TASK_CHECK(g);
    TASK_CHECK(lc3_group_put(g, 5, 0, packet, GROUP_NBYTES) == 0);
    TASK_CHECK(lc3_group_put(g, 5, 1, packet, GROUP_NBYTES) == 0);
    TASK_CHECK(lc3_group_deliver(g, UINT64_MAX) == 0);

    deadline = 5;
    TASK_CHECK(lc3_group_play(g, &deadline,
        pcm, 2 * GROUP_NS, &mask) == 0);
    TASK_CHECK(lc3_group_play(g, NULL,
        pcm, 2 * GROUP_NS, &mask) == 0);
    TASK_CHECK(lc3_group_put(g, 5, 0, packet, GROUP_NBYTES) == -1);
    lc3_group_destroy(g);

    return 0;
}


const struct task_case task_cases[] = {
    { "GroupPlayout", "PlayoutMatchesReference", playout_matches_reference },
    { "GroupPlayout", "WindowAndParameterValidation",
        window_and_parameter_validation },
    { "GroupPlayout", "EndStateAndNoWrap", end_state_and_no_wrap },
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
