/*
    Two-pass bit-target control for minih264. See minih264e_2pass.h.

    Plain C, compiled as its own translation unit. It uses only the public
    encoder API plus the additive H264E_twopass_* hooks implemented in the
    minih264e.h implementation.
*/
#include "minih264e_2pass.h"

#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------------- */
/*  Helpers                                                               */
/* ---------------------------------------------------------------------- */

double minih264e_2pass_s(int qp)
{
    return exp2(((double)qp - 26.0) / 6.0);
}

int minih264e_2pass_format_double(char *buf, size_t size, double v)
{
    int n;
    if (!buf || size == 0)
        return MINIH264E_2PASS_ERR_ARG;
    /* %.17g round-trips every finite double through strtod. */
    n = snprintf(buf, size, "%.17g", v);
    if (n < 0 || (size_t)n >= size)
        return MINIH264E_2PASS_ERR_FORMAT;
    return MINIH264E_2PASS_OK;
}

int minih264e_2pass_parse_double(const char *s, double *out)
{
    char *end = NULL;
    double v;
    if (!s || !out)
        return MINIH264E_2PASS_ERR_ARG;
    errno = 0;
    v = strtod(s, &end);
    if (end == s || errno == ERANGE || !isfinite(v))
        return MINIH264E_2PASS_ERR_FORMAT;
    while (*end == ' ' || *end == '\t')
        end++;
    if (*end != '\0')
        return MINIH264E_2PASS_ERR_FORMAT;
    *out = v;
    return MINIH264E_2PASS_OK;
}

int minih264e_2pass_frame_is_idr(const H264E_persist_t *enc, int frame_type_requested)
{
    return H264E_twopass_frame_is_idr(enc, frame_type_requested);
}

int minih264e_2pass_annexb_slice_is_idr(const unsigned char *annexb, long size)
{
    long i = 0;
    if (!annexb || size < 5)
        return -1;
    /* Walk Annex-B start codes (00 00 01 or 00 00 00 01). */
    while (i + 3 < size)
    {
        long sc_len = 0;
        unsigned char nal_type;
        if (annexb[i] == 0 && annexb[i + 1] == 0 && annexb[i + 2] == 1)
            sc_len = 3;
        else if (i + 4 < size && annexb[i] == 0 && annexb[i + 1] == 0 &&
                 annexb[i + 2] == 0 && annexb[i + 3] == 1)
            sc_len = 4;
        if (sc_len && i + sc_len < size)
        {
            nal_type = annexb[i + sc_len] & 0x1f;
            if (nal_type == 5)
                return 1;           /* IDR slice */
            if (nal_type == 1 || nal_type == 20)
                return 0;           /* non-IDR coded slice */
            i += sc_len;
            continue;
        }
        i++;
    }
    return -1;
}

uint64_t minih264e_2pass_pixel_hash(const H264E_io_yuv_t *yuv, int width, int height)
{
    const uint64_t k_offset = 14695981039346656037ULL;
    const uint64_t k_prime  = 1099511628211ULL;
    uint64_t h = k_offset;
    int k;
    if (!yuv || width <= 0 || height <= 0)
        return h;
    for (k = 0; k < 3; k++)
    {
        int w = k ? (width + 1) / 2 : width;
        int hh = k ? (height + 1) / 2 : height;
        int stride = yuv->stride[k];
        const unsigned char *row = yuv->yuv[k];
        int y, x;
        if (!row || stride < w)
            return h;
        /* Only valid pixels: `w` bytes per row, not `stride`. */
        for (y = 0; y < hh; y++)
        {
            for (x = 0; x < w; x++)
            {
                h ^= (uint64_t)row[x];
                h *= k_prime;
            }
            row += stride;
        }
    }
    return h;
}

/* ---------------------------------------------------------------------- */
/*  Pass-1 measurement                                                    */
/* ---------------------------------------------------------------------- */

void minih264e_2pass_measure_reset(H264E_persist_t *enc)
{
    if (enc)
        H264E_twopass_stats_enable(enc, NULL);
}

