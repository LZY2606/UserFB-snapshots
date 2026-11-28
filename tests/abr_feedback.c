/*
 * tests/abr_feedback.c
 *
 * Tests for the ABR closed-loop feedback extension of LAME:
 *   lame_set_abr_feedback(), lame_set_abr_target(),
 *   lame_get_abr_feedback_stats().
 *
 * The output MP3 streams are parsed by a small, self-contained MP3 frame
 * parser in this file and cross-checked with the bundled hip decoder;
 * nothing here merely reads back encoder settings.
 *
 * Copyright (c) 2026 LAME project
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Library General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Library General Public License for more details.
 *
 * You should have received a copy of the GNU Library General Public
 * License along with this library; if not, write to the
 * Free Software Foundation, Inc., 59 Temple Place - Suite 330,
 * Boston, MA 02111-1307, USA.
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lame.h"
#include "../task_support/check.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/*----------------------------- MP3 parsing -----------------------------*/

static const int mpeg1_bitrate[16] = {
    0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0
};
static const int mpeg1_samplerate[4] = { 44100, 48000, 32000, 0 };

struct mp3frame {
    int offset;
    int length;         /* physical on-wire size in bytes               */
    int bitrate_index;
    int bitrate_kbps;
    int padding;
    int crc;            /* error protection bit set                     */
    int main_data_begin;
    int is_info_frame;  /* Xing / LAME info frame, not real audio       */
};

struct mp3stream {
    struct mp3frame *frames;
    int count;
    int id3v2_bytes;
    int id3v1_bytes;
};

static int
has_info_tag(const unsigned char *buf, int len)
{
    int i, limit = len - 4;
    if (limit > 80)
        limit = 80;
    for (i = 0; i <= limit; ++i) {
        if ((buf[i] == 'X' && buf[i + 1] == 'i' &&
             buf[i + 2] == 'n' && buf[i + 3] == 'g') ||
            (buf[i] == 'I' && buf[i + 1] == 'n' &&
             buf[i + 2] == 'f' && buf[i + 3] == 'o'))
            return 1;
    }
    return 0;
}

/* returns 0 on success, -1 on a malformed stream */
static int
parse_mp3(const unsigned char *data, int size, struct mp3stream *out)
{
    int p = 0, cap = 64, count = 0;
    int id3v2 = 0, id3v1 = 0;
    struct mp3frame *frames;

    memset(out, 0, sizeof(*out));
    frames = (struct mp3frame *) malloc((size_t) cap * sizeof(*frames));
    if (!frames)
        return -1;

    /* optional ID3v2 header: "ID3" marker, then version/revision bytes */
    if (size > 10 && data[0] == 'I' && data[1] == 'D' && data[2] == '3') {
        id3v2 = 10 +
            (((data[6] & 0x7f) << 21) | ((data[7] & 0x7f) << 14) |
             ((data[8] & 0x7f) << 7) | (data[9] & 0x7f));
        if (id3v2 > size)
            goto fail;
        p = id3v2;
    }

    /* optional ID3v1 trailer */
    if (size >= 128 && data[size - 128] == 'T' &&
        data[size - 127] == 'A' && data[size - 126] == 'G') {
        id3v1 = 128;
        size -= 128;
    }

    while (p < size) {
        int version, layer, prot, ix, six, pad, flen, off, mdb;
        if (size - p < 4)
            goto fail;
        if (data[p] != 0xff || (data[p + 1] & 0xe0) != 0xe0)
            goto fail;
        version = (data[p + 1] >> 3) & 3;   /* 3 = MPEG1 */
        layer = (data[p + 1] >> 1) & 3;     /* 1 = layer III */
        prot = data[p + 1] & 1;             /* 1 = no CRC */
        ix = data[p + 2] >> 4;
        six = (data[p + 2] >> 2) & 3;
        pad = (data[p + 2] >> 1) & 1;
        if (version != 3 || layer != 1 || ix < 1 || ix > 14 || six > 2)
            goto fail;
        flen = 144000 * mpeg1_bitrate[ix] / mpeg1_samplerate[six] + pad;
        if (flen < 36 || p + flen > size)
            goto fail;
        off = p + 4 + (prot ? 0 : 2);
        mdb = (data[off] << 1) | (data[off + 1] >> 7);

        if (count == cap) {
            struct mp3frame *grown;
            cap *= 2;
            grown = (struct mp3frame *)
                realloc(frames, (size_t) cap * sizeof(*frames));
            if (!grown)
                goto fail;
            frames = grown;
        }
        frames[count].offset = p;
        frames[count].length = flen;
        frames[count].bitrate_index = ix;
        frames[count].bitrate_kbps = mpeg1_bitrate[ix];
        frames[count].padding = pad;
        frames[count].crc = !prot;
        frames[count].main_data_begin = mdb;
        frames[count].is_info_frame = has_info_tag(data + p, flen);
        ++count;
        p += flen;
    }

    out->frames = frames;
    out->count = count;
    out->id3v2_bytes = id3v2;
    out->id3v1_bytes = id3v1;
    return 0;

fail:
    free(frames);
    return -1;
}

static void
free_mp3(struct mp3stream *s)
{
    free(s->frames);
    s->frames = 0;
}

/* sum of physical audio frame sizes, excluding Xing/info frames */
static int
audio_bytes(const struct mp3stream *s)
{
    int i, n = 0;
    for (i = 0; i < s->count; ++i)
        if (!s->frames[i].is_info_frame)
            n += s->frames[i].length;
    return n;
}

