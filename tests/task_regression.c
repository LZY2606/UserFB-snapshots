#include "task_support/check.h"

#include "lc3.h"
#include "lc3_group.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

#define NS      160         /* 10 ms at 16 KHz */
#define MAXP    64
#define MAXFRAMES 8
#define NLANE   2

static const int def_bytes[NLANE] = { 40, 60 };

/**
 * Reference decoders, one per lane, stepped in the same order as the group
 */

struct refs {
    lc3_decoder_t dec[NLANE];
    lc3_decoder_mem_16k_t mem[NLANE];
};

static int refs_init(struct refs *r, const int *nbytes)
{
    for (unsigned lane = 0; lane < NLANE; ++lane) {
        r->dec[lane] = lc3_setup_decoder(10000, 16000, 0, &r->mem[lane]);
        if (!r->dec[lane] || nbytes[lane] < LC3_MIN_FRAME_BYTES)
            return -1;
    }
    return 0;
}

static int ref_step(struct refs *r, unsigned lane, const void *packet,
    int nbytes, int16_t *out)
{
    return lc3_decode(r->dec[lane], packet, nbytes,
        LC3_PCM_FORMAT_S16, out, 1);
}

/**
 * Encode `frames` distinct packets for one lane
 */

static int gen_packets(unsigned char pkt[][MAXP], int frames,
    int nbytes, int lane)
{
    lc3_encoder_mem_16k_t mem;
    lc3_encoder_t enc = lc3_setup_encoder(10000, 16000, 0, &mem);
    int16_t pcm[NS];

    if (!enc)
        return -1;

    for (int f = 0; f < frames; ++f) {
        double freq = lane ? 17.3 : 23.0;

        for (int i = 0; i < NS; ++i)
            pcm[i] = (int16_t)(12000 * sin(
                6.283185307179586 * (i + f * NS + lane * 37) / freq));

        if (lc3_encode(enc, LC3_PCM_FORMAT_S16, pcm, 1, nbytes,
                pkt[f]) != 0)
            return -1;
    }

    return 0;
}

/**
 * Compare interleaved output against per-lane reference PCM
 */

static int interleave_matches(const int16_t *pcm,
    const int16_t ref[NLANE][NS])
{
    for (int i = 0; i < NS; ++i)
        for (unsigned lane = 0; lane < NLANE; ++lane)
            if (pcm[i * NLANE + lane] != ref[lane][i])
                return 0;

    return 1;
}


/* ----------------------------------------------------------------------------
 *  Cases
 * -------------------------------------------------------------------------- */

static int case_create_validation(void)
{
    int good[NLANE] = { 40, 60 };
    int too_small[NLANE] = { 19, 60 };
    int too_big[NLANE] = { 40, 401 };
    lc3_group *g;

    g = lc3_group_create(2, 10000, 16000, 0, good);
    TASK_CHECK(g != NULL);
    lc3_group_destroy(g);

    TASK_CHECK(lc3_group_create(0, 10000, 16000, 0, good) == NULL);
    TASK_CHECK(lc3_group_create(5, 10000, 16000, 0, good) == NULL);
    TASK_CHECK(lc3_group_create(2, 10000, 16000, 0, NULL) == NULL);
    TASK_CHECK(lc3_group_create(2, 3000, 16000, 0, good) == NULL);
    TASK_CHECK(lc3_group_create(2, 10000, 96000, 0, good) == NULL);
    TASK_CHECK(lc3_group_create(2, 10000, 16000, 0, too_small) == NULL);
    TASK_CHECK(lc3_group_create(2, 10000, 16000, 0, too_big) == NULL);

    /* One lane is valid as well */
    g = lc3_group_create(1, 10000, 16000, 0, good);
    TASK_CHECK(g != NULL);
    lc3_group_destroy(g);
    lc3_group_destroy(NULL);

    return 0;
}

