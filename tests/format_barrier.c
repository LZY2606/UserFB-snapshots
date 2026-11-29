/* Format-barrier tests for the PDMP3 streaming API.
 *
 * Everything here is synthetic: task_support/frame_fixture.h builds legal
 * MPEG-1 Layer III frames with nonzero spectral content. Reference PCM is
 * obtained by decoding each segment on its own; the streaming result must be
 * byte-identical to the concatenation of those references.
 *
 * Output PCM is native S16 interleaved, so a "sample frame" is
 * channels * sizeof(short) bytes and one decoded MPEG frame yields 1152
 * samples per channel.
 */
#define PDMP3_HEADER_ONLY
#include "pdmp3.c"
#include "check.h"
#include "frame_fixture.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAXPCM 400000
#define SEGCAP 70000

static unsigned char seg_a[SEGCAP], seg_b[SEGCAP], seg_c[SEGCAP], seg_big[SEGCAP];
static unsigned char chain[4*SEGCAP];
static unsigned char refpcm[MAXPCM], gotpcm[MAXPCM], tmpout[8192];

/* ---------------------------------------------------------------- helpers */

struct capture {
    size_t len;
    long rates[64];
    int channels[64];
    int events;
    int bad;            /* event carried PCM or getformat failed */
    unsigned char pcm[MAXPCM];
};

static void cap_reset(struct capture *c) {
    memset(c, 0, sizeof(*c));
}

static size_t build_segment(unsigned char *dst, unsigned rate_index, unsigned channels,
                            unsigned frames, unsigned seed, unsigned vary) {
    static const unsigned bitrates[] = {9, 10, 9, 11, 8};
    size_t total = 0;
    for (unsigned i = 0; i < frames; i++) {
        unsigned bitrate = vary ? bitrates[i % 5] : 9;
        unsigned padding = vary ? (i & 1) : (i & 1);
        unsigned crc = (i % 3) == 0;
        unsigned mode = (channels == 1) ? 3 : (vary && (i & 1) ? 1 : 0);
        total += fixture_frame_ex(dst + total, rate_index, channels, bitrate,
                                  padding, crc, mode, seed + i, 0);
    }
    return total;
}

/* Decode one segment on its own. This is the reference definition: a fresh
 * handle, one confirmed format event, then sequential PCM. Returns PCM bytes. */
static size_t reference_segment(const unsigned char *seg, size_t size,
                                unsigned char *out, size_t cap) {
    pdmp3_handle *h = pdmp3_new(NULL, NULL);
    size_t used = 0, off = 0;
    int confirmed = 0;
    if (!h) return (size_t)-1;
    pdmp3_open_feed(h);
    for (int guard = 0; guard < 200000; guard++) {
        size_t done = 0;
        int rc;
        /* Keep the ring fed; this reference is still one sequential decode of
         * this segment alone. */
        if (off < size) {
            size_t chunk = 4096;
            if (chunk > size - off) chunk = size - off;
            if (chunk) {
                int fr = pdmp3_feed(h, seg + off, chunk);
                if (fr != PDMP3_OK && fr != PDMP3_NO_SPACE) { pdmp3_delete(h); return (size_t)-1; }
                if (fr == PDMP3_OK) off += chunk;
            }
        }
        rc = pdmp3_read(h, tmpout, sizeof(tmpout), &done);
        if (rc == PDMP3_NEW_FORMAT) {
            long r; int c, e;
            if (done != 0) { pdmp3_delete(h); return (size_t)-1; }
            if (pdmp3_getformat(h, &r, &c, &e) != PDMP3_OK) { pdmp3_delete(h); return (size_t)-1; }
            confirmed = 1;
            continue;
        }
        if (rc == PDMP3_OK && done) {
            if (used + done > cap) { pdmp3_delete(h); return (size_t)-1; }
            memcpy(out + used, tmpout, done);
            used += done;
            continue;
        }
        if (rc == PDMP3_OK && !done) { pdmp3_delete(h); return (size_t)-1; }
        if (rc == PDMP3_NEED_MORE) {
            if (off >= size) break;
            continue;
        }
        pdmp3_delete(h);
        return (size_t)-1;
    }
    pdmp3_delete(h);
    return confirmed ? used : (size_t)-1;
}

/* Drain a handle until it needs more input. Events are confirmed immediately
 * and recorded. `chunk` must hold at least one sample frame. */
static int capture_all(pdmp3_handle *h, struct capture *c, size_t chunk) {
    if (chunk > sizeof(tmpout)) chunk = sizeof(tmpout);
    for (int guard = 0; guard < 200000; guard++) {
        size_t done = 0;
        int rc = pdmp3_read(h, tmpout, chunk, &done);
        if (rc == PDMP3_NEW_FORMAT) {
            long r; int ch, e;
            if (done != 0) { c->bad = 1; return rc; }
            if (pdmp3_getformat(h, &r, &ch, &e) != PDMP3_OK || e != PDMP3_ENC_SIGNED_16) {
                c->bad = 1; return rc;
            }
            if (c->events >= 64) { c->bad = 1; return rc; }
            c->rates[c->events] = r;
            c->channels[c->events] = ch;
            c->events++;
            continue;
        }
        if (rc == PDMP3_OK) {
            if (!done) { c->bad = 1; return rc; }
            if (c->len + done > MAXPCM) { c->bad = 1; return rc; }
            memcpy(c->pcm + c->len, tmpout, done);
            c->len += done;
            continue;
        }
        return rc;
    }
    c->bad = 1;
    return PDMP3_ERR;
}

static long pcm_energy(const unsigned char *p, size_t n, int channel, int channels) {
    long e = 0;
    for (size_t i = 0; i + 1 < n; i += 2) {
        size_t sample = i / 2;
        if ((int)(sample % channels) != channel) continue;
        {
            short v;
            memcpy(&v, p + i, 2);
            e += v < 0 ? -(long)v : (long)v;
        }
    }
    return e;
}

static long pcm_energy_all(const unsigned char *p, size_t n) {
    long e = 0;
    for (size_t i = 0; i + 1 < n; i += 2) {
        short v;
        memcpy(&v, p + i, 2);
        e += v < 0 ? -(long)v : (long)v;
    }
    return e;
}