static int
audio_frame_count(const struct mp3stream *s)
{
    int i, n = 0;
    for (i = 0; i < s->count; ++i)
        if (!s->frames[i].is_info_frame)
            ++n;
    return n;
}

/* average kbps of audio frames [first, first+num), parsed independently */
static double
segment_kbps(const struct mp3stream *s, int first, int num, int samplerate)
{
    int i, bytes = 0, seen = 0;
    for (i = 0; i < s->count && seen < first + num; ++i) {
        if (s->frames[i].is_info_frame)
            continue;
        if (seen >= first)
            bytes += s->frames[i].length;
        ++seen;
    }
    return (double) bytes * 8.0 * samplerate / ((double) num * 1152.0 * 1000.0);
}

static int
segment_distinct_rates(const struct mp3stream *s, int first, int num)
{
    int seen[16] = { 0 };
    int i, n = 0, audio = 0;
    for (i = 0; i < s->count && audio < first + num; ++i) {
        if (s->frames[i].is_info_frame)
            continue;
        if (audio >= first) {
            int ix = s->frames[i].bitrate_index;
            if (!seen[ix]) {
                seen[ix] = 1;
                ++n;
            }
        }
        ++audio;
    }
    return n;
}

/*------------------------------ hip decode -----------------------------*/

struct decode_result {
    int samples;
    int nonzero;
    int errors;
};

static struct decode_result
decode_all(const unsigned char *data, int size)
{
    hip_t hip = hip_decode_init();
    short left[1152], right[1152];
    struct decode_result res = { 0, 0, 0 };
    int p, k, got;

    if (!hip) {
        res.errors = 1;
        return res;
    }
    for (p = 0; p < size; p += 137) {
        int len = size - p;
        if (len > 137)
            len = 137;
        got = hip_decode1(hip, (unsigned char *) data + p, (size_t) len,
                          left, right);
        if (got < 0) {
            res.errors++;
            continue;
        }
        res.samples += got;
        for (k = 0; k < got; ++k)
            if (left[k] != 0 || right[k] != 0)
                res.nonzero = 1;
    }
    for (k = 0; k < 500; ++k) {
        got = hip_decode1(hip, 0, 0, left, right);
        if (got < 0) {
            res.errors++;
            break;
        }
        if (!got)
            break;
        res.samples += got;
        for (p = 0; p < got; ++p)
            if (left[p] != 0 || right[p] != 0)
                res.nonzero = 1;
    }
    hip_decode_exit(hip);
    return res;
}

/*----------------------------- PCM generation --------------------------*/

struct rng {
    uint32_t state;
};

static void
rng_seed(struct rng *r, uint32_t seed)
{
    r->state = seed;
}

/* wideband noise, independent per channel, fixed seed */
static short
rng_noise(struct rng *r)
{
    r->state = r->state * 1664525u + 1013904223u;
    return (short) ((int) (r->state >> 17) - 32768);
}

enum pcm_kind { PCM_NOISE, PCM_TONE, PCM_TRANSIENT, PCM_SILENCE };

static void
make_pcm(short *pcm, int frames, int samplerate, enum pcm_kind kind,
         uint32_t seed_l, uint32_t seed_r, int sample_offset)
{
    struct rng rl, rr;
    int f, j;
    rng_seed(&rl, seed_l);
    rng_seed(&rr, seed_r);
    for (f = 0; f < frames; ++f) {
        for (j = 0; j < 1152; ++j) {
            int idx = (f * 1152 + j) * 2;
            int pos = sample_offset + f * 1152 + j;
            short l = 0, r = 0;
            switch (kind) {
            case PCM_NOISE:
                l = rng_noise(&rl);
                r = rng_noise(&rr);
                break;
            case PCM_TONE: {
                double s = 12000.0 *
                    sin((double) pos * 2.0 * M_PI * 997.0 / samplerate);
                l = r = (short) s;
                break;
            }
            case PCM_TRANSIENT: {
                /* a fresh onset every frame: dense, wideband energy with
                   strong time localization */
                int phase = pos % 1152;
                double env = exp(-phase / 90.0);
                l = (short) (22000.0 * env *
                             sin((double) pos * 2.0 * M_PI *
                                 3137.0 / samplerate));
                r = (short) (22000.0 * env *
                             sin((double) pos * 2.0 * M_PI *
                                 4703.0 / samplerate));
                break;
            }
            case PCM_SILENCE:
                l = r = 0;
                break;
            }
            pcm[idx] = l;
            pcm[idx + 1] = r;
        }
    }
}

/*------------------------------ encoder helpers ------------------------*/

struct encoded {
    unsigned char *data;
    int size;
    int cap;
};

static int
encoded_init(struct encoded *e, int cap)
{
    e->data = (unsigned char *) malloc((size_t) cap);
    e->size = 0;
    e->cap = e->data ? cap : 0;
    return e->data ? 0 : -1;
}

static int
encoded_push(struct encoded *e, lame_t g, const short *pcm, int nsamples)
{
    int n = lame_encode_buffer_interleaved(g, (short *) pcm, nsamples,
                                           e->data + e->size,
                                           e->cap - e->size);
    if (n < 0)
        return -1;
    e->size += n;
    return 0;
}

static int
encoded_flush(struct encoded *e, lame_t g)
{
    int n = lame_encode_flush(g, e->data + e->size, e->cap - e->size);
    if (n < 0)
        return -1;
    e->size += n;
    return 0;
}