static int case_interleaved_reference(void)
{
    const int frames = 6;
    unsigned char pkt[NLANE][MAXFRAMES][MAXP];
    int16_t out[NLANE * NS], ref[NLANE][NS];
    const uint64_t first = 7;
    lc3_group *g;
    struct refs r;
    unsigned mask;

    for (unsigned lane = 0; lane < NLANE; ++lane)
        TASK_CHECK(gen_packets(pkt[lane], frames,
            def_bytes[lane], lane) == 0);

    TASK_CHECK(refs_init(&r, def_bytes) == 0);
    g = lc3_group_create(NLANE, 10000, 16000, first, def_bytes);
    TASK_CHECK(g != NULL);

    for (int f = 0; f < frames; ++f) {
        uint64_t frame = first + f;

        TASK_CHECK(lc3_group_put(g, frame, 0, pkt[0][f],
            def_bytes[0]) == 0);
        TASK_CHECK(lc3_group_put(g, frame, 1, pkt[1][f],
            def_bytes[1]) == 0);

        mask = 0xFFFFFu;
        memset(out, 0x5C, sizeof(out));
        TASK_CHECK(lc3_group_play(g, NULL, out, NLANE * NS, &mask) == 1);
        TASK_CHECK(mask == 0);

        TASK_CHECK(ref_step(&r, 0, pkt[0][f], def_bytes[0], ref[0]) == 0);
        TASK_CHECK(ref_step(&r, 1, pkt[1][f], def_bytes[1], ref[1]) == 0);
        TASK_CHECK(interleave_matches(out, ref));
    }

    /* Nothing left and no deadline: nothing to play */
    TASK_CHECK(lc3_group_play(g, NULL, out, NLANE * NS, &mask) == 0);

    lc3_group_destroy(g);
    return 0;
}

static int case_missing_lane_plc(void)
{
    unsigned char pkt[NLANE][MAXFRAMES][MAXP];
    int16_t out[NLANE * NS], ref[NLANE][NS];
    int nb[NLANE] = { 40, 40 };
    lc3_group *g;
    struct refs r;
    unsigned mask;
    uint64_t deadline;

    for (unsigned lane = 0; lane < NLANE; ++lane)
        TASK_CHECK(gen_packets(pkt[lane], 4, nb[lane], lane) == 0);
    TASK_CHECK(refs_init(&r, nb) == 0);

    g = lc3_group_create(NLANE, 10000, 16000, 0, nb);
    TASK_CHECK(g != NULL);

    /* Frame 0 is complete, frames 1 and 2 have lane 0 only */
    TASK_CHECK(lc3_group_put(g, 0, 0, pkt[0][0], 40) == 0);
    TASK_CHECK(lc3_group_put(g, 0, 1, pkt[1][0], 40) == 0);
    TASK_CHECK(lc3_group_put(g, 1, 0, pkt[0][1], 40) == 0);
    TASK_CHECK(lc3_group_put(g, 2, 0, pkt[0][2], 40) == 0);

    mask = 0xFFFFFu;
    memset(out, 0x5C, sizeof(out));
    TASK_CHECK(lc3_group_play(g, NULL, out, NLANE * NS, &mask) == 1);
    TASK_CHECK(mask == 0);
    TASK_CHECK(ref_step(&r, 0, pkt[0][0], 40, ref[0]) == 0);
    TASK_CHECK(ref_step(&r, 1, pkt[1][0], 40, ref[1]) == 0);
    TASK_CHECK(interleave_matches(out, ref));

    /* Frame 1 is incomplete: no deadline means no event, no state change */
    memset(out, 0x5C, sizeof(out));
    TASK_CHECK(lc3_group_play(g, NULL, out, NLANE * NS, &mask) == 0);
    TASK_CHECK(mask == 0);

    deadline = 0;       /* not reached yet */
    TASK_CHECK(lc3_group_play(g, &deadline, out, NLANE * NS, &mask) == 0);

    for (int i = 0; i < NLANE * NS; ++i)
        TASK_CHECK(out[i] == 0x5C5C);

    /* Frame 1 expired: lane 1 is concealed while lane 0 decodes its packet */
    deadline = 1;
    TASK_CHECK(lc3_group_play(g, &deadline, out, NLANE * NS, &mask) == 1);
    TASK_CHECK(mask == (1u << 1));
    TASK_CHECK(ref_step(&r, 0, pkt[0][1], 40, ref[0]) == 0);
    TASK_CHECK(ref_step(&r, 1, NULL, 40, ref[1]) == 1);
    TASK_CHECK(interleave_matches(out, ref));

    /* Frame 2 same, one frame later */
    deadline = 2;
    TASK_CHECK(lc3_group_play(g, &deadline, out, NLANE * NS, &mask) == 1);
    TASK_CHECK(mask == (1u << 1));
    TASK_CHECK(ref_step(&r, 0, pkt[0][2], 40, ref[0]) == 0);
    TASK_CHECK(ref_step(&r, 1, NULL, 40, ref[1]) == 1);
    TASK_CHECK(interleave_matches(out, ref));

    /* Frame 3 has no packet at all: both lanes conceal */
    TASK_CHECK(lc3_group_play(g, NULL, out, NLANE * NS, &mask) == 0);
    deadline = 3;
    TASK_CHECK(lc3_group_play(g, &deadline, out, NLANE * NS, &mask) == 1);
    TASK_CHECK(mask == 3);
    TASK_CHECK(ref_step(&r, 0, NULL, 40, ref[0]) == 1);
    TASK_CHECK(ref_step(&r, 1, NULL, 40, ref[1]) == 1);
    TASK_CHECK(interleave_matches(out, ref));

    lc3_group_destroy(g);
    return 0;
}

