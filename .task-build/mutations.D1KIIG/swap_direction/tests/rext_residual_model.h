/*
 * rext_residual_model.h - independent integer reference model for the
 * libde265 RExt cross-component residual / RDPCM interaction regression.
 *
 * This model is written from the HEVC integer processes (and the arithmetic
 * actually performed by libde265's fallback kernels).  It never calls into
 * libde265's decoder or transform code: the test file feeds hand-planned
 * CABAC bytes through the real read_transform_unit() and compares the real
 * reconstructed samples against the numbers produced here.
 *
 * Coordinate convention: all matrices are natural raster order, index
 * y*n + x, with x the horizontal and y the vertical coordinate.  The model
 * keeps the signed, un-predicted, un-clipped luma residual around exactly as
 * required by the cross-component scale process.
 */
#ifndef REXT_RESIDUAL_MODEL_H
#define REXT_RESIDUAL_MODEL_H

#include <cstddef>
#include <cstdint>
#include <vector>

namespace rext {

/* Floor division of a signed 32-bit value by 2^k (k >= 0).  This is the
 * well-defined equivalent of the signed right shifts used by the production
 * kernels, which are arithmetic shifts on every supported target. */
int32_t floor_shift_pow2(int32_t value, int k);

/* Clip to the sample range of a bit-depth (0 .. (1<<bd)-1). */
int clip_bitdepth(int value, int bit_depth);

/* Inverse quantization for the default (non-scaling-list) path of
 * scale_coefficients_internal():
 *   bdShift = BitDepth + Log2(nT) - 5 - 4   (the extra -4 mirrors m_x_y == 1
 *             against the spec's m_x_y == 16 formulation)
 *   fact    = levelScale[qP%6] << (qP/6)
 *   d       = Clip3(-32768,32767, (level*fact + (1<<(bdShift-1))) >> bdShift)
 * qP is tctx->qPYPrime / qPCbPrime / qPCrPrime (already including QpBdOffset). */
int16_t dequant_default(int16_t quant_level, int log2n, int bit_depth, int qp_prime);

/* One transform-skip scaling term (fallback-dct.cc):
 *   tsShift   = 5 + Log2(nT)
 *   bdShiftTS = max(20 - BitDepth, 0)
 *   term      = ((dequant << tsShift) + (1 << (bdShiftTS-1))) >> bdShiftTS */
int32_t skip_scale_term(int16_t dequant_value, int log2n, int bit_depth);

/* Plain transform-skip residual (no RDPCM): one scaled term per raster cell. */
std::vector<int32_t> skip_residual_plain(const int16_t* dequant_natural,
                                         int n, int log2n, int bit_depth);

/* Transform-skip RDPCM.  Each coefficient is scaled individually first and the
 * scaled terms are then accumulated along the prediction direction:
 *   mode == 1 -> horizontal: prefix sum along x inside every row
 *   mode == 2 -> vertical  : prefix sum along y inside every column */
std::vector<int32_t> rdpm_residual(const int16_t* dequant_natural,
                                   int n, int log2n, int bit_depth, int mode);

/* Cross-component residual prediction (transform.cc cross_comp_pred),
 * operating in place on the chroma residual:
 *   scaledY = BitDepthY >= BitDepthC ? lumaRaw >> (BitDepthY-BitDepthC)
 *                                   : lumaRaw * 2^(BitDepthC-BitDepthY)
 *   chroma[y,x] += (ResScaleVal * scaledY[y,x]) >> 3
 * ResScaleVal is the syntax-derived signed scale (+-1,+-2,+-4,+-8 or 0). */
void apply_cross_component(int32_t* chroma_residual,
                           const int32_t* luma_raw_residual, int n,
                           int bit_depth_y, int bit_depth_c, int res_scale_val);

/* Full per-component residual pipeline from parsed QUANTIZED levels laid out
 * in natural raster order (n*n):
 *   dequant -> transform-skip scaling / RDPCM accumulation
 *           -> optional cross-component addition (chroma only).
 * For a zero-CBF chroma TU the caller passes an all-zero level matrix and
 * transform_skip == false; the inverse transform of an all-zero coefficient
 * block is the all-zero residual, so no IDCT model is needed. */
std::vector<int32_t> build_component_residual(
    const int16_t* quant_levels_natural, int n, int log2n, int bit_depth,
    int qp_prime, bool transform_skip, int rdpcm_mode,
    const std::vector<int32_t>* luma_raw_residual, int res_scale_val,
    int bit_depth_y);

/* Final reconstruction step (fallback-dct.h add_residual_fallback):
 *   pixel = Clip_BitDepth(prediction[y,x] + residual[y,x], bit_depth).
 * pred is the plane contents as they were immediately before add_residual
 * (for the direct-TU harness these are the hand-filled inter prediction or the
 * independent intra prediction). */
std::vector<int> reconstruct_block(const std::vector<int>& prediction,
                                    const std::vector<int32_t>& residual,
                                    int n, int bit_depth);

/* Independent intra prediction for the corner block used by the implicit
 * RDPCM cases: every reference sample is unavailable, so reference sample
 * substitution fills the whole border with 1 << (bit_depth-1).  The modes
 * exercised are INTRA_DC(1), INTRA_ANGULAR_10(10, horizontal RDPCM),
 * INTRA_ANGULAR_26(26, vertical RDPCM) and INTRA_PLANAR(0).  cIdx selects the
 * luma DC edge filtering (cIdx == 0) versus the constant chroma DC result. */
std::vector<int> intra_corner_prediction(int mode, int n, int bit_depth, int c_idx);

/* Independent full-pel inter prediction for one plane.  The production
 * frac==0 kernels emit reference samples shifted by shift3 = max(2,14-BitDepth)
 * and put_unweighted_pred rounds back with (src + (1<<(shift3-1))) >> shift3
 * and clips.  For in-range reference pixels this is an exact copy; the full
 * integer chain is modeled anyway.  src_x/src_y is the reference coordinate of
 * the top-left sample of the predicted block. */
std::vector<int> mc_fullpel_plane(const std::vector<int>& reference_plane,
                                  int reference_width, int reference_height,
                                  int reference_stride_samples, int bit_depth,
                                  int block_width, int block_height,
                                  int src_x, int src_y);

/* Print the single mandated first-difference line:
 *   MISMATCH case=<name> c=<0..2> x=<abs x> y=<abs y> got=<int> expected=<int> */
void report_mismatch(const char* case_name, int c, int x, int y,
                     int got, int expected);

/* Compare a production plane (sample pointer; stride in SAMPLES) against an
 * expected row-major vector of width*height samples over the absolute rectangle
 * (x0,y0,w,h).  Prints and reports the first mismatch in raster order. */
bool compare_plane_rect(const char* case_name, int c, int bit_depth,
                       const void* plane, ptrdiff_t stride_samples,
                       int x0, int y0, int w, int h,
                       const std::vector<int>& expected);

/* Verify that every sample of the absolute rectangle equals sentinel (used for
 * the outside-block / row-end guard canaries). */
bool check_sentinel_rect(const char* case_name, int c, int bit_depth,
                         const void* plane, ptrdiff_t stride_samples,
                         int x0, int y0, int w, int h, int sentinel);

}  // namespace rext

#endif  // REXT_RESIDUAL_MODEL_H