int minih264e_2pass_measure_begin(H264E_persist_t *enc,
                                  H264E_twopass_stats_t *st,
                                  H264E_mb_stats_t *mb_buf, int capacity)
{
    if (!enc || !st || !mb_buf || capacity <= 0)
        return MINIH264E_2PASS_ERR_ARG;
    st->mb = mb_buf;
    st->capacity = capacity;
    st->count = 0;
    H264E_twopass_stats_enable(enc, st);
    return MINIH264E_2PASS_OK;
}

int minih264e_2pass_measure_finish(H264E_persist_t *enc,
                                   minih264e_2pass_record_t *rec,
                                   const H264E_twopass_stats_t *st,
                                   int32_t input_index,
                                   const unsigned char *annexb, long annexb_bytes,
                                   const H264E_io_yuv_t *yuv,
                                   int width, int height)
{
    long sum_bits = 0;
    long h;
    int i, is_idr;
    if (!enc || !rec || !st || !st->mb || !annexb || annexb_bytes <= 0 ||
        st->count <= 0 || width <= 0 || height <= 0)
        return MINIH264E_2PASS_ERR_ARG;

    is_idr = minih264e_2pass_annexb_slice_is_idr(annexb, annexb_bytes);
    if (is_idr < 0)
        return MINIH264E_2PASS_ERR_FORMAT;

    memset(rec, 0, sizeof(*rec));
    rec->input_index = input_index;
    rec->is_idr = is_idr;
    rec->width = width;
    rec->height = height;
    rec->num_mb = st->count;
    rec->annexb_bytes = annexb_bytes;
    rec->mb = st->mb;
    rec->c = 0.0;
    for (i = 0; i < st->count; i++)
    {
        long b = st->mb[i].bits_mb;
        sum_bits += b;
        rec->c += (double)b * minih264e_2pass_s(st->mb[i].qp);
    }
    h = annexb_bytes * 8 - sum_bits;
    if (h < 0)
    {
        /* sum(bits_mb) excludes only NAL/slice headers, stop bit, alignment and
           escape bytes, so it can never exceed the returned Annex-B size in
           bits. Refuse to record nonsense. */
        return MINIH264E_2PASS_ERR_FORMAT;
    }
    rec->h = h;
    rec->pixel_hash = minih264e_2pass_pixel_hash(yuv, width, height);
    return MINIH264E_2PASS_OK;
}

void minih264e_2pass_stats_init(minih264e_2pass_stats_t *stats)
{
    if (!stats)
        return;
    memset(stats, 0, sizeof(*stats));
    stats->version = MINIH264E_2PASS_VERSION;
}

int minih264e_2pass_stats_append(minih264e_2pass_stats_t *stats,
                                 const minih264e_2pass_record_t *rec)
{
    minih264e_2pass_record_t *grown;
    H264E_mb_stats_t *mbc = NULL;
    int n;
    if (!stats || !rec || rec->num_mb < 0 || rec->num_mb > MINIH264E_2PASS_MAX_MB)
        return MINIH264E_2PASS_ERR_ARG;
    if (stats->num_frames < 0 || stats->num_frames >= MINIH264E_2PASS_MAX_FRAMES)
        return MINIH264E_2PASS_ERR_RANGE;

    if (rec->num_mb)
    {
        mbc = (H264E_mb_stats_t *)malloc((size_t)rec->num_mb * sizeof(*mbc));
        if (!mbc)
            return MINIH264E_2PASS_ERR_IO;
        memcpy(mbc, rec->mb, (size_t)rec->num_mb * sizeof(*mbc));
    }
    n = stats->num_frames;
    grown = (minih264e_2pass_record_t *)realloc(
        stats->frames, (size_t)(n + 1) * sizeof(*stats->frames));
    if (!grown)
    {
        free(mbc);
        return MINIH264E_2PASS_ERR_IO;
    }
    stats->frames = grown;
    stats->frames[n] = *rec;
    stats->frames[n].mb = mbc;
    if (n == 0)
    {
        stats->width = rec->width;
        stats->height = rec->height;
    }
    stats->num_frames = n + 1;
    return MINIH264E_2PASS_OK;
}