static int case_conflict_duplicate(void)
{
    unsigned char pkt[NLANE][MAXFRAMES][MAXP];
    int nb[NLANE] = { 40, 40 };
    int16_t out[NLANE * NS], ref[NLANE][NS];
    lc3_group *g;
    struct refs r;
    unsigned mask;

    for (unsigned lane = 0; lane < NLANE; ++lane)
        TASK_CHECK(gen_packets(pkt[lane], 2, nb[lane], lane) == 0);
    TASK_CHECK(refs_init(&r, nb) == 0);

    g = lc3_group_create(NLANE, 10000, 16000, 5, nb);
    TASK_CHECK(g != NULL);

    /* An identical resubmission succeeds and must not decode twice */
    TASK_CHECK(lc3_group_put(g, 5, 0, pkt[0][0], 40) == 0);
    TASK_CHECK(lc3_group_put(g, 5, 0, pkt[0][0], 40) == 0);

    /* A conflicting duplicate, and a wrong length, are rejected */
    TASK_CHECK(lc3_group_put(g, 5, 0, pkt[0][1], 40) == -1);
    TASK_CHECK(lc3_group_put(g, 5, 0, pkt[0][0], 39) == -1);
    TASK_CHECK(lc3_group_put(g, 5, 0, pkt[0][0], 41) == -1);

    /* The rejected packets did not alter the retained one */
    TASK_CHECK(lc3_group_put(g, 5, 1, pkt[1][0], 40) == 0);
    mask = 0xFFFFFu;
    TASK_CHECK(lc3_group_play(g, NULL, out, NLANE * NS, &mask) == 1);
    TASK_CHECK(mask == 0);

    TASK_CHECK(ref_step(&r, 0, pkt[0][0], 40, ref[0]) == 0);
    TASK_CHECK(ref_step(&r, 1, pkt[1][0], 40, ref[1]) == 0);
    TASK_CHECK(interleave_matches(out, ref));

    lc3_group_destroy(g);
    return 0;
}

