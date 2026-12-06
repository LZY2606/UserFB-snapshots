/*
 * Palette (PAL) block coding for Thor, task extension.
 *
 * A palette leaf block (sizes 8/16/32, 8-bit I444) codes every pixel as a
 * Y/U/V triplet that shares one index into a per-block palette of at most 8
 * distinct colors.  Colors outside the palette are carried as "escape"
 * symbols followed by the original 24-bit triplet, so the mode is lossless
 * before the loop filters.
 *
 * The bit layout is specified in doc/palette.md.  All multi-bit fields are
 * packed MSB-first, exactly like Thor's fixed-length (FLC) fields.
 *
 * This module is deliberately independent of the encoder/decoder stream
 * types: the production codec supplies a palette_bitio_t adapter backed by
 * its own bit writer/reader, while tests and tooling can use the flat
 * palette_writer_t/palette_reader_t adapters.
 */

#ifndef COMMON_PALETTE_H
#define COMMON_PALETTE_H

#include <stdint.h>
#include <stddef.h>

#define PALETTE_CACHE_SIZE 16
#define PALETTE_K_MAX      8
#define PALETTE_BLOCK_MIN  8
#define PALETTE_BLOCK_MAX  32

/* Versioned extension prefix prepended to the first packet payload when
 * -palette 1 is used.  The outer 4-byte big-endian packet length includes
 * these six bytes. */
#define PALETTE_PREFIX_BYTES 6
#define PALETTE_PREFIX_0     0x00
#define PALETTE_PREFIX_1     0x00
#define PALETTE_MAGIC_2      0x54 /* 'T' */
#define PALETTE_MAGIC_3      0x50 /* 'P' */
#define PALETTE_VERSION      1
#define PALETTE_FLAG_PALETTE 0x01
#define PALETTE_FLAGS_KNOWN  0x01

/* Escape symbol value: the palette index field has w = ceil(log2(K+1))
 * bits and the escape index is K (one past the last table index). */
#define PALETTE_ESCAPE(k) (k)

typedef struct {
    uint8_t y;
    uint8_t u;
    uint8_t v;
} palette_color_t;

typedef struct {
    palette_color_t entry[PALETTE_CACHE_SIZE]; /* entry[0] is most recent */
    int count;
} palette_cache_t;

/* ------------------------------------------------------------------ */
/* 16-entry committed color cache                                     */
/* ------------------------------------------------------------------ */

void palette_cache_reset(palette_cache_t *cache);
void palette_cache_snapshot(const palette_cache_t *cache, palette_cache_t *snapshot);
void palette_cache_restore(palette_cache_t *cache, const palette_cache_t *snapshot);

/* Commit one finally selected palette block: prepend its table entries in
 * table order, then keep old cache entries that are not duplicated by the
 * table, truncating to PALETTE_CACHE_SIZE.  `table` must contain k mutually
 * distinct colors (1 <= k <= PALETTE_K_MAX). */
void palette_cache_commit(palette_cache_t *cache,
                          const palette_color_t *table, int k);

/* Return the position of `color` in the cache (0..count-1), or -1. */
int palette_cache_find(const palette_cache_t *cache, palette_color_t color);

/* Bit width of an index field for K table entries: ceil(log2(K+1)). */
int palette_index_width(int k);

/* ------------------------------------------------------------------ */
/* Palette construction                                                */
/* ------------------------------------------------------------------ */

/* Count Y/U/V triplet occurrences in a size x size I444 block whose three
 * planes have compact stride `size`.  Select the first min(8, distinct)
 * colors after sorting by occurrence count descending and, for equal counts,
 * by (Y,U,V) lexicographic ascending.  Returns K (1..8) and fills table in
 * that order. */
int palette_build_table(const uint8_t *y, const uint8_t *u, const uint8_t *v,
                        int size, palette_color_t table[PALETTE_K_MAX]);

/* ------------------------------------------------------------------ */
/* Bit-level IO abstraction (MSB-first)                                */
/* ------------------------------------------------------------------ */

typedef struct palette_bitio {
    /* Write/read n bits (n <= 32).  Return 0 on success, negative on a
     * stream error (e.g. truncation). */
    int (*write_bits)(void *ctx, int n, uint32_t value);
    int (*read_bits)(void *ctx, int n, uint32_t *value);
} palette_bitio_t;

/* Error codes returned by the block codecs. */
enum {
    PALETTE_OK            = 0,
    PALETTE_ERR_TRUNC     = -1, /* not enough bits in the stream */
    PALETTE_ERR_RANGE     = -2, /* index/K/field out of range */
    PALETTE_ERR_CACHE_POS = -3, /* cache hit position invalid */
    PALETTE_ERR_DUP_TABLE = -4, /* duplicate table entry */
    PALETTE_ERR_SIZE      = -5, /* unsupported block size */
    PALETTE_ERR_IO        = -6  /* adapter failure */
};

