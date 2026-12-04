/*****************************************************************************
 * This file is part of Kvazaar HEVC encoder.
 *
 * Copyright (c) 2026, project contributors
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * * Redistributions of source code must retain the above copyright notice,
 *   this list of conditions and the following disclaimer.
 *
 * * Redistributions in binary form must reproduce the above copyright notice,
 *   this list of conditions and the following disclaimer in the
 *   documentation and/or other materials provided with the distribution.
 *
 * * Neither the name of the Tampere University or ITU/ISO/IEC nor the names
 *   of its contributors may be used to endorse or promote products derived
 *   from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 ****************************************************************************/

/**
 * \ingroup Compression
 * \file
 * Exhaustive joint intra search.
 *
 * For every covered 2Nx2N intra CU the search evaluates the full Cartesian
 * product of:
 *   - all 35 luma intra directions,
 *   - the five HEVC-legal chroma choices of the luma direction (planar,
 *     vertical, horizontal, DC and derived, with the mode-34 replacement
 *     rule for colliding directions),
 *   - every legal shared luma/chroma transform quadtree from the CU down to
 *     4x4 (two trees for 8x8 and seventeen for 16x16).
 *
 * Every candidate starts from the same committed neighbourhood and entropy
 * state, runs the ordinary prediction, quantization, inverse transform and
 * clipping reconstruction in normal block order, and is scored with
 * J = D + lambda * R where D is the equal-weight integer Y+U+V SSE and R is
 * the complete syntax cost (directions, TU split flags, CBFs and coefficient
 * syntax) measured with the search CABAC from the common initial state. No
 * SATD, transform-domain error or heuristic early termination is used.
 */

#include "joint_intra_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cabac.h"
#include "cu.h"
#include "encoder.h"
#include "encoderstate.h"
#include "global.h"
#include "image.h"
#include "intra.h"
#include "kvazaar_internal.h"
#include "rdo.h"
#include "search.h"
#include "search_intra.h"
#include "strategies/strategies-encode.h"
#include "strategies/strategies-picture.h"
#include "transform.h"

//! Chroma syntax order: planar, vertical, horizontal, DC, derived.
static const int8_t joint_chroma_canonical[4] = { 0, 26, 10, 1 };
//! Stored chroma mode for the derived choice.
#define JOINT_CHROMA_DERIVED 36
//! Maximum number of TU trees (16x16 has 17).
#define JOINT_MAX_TREES 17
//! Maximum length of a pre-order split string (1 + 4 + 16 nodes + NUL).
#define JOINT_MAX_SPLIT_STR 22
//! Number of luma modes.
#define JOINT_NUM_LUMA_MODES 35
//! Number of chroma choices per luma mode.
#define JOINT_NUM_CHROMA 5

/**
 * \brief One fully enumerated transform tree.
 */
typedef struct {
  //! tr_depth of every 4x4 grid cell of the CU (4 or 16 cells).
  uint8_t leaf_depth[16];
  //! Pre-order split flag walk, '1' splits a node and '0' makes it a leaf.
  char split_str[JOINT_MAX_SPLIT_STR + 1];
} joint_tree_t;

/**
 * \brief Per-encoder-state scratch LCU.
 *
 * Rejected candidates must never touch the real work tree, so every
 * candidate is evaluated on this private LCU. The reference (source) pixels
 * and the committed neighbour reference pixels share the real LCU buffers,
 * which are read-only during a candidate.
 */
typedef struct {
  lcu_t lcu;
  kvz_pixel *rec_y;
  kvz_pixel *rec_u;
  kvz_pixel *rec_v;
  coeff_t *coeff_y;
  coeff_t *coeff_u;
  coeff_t *coeff_v;
  //! Buffered candidate observations for one CU (emitted once the winner
  //! is known so the winner flag is set correctly).
  kvz_joint_candidate_t *obs;
  int obs_capacity;
  //! Sequence number of joint search runs on this encoder state.
  int run_seq;
} joint_scratch_t;

/** Process-wide read-only candidate observer (test builds only). */
static kvz_joint_observer_fn joint_observer = NULL;

void kvz_joint_intra_set_observer(kvz_joint_observer_fn observer)
{
  joint_observer = observer;
}

int kvz_joint_intra_get_stats(const kvz_encoder *encoder,
                              kvz_joint_intra_stats_t *out)
{
  if (!encoder || !out) return 0;
  *out = encoder->control->joint_stats;
  return 1;
}

void kvz_joint_intra_commit(encoder_state_t *state, uint64_t trials,
                            uint64_t sse)
{
  if (!state) return;
  encoder_control_t *ctrl = (encoder_control_t *)state->encoder_control;
  ctrl->joint_stats.decisions += 1;
  ctrl->joint_stats.trials += trials;
  ctrl->joint_stats.sse += sse;
}

/**
 * \brief Validate the restricted configuration the joint search requires.
 *
 * \return 1 when joint-intra is disabled or the configuration is supported,
 *         0 otherwise (encoder_open must reject the configuration).
 */