void minih264e_2pass_stats_free(minih264e_2pass_stats_t *stats)
{
    int i;
    if (!stats)
        return;
    if (stats->frames)
    {
        for (i = 0; i < stats->num_frames; i++)
            free(stats->frames[i].mb);
        free(stats->frames);
    }
    stats->frames = NULL;
    stats->num_frames = 0;
}

/* ---------------------------------------------------------------------- */
/*  Serialization                                                         */
/* ---------------------------------------------------------------------- */
/*
   minih264-2pass 1
   clip width=176 height=144 gop=4 frames=3
   frame index=0 class=IDR width=176 height=144 mb=99 c=<double> h=1831 bytes=8731 hash=<hex16>
   mb qp=30 bits=8 type=6
   ...
   end
*/

static int tp_write_frame(FILE *f, const minih264e_2pass_record_t *r)
{
    char cbuf[64];
    int i, rc;
    rc = minih264e_2pass_format_double(cbuf, sizeof(cbuf), r->c);
    if (rc)
        return rc;
    if (fprintf(f, "frame index=%d class=%s width=%d height=%d mb=%d "
                   "c=%s h=%ld bytes=%ld hash=%016llx\n",
                (int)r->input_index, r->is_idr ? "IDR" : "P",
                r->width, r->height, r->num_mb, cbuf, r->h, r->annexb_bytes,
                (unsigned long long)r->pixel_hash) < 0)
        return MINIH264E_2PASS_ERR_IO;
    for (i = 0; i < r->num_mb; i++)
    {
        if (fprintf(f, "mb qp=%d bits=%ld type=%d\n",
                    r->mb[i].qp, (long)r->mb[i].bits_mb, r->mb[i].mb_type) < 0)
            return MINIH264E_2PASS_ERR_IO;
    }
    return MINIH264E_2PASS_OK;
}

int minih264e_2pass_stats_write(const char *path, const minih264e_2pass_stats_t *stats)
{
    FILE *f;
    int i, rc = MINIH264E_2PASS_OK;
    if (!path || !stats || stats->num_frames < 0)
        return MINIH264E_2PASS_ERR_ARG;
    f = fopen(path, "wb");
    if (!f)
        return MINIH264E_2PASS_ERR_IO;
    if (fprintf(f, "%s %d\n", MINIH264E_2PASS_FILE_MAGIC, MINIH264E_2PASS_VERSION) < 0 ||
        fprintf(f, "clip width=%d height=%d gop=%d frames=%d\n",
                stats->width, stats->height, stats->gop, stats->num_frames) < 0)
        rc = MINIH264E_2PASS_ERR_IO;
    for (i = 0; rc == MINIH264E_2PASS_OK && i < stats->num_frames; i++)
        rc = tp_write_frame(f, &stats->frames[i]);
    if (rc == MINIH264E_2PASS_OK && fprintf(f, "end\n") < 0)
        rc = MINIH264E_2PASS_ERR_IO;
    if (fclose(f) != 0 && rc == MINIH264E_2PASS_OK)
        rc = MINIH264E_2PASS_ERR_IO;
    return rc;
}

/* --- parsing primitives --- */

static int tp_parse_long(const char *s, long *out)
{
    char *end = NULL;
    long v;
    if (!s || !out)
        return MINIH264E_2PASS_ERR_FORMAT;
    errno = 0;
    v = strtol(s, &end, 10);
    if (end == s || errno == ERANGE || *end != '\0')
        return MINIH264E_2PASS_ERR_FORMAT;
    *out = v;
    return MINIH264E_2PASS_OK;
}

static int tp_parse_hex64(const char *s, uint64_t *out)
{
    char *end = NULL;
    unsigned long long v;
    if (!s || !out)
        return MINIH264E_2PASS_ERR_FORMAT;
    errno = 0;
    v = strtoull(s, &end, 16);
    if (end == s || errno == ERANGE || *end != '\0')
        return MINIH264E_2PASS_ERR_FORMAT;
    *out = (uint64_t)v;
    return MINIH264E_2PASS_OK;
}

