/*
 * common/protect.c - shared protection map, signed Exp-Golomb and exact
 * residual logic for the Thorenc/Thordec protect extension.
 *
 * See protect.h for the wire format.  This file is C99 and depends only on
 * the standard library, so it is linked into both codecs and the task test
 * binary.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <ctype.h>

#include "protect.h"

const unsigned char protect_magic[PROTECT_MAGIC_LEN] = { 0x00, 0x00, 0x54, 0x4c, 0x01 };

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static int protect_bitlen_unsigned(unsigned int v)
{
    int n = 0;
    while (v) {
        ++n;
        v >>= 1;
    }
    return n; /* bit length of 0 is 0 */
}

static int protect_is_ws(int c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

/* ------------------------------------------------------------------ */
/* Map lifecycle                                                      */
/* ------------------------------------------------------------------ */

void protect_map_init(protect_map_t *m)
{
    if (!m) return;
    memset(m, 0, sizeof(*m));
}

void protect_map_free(protect_map_t *m)
{
    if (!m) return;
    free(m->unit);
    memset(m, 0, sizeof(*m));
}

int protect_map_init_geometry(protect_map_t *m, int width, int height)
{
    if (!m || width <= 0 || height <= 0 || (width & 7) || (height & 7))
        return -1;
    m->width = width;
    m->height = height;
    m->ux = width / PROTECT_UNIT_SIZE;
    m->uy = height / PROTECT_UNIT_SIZE;
    m->units_per_frame = m->ux * m->uy;
    return 0;
}

int protect_map_ensure_frame(protect_map_t *m, int frame)
{
    unsigned char *nu;
    int new_cap;
    if (!m || m->units_per_frame <= 0 || frame < 0)
        return -1;
    if (frame >= m->cap_frames)
    {
        new_cap = m->cap_frames ? m->cap_frames : 8;
        while (new_cap <= frame)
            new_cap *= 2;
        nu = (unsigned char *)realloc(m->unit, (size_t)new_cap * m->units_per_frame);
        if (!nu)
            return -1;
        m->unit = nu;
        memset(m->unit + (size_t)m->cap_frames * m->units_per_frame, 0,
               (size_t)(new_cap - m->cap_frames) * m->units_per_frame);
        m->cap_frames = new_cap;
    }
    /* The frame is now stored; publish it even when the allocation already
     * had room (otherwise later frames would look out of range). */
    if (frame + 1 > m->frames)
        m->frames = frame + 1;
    return 0;
}

int protect_map_set_unit(protect_map_t *m, int frame, int ux, int uy, int value)
{
    if (!m || !m->unit || frame < 0 || frame >= m->frames)
        return -1;
    if (ux < 0 || uy < 0 || ux >= m->ux || uy >= m->uy)
        return -1;
    m->unit[(size_t)frame * m->units_per_frame + uy * m->ux + ux] = value ? 1 : 0;
    return 0;
}

int protect_map_unit(const protect_map_t *m, int frame, int ux, int uy)
{
    if (!m || !m->unit || frame < 0 || frame >= m->frames)
        return 0;
    if (ux < 0 || uy < 0 || ux >= m->ux || uy >= m->uy)
        return 0;
    return m->unit[(size_t)frame * m->units_per_frame + uy * m->ux + ux] & 1;
}

int protect_node_intersects(const protect_map_t *m, int frame,
                            int y, int x, int size)
{
    int ux0, uy0, ux1, uy1, ux, uy;
    if (!m || !m->unit || size <= 0)
        return 0;
    ux0 = x / PROTECT_UNIT_SIZE;
    uy0 = y / PROTECT_UNIT_SIZE;
    ux1 = (x + size - 1) / PROTECT_UNIT_SIZE;
    uy1 = (y + size - 1) / PROTECT_UNIT_SIZE;
    if (ux0 < 0) ux0 = 0;
    if (uy0 < 0) uy0 = 0;
    if (ux1 >= m->ux) ux1 = m->ux - 1;
    if (uy1 >= m->uy) uy1 = m->uy - 1;
    for (uy = uy0; uy <= uy1; ++uy)
        for (ux = ux0; ux <= ux1; ++ux)
            if (protect_map_unit(m, frame, ux, uy))
                return 1;
    return 0;
}

int protect_sample_plane(const protect_map_t *m, int frame, int plane,
                          int x, int y)
{
    int ux, uy;
    if (!m)
        return 0;
    if (plane == PROTECT_PLANE_Y) {
        ux = x >> 3;
        uy = y >> 3;
    } else {
        /* 4:2:0 chroma sample (x,y) sits over the luma 8x8 unit at
         * (x*2/8, y*2/8) = (x/4, y/4). */
        ux = x >> 2;
        uy = y >> 2;
    }
    return protect_map_unit(m, frame, ux, uy);
}

/* ------------------------------------------------------------------ */
/* Text mask parsing                                                   */
/* ------------------------------------------------------------------ */

/* Read a whitespace-delimited token into out (NUL terminated).  Returns the
 * number of bytes consumed from p (excluding leading whitespace), or -1 at
 * end of input. */
static int read_token(const char *p, const char *end, char *out, size_t outsz,
                      const char **next)
{
    const char *start;
    size_t len;
    while (p < end && protect_is_ws((unsigned char)*p))
        ++p;
    if (p >= end)
        return -1;
    start = p;
    while (p < end && !protect_is_ws((unsigned char)*p))
        ++p;
    len = (size_t)(p - start);
    if (len + 1 > outsz)
        return -1;
    memcpy(out, start, len);
    out[len] = '\0';
    *next = p;
    return (int)len;
}

static int parse_int_token(const char *tok, int *value)
{
    int v = 0;
    const char *p = tok;
    if (!*p)
        return -1;
    while (*p) {
        if (*p < '0' || *p > '9')
            return -1;
        v = v * 10 + (*p - '0');
        if (v > 1000000)
            return -1;
        ++p;
    }
    *value = v;
    return 0;
}

int protect_map_parse_text(const char *text, size_t len,
                            int want_width, int want_height, int want_frames,
                            protect_map_t *out, char *err, size_t err_size)
{
    const char *p = text;
    const char *end = text + len;
    char tok[64];
    int hw = 0, hh = 0, hf = 0;
    int expected, got = 0;
    protect_map_t tmp;

    if (err && err_size)
        err[0] = '\0';
    if (!text || !out) {
        if (err && err_size) snprintf(err, err_size, "null mask argument");
        return -1;
    }

    protect_map_init(&tmp);

    if (read_token(p, end, tok, sizeof tok, &p) < 0 || strcmp(tok, PROTECT_TAG) != 0) {
        if (err && err_size) snprintf(err, err_size, "missing or bad tag (expected %s)", PROTECT_TAG);
        goto fail;
    }
    if (read_token(p, end, tok, sizeof tok, &p) < 0 || parse_int_token(tok, &hw) != 0) {
        if (err && err_size) snprintf(err, err_size, "bad width in header");
        goto fail;
    }
    if (read_token(p, end, tok, sizeof tok, &p) < 0 || parse_int_token(tok, &hh) != 0) {
        if (err && err_size) snprintf(err, err_size, "bad height in header");
        goto fail;
    }
    if (read_token(p, end, tok, sizeof tok, &p) < 0 || parse_int_token(tok, &hf) != 0) {
        if (err && err_size) snprintf(err, err_size, "bad frame count in header");
        goto fail;
    }

    if (hw != want_width || hh != want_height || hf != want_frames) {
        if (err && err_size)
            snprintf(err, err_size,
                     "mask geometry/frame count %dx%d@%d does not match stream %dx%d@%d",
                     hw, hh, hf, want_width, want_height, want_frames);
        goto fail;
    }
    if (hw <= 0 || hh <= 0 || hf <= 0 || (hw & 7) || (hh & 7)) {
        if (err && err_size) snprintf(err, err_size, "mask dimensions must be positive multiples of 8");
        goto fail;
    }
    if (protect_map_init_geometry(&tmp, hw, hh) != 0 ||
        protect_map_ensure_frame(&tmp, hf - 1) != 0) {
        if (err && err_size) snprintf(err, err_size, "out of memory for mask");
        goto fail;
    }

    expected = tmp.units_per_frame * hf;

    /* The payload is a stream of '0'/'1' characters; whitespace is the only
     * allowed separator.  Any other character is a malformed mask. */
    while (p < end) {
        char c = *p++;
        if (protect_is_ws((unsigned char)c))
            continue;
        if (c == '0' || c == '1') {
            int frame = got / tmp.units_per_frame;
            int ui = got % tmp.units_per_frame;
            int ux = ui % tmp.ux;
            int uy = ui / tmp.ux;
            if (got >= expected) {
                if (err && err_size) snprintf(err, err_size, "too many protection bits");
                goto fail;
            }
            tmp.unit[(size_t)frame * tmp.units_per_frame + uy * tmp.ux + ux] =
                (unsigned char)(c - '0');
            ++got;
        } else {
            if (err && err_size)
                snprintf(err, err_size, "unexpected character '%c' in protection bitmap", c);
            goto fail;
        }
    }

    if (got != expected) {
        if (err && err_size)
            snprintf(err, err_size, "protection bitmap has %d bits, expected %d", got, expected);
        goto fail;
    }

    protect_map_free(out);
    *out = tmp;
    return 0;

fail:
    protect_map_free(&tmp);
    return -1;
}

int protect_map_load_file(const char *path, int want_width, int want_height,
                           int want_frames, protect_map_t *out,
                           char *err, size_t err_size)
{
    FILE *f;
    long sz;
    char *buf;
    int rc;

    if (err && err_size)
        err[0] = '\0';
    f = fopen(path, "rb");
    if (!f) {
        if (err && err_size) snprintf(err, err_size, "cannot open protection file %s", path);
        return -1;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        if (err && err_size) snprintf(err, err_size, "cannot seek protection file %s", path);
        return -1;
    }
    sz = ftell(f);
    if (sz < 0 || sz > (1L << 30)) {
        fclose(f);
        if (err && err_size) snprintf(err, err_size, "protection file %s has bad size", path);
        return -1;
    }
    fseek(f, 0, SEEK_SET);
    buf = (char *)malloc((size_t)sz + 1);
    if (!buf) {
        fclose(f);
        if (err && err_size) snprintf(err, err_size, "out of memory reading protection file");
        return -1;
    }
    if (sz > 0 && fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        fclose(f);
        if (err && err_size) snprintf(err, err_size, "short read of protection file %s", path);
        return -1;
    }
    buf[sz] = '\0';
    fclose(f);

    rc = protect_map_parse_text(buf, (size_t)sz, want_width, want_height,
                                want_frames, out, err, err_size);
    free(buf);
    return rc;
}

/* ------------------------------------------------------------------ */
/* Bounded bit IO                                                      */
/* ------------------------------------------------------------------ */

void protect_bw_init(protect_bw_t *w, unsigned char *buf, size_t bytes)
{
    w->buf = buf;
    w->bytes = bytes;
    w->bitpos = 0;
    w->error = 0;
}

int protect_bw_put(protect_bw_t *w, int n, uint32_t value)
{
    int i;
    if (!w || w->error || n < 0 || n > 32) {
        if (w) w->error = 1;
        return -1;
    }
    for (i = n - 1; i >= 0; --i) {
        size_t byte = w->bitpos >> 3;
        unsigned bit = (unsigned)(7 - (w->bitpos & 7));
        if (byte >= w->bytes) {
            w->error = 1;
            return -1;
        }
        if ((value >> i) & 1u)
            w->buf[byte] |= (unsigned char)(1u << bit);
        else
            w->buf[byte] &= (unsigned char)~(1u << bit);
        ++w->bitpos;
    }
    return 0;
}

void protect_br_init(protect_br_t *r, const unsigned char *buf, size_t bytes,
                     size_t bitpos)
{
    r->buf = buf;
    r->bytes = bytes;
    r->bitpos = bitpos;
    r->error = 0;
}

int protect_br_get(protect_br_t *r, int n, uint32_t *value)
{
    uint32_t v = 0;
    int i;
    if (!r || r->error || n < 0 || n > 32 || !value)
        return -1;
    for (i = 0; i < n; ++i) {
        size_t byte = r->bitpos >> 3;
        unsigned bit = (unsigned)(7 - (r->bitpos & 7));
        if (byte >= r->bytes) {
            r->error = 1;
            return -1;
        }
        v = (v << 1) | ((r->buf[byte] >> bit) & 1u);
        ++r->bitpos;
    }
    *value = v;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Signed Exp-Golomb                                                   */
/* ------------------------------------------------------------------ */

static int protect_s_to_u(int r)
{
    return r > 0 ? 2 * r - 1 : -2 * r;
}

int protect_eg_s_bits(int r)
{
    int u = protect_s_to_u(r);
    int code = u + 1;
    int L = protect_bitlen_unsigned((unsigned)code); /* >= 1 */
    return 2 * L - 1;
}

int protect_eg_write_s(protect_bw_t *w, int r)
{
    int u = protect_s_to_u(r);
    uint32_t code = (uint32_t)(u + 1);
    int L = protect_bitlen_unsigned(code);
    if (protect_bw_put(w, L - 1, 0) != 0)
        return -1;
    if (protect_bw_put(w, L, code) != 0)
        return -1;
    return 0;
}

int protect_eg_read_s(protect_br_t *r, int *out_r)
{
    int zeros = 0;
    uint32_t bit = 0, code = 0;
    int u;
    if (!r || !out_r)
        return -1;
    /* The wire code is z zero bits followed by the (z+1)-bit binary
     * representation of u+1, whose top bit is 1.  Read the zero prefix and
     * that leading 1 together, then the remaining z suffix bits. */
    for (;;)
    {
        if (protect_br_get(r, 1, &bit) != 0)
            return -1;
        if (bit)
        {
            code = 1; /* top bit of u+1 */
            break;
        }
        ++zeros;
        if (zeros >= 32)
        {
            r->error = 1;
            return -1;
        }
    }
    if (zeros > 0)
    {
        uint32_t suffix = 0;
        if (protect_br_get(r, zeros, &suffix) != 0)
            return -1;
        code = (code << zeros) | suffix;
    }
    u = (int)code - 1;
    if (u == 0)
        *out_r = 0;
    else if (u & 1)
        *out_r = (u + 1) / 2; /* u = 2r-1 for r > 0 */
    else
        *out_r = -(u / 2);    /* u = -2r for r <= 0 */
    return 0;
}

/* ------------------------------------------------------------------ */
/* Leaf syntax                                                         */
/* ------------------------------------------------------------------ */

int protect_leaf_bits(const protect_leaf_t *l)
{
    int bits = 1; /* pred type */
    int i;
    if (!l)
        return -1;
    if (l->pred_type == 0) {
        bits += 4;
    } else if (l->pred_type == 1) {
        bits += 2 + protect_eg_s_bits(l->mvx) + protect_eg_s_bits(l->mvy);
    } else {
        return -1;
    }
    for (i = 0; i < PROTECT_LEAF_RES_N; ++i)
        bits += protect_eg_s_bits(l->res[i]);
    return bits;
}

int protect_leaf_write(protect_bw_t *w, const protect_leaf_t *l)
{
    int i;
    if (!w || !l)
        return -1;
    if (protect_bw_put(w, 1, (uint32_t)l->pred_type) != 0)
        return -1;
    if (l->pred_type == 0) {
        if (protect_bw_put(w, 4, (uint32_t)l->intra_mode) != 0)
            return -1;
    } else if (l->pred_type == 1) {
        if (protect_bw_put(w, 2, (uint32_t)l->ref_idx) != 0)
            return -1;
        if (protect_eg_write_s(w, l->mvx) != 0 || protect_eg_write_s(w, l->mvy) != 0)
            return -1;
    } else {
        w->error = 1;
        return -1;
    }
    for (i = 0; i < PROTECT_LEAF_RES_N; ++i) {
        if (protect_eg_write_s(w, (int)l->res[i]) != 0)
            return -1;
    }
    return 0;
}

int protect_leaf_read(protect_br_t *r, protect_leaf_t *l, int is_i_frame,
                      int num_intra_modes, int num_ref)
{
    uint32_t v = 0;
    int i, rv;
    if (!r || !l)
        return -1;
    memset(l, 0, sizeof(*l));

    if (protect_br_get(r, 1, &v) != 0)
        return -1;
    l->pred_type = (int)v;

    if (l->pred_type == 0) {
        if (protect_br_get(r, 4, &v) != 0)
            return -1;
        l->intra_mode = (int)v;
        if (l->intra_mode >= PROTECT_MAX_INTRA_MODES ||
            l->intra_mode >= num_intra_modes) {
            r->error = 1;
            return -1;
        }
    } else if (l->pred_type == 1) {
        if (is_i_frame) {
            r->error = 1; /* I frames cannot carry inter prediction */
            return -1;
        }
        if (protect_br_get(r, 2, &v) != 0)
            return -1;
        l->ref_idx = (int)v;
        if (l->ref_idx >= PROTECT_MAX_REF_IDX || l->ref_idx >= num_ref) {
            r->error = 1;
            return -1;
        }
        if (protect_eg_read_s(r, &l->mvx) != 0 ||
            protect_eg_read_s(r, &l->mvy) != 0)
            return -1;
        if (l->mvx < -32768 || l->mvx > 32767 ||
            l->mvy < -32768 || l->mvy > 32767) {
            r->error = 1;
            return -1;
        }
    } else {
        r->error = 1;
        return -1;
    }

    for (i = 0; i < PROTECT_LEAF_RES_N; ++i) {
        if (protect_eg_read_s(r, &rv) != 0)
            return -1;
        if (rv < -255 || rv > 255) {
            r->error = 1;
            return -1;
        }
        l->res[i] = (int16_t)rv;
    }
    return r->error ? -1 : 0;
}

/* ------------------------------------------------------------------ */
/* Residual / reconstruction                                           */
/* ------------------------------------------------------------------ */

void protect_compute_residual(const uint8_t *orig, int ostride, int oy, int ox,
                              const uint8_t *pred, int pstride, int size,
                              int16_t *res)
{
    int y, x;
    for (y = 0; y < size; ++y) {
        for (x = 0; x < size; ++x) {
            int o = orig[(oy + y) * ostride + (ox + x)];
            int p = pred[y * pstride + x];
            res[y * size + x] = (int16_t)(o - p);
        }
    }
}

int protect_apply_residual(const uint8_t *pred, int pstride,
                           const int16_t *res, int size,
                           uint8_t *dst, int dstride)
{
    int y, x;
    int *values = (int *)malloc((size_t)size * size * sizeof(int));
    if (!values)
        return -1;
    for (y = 0; y < size; ++y) {
        for (x = 0; x < size; ++x) {
            int v = (int)pred[y * pstride + x] + (int)res[y * size + x];
            if (v < 0 || v > 255) {
                free(values);
                return -1; /* never clip to swallow an error */
            }
            values[y * size + x] = v;
        }
    }
    for (y = 0; y < size; ++y)
        for (x = 0; x < size; ++x)
            dst[y * dstride + x] = (uint8_t)values[y * size + x];
    free(values);
    return 0;
}

int protect_residual_any_nonzero(const int16_t *res, int n)
{
    int i;
    for (i = 0; i < n; ++i)
        if (res[i] != 0)
            return 1;
    return 0;
}

/* Read a per-frame bitmap already positioned at br.  Declared here because
 * protect.h mentions struct protect_br only as a forward tag; including the
 * full definition via protect.h itself is not possible (the typedef is
 * defined in the same header before this point in translation units that
 * include protect.h directly, but protect.c includes protect.h so the type
 * is complete). */
int protect_map_read_frame_bits(protect_map_t *m, int frame, protect_br_t *br)
{
    int i;
    if (!m || !br || m->units_per_frame <= 0)
        return -1;
    if (protect_map_ensure_frame(m, frame) != 0)
        return -1;
    for (i = 0; i < m->units_per_frame; ++i) {
        uint32_t b = 0;
        if (protect_br_get(br, 1, &b) != 0)
            return -1;
        m->unit[(size_t)frame * m->units_per_frame + i] = (unsigned char)b;
    }
    return br->error ? -1 : 0;
}