static int case_window_and_future(void)
{
    unsigned char pkt[NLANE][MAXFRAMES][MAXP];
    int nb[NLANE] = { 40, 40 };
    int16_t out[NLANE * NS], ref[NLANE][NS];
    const uint64_t first = 10;
    lc3_group *g;
    struct refs r;
    unsigned mask;

    for (unsigned lane = 0; lane < NLANE; ++lane)
        TASK_CHECK(gen_packets(pkt[lane], 4, nb[lane], lane) == 0);
    TASK_CHECK(refs_init(&r, nb) == 0);

    g = lc3_group_create(NLANE, 10000, 16000, first, nb);
    TASK_CHECK(g != NULL);

    /* Only first .. first + 3 is retained */
    TASK_CHECK(lc3_group_put(g, first + 4, 0, pkt[0][0], 40) == -1);
    TASK_CHECK(lc3_group_put(g, first - 1, 0, pkt[0][0], 40) == -1);
    TASK_CHECK(lc3_group_put(g, first + 3, 0, pkt[0][3], 40) == 0);
    TASK_CHECK(lc3_group_put(g, first + 3, 1, pkt[1][3], 40) == 0);
    TASK_CHECK(lc3_group_put(g, first, 0, pkt[0][0], 40) == 0);
    TASK_CHECK(lc3_group_put(g, first, 1, pkt[1][0], 40) == 0);

    /* Complete future frames, but `first + 1` is missing: nothing plays */
    TASK_CHECK(lc3_group_put(g, first + 1, 0, pkt[0][1], 40) == 0);
    TASK_CHECK(lc3_group_put(g, first + 1, 1, pkt[1][1], 40) == 0);
    TASK_CHECK(lc3_group_put(g, first + 2, 0, pkt[0][2], 40) == 0);
    TASK_CHECK(lc3_group_put(g, first + 2, 1, pkt[1][2], 40) == 0);

    mask = 0xFFFFFu;
    memset(out, 0x5C, sizeof(out));
    TASK_CHECK(lc3_group_put(g, first + 3, 0, pkt[0][3], 40) == 0);
    TASK_CHECK(lc3_group_play(g, NULL, out, NLANE * NS, &mask) == 1);
    TASK_CHECK(mask == 0);

    TASK_CHECK(ref_step(&r, 0, pkt[0][0], 40, ref[0]) == 0);
    TASK_CHECK(ref_step(&r, 1, pkt[1][0], 40, ref[1]) == 0);
    TASK_CHECK(interleave_matches(out, ref));

    /* Now `next` is first + 1, which is already present */
    TASK_CHECK(lc3_group_play(g, NULL, out, NLANE * NS, &mask) == 1);
    TASK_CHECK(mask == 0);
    TASK_CHECK(ref_step(&r, 0, pkt[0][1], 40, ref[0]) == 0);
    TASK_CHECK(ref_step(&r, 1, pkt[1][1], 40, ref[1]) == 0);
    TASK_CHECK(interleave_matches(out, ref));

    /* Then the two frames that arrived early */
    for (int f = 2; f <= 3; ++f) {
        TASK_CHECK(lc3_group_play(g, NULL, out, NLANE * NS, &mask) == 1);
        TASK_CHECK(mask == 0);
        TASK_CHECK(ref_step(&r, 0, pkt[0][f], 40, ref[0]) == 0);
        TASK_CHECK(ref_step(&r, 1, pkt[1][f], 40, ref[1]) == 0);
        TASK_CHECK(interleave_matches(out, ref));
    }

    lc3_group_destroy(g);
    return 0;
}

static int case_capacity_short_then_read(void)
{
    unsigned char pkt[NLANE][MAXFRAMES][MAXP];
    int nb[NLANE] = { 40, 40 };
    int16_t out[NLANE * NS], ref[NLANE][NS];
    lc3_group *g;
    struct refs r;
    unsigned mask;

    for (unsigned lane = 0; lane < NLANE; ++lane)
        TASK_CHECK(gen_packets(pkt[lane], 2, nb[lane], lane) == 0);
    TASK_CHECK(refs_init(&r, nb) == 0);

    g = lc3_group_create(NLANE, 10000, 16000, 0, nb);
    TASK_CHECK(g != NULL);

    TASK_CHECK(lc3_group_put(g, 0, 0, pkt[0][0], 40) == 0);
    TASK_CHECK(lc3_group_put(g, 0, 1, pkt[1][0], 40) == 0);
    TASK_CHECK(lc3_group_put(g, 1, 0, pkt[0][1], 40) == 0);
    TASK_CHECK(lc3_group_put(g, 1, 1, pkt[1][1], 40) == 0);

    /* One sample short: rejected, buffer and decoders untouched */
    mask = 0xFFFFFu;
    memset(out, 0x5C, sizeof(out));
    TASK_CHECK(lc3_group_play(g, NULL, out, NLANE * NS - 1, &mask) == -1);
    TASK_CHECK(mask == 0xFFFFFu);
    TASK_CHECK(lc3_group_play(g, NULL, NULL, NLANE * NS, &mask) == -1);

    for (int i = 0; i < NLANE * NS; ++i)
        TASK_CHECK(out[i] == 0x5C5C);

    /* The same frame is then read correctly, aligned on the history */
    TASK_CHECK(lc3_group_play(g, NULL, out, NLANE * NS, &mask) == 1);
    TASK_CHECK(mask == 0);
    TASK_CHECK(ref_step(&r, 0, pkt[0][0], 40, ref[0]) == 0);
    TASK_CHECK(ref_step(&r, 1, pkt[1][0], 40, ref[1]) == 0);
    TASK_CHECK(interleave_matches(out, ref));

    TASK_CHECK(lc3_group_play(g, NULL, out, NLANE * NS, &mask) == 1);
    TASK_CHECK(mask == 0);
    TASK_CHECK(ref_step(&r, 0, pkt[0][1], 40, ref[0]) == 0);
    TASK_CHECK(ref_step(&r, 1, pkt[1][1], 40, ref[1]) == 0);
    TASK_CHECK(interleave_matches(out, ref));

    lc3_group_destroy(g);
    return 0;
}

