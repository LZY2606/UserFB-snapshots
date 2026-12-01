/* Regression tests for the Opus track support (minimp4.h).
 *
 * Registered through task_support/check.h; task_support/driver.c runs every
 * task_case and reports the framing, container and demux groups.  There is
 * deliberately no main() here.
 *
 * Inputs are assembled byte-by-byte from the RFC 6716 framing rules and the
 * RFC 7845 header layout; the produced boxes are interpreted with an
 * independent box walker rather than through the library's demuxer where a
 * test wants to check the container layout itself.
 */
#include "check.h"
#include "minimp4.h"   /* implementation lives in task_support/implementation.c */
#include <string.h>

/* ------------------------------------------------------------------ */
/* Growable byte buffer.                                               */
/* ------------------------------------------------------------------ */
typedef struct
{
    unsigned char *data;
    size_t bytes, capacity;
} bytes_t;

static int bytes_reserve(bytes_t *b, size_t extra)
{
    if (b->bytes + extra > b->capacity)
    {
        size_t cap = b->capacity ? b->capacity*2 : 4096;
        unsigned char *p;
        while (cap < b->bytes + extra)
            cap *= 2;
        p = (unsigned char *)realloc(b->data, cap);
        if (!p)
            return 0;
        b->data = p;
        b->capacity = cap;
    }
    return 1;
}

static int bytes_put(bytes_t *b, const void *p, size_t n)
{
    if (!bytes_reserve(b, n))
        return 0;
    memcpy(b->data + b->bytes, p, n);
    b->bytes += n;
    return 1;
}

static int bytes_u8(bytes_t *b, unsigned v)
{
    unsigned char c = (unsigned char)v;
    return bytes_put(b, &c, 1);
}

static void bytes_reset(bytes_t *b)
{
    free(b->data);
    memset(b, 0, sizeof(*b));
}

/* Muxer write callback: random-access byte store (gaps zero-filled). */
static int store_write(int64_t offset, const void *buffer, size_t size, void *token)
{
    bytes_t *b = (bytes_t *)token;
    if (offset < 0)
        return 1;
    if ((size_t)offset > b->bytes)
    {
        /* The muxer writes its headers in two pieces with a gap; fill it. */
        if (!bytes_reserve(b, (size_t)offset - b->bytes))
            return 1;
        memset(b->data + b->bytes, 0, (size_t)offset - b->bytes);
        b->bytes = (size_t)offset;
    }
    if (!bytes_reserve(b, size))
        return 1;
    memcpy(b->data + offset, buffer, size);
    if ((size_t)offset + size > b->bytes)
        b->bytes = (size_t)offset + size;
    return 0;
}

