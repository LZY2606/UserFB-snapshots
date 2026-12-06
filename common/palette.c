/*
 * Palette block coding for Thor - implementation.
 *
 * See palette.h and doc/palette.md for the wire format and the cache
 * transaction rules.  This file is built as part of the scalar library and
 * is shared by Thorenc, Thordec and tests/palette_checks.c.
 */

#include "palette.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Observer                                                            */
/* ------------------------------------------------------------------ */

palette_observer_t palette_observer;

static int palette_trace_enabled(void)
{
    static int checked = 0;
    static int enabled = 0;
    if (!checked) {
        const char *e = getenv("THOR_PALETTE_TRACE");
        enabled = e != NULL && e[0] != '0';
        checked = 1;
    }
    return enabled;
}

void palette_observer_reset(void)
{
    memset(&palette_observer, 0, sizeof(palette_observer));
    palette_observer.enabled = 1;
}

static void observer_push(const palette_event_t *ev)
{
    if (!palette_observer.enabled)
        return;
    if (palette_observer.count < PALETTE_OBSERVER_CAP)
        palette_observer.events[palette_observer.count++] = *ev;
}

void palette_observer_note_restore(const palette_cache_t *before,
                                   const palette_cache_t *after)
{
    palette_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = PAL_EV_RESTORE;
    if (before) {
        ev.cache_count_before = before->count;
        memcpy(ev.cache_before, before->entry,
               (size_t)before->count * sizeof(palette_color_t));
    }
    if (after) {
        ev.cache_count_after = after->count;
        memcpy(ev.cache_after, after->entry,
               (size_t)after->count * sizeof(palette_color_t));
    }
    if (palette_observer.enabled)
        palette_observer.cache_restores++;
    observer_push(&ev);
}

void palette_trace_commit(int xpos, int ypos, int size, int k,
                          int escape_count, const palette_cache_t *cache)
{
    if (!palette_trace_enabled() || !cache)
        return;
    fprintf(stderr, "PALETTE_COMMIT x=%d y=%d size=%d K=%d escape=%d cache_n=%d:",
            xpos, ypos, size, k, escape_count, cache->count);
    for (int i = 0; i < cache->count; i++)
        fprintf(stderr, " (%02x%02x%02x)", cache->entry[i].y,
                cache->entry[i].u, cache->entry[i].v);
    fputc('\n', stderr);
}

/* ------------------------------------------------------------------ */
/* Cache                                                               */
/* ------------------------------------------------------------------ */

void palette_cache_reset(palette_cache_t *cache)
{
    if (cache)
        cache->count = 0;
}

void palette_cache_snapshot(const palette_cache_t *cache,
                           palette_cache_t *snapshot)
{
    if (!cache || !snapshot)
        return;
    *snapshot = *cache;
}

void palette_cache_restore(palette_cache_t *cache,
                           const palette_cache_t *snapshot)
{
    if (!cache || !snapshot)
        return;
    palette_cache_t before = *cache;
    *cache = *snapshot;
    palette_observer_note_restore(&before, cache);
}

int palette_cache_find(const palette_cache_t *cache, palette_color_t color)
{
    if (!cache)
        return -1;
    for (int i = 0; i < cache->count; i++) {
        if (cache->entry[i].y == color.y &&
            cache->entry[i].u == color.u &&
            cache->entry[i].v == color.v)
            return i;
    }
    return -1;
}

static int color_in_table(const palette_color_t *table, int k,
                          palette_color_t color)
{
    for (int i = 0; i < k; i++) {
        if (table[i].y == color.y && table[i].u == color.u &&
            table[i].v == color.v)
            return 1;
    }
    return 0;
}