int kvz_joint_intra_config_supported(const kvz_config *cfg)
{
  if (!cfg || !cfg->joint_intra) return 1;

  // 8-bit, progressive, 4:2:0 input.
  if (KVZ_BIT_DEPTH != 8 || cfg->input_bitdepth != 8) return 0;
  if (cfg->source_scan_type != KVZ_INTERLACING_NONE) return 0;
  if (cfg->chroma_format != KVZ_CSP_420) return 0;
  if (cfg->input_format != KVZ_FORMAT_P420) return 0;

  // Fixed-QP only: no rate control, ROI, VAQ or CRF.
  if (cfg->target_bitrate != 0) return 0;
  if (cfg->rc_algorithm != KVZ_NO_RC) return 0;
  if (cfg->crf >= 0.0) return 0;
  if (cfg->vaq != 0) return 0;
  if (cfg->erp_aqp) return 0;
  if (cfg->roi.file_path != NULL) return 0;

  // Exact search tool set.
  if (cfg->rdo != 5) return 0;
  if (cfg->intra_chroma_search != 1) return 0;
  if (cfg->rdoq_enable != 0) return 0;
  if (cfg->signhide_enable != 0) return 0;
  if (cfg->trskip_enable != 0) return 0;
  if (cfg->lossless != 0) return 0;

  // Deterministic single-threaded, single tile, no wavefront/OWF, no GOP.
  if (cfg->threads != 1) return 0;
  if (cfg->owf != 0) return 0;
  if (cfg->wpp != 0) return 0;
  if (cfg->tiles_width_count != 1 || cfg->tiles_height_count != 1) return 0;
  if (cfg->gop_len != 0 || cfg->gop_lowdelay != 0) return 0;

  return 1;
}

/**
 * \brief Allocate the private scratch LCU of an encoder state (4:2:0).
 */
static joint_scratch_t * joint_scratch_alloc(void)
{
  joint_scratch_t *s = calloc(1, sizeof(*s));
  if (!s) return NULL;

  const size_t luma = LCU_LUMA_SIZE;
  const size_t chroma = KVZ_LCU_CHROMA_SIZE(KVZ_CSP_420);

  s->rec_y = malloc(luma * sizeof(kvz_pixel));
  s->rec_u = malloc(chroma * sizeof(kvz_pixel));
  s->rec_v = malloc(chroma * sizeof(kvz_pixel));
  s->coeff_y = malloc(luma * sizeof(coeff_t));
  s->coeff_u = malloc(chroma * sizeof(coeff_t));
  s->coeff_v = malloc(chroma * sizeof(coeff_t));

  if (!s->rec_y || !s->rec_u || !s->rec_v ||
      !s->coeff_y || !s->coeff_u || !s->coeff_v) {
    free(s->rec_y); free(s->rec_u); free(s->rec_v);
    free(s->coeff_y); free(s->coeff_u); free(s->coeff_v);
    free(s);
    return NULL;
  }

  s->lcu.rec.y = s->rec_y;
  s->lcu.rec.u = s->rec_u;
  s->lcu.rec.v = s->rec_v;
  s->lcu.rec.chroma_format = KVZ_CSP_420;
  s->lcu.coeff.y = s->coeff_y;
  s->lcu.coeff.u = s->coeff_u;
  s->lcu.coeff.v = s->coeff_v;
  // A 16x16 CU evaluates 35*5*17 = 2975 complete candidates.
  s->obs_capacity = JOINT_NUM_LUMA_MODES * JOINT_NUM_CHROMA * JOINT_MAX_TREES;
  s->obs = malloc((size_t)s->obs_capacity * sizeof(*s->obs));
  if (!s->obs) {
    free(s->rec_y); free(s->rec_u); free(s->rec_v);
    free(s->coeff_y); free(s->coeff_u); free(s->coeff_v);
    free(s);
    return NULL;
  }
  return s;
}

void kvz_joint_intra_state_init(encoder_state_t *state)
{
  if (state && state->encoder_control->cfg.joint_intra) {
    state->joint_scratch = joint_scratch_alloc();
  }
}

void kvz_joint_intra_state_free(encoder_state_t *state)
{
  if (!state || !state->joint_scratch) return;
  joint_scratch_t *s = (joint_scratch_t *)state->joint_scratch;
  free(s->obs);
  free(s->rec_y); free(s->rec_u); free(s->rec_v);
  free(s->coeff_y); free(s->coeff_u); free(s->coeff_v);
  free(s);
  state->joint_scratch = NULL;
}

/**
 * \brief Recursively enumerate every transform-tree shape of one node.
 *
 * A node either terminates as a leaf (the single "0" subtree) or, above the
 * 4x4 level, splits into four independently shaped children ("1" followed by
 * their four subtree strings). The split count is therefore the fourth power
 * of the child count, giving f(k) = 1 + f(k+1)^4 shapes: one forced leaf at
 * the 4x4 level, two shapes for an 8x8 root and seventeen for a 16x16 root.
 *
 * \return number of shapes written into \p out.
 */
