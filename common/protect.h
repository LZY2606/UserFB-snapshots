/*
 * common/protect.h - Pixel-exact protection domains for Thorenc/Thordec.
 *
 * A protection map is a text file:
 *
 *     THOR_PROTECT_V1 width height frames
 *
 * followed, in display-frame order and raster order inside each frame, by
 * (width/8)*(height/8) bits, each a single '0' or '1' character.  The bits
 * are only separated by whitespace.  A '1' protects one 8x8 luma unit and
 * the two collocated 4x4 chroma regions (4:2:0).
 *
 * The same module owns the signed Exp-Golomb coding used by the protect leaf
 * syntax (MVs and exact residuals), the bounded bit reader/writer used by the
 * production decoder path and by the unit tests, and the strict residual /
 * reconstruction helpers.  It is deliberately independent of the encoder and
 * decoder stream types so it can be linked into the task test binary.
 */

#ifndef THOR_COMMON_PROTECT_H
#define THOR_COMMON_PROTECT_H

#include <stdint.h>
#include <stddef.h>

#define PROTECT_TAG "THOR_PROTECT_V1"
#define PROTECT_VERSION 1
#define PROTECT_MAGIC_LEN 5

/* First packet prefix inserted before the original sequence header:
 * 00 00 54 4c 01 ("TL" = Thor protect Link? version byte = PROTECT_VERSION). */
extern const unsigned char protect_magic[PROTECT_MAGIC_LEN];

#define PROTECT_UNIT_SIZE 8
#define PROTECT_LUMA_SAMPLES (PROTECT_UNIT_SIZE * PROTECT_UNIT_SIZE) /* 64 */
#define PROTECT_CHROMA_SAMPLES (4 * 4)                                /* 16 */
#define PROTECT_LEAF_RES_N (PROTECT_LUMA_SAMPLES + 2 * PROTECT_CHROMA_SAMPLES) /* 96 */

#define PROTECT_PLANE_Y 0
#define PROTECT_PLANE_U 1
#define PROTECT_PLANE_V 2

#define PROTECT_MAX_INTRA_MODES 10
#define PROTECT_MAX_REF_IDX 3

/* ------------------------------------------------------------------ */
/* Protection map                                                      */
/* ------------------------------------------------------------------ */

typedef struct
{
    int width;
    int height;
    int frames;          /* number of frames currently stored */
    int ux;              /* width / 8 */
    int uy;              /* height / 8 */
    int units_per_frame; /* ux * uy */
    unsigned char *unit; /* frames * units_per_frame, one byte per unit (0/1) */
    int cap_frames;
} protect_map_t;

void protect_map_init(protect_map_t *m);
void protect_map_free(protect_map_t *m);

/* Encoder side: parse and validate a mask text file against the codec
 * geometry and frame count.  Returns 0 on success, -1 on any problem
 * (a human readable reason is written to err when non-NULL). */
int protect_map_load_file(const char *path, int want_width, int want_height,
                          int want_frames, protect_map_t *out,
                          char *err, size_t err_size);
int protect_map_parse_text(const char *text, size_t len,
                            int want_width, int want_height, int want_frames,
                            protect_map_t *out, char *err, size_t err_size);

/* Decoder side: geometry comes from the sequence header; frames are appended
 * as their per-frame bitmap is read from the stream. */
int protect_map_init_geometry(protect_map_t *m, int width, int height);
int protect_map_ensure_frame(protect_map_t *m, int frame);
int protect_map_set_unit(protect_map_t *m, int frame, int ux, int uy, int value);

/* Queries.  Out-of-range / missing frames report "not protected". */
int protect_map_unit(const protect_map_t *m, int frame, int ux, int uy);

/* True if the node rectangle [y, y+size) x [x, x+size) (luma coordinates,
 * square coding node) overlaps any protected 8x8 unit. */
int protect_node_intersects(const protect_map_t *m, int frame,
                            int y, int x, int size);

/* Sample-level predicates used by the loop filters.  Plane 0 uses full luma
 * coordinates; planes 1/2 use 4:2:0 chroma coordinates. */
int protect_sample_plane(const protect_map_t *m, int frame, int plane,
                         int x, int y);

/* ------------------------------------------------------------------ */
/* Bounded MSB-first bit IO                                            */
/* ------------------------------------------------------------------ */