static lame_t
abr_encoder(int samplerate, int target, int feedback, int crc, int write_tag,
            int quality){
    lame_t g = lame_init();
    if (!g)
        return 0;
    lame_set_in_samplerate(g, samplerate);
    lame_set_out_samplerate(g, samplerate);
    lame_set_num_channels(g, 2);
    lame_set_VBR(g, vbr_abr);
    lame_set_VBR_mean_bitrate_kbps(g, target);
    lame_set_error_protection(g, crc);
    lame_set_bWriteVbrTag(g, write_tag);
    lame_set_quality(g, quality);
    if (feedback && lame_set_abr_feedback(g, 1) != 0) {
        lame_close(g);
        return 0;
    }
    if (lame_init_params(g) < 0) {
        lame_close(g);
        return 0;
    }
    return g;
}

/* feed the same PCM in irregular small chunks instead of whole frames */
static const int chunk_sizes[] = { 37, 101, 256, 7, 512, 333, 19, 640 };

static int
encode_chunked(struct encoded *e, lame_t g, const short *pcm,
               int total_samples_per_ch)
{
    int pos = 0, ci = 0;
    while (pos < total_samples_per_ch) {
        int take = chunk_sizes[ci++ % (int) (sizeof(chunk_sizes) /
                                             sizeof(chunk_sizes[0]))];
        if (take > total_samples_per_ch - pos)
            take = total_samples_per_ch - pos;
        if (encoded_push(e, g, pcm + pos * 2, take) != 0)
            return -1;
        pos += take;
    }
    return encoded_flush(e, g);
}

/*
 * In memory encoding LAME writes a zeroed Xing/info placeholder frame and
 * hands the finished tag out separately; mirror what the file frontend
 * does by overwriting the placeholder with the finalized LAME tag.
 * Returns the number of tag bytes, 0 if no tag was requested.
 */
static size_t
finalize_lametag(lame_t g, struct encoded *e)
{
    size_t need = lame_get_lametag_frame(g, 0, 0);
    struct mp3stream pre;
    unsigned char *tag;
    size_t got;
    if (need == 0)
        return 0;
    tag = (unsigned char *) malloc(need);
    TASK_CHECK(tag != 0);
    got = lame_get_lametag_frame(g, tag, need);
    TASK_CHECK(got == need);
    /* before finalization the placeholder is still a zero frame, so it
       parses as the first ordinary frame of exactly the tag size */
    TASK_CHECK(parse_mp3(e->data, e->size, &pre) == 0);
    TASK_CHECK(pre.count > 0);
    TASK_CHECK(pre.frames[0].length == (int) need);
    memcpy(e->data + pre.frames[0].offset, tag, need);
    free_mp3(&pre);
    free(tag);
    return need;
}

/*================================ LEDGER ===============================*/

static int
case_ledger_basic(void)
{
    const int frames = 120, sr = 48000, target = 96;
    lame_t g = abr_encoder(sr, target, 1, 0, 0, 2);
    short *pcm = (short *) malloc((size_t) frames * 2304 * sizeof(short));
    struct encoded e;
    struct mp3stream s;
    lame_abr_feedback_stats st;
    uint64_t expect_bits, expect_budget, signed_error;
    int f, i, mdb_seen = 0;

    TASK_CHECK(g != 0 && pcm != 0);
    TASK_CHECK(encoded_init(&e, frames * 2048 + 65536) == 0);
    make_pcm(pcm, frames, sr, PCM_NOISE, 0x12345678u, 0x9abcdef0u, 0);
    for (f = 0; f < frames; ++f)
        TASK_CHECK(encoded_push(&e, g, pcm + f * 2304, 1152) == 0);
    TASK_CHECK(encoded_flush(&e, g) == 0);

    TASK_CHECK(parse_mp3(e.data, e.size, &s) == 0);
    TASK_CHECK(audio_frame_count(&s) > 0);
    TASK_CHECK(lame_get_abr_feedback_stats(g, &st) == 0);

    TASK_CHECK(st.target_kbps == target);
    TASK_CHECK((int) st.frames == audio_frame_count(&s));

    expect_bits = (uint64_t) audio_bytes(&s) * 8u;
    TASK_CHECK(st.encoded_bits == expect_bits);

    expect_budget = (uint64_t) target * 1000u * 1152u * st.frames;
    TASK_CHECK(st.budget_bit_samples == expect_budget);

    /* signed error: encoded_bits*output_sr - budget_bit_samples,
       recomputed here from the independently parsed frame sizes */
    signed_error = expect_bits * (uint64_t) sr - expect_budget;
    TASK_CHECK(signed_error ==
               st.encoded_bits * (uint64_t) sr - st.budget_bit_samples);

    for (i = 0; i < s.count; ++i)
        if (!s.frames[i].is_info_frame && s.frames[i].main_data_begin > 0)
            mdb_seen = 1;
    /* wideband noise at 96kbps must exercise the bit reservoir */
    TASK_CHECK(mdb_seen);

    free_mp3(&s);
    free(e.data);
    free(pcm);
    lame_close(g);
    return 0;
}