static int case_late_packet_rejected(void)
{
    unsigned char pkt[NLANE][MAXFRAMES][MAXP];
    int nb[NLANE] = { 40, 40 };
    int16_t out[NLANE * NS];
    lc3_group *g;
    unsigned mask;

    for (unsigned lane = 0; lane < NLANE; ++lane)
        TASK_CHECK(gen_packets(pkt[lane], 2, nb[lane], lane) == 0);

    g = lc3_group_create(NLANE, 10000, 16000, 0, nb);
    TASK_CHECK(g != NULL);

    TASK_CHECK(lc3_group_put(g, 0, 0, pkt[0][0], 40) == 0);
    TASK_CHECK(lc3_group_put(g, 0, 1, pkt[1][0], 40) == 0);

    mask = 0;
    TASK_CHECK(lc3_group_play(g, NULL, out, NLANE * NS, &mask) == 1);

    /* The frame has been delivered: its packets are now late */
    TASK_CHECK(lc3_group_put(g, 0, 0, pkt[0][0], 40) == -1);
    TASK_CHECK(lc3_group_put(g, 0, 1, pkt[1][0], 40) == -1);
    TASK_CHECK(lc3_group_put(g, 0, 0, pkt[0][1], 40) == -1);

    lc3_group_destroy(g);
    return 0;
}

static int case_end_of_stream(void)
{
    unsigned char pkt[NLANE][MAXFRAMES][MAXP];
    int nb[NLANE] = { 40, 40 };
    int16_t out[NLANE * NS], ref[NLANE][NS];
    const uint64_t last = UINT64_MAX;
    lc3_group *g;
    struct refs r;
    unsigned mask;

    for (unsigned lane = 0; lane < NLANE; ++lane)
        TASK_CHECK(gen_packets(pkt[lane], 2, nb[lane], lane) == 0);
    TASK_CHECK(refs_init(&r, nb) == 0);

    g = lc3_group_create(NLANE, 10000, 16000, last - 1, nb);
    TASK_CHECK(g != NULL);

    for (int f = 0; f < 2; ++f) {
        uint64_t frame = last - 1 + f;

        TASK_CHECK(lc3_group_put(g, frame, 0, pkt[0][f], 40) == 0);
        TASK_CHECK(lc3_group_put(g, frame, 1, pkt[1][f], 40) == 0);

        mask = 0xFFFFFu;
        TASK_CHECK(lc3_group_play(g, NULL, out, NLANE * NS, &mask) == 1);
        TASK_CHECK(mask == 0);

        TASK_CHECK(ref_step(&r, 0, pkt[0][f], 40, ref[0]) == 0);
        TASK_CHECK(ref_step(&r, 1, pkt[1][f], 40, ref[1]) == 0);
        TASK_CHECK(interleave_matches(out, ref));
    }

    /* `last` was delivered: ended, no play, no put, no wrap */
    mask = 0xFFFFFu;
    memset(out, 0x5C, sizeof(out));
    TASK_CHECK(lc3_group_play(g, NULL, out, NLANE * NS, &mask) == 0);
    TASK_CHECK(mask == 0xFFFFFu);
    TASK_CHECK(lc3_group_play(g, &last, out, NLANE * NS, &mask) == 0);

    for (int i = 0; i < NLANE * NS; ++i)
        TASK_CHECK(out[i] == 0x5C5C);

    TASK_CHECK(lc3_group_put(g, last, 0, pkt[0][0], 40) == -1);
    TASK_CHECK(lc3_group_put(g, 0, 0, pkt[0][0], 40) == -1);

    lc3_group_destroy(g);
    return 0;
}


