/*
 * tests/stream_output.c
 *
 * Task test suite for the pausable TwoLAME streaming API:
 *   twolame_set_streaming() / twolame_encode_stream()
 *
 * The file is built together with task_support/driver.c (which provides
 * main()); this file only registers task_cases[] / task_case_count and
 * uses the TASK_CHECK assertion macro from task_support/check.h.
 *
 * Coverage is split into three groups:
 *   Fields        - bit-field level pauses, independent CRC recompute,
 *                   chunk schedules, 44.1kHz padding frame lengths
 *   Flow          - counter/sentinel contract, capacity=0, illegal calls,
 *                   short tail / repeated end / empty stream, two
 *                   interleaved instances, legacy entry isolation and
 *                   the no-repeated-prepare / no-frame-cache observations
 *   Compatibility - byte-for-byte parity with an independent instance
 *                   using the legacy entries and ample output space across
 *                   MPEG-1/2, mono/stereo/joint-stereo, CBR/VBR, CRC,
 *                   padding and ancillary reservations
 */

#include "task_support/check.h"

#include "twolame.h"
#include "stream.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TASK_MAX_FRAMES (1152 * 16 + 512)
#define TASK_SBLIMIT 32

static short g_lr[2 * TASK_MAX_FRAMES];
static short g_lr2[2 * TASK_MAX_FRAMES];
static short g_mono[TASK_MAX_FRAMES];

static unsigned char refbuf[1 << 20];
static unsigned char refbuf2[1 << 20];
static unsigned char accA[1 << 20];
static unsigned char accB[1 << 20];
static unsigned char accC[1 << 20];

/* ------------------------------------------------------------------ */
/* PCM generation: non-zero, continuous, left/right distinct data      */
/* ------------------------------------------------------------------ */

static void gen_lr(short *pcm, size_t frames, unsigned seed)
{
    unsigned x = seed * 2654435761u + 12345u;
    size_t i;
    for (i = 0; i < frames; i++) {
        int l, r;
        x = x * 1664525u + 1013904223u;
        l = (int) ((x >> 17) & 0x7fffu) - 16000;
        r = (int) (((x >> 8) & 0x7fffu)) - 16000 + (int) (i % 97) - 48;
        if (l == 0)
            l = 1;
        if (r == 0)
            r = -1;
        pcm[2 * i] = (short) l;
        if ((short) r == pcm[2 * i])
            r = r + 1;
        pcm[2 * i + 1] = (short) r;
    }
}

static void gen_mono(short *pcm, size_t frames, unsigned seed)
{
    unsigned x = seed * 2246822519u + 777u;
    size_t i;
    for (i = 0; i < frames; i++) {
        int v;
        x = x * 1103515245u + 12345u;
        v = (int) ((x >> 16) & 0xffffu) - 32000 + (int) (i % 131);
        if (v == 0)
            v = 1;
        pcm[i] = (short) v;
    }
}

/* ------------------------------------------------------------------ */
/* Configuration / encoder construction                                */
/* ------------------------------------------------------------------ */

typedef struct {
    int rate;          /* input/output sample rate (same rate required) */
    int ch_in;         /* PCM channels fed (1 mono or 2 interleaved) */
    int version;       /* TWOLAME_MPEG1=1 / TWOLAME_MPEG2=0 / -1 auto */
    int mode;          /* TWOLAME_MPEG_mode */
    int bitrate;       /* CBR kbps (ignored when vbr) */
    int vbr;           /* use existing VBR path */
    float vbrlevel;    /* VBR quality */
    int crc;           /* error protection */
    int pad;           /* TWOLAME_PAD_ALL when 1 */
    int anc;           /* reserved ancillary bits */
} cfg_t;

static twolame_options *build_encoder(const cfg_t *c, int streaming)
{
    twolame_options *o = twolame_init();
    if (o == NULL)
        return NULL;
    if (streaming && twolame_set_streaming(o, 1) != 0)
        goto fail;
    if (twolame_set_num_channels(o, c->ch_in) != 0)
        goto fail;
    if (twolame_set_in_samplerate(o, c->rate) != 0)
        goto fail;
    if (twolame_set_out_samplerate(o, c->rate) != 0)
        goto fail;
    if (c->version >= 0 && twolame_set_version(o, (TWOLAME_MPEG_version) c->version) != 0)
        goto fail;
    if (twolame_set_mode(o, (TWOLAME_MPEG_mode) c->mode) != 0)
        goto fail;
    if (c->vbr) {
        if (twolame_set_VBR(o, 1) != 0)
            goto fail;
        if (twolame_set_VBR_level(o, c->vbrlevel) != 0)
            goto fail;
    } else {
        if (twolame_set_bitrate(o, c->bitrate) != 0)
            goto fail;
    }
    if (twolame_set_error_protection(o, c->crc) != 0)
        goto fail;
    if (twolame_set_padding(o, c->pad ? TWOLAME_PAD_ALL : TWOLAME_PAD_NO) != 0)
        goto fail;
    if (c->anc > 0 && twolame_set_num_ancillary_bits(o, c->anc) != 0)
        goto fail;
    if (twolame_set_verbosity(o, 0) != 0)
        goto fail;
    if (twolame_init_params(o) != 0) {
        twolame_close(&o);
        return NULL;
    }
    return o;
fail:
    twolame_close(&o);
    return NULL;
}