static int enumerate_shapes(int rel_depth, int max_rel_depth,
                            char out[JOINT_MAX_TREES][JOINT_MAX_SPLIT_STR + 1])
{
  int n = 0;
  // Leaf subtree.
  strcpy(out[n++], "0");

  if (rel_depth < max_rel_depth) {
    char child[4][JOINT_MAX_TREES][JOINT_MAX_SPLIT_STR + 1];
    int cn[4];
    for (int i = 0; i < 4; ++i) {
      cn[i] = enumerate_shapes(rel_depth + 1, max_rel_depth, child[i]);
    }
    for (int a = 0; a < cn[0]; ++a) {
      for (int b = 0; b < cn[1]; ++b) {
        for (int c = 0; c < cn[2]; ++c) {
          for (int d = 0; d < cn[3]; ++d) {
            char *dst = out[n];
            dst[0] = '1';
            dst[1] = '\0';
            strcat(dst, child[0][a]);
            strcat(dst, child[1][b]);
            strcat(dst, child[2][c]);
            strcat(dst, child[3][d]);
            assert(strlen(dst) <= JOINT_MAX_SPLIT_STR);
            ++n;
          }
        }
      }
    }
  }
  assert(n <= JOINT_MAX_TREES);
  return n;
}

/**
 * \brief Aggregated CBF flags of one tree node (pre-order walk index).
 */
typedef struct {
  uint8_t y;
  uint8_t u;
  uint8_t v;
} joint_cbf_t;

/**
 * \brief Derive the tr_depth of every grid cell from a tree's split string.
 *
 * \param rel_depth  depth of this node relative to the CU root.
 * \param cells      edge length, in 4x4 cells, of this node's region.
 */
static void derive_leaf_depths(joint_tree_t *tree, int cu_depth, int grid_size,
                               int gx, int gy, int cells, int rel_depth,
                               int *str_pos)
{
  const char c = tree->split_str[(*str_pos)++];
  if (c == '0') {
    const uint8_t d = (uint8_t)(cu_depth + rel_depth);
    for (int yy = gy; yy < gy + cells; ++yy) {
      for (int xx = gx; xx < gx + cells; ++xx) {
        tree->leaf_depth[yy * grid_size + xx] = d;
      }
    }
    return;
  }
  const int half = cells / 2;
  const int next = rel_depth + 1;
  derive_leaf_depths(tree, cu_depth, grid_size, gx,        gy,        half, next, str_pos);
  derive_leaf_depths(tree, cu_depth, grid_size, gx + half, gy,        half, next, str_pos);
  derive_leaf_depths(tree, cu_depth, grid_size, gx,        gy + half, half, next, str_pos);
  derive_leaf_depths(tree, cu_depth, grid_size, gx + half, gy + half, half, next, str_pos);
}

/**
 * \brief Propagate every leaf TU's CBF over the SCUs it covers.
 *
 * Mirrors lcu_fill_cbf() in search.c: each SCU reads the CBF of the TU whose
 * top-left corner it belongs to, so cbf_is_set() works at every tree node.
 * In 4:2:0 the depth-4 chroma CBF exists only on 8x8-aligned entries, which
 * the reconstruction already leaves zero on the other cells.
 */
static void joint_fill_cbf(lcu_t *lcu, int x_local, int y_local,
                           int grid_size, const joint_tree_t *tree)
{
  for (int gy = 0; gy < grid_size; ++gy) {
    for (int gx = 0; gx < grid_size; ++gx) {
      const int d = tree->leaf_depth[gy * grid_size + gx];
      const int tu_cells = 1 << (MAX_PU_DEPTH - d);
      const int tx = gx & ~(tu_cells - 1);
      const int ty = gy & ~(tu_cells - 1);
      cu_info_t *from = LCU_GET_CU_AT_PX(lcu,
                                          x_local + tx * SCU_WIDTH,
                                          y_local + ty * SCU_WIDTH);
      cu_info_t *to = LCU_GET_CU_AT_PX(lcu,
                                        x_local + gx * SCU_WIDTH,
                                        y_local + gy * SCU_WIDTH);
      if (from != to) to->cbf = from->cbf;
    }
  }
}

/**
 * \brief Aggregate the CBF of every node of a tree in pre-order.
 *
 * The output array is indexed by the position in the split string, so the
 * bit-counting walk can consume node flags in lock-step with the string.
 */