static int
case_ledger_tags_excluded(void)
{
    const int frames = 60, sr = 44100, target = 128;
    lame_t g = lame_init();
    short *pcm = (short *) malloc((size_t) frames * 2304 * sizeof(short));
    struct encoded e;
    struct mp3stream s;
    lame_abr_feedback_stats st;
    int f, i, info_frames = 0;

    TASK_CHECK(g != 0 && pcm != 0);
    lame_set_in_samplerate(g, sr);
    lame_set_out_samplerate(g, sr);
    lame_set_num_channels(g, 2);
    lame_set_VBR(g, vbr_abr);
    lame_set_VBR_mean_bitrate_kbps(g, target);
    lame_set_bWriteVbrTag(g, 1);
    lame_set_quality(g, 2);
    TASK_CHECK(lame_set_abr_feedback(g, 1) == 0);
    /* the ID3v2 tag has to be configured before lame_init_params() */
    id3tag_init(g);
    id3tag_add_v2(g);
    id3tag_set_title(g, "abr feedback ledger");
    TASK_CHECK(lame_init_params(g) == 0);

    TASK_CHECK(encoded_init(&e, frames * 2048 + 65536) == 0);
    make_pcm(pcm, frames, sr, PCM_TONE, 1, 2, 0);
    for (f = 0; f < frames; ++f)
        TASK_CHECK(encoded_push(&e, g, pcm + f * 2304, 1152) == 0);
    TASK_CHECK(encoded_flush(&e, g) == 0);
    TASK_CHECK(finalize_lametag(g, &e) > 0);

    TASK_CHECK(parse_mp3(e.data, e.size, &s) == 0);
    TASK_CHECK(s.id3v2_bytes > 0);           /* ID3v2 really present */
    TASK_CHECK(s.id3v1_bytes == 128);        /* ID3v1 trailer present too */
    for (i = 0; i < s.count; ++i)
        if (s.frames[i].is_info_frame)
            ++info_frames;
    TASK_CHECK(info_frames == 1);            /* exactly one Xing/info frame */

    TASK_CHECK(lame_get_abr_feedback_stats(g, &st) == 0);
    TASK_CHECK(st.encoded_bits == (uint64_t) audio_bytes(&s) * 8u);
    TASK_CHECK((int) st.frames == audio_frame_count(&s));
    /* tags and the info frame are not part of the ledger */
    TASK_CHECK(e.size > (int) (st.encoded_bits / 8u) + s.id3v2_bytes);

    free_mp3(&s);
    free(e.data);
    free(pcm);
    lame_close(g);
    return 0;
}

static int
case_ledger_no_frame_no_settlement(void)
{
    const int sr = 48000;
    lame_t g = abr_encoder(sr, 96, 1, 0, 0, 2);
    short pcm[2304];
    unsigned char buf[65536];
    lame_abr_feedback_stats st0, st1, st2, st3;
    int n, m;

    TASK_CHECK(g != 0);
    TASK_CHECK(lame_get_abr_feedback_stats(g, &st0) == 0);
    TASK_CHECK(st0.frames == 0 && st0.encoded_bits == 0 &&
               st0.budget_bit_samples == 0);

    make_pcm(pcm, 1, sr, PCM_TONE, 7, 8, 0);
    /* fewer samples than one frame: nothing may be encoded or booked */
    n = lame_encode_buffer_interleaved(g, pcm, 100, buf, (int) sizeof(buf));
    TASK_CHECK(n == 0);
    TASK_CHECK(lame_get_abr_feedback_stats(g, &st1) == 0);
    TASK_CHECK(st1.frames == 0 && st1.encoded_bits == 0);

    TASK_CHECK(lame_encode_flush(g, buf, (int) sizeof(buf)) >= 0);
    TASK_CHECK(lame_get_abr_feedback_stats(g, &st2) == 0);
    TASK_CHECK(st2.frames > 0);

    /* a second flush must neither emit nor settle anything again */
    m = lame_encode_flush(g, buf, (int) sizeof(buf));
    TASK_CHECK(m == 0);
    TASK_CHECK(lame_get_abr_feedback_stats(g, &st3) == 0);
    TASK_CHECK(st3.frames == st2.frames);
    TASK_CHECK(st3.encoded_bits == st2.encoded_bits);
    TASK_CHECK(st3.budget_bit_samples == st2.budget_bit_samples);

    lame_close(g);
    return 0;
}

static int
case_ledger_chunk_equivalence(void)
{
    const int frames = 90, sr = 48000, target = 112;
    short *pcm = (short *) malloc((size_t) frames * 2304 * sizeof(short));
    lame_t g1 = abr_encoder(sr, target, 1, 0, 0, 2);
    lame_t g2 = abr_encoder(sr, target, 1, 0, 0, 2);
    struct encoded e1, e2;
    lame_abr_feedback_stats s1, s2;
    int f;

    TASK_CHECK(pcm != 0 && g1 != 0 && g2 != 0);
    TASK_CHECK(encoded_init(&e1, frames * 2048 + 65536) == 0);
    TASK_CHECK(encoded_init(&e2, frames * 2048 + 65536) == 0);
    make_pcm(pcm, frames, sr, PCM_NOISE, 0x11111111u, 0x22222222u, 0);

    /* identical target move at the identical input sample position */
    TASK_CHECK(lame_set_abr_target(g1, 160) == 0);
    TASK_CHECK(lame_set_abr_target(g2, 160) == 0);

    for (f = 0; f < frames; ++f)
        TASK_CHECK(encoded_push(&e1, g1, pcm + f * 2304, 1152) == 0);
    TASK_CHECK(encoded_flush(&e1, g1) == 0);
    TASK_CHECK(encode_chunked(&e2, g2, pcm, frames * 1152) == 0);

    TASK_CHECK(e1.size == e2.size);
    TASK_CHECK(memcmp(e1.data, e2.data, (size_t) e1.size) == 0);

    TASK_CHECK(lame_get_abr_feedback_stats(g1, &s1) == 0);
    TASK_CHECK(lame_get_abr_feedback_stats(g2, &s2) == 0);
    TASK_CHECK(s1.frames == s2.frames);
    TASK_CHECK(s1.encoded_bits == s2.encoded_bits);
    TASK_CHECK(s1.budget_bit_samples == s2.budget_bit_samples);
    TASK_CHECK(s1.target_kbps == s2.target_kbps);

    free(e1.data);
    free(e2.data);
    free(pcm);
    lame_close(g1);
    lame_close(g2);
    return 0;
}

