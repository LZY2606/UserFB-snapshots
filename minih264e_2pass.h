#ifndef MINIH264E_2PASS_H
#define MINIH264E_2PASS_H
/*
    Two-pass bit-target control for minih264.

    Pass 1 encodes the clip normally (the existing rate control is kept) while
    recording, per encoded frame, the information needed to plan pass 2:

      * a per-macroblock record: the QP actually used and the VCL syntax bits
        that macroblock committed (excluding NAL/slice headers, the rbsp stop
        bit, byte alignment and emulation-prevention bytes);
      * the per-frame complexity C = sum(bits_mb * s(qp_mb)), with
        s(q) = 2^((q-26)/6), and the per-frame header/overhead H =
        8 * (Annex-B bytes returned by H264E_encode) - sum(bits_mb) (>= 0);
      * identity: sequential input index, final IDR/P class, width/height,
        and a byte-exact FNV-1a-64 over the *valid* I420 pixels (Y/U/V plane
        order, honours strides, excludes padding).

    Pass 2 runs in a fresh process, reads the side file and encodes the same
    I420 input with one constant QP per frame. Before each frame it verifies
    the recorded identity and frame class, then picks the smallest integer QP
    in the caller's window for which the predicted total bits of all remaining
    records fit in the remaining byte target. A and B ("complexity" and
    "header" correction coefficients) for I and P frames are updated per class
    as frames are actually emitted.

    Restrictions for this mode: one spatial layer, one thread, no long-term
    reference, no denoise, no VBV stuffing or frame dropping, fixed size/fps/
    GOP, and input frames are not reordered. The original CLI and library API
    stay byte-compatible; everything here is additive.
*/

#include <stddef.h>
#include <stdint.h>

#include "minih264e.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MINIH264E_2PASS_FILE_MAGIC   "minih264-2pass"
#define MINIH264E_2PASS_VERSION      1
#define MINIH264E_2PASS_QP_MIN       10
#define MINIH264E_2PASS_QP_MAX       51
#define MINIH264E_2PASS_MAX_MB       1000000
#define MINIH264E_2PASS_MAX_FRAMES   1000000
#define MINIH264E_2PASS_MAX_PATH     1024

/* Error codes (negative, distinct from H264E_STATUS_*) */
#define MINIH264E_2PASS_OK                    0
#define MINIH264E_2PASS_ERR_ARG              (-1)  /* bad caller argument            */
#define MINIH264E_2PASS_ERR_IO               (-2)  /* open/read/write failed         */
#define MINIH264E_2PASS_ERR_FORMAT           (-3)  /* corrupt / unsupported file     */
#define MINIH264E_2PASS_ERR_TRUNCATED        (-4)  /* file ends mid-record           */
#define MINIH264E_2PASS_ERR_NO_RECORD        (-5)  /* planner ran out of records     */
#define MINIH264E_2PASS_ERR_MISSING_RECORD   (-6)  /* fewer records than frames      */
#define MINIH264E_2PASS_ERR_EXTRA_RECORD     (-7)  /* records left after last frame  */
#define MINIH264E_2PASS_ERR_ORDER            (-8)  /* input index is not sequential  */
#define MINIH264E_2PASS_ERR_TYPE             (-9)  /* IDR/P class mismatch           */
#define MINIH264E_2PASS_ERR_IDENTITY        (-10)  /* size/pixel hash mismatch       */
#define MINIH264E_2PASS_ERR_RANGE           (-11)  /* QP window invalid              */
#define MINIH264E_2PASS_ERR_ENCODE          (-12)  /* underlying H264E_encode failed */

typedef H264E_mb_stats_t minih264e_2pass_mb_t;   /* identical layout; no conversion */