/* The canonical chain: 44100 Hz stereo -> 48000 Hz mono -> 32000 Hz stereo. */
static size_t build_chain(unsigned char *dst, size_t *off_a, size_t *off_b,
                          size_t *off_c, size_t *len_a, size_t *len_b, size_t *len_c) {
    *len_a = build_segment(seg_a, 0, 2, 6, 1, 1);
    *len_b = build_segment(seg_b, 1, 1, 5, 101, 1);
    *len_c = build_segment(seg_c, 2, 2, 4, 201, 1);
    *off_a = 0;
    *off_b = *len_a;
    *off_c = *len_a + *len_b;
    memcpy(dst, seg_a, *len_a);
    memcpy(dst + *len_a, seg_b, *len_b);
    memcpy(dst + *len_a + *len_b, seg_c, *len_c);
    return *len_a + *len_b + *len_c;
}

static size_t reference_chain(unsigned char *out, size_t cap) {
    size_t n = 0, r;
    r = reference_segment(seg_a, build_segment(seg_a, 0, 2, 6, 1, 1), out, cap);
    if (r == (size_t)-1 || r > cap || r != 6 * 4608) return (size_t)-1;
    n += r;
    r = reference_segment(seg_b, build_segment(seg_b, 1, 1, 5, 101, 1), out + n, cap - n);
    if (r == (size_t)-1 || n + r > cap || r != 5 * 2304) return (size_t)-1;
    n += r;
    r = reference_segment(seg_c, build_segment(seg_c, 2, 2, 4, 201, 1), out + n, cap - n);
    if (r == (size_t)-1 || n + r > cap || r != 4 * 4608) return (size_t)-1;
    return n + r;
}

/* ------------------------------------------------------------ events group */

static int events_first_notice(void) {
    struct capture c;
    size_t n = build_segment(seg_a, 0, 2, 2, 7, 0);
    pdmp3_handle *h = pdmp3_new(NULL, NULL);
    long r; int ch, e; size_t done = 123;
    cap_reset(&c);
    TASK_CHECK(h != NULL);
    TASK_CHECK(pdmp3_open_feed(h) == PDMP3_OK);
    TASK_CHECK(pdmp3_feed(h, seg_a, n) == PDMP3_OK);
    /* Before any complete frame is confirmed the query must not report a
     * format and must leave the outputs alone. */
    r = -123; ch = -123; e = -123;
    TASK_CHECK(pdmp3_getformat(h, &r, &ch, &e) == PDMP3_NEED_MORE);
    TASK_CHECK(r == -123 && ch == -123 && e == -123);
    TASK_CHECK(pdmp3_read(h, tmpout, sizeof(tmpout), &done) == PDMP3_NEW_FORMAT);
    TASK_CHECK(done == 0);
    /* Repeated reads before confirmation repeat the notice, no decoding and
     * no PCM. */
    TASK_CHECK(pdmp3_read(h, tmpout, sizeof(tmpout), &done) == PDMP3_NEW_FORMAT);
    TASK_CHECK(done == 0);
    TASK_CHECK(pdmp3_getformat(h, &r, &ch, &e) == PDMP3_OK);
    TASK_CHECK(r == 44100 && ch == 2 && e == PDMP3_ENC_SIGNED_16);
    /* Confirmed: now the sound for this format is produced. */
    /* Two frames were built, so two reads carry PCM. */
    {
        size_t total = 0;
        for (int k = 0; k < 4 && total < 2 * 4608; k++) {
            TASK_CHECK(pdmp3_read(h, tmpout, sizeof(tmpout), &done) == PDMP3_OK);
            TASK_CHECK(done > 0);
            TASK_CHECK(pcm_energy_all(tmpout, done) > 0);
            total += done;
        }
        TASK_CHECK(total == 2 * 4608);
    }
    TASK_CHECK(pdmp3_read(h, tmpout, sizeof(tmpout), &done) == PDMP3_NEED_MORE);
    TASK_CHECK(done == 0);
    pdmp3_delete(h);
    return 0;
}

static int events_partial_frame_waits(void) {
    size_t na = build_segment(seg_a, 0, 2, 2, 11, 1);
    size_t nb = build_segment(seg_b, 1, 1, 2, 55, 0);
    unsigned char scratch[2048];
    size_t first_new = fixture_frame_ex(scratch, 1, 1, 9, 0, 1, 3, 55, 0);
    unsigned char *buf = malloc(na + nb + 4096);
    size_t done = 0, total = 0, fed = 0;
    pdmp3_handle *h = pdmp3_new(NULL, NULL);
    long r; int ch, e;
    TASK_CHECK(buf != NULL);
    TASK_CHECK(first_new > 4 && first_new < nb);
    memcpy(buf, seg_a, na);
    memcpy(buf + na, seg_b, nb);
    TASK_CHECK(h != NULL && pdmp3_open_feed(h) == PDMP3_OK);
    TASK_CHECK(pdmp3_feed(h, buf, na) == PDMP3_OK);
    /* Bring the old format up. */
    TASK_CHECK(pdmp3_read(h, tmpout, sizeof(tmpout), &done) == PDMP3_NEW_FORMAT);
    TASK_CHECK(pdmp3_getformat(h, &r, &ch, &e) == PDMP3_OK);
    TASK_CHECK(r == 44100 && ch == 2);

    /* Header plus part of the side info of the first new-format frame. */
    fed = 4 + 10;
    TASK_CHECK(pdmp3_feed(h, buf + na, fed) == PDMP3_OK);
    for (;;) { /* drain all old PCM, then stop at NEED_MORE */
        int rc = pdmp3_read(h, tmpout, sizeof(tmpout), &done);
        if (rc == PDMP3_OK && done) { total += done; continue; }
        TASK_CHECK(rc == PDMP3_NEED_MORE);
        TASK_CHECK(done == 0);
        break;
    }
    TASK_CHECK(total == 2 * 4608);
    TASK_CHECK(pdmp3_getformat(h, &r, &ch, &e) == PDMP3_OK);
    TASK_CHECK(r == 44100 && ch == 2); /* still the old format */

    /* Feed the rest of the first new physical frame except one byte. */
    TASK_CHECK(pdmp3_feed(h, buf + na + fed, (first_new - 1) - fed) == PDMP3_OK);
    TASK_CHECK(pdmp3_read(h, tmpout, sizeof(tmpout), &done) == PDMP3_NEED_MORE);
    TASK_CHECK(done == 0);
    TASK_CHECK(pdmp3_getformat(h, &r, &ch, &e) == PDMP3_OK);
    TASK_CHECK(r == 44100 && ch == 2);

    /* Completing the physical frame publishes the change. */
    TASK_CHECK(pdmp3_feed(h, buf + na + first_new - 1, 1) == PDMP3_OK);
    TASK_CHECK(pdmp3_read(h, tmpout, sizeof(tmpout), &done) == PDMP3_NEW_FORMAT);
    TASK_CHECK(done == 0);
    TASK_CHECK(pdmp3_getformat(h, &r, &ch, &e) == PDMP3_OK);
    TASK_CHECK(r == 48000 && ch == 1);
    TASK_CHECK(pdmp3_read(h, tmpout, sizeof(tmpout), &done) == PDMP3_OK);
    TASK_CHECK(done == 2304 && pcm_energy_all(tmpout, done) > 0);
    free(buf);
    pdmp3_delete(h);
    return 0;
}