static int
case_ledger_reservoir_not_double_booked(void)
{
    const int frames = 80, sr = 44100;
    lame_t g = abr_encoder(sr, 96, 1, 0, 0, 2);
    short *pcm = (short *) malloc((size_t) frames * 2304 * sizeof(short));
    struct encoded e;
    struct mp3stream s;
    lame_abr_feedback_stats st;
    uint64_t parsed_bits = 0;
    int f, i;

    TASK_CHECK(g != 0 && pcm != 0);
    TASK_CHECK(encoded_init(&e, frames * 2048 + 65536) == 0);
    make_pcm(pcm, frames, sr, PCM_NOISE, 0x55555555u, 0xaaaaaaaau, 0);
    for (f = 0; f < frames; ++f)
        TASK_CHECK(encoded_push(&e, g, pcm + f * 2304, 1152) == 0);
    TASK_CHECK(encoded_flush(&e, g) == 0);

    TASK_CHECK(parse_mp3(e.data, e.size, &s) == 0);
    for (i = 0; i < s.count; ++i)
        if (!s.frames[i].is_info_frame)
            parsed_bits += (uint64_t) s.frames[i].length * 8u;

    TASK_CHECK(lame_get_abr_feedback_stats(g, &st) == 0);
    /* every physical frame counted exactly once despite reservoir use */
    TASK_CHECK(parsed_bits == st.encoded_bits);
    TASK_CHECK((int) st.frames == audio_frame_count(&s));

    free_mp3(&s);
    free(e.data);
    free(pcm);
    lame_close(g);
    return 0;
}

/*================================ FEEDBACK =============================*/

static int
case_feedback_three_segments(void)
{
    const int sr = 48000, seg = 512, total = 3 * 512;
    const int targets[3] = { 96, 160, 80 };
    lame_t g = abr_encoder(sr, targets[0], 1, 0, 0, 2);
    short *pcm = (short *) malloc((size_t) total * 2304 * sizeof(short));
    struct encoded e;
    struct mp3stream st;
    lame_abr_feedback_stats stats;
    int seg_start, f, k;

    TASK_CHECK(g != 0 && pcm != 0);
    TASK_CHECK(encoded_init(&e, total * 2048 + 65536) == 0);
    make_pcm(pcm, total, sr, PCM_NOISE, 0x01020304u, 0x05060708u, 0);

    for (seg_start = 0; seg_start < total; seg_start += seg) {
        if (seg_start > 0)
            TASK_CHECK(lame_set_abr_target(g, targets[seg_start / seg]) == 0);
        for (f = seg_start; f < seg_start + seg; ++f)
            TASK_CHECK(encoded_push(&e, g, pcm + f * 2304, 1152) == 0);
    }
    TASK_CHECK(encoded_flush(&e, g) == 0);

    TASK_CHECK(parse_mp3(e.data, e.size, &st) == 0);
    TASK_CHECK(audio_frame_count(&st) >= total);

    for (k = 0; k < 3; ++k) {
        /* last 256 frames of each 512-frame segment */
        double kbps = segment_kbps(&st, k * seg + 256, 256, sr);
        int distinct = segment_distinct_rates(&st, k * seg + 256, 256);
        printf("SEG %d target=%d actual=%.3f distinct=%d\n",
               k, targets[k], kbps, distinct);
        TASK_CHECK(fabs(kbps - targets[k]) / targets[k] <= 0.05);
        TASK_CHECK(distinct >= 2);
    }

    TASK_CHECK(lame_get_abr_feedback_stats(g, &stats) == 0);
    TASK_CHECK(stats.target_kbps == 80);
    TASK_CHECK((int) stats.frames == audio_frame_count(&st));

    free_mp3(&st);
    free(e.data);
    free(pcm);
    lame_close(g);
    return 0;
}

