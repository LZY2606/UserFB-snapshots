/*
 * xll_fixture.h - C bit-writer based XLL frame generator and production
 * pipeline runner for the independent reconstruction contract tests.
 *
 * The fixture generates normal single-channel-set, 48 kHz, single-band XLL
 * frames with real common/sub-header/NAVI lengths and CRC16 closure.  Frames
 * are entered through the production xll_parse() entry point and then run
 * through the existing production order
 *     xll_filter_band_data() -> xll_assemble_msbs_lsbs()
 * No production struct is pre-filled to bypass parsing.
 */
#ifndef XLL_FIXTURE_H
#define XLL_FIXTURE_H

#include <stdint.h>
#include <stddef.h>

#include "libdcadec/common.h"
#include "tests/xll_model.h"
#include "libdcadec/xll_decoder.h"
#include "libdcadec/exss_parser.h"
#include "libdcadec/dca_context.h"

enum {
    XLL_FX_LINEAR = 0,
    XLL_FX_RICE   = 1
};

/* Stored in tail slots for the last canonical channel, where the MSB
 * allocation has no in-bounds post-plane guard. */
#define XLL_FX_TAIL_SKIP 0x7e57a11

/* Fixed size of the generated common header including its 2 CRC bytes. */
#define XLL_FX_HEADER_BYTES 20

/* Coding parameters of one entropy parameter set in a segment block.
 * For linear codes widths are the ACTUAL signed-linear field widths
 * (the writer emits raw = width-1, matching the parser's +1 adjustment).
 * For Rice codes widths are the Rice parameter k directly.
 * a_width applies to segment-0 part A (the predictor starting samples);
 * b_width applies to part B (and to every sample of later fresh segments). */
struct xll_fx_set {
    int code;
    int a_width;
    int b_width;
};

struct xll_fx_seg {
    int reuse;                      /* seg>0: reuse previous segment block */
    int common;                     /* seg_common flag for a fresh block */
    struct xll_fx_set set[XLLM_MAX_CH];
};

struct xll_fx_plan {
    int sn_bits;                    /* NAVI/segment-size field width (e.g. 10) */
    int fn_bits;                    /* common frame-size field width (e.g. 16) */
    struct xll_fx_seg seg[2];       /* the scenarios use exactly two segments */
};

/* Detailed snapshot of one production run, used by TASK_CHECK comparisons. */
struct xll_fx_result {
    int build_size;
    int parse_ret;
    int parse_crc_ok;               /* parse returned 0 (all CRCs closed) */
    int nfailedsegs;
    int nframesamples;
    int nchsets;
    int nchannels;
    int freq;

    int seg_common;
    int fixed_lsb_width;
    int lsb_section_size;

    int rice_flag[XLLM_MAX_CH];
    int bitalloc_part_a[XLLM_MAX_CH];
    int bitalloc_part_b[XLLM_MAX_CH];
    int nsamples_part_a[XLLM_MAX_CH];

    int adapt_order[XLLM_MAX_CH];
    int fixed_order[XLLM_MAX_CH];
    int adapt_rc[XLLM_MAX_CH][XLLM_MAX_ORDER];
    int orig_order[XLLM_MAX_CH];
    int decor_coeff[XLLM_MAX_CH / 2];
    int nscalablelsbs[XLLM_MAX_CH];
    int bit_width_adjust[XLLM_MAX_CH];

    /* Pointer identities observed along the production path. */
    int *parse_msb_ptr[XLLM_MAX_CH];
    int *parse_lsb_ptr[XLLM_MAX_CH];
    int *postfilter_msb_ptr[XLLM_MAX_CH];
    int *out_ptr[XLLM_MAX_CH];
    int msb_ptr_canonical[XLLM_MAX_CH]; /* parse_msb_ptr == canonical layout */

    /* Snapshots by channel/sample.  resid/lsb are in coding-slot order as
     * unpacked; msb_plane/pcm are in post-reorder original plane order. */
    int resid[XLLM_MAX_CH][XLLM_MAX_SAMPLES];
    int lsb[XLLM_MAX_CH][XLLM_MAX_SAMPLES];
    int msb_plane[XLLM_MAX_CH][XLLM_MAX_SAMPLES];
    int pcm[XLLM_MAX_CH][XLLM_MAX_SAMPLES];

    /* Guard slots immediately after each canonical MSB plane (the
     * XLL_DECI_HISTORY stride padding for non-last slots): must stay zero.
     * The last canonical slot carries XLL_FX_TAIL_SKIP. */
    int tail_before[XLLM_MAX_CH][8];
    int tail_after[XLLM_MAX_CH][8];
};

/* One decoding instance owns its dcadec context, xll_decoder and an aligned
 * frame work buffer.  The same instance may parse several frames in a row;
 * two instances may be interleaved. */
struct xll_fx_instance {
    struct dcadec_context *ctx;
    struct xll_decoder *xll;
    uint32_t words[4096];          /* 16 KiB aligned frame work storage */
    struct xll_fx_result res;
};

int xll_fx_instance_create(struct xll_fx_instance **out);
void xll_fx_instance_destroy(struct xll_fx_instance *inst);

/* Generate a complete frame into out[] (must be 4-byte aligned for the
 * parser; pass a uint32_t array).  Returns 0 and *out_size on success. */
int xll_fx_build_frame(const struct xllm_spec *spec,
                       const struct xll_fx_plan *plan,
                       uint8_t *out, size_t cap, size_t *out_size);

/* Build the frame into the instance work buffer, then run the production
 * path xll_parse -> xll_filter_band_data -> xll_assemble_msbs_lsbs and fill
 * inst->res.  Returns the xll_parse return value (0 on success). */
int xll_fx_run(struct xll_fx_instance *inst,
               const struct xllm_spec *spec,
               const struct xll_fx_plan *plan);

/* Parse an arbitrary already-built buffer (e.g. a CRC-corrupted copy) and
 * run the pipeline; fills inst->res as far as possible. */
int xll_fx_execute(struct xll_fx_instance *inst, uint8_t *data, size_t size);

#endif /* XLL_FIXTURE_H */