/* Read the whole file. Returns malloc'd, NUL-terminated buffer or NULL. */
static char *tp_slurp(const char *path, size_t *size_out)
{
    FILE *f = fopen(path, "rb");
    char *buf = NULL;
    long n;
    if (!f)
        return NULL;
    if (fseek(f, 0, SEEK_END) != 0)
    {
        fclose(f);
        return NULL;
    }
    n = ftell(f);
    if (n < 0 || fseek(f, 0, SEEK_SET) != 0)
    {
        fclose(f);
        return NULL;
    }
    buf = (char *)malloc((size_t)n + 1);
    if (!buf)
    {
        fclose(f);
        return NULL;
    }
    if ((size_t)n && fread(buf, 1, (size_t)n, f) != (size_t)n)
    {
        free(buf);
        fclose(f);
        return NULL;
    }
    buf[n] = '\0';
    *size_out = (size_t)n;
    fclose(f);
    return buf;
}

/*
 * Non-destructive "key=value" scanner. Lines are walked in place, but tokens
 * are compared to key names with a length check, so no string is mutated and
 * repeated lookups over the same line are safe.
 */
static const char *tp_kv_str(const char *p, size_t len, const char *key)
{
    size_t klen = strlen(key);
    const char *s, *end = p + len;
    s = p;
    while (s < end)
    {
        const char *tok, *teq, *tend;
        while (s < end && (*s == ' ' || *s == '\t'))
            s++;
        if (s >= end)
            break;
        tok = s;
        while (s < end && *s != ' ' && *s != '\t')
            s++;
        tend = s;
        teq = memchr(tok, '=', (size_t)(tend - tok));
        if (!teq)
            continue;               /* bare words (e.g. "frame", "mb") */
        if ((size_t)(teq - tok) == klen && !memcmp(tok, key, klen))
        {
            static char vbuf[256];
            size_t vlen = (size_t)(tend - (teq + 1));
            if (vlen >= sizeof(vbuf))
                return NULL;
            memcpy(vbuf, teq + 1, vlen);
            vbuf[vlen] = '\0';
            return vbuf;
        }
    }
    return NULL;
}

static int tp_kv_long(const char *p, size_t len, const char *key, long *out)
{
    const char *v = tp_kv_str(p, len, key);
    return v ? tp_parse_long(v, out) : MINIH264E_2PASS_ERR_FORMAT;
}

/* Return the first bare (non key=value) token; used for the line tag. */
static const char *tp_tag(const char *p, size_t len, char *out, size_t out_size)
{
    const char *s = p, *end = p + len, *tok;
    while (s < end && (*s == ' ' || *s == '\t'))
        s++;
    tok = s;
    while (s < end && *s != ' ' && *s != '\t')
        s++;
    if (s == tok || memchr(tok, '=', (size_t)(s - tok)))
        return NULL;
    if ((size_t)(s - tok) >= out_size)
        return NULL;
    memcpy(out, tok, (size_t)(s - tok));
    out[s - tok] = '\0';
    return out;
}