static joint_cbf_t aggregate_cbf(const lcu_t *lcu, int x_local, int y_local,
                                 int cu_depth, int grid_size,
                                 const joint_tree_t *tree,
                                 int gx, int gy, int cells, int rel_depth,
                                 int *str_pos, joint_cbf_t *nodes)
{
  const int pos = (*str_pos)++;
  joint_cbf_t flags;
  if (tree->split_str[pos] == '0') {
    const cu_info_t *cu = LCU_GET_CU_AT_PX(lcu,
                                            x_local + gx * SCU_WIDTH,
                                            y_local + gy * SCU_WIDTH);
    const int depth = cu_depth + rel_depth;
    flags.y = (uint8_t)cbf_is_set(cu->cbf, depth, COLOR_Y);
    flags.u = (uint8_t)cbf_is_set(cu->cbf, depth, COLOR_U);
    flags.v = (uint8_t)cbf_is_set(cu->cbf, depth, COLOR_V);
    nodes[pos] = flags;
    return flags;
  }

  const int half = cells / 2;
  joint_cbf_t a = aggregate_cbf(lcu, x_local, y_local, cu_depth, grid_size,
                                tree, gx,        gy,        half, rel_depth + 1,
                                str_pos, nodes);
  joint_cbf_t b = aggregate_cbf(lcu, x_local, y_local, cu_depth, grid_size,
                                tree, gx + half, gy,        half, rel_depth + 1,
                                str_pos, nodes);
  joint_cbf_t c = aggregate_cbf(lcu, x_local, y_local, cu_depth, grid_size,
                                tree, gx,        gy + half, half, rel_depth + 1,
                                str_pos, nodes);
  joint_cbf_t d2 = aggregate_cbf(lcu, x_local, y_local, cu_depth, grid_size,
                                 tree, gx + half, gy + half, half, rel_depth + 1,
                                 str_pos, nodes);
  flags.y = (uint8_t)(a.y | b.y | c.y | d2.y);
  flags.u = (uint8_t)(a.u | b.u | c.u | d2.u);
  flags.v = (uint8_t)(a.v | b.v | c.v | d2.v);
  nodes[pos] = flags;
  return flags;
}

/**
 * \brief Build the tree list for a CU depth.
 * \return number of trees (2 for depth 3 / 8x8, 17 for depth 2 / 16x16).
 */
static int build_trees(int cu_depth, joint_tree_t *trees)
{
  char shapes[JOINT_MAX_TREES][JOINT_MAX_SPLIT_STR + 1];
  const int max_rel_depth = MAX_PU_DEPTH - cu_depth; // 1 for 8x8, 2 for 16x16
  const int num_trees = enumerate_shapes(0, max_rel_depth, shapes);

  const int grid_size = 1 << max_rel_depth;
  for (int i = 0; i < num_trees; ++i) {
    strcpy(trees[i].split_str, shapes[i]);
    int pos = 0;
    derive_leaf_depths(&trees[i], cu_depth, grid_size, 0, 0,
                       grid_size, 0, &pos);
    assert(pos == (int)strlen(trees[i].split_str));
  }
  return num_trees;
}

/**
 * \brief Write a tree's tr_depth onto every SCU of the scratch CU.
 */
static void apply_tree(lcu_t *lcu, int x_local, int y_local,
                       int grid_size, const joint_tree_t *tree)
{
  for (int gy = 0; gy < grid_size; ++gy) {
    for (int gx = 0; gx < grid_size; ++gx) {
      cu_info_t *cu = LCU_GET_CU_AT_PX(lcu,
                                        x_local + gx * SCU_WIDTH,
                                        y_local + gy * SCU_WIDTH);
      cu->tr_depth = tree->leaf_depth[gy * grid_size + gx];
    }
  }
}

/**
 * \brief Reset the scratch CU area for one candidate.
 *
 * Copies the committed neighbour CUs and reference pixels from the real LCU
 * and clears every buffer that belongs to the CU itself.
 */
static void reset_scratch_cu(joint_scratch_t *s, const lcu_t *real,
                             int x_local, int y_local, int cu_width,
                             int depth, int luma_mode, int chroma_mode)
{
  lcu_t *lcu = &s->lcu;

  // Read-only geometry shared with the real work tree.
  lcu->top_ref = real->top_ref;
  lcu->left_ref = real->left_ref;
  lcu->ref = real->ref;

  // Start from the committed CU array (neighbours) and re-initialize the
  // CU's own SCUs.
  memcpy(lcu->cu, real->cu, sizeof(lcu->cu));

  for (int yy = 0; yy < cu_width; yy += SCU_WIDTH) {
    for (int xx = 0; xx < cu_width; xx += SCU_WIDTH) {
      cu_info_t *cu = LCU_GET_CU_AT_PX(lcu, x_local + xx, y_local + yy);
      FILL(*cu, 0);
      cu->type = CU_INTRA;
      cu->depth = (uint8_t)depth;
      cu->part_size = SIZE_2Nx2N;
      cu->qp = LCU_GET_CU_AT_PX(real, x_local, y_local)->qp;
      cu->intra.mode = (int8_t)luma_mode;
      cu->intra.mode_chroma = (int8_t)chroma_mode;
      cu->tr_depth = (uint8_t)depth;
    }
  }

  // Clear reconstruction and coefficients of the CU area.
  const int lcu_w_c = LCU_WIDTH >> 1;
  const int cw_c = cu_width >> 1;
  const int cx = x_local >> 1;
  const int cy = y_local >> 1;
  for (int yy = 0; yy < cu_width; ++yy) {
    memset(&lcu->rec.y[(y_local + yy) * LCU_WIDTH + x_local], 0,
           (size_t)cu_width * sizeof(kvz_pixel));
    memset(&lcu->coeff.y[(y_local + yy) * LCU_WIDTH + x_local], 0,
           (size_t)cu_width * sizeof(coeff_t));
  }
  for (int yy = 0; yy < cw_c; ++yy) {
    memset(&lcu->rec.u[(cy + yy) * lcu_w_c + cx], 0,
           (size_t)cw_c * sizeof(kvz_pixel));
    memset(&lcu->rec.v[(cy + yy) * lcu_w_c + cx], 0,
           (size_t)cw_c * sizeof(kvz_pixel));
    memset(&lcu->coeff.u[(cy + yy) * lcu_w_c + cx], 0,
           (size_t)cw_c * sizeof(coeff_t));
    memset(&lcu->coeff.v[(cy + yy) * lcu_w_c + cx], 0,
           (size_t)cw_c * sizeof(coeff_t));
  }
}