static int events_old_pcm_before_notice(void) {
    size_t na = build_segment(seg_a, 0, 2, 2, 3, 0);
    size_t nb = build_segment(seg_b, 1, 1, 2, 4, 0);
    pdmp3_handle *h = pdmp3_new(NULL, NULL);
    size_t done = 0, got = 0;
    long r; int ch, e;
    TASK_CHECK(h != NULL && pdmp3_open_feed(h) == PDMP3_OK);
    TASK_CHECK(pdmp3_feed(h, seg_a, na) == PDMP3_OK);
    TASK_CHECK(pdmp3_feed(h, seg_b, nb) == PDMP3_OK);
    TASK_CHECK(pdmp3_read(h, tmpout, sizeof(tmpout), &done) == PDMP3_NEW_FORMAT);
    TASK_CHECK(done == 0);
    TASK_CHECK(pdmp3_getformat(h, &r, &ch, &e) == PDMP3_OK);
    TASK_CHECK(r == 44100 && ch == 2);
    /* A read that finishes the old format's last PCM returns OK and the
     * notice is deferred to the following call. */
    TASK_CHECK(pdmp3_read(h, refpcm, 9216, &done) == PDMP3_OK);
    TASK_CHECK(done == 9216);
    got = done;
    TASK_CHECK(pdmp3_read(h, tmpout, sizeof(tmpout), &done) == PDMP3_NEW_FORMAT);
    TASK_CHECK(done == 0);
    TASK_CHECK(pdmp3_read(h, tmpout, sizeof(tmpout), &done) == PDMP3_NEW_FORMAT);
    TASK_CHECK(done == 0);
    TASK_CHECK(pdmp3_getformat(h, &r, &ch, &e) == PDMP3_OK);
    TASK_CHECK(r == 48000 && ch == 1);
    {
        size_t got2 = 0;
        TASK_CHECK(pdmp3_read(h, tmpout, sizeof(tmpout), &done) == PDMP3_OK);
        got2 += done;
        TASK_CHECK(done > 0);
        for (int k = 0; k < 3 && got2 < 2 * 2304; k++) {
            TASK_CHECK(pdmp3_read(h, tmpout, sizeof(tmpout), &done) == PDMP3_OK);
            got2 += done;
        }
        TASK_CHECK(got2 == 2 * 2304);
    }
    /* The deferred PCM really was the old format's two frames. */
    TASK_CHECK(got == 9216 && pcm_energy_all(refpcm, got) > 0);
    pdmp3_delete(h);
    return 0;
}

static int events_same_format_no_notice(void) {
    /* Bitrate, padding, CRC and joint-stereo changes do not alter the active
     * format: exactly one notice for the whole segment. */
    size_t n = build_segment(seg_a, 0, 2, 8, 21, 1);
    pdmp3_handle *h = pdmp3_new(NULL, NULL);
    struct capture c;
    cap_reset(&c);
    TASK_CHECK(h != NULL && pdmp3_open_feed(h) == PDMP3_OK);
    TASK_CHECK(pdmp3_feed(h, seg_a, n) == PDMP3_OK);
    TASK_CHECK(capture_all(h, &c, 16384) == PDMP3_NEED_MORE);
    TASK_CHECK(!c.bad);
    TASK_CHECK(c.events == 1);
    TASK_CHECK(c.rates[0] == 44100 && c.channels[0] == 2);
    TASK_CHECK(c.len == 8 * 4608);
    TASK_CHECK(pcm_energy_all(c.pcm, c.len) > 0);
    pdmp3_delete(h);
    return 0;
}

static int events_getformat_query_stable(void) {
    size_t n = build_segment(seg_a, 0, 2, 2, 5, 0);
    pdmp3_handle *h = pdmp3_new(NULL, NULL);
    size_t done = 0;
    long r1, r2; int c1, c2, e1, e2;
    TASK_CHECK(h != NULL && pdmp3_open_feed(h) == PDMP3_OK);
    TASK_CHECK(pdmp3_feed(h, seg_a, n) == PDMP3_OK);
    TASK_CHECK(pdmp3_read(h, tmpout, sizeof(tmpout), &done) == PDMP3_NEW_FORMAT);
    TASK_CHECK(pdmp3_getformat(h, &r1, &c1, &e1) == PDMP3_OK);
    /* Repeated queries without a pending event are pure queries. */
    for (int i = 0; i < 5; i++) {
        TASK_CHECK(pdmp3_getformat(h, &r2, &c2, &e2) == PDMP3_OK);
        TASK_CHECK(r2 == r1 && c2 == c1 && e2 == e1);
    }
    {
        size_t total = 0; int k;
        for (k = 0; k < 4 && total < 2 * 4608; k++) {
            TASK_CHECK(pdmp3_read(h, tmpout, sizeof(tmpout), &done) == PDMP3_OK);
            TASK_CHECK(done > 0);
            total += done;
        }
        TASK_CHECK(total == 2 * 4608);
    }
    TASK_CHECK(pdmp3_getformat(h, &r2, &c2, &e2) == PDMP3_OK);
    TASK_CHECK(r2 == 44100 && c2 == 2);
    pdmp3_delete(h);
    return 0;
}

/* --------------------------------------------------------------- pcm group */