static int
case_feedback_target_api(void)
{
    lame_t g;
    lame_abr_feedback_stats st;
    short pcm[2304];
    unsigned char buf[65536];
    unsigned char tail[7200];

    /* value validation before init */
    g = lame_init();
    TASK_CHECK(g != 0);
    lame_set_in_samplerate(g, 48000);
    lame_set_num_channels(g, 2);
    lame_set_VBR(g, vbr_abr);
    lame_set_VBR_mean_bitrate_kbps(g, 128);
    TASK_CHECK(lame_set_abr_feedback(g, 2) == -1);
    TASK_CHECK(lame_set_abr_feedback(g, -1) == -1);
    TASK_CHECK(lame_set_abr_feedback(g, 1) == 0);
    TASK_CHECK(lame_set_abr_feedback(g, 0) == 0);
    TASK_CHECK(lame_set_abr_feedback(g, 1) == 0);
    TASK_CHECK(lame_init_params(g) == 0);
    /* after init the switch is locked */
    TASK_CHECK(lame_set_abr_feedback(g, 0) == -1);
    TASK_CHECK(lame_get_abr_feedback_stats(g, &st) == 0);
    TASK_CHECK(st.target_kbps == 128);
    lame_close(g);

    /* feedback rejected for non-ABR modes at init time */
    g = lame_init();
    TASK_CHECK(g != 0);
    lame_set_in_samplerate(g, 48000);
    lame_set_num_channels(g, 2);
    lame_set_VBR(g, vbr_off);
    lame_set_brate(g, 128);
    TASK_CHECK(lame_set_abr_feedback(g, 1) == 0);
    TASK_CHECK(lame_init_params(g) < 0);
    lame_close(g);

    g = lame_init();
    TASK_CHECK(g != 0);
    lame_set_in_samplerate(g, 48000);
    lame_set_num_channels(g, 2);
    lame_set_VBR(g, vbr_mtrh);
    TASK_CHECK(lame_set_abr_feedback(g, 1) == 0);
    TASK_CHECK(lame_init_params(g) < 0);
    lame_close(g);

    /* disabled feedback: target and stats unavailable */
    g = abr_encoder(48000, 128, 0, 0, 0, 2);
    TASK_CHECK(g != 0);
    TASK_CHECK(lame_set_abr_target(g, 160) == -1);
    TASK_CHECK(lame_get_abr_feedback_stats(g, &st) == -1);
    TASK_CHECK(lame_get_abr_feedback_stats(g, 0) == -1);
    lame_close(g);

    /* range and lifetime rules */
    g = abr_encoder(48000, 128, 1, 0, 0, 2);
    TASK_CHECK(g != 0);
    TASK_CHECK(lame_get_abr_feedback_stats(g, &st) == 0);
    TASK_CHECK(lame_set_abr_target(g, 0) == -1);
    TASK_CHECK(lame_set_abr_target(g, -10) == -1);
    TASK_CHECK(lame_set_abr_target(g, 31) == -1);   /* below MPEG1 min 32 */
    TASK_CHECK(lame_set_abr_target(g, 321) == -1);  /* above MPEG1 max 320 */
    TASK_CHECK(lame_get_abr_feedback_stats(g, &st) == 0);
    TASK_CHECK(st.target_kbps == 128);              /* state unchanged */
    /* the initialized VBR min/max themselves are legal, and a rejected
       call in between must not affect them */
    TASK_CHECK(lame_set_abr_target(g, 32) == 0);
    TASK_CHECK(lame_get_abr_feedback_stats(g, &st) == 0);
    TASK_CHECK(st.target_kbps == 32);
    TASK_CHECK(lame_set_abr_target(g, 320) == 0);
    TASK_CHECK(lame_get_abr_feedback_stats(g, &st) == 0);
    TASK_CHECK(st.target_kbps == 320);
    TASK_CHECK(lame_set_abr_target(g, 128) == 0);

    /* several changes before the next frame: last one wins */
    TASK_CHECK(lame_set_abr_target(g, 80) == 0);
    TASK_CHECK(lame_set_abr_target(g, 160) == 0);
    make_pcm(pcm, 1, 48000, PCM_TONE, 3, 4, 0);
    TASK_CHECK(lame_encode_buffer_interleaved(g, pcm, 1152, buf,
                                              (int) sizeof(buf)) >= 0);
    TASK_CHECK(lame_get_abr_feedback_stats(g, &st) == 0);
    TASK_CHECK(st.target_kbps == 160);

    TASK_CHECK(lame_encode_flush(g, tail, (int) sizeof(tail)) >= 0);
    /* instance ended */
    TASK_CHECK(lame_set_abr_target(g, 96) == -1);
    TASK_CHECK(lame_get_abr_feedback_stats(g, &st) == 0);
    TASK_CHECK(st.target_kbps == 160);
    lame_close(g);

    TASK_CHECK(lame_get_abr_feedback_stats(0, &st) == -1);
    return 0;
}