typedef struct minih264e_2pass_record_tag
{
    int32_t  input_index;   /* sequential input frame number, from 0         */
    int      is_idr;        /* 1 = IDR (I class), 0 = P class                */
    int      width;
    int      height;
    int      num_mb;        /* number of macroblock records that follow      */
    double   c;             /* C = sum(bits_mb * s(qp_mb))                   */
    long     h;             /* H = 8 * annexB_bytes - sum(bits_mb), >= 0     */
    long     annexb_bytes;  /* size returned by H264E_encode in pass 1       */
    uint64_t pixel_hash;    /* FNV-1a-64 over valid I420 pixels              */
    H264E_mb_stats_t *mb;   /* [num_mb], owned by the container              */
} minih264e_2pass_record_t;

typedef struct minih264e_2pass_stats_tag
{
    int                    version;
    int                    width;
    int                    height;
    int                    gop;
    int                    num_frames;
    minih264e_2pass_record_t *frames;   /* [num_frames]                  */
} minih264e_2pass_stats_t;

/* ---- Measurement (pass 1) ---------------------------------------------- */

/*
 * Encode-kind selector for a camera-raw-style "what would this frame be" query
 * (mainly useful to the test harness). Not required by the pass-2 planner.
 */

/* FNV-1a-64 of the valid I420 pixels: Y rows, then U rows, then V rows, each
 * `row_bytes` valid bytes per row, stepping `stride` between rows. */
uint64_t minih264e_2pass_pixel_hash(const H264E_io_yuv_t *yuv, int width, int height);

/* Compute s(q) = 2^((q-26)/6) as a double. */
double minih264e_2pass_s(int qp);

/* Round-trip-exact (17 significant digits) double formatting/parsing. */
int minih264e_2pass_format_double(char *buf, size_t size, double v);
int minih264e_2pass_parse_double(const char *s, double *out);

/* Classify a completed encode: 1 = IDR (I class), 0 = P class. */
int minih264e_2pass_frame_is_idr(const H264E_persist_t *enc, int frame_type_requested);

/*
 * Scan an Annex-B buffer for a slice NAL unit and report 1 if the picture is an
 * IDR (nal_unit_type 5), 0 for a non-IDR coded slice (1/20). Returns -1 if no
 * slice NAL is found.
 */
int minih264e_2pass_annexb_slice_is_idr(const unsigned char *annexb, long size);

/* Reset (without freeing) the per-MB measurement wiring on an encoder. */
void minih264e_2pass_measure_reset(H264E_persist_t *enc);

/*
 * Begin a pass-1 measurement frame. `st` and `mb_buf` are caller-owned and must
 * stay alive until (at least) the matching H264E_encode() call returns. Binds
 * the encoder to record into mb_buf (capacity MBs) and resets the cursor.
 */
int minih264e_2pass_measure_begin(H264E_persist_t *enc,
                                  H264E_twopass_stats_t *st,
                                  H264E_mb_stats_t *mb_buf, int capacity);

/*
 * Finish a pass-1 measurement frame after H264E_encode returned:
 *   - annexb/annexb_bytes is the encoder's output buffer and size for this
 *     frame; the IDR/P class is read from the emitted NAL units (type 5 vs 1),
 *   - input_index / yuv identify the frame.
 * Fills in `rec` (rec->mb is set to st->mb). Fails if H would be negative.
 */
int minih264e_2pass_measure_finish(H264E_persist_t *enc,
                                   minih264e_2pass_record_t *rec,
                                   const H264E_twopass_stats_t *st,
                                   int32_t input_index,
                                   const unsigned char *annexb, long annexb_bytes,
                                   const H264E_io_yuv_t *yuv,
                                   int width, int height);

/* Append `rec` to a stats container (deep-copies its MB array). */
int minih264e_2pass_stats_append(minih264e_2pass_stats_t *stats,
                                 const minih264e_2pass_record_t *rec);

/* Create an empty container. */
void minih264e_2pass_stats_init(minih264e_2pass_stats_t *stats);
/* Free all records owned by the container. */
void minih264e_2pass_stats_free(minih264e_2pass_stats_t *stats);

/* ---- Serialization ----------------------------------------------------- */