static int pcm_chain_matches_reference(void) {
    size_t offa, offb, offc, na, nb, nc, n;
    size_t r, g;
    struct capture c;
    pdmp3_handle *h;
    (void)offa; (void)offb; (void)offc;
    n = build_chain(chain, &offa, &offb, &offc, &na, &nb, &nc);
    r = reference_chain(refpcm, sizeof(refpcm));
    TASK_CHECK(r == (size_t)(6 + 4) * 4608 + (size_t)5 * 2304);
    /* The references are real sound, in both channels of the stereo parts. */
    TASK_CHECK(pcm_energy_all(refpcm, na) > 0);
    TASK_CHECK(pcm_energy(refpcm, na, 0, 2) > 0);
    TASK_CHECK(pcm_energy(refpcm, na, 1, 2) > 0);
    TASK_CHECK(pcm_energy_all(refpcm + na + nb, nc) > 0);
    TASK_CHECK(pcm_energy_all(refpcm + na, nb) > 0);

    cap_reset(&c);
    h = pdmp3_new(NULL, NULL);
    TASK_CHECK(h != NULL && pdmp3_open_feed(h) == PDMP3_OK);
    TASK_CHECK(pdmp3_feed(h, chain, n) == PDMP3_OK);
    TASK_CHECK(capture_all(h, &c, 16384) == PDMP3_NEED_MORE);
    TASK_CHECK(!c.bad);
    TASK_CHECK(c.events == 3);
    TASK_CHECK(c.rates[0] == 44100 && c.channels[0] == 2);
    TASK_CHECK(c.rates[1] == 48000 && c.channels[1] == 1);
    TASK_CHECK(c.rates[2] == 32000 && c.channels[2] == 2);
    g = c.len;
    TASK_CHECK(g == r);
    TASK_CHECK(memcmp(c.pcm, refpcm, r) == 0);
    pdmp3_delete(h);
    return 0;
}

static int pcm_one_byte_feeds(void) {
    size_t offa, offb, offc, na, nb, nc, n;
    size_t r;
    struct capture c;
    pdmp3_handle *h;
    n = build_chain(chain, &offa, &offb, &offc, &na, &nb, &nc);
    r = reference_chain(refpcm, sizeof(refpcm));
    TASK_CHECK(r == (size_t)(6 + 4) * 4608 + (size_t)5 * 2304);
    cap_reset(&c);
    h = pdmp3_new(NULL, NULL);
    TASK_CHECK(h != NULL && pdmp3_open_feed(h) == PDMP3_OK);
    for (size_t i = 0; i < n; i++) {
        TASK_CHECK(pdmp3_feed(h, chain + i, 1) == PDMP3_OK);
        /* Drain whenever a readable unit may exist; this also crosses feed
         * boundaries mid header/side-info/main data. */
        for (int guard = 0; guard < 4; guard++) {
            size_t done = 0;
            int rc = pdmp3_read(h, tmpout, sizeof(tmpout), &done);
            if (rc == PDMP3_NEW_FORMAT) {
                long rr; int ch, e;
                TASK_CHECK(done == 0);
                TASK_CHECK(pdmp3_getformat(h, &rr, &ch, &e) == PDMP3_OK);
                TASK_CHECK(c.events < 64);
                c.rates[c.events] = rr; c.channels[c.events] = ch; c.events++;
                continue;
            }
            if (rc == PDMP3_OK && done) {
                TASK_CHECK(c.len + done <= MAXPCM);
                memcpy(c.pcm + c.len, tmpout, done);
                c.len += done;
                continue;
            }
            break;
        }
    }
    {
        int rc = capture_all(h, &c, 16384);
        TASK_CHECK(rc == PDMP3_NEED_MORE);
    }
    TASK_CHECK(!c.bad);
    TASK_CHECK(c.events == 3);
    TASK_CHECK(c.len == r);
    TASK_CHECK(memcmp(c.pcm, refpcm, r) == 0);
    pdmp3_delete(h);
    return 0;
}

static int pcm_ring_wrap(void) {
    /* A same-format run longer than the 16 KiB ring, fed in pieces, so the
     * input buffer wraps several times. Header parameters change, so any
     * per-frame reset would corrupt the reservoir history. */
    const unsigned frames = 48;
    size_t n = build_segment(seg_big, 0, 2, frames, 31, 1);
    size_t r, g = 0, off = 0;
    struct capture c;
    pdmp3_handle *h;
    r = reference_segment(seg_big, n, refpcm, sizeof(refpcm));
    TASK_CHECK(r == (size_t)frames * 4608);
    TASK_CHECK(pcm_energy_all(refpcm, r) > 0);
    cap_reset(&c);
    h = pdmp3_new(NULL, NULL);
    TASK_CHECK(h != NULL && pdmp3_open_feed(h) == PDMP3_OK);
    while (off < n) {
        size_t chunk = 997;
        if (chunk > n - off) chunk = n - off;
        TASK_CHECK(pdmp3_feed(h, seg_big + off, chunk) == PDMP3_OK);
        off += chunk;
        for (;;) {
            size_t done = 0;
            int rc = pdmp3_read(h, tmpout, sizeof(tmpout), &done);
            if (rc == PDMP3_NEW_FORMAT) {
                long rr; int ch, e;
                TASK_CHECK(done == 0);
                TASK_CHECK(pdmp3_getformat(h, &rr, &ch, &e) == PDMP3_OK);
                c.rates[c.events] = rr; c.channels[c.events] = ch; c.events++;
                continue;
            }
            if (rc == PDMP3_OK && done) {
                TASK_CHECK(g + done <= sizeof(gotpcm));
                memcpy(gotpcm + g, tmpout, done);
                g += done;
                continue;
            }
            break;
        }
    }
    TASK_CHECK(capture_all(h, &c, 16384) == PDMP3_NEED_MORE);
    TASK_CHECK(c.events == 1);
    TASK_CHECK(g == r);
    TASK_CHECK(memcmp(gotpcm, refpcm, r) == 0);
    pdmp3_delete(h);
    return 0;
}