static int
case_feedback_recovery_mixed(void)
{
    const int sr = 48000;
    const int tone_f = 128, silence_f = 64, active_f = 320;
    const int total = tone_f + silence_f + active_f;
    lame_t g = abr_encoder(sr, 128, 1, 0, 0, 2);
    short *pcm = (short *) malloc((size_t) total * 2304 * sizeof(short));
    struct encoded e;
    struct mp3stream s;
    struct decode_result dec;
    double silence_kbps, tail_kbps;
    int tail_distinct, f;

    TASK_CHECK(g != 0 && pcm != 0);
    TASK_CHECK(encoded_init(&e, total * 2048 + 65536) == 0);
    make_pcm(pcm, tone_f, sr, PCM_TONE, 10, 11, 0);
    make_pcm(pcm + tone_f * 2304, silence_f, sr, PCM_SILENCE, 0, 0,
             tone_f * 1152);
    make_pcm(pcm + (tone_f + silence_f) * 2304, active_f, sr,
             PCM_NOISE, 0x77777777u, 0x88888888u,
             (tone_f + silence_f) * 1152);
    /* interleave dense onsets into half of the active frames */
    {
        short tr[2304];
        int k;
        for (k = 0; k < active_f; k += 2) {
            int f = tone_f + silence_f + k;
            make_pcm(tr, 1, sr, PCM_TRANSIENT, 0x1357u, 0x2468u,
                     f * 1152);
            for (int j = 0; j < 2304; ++j)
                pcm[f * 2304 + j] =
                    (short) ((pcm[f * 2304 + j] >> 1) + (tr[j] >> 1));
        }
    }

    /* tone segment at the initial target */
    for (f = 0; f < tone_f; ++f)
        TASK_CHECK(encoded_push(&e, g, pcm + f * 2304, 1152) == 0);
    /* retarget across the silence gap */
    TASK_CHECK(lame_set_abr_target(g, 96) == 0);
    for (f = tone_f; f < tone_f + silence_f; ++f)
        TASK_CHECK(encoded_push(&e, g, pcm + f * 2304, 1152) == 0);
    /* active segment at the final target; the silence deficit is kept in
       the signed ledger and repaid here, without silence padding */
    TASK_CHECK(lame_set_abr_target(g, 140) == 0);
    for (f = tone_f + silence_f; f < total; ++f)
        TASK_CHECK(encoded_push(&e, g, pcm + f * 2304, 1152) == 0);
    TASK_CHECK(encoded_flush(&e, g) == 0);

    TASK_CHECK(parse_mp3(e.data, e.size, &s) == 0);
    TASK_CHECK(audio_frame_count(&s) >= total);

    /* silence must not be padded up toward its target */
    silence_kbps = segment_kbps(&s, tone_f, silence_f, sr);
    printf("MIXED silence target=96 actual=%.3f\n", silence_kbps);
    TASK_CHECK(silence_kbps < 64.0);

    /* after the silence deficit has been repaid, the long active noise
       segment converges back toward its target while keeping several
       rates.  This recovery check is not bound to the +-5% requirement
       which applies only to the continuous wideband-noise segments. */
    tail_kbps = segment_kbps(&s, total - 96, 96, sr);
    tail_distinct = segment_distinct_rates(&s, total - 96, 96);
    printf("MIXED active target=140 actual=%.3f distinct=%d\n",
           tail_kbps, tail_distinct);
    TASK_CHECK(fabs(tail_kbps - 140.0) / 140.0 <= 0.15);
    TASK_CHECK(tail_distinct >= 2);

    dec = decode_all(e.data, e.size);
    TASK_CHECK(dec.errors == 0);
    TASK_CHECK(dec.samples >= total * 1152);
    TASK_CHECK(dec.nonzero);

    free_mp3(&s);
    free(e.data);
    free(pcm);
    lame_close(g);
    return 0;
}

/*============================ COMPATIBILITY ============================*/

static int
case_compat_disabled_identical(void)
{
    const int frames = 100, sr = 44100;
    short *pcm = (short *) malloc((size_t) frames * 2304 * sizeof(short));
    lame_t g1 = abr_encoder(sr, 128, 0, 0, 0, 2);
    lame_t g2 = abr_encoder(sr, 128, 0, 0, 0, 2);
    struct encoded e1, e2;
    int f;

    TASK_CHECK(pcm != 0 && g1 != 0 && g2 != 0);
    TASK_CHECK(encoded_init(&e1, frames * 2048 + 65536) == 0);
    TASK_CHECK(encoded_init(&e2, frames * 2048 + 65536) == 0);
    make_pcm(pcm, frames, sr, PCM_NOISE, 0x33333333u, 0x44444444u, 0);
    for (f = 0; f < frames; ++f) {
        TASK_CHECK(encoded_push(&e1, g1, pcm + f * 2304, 1152) == 0);
        TASK_CHECK(encoded_push(&e2, g2, pcm + f * 2304, 1152) == 0);
    }
    TASK_CHECK(encoded_flush(&e1, g1) == 0);
    TASK_CHECK(encoded_flush(&e2, g2) == 0);

    TASK_CHECK(e1.size == e2.size);
    TASK_CHECK(memcmp(e1.data, e2.data, (size_t) e1.size) == 0);

    free(e1.data);
    free(e2.data);
    free(pcm);
    lame_close(g1);
    lame_close(g2);
    return 0;
}

static int
case_compat_crc_xing_441(void)
{
    const int frames = 70, sr = 44100;
    lame_t g = abr_encoder(sr, 128, 1, 1, 1, 2);
    short *pcm = (short *) malloc((size_t) frames * 2304 * sizeof(short));
    struct encoded e;
    struct mp3stream s;
    struct decode_result dec;
    int f, i, info = 0;

    TASK_CHECK(g != 0 && pcm != 0);
    TASK_CHECK(encoded_init(&e, frames * 2048 + 65536) == 0);
    make_pcm(pcm, frames, sr, PCM_NOISE, 0x12121212u, 0x34343434u, 0);
    for (f = 0; f < frames; ++f)
        TASK_CHECK(encoded_push(&e, g, pcm + f * 2304, 1152) == 0);
    TASK_CHECK(encoded_flush(&e, g) == 0);
    TASK_CHECK(finalize_lametag(g, &e) > 0);

    TASK_CHECK(parse_mp3(e.data, e.size, &s) == 0);
    for (i = 0; i < s.count; ++i) {
        TASK_CHECK(s.frames[i].crc == 1);       /* CRC on every frame */
        if (s.frames[i].is_info_frame)
            ++info;
    }
    TASK_CHECK(info == 1);

    dec = decode_all(e.data, e.size);
    TASK_CHECK(dec.errors == 0);
    TASK_CHECK(dec.samples >= frames * 1152);
    TASK_CHECK(dec.nonzero);

    free_mp3(&s);
    free(e.data);
    free(pcm);
    lame_close(g);
    return 0;
}