static int tp_parse_frame_line(const char *line, size_t len, minih264e_2pass_record_t *r)
{
    char tag[16];
    const char *v;
    long lv;
    if (!tp_tag(line, len, tag, sizeof(tag)) || strcmp(tag, "frame"))
        return MINIH264E_2PASS_ERR_FORMAT;

    memset(r, 0, sizeof(*r));
    if (tp_kv_long(line, len, "index", &lv) || lv < 0 || lv > 0x7fffffffL)
        return MINIH264E_2PASS_ERR_FORMAT;
    r->input_index = (int32_t)lv;

    if (!(v = tp_kv_str(line, len, "class")))
        return MINIH264E_2PASS_ERR_FORMAT;
    if (!strcmp(v, "IDR"))
        r->is_idr = 1;
    else if (!strcmp(v, "P"))
        r->is_idr = 0;
    else
        return MINIH264E_2PASS_ERR_FORMAT;

    if (tp_kv_long(line, len, "width", &lv) || lv <= 0)
        return MINIH264E_2PASS_ERR_FORMAT;
    r->width = (int)lv;
    if (tp_kv_long(line, len, "height", &lv) || lv <= 0)
        return MINIH264E_2PASS_ERR_FORMAT;
    r->height = (int)lv;
    if (tp_kv_long(line, len, "mb", &lv) || lv < 0 || lv > MINIH264E_2PASS_MAX_MB)
        return MINIH264E_2PASS_ERR_FORMAT;
    r->num_mb = (int)lv;
    if (!(v = tp_kv_str(line, len, "c")) || minih264e_2pass_parse_double(v, &r->c) || r->c < 0.0)
        return MINIH264E_2PASS_ERR_FORMAT;
    if (tp_kv_long(line, len, "h", &lv) || lv < 0)
        return MINIH264E_2PASS_ERR_FORMAT;
    r->h = lv;
    if (tp_kv_long(line, len, "bytes", &lv) || lv <= 0)
        return MINIH264E_2PASS_ERR_FORMAT;
    r->annexb_bytes = lv;
    {
        uint64_t hv;
        if (!(v = tp_kv_str(line, len, "hash")) || tp_parse_hex64(v, &hv))
            return MINIH264E_2PASS_ERR_FORMAT;
        r->pixel_hash = hv;
    }
    return MINIH264E_2PASS_OK;
}

static int tp_parse_mb_line(const char *line, size_t len, H264E_mb_stats_t *mb)
{
    char tag[8];
    long lv;
    if (!tp_tag(line, len, tag, sizeof(tag)) || strcmp(tag, "mb"))
        return MINIH264E_2PASS_ERR_FORMAT;
    if (tp_kv_long(line, len, "qp", &lv) || lv < 0 || lv > 63)
        return MINIH264E_2PASS_ERR_FORMAT;
    mb->qp = (int)lv;
    if (tp_kv_long(line, len, "bits", &lv) || lv < 0)
        return MINIH264E_2PASS_ERR_FORMAT;
    mb->bits_mb = (int)lv;
    if (tp_kv_long(line, len, "type", &lv))
        return MINIH264E_2PASS_ERR_FORMAT;
    mb->mb_type = (int)lv;
    return MINIH264E_2PASS_OK;
}

static int tp_parse_clip_line(const char *line, size_t len, minih264e_2pass_stats_t *stats,
                              int *declared_frames)
{
    char tag[8];
    long w, h, g, n;
    if (!tp_tag(line, len, tag, sizeof(tag)) || strcmp(tag, "clip"))
        return MINIH264E_2PASS_ERR_FORMAT;
    if (tp_kv_long(line, len, "width", &w) || w <= 0 ||
        tp_kv_long(line, len, "height", &h) || h <= 0 ||
        tp_kv_long(line, len, "gop", &g) || g < 0 ||
        tp_kv_long(line, len, "frames", &n) || n < 0 || n > MINIH264E_2PASS_MAX_FRAMES)
        return MINIH264E_2PASS_ERR_FORMAT;
    stats->width = (int)w;
    stats->height = (int)h;
    stats->gop = (int)g;
    if (declared_frames)
        *declared_frames = (int)n;
    return MINIH264E_2PASS_OK;
}