static int pcm_same_format_history_kept(void) {
    /* Frame 1 back-references main data that physically lives in frame 0.
     * Its assembled reservoir equals frame 1's own payload, so the decoded
     * PCM must equal the mdb=0 variant byte for byte. A reset at the header
     * parameter change would make the back-referenced frame decode differently
     * (or not at all). */
    unsigned char seg_ref[SEGCAP], seg_back[SEGCAP];
    size_t s0, s1, r1, r2;
    struct capture c;
    pdmp3_handle *h;
    const unsigned mdb = 8;

    /* Segment: frame 0 (mdb 0), then frame 1 with a real back-reference. */
    s0 = fixture_frame_ex(seg_back, 0, 2, 9, 0, 0, 0, 90, 0);
    s1 = fixture_frame_ex(seg_back + s0, 0, 2, 10, 1, 1, 1, 91, mdb);
    TASK_CHECK(fixture_backref_fill(seg_back, s0, seg_back + s0, s1, mdb) == 0);
    /* Control with identical content but mdb = 0. */
    memcpy(seg_ref, seg_back, s0);
    TASK_CHECK(fixture_frame_ex(seg_ref + s0, 0, 2, 10, 1, 1, 1, 91, 0) == s1);

    r1 = reference_segment(seg_back, s0 + s1, refpcm, sizeof(refpcm));
    TASK_CHECK(r1 == 2 * 4608);
    TASK_CHECK(pcm_energy_all(refpcm, r1) > 0);
    r2 = reference_segment(seg_ref, s0 + s1, gotpcm, sizeof(gotpcm));
    TASK_CHECK(r2 == r1);
    TASK_CHECK(memcmp(refpcm, gotpcm, r1) == 0);
    TASK_CHECK(pcm_energy_all(refpcm + 4608, 4608) > 0);

    /* Streaming path: one notice only, same bytes. */
    cap_reset(&c);
    h = pdmp3_new(NULL, NULL);
    TASK_CHECK(h != NULL && pdmp3_open_feed(h) == PDMP3_OK);
    TASK_CHECK(pdmp3_feed(h, seg_back, s0 + s1) == PDMP3_OK);
    TASK_CHECK(capture_all(h, &c, 16384) == PDMP3_NEED_MORE);
    TASK_CHECK(c.events == 1);
    TASK_CHECK(c.len == r1);
    TASK_CHECK(memcmp(c.pcm, refpcm, r1) == 0);
    pdmp3_delete(h);
    return 0;
}

static int pcm_header_variation_keeps_history(void) {
    /* Same rate/channel format, but bitrate, padding, CRC and joint-stereo
     * all change between frames. Decoding must remain one continuous
     * sequential decode; a per-frame reset would alter the synthesis
     * history and the bytes would not match the reference. */
    size_t n = build_segment(seg_a, 2, 2, 10, 121, 1);
    size_t r, g = 0, off = 0;
    struct capture c;
    pdmp3_handle *h;
    r = reference_segment(seg_a, n, refpcm, sizeof(refpcm));
    TASK_CHECK(r == 10 * 4608);
    cap_reset(&c);
    h = pdmp3_new(NULL, NULL);
    TASK_CHECK(h != NULL && pdmp3_open_feed(h) == PDMP3_OK);
    while (off < n) {
        size_t chunk = 333;
        if (chunk > n - off) chunk = n - off;
        TASK_CHECK(pdmp3_feed(h, seg_a + off, chunk) == PDMP3_OK);
        off += chunk;
        TASK_CHECK(capture_all(h, &c, 16384) == PDMP3_NEED_MORE);
    }
    TASK_CHECK(c.events == 1 && c.rates[0] == 32000 && c.channels[0] == 2);
    g = c.len;
    TASK_CHECK(g == r && memcmp(c.pcm, refpcm, r) == 0);
    pdmp3_delete(h);
    return 0;
}

static int pcm_short_tail_frame(void) {
    /* The final frame is a complete, low-bitrate (short) physical frame: it
     * must be decoded. A half frame after it must not be produced at all. */
    unsigned char seg[SEGCAP];
    size_t n = 0, r, g;
    size_t full_frames = 3;
    size_t extra;
    struct capture c;
    pdmp3_handle *h;
    for (unsigned i = 0; i < full_frames - 1; i++)
        n += fixture_frame_ex(seg + n, 1, 1, 9, i & 1, 0, 3, 40 + i, 0);
    extra = fixture_frame_ex(seg + n, 1, 1, 1, 1, 1, 3, 47, 0); /* 32 kbps */
    TASK_CHECK(extra < 1152);
    n += extra;
    r = reference_segment(seg, n, refpcm, sizeof(refpcm));
    TASK_CHECK(r == full_frames * 2304);
    TASK_CHECK(pcm_energy_all(refpcm + (full_frames - 1) * 2304, 2304) > 0);

    /* Append half of another frame: not decodable, must not change output. */
    {
        unsigned char half[2000];
        size_t hs = fixture_frame_ex(half, 1, 1, 9, 0, 0, 3, 48, 0);
        memcpy(seg + n, half, hs / 2);
        n += hs / 2;
    }
    cap_reset(&c);
    h = pdmp3_new(NULL, NULL);
    TASK_CHECK(h != NULL && pdmp3_open_feed(h) == PDMP3_OK);
    TASK_CHECK(pdmp3_feed(h, seg, n) == PDMP3_OK);
    TASK_CHECK(capture_all(h, &c, 16384) == PDMP3_NEED_MORE);
    TASK_CHECK(c.events == 1);
    g = c.len;
    TASK_CHECK(g == r);
    TASK_CHECK(memcmp(c.pcm, refpcm, r) == 0);
    pdmp3_delete(h);
    return 0;
}