void palette_cache_commit(palette_cache_t *cache,
                          const palette_color_t *table, int k)
{
    if (!cache || !table || k <= 0 || k > PALETTE_K_MAX)
        return;

    palette_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = PAL_EV_COMMIT;
    ev.k = k;
    memcpy(ev.table, table, (size_t)k * sizeof(palette_color_t));
    ev.cache_count_before = cache->count;
    memcpy(ev.cache_before, cache->entry,
           (size_t)cache->count * sizeof(palette_color_t));

    palette_color_t next[PALETTE_CACHE_SIZE];
    int n = 0;
    for (int j = 0; j < k && n < PALETTE_CACHE_SIZE; j++)
        next[n++] = table[j];
    for (int i = 0; i < cache->count && n < PALETTE_CACHE_SIZE; i++) {
        if (!color_in_table(table, k, cache->entry[i]))
            next[n++] = cache->entry[i];
    }
    memcpy(cache->entry, next, (size_t)n * sizeof(palette_color_t));
    cache->count = n;

    ev.cache_count_after = n;
    memcpy(ev.cache_after, cache->entry,
           (size_t)n * sizeof(palette_color_t));
    if (palette_observer.enabled)
        palette_observer.cache_commits++;
    observer_push(&ev);
}

int palette_index_width(int k)
{
    int w = 0;
    int values = k + 1; /* indices 0..k, where k is escape */
    while ((1 << w) < values)
        w++;
    return w; /* k=1 -> 1, k=2..3 -> 2, k=4..7 -> 3, k=8 -> 4 */
}

/* ------------------------------------------------------------------ */
/* Table construction                                                  */
/* ------------------------------------------------------------------ */

typedef struct {
    palette_color_t color;
    int count;
} palette_color_count_t;

static int palette_color_compare(const void *a, const void *b)
{
    const palette_color_count_t *ca = (const palette_color_count_t *)a;
    const palette_color_count_t *cb = (const palette_color_count_t *)b;
    if (ca->count != cb->count)
        return cb->count - ca->count; /* descending count */
    if (ca->color.y != cb->color.y)
        return ca->color.y < cb->color.y ? -1 : 1;
    if (ca->color.u != cb->color.u)
        return ca->color.u < cb->color.u ? -1 : 1;
    if (ca->color.v != cb->color.v)
        return ca->color.v < cb->color.v ? -1 : 1;
    return 0;
}

int palette_build_table(const uint8_t *y, const uint8_t *u, const uint8_t *v,
                        int size, palette_color_t table[PALETTE_K_MAX])
{
    if (!y || !u || !v || size < PALETTE_BLOCK_MIN || size > PALETTE_BLOCK_MAX)
        return 1;

    const int npix = size * size;
    palette_color_count_t colors[PALETTE_BLOCK_MAX * PALETTE_BLOCK_MAX];
    int nd = 0;

    for (int p = 0; p < npix; p++) {
        palette_color_t c = { y[p], u[p], v[p] };
        int found = -1;
        for (int i = 0; i < nd; i++) {
            if (colors[i].color.y == c.y && colors[i].color.u == c.u &&
                colors[i].color.v == c.v) {
                found = i;
                break;
            }
        }
        if (found >= 0) {
            colors[found].count++;
        } else {
            colors[nd].color = c;
            colors[nd].count = 1;
            nd++;
        }
    }

    qsort(colors, (size_t)nd, sizeof(colors[0]), palette_color_compare);

    int k = nd < PALETTE_K_MAX ? nd : PALETTE_K_MAX;
    for (int i = 0; i < k; i++)
        table[i] = colors[i].color;
    return k;
}

/* ------------------------------------------------------------------ */
/* Flat bit writer / reader (MSB-first)                                */
/* ------------------------------------------------------------------ */

void palette_writer_init(palette_writer_t *w, uint8_t *buf, int cap_bytes)
{
    memset(w, 0, sizeof(*w));
    w->buf = buf;
    w->cap_bytes = cap_bytes;
}

int palette_writer_put(palette_writer_t *w, int n, uint32_t value)
{
    if (!w || w->error || n <= 0 || n > 32)
        return PALETTE_ERR_IO;
    for (int bit = n - 1; bit >= 0; bit--) {
        int byte = w->bitpos >> 3;
        int shift = 7 - (w->bitpos & 7);
        if (byte >= w->cap_bytes) {
            w->error = 1;
            return PALETTE_ERR_TRUNC;
        }
        if ((value >> bit) & 1u)
            w->buf[byte] |= (uint8_t)(1u << shift);
        else
            w->buf[byte] &= (uint8_t)~(1u << shift);
        w->bitpos++;
    }
    return PALETTE_OK;
}