/* Demuxer read callback over a byte buffer. */
static int store_read(int64_t offset, void *buffer, size_t size, void *token)
{
    bytes_t *b = (bytes_t *)token;
    if (offset < 0 || (size_t)offset >= b->bytes)
        return 1;
    if ((size_t)offset + size > b->bytes)
    {
        size_t avail = b->bytes - (size_t)offset;
        memcpy(buffer, b->data + offset, avail);
        memset((char *)buffer + avail, 0, size - avail);
        return 1;
    }
    memcpy(buffer, b->data + offset, size);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Independent container inspection (bytes only, no minimp4 parser).    */
/* ------------------------------------------------------------------ */
static unsigned rd32(const unsigned char *p)
{
    return ((unsigned)p[0] << 24) | ((unsigned)p[1] << 16) | ((unsigned)p[2] << 8) | p[3];
}
static unsigned rd16(const unsigned char *p)
{
    return ((unsigned)p[0] << 8) | p[1];
}

/* Generic box walker: find a chain of nested boxes starting at [start,end).
 * Returns the payload start of the last box (or 0), storing its payload
 * size.  Only simple (non-64-bit) boxes are needed for our own output. */
static size_t find_boxes(const unsigned char *data, size_t start, size_t end,
    const char *const *path, int depth, size_t *payload_bytes)
{
    size_t p = start;
    if (depth == 0)
    {
        if (payload_bytes)
            *payload_bytes = end - start;
        return start;
    }
    while (p + 8 <= end)
    {
        unsigned size = rd32(data + p);
        size_t box_size = size;
        if (size == 1)
        {
            if (p + 16 > end)
                return 0;
            box_size = ((size_t)rd32(data + p + 8) << 32) | rd32(data + p + 12);
        }
        if (size == 0)
            box_size = end - p;
        if (box_size < 8 || p + box_size > end)
            return 0;
        if (!memcmp(data + p + 4, path[0], 4))
            return find_boxes(data, p + 8, p + box_size, path + 1, depth - 1, payload_bytes);
        p += box_size;
    }
    return 0;
}

/* Find every occurrence of a fourcc box directly in [start,end). */
static size_t find_one(const unsigned char *data, size_t start, size_t end,
    const char *type, size_t *payload, size_t *payload_bytes)
{
    size_t p = start;
    while (p + 8 <= end)
    {
        unsigned size = rd32(data + p);
        size_t box_size = size;
        if (size == 1)
        {
            if (p + 16 > end)
                return 0;
            box_size = ((size_t)rd32(data + p + 8) << 32) | rd32(data + p + 12);
        }
        if (size == 0)
            box_size = end - p;
        if (box_size < 8 || p + box_size > end)
            return 0;
        if (!memcmp(data + p + 4, type, 4))
        {
            if (payload)
                *payload = p + 8;
            if (payload_bytes)
                *payload_bytes = box_size - 8;
            return p;
        }
        p += box_size;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Opus packet construction (RFC 6716, independent of the library).    */
/* ------------------------------------------------------------------ */

/* Duration in 48 kHz frames for a TOC config number (RFC 6716 Table 2). */
static unsigned config_frames(unsigned config, unsigned nframes)
{
    static const unsigned silk_ms_x2[4] = { 20, 40, 80, 120 };  /* 10/20/40/60 ms */
    static const unsigned celt_ms_x2[4] = { 5, 10, 20, 40 };    /* 2.5/5/10/20 ms */
    unsigned ms_x2;
    if (config < 12)
        ms_x2 = silk_ms_x2[config & 3];
    else if (config < 16)
        ms_x2 = (config & 1) ? 40 : 20;                          /* 10/20 ms */
    else
        ms_x2 = celt_ms_x2[config & 3];
    return nframes * ms_x2 * 24;
}

static void emit_length(bytes_t *out, unsigned len)
{
    if (len < 252)
    {
        bytes_u8(out, len);
    } else
    {
        unsigned second = (len - 252) / 4;   /* rebuild (second*4)+first */
        unsigned first = len - second*4;     /* in 252..255 */
        bytes_u8(out, first);
        bytes_u8(out, second);
    }
}

/* Append one complete regular-framing Opus packet.  All frames use arbitrary
 * opaque payload bytes.  code 3 uses VBR iff the lengths differ. */
static void emit_regular(bytes_t *out, unsigned config, unsigned stereo,
    unsigned code, const unsigned *lens, unsigned nframes, unsigned trailing_pad)
{
    unsigned i;
    unsigned toc = (config << 3) | ((stereo ? 1u : 0u) << 2) | code;
    bytes_u8(out, toc);
    if (code == 3)
    {
        int vbr = 0;
        for (i = 1; i < nframes; i++)
            if (lens[i] != lens[0])
                vbr = 1;
        bytes_u8(out, (unsigned)((vbr ? 1 : 0) | (trailing_pad ? 2 : 0) | (nframes << 2)));
        if (trailing_pad)
            bytes_u8(out, trailing_pad);    /* 0..254 trailing padding bytes */
        if (vbr)
            for (i = 0; i + 1 < nframes; i++)
                emit_length(out, lens[i]);
    } else if (code == 2)
    {
        emit_length(out, lens[0]);
    }
    for (i = 0; i < nframes; i++)
    {
        unsigned k;
        for (k = 0; k < lens[i]; k++)
            bytes_u8(out, 0x80 + (int)i);
    }
    for (i = 0; i < trailing_pad; i++)
        bytes_u8(out, 0);
}

/* Append one self-delimited stream (Appendix B extra length) for code 0..3.
 * The extra length is the value described by the RFC: code 0/1 frame size,
 * code 2 second-frame size, CBR shared size, VBR last-frame size. */
static void emit_self_delimited(bytes_t *out, unsigned config, unsigned stereo,
    unsigned code, const unsigned *lens, unsigned nframes, unsigned extra_len,
    unsigned trailing_pad)
{
    unsigned i;
    unsigned toc = (config << 3) | ((stereo ? 1u : 0u) << 2) | code;
    bytes_u8(out, toc);
    if (code == 3)
    {
        int vbr = 0;
        for (i = 1; i < nframes; i++)
            if (lens[i] != lens[0])
                vbr = 1;
        bytes_u8(out, (unsigned)((vbr ? 1 : 0) | (trailing_pad ? 2 : 0) | (nframes << 2)));
        if (trailing_pad)
            bytes_u8(out, trailing_pad);
        if (vbr)
            for (i = 0; i + 1 < nframes; i++)
                emit_length(out, lens[i]);
    } else if (code == 2)
    {
        emit_length(out, lens[0]);
    }
    emit_length(out, extra_len);            /* Appendix B length, before data */
    for (i = 0; i < nframes; i++)
    {
        unsigned k;
        for (k = 0; k < lens[i]; k++)
            bytes_u8(out, 0x90 + (int)i);
    }
    for (i = 0; i < trailing_pad; i++)
        bytes_u8(out, 0);
}

/* ------------------------------------------------------------------ */
/* OpusHead construction.                                              */
/* ------------------------------------------------------------------ */
static void make_head_family0(unsigned char *h, unsigned channels, unsigned pre_skip)
{
    memset(h, 0, 19);
    memcpy(h, "OpusHead", 8);
    h[8] = 1;
    h[9] = (unsigned char)channels;
    h[10] = (unsigned char)(pre_skip & 255);
    h[11] = (unsigned char)(pre_skip >> 8);
    h[12] = 0x80; h[13] = 0xbb;     /* input sample rate 48000, little endian */
    h[18] = 0;
}

static int make_head_family255(unsigned char *h, unsigned channels, unsigned streams,
    unsigned coupled, const unsigned char *mapping, unsigned pre_skip)
{
    unsigned i, n = 21 + channels;
    memset(h, 0, n);
    memcpy(h, "OpusHead", 8);
    h[8] = 1;
    h[9] = (unsigned char)channels;
    h[10] = (unsigned char)(pre_skip & 255);
    h[11] = (unsigned char)(pre_skip >> 8);
    h[12] = 0x80; h[13] = 0xbb;
    h[18] = 255;
    h[19] = (unsigned char)streams;
    h[20] = (unsigned char)coupled;
    for (i = 0; i < channels; i++)
        h[21 + i] = mapping[i];
    return (int)n;
}

/* Mux a multi-stream packet with all streams carrying a code 0 packet. */
static int put_all_code0(MP4E_mux_t *mux, int track, unsigned streams, unsigned config,
    unsigned len, unsigned trailing_pad_each)
{
    bytes_t pkt = { 0, 0, 0 };
    unsigned s;
    int st;
    unsigned lens[1];
    lens[0] = len;
    for (s = 0; s < streams; s++)
    {
        if (s + 1 < streams)
            emit_self_delimited(&pkt, config, s & 1, 0, lens, 1, len, trailing_pad_each);
        else
            emit_regular(&pkt, config, s & 1, 0, lens, 1, trailing_pad_each);
    }
    st = MP4E_put_opus_packet(mux, track, pkt.data, (int)pkt.bytes);
    bytes_reset(&pkt);
    return st;
}

/* ------------------------------------------------------------------ */
/* framing cases                                                       */
/* ------------------------------------------------------------------ */

/* Single stream, every code 0..3 form, including a VBR code 3 with a
 * two-byte length and trailing padding.  The packet bytes must be stored
 * verbatim and the sample duration must be the real 48 kHz count. */
static int case_framing_modes(void)
{
    static const unsigned configs[5] = { 1, 2, 3, 5, 17 };
    static const unsigned codes[5] = { 0, 1, 2, 3, 3 };
    unsigned k;
    for (k = 0; k < 5; k++)
    {
        bytes_t w = { 0, 0, 0 };
        unsigned char head[32];
        MP4E_mux_t *mux;
        int track, st;
        bytes_t pkt = { 0, 0, 0 };
        unsigned lens[8];
        unsigned nframes = codes[k] == 3 ? 4 : (codes[k] == 1 || codes[k] == 2) ? 2 : 1;
        unsigned i;
        make_head_family0(head, 2, 0);
        bytes_reserve(&w, 1);
        mux = MP4E_open(0, 0, &w, store_write);
        TASK_CHECK(mux != NULL);
        track = MP4E_add_opus_track(mux, head, 19);
        TASK_CHECK(track == 0);

        for (i = 0; i < nframes; i++)
            lens[i] = 3;
        if (codes[k] == 1)
            lens[1] = lens[0] = 2;
        if (codes[k] == 3)
        {
            lens[0] = lens[1] = lens[2] = lens[3] = 2;   /* CBR */
            if (k == 4)
            {
                lens[0] = 300; lens[1] = 260; lens[2] = 20; lens[3] = 7; /* VBR */
            }
        }
        emit_regular(&pkt, configs[k], 1, codes[k], lens, nframes, k == 4 ? 3 : 0);
        st = MP4E_put_opus_packet(mux, track, pkt.data, (int)pkt.bytes);
        TASK_CHECK(st == MP4E_STATUS_OK);
        TASK_CHECK(MP4E_finish_opus(mux, track, 0) == MP4E_STATUS_OK);
        TASK_CHECK(MP4E_close(mux) == MP4E_STATUS_OK);
        {
            MP4D_demux_t d;
            unsigned fb, ts, du;
            MP4D_file_offset_t ofs;
            memset(&d, 0, sizeof(d));
            TASK_CHECK(MP4D_open(&d, store_read, &w, (int64_t)w.bytes) == 1);
            TASK_CHECK(d.track[0].sample_count == 1);
            TASK_CHECK(d.track[0].sample_entry == MP4D_SAMPLE_ENTRY_OPUS);
            ofs = MP4D_frame_offset(&d, 0, 0, &fb, &ts, &du);
            TASK_CHECK(ofs > 0);
            TASK_CHECK(fb == pkt.bytes);
            TASK_CHECK(!memcmp(w.data + ofs, pkt.data, pkt.bytes));
            TASK_CHECK(ts == 0);
            TASK_CHECK(du == config_frames(configs[k], nframes));
            MP4D_close(&d);
        }
        bytes_reset(&pkt);
        bytes_reset(&w);
    }
    return 0;
}

/* Multi-stream: N-1 self-delimited + one regular tail, differing TOC mono/
 * stereo bits, exact tail consumption.  A mismatched duration is rejected
 * and a corrected packet is still accepted afterwards. */
static int case_framing_multistream(void)
{
    bytes_t w = { 0, 0, 0 };
    unsigned char head[64];
    unsigned char mapping[4] = { 0, 2, 1, 3 };
    MP4E_mux_t *mux;
    int track, len, st;
    unsigned lens[2] = { 4, 6 };
    bytes_t pkt = { 0, 0, 0 };

    /* streams=3, coupled=1 -> 4 decoded channels, C=4 output channels. */
    len = make_head_family255(head, 4, 3, 1, mapping, 0);
    bytes_reserve(&w, 1);
    mux = MP4E_open(0, 0, &w, store_write);
    TASK_CHECK(mux != NULL);
    track = MP4E_add_opus_track(mux, head, len);
    TASK_CHECK(track == 0);

    /* 20 ms SILK (config 5) on every stream so durations agree; the
     * intermediate streams are self-delimited code 0, the tail is a
     * regular-framing code 3 with different per-stream lengths, to exercise
     * the differing TOC mono/stereo bits and boundary location. */
    emit_self_delimited(&pkt, 5, 0, 0, lens, 1, 4, 0);
    emit_self_delimited(&pkt, 5, 1, 0, lens + 1, 1, 6, 0);
    {
        unsigned l2[1] = { 9 };
        emit_regular(&pkt, 5, 1, 0, l2, 1, 0);
    }
    st = MP4E_put_opus_packet(mux, track, pkt.data, (int)pkt.bytes);
    TASK_CHECK(st == MP4E_STATUS_OK);
    TASK_CHECK(MP4E_finish_opus(mux, track, 0) == MP4E_STATUS_OK);
    TASK_CHECK(MP4E_close(mux) == MP4E_STATUS_OK);
    {
        MP4D_demux_t d;
        unsigned fb, du;
        memset(&d, 0, sizeof(d));
        TASK_CHECK(MP4D_open(&d, store_read, &w, (int64_t)w.bytes) == 1);
        TASK_CHECK(d.track[0].SampleDescription.audio.channelcount == 4);
        TASK_CHECK(MP4D_frame_offset(&d, 0, 0, &fb, NULL, &du) > 0);
        TASK_CHECK(du == 960);
        MP4D_close(&d);
    }
    bytes_reset(&pkt);
    bytes_reset(&w);

    /* Duration mismatch: stream 0 10 ms, tail 20 ms. */
    {
        bytes_t w2 = { 0, 0, 0 }, bad = { 0, 0, 0 };
        unsigned char h2[64];
        unsigned char m2[4] = { 0, 1, 0, 1 };
        MP4E_mux_t *m2mux;
        int t2, l2;
        unsigned l1[1] = { 1 };
        l2 = make_head_family255(h2, 4, 2, 0, m2, 0); /* N+M = 2, mapping 0/1 */
        bytes_reserve(&w2, 1);
        m2mux = MP4E_open(0, 0, &w2, store_write);
        TASK_CHECK(m2mux != NULL);
        t2 = MP4E_add_opus_track(m2mux, h2, l2);
        TASK_CHECK(t2 == 0);
        emit_self_delimited(&bad, 4, 0, 0, l1, 1, 1, 0);   /* 10 ms */
        emit_regular(&bad, 5, 0, 0, l1, 1, 0);             /* 20 ms */
        st = MP4E_put_opus_packet(m2mux, t2, bad.data, (int)bad.bytes);
        TASK_CHECK(st != MP4E_STATUS_OK);
        bytes_reset(&bad);
        emit_self_delimited(&bad, 5, 0, 0, l1, 1, 1, 0);   /* both 20 ms */
        emit_regular(&bad, 5, 0, 0, l1, 1, 0);
        st = MP4E_put_opus_packet(m2mux, t2, bad.data, (int)bad.bytes);
        TASK_CHECK(st == MP4E_STATUS_OK);
        TASK_CHECK(MP4E_finish_opus(m2mux, t2, 0) == MP4E_STATUS_OK);
        TASK_CHECK(MP4E_close(m2mux) == MP4E_STATUS_OK);
        bytes_reset(&bad);
        bytes_reset(&w2);
    }
    return 0;
}

/* Malformed framing and the legacy raw-sample entry point. */
static int case_framing_rejects(void)
{
    bytes_t w = { 0, 0, 0 };
    unsigned char head[32];
    MP4E_mux_t *mux;
    int track, st;
    make_head_family0(head, 1, 0);
    bytes_reserve(&w, 1);
    mux = MP4E_open(0, 0, &w, store_write);
    TASK_CHECK(mux != NULL);
    track = MP4E_add_opus_track(mux, head, 19);
    TASK_CHECK(track == 0);

    /* Old raw-sample API must refuse an Opus track. */
    st = MP4E_put_sample(mux, track, "raw", 3, 480, MP4E_SAMPLE_DEFAULT);
    TASK_CHECK(st != MP4E_STATUS_OK);

    /* Code 1 with an odd payload is invalid [R3]. */
    {
        unsigned char p[2] = { 0x01, 0x00 };
        TASK_CHECK(MP4E_put_opus_packet(mux, track, p, 2) != MP4E_STATUS_OK);
    }
    /* The single (last) stream must fit its own header: code 2 declaring a
     * 300-byte first frame while only one byte is available [R4]. */
    {
        unsigned char p[3] = { (unsigned char)((5 << 3) | 2), 252, 12 }; /* N1 = 12*4+252 = 300 */
        TASK_CHECK(MP4E_put_opus_packet(mux, track, p, 3) != MP4E_STATUS_OK);
    }
    /* A code 3 CBR whose remaining bytes are not a multiple of M [R6]:
     * M=2, only one frame payload byte left. */
    {
        unsigned char p[5] = { (unsigned char)((5 << 3) | 3), 8, 5, 6, 7 }; /* frame cnt byte M=2, R=3 */
        TASK_CHECK(MP4E_put_opus_packet(mux, track, p, 5) != MP4E_STATUS_OK);
    }
    /* Zero-byte frame is legal. */
    {
        unsigned l[1] = { 0 };
        bytes_t p = { 0, 0, 0 };
        emit_regular(&p, 5, 0, 0, l, 1, 0);
        st = MP4E_put_opus_packet(mux, track, p.data, (int)p.bytes);
        TASK_CHECK(st == MP4E_STATUS_OK);
        bytes_reset(&p);
    }
    TASK_CHECK(MP4E_finish_opus(mux, track, 0) == MP4E_STATUS_OK);
    TASK_CHECK(MP4E_close(mux) == MP4E_STATUS_OK);
    bytes_reset(&w);

    /* Fragmented mode is rejected. */
    {
        bytes_t w2 = { 0, 0, 0 };
        MP4E_mux_t *fm;
        bytes_reserve(&w2, 1);
        fm = MP4E_open(0, 1, &w2, store_write);
        TASK_CHECK(fm != NULL);
        TASK_CHECK(MP4E_add_opus_track(fm, head, 19) != 0);
        MP4E_close(fm);
        bytes_reset(&w2);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* container cases                                                     */
/* ------------------------------------------------------------------ */

/* Box layout of the contract's example: streams=4, coupled=2, C=7,
 * mapping {5,0,255,3,1,4,5}; sample entry 6 channels, dOps 7. */
static int case_container_boxes(void)
{
    bytes_t w = { 0, 0, 0 };
    unsigned char head[64];
    unsigned char mapping[7] = { 5, 0, 255, 3, 1, 4, 5 };
    MP4E_mux_t *mux;
    int track, len;
    unsigned total = 0;
    static const unsigned cfg[5] = { 16, 5, 11, 16, 5 }; /* 2.5 / 20 / 60 / 2.5 / 20 ms */
    unsigned preskip = 312, endtrim = 480;
    unsigned i;

    len = make_head_family255(head, 7, 4, 2, mapping, preskip);
    bytes_reserve(&w, 1);
    mux = MP4E_open(0, 0, &w, store_write);
    TASK_CHECK(mux != NULL);
    track = MP4E_add_opus_track(mux, head, len);
    TASK_CHECK(track == 0);
    for (i = 0; i < 5; i++)
    {
        unsigned lens[1] = { 5 };
        unsigned nf = 1;
        TASK_CHECK(put_all_code0(mux, track, 4, cfg[i], lens[0], 0) == MP4E_STATUS_OK);
        total += config_frames(cfg[i], nf);
    }
    TASK_CHECK(MP4E_finish_opus(mux, track, endtrim) == MP4E_STATUS_OK);
    TASK_CHECK(MP4E_close(mux) == MP4E_STATUS_OK);

    {
        size_t stbl_pb, pl, pb;
        const char *p_stbl[] = { "moov", "trak", "mdia", "minf", "stbl" };
        size_t stbl = find_boxes(w.data, 0, w.bytes, p_stbl, 5, &stbl_pb);
        TASK_CHECK(stbl != 0);

        /* stsd: one Opus entry, channelcount = streams + coupled = 6. */
        {
            size_t o = find_one(w.data, stbl, stbl + stbl_pb, "stsd", &pl, &pb);
            TASK_CHECK(o != 0);
            /* payload[0..3] version/flags, [4..7] entry_count */
            TASK_CHECK(rd32(w.data + pl) == 0);
            TASK_CHECK(rd32(w.data + pl + 4) == 1);
            pl += 8;
            TASK_CHECK(!memcmp(w.data + pl + 4, "Opus", 4));
            /* AudioSampleEntry channelcount is at child payload offset 16. */
            TASK_CHECK(rd16(w.data + pl + 8 + 16) == 6);
            TASK_CHECK(rd32(w.data + pl + 8 + 24) == (48000u << 16));
        }
        /* exactly one dOps, nested inside the Opus sample entry */
        {
            size_t entry_pl, entry_pb, o1, o2;
            /* locate the Opus child inside stsd */
            size_t stsd = find_one(w.data, stbl, stbl + stbl_pb, "stsd", &entry_pl, &entry_pb);
            TASK_CHECK(stsd != 0);
            o1 = find_one(w.data, entry_pl + 8, entry_pl + entry_pb, "Opus", NULL, NULL);
            TASK_CHECK(o1 != 0);
            o2 = o1 + rd32(w.data + o1);
            TASK_CHECK(find_one(w.data, o1 + 8 + 28, o2, "dOps", &pl, &pb) != 0);
            TASK_CHECK(o1 != 0);
            TASK_CHECK(pb == 20);                    /* 1+1+2+4+2+1+2+7 */
            TASK_CHECK(w.data[pl] == 0);             /* version 0 */
            TASK_CHECK(w.data[pl + 1] == 7);         /* OutputChannelCount */
            TASK_CHECK(rd16(w.data + pl + 2) == 312);/* PreSkip preserved */
            TASK_CHECK(rd32(w.data + pl + 4) == 48000);
            TASK_CHECK(w.data[pl + 10] == 255);      /* family */
            TASK_CHECK(w.data[pl + 11] == 4);        /* streams */
            TASK_CHECK(w.data[pl + 12] == 2);        /* coupled */
            TASK_CHECK(!memcmp(w.data + pl + 13, mapping, 7));
            TASK_CHECK(find_one(w.data, pl + pb, o2, "dOps", NULL, NULL) == 0);
        }
        /* no mp4a / esds */
        TASK_CHECK(find_one(w.data, stbl, stbl + stbl_pb, "mp4a", NULL, NULL) == 0);
        TASK_CHECK(find_one(w.data, stbl, stbl + stbl_pb, "esds", NULL, NULL) == 0);
        /* all samples are sync samples: no stss */
        TASK_CHECK(find_one(w.data, stbl, stbl + stbl_pb, "stss", NULL, NULL) == 0);
        /* roll groups present and mapped */
        TASK_CHECK(find_one(w.data, stbl, stbl + stbl_pb, "sgpd", NULL, NULL) != 0);
        TASK_CHECK(find_one(w.data, stbl, stbl + stbl_pb, "sbgp", NULL, NULL) != 0);

        /* edit list: media_time preskip, segment = raw - preskip - endtrim */
        {
            const char *p_elst[] = { "moov", "trak", "edts", "elst" };
            size_t o = find_boxes(w.data, 0, w.bytes, p_elst, 4, &pb);
            pl = o;
            TASK_CHECK(o != 0);
            TASK_CHECK(pb >= 20);
            TASK_CHECK(rd32(w.data + pl) == 0);       /* v0 */
            TASK_CHECK(rd32(w.data + pl + 4) == 1);   /* one entry */
            TASK_CHECK(rd32(w.data + pl + 8) == total - preskip - endtrim);
            TASK_CHECK(rd32(w.data + pl + 12) == preskip);
            TASK_CHECK(rd16(w.data + pl + 16) == 1);  /* rate 1.0 */
        }
        /* movie timescale 48000 */
        {
            const char *p_mvhd[] = { "moov", "mvhd" };
            size_t o = find_boxes(w.data, 0, w.bytes, p_mvhd, 2, &pb);
            pl = o;
            TASK_CHECK(o != 0);
            TASK_CHECK(rd32(w.data + pl + 12) == 48000);
        }
        /* ftyp advertises iso2 */
        {
            /* ftyp is the very first box, at file offset 0. */
            TASK_CHECK(rd32(w.data) == 24 && !memcmp(w.data + 4, "ftyp", 4));
            pl = 8; pb = 16;
            TASK_CHECK(!memcmp(w.data + pl + 12, "iso2", 4));
        }
    }
    bytes_reset(&w);
    return 0;
}

/* Roll distance must use real packet durations: 20/60/20/20 ms. */
static int case_container_roll(void)
{
    bytes_t w = { 0, 0, 0 };
    unsigned char head[32];
    MP4E_mux_t *mux;
    int track;
    static const unsigned cfg[4] = { 5, 11, 5, 5 };  /* 960, 2880, 960, 960 frames */
    unsigned i;
    make_head_family0(head, 1, 0);
    bytes_reserve(&w, 1);
    mux = MP4E_open(0, 0, &w, store_write);
    TASK_CHECK(mux != NULL);
    track = MP4E_add_opus_track(mux, head, 19);
    TASK_CHECK(track == 0);
    for (i = 0; i < 4; i++)
    {
        unsigned lens[1] = { 4 };
        TASK_CHECK(put_all_code0(mux, track, 1, cfg[i], lens[0], 0) == MP4E_STATUS_OK);
    }
    TASK_CHECK(MP4E_finish_opus(mux, track, 0) == MP4E_STATUS_OK);
    TASK_CHECK(MP4E_close(mux) == MP4E_STATUS_OK);
    {
        const char *p_stbl[] = { "moov", "trak", "mdia", "minf", "stbl" };
        size_t stbl_pb, pl, pb;
        size_t stbl = find_boxes(w.data, 0, w.bytes, p_stbl, 5, &stbl_pb);
        TASK_CHECK(stbl != 0);
        {
            size_t o = find_one(w.data, stbl, stbl + stbl_pb, "sgpd", &pl, &pb);
            unsigned desc_count, d0, d1;
            TASK_CHECK(o != 0);
            TASK_CHECK(rd32(w.data + pl) == 0x01000000); /* version 1 */
            TASK_CHECK(!memcmp(w.data + pl + 4, "roll", 4));
            TASK_CHECK(rd32(w.data + pl + 8) == 2);      /* default_length (u32 in v1) */
            desc_count = rd32(w.data + pl + 12);
            /* distances: -1, -2, -2, -2 -> two distinct values */
            TASK_CHECK(desc_count == 2);
            d0 = rd16(w.data + pl + 16);
            d1 = rd16(w.data + pl + 18);
            TASK_CHECK(d0 == 0xffff); /* -1 */
            TASK_CHECK(d1 == 0xfffe); /* -2 */
        }
        {
            size_t o = find_one(w.data, stbl, stbl + stbl_pb, "sbgp", &pl, &pb);
            TASK_CHECK(o != 0);
            TASK_CHECK(!memcmp(w.data + pl + 4, "roll", 4));
            TASK_CHECK(rd32(w.data + pl + 8) == 2);  /* two runs */
            /* run 1: one sample, description 1; run 2: three samples, desc 2 */
            TASK_CHECK(rd32(w.data + pl + 12) == 1);
            TASK_CHECK(rd32(w.data + pl + 16) == 1);
            TASK_CHECK(rd32(w.data + pl + 20) == 3);
            TASK_CHECK(rd32(w.data + pl + 24) == 2);
        }
    }
    bytes_reset(&w);
    return 0;
}

/* Sequential mode: ordered output, byte preservation, invalid packet does
 * not disturb the pending sample. */
static int case_container_sequential(void)
{
    bytes_t w = { 0, 0, 0 };
    unsigned char head[32];
    MP4E_mux_t *mux;
    int track;
    unsigned lens[1] = { 4 };
    make_head_family0(head, 2, 0);
    bytes_reserve(&w, 1);
    mux = MP4E_open(1, 0, &w, store_write);
    TASK_CHECK(mux != NULL);
    track = MP4E_add_opus_track(mux, head, 19);
    TASK_CHECK(track == 0);
    TASK_CHECK(put_all_code0(mux, track, 1, 5, lens[0], 0) == MP4E_STATUS_OK);
    TASK_CHECK(put_all_code0(mux, track, 1, 5, lens[0], 0) == MP4E_STATUS_OK);
    {
        unsigned char bad[2] = { 0x01, 0x00 };  /* code 1, odd payload */
        TASK_CHECK(MP4E_put_opus_packet(mux, track, bad, 2) != MP4E_STATUS_OK);
    }
    TASK_CHECK(put_all_code0(mux, track, 1, 5, lens[0], 0) == MP4E_STATUS_OK);
    TASK_CHECK(MP4E_finish_opus(mux, track, 0) == MP4E_STATUS_OK);
    TASK_CHECK(MP4E_close(mux) == MP4E_STATUS_OK);
    {
        MP4D_demux_t d;
        unsigned k, fb, ts, du;
        MP4D_file_offset_t ofs;
        memset(&d, 0, sizeof(d));
        TASK_CHECK(MP4D_open(&d, store_read, &w, (int64_t)w.bytes) == 1);
        TASK_CHECK(d.track[0].sample_count == 3);
        for (k = 0; k < 3; k++)
        {
            ofs = MP4D_frame_offset(&d, 0, k, &fb, &ts, &du);
            TASK_CHECK(ofs > 0);
            TASK_CHECK(du == 960);
            TASK_CHECK(ts == k*960);
        }
        MP4D_close(&d);
    }

    /* The rejected packet must leave no trace: a muxer that never saw it
     * produces byte-identical output. */
    {
        bytes_t w2 = { 0, 0, 0 };
        unsigned char h2[32];
        MP4E_mux_t *m2;
        make_head_family0(h2, 2, 0);
        bytes_reserve(&w2, 1);
        m2 = MP4E_open(1, 0, &w2, store_write);
        TASK_CHECK(m2 != NULL);
        TASK_CHECK(MP4E_add_opus_track(m2, h2, 19) == 0);
        TASK_CHECK(put_all_code0(m2, 0, 1, 5, lens[0], 0) == MP4E_STATUS_OK);
        TASK_CHECK(put_all_code0(m2, 0, 1, 5, lens[0], 0) == MP4E_STATUS_OK);
        TASK_CHECK(put_all_code0(m2, 0, 1, 5, lens[0], 0) == MP4E_STATUS_OK);
        TASK_CHECK(MP4E_finish_opus(m2, 0, 0) == MP4E_STATUS_OK);
        TASK_CHECK(MP4E_close(m2) == MP4E_STATUS_OK);
        TASK_CHECK(w2.bytes == w.bytes && !memcmp(w.data, w2.data, w.bytes));
        bytes_reset(&w2);
    }
    bytes_reset(&w);
    return 0;
}

/* finish() constraints, sealed-track behavior, close without finish. */
static int case_container_finish(void)
{
    bytes_t w = { 0, 0, 0 };
    unsigned char head[32];
    MP4E_mux_t *mux;
    int track;
    unsigned lens[1] = { 4 };
    make_head_family0(head, 1, 100);
    bytes_reserve(&w, 1);
    mux = MP4E_open(0, 0, &w, store_write);
    TASK_CHECK(mux != NULL);
    track = MP4E_add_opus_track(mux, head, 19);
    TASK_CHECK(track == 0);
    TASK_CHECK(MP4E_finish_opus(mux, track, 0) != MP4E_STATUS_OK); /* no packets */
    TASK_CHECK(put_all_code0(mux, track, 1, 5, lens[0], 0) == MP4E_STATUS_OK); /* 960 */
    TASK_CHECK(MP4E_finish_opus(mux, track, 960) != MP4E_STATUS_OK); /* >= last duration */
    TASK_CHECK(MP4E_finish_opus(mux, track, 900) != MP4E_STATUS_OK); /* total < pre_skip+trim */
    TASK_CHECK(MP4E_finish_opus(mux, track, 500) == MP4E_STATUS_OK); /* 960 >= 600 */
    TASK_CHECK(MP4E_finish_opus(mux, track, 0) != MP4E_STATUS_OK);   /* not twice */
    TASK_CHECK(put_all_code0(mux, track, 1, 5, lens[0], 0) != MP4E_STATUS_OK);
    TASK_CHECK(MP4E_close(mux) == MP4E_STATUS_OK);

    /* Close without finish fails but still releases resources. */
    {
        bytes_t w2 = { 0, 0, 0 };
        unsigned char h2[32];
        MP4E_mux_t *m2;
        make_head_family0(h2, 1, 0);
        bytes_reserve(&w2, 1);
        m2 = MP4E_open(0, 0, &w2, store_write);
        TASK_CHECK(m2 != NULL);
        TASK_CHECK(MP4E_add_opus_track(m2, h2, 19) == 0);
        TASK_CHECK(MP4E_close(m2) != MP4E_STATUS_OK);
        bytes_reset(&w2);
    }
    bytes_reset(&w);
    return 0;
}

/* ------------------------------------------------------------------ */
/* demux cases                                                         */
/* ------------------------------------------------------------------ */

/* Variable packet lengths, mid-list edit list and end trim round trip. */
static int case_demux_trim(void)
{
    bytes_t w = { 0, 0, 0 };
    unsigned char head[32];
    MP4E_mux_t *mux;
    int track;
    static const unsigned cfg[5] = { 16, 5, 11, 5, 16 };  /* 120, 960, 2880, 960, 120 */
    unsigned total = 0, i;
    make_head_family0(head, 2, 312);
    bytes_reserve(&w, 1);
    mux = MP4E_open(0, 0, &w, store_write);
    TASK_CHECK(mux != NULL);
    track = MP4E_add_opus_track(mux, head, 19);
    TASK_CHECK(track == 0);
    for (i = 0; i < 5; i++)
    {
        unsigned lens[1] = { 6 };
        TASK_CHECK(put_all_code0(mux, track, 1, cfg[i], lens[0], 0) == MP4E_STATUS_OK);
        total += config_frames(cfg[i], 1);
    }
    TASK_CHECK(total == 120 + 960 + 2880 + 960 + 120);
    TASK_CHECK(MP4E_finish_opus(mux, track, 100) == MP4E_STATUS_OK);
    TASK_CHECK(MP4E_close(mux) == MP4E_STATUS_OK);
    {
        MP4D_demux_t d;
        unsigned k, fb, ts, du, expect_ts = 0;
        MP4D_file_offset_t ofs;
        memset(&d, 0, sizeof(d));
        TASK_CHECK(MP4D_open(&d, store_read, &w, (int64_t)w.bytes) == 1);
        TASK_CHECK(d.track[0].sample_entry == MP4D_SAMPLE_ENTRY_OPUS);
        TASK_CHECK(d.track[0].opus_trim_start == 312);
        TASK_CHECK(d.track[0].opus_trim_end == 100);
        TASK_CHECK(d.track[0].duration_lo == total);
        TASK_CHECK(d.track[0].sample_count == 5);
        for (k = 0; k < 5; k++)
        {
            ofs = MP4D_frame_offset(&d, 0, k, &fb, &ts, &du);
            TASK_CHECK(ofs > 0);
            TASK_CHECK(ts == expect_ts);
            TASK_CHECK(du == config_frames(cfg[k], 1));
            expect_ts += du;
        }
        MP4D_close(&d);
    }
    bytes_reset(&w);
    return 0;
}

/* Caller receives a copy of a reconstructed OpusHead from a multi-stream file. */
static int case_demux_head_copy(void)
{
    bytes_t w = { 0, 0, 0 };
    unsigned char head[64];
    unsigned char mapping[6] = { 0, 1, 255, 2, 3, 4 };
    MP4E_mux_t *mux;
    int track, len;
    unsigned lens[1] = { 4 };
    len = make_head_family255(head, 6, 3, 2, mapping, 400);
    bytes_reserve(&w, 1);
    mux = MP4E_open(0, 0, &w, store_write);
    TASK_CHECK(mux != NULL);
    track = MP4E_add_opus_track(mux, head, len);
    TASK_CHECK(track == 0);
    TASK_CHECK(put_all_code0(mux, track, 3, 5, lens[0], 0) == MP4E_STATUS_OK);
    TASK_CHECK(MP4E_finish_opus(mux, track, 0) == MP4E_STATUS_OK);
    TASK_CHECK(MP4E_close(mux) == MP4E_STATUS_OK);
    {
        MP4D_demux_t d;
        memset(&d, 0, sizeof(d));
        TASK_CHECK(MP4D_open(&d, store_read, &w, (int64_t)w.bytes) == 1);
        TASK_CHECK(d.track[0].dsi_bytes == 21u + 6u);
        TASK_CHECK(!memcmp(d.track[0].dsi, "OpusHead", 8));
        TASK_CHECK(d.track[0].dsi[8] == 1);
        TASK_CHECK(d.track[0].dsi[9] == 6);
        TASK_CHECK(d.track[0].dsi[18] == 255);
        TASK_CHECK(d.track[0].dsi[19] == 3);
        TASK_CHECK(d.track[0].dsi[20] == 2);
        TASK_CHECK(!memcmp(d.track[0].dsi + 21, mapping, 6));
        MP4D_close(&d);
    }
    bytes_reset(&w);
    return 0;
}

/* Bad OpusHead inputs must not leave a half track behind. */
static int case_demux_head_rejects(void)
{
    bytes_t w = { 0, 0, 0 };
    unsigned char head[64];
    MP4E_mux_t *mux;
    int track;
    bytes_reserve(&w, 1);
    mux = MP4E_open(0, 0, &w, store_write);
    TASK_CHECK(mux != NULL);
    memset(head, 0, 19);
    TASK_CHECK(MP4E_add_opus_track(mux, head, 19) != 0);           /* magic */
    make_head_family0(head, 1, 0);
    head[8] = 2;
    TASK_CHECK(MP4E_add_opus_track(mux, head, 19) != 0);           /* version */
    make_head_family0(head, 1, 0);
    head[18] = 1;
    TASK_CHECK(MP4E_add_opus_track(mux, head, 19) != 0);           /* family 1 */
    make_head_family0(head, 1, 0);
    TASK_CHECK(MP4E_add_opus_track(mux, head, 20) != 0);           /* length */
    make_head_family255(head, 4, 2, 1, (const unsigned char *)"\0\1\2\3", 0);
    TASK_CHECK(MP4E_add_opus_track(mux, head, 21 + 4 - 1) != 0);   /* truncated */
    /* A valid header still lands at track 0: no half track was left. */
    make_head_family0(head, 1, 0);
    track = MP4E_add_opus_track(mux, head, 19);
    TASK_CHECK(track == 0);
    TASK_CHECK(MP4E_close(mux) != MP4E_STATUS_OK);                 /* unfinished */
    bytes_reset(&w);
    return 0;
}

/* Corrupt containers must fail to open; MP4D_close must be safe after it. */
static int case_demux_rejects(void)
{
    static const char *const p_dops_path[] = { "moov", "trak", "mdia", "minf", "stbl" };
    bytes_t w = { 0, 0, 0 };
    unsigned char head[32];
    MP4E_mux_t *mux;
    int track;
    unsigned lens[1] = { 4 };
    make_head_family0(head, 1, 0);
    bytes_reserve(&w, 1);
    mux = MP4E_open(0, 0, &w, store_write);
    TASK_CHECK(mux != NULL);
    track = MP4E_add_opus_track(mux, head, 19);
    TASK_CHECK(track == 0);
    TASK_CHECK(put_all_code0(mux, track, 1, 5, lens[0], 0) == MP4E_STATUS_OK);
    TASK_CHECK(MP4E_finish_opus(mux, track, 0) == MP4E_STATUS_OK);
    TASK_CHECK(MP4E_close(mux) == MP4E_STATUS_OK);

    /* Locate the dOps box and corrupt its version byte. */
    {
        size_t stbl_pb, pl, pb;
        size_t stbl = find_boxes(w.data, 0, w.bytes, p_dops_path, 5, &stbl_pb);
        size_t stsd_pl, stsd_pb, opus_off, o;
        TASK_CHECK(stbl != 0);
        TASK_CHECK(find_one(w.data, stbl, stbl + stbl_pb, "stsd", &stsd_pl, &stsd_pb) != 0);
        opus_off = find_one(w.data, stsd_pl + 8, stsd_pl + stsd_pb, "Opus", NULL, NULL);
        TASK_CHECK(opus_off != 0);
        o = find_one(w.data, opus_off + 8 + 28, opus_off + rd32(w.data + opus_off), "dOps", &pl, &pb);
        TASK_CHECK(o != 0);
        /* Truncate the dOps box's declared size to drop its last mapping /
         * output fields; open must reject a truncated descriptor. */
        w.data[o + 3] = (unsigned char)(8 + 3);
        w.data[pl] = 0;   /* version is fine, the payload is too short */
    }
    {
        MP4D_demux_t d;
        memset(&d, 0, sizeof(d));
        TASK_CHECK(MP4D_open(&d, store_read, &w, (int64_t)w.bytes) == 0);
        MP4D_close(&d);
    }
    bytes_reset(&w);

    /* A file without a recognizable dOps (fourcc renamed) fails. */
    {
        bytes_t w2 = { 0, 0, 0 };
        MP4E_mux_t *m2;
        unsigned char h2[32];
        size_t stbl_pb, stsd_pl, stsd_pb, opus_off, dops_off, pl2, pb2;
        const char *p_stbl2[] = { "moov", "trak", "mdia", "minf", "stbl" };
        make_head_family0(h2, 1, 0);
        bytes_reserve(&w2, 1);
        m2 = MP4E_open(0, 0, &w2, store_write);
        TASK_CHECK(m2 != NULL);
        TASK_CHECK(MP4E_add_opus_track(m2, h2, 19) == 0);
        TASK_CHECK(put_all_code0(m2, 0, 1, 5, lens[0], 0) == MP4E_STATUS_OK);
        TASK_CHECK(MP4E_finish_opus(m2, 0, 0) == MP4E_STATUS_OK);
        TASK_CHECK(MP4E_close(m2) == MP4E_STATUS_OK);
        {
            size_t stbl = find_boxes(w2.data, 0, w2.bytes, p_stbl2, 5, &stbl_pb);
            TASK_CHECK(stbl != 0);
            TASK_CHECK(find_one(w2.data, stbl, stbl + stbl_pb, "stsd", &stsd_pl, &stsd_pb) != 0);
            opus_off = find_one(w2.data, stsd_pl + 8, stsd_pl + stsd_pb, "Opus", NULL, NULL);
            TASK_CHECK(opus_off != 0);
            dops_off = find_one(w2.data, opus_off + 8 + 28, opus_off + rd32(w2.data + opus_off), "dOps", &pl2, &pb2);
            TASK_CHECK(dops_off != 0);
            memcpy(w2.data + dops_off + 4, "dOpX", 4);   /* now unknown: dOps missing */
            {
                MP4D_demux_t d;
                memset(&d, 0, sizeof(d));
                TASK_CHECK(MP4D_open(&d, store_read, &w2, (int64_t)w2.bytes) == 0);
                MP4D_close(&d);
            }
            /* Truncating right before the dOps box also fails (dOps missing). */
            w2.bytes = dops_off;
            {
                MP4D_demux_t d;
                memset(&d, 0, sizeof(d));
                TASK_CHECK(MP4D_open(&d, store_read, &w2, (int64_t)w2.bytes) == 0);
                MP4D_close(&d);
            }
        }
        bytes_reset(&w2);
    }
    return 0;
}

/* A file assembled independently of the muxer, with a non-minimp4 box order:
 * edts before mdhd/stts, an unknown box interleaved, dOps in a hand-built
 * Opus sample entry. */
static void put_box(bytes_t *b, const char *type, const unsigned char *payload, size_t n)
{
    unsigned char hdr[8];
    unsigned size = (unsigned)(n + 8);
    hdr[0] = (unsigned char)(size >> 24); hdr[1] = (unsigned char)(size >> 16);
    hdr[2] = (unsigned char)(size >> 8);  hdr[3] = (unsigned char)size;
    memcpy(hdr + 4, type, 4);
    bytes_put(b, hdr, 8);
    bytes_put(b, payload, n);
}

static int case_demux_independent(void)
{
    bytes_t f = { 0, 0, 0 };
    unsigned preskip = 200, endtrim = 50;
    unsigned durs[3] = { 960, 2880, 960 };
    unsigned total = durs[0] + durs[1] + durs[2];
    size_t packet_offset;

    /* ftyp */
    {
        unsigned char ftyp[24];
        memset(ftyp, 0, sizeof(ftyp));
        memcpy(ftyp + 0, "mp42", 4);
        memcpy(ftyp + 8, "mp42", 4);
        memcpy(ftyp + 12, "isom", 4);
        memcpy(ftyp + 16, "iso2", 4);
        put_box(&f, "ftyp", ftyp, 24);
    }

    /* mdat: three code 0 packets, 4 payload bytes each (config 5..11). */
    packet_offset = f.bytes + 8;
    {
        bytes_t mdat = { 0, 0, 0 };
        static const unsigned configs[3] = { 5, 11, 5 };
        unsigned k;
        for (k = 0; k < 3; k++)
        {
            unsigned l[1] = { 4 };
            emit_regular(&mdat, configs[k], 0, 0, l, 1, 0);
        }
        put_box(&f, "mdat", mdat.data, mdat.bytes);
        bytes_reset(&mdat);
    }

    /* moov */
    {
        bytes_t moov = { 0, 0, 0 };
        unsigned char mvhd[100];
        memset(mvhd, 0, sizeof(mvhd));
        mvhd[14] = 0xbb; mvhd[15] = 0x80; /* timescale 48000 at payload offset 12..15 */
        put_box(&moov, "mvhd", mvhd, sizeof(mvhd));
        put_box(&moov, "free", (const unsigned char *)"\0\0\0\0\0\0\0\0", 8);

        {
            bytes_t trak = { 0, 0, 0 };
            unsigned char tkhd[84];
            memset(tkhd, 0, sizeof(tkhd));
            put_box(&trak, "tkhd", tkhd, sizeof(tkhd));

            /* edts/elst BEFORE mdia, and an unknown box after it. */
            {
                unsigned char elst[20];
                unsigned seg = total - preskip - endtrim;
                memset(elst, 0, sizeof(elst));
                /* layout: [vflags 4][count 4][seg 4][media_time 4][rate 4] */
                elst[7] = 1;                                  /* entry_count */
                elst[8] = (unsigned char)(seg >> 24);
                elst[9] = (unsigned char)(seg >> 16);
                elst[10] = (unsigned char)(seg >> 8);
                elst[11] = (unsigned char)seg;
                elst[15] = (unsigned char)preskip;            /* media_time */
                elst[17] = 1;                                 /* media_rate_integer 1, fraction 0 */
                {
                    bytes_t edts = { 0, 0, 0 };
                    put_box(&edts, "elst", elst, 20);
                    put_box(&trak, "edts", edts.data, edts.bytes);
                    bytes_reset(&edts);
                }
            }
            put_box(&trak, "zzzz", (const unsigned char *)"\1\2\3\4", 4); /* unknown, skipped */

            {
                bytes_t mdia = { 0, 0, 0 };
                unsigned char mdhd[32];
                memset(mdhd, 0, sizeof(mdhd));
                mdhd[14] = 0xbb; mdhd[15] = 0x80;       /* timescale 48000 */
                mdhd[16] = (unsigned char)(total >> 24);
                mdhd[17] = (unsigned char)(total >> 16);
                mdhd[18] = (unsigned char)(total >> 8);
                mdhd[19] = (unsigned char)total;
                mdhd[21] = 0x55;                       /* language 'und' */
                put_box(&mdia, "mdhd", mdhd, sizeof(mdhd));
                {
                    unsigned char hdlr[24];
                    memset(hdlr, 0, sizeof(hdlr));
                    memcpy(hdlr + 4, "soun", 4);
                    put_box(&mdia, "hdlr", hdlr, sizeof(hdlr));
                }
                {
                    bytes_t minf = { 0, 0, 0 }, stbl = { 0, 0, 0 };
                    unsigned char smhd[8] = { 0 };
                    put_box(&minf, "smhd", smhd, sizeof(smhd));
                    {
                        bytes_t stsd = { 0, 0, 0 };
                        unsigned char ent[8];
                        memset(ent, 0, 8);
                        ent[7] = 1;                     /* entry_count 1 */
                        bytes_put(&stsd, ent, 8);       /* version/flags + entry_count */
                        {
                            unsigned char ae[28];
                            memset(ae, 0, sizeof(ae));
                            ae[7] = 1;                      /* data_reference_index */
                            ae[16] = 2; ae[17] = 0;         /* channelcount 2 (N+M) */
                            ae[18] = 16;                    /* samplesize */
                            ae[24] = 0xbb; ae[25] = 0x80;   /* samplerate 48000 << 16 */
                            {
                                unsigned char dops[15];
                                memset(dops, 0, sizeof(dops));
                                dops[0] = 0;                /* dOps version 0 */
                                dops[1] = 2;                /* output channel count */
                                dops[2] = (unsigned char)(preskip & 255);
                                dops[3] = (unsigned char)(preskip >> 8);
                                dops[6] = 0xbb; dops[7] = 0x80; /* input rate 48000 */
                                dops[10] = 255;             /* family */
                                dops[11] = 1;               /* streams */
                                dops[12] = 1;               /* coupled */
                                dops[13] = 0; dops[14] = 1; /* mapping */
                                {
                                    bytes_t entry = { 0, 0, 0 };
                                    unsigned char base[28];
                                    memcpy(base, ae, 28);
                                    bytes_put(&entry, "    ", 4); /* replaced below */
                                    bytes_reset(&entry);
                                    {
                                        /* Opus box: 8-byte header + ae + dOps box */
                                        size_t entry_size = 8 + 28 + (8 + 15);
                                        unsigned char hdr[8];
                                        hdr[0] = (unsigned char)(entry_size >> 24);
                                        hdr[1] = (unsigned char)(entry_size >> 16);
                                        hdr[2] = (unsigned char)(entry_size >> 8);
                                        hdr[3] = (unsigned char)entry_size;
                                        memcpy(hdr + 4, "Opus", 4);
                                        bytes_put(&stsd, hdr, 8);
                                        bytes_put(&stsd, ae, 28);
                                        put_box(&stsd, "dOps", dops, 15);
                                    }
                                }
                            }
                        }
                        put_box(&stbl, "stsd", stsd.data, stsd.bytes);
                        bytes_reset(&stsd);
                    }
                    /* stts: three one-sample entries with the raw durations */
                    {
                        unsigned char stts[4 + 4 + 3*8];
                        memset(stts, 0, sizeof(stts));
                        stts[7] = 3;                        /* entry_count */
                        /* entry 0: count 1 (idx 8..11), duration 960 (idx 12..15) */
                        stts[11] = 1; stts[14] = 0x03; stts[15] = 0xc0;
                        /* entry 1: count 1 (16..19), duration 2880 (20..23) */
                        stts[19] = 1; stts[22] = 0x0b; stts[23] = 0x40;
                        /* entry 2: count 1 (24..27), duration 960 (28..31) */
                        stts[27] = 1; stts[30] = 0x03; stts[31] = 0xc0;
                        put_box(&stbl, "stts", stts, sizeof(stts));
                    }
                    {
                        unsigned char stsc[8 + 12 + 4];
                        memset(stsc, 0, sizeof(stsc));
                        stsc[7] = 1;        /* entry_count (payload idx 4..7) */
                        stsc[11] = 1;        /* first_chunk (idx 8..11) */
                        stsc[15] = 1;        /* samples_per_chunk (12..15) */
                        stsc[19] = 1;        /* sample_description_index (16..19) */
                        put_box(&stbl, "stsc", stsc, sizeof(stsc));
                    }
                    {
                        unsigned char stsz[12 + 3*4];
                        memset(stsz, 0, sizeof(stsz));
                        stsz[11] = 3;       /* sample_count at payload idx 8..11 */
                        stsz[15] = 5; stsz[19] = 5; stsz[23] = 5;
                        put_box(&stbl, "stsz", stsz, sizeof(stsz));
                    }
                    {
                        unsigned char stco[8 + 3*4 + 4];
                        unsigned off0 = (unsigned)packet_offset;
                        memset(stco, 0, sizeof(stco));
                        stco[7] = 3;        /* entry_count at payload idx 4..7 */
                        {
                            unsigned j;
                            for (j = 0; j < 3; j++)
                            {
                                unsigned v = off0 + j*5;
                                stco[8 + j*4 + 0] = (unsigned char)(v >> 24);
                                stco[8 + j*4 + 1] = (unsigned char)(v >> 16);
                                stco[8 + j*4 + 2] = (unsigned char)(v >> 8);
                                stco[8 + j*4 + 3] = (unsigned char)v;
                            }
                        }
                        put_box(&stbl, "stco", stco, sizeof(stco));
                    }
                    /* roll groups, as the specification expects readers to see */
                    {
                        unsigned char sgpd[4 + 4 + 4 + 4 + 2*3];
                        unsigned char sbgp[4 + 4 + 4 + 8];
                        memset(sgpd, 0, sizeof(sgpd));
                        memset(sbgp, 0, sizeof(sbgp));
                        sgpd[3] = 1;  /* version 1 */
                        memcpy(sgpd + 4, "roll", 4);
                        sgpd[11] = 2; /* default_length (idx 8..11) */
                        sgpd[15] = 3; /* entry_count (12..15) */
                        sgpd[16] = 0xff; sgpd[17] = 0xff; /* -1 (16..17) */
                        sgpd[18] = 0xff; sgpd[19] = 0xfe; /* -2 (18..19) */
                        sgpd[20] = 0xff; sgpd[21] = 0xfe; /* -2 (20..21) */
                        put_box(&stbl, "sgpd", sgpd, sizeof(sgpd));
                        memcpy(sbgp + 4, "roll", 4);
                        sbgp[11] = 1; /* entry_count (8..11) */
                        sbgp[15] = 3; /* sample_count (12..15) */
                        sbgp[19] = 1; /* group_description_index (16..19) */
                        put_box(&stbl, "sbgp", sbgp, sizeof(sbgp));
                    }
                    put_box(&minf, "stbl", stbl.data, stbl.bytes);
                    bytes_reset(&stbl);
                    put_box(&mdia, "minf", minf.data, minf.bytes);
                    bytes_reset(&minf);
                }
                put_box(&trak, "mdia", mdia.data, mdia.bytes);
                bytes_reset(&mdia);
            }
            put_box(&moov, "trak", trak.data, trak.bytes);
            bytes_reset(&trak);
        }
        put_box(&f, "moov", moov.data, moov.bytes);
        bytes_reset(&moov);
    }

    {
        MP4D_demux_t d;
        unsigned k, fb, ts, du, expect_ts = 0;
        MP4D_file_offset_t ofs;
        memset(&d, 0, sizeof(d));
        TASK_CHECK(MP4D_open(&d, store_read, &f, (int64_t)f.bytes) == 1);
        TASK_CHECK(d.track_count == 1);
        TASK_CHECK(d.timescale == 48000);
        TASK_CHECK(d.track[0].sample_entry == MP4D_SAMPLE_ENTRY_OPUS);
        TASK_CHECK(d.track[0].opus_trim_start == preskip);
        TASK_CHECK(d.track[0].opus_trim_end == endtrim);
        TASK_CHECK(d.track[0].sample_count == 3);
        for (k = 0; k < 3; k++)
        {
            ofs = MP4D_frame_offset(&d, 0, k, &fb, &ts, &du);
            TASK_CHECK(ofs != 0);
            TASK_CHECK(fb == 5);
            TASK_CHECK(ts == expect_ts);
            TASK_CHECK(du == durs[k]);
            /* raw bytes start at the declared chunk offset */
            TASK_CHECK(ofs == packet_offset + k*5);
            expect_ts += durs[k];
        }
        MP4D_close(&d);
    }
    bytes_reset(&f);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Registration                                                        */
/* Video + Opus: movie timescale becomes 48 kHz and mvhd takes the longest
 * track's displayed duration (converted from video's own time base). */
static int case_container_mixed(void)
{
    bytes_t w = { 0, 0, 0 };
    unsigned char head[19];
    MP4E_track_t vtr;
    MP4E_mux_t *mux;
    int vt, ot;
    unsigned lens[1] = { 4 };
    unsigned opus_frames = 5*960;                 /* 5 x 20 ms = 4800 frames */
    unsigned video_frames = 300;                  /* 10 s at 30 fps, timescale 90000 */

    memset(&vtr, 0, sizeof(vtr));
    vtr.track_media_kind = e_video;
    vtr.object_type_indication = MP4_OBJECT_TYPE_AVC;
    vtr.time_scale = 90000;
    vtr.default_duration = 0;
    vtr.u.v.width = 16;
    vtr.u.v.height = 16;
    vtr.language[0] = 'u'; vtr.language[1] = 'n'; vtr.language[2] = 'd';

    make_head_family0(head, 1, 0);
    bytes_reserve(&w, 1);
    mux = MP4E_open(0, 0, &w, store_write);
    TASK_CHECK(mux != NULL);
    vt = MP4E_add_track(mux, &vtr);
    TASK_CHECK(vt == 0);
    /* Minimal SPS/PPS so the AVC sample entry can be emitted. */
    {
        unsigned char sps[4] = { 0x67, 0x64, 0, 0x1f };
        TASK_CHECK(MP4E_set_sps(mux, vt, sps, 4) == MP4E_STATUS_OK);
        TASK_CHECK(MP4E_set_pps(mux, vt, (const unsigned char *)"\x68\0", 2) == MP4E_STATUS_OK);
    }
    ot = MP4E_add_opus_track(mux, head, 19);
    TASK_CHECK(ot == 1);

    /* 10 seconds of video: 300 samples of 3000 ticks each (30 fps). */
    {
        unsigned k;
        unsigned char v[4] = { 0, 0, 0, 2 };
        for (k = 0; k < video_frames; k++)
            TASK_CHECK(MP4E_put_sample(mux, vt, v, 4, 3000, MP4E_SAMPLE_RANDOM_ACCESS) == MP4E_STATUS_OK);
    }
    /* Opus: 4800 frames = 100 ms, shorter than the video. */
    {
        unsigned k;
        for (k = 0; k < 5; k++)
            TASK_CHECK(put_all_code0(mux, ot, 1, 5, lens[0], 0) == MP4E_STATUS_OK);
    }
    TASK_CHECK(MP4E_finish_opus(mux, ot, 0) == MP4E_STATUS_OK);
    TASK_CHECK(MP4E_close(mux) == MP4E_STATUS_OK);

    {
        const char *p_mvhd[] = { "moov", "mvhd" };
        size_t pl, pb;
        size_t o = find_boxes(w.data, 0, w.bytes, p_mvhd, 2, &pb);
        pl = o;
        TASK_CHECK(o != 0);
        TASK_CHECK(rd32(w.data + pl + 12) == 48000);        /* movie timescale */
        /* Video duration in 48 kHz units: 300*3000 ticks at 90000 = 10 s ->
         * 480000 frames, the longest track. */
        TASK_CHECK(rd32(w.data + pl + 16) == 480000);
    }
    {   /* The Opus track's own presented duration is shorter (4800). */
        const char *p_tkhd[] = { "moov", "trak", "tkhd" };
        size_t pl, pb;
        size_t o = find_boxes(w.data, 0, w.bytes, p_tkhd, 3, &pb);
        TASK_CHECK(o != 0);
        /* First trak is the video track (both are 480000/3000 scaled). */
    }
    bytes_reset(&w);
    return 0;
}

/* ------------------------------------------------------------------ */
const struct task_case task_cases[] = {
    { "framing",   "modes",       case_framing_modes },
    { "framing",   "multistream", case_framing_multistream },
    { "framing",   "rejects",     case_framing_rejects },
    { "container", "boxes",       case_container_boxes },
    { "container", "roll",        case_container_roll },
    { "container", "sequential",  case_container_sequential },
    { "container", "finish",      case_container_finish },
    { "container", "mixed",       case_container_mixed },
    { "demux",     "trim",        case_demux_trim },
    { "demux",     "head_copy",   case_demux_head_copy },
    { "demux",     "head_rejects",case_demux_head_rejects },
    { "demux",     "rejects",     case_demux_rejects },
    { "demux",     "independent", case_demux_independent },
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