/* ----------------------------------------------------------------------------
 *  Corruption-to-PLC fallback
 * -------------------------------------------------------------------------- */

/* A fixed 40-byte payload which passes the size check but makes the LC3
 * decoder fall back to PLC, through a corrupted spectral side. It was found
 * by fuzzing the reference decoder, and its outcome is deterministic. */
static const unsigned char plc_payload[40] = {
    0xa7, 0xf1, 0xd9, 0x2a, 0x82, 0xc8, 0xd8, 0xfe,
    0x43, 0x4d, 0x98, 0x55, 0x8c, 0xe2, 0xb3, 0x47,
    0x17, 0x11, 0x98, 0x54, 0x2f, 0x11, 0x2d, 0x05,
    0x58, 0xf5, 0x6b, 0xd6, 0x88, 0x07, 0x99, 0x92,
    0x48, 0x33, 0x62, 0x41, 0xf3, 0x0d, 0x23, 0xe5,
};

static int case_corrupt_packet_flagged(void)
{
    unsigned char pkt[NLANE][MAXFRAMES][MAXP];
    int nb[NLANE] = { 40, 40 };
    int16_t out[NLANE * NS], ref[NLANE][NS];
    lc3_group *g;
    struct refs r;
    unsigned mask;
    int raw;

    for (unsigned lane = 0; lane < NLANE; ++lane)
        TASK_CHECK(gen_packets(pkt[lane], 2, nb[lane], lane) == 0);
    TASK_CHECK(refs_init(&r, nb) == 0);

    /* Prime the reference decoders with the same first frame */
    TASK_CHECK(ref_step(&r, 0, pkt[0][0], 40, ref[0]) == 0);
    TASK_CHECK(ref_step(&r, 1, pkt[1][0], 40, ref[1]) == 0);

    g = lc3_group_create(NLANE, 10000, 16000, 0, nb);
    TASK_CHECK(g != NULL);

    TASK_CHECK(lc3_group_put(g, 0, 0, pkt[0][0], 40) == 0);
    TASK_CHECK(lc3_group_put(g, 0, 1, pkt[1][0], 40) == 0);
    TASK_CHECK(lc3_group_play(g, NULL, out, NLANE * NS, &mask) == 1);
    TASK_CHECK(mask == 0);

    /* A valid-length packet which the decoder itself conceals */
    raw = lc3_decode(r.dec[0], plc_payload, 40, LC3_PCM_FORMAT_S16, ref[0], 1);
    TASK_CHECK(raw == 1);
    TASK_CHECK(ref_step(&r, 1, pkt[1][1], 40, ref[1]) == 0);

    TASK_CHECK(lc3_group_put(g, 1, 0, plc_payload, 40) == 0);
    TASK_CHECK(lc3_group_put(g, 1, 1, pkt[1][1], 40) == 0);

    mask = 0;
    TASK_CHECK(lc3_group_play(g, NULL, out, NLANE * NS, &mask) == 1);
    TASK_CHECK(mask == (1u << 0));
    TASK_CHECK(interleave_matches(out, ref));

    lc3_group_destroy(g);
    return 0;
}


/* ----------------------------------------------------------------------------
 *  Test table
 * -------------------------------------------------------------------------- */

const struct task_case task_cases[] = {
    { "GroupPlayout", "create_validation",      case_create_validation },
    { "GroupPlayout", "interleaved_reference",  case_interleaved_reference },
    { "GroupPlayout", "missing_lane_plc",       case_missing_lane_plc },
    { "GroupPlayout", "conflict_duplicate",     case_conflict_duplicate },
    { "GroupPlayout", "window_and_future",      case_window_and_future },
    { "GroupPlayout", "capacity_short_then_read", case_capacity_short_then_read },
    { "GroupPlayout", "late_packet_rejected",   case_late_packet_rejected },
    { "GroupPlayout", "end_of_stream",          case_end_of_stream },
    { "GroupPlayout", "corrupt_packet_flagged", case_corrupt_packet_flagged },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