/**
 * \brief Equal-weight integer SSE of the CU reconstruction.
 */
static uint64_t joint_cu_sse(const lcu_t *lcu, int x_local, int y_local,
                             int cu_width)
{
  const int lcu_w_c = LCU_WIDTH >> 1;
  const int cw_c = cu_width >> 1;
  const int cx = x_local >> 1;
  const int cy = y_local >> 1;

  uint64_t sse = kvz_pixels_calc_ssd(
    &lcu->ref.y[y_local * LCU_WIDTH + x_local],
    &lcu->rec.y[y_local * LCU_WIDTH + x_local],
    LCU_WIDTH, LCU_WIDTH, cu_width);
  sse += kvz_pixels_calc_ssd(
    &lcu->ref.u[cy * lcu_w_c + cx],
    &lcu->rec.u[cy * lcu_w_c + cx],
    lcu_w_c, lcu_w_c, cw_c);
  sse += kvz_pixels_calc_ssd(
    &lcu->ref.v[cy * lcu_w_c + cx],
    &lcu->rec.v[cy * lcu_w_c + cx],
    lcu_w_c, lcu_w_c, cw_c);
  return sse;
}

/**
 * \brief Count the transform tree, CBF and coefficient bits of a candidate.
 *
 * The walk follows the candidate's split string in pre-order and mirrors the
 * syntax gating of encode_transform_coeff_csp() for a 4:2:0 intra CU:
 * split flags and chroma CBFs at internal nodes, luma CBF/coefficients at
 * every leaf, and one shared chroma TU per 8x8 luma area (the depth-4 chroma
 * block is emitted by the bottom-right 4x4 luma leaf after the same origin
 * adjustment the bitstream writer performs).
 *
 * \param rel_depth  transform depth relative to the CU root.
 * \param parent_u,parent_v  chroma CBFs signalled at the parent node.
 */