static int pcm_interleaved_two_instances(void) {
    /* Two handles decode different chains alternately. Each must match its own
     * per-segment references; deleting one must not perturb the other. */
    size_t n1 = build_segment(seg_a, 0, 2, 4, 61, 1);
    size_t n2 = build_segment(seg_b, 1, 1, 5, 71, 1);
    unsigned char ref1[MAXPCM], ref2[MAXPCM];
    size_t r1, r2;
    pdmp3_handle *h1, *h2;
    struct capture c1, c2;
    TASK_CHECK((r1 = reference_segment(seg_a, n1, ref1, sizeof(ref1))) == 4 * 4608);
    TASK_CHECK((r2 = reference_segment(seg_b, n2, ref2, sizeof(ref2))) == 5 * 2304);
    cap_reset(&c1); cap_reset(&c2);
    h1 = pdmp3_new(NULL, NULL);
    h2 = pdmp3_new(NULL, NULL);
    TASK_CHECK(h1 && h2);
    TASK_CHECK(pdmp3_open_feed(h1) == PDMP3_OK);
    TASK_CHECK(pdmp3_open_feed(h2) == PDMP3_OK);
    /* Interleave feeds and reads in small pieces. */
    {
        size_t o1 = 0, o2 = 0;
        while (o1 < n1 || o2 < n2) {
            if (o1 < n1) {
                size_t ch = 211; if (ch > n1 - o1) ch = n1 - o1;
                TASK_CHECK(pdmp3_feed(h1, seg_a + o1, ch) == PDMP3_OK);
                o1 += ch;
            }
            if (o2 < n2) {
                size_t ch = 173; if (ch > n2 - o2) ch = n2 - o2;
                TASK_CHECK(pdmp3_feed(h2, seg_b + o2, ch) == PDMP3_OK);
                o2 += ch;
            }
            for (int k = 0; k < 2; k++) {
                size_t done = 0; int rc;
                rc = pdmp3_read(h1, tmpout, sizeof(tmpout), &done);
                if (rc == PDMP3_NEW_FORMAT) {
                    long rr; int ch, e;
                    TASK_CHECK(done == 0 && pdmp3_getformat(h1, &rr, &ch, &e) == PDMP3_OK);
                    c1.rates[c1.events] = rr; c1.channels[c1.events] = ch; c1.events++;
                } else if (rc == PDMP3_OK && done) {
                    memcpy(c1.pcm + c1.len, tmpout, done); c1.len += done;
                }
                done = 0;
                rc = pdmp3_read(h2, tmpout, sizeof(tmpout), &done);
                if (rc == PDMP3_NEW_FORMAT) {
                    long rr; int ch, e;
                    TASK_CHECK(done == 0 && pdmp3_getformat(h2, &rr, &ch, &e) == PDMP3_OK);
                    c2.rates[c2.events] = rr; c2.channels[c2.events] = ch; c2.events++;
                } else if (rc == PDMP3_OK && done) {
                    memcpy(c2.pcm + c2.len, tmpout, done); c2.len += done;
                }
            }
        }
    }
    TASK_CHECK(capture_all(h1, &c1, 16384) == PDMP3_NEED_MORE);
    /* Delete h2 while h1 is still producing. */
    pdmp3_delete(h2);
    TASK_CHECK(capture_all(h1, &c1, 16384) == PDMP3_NEED_MORE);
    TASK_CHECK(c1.events == 1 && c2.events == 1);
    TASK_CHECK(c1.len == r1 && memcmp(c1.pcm, ref1, r1) == 0);
    TASK_CHECK(c2.len == r2 && memcmp(c2.pcm, ref2, r2) == 0);
    pdmp3_delete(h1);
    return 0;
}

static int pcm_decode_api_barrier(void) {
    /* pdmp3_decode shares the same barrier. Feed the chain in <=512 byte
     * slices (always inside the free capacity after draining) and drain with
     * zero input; the result must match the per-segment references. */
    size_t offa, offb, offc, na, nb, nc, n;
    size_t r, g = 0, off = 0;
    pdmp3_handle *h;
    int events = 0;
    n = build_chain(chain, &offa, &offb, &offc, &na, &nb, &nc);
    r = reference_chain(refpcm, sizeof(refpcm));
    TASK_CHECK(r == (size_t)(6 + 4) * 4608 + (size_t)5 * 2304);
    h = pdmp3_new(NULL, NULL);
    TASK_CHECK(h != NULL && pdmp3_open_feed(h) == PDMP3_OK);
    while (off < n) {
        size_t chunk = 512;
        size_t done = 0;
        int rc;
        if (chunk > n - off) chunk = n - off;
        rc = pdmp3_decode(h, chain + off, chunk, tmpout, sizeof(tmpout), &done);
        off += chunk;
        for (int guard = 0; guard < 4; guard++) {
            if (rc == PDMP3_NEW_FORMAT) {
                long rr; int ch, e;
                TASK_CHECK(done == 0);
                TASK_CHECK(pdmp3_getformat(h, &rr, &ch, &e) == PDMP3_OK);
                events++;
                rc = pdmp3_decode(h, NULL, 0, tmpout, sizeof(tmpout), &done);
                continue;
            }
            if (rc == PDMP3_OK && done) {
                TASK_CHECK(g + done <= sizeof(gotpcm));
                memcpy(gotpcm + g, tmpout, done);
                g += done;
                rc = pdmp3_decode(h, NULL, 0, tmpout, sizeof(tmpout), &done);
                continue;
            }
            break;
        }
    }
    /* Drain whatever remains with zero-input decode calls. */
    for (int guard = 0; guard < 200000; guard++) {
        size_t done = 0;
        int rc = pdmp3_decode(h, NULL, 0, tmpout, sizeof(tmpout), &done);
        if (rc == PDMP3_NEW_FORMAT) {
            long rr; int ch, e;
            TASK_CHECK(done == 0 && pdmp3_getformat(h, &rr, &ch, &e) == PDMP3_OK);
            events++;
            continue;
        }
        if (rc == PDMP3_OK && done) {
            TASK_CHECK(g + done <= sizeof(gotpcm));
            memcpy(gotpcm + g, tmpout, done);
            g += done;
            continue;
        }
        break;
    }
    TASK_CHECK(events == 3);
    TASK_CHECK(g == r);
    TASK_CHECK(memcmp(gotpcm, refpcm, r) == 0);
    pdmp3_delete(h);
    return 0;
}

/* ----------------------------------------------------------- lifecycle group */

static int lifecycle_open_feed_restart(void) {
    size_t offa, offb, offc, na, nb, nc, n;
    size_t r, first_len = 0;
    struct capture c;
    pdmp3_handle *h;
    n = build_chain(chain, &offa, &offb, &offc, &na, &nb, &nc);
    r = reference_chain(refpcm, sizeof(refpcm));
    TASK_CHECK(r == (size_t)(6 + 4) * 4608 + (size_t)5 * 2304);
    h = pdmp3_new(NULL, NULL);
    TASK_CHECK(h != NULL && pdmp3_open_feed(h) == PDMP3_OK);
    TASK_CHECK(pdmp3_feed(h, chain, n) == PDMP3_OK);
    cap_reset(&c);
    TASK_CHECK(capture_all(h, &c, 16384) == PDMP3_NEED_MORE);
    TASK_CHECK(c.events == 3 && c.len == r && memcmp(c.pcm, refpcm, r) == 0);
    first_len = c.len;
    /* Restarting the same handle must reproduce the stream exactly. */
    TASK_CHECK(pdmp3_open_feed(h) == PDMP3_OK);
    cap_reset(&c);
    TASK_CHECK(pdmp3_feed(h, chain, n) == PDMP3_OK);
    TASK_CHECK(capture_all(h, &c, 16384) == PDMP3_NEED_MORE);
    TASK_CHECK(c.events == 3);
    TASK_CHECK(c.len == first_len && memcmp(c.pcm, refpcm, r) == 0);
    pdmp3_delete(h);
    return 0;
}