int minih264e_2pass_stats_read(const char *path, minih264e_2pass_stats_t *stats)
{
    char *buf = NULL;
    size_t size = 0;
    size_t pos = 0;
    int rc = MINIH264E_2PASS_OK;
    int line_no = 0;
    int declared_frames = -1;
    int parsed_frames = 0;
    int saw_end = 0;

    if (!path || !stats)
        return MINIH264E_2PASS_ERR_ARG;
    minih264e_2pass_stats_init(stats);
    if (!(buf = tp_slurp(path, &size)))
        return MINIH264E_2PASS_ERR_IO;

    while (pos < size && rc == MINIH264E_2PASS_OK)
    {
        const char *line = buf + pos;
        const char *nl = memchr(line, '\n', size - pos);
        size_t len;
        if (nl)
        {
            len = (size_t)(nl - line);
            pos = (size_t)(nl - buf) + 1;
        }
        else
        {
            len = size - pos;
            pos = size;
        }
        while (len > 0 && line[len - 1] == '\r')
            len--;
        line_no++;

        if (line_no == 1)
        {
            char tag[32];
            const char *ver;
            long vnum;
            if (!tp_tag(line, len, tag, sizeof(tag)) ||
                strcmp(tag, MINIH264E_2PASS_FILE_MAGIC))
            {
                rc = MINIH264E_2PASS_ERR_FORMAT;
                continue;
            }
            /* second bare token is the version number */
            {
                const char *s = line, *e = line + len;
                char vbuf[32];
                size_t vlen;
                while (s < e && (*s == ' ' || *s == '\t'))
                    s++;
                while (s < e && *s != ' ' && *s != '\t')
                    s++;
                while (s < e && (*s == ' ' || *s == '\t'))
                    s++;
                ver = s;
                while (s < e && *s != ' ' && *s != '\t')
                    s++;
                vlen = (size_t)(s - ver);
                if (vlen == 0 || vlen >= sizeof(vbuf))
                    rc = MINIH264E_2PASS_ERR_FORMAT;
                else
                {
                    memcpy(vbuf, ver, vlen);
                    vbuf[vlen] = '\0';
                    if (tp_parse_long(vbuf, &vnum) || vnum != MINIH264E_2PASS_VERSION)
                        rc = MINIH264E_2PASS_ERR_FORMAT;
                }
            }
            continue;
        }
        if (line_no == 2)
        {
            rc = tp_parse_clip_line(line, len, stats, &declared_frames);
            continue;
        }

        if (len == 3 && !memcmp(line, "end", 3))
        {
            size_t p2 = pos;
            saw_end = 1;
            while (p2 < size)
            {
                if (buf[p2] != '\n' && buf[p2] != '\r' && buf[p2] != ' ' && buf[p2] != '\t')
                {
                    rc = MINIH264E_2PASS_ERR_FORMAT;
                    break;
                }
                p2++;
            }
            break;
        }
        if (len == 0)
            continue;   /* blank line */

        {
            minih264e_2pass_record_t rec;
            H264E_mb_stats_t *mb = NULL;
            int i;
            rc = tp_parse_frame_line(line, len, &rec);
            if (rc)
                break;
            /* Records must be present in sequential input order: a missing,
               duplicated or reordered frame is a corrupt file, not a warning. */
            if (rec.input_index != parsed_frames)
            {
                rc = MINIH264E_2PASS_ERR_ORDER;
                break;
            }
            parsed_frames++;
            if (rec.num_mb)
            {
                mb = (H264E_mb_stats_t *)malloc((size_t)rec.num_mb * sizeof(*mb));
                if (!mb)
                {
                    rc = MINIH264E_2PASS_ERR_IO;
                    break;
                }
                for (i = 0; i < rec.num_mb; i++)
                {
                    const char *ml;
                    const char *q;
                    size_t mlen;
                    if (pos >= size)
                    {
                        rc = MINIH264E_2PASS_ERR_TRUNCATED;
                        break;
                    }
                    ml = buf + pos;
                    q = memchr(ml, '\n', size - pos);
                    if (q)
                    {
                        mlen = (size_t)(q - ml);
                        pos = (size_t)(q - buf) + 1;
                    }
                    else
                    {
                        mlen = size - pos;
                        pos = size;
                    }
                    while (mlen > 0 && ml[mlen - 1] == '\r')
                        mlen--;
                    rc = tp_parse_mb_line(ml, mlen, &mb[i]);
                    if (rc)
                        break;
                }
            }
            if (rc == MINIH264E_2PASS_OK)
            {
                rec.mb = mb;
                rc = minih264e_2pass_stats_append(stats, &rec);
            }
            free(mb);
        }
    }

    if (rc == MINIH264E_2PASS_OK)
    {
        if (!saw_end)
            rc = MINIH264E_2PASS_ERR_TRUNCATED;
        else if (declared_frames < 0 || parsed_frames != declared_frames)
            rc = MINIH264E_2PASS_ERR_FORMAT;
    }
    free(buf);
    if (rc != MINIH264E_2PASS_OK)
        minih264e_2pass_stats_free(stats);
    return rc;
}