static double tu_bits_walk(encoder_state_t *state, const lcu_t *lcu,
                           int x, int y, int depth, int rel_depth,
                           const char *str, int *str_pos,
                           const joint_cbf_t *nodes, int *node_pos,
                           int luma_mode, int chroma_eff,
                           int parent_u, int parent_v)
{
  cabac_data_t *cabac = &state->search_cabac;
  const int width = LCU_WIDTH >> depth;
  const joint_cbf_t flags = nodes[(*node_pos)++];
  const int split = (str[(*str_pos)++] == '1');
  double bits = 0.0;

  // split_transform_flag: not coded at 4x4 nodes or beyond the SPS limit.
  if (width <= TR_MAX_WIDTH && width > TR_MIN_WIDTH &&
      rel_depth < state->encoder_control->cfg.tr_depth_intra) {
    cabac_ctx_t *ctx = &cabac->ctx.trans_subdiv_model[depth - 1];
    CABAC_FBITS_UPDATE(cabac, ctx, split, bits, "tr_split");
  }

  // Chroma CBFs of internal nodes (no 2x2 chroma transform at depth 4).
  if (depth < MAX_PU_DEPTH) {
    cabac_ctx_t *ctx = &cabac->ctx.qt_cbf_model_chroma[rel_depth];
    cabac->cur_ctx = ctx;
    if (rel_depth == 0 || parent_u) {
      CABAC_FBITS_UPDATE(cabac, ctx, flags.u, bits, "cbf_cb");
    }
    if (rel_depth == 0 || parent_v) {
      CABAC_FBITS_UPDATE(cabac, ctx, flags.v, bits, "cbf_cr");
    }
  }

  if (split) {
    const int offset = width / 2;
    bits += tu_bits_walk(state, lcu, x,          y,          depth + 1,
                         rel_depth + 1, str, str_pos, nodes, node_pos,
                         luma_mode, chroma_eff, flags.u, flags.v);
    bits += tu_bits_walk(state, lcu, x + offset, y,          depth + 1,
                         rel_depth + 1, str, str_pos, nodes, node_pos,
                         luma_mode, chroma_eff, flags.u, flags.v);
    bits += tu_bits_walk(state, lcu, x,          y + offset, depth + 1,
                         rel_depth + 1, str, str_pos, nodes, node_pos,
                         luma_mode, chroma_eff, flags.u, flags.v);
    bits += tu_bits_walk(state, lcu, x + offset, y + offset, depth + 1,
                         rel_depth + 1, str, str_pos, nodes, node_pos,
                         luma_mode, chroma_eff, flags.u, flags.v);
    return bits;
  }

  // Leaf TU: luma CBF (always present for intra) and luma coefficients.
  {
    cabac_ctx_t *ctx = &cabac->ctx.qt_cbf_model_luma[!rel_depth];
    CABAC_FBITS_UPDATE(cabac, ctx, flags.y, bits, "cbf_y");
    if (flags.y) {
      const int8_t scan = kvz_get_scan_order(CU_INTRA, luma_mode, depth,
                                             COLOR_Y, KVZ_CSP_420);
      const coeff_t *coeff = &lcu->coeff.y[xy_to_zorder(LCU_WIDTH,
                                                         SUB_SCU(x), SUB_SCU(y))];
      bits += kvz_get_coeff_cost(state, coeff, width, 0, scan);
    }
  }

  // Shared chroma TU. At depth 4 only the bottom-right luma leaf of the
  // four covering an 8x8 area codes it, after moving to the 8x8 origin.
  int cx = x;
  int cy = y;
  int chroma_depth = depth;
  if (depth == MAX_PU_DEPTH) {
    if ((x & 7) == 0 || (y & 7) == 0) return bits;
    cx -= 4;
    cy -= 4;
    chroma_depth = depth - 1;
  }
  if ((cx & 7) != 0 || (cy & 7) != 0) return bits;

  // The chroma TU of a split-to-4x4 8x8 area is reconstructed and stored at
  // its top-left cell, so read the CBF at the adjusted origin and the
  // signalling depth (depth - 1), exactly like the bitstream writer.
  const cu_info_t *chroma_cu = LCU_GET_CU_AT_PX(lcu, SUB_SCU(cx), SUB_SCU(cy));
  const int cb_u = cbf_is_set(chroma_cu->cbf, chroma_depth, COLOR_U);
  const int cb_v = cbf_is_set(chroma_cu->cbf, chroma_depth, COLOR_V);

  const int lcu_w_c = LCU_WIDTH >> 1;
  const int lx = SUB_SCU(cx) >> 1;
  const int ly = SUB_SCU(cy) >> 1;
  const int width_c = LCU_WIDTH >> (chroma_depth + 1);
  if (cb_u) {
    const int8_t scan = kvz_get_scan_order(CU_INTRA, chroma_eff, chroma_depth,
                                           COLOR_U, KVZ_CSP_420);
    bits += kvz_get_coeff_cost(state,
              &lcu->coeff.u[xy_to_zorder(lcu_w_c, lx, ly)], width_c, 2, scan);
  }
  if (cb_v) {
    const int8_t scan = kvz_get_scan_order(CU_INTRA, chroma_eff, chroma_depth,
                                           COLOR_V, KVZ_CSP_420);
    bits += kvz_get_coeff_cost(state,
              &lcu->coeff.v[xy_to_zorder(lcu_w_c, lx, ly)], width_c, 3, scan);
  }
  return bits;
}

/**
 * \brief Resolve the five chroma choices for one luma mode.
 *
 * \param mode         luma intra mode
 * \param pred_mode    stored CU chroma mode per syntax index (36 = derived,
 *                     34 = replacement of a colliding canonical mode)
 * \param eff_mode     mode actually used for prediction and scan order
 */
static void chroma_choices(int luma_mode, int8_t pred_mode[JOINT_NUM_CHROMA],
                           int8_t eff_mode[JOINT_NUM_CHROMA])
{
  for (int i = 0; i < 4; ++i) {
    const int canonical = joint_chroma_canonical[i];
    if (canonical == luma_mode) {
      // HEVC mode-34 replacement of the colliding direction.
      pred_mode[i] = 34;
      eff_mode[i] = 34;
    } else {
      pred_mode[i] = (int8_t)canonical;
      eff_mode[i] = (int8_t)canonical;
    }
  }
  // Derived: the chroma PU follows the luma direction.
  pred_mode[4] = JOINT_CHROMA_DERIVED;
  eff_mode[4] = (int8_t)luma_mode;
}

/**
 * \brief Reset the real CU area and reconstruct the winning combination
 *        directly on the real work tree.
 *
 * Reconstructing here (instead of copying scratch buffers) guarantees that
 * the tr_depth map, CBFs, z-order coefficient layout and reconstruction
 * pixels have exactly the representation the bitstream writer consumes,
 * including multi-level split trees. The committed neighbour data is shared
 * and read-only, so only the CU's own region is touched.
 */