int palette_writer_byte_length(const palette_writer_t *w)
{
    return (w->bitpos + 7) >> 3;
}

static int flat_writer_write(void *ctx, int n, uint32_t value)
{
    return palette_writer_put((palette_writer_t *)ctx, n, value);
}

static const palette_bitio_t flat_writer_io = { flat_writer_write, NULL };

const palette_bitio_t *palette_writer_io(void)
{
    return &flat_writer_io;
}

void palette_reader_init(palette_reader_t *r, const uint8_t *buf, int len_bytes)
{
    memset(r, 0, sizeof(*r));
    r->buf = buf;
    r->len_bytes = len_bytes;
}

int palette_reader_get(palette_reader_t *r, int n, uint32_t *value)
{
    if (!r || !value || r->error || n <= 0 || n > 32)
        return PALETTE_ERR_IO;
    uint32_t v = 0;
    for (int i = 0; i < n; i++) {
        int bitpos = r->bitpos++;
        int byte = bitpos >> 3;
        int shift = 7 - (bitpos & 7);
        if (byte >= r->len_bytes) {
            r->error = 1;
            return PALETTE_ERR_TRUNC;
        }
        v = (v << 1) | ((r->buf[byte] >> shift) & 1u);
    }
    *value = v;
    return PALETTE_OK;
}

static int flat_reader_read(void *ctx, int n, uint32_t *value)
{
    return palette_reader_get((palette_reader_t *)ctx, n, value);
}

static const palette_bitio_t flat_reader_io = { NULL, flat_reader_read };

const palette_bitio_t *palette_reader_io(void)
{
    return &flat_reader_io;
}

/* ------------------------------------------------------------------ */
/* Shared prediction rule                                             */
/* ------------------------------------------------------------------ */

/* Symbol map value: 0..K-1 table index, PALETTE_ESCAPE(k) (=K) escape. */
static int palette_predict_index(const int *symmap, int p, int size, int k)
{
    int x = p % size;
    int y = p / size;
    if (x > 0) {
        int left = symmap[p - 1];
        if (left != PALETTE_ESCAPE(k))
            return left;
    }
    if (y > 0) {
        int top = symmap[p - size];
        if (top != PALETTE_ESCAPE(k))
            return top;
    }
    return 0;
}

static palette_color_t triplet_color(uint32_t v)
{
    palette_color_t c;
    c.y = (uint8_t)((v >> 16) & 0xffu);
    c.u = (uint8_t)((v >> 8) & 0xffu);
    c.v = (uint8_t)(v & 0xffu);
    return c;
}

static uint32_t color_triplet(const palette_color_t *c)
{
    return ((uint32_t)c->y << 16) | ((uint32_t)c->u << 8) | c->v;
}

/* ------------------------------------------------------------------ */
/* Encoder                                                             */
/* ------------------------------------------------------------------ */