/* ---------------------------------------------------------------------- */
/*  Pass-2 planner                                                        */
/* ---------------------------------------------------------------------- */

static double tp_clamp_a(double a)
{
    if (a < 0.25)
        return 0.25;
    if (a > 4.0)
        return 4.0;
    return a;
}

int minih264e_2pass_planner_init(minih264e_2pass_planner_t *planner,
                                 const minih264e_2pass_stats_t *stats,
                                 long target_bytes, int qp_min, int qp_max)
{
    if (!planner || !stats || stats->num_frames <= 0 || target_bytes <= 0)
        return MINIH264E_2PASS_ERR_ARG;
    if (qp_min < MINIH264E_2PASS_QP_MIN || qp_max > MINIH264E_2PASS_QP_MAX ||
        qp_min > qp_max)
        return MINIH264E_2PASS_ERR_RANGE;
    memset(planner, 0, sizeof(*planner));
    planner->target_bytes = target_bytes;
    planner->consumed_bytes = 0;
    planner->cursor = 0;
    planner->qp_min = qp_min;
    planner->qp_max = qp_max;
    planner->a_i = 1.0;
    planner->a_p = 1.0;
    planner->stats = stats;
    return MINIH264E_2PASS_OK;
}

int minih264e_2pass_planner_done(const minih264e_2pass_planner_t *planner)
{
    return planner && planner->stats && planner->cursor >= planner->stats->num_frames;
}

static double tp_predict(const minih264e_2pass_record_t *r, int qp,
                         double a_i, double a_p)
{
    double a = r->is_idr ? a_i : a_p;
    return (double)r->h + a * r->c / minih264e_2pass_s(qp);
}