static void reconstruct_winner_on_real(encoder_state_t *state,
                                       lcu_t *real,
                                       int x, int y, int depth,
                                       int x_local, int y_local,
                                       int cu_width, int grid_size,
                                       int luma_mode, int chroma_mode,
                                       const joint_tree_t *tree)
{
  // Re-initialize every SCU of the CU on the real tree.
  for (int yy = 0; yy < cu_width; yy += SCU_WIDTH) {
    for (int xx = 0; xx < cu_width; xx += SCU_WIDTH) {
      cu_info_t *cu = LCU_GET_CU_AT_PX(real, x_local + xx, y_local + yy);
      FILL(*cu, 0);
      cu->type = CU_INTRA;
      cu->depth = (uint8_t)depth;
      cu->part_size = SIZE_2Nx2N;
      cu->qp = state->qp;
      cu->joint_committed = 1;
      cu->intra.mode = (int8_t)luma_mode;
      cu->intra.mode_chroma = (int8_t)chroma_mode;
      cu->tr_depth = (uint8_t)depth;
    }
  }
  apply_tree(real, x_local, y_local, grid_size, tree);

  cu_info_t pred_cu;
  FILL(pred_cu, 0);
  pred_cu.depth = (uint8_t)depth;
  pred_cu.type = CU_INTRA;
  pred_cu.part_size = SIZE_2Nx2N;
  pred_cu.qp = state->qp;
  pred_cu.intra.mode = (int8_t)luma_mode;
  pred_cu.intra.mode_chroma = (int8_t)chroma_mode;
  pred_cu.tr_depth = (uint8_t)depth;

  kvz_intra_recon_cu(state, x, y, depth, luma_mode, chroma_mode,
                     &pred_cu, real, false, false);
  joint_fill_cbf(real, x_local, y_local, grid_size, tree);
}

/**
 * \brief Exhaustive joint intra search for one fully inside 2Nx2N intra CU.
 *
 * \param state     encoder state
 * \param x,y       CU origin in luma picture pixels
 * \param depth     CU depth (2 = 16x16, 3 = 8x8)
 * \param real      work-tree LCU of this depth, carrying the committed
 *                  neighbourhood and source pixels
 * \param cost_out  J of the winning candidate, on the same cost scale as the
 *                  conventional intra cost
 * \param mode_out  winning luma mode
 * \return          1 when the search ran and committed a winner, 0 otherwise
 */