/* Write `stats` as versioned text. Returns MINIH264E_2PASS_OK or an error. */
int minih264e_2pass_stats_write(const char *path, const minih264e_2pass_stats_t *stats);
/* Read a stats file into `stats` (which is initialized then filled). */
int minih264e_2pass_stats_read(const char *path, minih264e_2pass_stats_t *stats);

/* ---- Pass-2 planner ---------------------------------------------------- */

typedef struct minih264e_2pass_plan_tag
{
    int    qp;              /* chosen integer QP                              */
    int    saturated;       /* 1 if even qp_max could not meet the target     */
    double predicted_bits;  /* sum of predicted bits for remaining frames     */
    double remaining_bytes; /* remaining byte target at decision time         */
    double a_i;             /* feedback coefficient for the I class           */
    double a_p;             /* feedback coefficient for the P class           */
} minih264e_2pass_plan_t;

typedef struct minih264e_2pass_diag_tag
{
    int32_t input_index;    /* record ordinal used for this frame            */
    int     qp;             /* QP actually used                              */
    double  predicted_bits; /* cost predicted for *this* frame               */
    long    actual_bits;    /* actual cost (AU bits) of the emitted frame    */
    double  remaining_bits; /* byte target remaining, in bits, before frame  */
    double  a_i;
    double  a_p;
    int     saturated;      /* QP saturation flag                            */
} minih264e_2pass_diag_t;

typedef struct minih264e_2pass_planner_tag
{
    long    target_bytes;   /* total byte target for the whole clip          */
    long    consumed_bytes; /* bytes actually emitted so far                 */
    int     cursor;         /* index of the next record to process          */
    int     qp_min;         /* caller-legal lower bound (>=10)              */
    int     qp_max;         /* caller-legal upper bound (<=51)              */
    double  a_i;            /* I-class feedback coefficient                  */
    double  a_p;            /* P-class feedback coefficient                  */
    const minih264e_2pass_stats_t *stats; /* borrowed, not owned            */
} minih264e_2pass_planner_t;

/* Initialize a planner over `stats` (borrowed until planner_free/done). */
int minih264e_2pass_planner_init(minih264e_2pass_planner_t *planner,
                                 const minih264e_2pass_stats_t *stats,
                                 long target_bytes, int qp_min, int qp_max);

/* True when every record has been consumed. */
int minih264e_2pass_planner_done(const minih264e_2pass_planner_t *planner);

/*
 * Plan the next frame (no state change beyond filling the diag). Checks the
 * next record's identity against the supplied frame and picks the QP. Returns
 * MINIH264E_2PASS_OK, or an error such as _NO_RECORD / _IDENTITY / _TYPE.
 * On success fills *plan and (if non-NULL) *diag.
 */
int minih264e_2pass_planner_next(minih264e_2pass_planner_t *planner,
                                 int32_t input_index, int expect_idr,
                                 const H264E_io_yuv_t *yuv, int width, int height,
                                 minih264e_2pass_plan_t *plan,
                                 minih264e_2pass_diag_t *diag);

/*
 * Commit a frame: advances the cursor, subtracts the *actual* AU bits from the
 * byte target and updates the class coefficient with
 *   a_new = clamp((a_old + max(actual_bits - H, 0) * s(q) / C) / 2, 0.25, 4)
 * (C == 0 leaves a unchanged). Only call after a successful encode.
 */
int minih264e_2pass_planner_commit(minih264e_2pass_planner_t *planner,
                                   const minih264e_2pass_plan_t *plan,
                                   long actual_annexb_bytes,
                                   minih264e_2pass_diag_t *diag);

/*
 * Abort the current frame: does not advance the cursor and does not change the
 * byte target. Use after a failed encode.
 */
void minih264e_2pass_planner_abort(minih264e_2pass_planner_t *planner);

#ifdef __cplusplus
}
#endif

#endif /* MINIH264E_2PASS_H */