typedef struct
{
    unsigned char *buf;
    size_t bytes;
    size_t bitpos; /* next bit to write, MSB first */
    int error;
} protect_bw_t;

typedef struct
{
    const unsigned char *buf;
    size_t bytes;
    size_t bitpos; /* next bit to read, MSB first */
    int error;
} protect_br_t;

void protect_bw_init(protect_bw_t *w, unsigned char *buf, size_t bytes);
/* Write n bits of v (n <= 32).  Returns 0 or -1 if the buffer is exhausted. */
int protect_bw_put(protect_bw_t *w, int n, uint32_t value);

void protect_br_init(protect_br_t *r, const unsigned char *buf, size_t bytes,
                     size_t bitpos);
/* Read n bits into *value.  Returns 0 or -1 on truncation / bad state. */
int protect_br_get(protect_br_t *r, int n, uint32_t *value);

/* Read one frame bitmap (units_per_frame MSB-first bits) from a bounded bit
 * reader and store it in the map. */
int protect_map_read_frame_bits(protect_map_t *m, int frame, protect_br_t *br);

/* ------------------------------------------------------------------ */
/* Signed Exp-Golomb (the single coding used for MV and residual)       */
/*                                                                     */
/*   r > 0  -> u = 2r - 1                                              */
/*   r <= 0 -> u = -2r        (so r == 0 maps to u == 0)               */
/*                                                                     */
/* Write u+1 in binary and prefix (bitlength(u+1)-1) zero bits.        */
/* ------------------------------------------------------------------ */

/* Number of bits the code for signed value r occupies. */
int protect_eg_s_bits(int r);
int protect_eg_write_s(protect_bw_t *w, int r);
int protect_eg_read_s(protect_br_t *r, int *out_r);

/* ------------------------------------------------------------------ */
/* Protect leaf syntax                                                  */
/* ------------------------------------------------------------------ */

typedef struct
{
    int pred_type; /* 0 = intra, 1 = inter (L0) */
    int intra_mode; /* original 4-bit intra mode number, pred_type == 0 */
    int ref_idx;    /* 2-bit L0 reference index, pred_type == 1 */
    int mvx;        /* absolute horizontal MV in quarter luma pixels */
    int mvy;        /* absolute vertical MV in quarter luma pixels */
    int16_t res[PROTECT_LEAF_RES_N]; /* Y 64, U 16, V 16, raster order */
} protect_leaf_t;

/* Exact serialized length in bits of a leaf (the "real bit count" used by
 * the encoder candidate selection). */
int protect_leaf_bits(const protect_leaf_t *leaf);

/* Serialize a leaf in the prescribed order:
 *   1 bit pred_type
 *   intra : 4 bit mode
 *   inter : 2 bit ref, signed EG MVx, signed EG MVy
 *   Y/U/V residuals, each signed EG, raster order. */
int protect_leaf_write(protect_bw_t *w, const protect_leaf_t *leaf);

/* Parse and validate a leaf.  is_i_frame forbids pred_type == 1;
 * num_intra_modes / num_ref bound the mode and reference fields.
 * Residuals must lie in [-255,255] and MVs in the int16 range.
 * Returns 0 on success, -1 on truncation or an illegal field. */
int protect_leaf_read(protect_br_t *r, protect_leaf_t *leaf, int is_i_frame,
                      int num_intra_modes, int num_ref);

/* ------------------------------------------------------------------ */
/* Exact residual / reconstruction helpers (8-bit samples)             */
/* ------------------------------------------------------------------ */

/* res[k] = orig[oy+row][ox+col] - pred[row*pstride+col], raster.
 * size is 8 for luma (64 residuals) or 4 for chroma (16). */
void protect_compute_residual(const uint8_t *orig, int ostride, int oy, int ox,
                              const uint8_t *pred, int pstride, int size,
                              int16_t *res);

/* Reconstruct dst[row*dstride+col] = pred[row*pstride+col] + res[row*size+col].
 * Every sum must stay in [0,255]; returns -1 (and writes nothing) otherwise,
 * so a malformed stream can never be silently clipped. */
int protect_apply_residual(const uint8_t *pred, int pstride,
                           const int16_t *res, int size,
                           uint8_t *dst, int dstride);

/* True if any of the n residuals is nonzero. */
int protect_residual_any_nonzero(const int16_t *res, int n);

#endif /* THOR_COMMON_PROTECT_H */