static int lifecycle_no_space_preserves_state(void) {
    size_t n = build_segment(seg_a, 0, 2, 2, 8, 0);
    size_t done = 999;
    pdmp3_handle *h = pdmp3_new(NULL, NULL);
    long r; int ch, e;
    TASK_CHECK(h != NULL && pdmp3_open_feed(h) == PDMP3_OK);
    TASK_CHECK(pdmp3_feed(h, seg_a, n) == PDMP3_OK);
    TASK_CHECK(pdmp3_read(h, tmpout, sizeof(tmpout), &done) == PDMP3_NEW_FORMAT);
    TASK_CHECK(done == 0);
    TASK_CHECK(pdmp3_getformat(h, &r, &ch, &e) == PDMP3_OK);
    TASK_CHECK(r == 44100 && ch == 2);
    /* Fewer than one S16 stereo sample frame: no progress, no busy loop. */
    TASK_CHECK(pdmp3_read(h, tmpout, 3, &done) == PDMP3_NO_SPACE);
    TASK_CHECK(done == 0);
    TASK_CHECK(pdmp3_read(h, tmpout, 2, &done) == PDMP3_NO_SPACE);
    TASK_CHECK(done == 0);
    TASK_CHECK(pdmp3_read(h, tmpout, 1, &done) == PDMP3_NO_SPACE);
    TASK_CHECK(done == 0);
    TASK_CHECK(pdmp3_getformat(h, &r, &ch, &e) == PDMP3_OK);
    TASK_CHECK(r == 44100 && ch == 2);
    /* Exactly one sample frame is enough. */
    TASK_CHECK(pdmp3_read(h, tmpout, 4, &done) == PDMP3_OK);
    TASK_CHECK(done == 4);
    TASK_CHECK(pdmp3_read(h, tmpout, sizeof(tmpout), &done) == PDMP3_OK);
    TASK_CHECK(done == 4604);
    TASK_CHECK(pdmp3_read(h, tmpout, sizeof(tmpout), &done) == PDMP3_OK);
    TASK_CHECK(done == 4608);
    pdmp3_delete(h);
    return 0;
}

static int lifecycle_other_handle_isolated(void) {
    /* A second handle decoding other formats, and being restarted, must not
     * change the first handle's output. */
    size_t n1 = build_segment(seg_a, 0, 2, 5, 91, 1);
    size_t n2 = build_segment(seg_b, 1, 1, 3, 93, 1);
    size_t r1, r2;
    pdmp3_handle *h1, *h2;
    struct capture c1;
    TASK_CHECK((r1 = reference_segment(seg_a, n1, refpcm, sizeof(refpcm))) == 5 * 4608);
    TASK_CHECK((r2 = reference_segment(seg_b, n2, tmpout, sizeof(tmpout))) == 3 * 2304);
    (void)r2;
    h1 = pdmp3_new(NULL, NULL);
    h2 = pdmp3_new(NULL, NULL);
    TASK_CHECK(h1 && h2);
    TASK_CHECK(pdmp3_open_feed(h1) == PDMP3_OK);
    TASK_CHECK(pdmp3_open_feed(h2) == PDMP3_OK);
    cap_reset(&c1);
    TASK_CHECK(pdmp3_feed(h1, seg_a, n1) == PDMP3_OK);
    TASK_CHECK(capture_all(h1, &c1, 16384) == PDMP3_NEED_MORE);
    /* Noise on the other handle: start, decode, restart, delete. It needs its
     * own input buffer since seg_b was reused by the reference build above. */
    n2 = build_segment(seg_c, 1, 1, 3, 93, 1);
    TASK_CHECK(pdmp3_feed(h2, seg_c, n2) == PDMP3_OK);
    {
        static struct capture c2;
        cap_reset(&c2);
        {
            int rr = capture_all(h2, &c2, 16384);
            if (rr != PDMP3_NEED_MORE) fprintf(stderr, "DBG h2 rc=%d len=%zu ev=%d bad=%d\n", rr, c2.len, c2.events, c2.bad);
            TASK_CHECK(rr == PDMP3_NEED_MORE);
        }
        TASK_CHECK(c2.events == 1 && c2.len == 3 * 2304);
        TASK_CHECK(pdmp3_open_feed(h2) == PDMP3_OK);
        TASK_CHECK(pdmp3_feed(h2, seg_a, n1) == PDMP3_OK);
        cap_reset(&c2);
        TASK_CHECK(capture_all(h2, &c2, 16384) == PDMP3_NEED_MORE);
        TASK_CHECK(c2.events == 1 && c2.rates[0] == 44100);
        TASK_CHECK(c2.len == 5 * 4608);
    }
    pdmp3_delete(h2);
    TASK_CHECK(c1.events == 1 && c1.len == r1 && memcmp(c1.pcm, refpcm, r1) == 0);
    pdmp3_delete(h1);
    return 0;
}

static int lifecycle_getformat_need_more_untouched(void) {
    pdmp3_handle *h = pdmp3_new(NULL, NULL);
    long r = 77; int ch = 77, e = 77;
    TASK_CHECK(h != NULL && pdmp3_open_feed(h) == PDMP3_OK);
    TASK_CHECK(pdmp3_getformat(h, &r, &ch, &e) == PDMP3_NEED_MORE);
    TASK_CHECK(r == 77 && ch == 77 && e == 77);
    /* A header alone is not a complete first frame. */
    {
        static unsigned char one[2048];
        size_t n = fixture_frame_ex(one, 0, 2, 9, 0, 0, 0, 3, 0);
        TASK_CHECK(n > 4);
        TASK_CHECK(pdmp3_feed(h, one, 4 + 5) == PDMP3_OK);
    }
    TASK_CHECK(pdmp3_getformat(h, &r, &ch, &e) == PDMP3_NEED_MORE);
    TASK_CHECK(r == 77 && ch == 77 && e == 77);
    pdmp3_delete(h);
    return 0;
}