static int
case_compat_48_chunked_no_tags(void)
{
    const int frames = 80, sr = 48000;
    lame_t g1 = abr_encoder(sr, 96, 1, 0, 0, 2);
    lame_t g2 = abr_encoder(sr, 96, 1, 0, 0, 2);
    short *pcm = (short *) malloc((size_t) frames * 2304 * sizeof(short));
    struct encoded e1, e2;
    struct mp3stream s;
    struct decode_result dec;
    lame_abr_feedback_stats st1, st2;
    int f, i;

    TASK_CHECK(pcm != 0 && g1 != 0 && g2 != 0);
    /* no ID3 tags at all in this stream */
    lame_set_write_id3tag_automatic(g1, 0);
    lame_set_write_id3tag_automatic(g2, 0);
    TASK_CHECK(encoded_init(&e1, frames * 2048 + 65536) == 0);
    TASK_CHECK(encoded_init(&e2, frames * 2048 + 65536) == 0);
    make_pcm(pcm, frames, sr, PCM_TONE, 0x99999999u, 0xaaaaaaaau, 0);

    for (f = 0; f < frames; ++f)
        TASK_CHECK(encoded_push(&e1, g1, pcm + f * 2304, 1152) == 0);
    TASK_CHECK(encoded_flush(&e1, g1) == 0);
    TASK_CHECK(encode_chunked(&e2, g2, pcm, frames * 1152) == 0);

    TASK_CHECK(parse_mp3(e2.data, e2.size, &s) == 0);
    TASK_CHECK(s.id3v2_bytes == 0 && s.id3v1_bytes == 0);
    for (i = 0; i < s.count; ++i) {
        TASK_CHECK(s.frames[i].crc == 0);
        TASK_CHECK(s.frames[i].is_info_frame == 0);
    }

    dec = decode_all(e2.data, e2.size);
    TASK_CHECK(dec.errors == 0);
    TASK_CHECK(dec.samples >= frames * 1152);
    TASK_CHECK(dec.nonzero);

    TASK_CHECK(lame_get_abr_feedback_stats(g1, &st1) == 0);
    TASK_CHECK(lame_get_abr_feedback_stats(g2, &st2) == 0);
    TASK_CHECK(st1.frames == st2.frames);
    TASK_CHECK(st1.encoded_bits == st2.encoded_bits);
    TASK_CHECK(st1.budget_bit_samples == st2.budget_bit_samples);

    free_mp3(&s);
    free(e1.data);
    free(e2.data);
    free(pcm);
    lame_close(g1);
    lame_close(g2);
    return 0;
}

static int
case_compat_repeated_flush(void)
{
    const int frames = 30, sr = 48000;
    lame_t g = abr_encoder(sr, 112, 1, 0, 1, 2);
    short *pcm = (short *) malloc((size_t) frames * 2304 * sizeof(short));
    struct encoded e;
    lame_abr_feedback_stats a, b;
    unsigned char tail[7200];
    int f;

    TASK_CHECK(g != 0 && pcm != 0);
    TASK_CHECK(encoded_init(&e, frames * 2048 + 65536) == 0);
    make_pcm(pcm, frames, sr, PCM_TRANSIENT, 0x5a5a5a5au, 0xa5a5a5a5u, 0);
    for (f = 0; f < frames; ++f)
        TASK_CHECK(encoded_push(&e, g, pcm + f * 2304, 1152) == 0);
    TASK_CHECK(encoded_flush(&e, g) == 0);
    TASK_CHECK(lame_get_abr_feedback_stats(g, &a) == 0);

    TASK_CHECK(lame_encode_flush(g, tail, (int) sizeof(tail)) == 0);
    TASK_CHECK(lame_encode_flush(g, tail, (int) sizeof(tail)) == 0);
    TASK_CHECK(lame_get_abr_feedback_stats(g, &b) == 0);
    TASK_CHECK(a.frames == b.frames);
    TASK_CHECK(a.encoded_bits == b.encoded_bits);
    TASK_CHECK(a.budget_bit_samples == b.budget_bit_samples);

    free(e.data);
    free(pcm);
    lame_close(g);
    return 0;
}

/*------------------------------- registry ------------------------------*/

const struct task_case task_cases[] = {
    /* ledger */
    { "ledger", "basic",                       case_ledger_basic },
    { "ledger", "tags_excluded",               case_ledger_tags_excluded },
    { "ledger", "no_frame_no_settlement",      case_ledger_no_frame_no_settlement },
    { "ledger", "chunk_equivalence",           case_ledger_chunk_equivalence },
    { "ledger", "reservoir_not_double_booked", case_ledger_reservoir_not_double_booked },
    /* feedback */
    { "feedback", "three_segments",            case_feedback_three_segments },
    { "feedback", "target_api",                case_feedback_target_api },
    { "feedback", "recovery_mixed",            case_feedback_recovery_mixed },
    /* compatibility */
    { "compatibility", "disabled_identical",   case_compat_disabled_identical },
    { "compatibility", "crc_xing_441",         case_compat_crc_xing_441 },
    { "compatibility", "chunked_48_no_tags",   case_compat_48_chunked_no_tags },
    { "compatibility", "repeated_flush",       case_compat_repeated_flush },
};
const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