int minih264e_2pass_planner_next(minih264e_2pass_planner_t *planner,
                                 int32_t input_index, int expect_idr,
                                 const H264E_io_yuv_t *yuv, int width, int height,
                                 minih264e_2pass_plan_t *plan,
                                 minih264e_2pass_diag_t *diag)
{
    const minih264e_2pass_stats_t *stats;
    const minih264e_2pass_record_t *cur;
    double remaining_bytes, remaining_bits;
    uint64_t hash;
    int q, chosen = -1;
    double predicted = 0.0;
    int saturated = 0;

    if (!planner || !plan || !planner->stats)
        return MINIH264E_2PASS_ERR_ARG;
    stats = planner->stats;
    if (planner->cursor >= stats->num_frames)
        return MINIH264E_2PASS_ERR_NO_RECORD;
    cur = &stats->frames[planner->cursor];

    /* Identity and frame class must match before anything is spent. */
    if (cur->input_index != input_index)
        return MINIH264E_2PASS_ERR_ORDER;
    if (width != cur->width || height != cur->height)
    {
        if (diag)
        {
            memset(diag, 0, sizeof(*diag));
            diag->input_index = cur->input_index;
        }
        return MINIH264E_2PASS_ERR_IDENTITY;
    }
    if (yuv)
    {
        hash = minih264e_2pass_pixel_hash(yuv, width, height);
        if (hash != cur->pixel_hash)
        {
            if (diag)
            {
                memset(diag, 0, sizeof(*diag));
                diag->input_index = cur->input_index;
            }
            return MINIH264E_2PASS_ERR_IDENTITY;
        }
    }
    if ((expect_idr ? 1 : 0) != (cur->is_idr ? 1 : 0))
    {
        if (diag)
        {
            memset(diag, 0, sizeof(*diag));
            diag->input_index = cur->input_index;
        }
        return MINIH264E_2PASS_ERR_TYPE;
    }

    remaining_bytes = (double)(planner->target_bytes - planner->consumed_bytes);
    remaining_bits = remaining_bytes * 8.0;
    if (remaining_bits < 0.0)
        remaining_bits = 0.0;

    /*
     * Smallest integer QP q in the legal window such that the predicted bits
     * of ALL unprocessed records (this frame onward) fit the remaining target.
     */
    for (q = planner->qp_min; q <= planner->qp_max; q++)
    {
        double total = 0.0;
        int j;
        for (j = planner->cursor; j < stats->num_frames; j++)
            total += tp_predict(&stats->frames[j], q, planner->a_i, planner->a_p);
        if (total <= remaining_bits + 1e-9)
        {
            chosen = q;
            predicted = total;
            break;
        }
    }
    if (chosen < 0)
    {
        /* Nothing fits: use the maximum QP and report saturation honestly. */
        int j;
        chosen = planner->qp_max;
        saturated = 1;
        predicted = 0.0;
        for (j = planner->cursor; j < stats->num_frames; j++)
            predicted += tp_predict(&stats->frames[j], chosen,
                                    planner->a_i, planner->a_p);
    }

    plan->qp = chosen;
    plan->saturated = saturated;
    plan->predicted_bits = predicted;
    plan->remaining_bytes = remaining_bytes;
    plan->a_i = planner->a_i;
    plan->a_p = planner->a_p;

    if (diag)
    {
        memset(diag, 0, sizeof(*diag));
        diag->input_index = cur->input_index;
        diag->qp = chosen;
        /* Predicted cost of *this* frame at the chosen QP (not the total). */
        diag->predicted_bits = tp_predict(cur, chosen, planner->a_i, planner->a_p);
        diag->actual_bits = -1;     /* filled by planner_commit */
        diag->remaining_bits = remaining_bits;
        diag->a_i = planner->a_i;
        diag->a_p = planner->a_p;
        diag->saturated = saturated;
    }
    return MINIH264E_2PASS_OK;
}

int minih264e_2pass_planner_commit(minih264e_2pass_planner_t *planner,
                                   const minih264e_2pass_plan_t *plan,
                                   long actual_annexb_bytes,
                                   minih264e_2pass_diag_t *diag)
{
    const minih264e_2pass_record_t *cur;
    long actual_bits;
    if (!planner || !plan || !planner->stats)
        return MINIH264E_2PASS_ERR_ARG;
    if (planner->cursor >= planner->stats->num_frames)
        return MINIH264E_2PASS_ERR_NO_RECORD;
    if (actual_annexb_bytes <= 0)
        return MINIH264E_2PASS_ERR_ARG;

    cur = &planner->stats->frames[planner->cursor];
    actual_bits = actual_annexb_bytes * 8;

    if (cur->is_idr)
    {
        if (cur->c > 0.0)
        {
            double term = (double)(actual_bits - cur->h);
            if (term < 0.0)
                term = 0.0;
            planner->a_i = tp_clamp_a(
                (planner->a_i + term * minih264e_2pass_s(plan->qp) / cur->c) / 2.0);
        }
    }
    else
    {
        if (cur->c > 0.0)
        {
            double term = (double)(actual_bits - cur->h);
            if (term < 0.0)
                term = 0.0;
            planner->a_p = tp_clamp_a(
                (planner->a_p + term * minih264e_2pass_s(plan->qp) / cur->c) / 2.0);
        }
    }

    planner->consumed_bytes += actual_annexb_bytes;
    planner->cursor++;

    if (diag)
    {
        diag->actual_bits = actual_bits;
        diag->a_i = planner->a_i;
        diag->a_p = planner->a_p;
    }
    return MINIH264E_2PASS_OK;
}

void minih264e_2pass_planner_abort(minih264e_2pass_planner_t *planner)
{
    /* Deliberately a no-op on cursor/budget: a failed frame neither advances
       the stats cursor nor is charged against the target. */
    (void)planner;
}