int kvz_joint_search_cu(encoder_state_t *state, int x, int y, int depth,
                        lcu_t *real, int8_t *mode_out, double *cost_out,
                        uint64_t *trials_out, uint64_t *sse_out)
{
  const encoder_control_t *ctrl = state->encoder_control;
  if (!ctrl->cfg.joint_intra || !state->joint_scratch) return 0;

  const int cu_width = LCU_WIDTH >> depth;
  if (cu_width != 8 && cu_width != 16) return 0;
  if (x + cu_width > state->tile->frame->width ||
      y + cu_width > state->tile->frame->height) {
    return 0;
  }

  joint_scratch_t *s = (joint_scratch_t *)state->joint_scratch;
  lcu_t *scratch = &s->lcu;

  // Luma MPMs from the committed neighbours.
  int8_t mpm[3];
  {
    const int x_local = SUB_SCU(x);
    const int y_local = SUB_SCU(y);
    cu_info_t *left = (x >= SCU_WIDTH)
      ? LCU_GET_CU_AT_PX(real, x_local - SCU_WIDTH, y_local) : NULL;
    cu_info_t *above = (y >= SCU_WIDTH && y_local > 0)
      ? LCU_GET_CU_AT_PX(real, x_local, y_local - SCU_WIDTH) : NULL;
    kvz_intra_get_dir_luma_predictor(x, y, mpm,
                                     LCU_GET_CU_AT_PX(real, x_local, y_local),
                                     left, above);
  }

  joint_tree_t trees[JOINT_MAX_TREES];
  const int num_trees = build_trees(depth, trees);
  assert((cu_width == 8 && num_trees == 2) ||
         (cu_width == 16 && num_trees == 17));
  const int grid_size = 1 << (MAX_PU_DEPTH - depth);
  const int x_local = SUB_SCU(x);
  const int y_local = SUB_SCU(y);

  // Every candidate starts from the same search CABAC entropy state.
  cabac_data_t common_cabac;
  memcpy(&common_cabac, &state->search_cabac, sizeof(common_cabac));
  common_cabac.only_count = 1;
  common_cabac.update = 1;
  cabac_data_t saved_cabac;
  memcpy(&saved_cabac, &state->search_cabac, sizeof(saved_cabac));

  int have_best = 0;
  double best_cost = 0.0, best_bits = 0.0;
  uint64_t best_sse = 0;
  int best_luma = 0, best_chroma_idx = 0, best_tree = 0;
  uint64_t trials = 0;
  int obs_count = 0;
  const int run_id = s->run_seq++;

  for (int luma = 0; luma < JOINT_NUM_LUMA_MODES; ++luma) {
    int8_t pred_mode[JOINT_NUM_CHROMA];
    int8_t eff_mode[JOINT_NUM_CHROMA];
    chroma_choices(luma, pred_mode, eff_mode);

    for (int ci = 0; ci < JOINT_NUM_CHROMA; ++ci) {
      for (int ti = 0; ti < num_trees; ++ti) {
        const joint_tree_t *tree = &trees[ti];

        reset_scratch_cu(s, real, x_local, y_local, cu_width, depth,
                         luma, pred_mode[ci]);
        apply_tree(scratch, x_local, y_local, grid_size, tree);

        // Reconstruct (predict, quantize, inverse transform, clip) in normal
        // block order on the private scratch LCU.
        cu_info_t pred_cu;
        FILL(pred_cu, 0);
        pred_cu.depth = (uint8_t)depth;
        pred_cu.type = CU_INTRA;
        pred_cu.part_size = SIZE_2Nx2N;
        pred_cu.qp = state->qp;
        pred_cu.intra.mode = (int8_t)luma;
        pred_cu.intra.mode_chroma = pred_mode[ci];
        pred_cu.tr_depth = (uint8_t)depth;

        state->search_cabac = common_cabac;
        kvz_intra_recon_cu(state, x, y, depth, luma, pred_mode[ci],
                           &pred_cu, scratch, false, false);
        joint_fill_cbf(scratch, x_local, y_local, grid_size, tree);

        // Aggregate per-node CBFs in the same pre-order as the split string.
        joint_cbf_t node_flags[21];
        int cbf_pos = 0;
        aggregate_cbf(scratch, x_local, y_local, depth, grid_size, tree,
                      0, 0, grid_size, 0, &cbf_pos, node_flags);

        const uint64_t d = joint_cu_sse(scratch, x_local, y_local, cu_width);

        double bits = kvz_luma_mode_bits(state, (int8_t)luma, mpm);
        bits += kvz_chroma_mode_bits(state, eff_mode[ci], (int8_t)luma);
        int walk_str = 0;
        int walk_node = 0;
        bits += tu_bits_walk(state, scratch, x, y, depth, 0,
                             tree->split_str, &walk_str, node_flags, &walk_node,
                             luma, eff_mode[ci], 0, 0);
        const double cost = (double)d + state->lambda * bits;
        ++trials;

        const int better =
          !have_best ||
          cost < best_cost ||
          (cost == best_cost && (
            bits < best_bits ||
            (bits == best_bits && (
              luma < best_luma ||
              (luma == best_luma && (
                ci < best_chroma_idx ||
                (ci == best_chroma_idx &&
                 strcmp(tree->split_str, trees[best_tree].split_str) < 0)))))));
        if (better) {
          have_best = 1;
          best_cost = cost;
          best_bits = bits;
          best_sse = d;
          best_luma = luma;
          best_chroma_idx = ci;
          best_tree = ti;
        }

        if (joint_observer) {
          assert(obs_count < s->obs_capacity);
          kvz_joint_candidate_t *obs = &s->obs[obs_count++];
          memset(obs, 0, sizeof(*obs));
          obs->x = x;
          obs->y = y;
          obs->depth = depth;
          obs->run_id = run_id;
          obs->luma_mode = luma;
          obs->chroma_index = ci;
          obs->chroma_mode = pred_mode[ci];
          memcpy(obs->split_bits, tree->split_str,
                 strlen(tree->split_str) + 1);
          obs->sse = d;
          obs->bits = bits;
          obs->cost = cost;
          obs->winner = 0;
        }
      }
    }
  }

  // The experiments must not leave any trace in the entropy state.
  state->search_cabac = saved_cabac;
  if (!have_best) return 0;

  // Emit the buffered observations once the winner is known.
  if (joint_observer) {
    const kvz_encoder *enc = state->encoder_control->joint_encoder;
    for (int i = 0; i < obs_count; ++i) {
      kvz_joint_candidate_t *obs = &s->obs[i];
      obs->winner = (obs->luma_mode == best_luma &&
                     obs->chroma_index == best_chroma_idx &&
                     strcmp(obs->split_bits, trees[best_tree].split_str) == 0);
      joint_observer(enc, obs);
    }
  }

  // Reconstruct the winning combination directly on the real work tree so
  // that tr_depth, CBFs, z-order coefficients and pixels have exactly the
  // representation the bitstream writer expects.
  {
    const joint_tree_t *tree = &trees[best_tree];
    int8_t pred_mode[JOINT_NUM_CHROMA];
    int8_t eff_mode[JOINT_NUM_CHROMA];
    chroma_choices(best_luma, pred_mode, eff_mode);

    reconstruct_winner_on_real(state, real, x, y, depth,
                               x_local, y_local, cu_width, grid_size,
                               best_luma, pred_mode[best_chroma_idx], tree);
  }

  *mode_out = (int8_t)best_luma;
  *cost_out = best_cost;
  *trials_out = trials;
  *sse_out = best_sse;
  return 1;
}