int palette_encode_block(const palette_bitio_t *io, void *ctx,
                         int xpos, int ypos, int size,
                         const uint8_t *y, const uint8_t *u, const uint8_t *v,
                         const palette_cache_t *cache_start, int final_phase,
                         palette_color_t table_out[PALETTE_K_MAX],
                         int *k_out, int *escape_count_out)
{
    if (!io || !io->write_bits || !y || !u || !v || !cache_start || !table_out)
        return PALETTE_ERR_IO;
    if (size != 8 && size != 16 && size != 32)
        return PALETTE_ERR_SIZE;

    palette_color_t table[PALETTE_K_MAX];
    int k = palette_build_table(y, u, v, size, table);
    if (k <= 0)
        return PALETTE_ERR_SIZE;

    int npix = size * size;
    int symmap[PALETTE_BLOCK_MAX * PALETTE_BLOCK_MAX];
    int escape_count = 0;

    for (int p = 0; p < npix; p++) {
        palette_color_t c = { y[p], u[p], v[p] };
        int idx = -1;
        for (int t = 0; t < k; t++) {
            if (table[t].y == c.y && table[t].u == c.u && table[t].v == c.v) {
                idx = t;
                break;
            }
        }
        if (idx < 0) {
            idx = PALETTE_ESCAPE(k);
            escape_count++;
        }
        symmap[p] = idx;
    }

    /* K is signalled as K-1 in 3 bits. */
    if (io->write_bits(ctx, 3, (uint32_t)(k - 1)) != 0)
        return PALETTE_ERR_IO;

    /* Table entries, coded relative to the cache at block start.  The cache
     * is read-only while the table is being written. */
    int table_hit[PALETTE_K_MAX];
    int table_pos[PALETTE_K_MAX];
    for (int j = 0; j < k; j++) {
        int pos = palette_cache_find(cache_start, table[j]);
        table_hit[j] = pos >= 0 ? 1 : 0;
        table_pos[j] = pos;
        if (pos >= 0) {
            if (io->write_bits(ctx, 1, 1) != 0)
                return PALETTE_ERR_IO; /* cache hit */
            if (io->write_bits(ctx, 4, (uint32_t)pos) != 0)
                return PALETTE_ERR_IO;
        } else {
            if (io->write_bits(ctx, 1, 0) != 0)
                return PALETTE_ERR_IO; /* literal triplet follows */
            if (io->write_bits(ctx, 24, color_triplet(&table[j])) != 0)
                return PALETTE_ERR_IO;
        }
    }

    /* Index map in raster order. */
    int w = palette_index_width(k);
    for (int p = 0; p < npix; p++) {
        int pred = palette_predict_index(symmap, p, size, k);
        int sym = symmap[p];
        if (sym == pred) {
            /* Prediction hit: a single 0 bit. */
            if (io->write_bits(ctx, 1, 0) != 0)
                return PALETTE_ERR_IO;
        } else {
            /* Miss: 1 followed by w-bit index (K == escape). */
            if (io->write_bits(ctx, 1, 1) != 0)
                return PALETTE_ERR_IO;
            if (io->write_bits(ctx, w, (uint32_t)sym) != 0)
                return PALETTE_ERR_IO;
            if (sym == PALETTE_ESCAPE(k)) {
                palette_color_t c = { y[p], u[p], v[p] };
                if (io->write_bits(ctx, 24, color_triplet(&c)) != 0)
                    return PALETTE_ERR_IO;
            }
        }
    }

    memcpy(table_out, table, (size_t)k * sizeof(palette_color_t));
    if (k_out)
        *k_out = k;
    if (escape_count_out)
        *escape_count_out = escape_count;

    if (palette_observer.enabled) {
        palette_event_t ev;
        memset(&ev, 0, sizeof(ev));
        ev.kind = PAL_EV_ENCODE;
        ev.xpos = xpos;
        ev.ypos = ypos;
        ev.size = size;
        ev.phase = final_phase ? 1 : 0;
        ev.k = k;
        ev.escape_count = escape_count;
        memcpy(ev.table, table, sizeof(ev.table));
        memcpy(ev.table_hit, table_hit, sizeof(ev.table_hit));
        memcpy(ev.table_pos, table_pos, sizeof(ev.table_pos));
        ev.cache_count_before = cache_start->count;
        memcpy(ev.cache_before, cache_start->entry,
               (size_t)cache_start->count * sizeof(palette_color_t));
        palette_observer.encode_calls++;
        if (final_phase) {
            palette_observer.final_encode_calls++;
            palette_observer.committed_blocks++;
            palette_observer.escape_pixels += escape_count;
        }
        observer_push(&ev);
    }
    return PALETTE_OK;
}

/* ------------------------------------------------------------------ */
/* Decoder                                                             */
/* ------------------------------------------------------------------ */