/* Independent reference: legacy entries with a generously sized buffer. */
static int reference_encode(const cfg_t *c, const short *pcm, size_t frames,
                           unsigned char *out, size_t cap, size_t *len)
{
    twolame_options *o = build_encoder(c, 0);
    int n, f;
    size_t total;
    if (o == NULL)
        return -1;
    n = twolame_encode_buffer_interleaved(o, pcm, (int) frames, out, (int) cap);
    if (n < 0) {
        twolame_close(&o);
        return -2;
    }
    total = (size_t) n;
    f = twolame_encode_flush(o, out + total, (int) (cap - total));
    if (f < 0) {
        twolame_close(&o);
        return -3;
    }
    total += (size_t) f;
    twolame_close(&o);
    *len = total;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Streaming driver with real consumption/production recording and     */
/* per-call destination canaries (no writes past capacity).            */
/* ------------------------------------------------------------------ */

typedef struct {
    size_t used_sum;
    size_t written_sum;
    int calls;
    int bp;
    size_t max_resident;
    unsigned stage_seen[9];
    unsigned prep_end;
} st_t;

/* sched: 0 = fixed_cap, 1 = 0/1/7/31 byte alternation, 2 = one byte.
 * offer: max frames offered per call (0 = all remaining).
 * pcm points at the first unconsumed sample for this segment; frames is
 * the number of per-channel samples available there. */
static int drive(const cfg_t *c, twolame_options *o, const short *pcm, size_t frames,
                 unsigned char *acc, size_t acc_cap, size_t *acc_len,
                 int sched, size_t fixed_cap, size_t offer, st_t *st)
{
    static const size_t alt_cap[4] = { 0, 1, 7, 31 };
    unsigned char dbuf[4096];
    size_t off = 0, ci = 0;

    memset(st, 0, sizeof(*st));
    for (;;) {
        size_t rem = frames - off;
        size_t req = offer ? (offer < rem ? offer : rem) : rem;
        size_t cap;
        unsigned char *dst = NULL, *guard = NULL;
        size_t used = 0, w = 0, k;
        int finish, rc, bad;
        int sg;

        if (sched == 1)
            cap = alt_cap[ci % 4];
        else if (sched == 2)
            cap = 1;
        else
            cap = fixed_cap;
        ci++;

        if (cap > sizeof(dbuf))
            return -10;
        if (cap > 0) {
            guard = (unsigned char *) malloc(cap + 32);
            if (guard == NULL)
                return -11;
            memset(guard, 0xCC, cap + 32);
            dst = guard + 16;
        }

        finish = (off + req == frames) ? 1 : 0;
        rc = twolame_encode_stream(o, req ? pcm + off * (size_t) c->ch_in : NULL, req,
                                   &used, dst, cap, &w, finish);
        st->calls++;
        st->used_sum += used;
        st->written_sum += w;

        if (cap > 0) {
            bad = 0;
            for (k = 0; k < 16; k++) {
                if (guard[k] != 0xCC)
                    bad = 1;
                if (guard[16 + cap + k] != 0xCC)
                    bad = 1;
            }
            if (bad) {
                printf("FAIL canary overflow cap=%zu call=%d\n", cap, st->calls);
                free(guard);
                return -12;
            }
            if (w > cap || *acc_len + w > acc_cap) {
                free(guard);
                return -13;
            }
            memcpy(acc + *acc_len, dst, w);
            *acc_len += w;
            free(guard);
        }

        if (rc < 0) {
            printf("FAIL drive rc=%d call=%d off=%zu req=%zu cap=%zu\n",
                   rc, st->calls, off, req, cap);
            return -1;
        }
        off += used;

        if (rc == 1) {
            st->bp++;
            sg = twolame_stream_current_stage(o);
            if (sg >= 0 && sg <= 8)
                st->stage_seen[sg]++;
            if (twolame_stream_resident_bytes(o) > st->max_resident)
                st->max_resident = twolame_stream_resident_bytes(o);
        }
        if (rc == 2) {
            if (off != frames) {
                printf("FAIL drive DONE with off=%zu frames=%zu\n", off, frames);
                return -14;
            }
            st->prep_end = twolame_stream_prepare_count(o);
            return 0;
        }
        if (st->calls > 2000000)
            return -15;
    }
}

static size_t expected_frames(size_t n)
{
    return n / TWOLAME_SAMPLES_PER_FRAME + (n % TWOLAME_SAMPLES_PER_FRAME != 0);
}

/* ------------------------------------------------------------------ */
/* Independent MP2 frame inspection + CRC-16 recomputation             */
/* (tables copied from the production allocation tables; the CRC is   */
/* re-implemented here with the standard MSB-first CRC-16/8005)        */
/* ------------------------------------------------------------------ */

static const int t_brtab[2][15] = {
    { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 },
    { 0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384 }
};
static const int t_sblimit[5] = { 27, 30, 8, 12, 30 };
static const int t_nbal[9] = { 4, 4, 3, 2, 4, 3, 4, 3, 2 };
static const int t_line[5][TASK_SBLIMIT] = {
    { 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 3, 3, 3, 3, -1, -1, -1,
     -1, -1 },
    { 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 3, -1,
     -1 },
    { 4, 4, 5, 5, 5, 5, 5, 5, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
     -1, -1, -1, -1, -1, -1, -1 },
    { 4, 4, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
     -1, -1, -1, -1, -1, -1 },
    { 6, 6, 6, 6, 7, 7, 7, 7, 7, 7, 7, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8,
     8 }
};
static const int t_jsbound[4] = { 4, 8, 12, 16 };

typedef struct {
    int n;
    size_t len[128];
    int crc_frames;
    int crc_bad;
} frame_info;

typedef struct {
    const unsigned char *d;
    size_t len;
    size_t bit;
} bitrd;

static int rd_bits(bitrd *r, int n, unsigned *v)
{
    unsigned x = 0;
    int i;
    for (i = 0; i < n; i++) {
        size_t bp = r->bit >> 3;
        unsigned bi = 7u - (unsigned) (r->bit & 7);
        if (bp >= r->len)
            return -1;
        x = (x << 1) | ((r->d[bp] >> bi) & 1u);
        r->bit++;
    }
    *v = x;
    return 0;
}

static unsigned crc_step(unsigned crc, int bit)
{
    crc ^= (unsigned) bit << 15;
    if (crc & 0x8000u)
        crc = (crc << 1) ^ 0x8005u;
    else
        crc <<= 1;
    return crc & 0xffffu;
}

static unsigned crc_feed(unsigned crc, unsigned val, int n)
{
    int i;
    for (i = n - 1; i >= 0; i--)
        crc = crc_step(crc, (int) ((val >> i) & 1u));
    return crc;
}

/* Walk every frame; optionally independently recompute each CRC. */
static int parse_stream(const unsigned char *d, size_t len, frame_info *fi, int do_crc)
{
    size_t at = 0;
    while (at < len) {
        const unsigned char *p = d + at;
        int id, prot, bri, sri, pad, mode, mext, br, rate, flen;
        int nch, brpc, sfrq, tab, sbl, jsb, sb, ch;
        unsigned ba[2][TASK_SBLIMIT];
        bitrd r;
        unsigned crc;

        if (len - at < 6)
            return -1;
        if (p[0] != 0xff || (p[1] & 0xe0) != 0xe0)
            return -2;
        id = (p[1] >> 3) & 1;
        prot = p[1] & 1;
        bri = (p[2] >> 4) & 0xf;
        sri = (p[2] >> 2) & 3;
        pad = (p[2] >> 1) & 1;
        mode = (p[3] >> 6) & 3;
        mext = (p[3] >> 4) & 3;

        br = t_brtab[id][bri];
        if (id)
            rate = (sri == 0) ? 44100 : (sri == 1) ? 48000 : 32000;
        else
            rate = (sri == 0) ? 22050 : (sri == 1) ? 24000 : 16000;
        if (br == 0 || rate == 0)
            return -3;
        flen = (144000 * br) / rate + pad;
        if (flen < 6 || at + (size_t) flen > len)
            return -4;
        if (fi->n >= 128)
            return -6;
        fi->len[fi->n++] = (size_t) flen;

        if (do_crc && !prot) {
            nch = (mode == TWOLAME_MONO) ? 1 : 2;
            brpc = br / nch;
            sfrq = rate / 1000;
            if (id == 1) {
                if ((sfrq == 48 && brpc >= 56) || (brpc >= 56 && brpc <= 80))
                    tab = 0;
                else if (sfrq != 48 && brpc >= 96)
                    tab = 1;
                else if (sfrq != 32 && brpc <= 48)
                    tab = 2;
                else
                    tab = 3;
            } else {
                tab = 4;
            }
            sbl = t_sblimit[tab];
            jsb = (mode == TWOLAME_JOINT_STEREO) ? t_jsbound[mext & 3] : sbl;

            memset(ba, 0, sizeof(ba));
            r.d = p;
            r.len = (size_t) flen;
            r.bit = 48;
            crc = 0xffffu;
            crc = crc_feed(crc, p[2], 8);
            crc = crc_feed(crc, p[3], 8);

            for (sb = 0; sb < sbl; sb++) {
                int chlim = (sb < jsb) ? nch : 1;
                for (ch = 0; ch < chlim; ch++) {
                    int tl = t_line[tab][sb];
                    int nb = t_nbal[tl];
                    unsigned v = 0;
                    if (rd_bits(&r, nb, &v) != 0)
                        return -5;
                    ba[ch][sb] = v;
                    crc = crc_feed(crc, v, nb);
                }
            }
            if (nch == 2)
                for (sb = jsb; sb < sbl; sb++)
                    ba[1][sb] = ba[0][sb];
            for (sb = 0; sb < sbl; sb++)
                for (ch = 0; ch < nch; ch++)
                    if (ba[ch][sb]) {
                        unsigned v = 0;
                        if (rd_bits(&r, 2, &v) != 0)
                            return -5;
                        crc = crc_feed(crc, v, 2);
                    }

            fi->crc_frames++;
            if ((crc & 0xffffu) != (((unsigned) p[4] << 8) | p[5]))
                fi->crc_bad++;
        }
        at += (size_t) flen;
    }
    return 0;
}

static int bytes_equal(const unsigned char *a, size_t na, const unsigned char *b, size_t nb)
{
    size_t i;
    if (na != nb) {
        printf("INFO length mismatch %zu vs %zu\n", na, nb);
        return 1;
    }
    for (i = 0; i < na; i++)
        if (a[i] != b[i]) {
            printf("INFO first byte diff at %zu: %02x vs %02x\n", i, a[i], b[i]);
            return 2;
        }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Compatibility matrix helper                                         */
/* ------------------------------------------------------------------ */

static int compat_run(const cfg_t *c, const short *pcm, size_t N,
                      size_t *rlen, size_t *alen, st_t *st, frame_info *fi)
{
    twolame_options *o;
    if (reference_encode(c, pcm, N, refbuf, sizeof refbuf, rlen) != 0)
        return 1;
    o = build_encoder(c, 1);
    if (o == NULL)
        return 2;
    if (drive(c, o, pcm, N, accA, sizeof accA, alen, 1, 0, 0, st) != 0) {
        twolame_close(&o);
        return 3;
    }
    twolame_close(&o);
    if (bytes_equal(accA, *alen, refbuf, *rlen) != 0)
        return 4;
    if (c->crc && parse_stream(accA, *alen, fi, 1) != 0)
        return 5;
    return 0;
}

/* ================================================================== */
/* Group: Fields                                                       */
/* ================================================================== */

/* F1: byte-at-a-time output across a joint-stereo + CRC frame stream
 * (which forces a backpressure stall inside every bit-field region);
 * independently recompute every CRC; the core stall mask proves pauses
 * land inside the quantization fields.  The 0/1/7/31 alternation is
 * covered together with parity in F2. */
static int case_fields_crc_and_field_pause(void)
{
    cfg_t c = { 44100, 2, 1, TWOLAME_JOINT_STEREO, 128, 0, 5.0f, 1, 0, 0 };
    size_t N = 1152 * 8 + 300;
    size_t rlen = 0, alen = 0;
    st_t st;
    frame_info fi;
    int i, seen = 0;

    gen_lr(g_lr, N, 101);
    TASK_CHECK(reference_encode(&c, g_lr, N, refbuf, sizeof refbuf, &rlen) == 0);
    {
        twolame_options *o = build_encoder(&c, 1);
        unsigned mask;
        TASK_CHECK(o != NULL);
        memset(&st, 0, sizeof st);
        TASK_CHECK(drive(&c, o, g_lr, N, accA, sizeof accA, &alen, 2, 0, 257, &st) == 0);
        mask = twolame_stream_stall_mask(o);
        /* Byte-wise backpressure must pause inside bit-allocation, SCFSI,
         * scalefactor and sample-codeword fields (and the CRC field). */
        TASK_CHECK((mask & (1u << TWOLAME_FW_CRC)) != 0);
        TASK_CHECK((mask & (1u << TWOLAME_FW_BITALLOC)) != 0);
        TASK_CHECK((mask & (1u << TWOLAME_FW_SCFSI)) != 0);
        TASK_CHECK((mask & (1u << TWOLAME_FW_SCALEF)) != 0);
        TASK_CHECK((mask & (1u << TWOLAME_FW_SAMPLES)) != 0);
        twolame_close(&o);
    }
    TASK_CHECK(alen == rlen);
    TASK_CHECK(bytes_equal(accA, alen, refbuf, rlen) == 0);
    memset(&fi, 0, sizeof fi);
    TASK_CHECK(parse_stream(accA, alen, &fi, 1) == 0);
    TASK_CHECK(fi.crc_frames == (int) expected_frames(N));
    TASK_CHECK(fi.crc_bad == 0);
    TASK_CHECK(st.used_sum == N);
    TASK_CHECK(st.written_sum == alen);
    TASK_CHECK(st.max_resident <= 1);
    for (i = TWOLAME_FW_BITALLOC; i <= TWOLAME_FW_SAMPLES; i++)
        if (st.stage_seen[i] > 0)
            seen++;
    TASK_CHECK(seen >= 2);
    printf("CASEINFO Fields/crc_pause bytes=%zu calls=%d bp=%d stallmask-field-checks=1 crcframes=%d\n",
           alen, st.calls, st.bp, fi.crc_frames);
    return 0;
}

/* F2: byte-at-a-time output and 0/1/7/31 alternation for a rich
 * CBR+CRC+padding+ancillary stream; both must equal the reference and
 * prepare each frame exactly once. */
static int case_fields_chunk_schedules(void)
{
    cfg_t c = { 44100, 2, 1, TWOLAME_STEREO, 192, 0, 5.0f, 1, 1, 16 };
    size_t N = 1152 * 10 + 137;
    size_t rlen = 0, l1 = 0, l2 = 0;
    st_t s1, s2;
    twolame_options *o;

    gen_lr(g_lr, N, 202);
    TASK_CHECK(reference_encode(&c, g_lr, N, refbuf, sizeof refbuf, &rlen) == 0);

    o = build_encoder(&c, 1);
    TASK_CHECK(o != NULL);
    TASK_CHECK(drive(&c, o, g_lr, N, accA, sizeof accA, &l1, 2, 0, 1152, &s1) == 0);
    {
        unsigned mask1 = twolame_stream_stall_mask(o);
        /* Byte-at-a-time output pauses inside every quantization field
         * region.  The short fixed-width tail items (CRC/padding/
         * ancillary) are verified byte-for-byte by the parity checks. */
        TASK_CHECK((mask1 & (1u << TWOLAME_FW_BITALLOC)) != 0);
        TASK_CHECK((mask1 & (1u << TWOLAME_FW_SCFSI)) != 0);
        TASK_CHECK((mask1 & (1u << TWOLAME_FW_SCALEF)) != 0);
        TASK_CHECK((mask1 & (1u << TWOLAME_FW_SAMPLES)) != 0);
        TASK_CHECK((mask1 & (1u << TWOLAME_FW_ZERO)) != 0);
    }
    twolame_close(&o);
    TASK_CHECK(l1 == rlen);
    TASK_CHECK(bytes_equal(accA, l1, refbuf, rlen) == 0);
    TASK_CHECK(s1.prep_end == expected_frames(N));
    TASK_CHECK(s1.max_resident <= 1);
    TASK_CHECK(s1.bp > 400);

    o = build_encoder(&c, 1);
    TASK_CHECK(o != NULL);
    TASK_CHECK(drive(&c, o, g_lr, N, accB, sizeof accB, &l2, 1, 0, 0, &s2) == 0);
    twolame_close(&o);
    TASK_CHECK(l2 == rlen);
    TASK_CHECK(bytes_equal(accB, l2, refbuf, rlen) == 0);
    TASK_CHECK(s2.prep_end == expected_frames(N));
    TASK_CHECK(s2.max_resident <= 1);
    TASK_CHECK(s2.calls > s2.bp);

    printf("CASEINFO Fields/chunk_sched ref=%zu byte=%zu(calls=%d,bp=%d) alt=%zu(calls=%d,bp=%d) prep=%u\n",
           rlen, l1, s1.calls, s1.bp, l2, s2.calls, s2.bp, s2.prep_end);
    return 0;
}

/* F3: 44.1kHz/192k PAD_ALL must produce both padding frame lengths
 * (626 without the padding slot and 627 with it), including the tail. */
static int case_fields_padding_two_lengths(void)
{
    cfg_t c = { 44100, 2, 1, TWOLAME_STEREO, 192, 0, 5.0f, 0, 1, 0 };
    size_t N = 1152 * 14 + 500;
    size_t rlen = 0, alen = 0;
    st_t st;
    frame_info fi;
    int has626 = 0, has627 = 0, i;

    gen_lr(g_lr, N, 303);
    TASK_CHECK(reference_encode(&c, g_lr, N, refbuf, sizeof refbuf, &rlen) == 0);
    {
        twolame_options *o = build_encoder(&c, 1);
        TASK_CHECK(o != NULL);
        TASK_CHECK(drive(&c, o, g_lr, N, accA, sizeof accA, &alen, 1, 0, 0, &st) == 0);
        twolame_close(&o);
    }
    TASK_CHECK(alen == rlen);
    TASK_CHECK(bytes_equal(accA, alen, refbuf, rlen) == 0);
    memset(&fi, 0, sizeof fi);
    TASK_CHECK(parse_stream(accA, alen, &fi, 0) == 0);
    TASK_CHECK(fi.n == (int) expected_frames(N));
    for (i = 0; i < fi.n; i++) {
        if (fi.len[i] == 626)
            has626 = 1;
        if (fi.len[i] == 627)
            has627 = 1;
    }
    TASK_CHECK(has626);
    TASK_CHECK(has627);
    printf("CASEINFO Fields/padding lengths frames=%d has626=%d has627=%d bytes=%zu\n",
           fi.n, has626, has627, alen);
    return 0;
}

/* ================================================================== */
/* Group: Flow                                                         */
/* ================================================================== */

/* L1: capacity=0 contract, mandatory counters, sentinel clearing and
 * illegal-request rejection, followed by a successful full run. */
static int case_flow_cap0_and_illegal(void)
{
    cfg_t c = { 44100, 2, 1, TWOLAME_STEREO, 192, 0, 5.0f, 0, 0, 0 };
    size_t N = 1152 * 3 + 100;
    size_t rlen = 0, alen = 0;
    size_t u = 0x123456789abcdef0ULL, w = 0x0fedcba987654321ULL;
    unsigned char db[256];
    twolame_options *o;
    st_t st;

    gen_lr(g_lr, N, 404);
    TASK_CHECK(reference_encode(&c, g_lr, N, refbuf, sizeof refbuf, &rlen) == 0);
    o = build_encoder(&c, 1);
    TASK_CHECK(o != NULL);

    /* capacity=0: backpressure, zero counters, no consumption, no lock. */
    u = 0x123456789abcdef0ULL;
    w = 0x0fedcba987654321ULL;
    TASK_CHECK(twolame_encode_stream(o, g_lr, N, &u, NULL, 0, &w, 1) == 1);
    TASK_CHECK(u == 0);
    TASK_CHECK(w == 0);
    TASK_CHECK(twolame_stream_prepare_count(o) == 0);

    /* Illegal finish value. */
    u = 11;
    w = 22;
    TASK_CHECK(twolame_encode_stream(o, g_lr, 10, &u, db, sizeof db, &w, 2) == -1);
    TASK_CHECK(u == 0);
    TASK_CHECK(w == 0);

    /* frames>0 with NULL pcm. */
    TASK_CHECK(twolame_encode_stream(o, NULL, 5, &u, db, sizeof db, &w, 0) == -1);
    TASK_CHECK(u == 0);
    TASK_CHECK(w == 0);

    /* capacity>0 with NULL dst. */
    TASK_CHECK(twolame_encode_stream(o, g_lr, 10, &u, NULL, 64, &w, 0) == -1);
    TASK_CHECK(u == 0);
    TASK_CHECK(w == 0);

    /* Mandatory counter pointers. */
    TASK_CHECK(twolame_encode_stream(o, g_lr, 10, NULL, db, sizeof db, &w, 0) == -1);
    TASK_CHECK(twolame_encode_stream(o, g_lr, 10, &u, db, sizeof db, NULL, 0) == -1);
    TASK_CHECK(twolame_encode_stream(NULL, g_lr, 10, &u, db, sizeof db, &w, 0) == -1);

    /* State must be untouched and the stream still completes correctly. */
    TASK_CHECK(twolame_stream_prepare_count(o) == 0);
    TASK_CHECK(drive(&c, o, g_lr, N, accA, sizeof accA, &alen, 1, 0, 257, &st) == 0);
    twolame_close(&o);
    TASK_CHECK(alen == rlen);
    TASK_CHECK(bytes_equal(accA, alen, refbuf, rlen) == 0);
    TASK_CHECK(st.used_sum == N);
    TASK_CHECK(st.prep_end == expected_frames(N));
    printf("CASEINFO Flow/cap0_illegal bytes=%zu calls=%d prep=%u\n", alen, st.calls, st.prep_end);
    return 0;
}

/* L2: short tail handled once by the old flush rule; repeated drains
 * after DONE return 2 with zero counts; done stream rejects new input;
 * an empty stream produces no frame. */
static int case_flow_tail_repeat_empty(void)
{
    cfg_t c = { 44100, 2, 1, TWOLAME_STEREO, 192, 0, 5.0f, 1, 0, 0 };
    size_t N = 1152 * 2 + 37;
    size_t rlen = 0, alen = 0;
    size_t u = 99, w = 99;
    unsigned char db[256];
    twolame_options *o, *e;
    st_t st;

    gen_lr(g_lr, N, 505);
    TASK_CHECK(reference_encode(&c, g_lr, N, refbuf, sizeof refbuf, &rlen) == 0);
    o = build_encoder(&c, 1);
    TASK_CHECK(o != NULL);
    TASK_CHECK(drive(&c, o, g_lr, N, accA, sizeof accA, &alen, 1, 0, 0, &st) == 0);
    TASK_CHECK(alen == rlen);
    TASK_CHECK(bytes_equal(accA, alen, refbuf, rlen) == 0);
    TASK_CHECK(st.prep_end == 3);

    /* Repeated zero-input drains after completion. */
    TASK_CHECK(twolame_encode_stream(o, NULL, 0, &u, db, sizeof db, &w, 1) == 2);
    TASK_CHECK(u == 0 && w == 0);
    TASK_CHECK(twolame_encode_stream(o, NULL, 0, &u, db, sizeof db, &w, 0) == 2);
    TASK_CHECK(u == 0 && w == 0);

    /* New input after the end is locked/complete is illegal. */
    TASK_CHECK(twolame_encode_stream(o, g_lr, 100, &u, db, sizeof db, &w, 0) == -1);
    TASK_CHECK(u == 0 && w == 0);
    twolame_close(&o);

    /* Empty stream: one zero-input finish call with real output space. */
    e = build_encoder(&c, 1);
    TASK_CHECK(e != NULL);
    u = 1;
    w = 1;
    TASK_CHECK(twolame_encode_stream(e, NULL, 0, &u, db, sizeof db, &w, 1) == 2);
    TASK_CHECK(u == 0);
    TASK_CHECK(w == 0);
    TASK_CHECK(twolame_encode_stream(e, NULL, 0, &u, db, sizeof db, &w, 1) == 2);
    TASK_CHECK(u == 0 && w == 0);
    TASK_CHECK(twolame_stream_prepare_count(e) == 0);
    twolame_close(&e);
    printf("CASEINFO Flow/tail_repeat_empty tailN=%zu bytes=%zu prep=%u\n", N, alen, st.prep_end);
    return 0;
}

/* L3: illegal requests interleaved before a run do not perturb state;
 * the subsequent stream matches the reference. */
static int case_flow_illegal_then_continue(void)
{
    cfg_t c = { 44100, 2, 1, TWOLAME_STEREO, 128, 0, 5.0f, 0, 0, 0 };
    size_t N = 1152 * 4 + 123;
    size_t rlen = 0, alen = 0;
    size_t u = 0, w = 0;
    unsigned char db[128];
    twolame_options *o;
    st_t st;

    gen_lr(g_lr, N, 606);
    TASK_CHECK(reference_encode(&c, g_lr, N, refbuf, sizeof refbuf, &rlen) == 0);
    o = build_encoder(&c, 1);
    TASK_CHECK(o != NULL);

    TASK_CHECK(twolame_encode_stream(o, g_lr, 33, &u, db, 64, &w, 9) == -1);
    TASK_CHECK(u == 0 && w == 0);
    TASK_CHECK(twolame_encode_stream(o, NULL, 7, &u, db, 64, &w, 0) == -1);
    TASK_CHECK(u == 0 && w == 0);
    TASK_CHECK(twolame_encode_stream(o, g_lr, 7, &u, NULL, 64, &w, 1) == -1);
    TASK_CHECK(u == 0 && w == 0);
    TASK_CHECK(twolame_stream_prepare_count(o) == 0);

    TASK_CHECK(drive(&c, o, g_lr, N, accA, sizeof accA, &alen, 2, 0, 37, &st) == 0);
    twolame_close(&o);
    TASK_CHECK(alen == rlen);
    TASK_CHECK(bytes_equal(accA, alen, refbuf, rlen) == 0);
    TASK_CHECK(st.used_sum == N);
    TASK_CHECK(st.prep_end == expected_frames(N));
    printf("CASEINFO Flow/illegal_continue bytes=%zu calls=%d prep=%u\n", alen, st.calls, st.prep_end);
    return 0;
}

/* L4: two independent streaming instances driven call-by-call in an
 * interleaved fashion with different configurations and PCM; each must
 * match its own legacy reference. */
static int case_flow_two_instances_interleave(void)
{
    cfg_t ca = { 44100, 2, 1, TWOLAME_STEREO, 192, 0, 5.0f, 1, 0, 0 };
    cfg_t cb = { 22050, 2, 0, TWOLAME_STEREO, 64, 0, 5.0f, 0, 1, 0 };
    size_t NA = 1152 * 6 + 200, NB = 1152 * 5 + 99;
    size_t rA = 0, rB = 0, lA = 0, lB = 0;
    size_t offA = 0, offB = 0;
    int dA = 0, dB = 0, calls = 0;
    unsigned char db[64];
    twolame_options *oA, *oB;

    gen_lr(g_lr, NA, 707);
    gen_lr(g_lr2, NB, 808);
    TASK_CHECK(reference_encode(&ca, g_lr, NA, refbuf, sizeof refbuf, &rA) == 0);
    TASK_CHECK(reference_encode(&cb, g_lr2, NB, refbuf2, sizeof refbuf2, &rB) == 0);
    oA = build_encoder(&ca, 1);
    oB = build_encoder(&cb, 1);
    TASK_CHECK(oA != NULL && oB != NULL);

    while ((!dA || !dB) && calls < 200000) {
        if (!dA) {
            size_t req = NA - offA, u = 0, w = 0;
            int rc = twolame_encode_stream(oA, g_lr + 2 * offA, req, &u, db, 7, &w, 1);
            calls++;
            TASK_CHECK(rc >= 0);
            TASK_CHECK(w <= 7);
            memcpy(accA + lA, db, w);
            lA += w;
            offA += u;
            if (rc == 2) {
                TASK_CHECK(offA == NA);
                dA = 1;
            }
        }
        if (!dB) {
            size_t req = NB - offB, u = 0, w = 0;
            int rc = twolame_encode_stream(oB, g_lr2 + 2 * offB, req, &u, db, 11, &w, 1);
            calls++;
            TASK_CHECK(rc >= 0);
            TASK_CHECK(w <= 11);
            memcpy(accB + lB, db, w);
            lB += w;
            offB += u;
            if (rc == 2) {
                TASK_CHECK(offB == NB);
                dB = 1;
            }
        }
    }
    TASK_CHECK(dA && dB);
    TASK_CHECK(lA == rA);
    TASK_CHECK(bytes_equal(accA, lA, refbuf, rA) == 0);
    TASK_CHECK(lB == rB);
    TASK_CHECK(bytes_equal(accB, lB, refbuf2, rB) == 0);
    TASK_CHECK(twolame_stream_prepare_count(oA) == expected_frames(NA));
    TASK_CHECK(twolame_stream_prepare_count(oB) == expected_frames(NB));
    twolame_close(&oA);
    twolame_close(&oB);
    printf("CASEINFO Flow/interleave calls=%d A=%zu B=%zu\n", calls, lA, lB);
    return 0;
}

/* L5: streaming enabled rejects the legacy entries without changing
 * state; the setter is gated before init; disabled mode keeps the old
 * byte stream (chunked legacy vs one-shot reference); streaming init
 * rejects DAB / energy levels / freeformat. */
static int case_flow_legacy_isolation(void)
{
    cfg_t c = { 44100, 2, 1, TWOLAME_STEREO, 192, 0, 5.0f, 0, 0, 0 };
    size_t N = 1152 * 3 + 50;
    size_t rlen = 0, alen = 0, clen = 0;
    twolame_options *o, *q;
    int n, f;
    st_t st;

    gen_lr(g_lr, N, 909);
    TASK_CHECK(reference_encode(&c, g_lr, N, refbuf, sizeof refbuf, &rlen) == 0);

    /* Streaming instance: legacy entries are rejected. */
    o = build_encoder(&c, 1);
    TASK_CHECK(o != NULL);
    TASK_CHECK(twolame_encode_buffer_interleaved(o, g_lr, 1152, accC, sizeof accC) == -1);
    TASK_CHECK(twolame_encode_flush(o, accC, sizeof accC) == -1);
    TASK_CHECK(twolame_stream_prepare_count(o) == 0);
    TASK_CHECK(drive(&c, o, g_lr, N, accA, sizeof accA, &alen, 1, 0, 64, &st) == 0);
    twolame_close(&o);
    TASK_CHECK(alen == rlen);
    TASK_CHECK(bytes_equal(accA, alen, refbuf, rlen) == 0);

    /* Setter validation and pre-init gating. */
    q = twolame_init();
    TASK_CHECK(q != NULL);
    TASK_CHECK(twolame_set_streaming(q, 2) == -1);
    TASK_CHECK(twolame_set_streaming(q, -1) == -1);
    TASK_CHECK(twolame_set_streaming(q, 1) == 0);
    TASK_CHECK(twolame_set_streaming(q, 0) == 0);
    TASK_CHECK(twolame_set_num_channels(q, 2) == 0);
    TASK_CHECK(twolame_set_in_samplerate(q, 44100) == 0);
    TASK_CHECK(twolame_set_out_samplerate(q, 44100) == 0);
    TASK_CHECK(twolame_set_bitrate(q, 192) == 0);
    TASK_CHECK(twolame_set_verbosity(q, 0) == 0);
    TASK_CHECK(twolame_init_params(q) == 0);
    TASK_CHECK(twolame_set_streaming(q, 1) == -1);

    /* Disabled mode: chunked legacy entry + flush equals one-shot ref. */
    {
        size_t off = 0;
        unsigned char *p = accC;
        while (off < N) {
            int chunk = (int) (N - off < 37 ? N - off : 37);
            n = twolame_encode_buffer_interleaved(q, g_lr + 2 * off, chunk, p,
                                                 (int) (sizeof accC - clen));
            TASK_CHECK(n >= 0);
            p += n;
            clen += (size_t) n;
            off += (size_t) chunk;
        }
        f = twolame_encode_flush(q, p, (int) (sizeof accC - clen));
        TASK_CHECK(f > 0);
        clen += (size_t) f;
    }
    twolame_close(&q);
    TASK_CHECK(clen == rlen);
    TASK_CHECK(bytes_equal(accC, clen, refbuf, rlen) == 0);

    /* Streaming init rejects the unsupported extensions. */
    {
        cfg_t bad = c;
        twolame_options *b;
        bad.anc = 0;
        b = build_encoder(&bad, 1);   /* baseline valid */
        TASK_CHECK(b != NULL);
        twolame_close(&b);

        bad = c;
        {
            twolame_options *x = twolame_init();
            TASK_CHECK(x != NULL);
            TASK_CHECK(twolame_set_streaming(x, 1) == 0);
            TASK_CHECK(twolame_set_num_channels(x, 2) == 0);
            TASK_CHECK(twolame_set_in_samplerate(x, 44100) == 0);
            TASK_CHECK(twolame_set_out_samplerate(x, 44100) == 0);
            TASK_CHECK(twolame_set_bitrate(x, 192) == 0);
            TASK_CHECK(twolame_set_verbosity(x, 0) == 0);
            TASK_CHECK(twolame_set_DAB(x, 1) == 0);
            TASK_CHECK(twolame_init_params(x) != 0);
            twolame_close(&x);
        }
        {
            twolame_options *x = twolame_init();
            TASK_CHECK(x != NULL);
            TASK_CHECK(twolame_set_streaming(x, 1) == 0);
            TASK_CHECK(twolame_set_num_channels(x, 2) == 0);
            TASK_CHECK(twolame_set_in_samplerate(x, 44100) == 0);
            TASK_CHECK(twolame_set_out_samplerate(x, 44100) == 0);
            TASK_CHECK(twolame_set_bitrate(x, 192) == 0);
            TASK_CHECK(twolame_set_verbosity(x, 0) == 0);
            TASK_CHECK(twolame_set_energy_levels(x, 1) == 0);
            TASK_CHECK(twolame_init_params(x) != 0);
            twolame_close(&x);
        }
        {
            twolame_options *x = twolame_init();
            TASK_CHECK(x != NULL);
            TASK_CHECK(twolame_set_streaming(x, 1) == 0);
            TASK_CHECK(twolame_set_num_channels(x, 2) == 0);
            TASK_CHECK(twolame_set_in_samplerate(x, 44100) == 0);
            TASK_CHECK(twolame_set_out_samplerate(x, 44100) == 0);
            TASK_CHECK(twolame_set_bitrate(x, 224) == 0);
            TASK_CHECK(twolame_set_freeformat(x, 1) == 0);
            TASK_CHECK(twolame_set_verbosity(x, 0) == 0);
            TASK_CHECK(twolame_init_params(x) != 0);
            twolame_close(&x);
        }
    }
    printf("CASEINFO Flow/legacy_isolation legacy_chunk=%zu ref=%zu\n", clen, rlen);
    return 0;
}

/* L6: observation proof - with 3-byte output space a single frame is
 * prepared exactly once and the core never retains more than the
 * partial byte (<=7 bits) between calls. */
static int case_flow_no_frame_cache_observation(void)
{
    cfg_t c = { 44100, 2, 1, TWOLAME_STEREO, 192, 0, 5.0f, 1, 0, 0 };
    size_t N = TWOLAME_SAMPLES_PER_FRAME;
    size_t rlen = 0, olen = 0, u = 0, w = 0;
    unsigned char db[8];
    twolame_options *o;
    int iter = 0, samp_stalls = 0;
    size_t max_resident = 0;

    gen_lr(g_lr, N, 1010);
    TASK_CHECK(reference_encode(&c, g_lr, N, refbuf, sizeof refbuf, &rlen) == 0);
    o = build_encoder(&c, 1);
    TASK_CHECK(o != NULL);

    TASK_CHECK(twolame_encode_stream(o, g_lr, N, &u, db, 3, &w, 1) == 1);
    TASK_CHECK(u == N);
    TASK_CHECK(w == 3);
    TASK_CHECK(olen + w <= sizeof accA);
    memcpy(accA + olen, db, w);
    olen += w;
    TASK_CHECK(twolame_stream_prepare_count(o) == 1);

    for (;;) {
        int rc = twolame_encode_stream(o, NULL, 0, &u, db, 3, &w, 1);
        TASK_CHECK(rc == 1 || rc == 2);
        TASK_CHECK(w <= 3);
        memcpy(accA + olen, db, w);
        olen += w;
        if (twolame_stream_resident_bytes(o) > max_resident)
            max_resident = twolame_stream_resident_bytes(o);
        if (twolame_stream_current_stage(o) == TWOLAME_FW_SAMPLES)
            samp_stalls++;
        /* Backpressure must not re-run frame preparation. */
        TASK_CHECK(twolame_stream_prepare_count(o) == 1);
        if (rc == 2)
            break;
        if (++iter > 100000) {
            TASK_CHECK(0);
            break;
        }
    }
    twolame_close(&o);
    TASK_CHECK(olen == rlen);
    TASK_CHECK(bytes_equal(accA, olen, refbuf, rlen) == 0);
    TASK_CHECK(max_resident <= 1);
    TASK_CHECK(samp_stalls > 0);
    printf("CASEINFO Flow/no_cache bytes=%zu drain_calls=%d sample_stage_observations=%d max_resident=%zu prep=1\n",
           olen, iter + 1, samp_stalls, max_resident);
    return 0;
}

/* ================================================================== */
/* Group: Compatibility                                                */
/* ================================================================== */

static int case_compat_mpeg1_stereo_crc(void)
{
    cfg_t c = { 44100, 2, 1, TWOLAME_STEREO, 192, 0, 5.0f, 1, 0, 0 };
    size_t N = 1152 * 12 + 777, rl = 0, al = 0;
    st_t st;
    frame_info fi;
    int rc;
    gen_lr(g_lr, N, 1111);
    memset(&fi, 0, sizeof fi);
    rc = compat_run(&c, g_lr, N, &rl, &al, &st, &fi);
    TASK_CHECK(rc == 0);
    TASK_CHECK(al == rl);
    TASK_CHECK(st.prep_end == expected_frames(N));
    TASK_CHECK(fi.crc_frames == (int) expected_frames(N));
    TASK_CHECK(fi.crc_bad == 0);
    printf("CASEINFO Compat/mpeg1_stereo_crc bytes=%zu calls=%d prep=%u crc=%d\n", al, st.calls,
           st.prep_end, fi.crc_frames);
    return 0;
}

static int case_compat_mpeg1_mono(void)
{
    cfg_t c = { 44100, 1, 1, TWOLAME_MONO, 96, 0, 5.0f, 0, 0, 0 };
    size_t N = 1152 * 9 + 123, rl = 0, al = 0;
    st_t st;
    frame_info fi;
    int rc;
    gen_mono(g_mono, N, 2222);
    memset(&fi, 0, sizeof fi);
    rc = compat_run(&c, g_mono, N, &rl, &al, &st, &fi);
    TASK_CHECK(rc == 0);
    TASK_CHECK(al == rl);
    TASK_CHECK(st.prep_end == expected_frames(N));
    TASK_CHECK(st.used_sum == N);
    printf("CASEINFO Compat/mpeg1_mono bytes=%zu calls=%d prep=%u\n", al, st.calls, st.prep_end);
    return 0;
}

static int case_compat_joint_stereo(void)
{
    cfg_t c = { 44100, 2, 1, TWOLAME_JOINT_STEREO, 128, 0, 5.0f, 1, 0, 0 };
    size_t N = 1152 * 10 + 444, rl = 0, al = 0;
    st_t st;
    frame_info fi;
    int rc;
    gen_lr(g_lr, N, 3333);
    memset(&fi, 0, sizeof fi);
    rc = compat_run(&c, g_lr, N, &rl, &al, &st, &fi);
    TASK_CHECK(rc == 0);
    TASK_CHECK(al == rl);
    TASK_CHECK(st.prep_end == expected_frames(N));
    TASK_CHECK(fi.crc_bad == 0);
    printf("CASEINFO Compat/joint_stereo bytes=%zu calls=%d prep=%u crc=%d\n", al, st.calls,
           st.prep_end, fi.crc_frames);
    return 0;
}

static int case_compat_mpeg2_22050_stereo(void)
{
    cfg_t c = { 22050, 2, 0, TWOLAME_STEREO, 64, 0, 5.0f, 1, 0, 0 };
    size_t N = 1152 * 8 + 200, rl = 0, al = 0;
    st_t st;
    frame_info fi;
    int rc;
    gen_lr(g_lr, N, 4444);
    memset(&fi, 0, sizeof fi);
    rc = compat_run(&c, g_lr, N, &rl, &al, &st, &fi);
    TASK_CHECK(rc == 0);
    TASK_CHECK(al == rl);
    TASK_CHECK(st.prep_end == expected_frames(N));
    TASK_CHECK(fi.crc_frames == (int) expected_frames(N));
    TASK_CHECK(fi.crc_bad == 0);
    printf("CASEINFO Compat/mpeg2_22050 bytes=%zu calls=%d prep=%u crc=%d\n", al, st.calls,
           st.prep_end, fi.crc_frames);
    return 0;
}

static int case_compat_mpeg2_24000_mono(void)
{
    cfg_t c = { 24000, 1, 0, TWOLAME_MONO, 48, 0, 5.0f, 0, 0, 0 };
    size_t N = 1152 * 6 + 55, rl = 0, al = 0;
    st_t st;
    frame_info fi;
    int rc;
    gen_mono(g_mono, N, 5555);
    memset(&fi, 0, sizeof fi);
    rc = compat_run(&c, g_mono, N, &rl, &al, &st, &fi);
    TASK_CHECK(rc == 0);
    TASK_CHECK(al == rl);
    TASK_CHECK(st.prep_end == expected_frames(N));
    printf("CASEINFO Compat/mpeg2_24000_mono bytes=%zu calls=%d prep=%u\n", al, st.calls, st.prep_end);
    return 0;
}

static int case_compat_vbr(void)
{
    cfg_t c = { 44100, 2, 1, TWOLAME_STEREO, 0, 1, 5.0f, 1, 0, 0 };
    size_t N = 1152 * 11 + 333, rl = 0, al = 0;
    st_t st;
    frame_info fi;
    int rc;
    gen_lr(g_lr, N, 6666);
    memset(&fi, 0, sizeof fi);
    rc = compat_run(&c, g_lr, N, &rl, &al, &st, &fi);
    TASK_CHECK(rc == 0);
    TASK_CHECK(al == rl);
    TASK_CHECK(st.prep_end == expected_frames(N));
    TASK_CHECK(fi.crc_bad == 0);
    printf("CASEINFO Compat/vbr bytes=%zu calls=%d prep=%u crc=%d\n", al, st.calls, st.prep_end,
           fi.crc_frames);
    return 0;
}

static int case_compat_ancillary(void)
{
    cfg_t c = { 44100, 2, 1, TWOLAME_STEREO, 192, 0, 5.0f, 1, 0, 32 };
    size_t N = 1152 * 7 + 99, rl = 0, al = 0;
    st_t st;
    frame_info fi;
    int rc;
    gen_lr(g_lr, N, 7777);
    memset(&fi, 0, sizeof fi);
    rc = compat_run(&c, g_lr, N, &rl, &al, &st, &fi);
    TASK_CHECK(rc == 0);
    TASK_CHECK(al == rl);
    TASK_CHECK(st.prep_end == expected_frames(N));
    TASK_CHECK(fi.crc_bad == 0);
    printf("CASEINFO Compat/ancillary32 bytes=%zu calls=%d prep=%u\n", al, st.calls, st.prep_end);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Case registry consumed by task_support/driver.c                     */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    { "Fields", "crc_independent_and_field_pause", case_fields_crc_and_field_pause },
    { "Fields", "chunk_schedules_byte_and_alt", case_fields_chunk_schedules },
    { "Fields", "padding_44100_two_lengths", case_fields_padding_two_lengths },

    { "Flow", "capacity_zero_and_illegal", case_flow_cap0_and_illegal },
    { "Flow", "tail_repeat_drain_and_empty", case_flow_tail_repeat_empty },
    { "Flow", "illegal_then_continue", case_flow_illegal_then_continue },
    { "Flow", "two_instances_interleaved", case_flow_two_instances_interleave },
    { "Flow", "legacy_isolation_and_rejects", case_flow_legacy_isolation },
    { "Flow", "no_repeated_prepare_no_frame_cache", case_flow_no_frame_cache_observation },

    { "Compatibility", "mpeg1_stereo_crc_192", case_compat_mpeg1_stereo_crc },
    { "Compatibility", "mpeg1_mono_96", case_compat_mpeg1_mono },
    { "Compatibility", "joint_stereo_128_crc", case_compat_joint_stereo },
    { "Compatibility", "mpeg2_22050_stereo_64", case_compat_mpeg2_22050_stereo },
    { "Compatibility", "mpeg2_24000_mono_48", case_compat_mpeg2_24000_mono },
    { "Compatibility", "vbr_level5_crc", case_compat_vbr },
    { "Compatibility", "ancillary_reserve_32", case_compat_ancillary }
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
