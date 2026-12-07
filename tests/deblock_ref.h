/*
 * Independent coordinate-grid reference for the h264bsd portable C
 * deblocking path. C99 + standard library only; it does not include any
 * production header and never calls h264bsdFilterPicture.
 *
 * The model is described entirely in natural raster coordinates:
 *   - picture grid: mw x mh macroblocks (16x16 luma, 8x8 chroma each);
 *   - each macroblock owns sixteen natural 4x4 luma blocks indexed
 *     k = by*4 + bx (bx/by are the natural 4x4 coordinates inside the MB);
 *   - every edge segment is addressed by the two natural blocks it joins.
 *
 * Boundary strength, thresholds and sample updates are derived here from the
 * H.264 specification deblocking process (ITU-T H.264 | ISO/IEC 14496-10,
 * clause 8.7.2). The standard alpha/beta/tC0 tables and the chroma QP
 * mapping are explicitly listed in deblock_ref.c and their provenance is
 * documented there.
 *
 * Submission order is the ordered in-place process used by the library
 * under test (macroblock raster order; inside a luma MB four 4-row bands,
 * each submitting all vertical edges before the horizontal edge; chroma has
 * two 4-row halves with the same vertical-before-horizontal rule). The
 * reference mutates one live grid, so horizontal filters really read pixels
 * written earlier by vertical filters and by earlier macroblocks.
 */
#ifndef TESTS_DEBLOCK_REF_H
#define TESTS_DEBLOCK_REF_H

#include <stdint.h>
#include <stddef.h>

#define DC_MAX_MW 8
#define DC_MAX_MH 8

/* Partition/intra class of a scenario macroblock. The reference derives
 * strengths from the per-4x4 attributes rather than from these tags; the
 * tags only document the partition shape the input adapter must reproduce. */
enum {
    DC_MB_P16X16 = 1,   /* P_L0_16x16 */
    DC_MB_P16X8  = 2,   /* P_L0_L0_16x8 */
    DC_MB_P8X16  = 3,   /* P_L0_L0_8x16 */
    DC_MB_P8X8   = 4,   /* P_8x8 / P_8x8ref0 */
    DC_MB_INTRA  = 6    /* any intra type (I_4x4, I_16x16*, I_PCM) */
};

typedef struct {
    int kind;               /* one of DC_MB_* */
    int qp_y;               /* macroblock luma QP (mbStorage.qpY) */
    int chroma_offset;      /* mbStorage.chromaQpIndexOffset */
    int off_a;              /* mbStorage.filterOffsetA (slice alpha offset * 2) */
    int off_b;              /* mbStorage.filterOffsetB (slice beta offset * 2) */
    int slice_id;           /* mbStorage.sliceId */
    int idc;                /* mbStorage.disableDeblockingFilterIdc 0/1/2 */

    /* Attributes of the 16 natural-raster 4x4 luma blocks, k = by*4+bx.
     * coeff[k] != 0 means the block carries (any) residual coefficients.
     * ref_id[k] is a picture identity: equal numbers are NOT enough, the
     * adapter maps each distinct id to a distinct real reference storage.
     * mv_h/mv_v are motion vector components in quarter-pel units, exactly
     * the units the >= 4 boundary-strength comparison uses. */
    int coeff[16];
    int ref_id[16];
    int mv_h[16];
    int mv_v[16];
} dc_mb_t;

typedef struct {
    int mw, mh;                       /* picture size in macroblocks */
    dc_mb_t mb[DC_MAX_MH][DC_MAX_MW];

    /* Tight planar buffers: Y stride mw*16, Cb/Cr stride mw*8. The test
     * binds these to the same byte layout the production image_t uses. */
    uint8_t *y;
    uint8_t *cb;
    uint8_t *cr;
    size_t y_bytes;                   /* mw*mh*256 */
    size_t c_bytes;                   /* mw*mh*64, per chroma plane */
} dc_grid_t;

/* Initialise dimensions and clear all macroblock attributes. Planes are
 * left unbound; the caller assigns y/cb/cr (or use dc_grid_alloc_planes). */
void dc_grid_init(dc_grid_t *g, int mw, int mh);
int  dc_grid_alloc_planes(dc_grid_t *g);
void dc_grid_free_planes(dc_grid_t *g);

/* Run the full independent ordered deblocking reference in place on g. */
void dc_reference_filter(dc_grid_t *g);

/* Threshold context for one edge class, exposed so the contract can assert
 * the exact standard indices the reference derives. */
typedef struct {
    unsigned alpha;
    unsigned beta;
    unsigned tc[3];      /* tc[s] for boundary strength s+1 */
    int index_a;         /* clipped index used for alpha/tC0 */
    int index_b;         /* clipped index used for beta */
} dc_thr_t;

void dc_thr_luma_inner(const dc_mb_t *m, dc_thr_t *t);
void dc_thr_luma_outer(const dc_mb_t *owner, const dc_mb_t *neighbour,
                       dc_thr_t *t);
void dc_thr_chroma_inner(const dc_mb_t *m, dc_thr_t *t);
void dc_thr_chroma_outer(const dc_mb_t *owner, const dc_mb_t *neighbour,
                         dc_thr_t *t);

/* Standard constant tables, listed here from the H.264 specification (see
 * deblock_ref.c for the provenance comment). Index 0..51 is QP index. */
extern const unsigned dc_alpha_table[52];
extern const unsigned dc_beta_table[52];
extern const unsigned dc_tc0_table[52][3];
extern const unsigned dc_chroma_qp_table[52];

/* Row-major first-difference scan. Returns 0 if identical. On mismatch
 * reports natural pixel coordinates (x,y) and the two byte values. */
int dc_first_diff(const uint8_t *a, const uint8_t *b, int stride, int height,
                  int *x, int *y, unsigned *va, unsigned *vb);

#endif /* TESTS_DEBLOCK_REF_H */