static int lifecycle_decode_respects_capacity(void) {
    /* pdmp3_decode never has to buffer more than its declared free capacity;
     * one byte at a time must still decode the whole stream. */
    size_t n = build_segment(seg_a, 0, 2, 4, 43, 1);
    size_t r, g = 0;
    pdmp3_handle *h = pdmp3_new(NULL, NULL);
    int events = 0;
    r = reference_segment(seg_a, n, refpcm, sizeof(refpcm));
    TASK_CHECK(r == 4 * 4608);
    TASK_CHECK(h != NULL && pdmp3_open_feed(h) == PDMP3_OK);
    for (size_t i = 0; i < n; i++) {
        size_t done = 0;
        int rc = pdmp3_decode(h, seg_a + i, 1, tmpout, sizeof(tmpout), &done);
        if (rc == PDMP3_NEW_FORMAT) {
            long rr; int ch, e;
            TASK_CHECK(done == 0);
            TASK_CHECK(pdmp3_getformat(h, &rr, &ch, &e) == PDMP3_OK);
            events++;
            continue;
        }
        if (rc == PDMP3_OK && done) {
            TASK_CHECK(g + done <= sizeof(gotpcm));
            memcpy(gotpcm + g, tmpout, done);
            g += done;
            continue;
        }
        TASK_CHECK(rc == PDMP3_NEED_MORE || rc == PDMP3_NO_SPACE);
    }
    for (int guard = 0; guard < 1000; guard++) {
        size_t done = 0;
        int rc = pdmp3_decode(h, NULL, 0, tmpout, sizeof(tmpout), &done);
        if (rc == PDMP3_OK && done) {
            TASK_CHECK(g + done <= sizeof(gotpcm));
            memcpy(gotpcm + g, tmpout, done);
            g += done;
            continue;
        }
        break;
    }
    TASK_CHECK(events == 1);
    TASK_CHECK(g == r && memcmp(gotpcm, refpcm, r) == 0);
    pdmp3_delete(h);
    return 0;
}

static int lifecycle_zero_input_decode_drains(void) {
    /* Use read with a small buffer to leave PCM pending, then drain with
     * pdmp3_decode(insize=0). The bytes must match the reference. */
    size_t n = build_segment(seg_a, 0, 2, 3, 33, 1);
    size_t r, g = 0, done = 0;
    pdmp3_handle *h;
    r = reference_segment(seg_a, n, refpcm, sizeof(refpcm));
    TASK_CHECK(r == 3 * 4608);
    h = pdmp3_new(NULL, NULL);
    TASK_CHECK(h != NULL && pdmp3_open_feed(h) == PDMP3_OK);
    TASK_CHECK(pdmp3_feed(h, seg_a, n) == PDMP3_OK);
    TASK_CHECK(pdmp3_read(h, tmpout, sizeof(tmpout), &done) == PDMP3_NEW_FORMAT);
    TASK_CHECK(pdmp3_getformat(h, NULL, NULL, NULL) == PDMP3_ERR); /* bad args */
    {
        long rr; int ch, e;
        TASK_CHECK(pdmp3_getformat(h, &rr, &ch, &e) == PDMP3_OK);
    }
    TASK_CHECK(pdmp3_read(h, tmpout, 100, &done) == PDMP3_OK);
    TASK_CHECK(done == 100);
    memcpy(gotpcm, tmpout, done); g += done;
    for (int guard = 0; guard < 1000; guard++) {
        size_t d = 0;
        int rc = pdmp3_decode(h, NULL, 0, tmpout, 100, &d);
        if (rc == PDMP3_OK && d) {
            TASK_CHECK(g + d <= sizeof(gotpcm));
            memcpy(gotpcm + g, tmpout, d);
            g += d;
            continue;
        }
        break;
    }
    /* Finish with normal reads to prove the same stream continues. */
    for (int guard = 0; guard < 100; guard++) {
        size_t d = 0;
        int rc = pdmp3_read(h, tmpout, sizeof(tmpout), &d);
        if (rc == PDMP3_OK && d) {
            TASK_CHECK(g + d <= sizeof(gotpcm));
            memcpy(gotpcm + g, tmpout, d);
            g += d;
            continue;
        }
        break;
    }
    TASK_CHECK(g == r);
    TASK_CHECK(memcmp(gotpcm, refpcm, r) == 0);
    pdmp3_delete(h);
    return 0;
}

/* --------------------------------------------------------------- registry */

const struct task_case task_cases[] = {
    {"events", "first_notice_and_confirmation", events_first_notice},
    {"events", "partial_frame_waits", events_partial_frame_waits},
    {"events", "old_pcm_before_notice", events_old_pcm_before_notice},
    {"events", "same_format_no_notice", events_same_format_no_notice},
    {"events", "getformat_query_stable", events_getformat_query_stable},
    {"pcm", "chain_matches_reference", pcm_chain_matches_reference},
    {"pcm", "one_byte_feeds", pcm_one_byte_feeds},
    {"pcm", "ring_wrap", pcm_ring_wrap},
    {"pcm", "same_format_history_kept", pcm_same_format_history_kept},
    {"pcm", "header_variation_keeps_history", pcm_header_variation_keeps_history},
    {"pcm", "short_tail_frame", pcm_short_tail_frame},
    {"pcm", "interleaved_two_instances", pcm_interleaved_two_instances},
    {"pcm", "decode_api_barrier", pcm_decode_api_barrier},
    {"lifecycle", "open_feed_restart", lifecycle_open_feed_restart},
    {"lifecycle", "no_space_preserves_state", lifecycle_no_space_preserves_state},
    {"lifecycle", "other_handle_isolated", lifecycle_other_handle_isolated},
    {"lifecycle", "getformat_need_more_untouched", lifecycle_getformat_need_more_untouched},
    {"lifecycle", "decode_respects_capacity", lifecycle_decode_respects_capacity},
    {"lifecycle", "zero_input_decode_drains", lifecycle_zero_input_decode_drains},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