int palette_decode_block(const palette_bitio_t *io, void *ctx,
                         int xpos, int ypos, int size,
                         const palette_cache_t *cache_start,
                         uint8_t *out_y, uint8_t *out_u, uint8_t *out_v,
                         palette_color_t table_out[PALETTE_K_MAX],
                         int *k_out, int *escape_count_out)
{
    if (!io || !io->read_bits || !cache_start || !out_y || !out_u || !out_v ||
        !table_out)
        return PALETTE_ERR_IO;
    if (size != 8 && size != 16 && size != 32)
        return PALETTE_ERR_SIZE;

    uint32_t km1 = 0;
    if (io->read_bits(ctx, 3, &km1) != 0)
        return PALETTE_ERR_TRUNC;
    int k = (int)km1 + 1; /* 1..8 */
    if (k < 1 || k > PALETTE_K_MAX)
        return PALETTE_ERR_RANGE;

    palette_color_t table[PALETTE_K_MAX];
    int table_hit[PALETTE_K_MAX];
    int table_pos[PALETTE_K_MAX];

    for (int j = 0; j < k; j++) {
        uint32_t flag = 0;
        if (io->read_bits(ctx, 1, &flag) != 0)
            return PALETTE_ERR_TRUNC;
        if (flag) {
            uint32_t pos = 0;
            if (io->read_bits(ctx, 4, &pos) != 0)
                return PALETTE_ERR_TRUNC;
            if ((int)pos >= cache_start->count)
                return PALETTE_ERR_CACHE_POS; /* valid positions are 0..count-1 */
            table_hit[j] = 1;
            table_pos[j] = (int)pos;
            table[j] = cache_start->entry[pos];
        } else {
            uint32_t trip = 0;
            if (io->read_bits(ctx, 24, &trip) != 0)
                return PALETTE_ERR_TRUNC;
            table_hit[j] = 0;
            table_pos[j] = -1;
            table[j] = triplet_color(trip);
        }
        /* Reject duplicate table entries. */
        for (int t = 0; t < j; t++) {
            if (table[t].y == table[j].y && table[t].u == table[j].u &&
                table[t].v == table[j].v)
                return PALETTE_ERR_DUP_TABLE;
        }
    }

    int npix = size * size;
    int symmap[PALETTE_BLOCK_MAX * PALETTE_BLOCK_MAX];
    int escape_count = 0;
    int w = palette_index_width(k);

    for (int p = 0; p < npix; p++) {
        int pred = palette_predict_index(symmap, p, size, k);
        uint32_t hit = 0;
        if (io->read_bits(ctx, 1, &hit) != 0)
            return PALETTE_ERR_TRUNC;

        int sym;
        palette_color_t c;
        if (hit == 0) {
            /* Prediction hit: the symbol is the derived prediction. */
            sym = pred;
            c = table[sym];
        } else {
            uint32_t idx = 0;
            if (io->read_bits(ctx, w, &idx) != 0)
                return PALETTE_ERR_TRUNC;
            if ((int)idx > k)
                return PALETTE_ERR_RANGE; /* only 0..k are defined */
            sym = (int)idx;
            if (sym == PALETTE_ESCAPE(k)) {
                uint32_t trip = 0;
                if (io->read_bits(ctx, 24, &trip) != 0)
                    return PALETTE_ERR_TRUNC;
                c = triplet_color(trip);
                escape_count++;
            } else {
                c = table[sym];
            }
        }
        symmap[p] = sym;
        out_y[p] = c.y;
        out_u[p] = c.u;
        out_v[p] = c.v;
    }

    memcpy(table_out, table, (size_t)k * sizeof(palette_color_t));
    if (k_out)
        *k_out = k;
    if (escape_count_out)
        *escape_count_out = escape_count;

    if (palette_observer.enabled) {
        palette_event_t ev;
        memset(&ev, 0, sizeof(ev));
        ev.kind = PAL_EV_DECODE;
        ev.xpos = xpos;
        ev.ypos = ypos;
        ev.size = size;
        ev.k = k;
        ev.escape_count = escape_count;
        memcpy(ev.table, table, sizeof(ev.table));
        memcpy(ev.table_hit, table_hit, sizeof(ev.table_hit));
        memcpy(ev.table_pos, table_pos, sizeof(ev.table_pos));
        ev.cache_count_before = cache_start->count;
        memcpy(ev.cache_before, cache_start->entry,
               (size_t)cache_start->count * sizeof(palette_color_t));
        palette_observer.decode_calls++;
        palette_observer.decoded_blocks++;
        palette_observer.escape_pixels += escape_count;
        observer_push(&ev);
    }
    return PALETTE_OK;
}