/* Encode one complete palette leaf block syntax:
 *   u(3) K-1, table entries (cache relative), raster index map.
 * cache_start is the committed cache at block start and is only read.
 * final_phase is 1 for the production commit write (observation only);
 * trial/RDO writes pass 0.  On success the selected table and K are
 * returned so the caller can commit the cache after the block is finally
 * selected.  escape_count_out may be NULL. */
int palette_encode_block(const palette_bitio_t *io, void *ctx,
                         int xpos, int ypos, int size,
                         const uint8_t *y, const uint8_t *u, const uint8_t *v,
                         const palette_cache_t *cache_start, int final_phase,
                         palette_color_t table_out[PALETTE_K_MAX],
                         int *k_out, int *escape_count_out);

/* Decode one complete palette leaf block syntax and reconstruct the lossless
 * triplets into out_y/out_u/out_v (size*size bytes each).  cache_start is
 * the committed cache at block start; it is not modified.  On success the
 * decoded table/K are returned; the caller commits the cache only after the
 * whole block syntax is valid and the pixels are in the reconstructed
 * picture. */
int palette_decode_block(const palette_bitio_t *io, void *ctx,
                         int xpos, int ypos, int size,
                         const palette_cache_t *cache_start,
                         uint8_t *out_y, uint8_t *out_u, uint8_t *out_v,
                         palette_color_t table_out[PALETTE_K_MAX],
                         int *k_out, int *escape_count_out);

/* ------------------------------------------------------------------ */
/* Flat byte-buffer adapters (tests / standalone tools)                */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t *buf;
    int cap_bytes;
    int bitpos; /* bits written */
    int error;
} palette_writer_t;

void palette_writer_init(palette_writer_t *w, uint8_t *buf, int cap_bytes);
int palette_writer_put(palette_writer_t *w, int n, uint32_t value);
int palette_writer_byte_length(const palette_writer_t *w);
const palette_bitio_t *palette_writer_io(void);

typedef struct {
    const uint8_t *buf;
    int len_bytes;
    int bitpos; /* bits read */
    int error;
} palette_reader_t;

void palette_reader_init(palette_reader_t *r, const uint8_t *buf, int len_bytes);
int palette_reader_get(palette_reader_t *r, int n, uint32_t *value);
const palette_bitio_t *palette_reader_io(void);

/* ------------------------------------------------------------------ */
/* Read-only observation trace (tests and optional diagnostics)        */
/* ------------------------------------------------------------------ */

typedef enum {
    PAL_EV_ENCODE = 1, /* palette block syntax produced */
    PAL_EV_DECODE = 2, /* palette block syntax decoded */
    PAL_EV_COMMIT = 3, /* cache committed after a selected block */
    PAL_EV_RESTORE = 4  /* cache restored to a transaction snapshot */
} palette_event_kind_t;

typedef struct {
    int kind;
    int xpos;
    int ypos;
    int size;
    int phase;                 /* encode: 0 trial, 1 final commit */
    int k;
    int escape_count;
    palette_color_t table[PALETTE_K_MAX]; /* decoded/encoded table order */
    int table_hit[PALETTE_K_MAX];  /* per table entry: 1 = cache hit */
    int table_pos[PALETTE_K_MAX];  /* cache position when hit */
    int cache_count_before;
    palette_color_t cache_before[PALETTE_CACHE_SIZE];
    int cache_count_after;
    palette_color_t cache_after[PALETTE_CACHE_SIZE];
} palette_event_t;

#define PALETTE_OBSERVER_CAP 8192

typedef struct {
    int enabled;
    int count;
    palette_event_t events[PALETTE_OBSERVER_CAP];
    int encode_calls;
    int final_encode_calls;
    int decode_calls;
    int committed_blocks; /* final-phase encodes that were committed */
    int decoded_blocks;
    int escape_pixels;    /* from final-phase encodes */
    int cache_commits;
    int cache_restores;
} palette_observer_t;

extern palette_observer_t palette_observer;

void palette_observer_reset(void);
/* Emit a PAL_EV_RESTORE trace entry (used by the codec transaction layer). */
void palette_observer_note_restore(const palette_cache_t *before,
                                   const palette_cache_t *after);
/* Optional stderr trace, enabled by THOR_PALETTE_TRACE=1. */
void palette_trace_commit(int xpos, int ypos, int size, int k,
                          int escape_count, const palette_cache_t *cache);

#endif /* COMMON_PALETTE_H */
