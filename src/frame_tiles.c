/*****************************************************************************
 * This file is part of Kvazaar HEVC encoder.
 *
 * Per-picture vertical tile split mode (frame tiles).
 *
 * The feature keeps the existing tile/slice/WPP machinery but gives every
 * in-flight encoder ring state its own geometry tables and rebuilt state
 * tree for the layout bound to that picture.  Cross-frame task dependencies
 * are mapped by global raster CTU coordinates onto the previous frame's real
 * tasks, so a layout change never reuses a previous frame's tile-local child
 * index as if it were the same spatial region.
 ****************************************************************************/

#include "frame_tiles.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "encoder.h"
#include "encoder_state-ctors_dtors.h"
#include "encoderstate.h"
#include "global.h"
#include "image.h"
#include "threadqueue.h"


/* Maximum conservative reference-support expansion in CTU units around a
 * task rectangle.  The encoder's own OWF MV completeness check allows at
 * most roughly one to two CTUs of down/right reach (including interpolation
 * and loop-filter support margins) for an immediately referenced frame, so
 * two CTUs on every side is a safe superset.  Waiting for a slightly larger
 * region is allowed by the design and still leaves unrelated old tiles free
 * to run. */
#define KVZ_FT_REF_MARGIN_CTU 2


struct kvz_ft_runtime {
  uint64_t layout_key;
  int write_pps;
  int split_ctu;
  int width_in_lcu;
  int height_in_lcu;
  int num_tiles;

  /* Per raster CTU of this frame: the WPP LCU job that finishes that CTU,
   * or NULL when this frame uses coarse tile jobs.  Borrowed pointers; the
   * jobs are owned by the state tree and stay alive until the tree is reset
   * (which only happens after this frame's output has been collected). */
  threadqueue_job_t **rs_jobs;

  /* Coarse per-tile completion jobs (one per column tile), plus the tile
   * rectangle in inclusive raster CTU coordinates. */
  threadqueue_job_t *tile_jobs[2];
  int tile_rect[2][4];

  /* 1 when the previous frame exposes per-CTU WPP jobs (then the LCU-level
   * hooks own cross-frame ordering); 0 for the coarse tile-job path. */
  int fine_grained;
};


static const kvz_ft_observer_t *g_ft_observer = NULL;


void kvz_ft_set_observer(const kvz_ft_observer_t *observer)
{
  g_ft_observer = observer;
}


void kvz_ft_emit(const kvz_ft_event_info_t *info)
{
  if (info != NULL && g_ft_observer != NULL && g_ft_observer->on_event != NULL) {
    g_ft_observer->on_event(g_ft_observer->user, info);
  }
}


/* ----------------------------------------------------------------------
 * Public setter and validation
 * ---------------------------------------------------------------------- */

int kvz_frame_tiles_split_valid(int split_ctu, int width)
{
  if (width <= 0) return 0;
  const int width_in_lcu = CEILDIV(width, LCU_WIDTH);
  return split_ctu >= 0 && split_ctu < width_in_lcu;
}


int kvz_picture_set_tile_split(kvz_picture *pic, int split_ctu)
{
  if (pic == NULL) return 0;
  if (!kvz_frame_tiles_split_valid(split_ctu, pic->width)) {
    return 0; /* Old value is left untouched. */
  }
  pic->tile_split_ctu = split_ctu;
  return 1;
}


int kvz_frame_tiles_picture_valid(const kvz_picture *pic)
{
  if (pic == NULL) return 0;
  return kvz_frame_tiles_split_valid(pic->tile_split_ctu, pic->width);
}


kvz_picture *kvz_frame_tiles_clone_picture(const kvz_picture *src)
{
  if (src == NULL) return NULL;

  kvz_picture *dst = kvz_image_alloc(src->chroma_format, src->width, src->height);
  if (dst == NULL) return NULL;

  for (int y = 0; y < src->height; ++y) {
    memcpy(dst->y + (size_t)y * dst->stride,
           src->y + (size_t)y * src->stride,
           sizeof(kvz_pixel) * (size_t)src->width);
  }

  if (src->chroma_format != KVZ_CSP_400 && dst->u != NULL && dst->v != NULL) {
    for (int y = 0; y < src->height_c; ++y) {
      memcpy(dst->u + (size_t)y * dst->stride_c,
             src->u + (size_t)y * src->stride_c,
             sizeof(kvz_pixel) * (size_t)src->width_c);
      memcpy(dst->v + (size_t)y * dst->stride_c,
             src->v + (size_t)y * src->stride_c,
             sizeof(kvz_pixel) * (size_t)src->width_c);
    }
  }

  dst->pts = src->pts;
  dst->dts = src->dts;
  dst->interlacing = src->interlacing;
  dst->tile_split_ctu = src->tile_split_ctu;
  dst->roi = src->roi;

  return dst;
}


/* ----------------------------------------------------------------------
 * Configuration profile
 * ---------------------------------------------------------------------- */

int kvz_frame_tiles_config_supported(const kvz_config *c)
{
  /* Mode off keeps the stock behaviour completely unchanged. */
  if (c == NULL || !c->frame_tiles) return 1;

#if KVZ_BIT_DEPTH != 8
  return 0;
#else
  if (c->input_bitdepth != 8) return 0;
#endif

  if (c->chroma_format != KVZ_CSP_420) return 0;
  if (c->input_format != KVZ_FORMAT_P420) return 0;
  if (c->source_scan_type != KVZ_INTERLACING_NONE) return 0;

  if (c->width <= 0 || c->height <= 0) return 0;
  if ((c->width & 1) != 0 || (c->height & 1) != 0) return 0;

  /* Fixed low-delay P profile: gop=0, no periodic intra, one reference,
   * no biprediction, fixed QP. */
  if (c->gop_len != 0) return 0;
  if (c->intra_period != 0) return 0;
  if (c->ref_frames != 1) return 0;
  if (c->bipred != 0) return 0;
  if (c->tmvp_enable != 1) return 0;

  if (c->qp < 0 || c->qp > 51) return 0;

  /* Rate control / CRF / VBV / ROI / VAQ / lookahead / temporal tools off. */
  if (c->rc_algorithm != KVZ_NO_RC) return 0;
  if (c->target_bitrate != 0) return 0;
  if (c->crf >= 0.0) return 0;
  if (c->vbv_maxrate != 0) return 0;
  if (c->vaq != 0) return 0;
  if (c->lookahead != 0) return 0;
  if (c->roi.file_path != NULL) return 0;
  if (c->mctf != 0) return 0;
  if (c->adaptive_gop != 0) return 0;
  if (c->cutree > 0 || c->scenecut > 0) return 0;

  /* The mode owns the tile topology: no static tile/slice configuration
   * may be supplied. */
  if (c->tiles_width_count != 1 || c->tiles_height_count != 1) return 0;
  if (c->tiles_width_split != NULL || c->tiles_height_split != NULL) return 0;
  if (c->slice_count > 1 || c->slice_addresses_in_ts != NULL) {
    /* config_init always allocates one address; only reject explicit specs
     * that point at more than the default single slice. */
    if (c->slice_count != 1) return 0;
  }

  /* Cross-tile motion is part of the feature, so MV constraints must be
   * NONE. */
  if (c->mv_constraint != KVZ_MV_CONSTRAIN_NONE) return 0;

  /* owf=-1 (auto) and owf>=0 are accepted; the pipeline code is generic. */
  if (c->owf < -1) return 0;

  return 1;
}


void kvz_frame_tiles_normalize_config(kvz_config *c)
{
  if (c == NULL || !c->frame_tiles) return;

  /* Baseline geometry: one whole-frame tile description in the shared
   * control; each picture's own split replaces it per state slot. */
  c->tiles_width_count = 1;
  c->tiles_height_count = 1;
  c->tiles_width_split = NULL;
  c->tiles_height_split = NULL;

  /* One independent slice per column tile.  The separate wpp switch keeps
   * controlling entropy-coding sync / wavefront rows inside each slice. */
  c->slices = KVZ_SLICES_TILES;
  c->slice_count = 1;

  c->mv_constraint = KVZ_MV_CONSTRAIN_NONE;
}


/* ----------------------------------------------------------------------
 * Geometry construction
 * ---------------------------------------------------------------------- */

int kvz_ft_geom_build(int split_ctu, int width_px, int height_px,
                      kvz_ft_geom_t *g)
{
  if (g == NULL) return 0;
  memset(g, 0, sizeof(*g));

  if (height_px <= 0 || !kvz_frame_tiles_split_valid(split_ctu, width_px)) {
    return 0;
  }

  const int W = CEILDIV(width_px, LCU_WIDTH);
  const int H = CEILDIV(height_px, LCU_WIDTH);
  const int num_ctbs = W * H;

  g->width_px = width_px;
  g->height_px = height_px;
  g->width_in_lcu = W;
  g->height_in_lcu = H;
  g->split_ctu = split_ctu;
  g->num_cols = (split_ctu == 0) ? 1 : 2;

  if (g->num_cols == 1) {
    g->col_bd[0] = 0;
    g->col_bd[1] = W;
    g->col_width[0] = W;
  } else {
    g->col_bd[0] = 0;
    g->col_bd[1] = split_ctu;
    g->col_bd[2] = W;
    g->col_width[0] = split_ctu;
    g->col_width[1] = W - split_ctu;
  }

  g->rs_to_ts = MALLOC(int32_t, num_ctbs);
  g->ts_to_rs = MALLOC(int32_t, num_ctbs);
  g->tile_id = MALLOC(int32_t, num_ctbs);
  if (!g->rs_to_ts || !g->ts_to_rs || !g->tile_id) {
    kvz_ft_geom_free(g);
    return 0;
  }

  /* Faithful implementation of equations (6-3)..(6-9) of ITU-T H.265,
   * restricted to one tile row (vertical column splits). */
  const int row_height[1] = { H };
  const int row_bd[2] = { 0, H };

  for (int j = 0; j < num_ctbs; ++j) {
    const int tbX = j % W;
    const int tbY = j / W;

    int tileX = 0;
    for (int i = 0; i < g->num_cols; ++i) {
      if (tbX >= g->col_bd[i]) tileX = i;
    }
    const int tileY = 0;

    int ts = 0;
    for (int i = 0; i < tileX; ++i) {
      ts += row_height[tileY] * g->col_width[i];
    }
    for (int i = 0; i < tileY; ++i) {
      ts += W * row_height[i];
    }
    ts += (tbY - row_bd[tileY]) * g->col_width[tileX]
        + (tbX - g->col_bd[tileX]);

    g->rs_to_ts[j] = (int32_t)ts;
  }

  for (int j = 0; j < num_ctbs; ++j) {
    g->ts_to_rs[g->rs_to_ts[j]] = (int32_t)j;
  }

  int tile_idx = 0;
  for (int tile_row = 0; tile_row < 1; ++tile_row) {
    for (int tile_col = 0; tile_col < g->num_cols; ++tile_col) {
      for (int y = row_bd[tile_row]; y < row_bd[tile_row + 1]; ++y) {
        for (int x = g->col_bd[tile_col]; x < g->col_bd[tile_col + 1]; ++x) {
          const int rs = y * W + x;
          g->tile_id[g->rs_to_ts[rs]] = (int32_t)tile_idx;
        }
      }
      ++tile_idx;
    }
  }

  /* Slice starts in tile-scan order, one independent slice per column tile. */
  for (int tc = 0; tc < g->num_cols; ++tc) {
    const int rs_origin = g->col_bd[tc]; /* y = 0 */
    g->slice_addr_ts[tc] = g->rs_to_ts[rs_origin];
  }

  return 1;
}


void kvz_ft_geom_free(kvz_ft_geom_t *g)
{
  if (g == NULL) return;
  FREE_POINTER(g->rs_to_ts);
  FREE_POINTER(g->ts_to_rs);
  FREE_POINTER(g->tile_id);
}


/* Rebuild the geometry tables owned by a slot control for one split. */
static int ft_control_geom_update(encoder_control_t *c, int split_ctu)
{
  kvz_ft_geom_t g;
  if (!kvz_ft_geom_build(split_ctu, c->cfg.width, c->cfg.height, &g)) {
    return 0;
  }

  /* The slot control owns all of these tables; release the previous
   * per-frame layout before installing the new one. */
  FREE_POINTER(c->tiles_col_width);
  FREE_POINTER(c->tiles_row_height);
  FREE_POINTER(c->tiles_col_bd);
  FREE_POINTER(c->tiles_row_bd);
  FREE_POINTER(c->tiles_ctb_addr_rs_to_ts);
  FREE_POINTER(c->tiles_ctb_addr_ts_to_rs);
  FREE_POINTER(c->tiles_tile_id);
  FREE_POINTER(c->slice_addresses_in_ts);

  int32_t *col_width = MALLOC(int32_t, g.num_cols);
  int32_t *row_height = MALLOC(int32_t, 1);
  int32_t *col_bd = MALLOC(int32_t, g.num_cols + 1);
  int32_t *row_bd = MALLOC(int32_t, 2);
  int *slice_addr = MALLOC(int, g.num_cols);
  if (!col_width || !row_height || !col_bd || !row_bd || !slice_addr) {
    free(col_width); free(row_height); free(col_bd); free(row_bd); free(slice_addr);
    kvz_ft_geom_free(&g);
    return 0;
  }

  for (int i = 0; i < g.num_cols; ++i) col_width[i] = g.col_width[i];
  row_height[0] = g.height_in_lcu;
  for (int i = 0; i <= g.num_cols; ++i) col_bd[i] = g.col_bd[i];
  row_bd[0] = 0;
  row_bd[1] = g.height_in_lcu;
  for (int i = 0; i < g.num_cols; ++i) slice_addr[i] = g.slice_addr_ts[i];

  c->tiles_col_width = col_width;
  c->tiles_row_height = row_height;
  c->tiles_col_bd = col_bd;
  c->tiles_row_bd = row_bd;
  c->tiles_ctb_addr_rs_to_ts = g.rs_to_ts;
  c->tiles_ctb_addr_ts_to_rs = g.ts_to_rs;
  c->tiles_tile_id = g.tile_id;
  c->slice_addresses_in_ts = slice_addr;

  /* Ownership of the three big tables moved into the control. */
  g.rs_to_ts = NULL;
  g.ts_to_rs = NULL;
  g.tile_id = NULL;
  kvz_ft_geom_free(&g);

  c->slice_count = g.num_cols;
  c->cfg.tiles_width_count = g.num_cols;
  c->cfg.tiles_height_count = 1;
  c->tiles_enable = 1; /* Always at least one column tile. */
  c->tiles_uniform_spacing_flag = (g.num_cols == 1);
  c->pps.dependent_slice_segments_enabled_flag = 0;

  return 1;
}


/* ----------------------------------------------------------------------
 * Per-ring-slot private control
 * ---------------------------------------------------------------------- */

struct encoder_control_t *kvz_frame_tiles_slot_control_new(
    const struct encoder_control_t *master)
{
  if (master == NULL) return NULL;

  encoder_control_t *slot = calloc(1, sizeof(encoder_control_t));
  if (slot == NULL) return NULL;

  /* Shallow copy: shared read-only resources and the thread queue / work
   * tree pool stay shared; the geometry pointers are detached so the slot
   * owns its own tables from the first update. */
  memcpy(slot, master, sizeof(*slot));

  slot->tiles_col_width = NULL;
  slot->tiles_row_height = NULL;
  slot->tiles_col_bd = NULL;
  slot->tiles_row_bd = NULL;
  slot->tiles_ctb_addr_rs_to_ts = NULL;
  slot->tiles_ctb_addr_ts_to_rs = NULL;
  slot->tiles_tile_id = NULL;
  slot->slice_addresses_in_ts = NULL;

  /* Install the initial single-tile geometry (layout s == 0). */
  if (!ft_control_geom_update(slot, 0)) {
    free(slot);
    return NULL;
  }

  return slot;
}


void kvz_frame_tiles_slot_control_free(struct encoder_control_t *slot)
{
  if (slot == NULL) return;

  FREE_POINTER(slot->tiles_col_width);
  FREE_POINTER(slot->tiles_row_height);
  FREE_POINTER(slot->tiles_col_bd);
  FREE_POINTER(slot->tiles_row_bd);
  FREE_POINTER(slot->tiles_ctb_addr_rs_to_ts);
  FREE_POINTER(slot->tiles_ctb_addr_ts_to_rs);
  FREE_POINTER(slot->tiles_tile_id);
  FREE_POINTER(slot->slice_addresses_in_ts);

  /* Do NOT free threadqueue, work_tree_pool, scaling lists, rc data,
   * lookahead or the embedded fast-coeff table: those are owned by the
   * master control and shared by all slots. */
  free(slot);
}


/* ----------------------------------------------------------------------
 * Per-frame runtime and binding
 * ---------------------------------------------------------------------- */

void kvz_frame_tiles_runtime_free(encoder_state_t *main_state)
{
  /* The runtime is owned only by a MAIN ring state; the finalize hook runs
   * for every node in the tree, so ignore child states (their ft is NULL). */
  if (main_state == NULL || main_state->type != ENCODER_STATE_TYPE_MAIN) return;
  if (main_state->ft == NULL) return;
  struct kvz_ft_runtime *rt = main_state->ft;
  FREE_POINTER(rt->rs_jobs);
  free(rt);
  main_state->ft = NULL;
}


int kvz_ft_must_write_parameter_sets(const encoder_state_t *main_state)
{
  if (main_state == NULL || main_state->ft == NULL) return 1;
  return main_state->ft->write_pps;
}


void kvz_ft_wait_previous_frame(const encoder_state_t *main_state)
{
  if (main_state == NULL || main_state->type != ENCODER_STATE_TYPE_MAIN) return;
  if (!main_state->encoder_control || !main_state->encoder_control->cfg.frame_tiles) return;

  /* Only the fully inline path needs this: wpp=0 with a single top-level
   * tile/slice child encodes the LCUs synchronously on the calling thread
   * and creates no cross-frame job dependencies.  In every other topology
   * (wpp=1 WPP LCU jobs, or wpp=0 with two column tiles -> async tile
   * jobs) cross-frame ordering is wired through the dependency hooks. */
  if (main_state->encoder_control->cfg.wpp) return;
  if (main_state->children == NULL ||
      main_state->children[0].encoder_control == NULL ||
      main_state->children[1].encoder_control != NULL) {
    return;
  }

  const encoder_state_t *prev = main_state->previous_encoder_state;
  /* OWF == 0 uses a single ring slot linked to itself; encode_internal has
   * already waited for and collected the previous frame.  Frame 0 has no
   * predecessor. */
  if (prev == NULL || prev == main_state) return;

  /* The previous slot's bitstream job depends on all of its reconstruction
   * jobs, so waiting for it guarantees the reference picture (and its
   * loop-filtered pixels / cu arrays) is complete.  The pointer is only
   * mutated on the API thread (output collection), which is the thread
   * calling us here.  NULL means the previous output was already collected. */
  threadqueue_job_t *prev_bs = prev->tqj_bitstream_written;
  if (prev_bs != NULL) {
    kvz_threadqueue_waitfor(main_state->encoder_control->threadqueue, prev_bs);
  }
}


static int ft_coding_frame_num(const encoder_state_t *main_state)
{
  const encoder_state_t *prev = main_state->previous_encoder_state;
  if (main_state->frame != NULL && main_state->frame->num >= 0) {
    /* On a ring reuse the frame number still belongs to the previous
     * occupant; the new number is the predecessor's number plus one. */
    if (prev != NULL && prev != main_state && prev->frame != NULL) {
      return prev->frame->num + 1;
    }
    if (prev == main_state) {
      return main_state->frame->num + 1;
    }
    return main_state->frame->num;
  }
  if (prev != NULL && prev->frame != NULL) return prev->frame->num + 1;
  return 0;
}


int kvz_frame_tiles_bind(encoder_state_t *main_state, const kvz_picture *pic)
{
  if (main_state == NULL || pic == NULL || main_state->encoder_control == NULL) {
    return 0;
  }
  encoder_control_t *c = (encoder_control_t *)main_state->encoder_control;
  const int split_ctu = pic->tile_split_ctu;

  if (!kvz_frame_tiles_split_valid(split_ctu, pic->width)) return 0;

  const uint64_t layout_key =
      ((uint64_t)(uint32_t)pic->width << 32) |
      ((uint64_t)(uint32_t)pic->height << 16) |
      (uint32_t)split_ctu;

  /* PPS/VPS/SPS are written only when the layout changes relative to the
   * previous coding frame (frame 0 always writes them).  The decision is
   * taken here on the API thread from the bound layouts; queued frames never
   * read a later layout. */
  int write_pps = 1;
  const encoder_state_t *prev_main = main_state->previous_encoder_state;
  if (prev_main != NULL) {
    if (prev_main == main_state) {
      if (main_state->ft != NULL) {
        write_pps = (main_state->ft->layout_key != layout_key);
      }
    } else if (prev_main->ft != NULL) {
      write_pps = (prev_main->ft->layout_key != layout_key);
    }
  }

  /* Install the new geometry in this slot's private control and rebuild the
   * whole child state tree (tile/slice/wavefront topology, LCU order and
   * neighbour links) for exactly this layout. */
  if (!ft_control_geom_update(c, split_ctu)) return 0;

  kvz_encoder_state_reset_children(main_state);
  if (!kvz_encoder_state_build_children(main_state)) {
    fprintf(stderr, "frame-tiles: failed to build encoder state tree for split %d\n",
            split_ctu);
    return 0;
  }

  kvz_frame_tiles_runtime_free(main_state);

  struct kvz_ft_runtime *rt = calloc(1, sizeof(*rt));
  if (rt == NULL) return 0;
  rt->layout_key = layout_key;
  rt->write_pps = write_pps;
  rt->split_ctu = split_ctu;
  rt->width_in_lcu = c->in.width_in_lcu;
  rt->height_in_lcu = c->in.height_in_lcu;
  rt->num_tiles = c->slice_count;
  rt->rs_jobs = calloc((size_t)rt->width_in_lcu * rt->height_in_lcu,
                       sizeof(*rt->rs_jobs));
  if (rt->rs_jobs == NULL) {
    free(rt);
    return 0;
  }
  for (int ti = 0; ti < rt->num_tiles && ti < 2; ++ti) {
    rt->tile_jobs[ti] = NULL;
    rt->tile_rect[ti][0] = c->tiles_col_bd[ti];
    rt->tile_rect[ti][1] = 0;
    rt->tile_rect[ti][2] = c->tiles_col_bd[ti + 1] - 1;
    rt->tile_rect[ti][3] = c->in.height_in_lcu - 1;
  }
  main_state->ft = rt;

  kvz_ft_event_info_t info;
  memset(&info, 0, sizeof(info));
  info.kind = KVZ_FT_EVT_BIND;
  info.frame_num = ft_coding_frame_num(main_state);
  info.poc = info.frame_num;
  info.split_ctu = split_ctu;
  info.width_in_lcu = rt->width_in_lcu;
  info.height_in_lcu = rt->height_in_lcu;
  kvz_ft_emit(&info);

  return 1;
}


/* ----------------------------------------------------------------------
 * Job indexing and spatial dependency mapping
 * ---------------------------------------------------------------------- */

static void ft_index_walk(encoder_state_t *s, struct kvz_ft_runtime *rt)
{
  if (s->is_leaf && s->lcu_order_count > 0 && s->tile != NULL) {
    for (uint32_t i = 0; i < s->lcu_order_count; ++i) {
      const lcu_order_element_t *el = &s->lcu_order[i];
      const int gx = s->tile->lcu_offset_x + el->position.x;
      const int gy = s->tile->lcu_offset_y + el->position.y;
      const int rs = gy * rt->width_in_lcu + gx;
      const int tile_num_ctbs =
          s->tile->frame->width_in_lcu * s->tile->frame->height_in_lcu;
      if (rs >= 0 && rs < rt->width_in_lcu * rt->height_in_lcu &&
          el->id >= 0 && el->id < tile_num_ctbs &&
          s->tile->wf_jobs != NULL) {
        rt->rs_jobs[rs] = s->tile->wf_jobs[el->id];
      }
    }
  }
  if (s->children != NULL) {
    for (int i = 0; s->children[i].encoder_control != NULL; ++i) {
      ft_index_walk(&s->children[i], rt);
    }
  }
}


void kvz_frame_tiles_index_jobs(encoder_state_t *main_state)
{
  if (main_state == NULL || main_state->ft == NULL) return;
  struct kvz_ft_runtime *rt = main_state->ft;

  ft_index_walk(main_state, rt);

  rt->fine_grained = 0;
  for (int rs = 0; rs < rt->width_in_lcu * rt->height_in_lcu; ++rs) {
    if (rt->rs_jobs[rs] != NULL) { rt->fine_grained = 1; break; }
  }

  /* Coarse per-tile completion jobs live on the MAIN's top-level SLICE
   * children in column-tile order. */
  if (main_state->children != NULL) {
    for (int i = 0; i < rt->num_tiles && i < 2; ++i) {
      encoder_state_t *ch = &main_state->children[i];
      if (ch->encoder_control == NULL) break;
      rt->tile_jobs[i] = ch->tqj_recon_done;
    }
  }
}


static encoder_state_t *ft_root_main(encoder_state_t *s)
{
  encoder_state_t *root = s;
  while (root->parent != NULL) root = root->parent;
  return root;
}


static encoder_state_t *ft_find_tile_descendant(encoder_state_t *s)
{
  if (s->type == ENCODER_STATE_TYPE_TILE && s->tile != NULL) return s;
  if (s->children != NULL) {
    for (int i = 0; s->children[i].encoder_control != NULL; ++i) {
      encoder_state_t *found = ft_find_tile_descendant(&s->children[i]);
      if (found != NULL) return found;
    }
  }
  return NULL;
}


/* Add dependencies from job to every previous-frame task covering the given
 * inclusive raster CTU rectangle (already margin-expanded by the caller).
 * When use_fine_map is set, resolve through the per-CTU WPP job map;
 * otherwise (coarse tile-job path) wait for all of the previous frame's
 * column-tile completion jobs. */
static void ft_add_region_deps(encoder_state_t *cur_main,
                               int rx0, int ry0, int rx1, int ry1,
                               void *job, int use_fine_map,
                               kvz_ft_dep_rec_t *rec)
{
  struct kvz_ft_runtime *cur_rt = cur_main->ft;
  const int W = cur_rt->width_in_lcu;
  const int H = cur_rt->height_in_lcu;

  rx0 = MAX(0, rx0); ry0 = MAX(0, ry0);
  rx1 = MIN(W - 1, rx1); ry1 = MIN(H - 1, ry1);
  if (rx0 > rx1) { int t = rx0; rx0 = rx1; rx1 = t; }
  if (ry0 > ry1) { int t = ry0; ry0 = ry1; ry1 = t; }

  /* The caller fills rec->cur_rs_* with the actual task rectangle; the
   * clamped, margin-expanded query range is reported as the initial mapped
   * range and refined to the union of jobs actually depended on. */
  rec->prev_frame = -1;
  rec->prev_jobs = 0;
  rec->prev_rs_x0 = rx0; rec->prev_rs_y0 = ry0;
  rec->prev_rs_x1 = rx1; rec->prev_rs_y1 = ry1;

  const encoder_state_t *prev_main = cur_main->previous_encoder_state;
  if (prev_main == NULL || prev_main == cur_main || prev_main->ft == NULL) {
    /* owf == 0: the previous picture is fully drained before this one starts,
     * so no cross-frame job dependencies are needed. */
    return;
  }

  const struct kvz_ft_runtime *pr = prev_main->ft;
  rec->prev_frame = prev_main->frame != NULL ? prev_main->frame->num : -1;

  int added = 0;
  int ux0 = pr->width_in_lcu, uy0 = pr->height_in_lcu, ux1 = -1, uy1 = -1;

  /* Fine granularity: one WPP LCU job per raster CTU. */
  if (use_fine_map && pr->fine_grained) {
    for (int y = ry0; y <= ry1; ++y) {
      for (int x = rx0; x <= rx1; ++x) {
        const int rs = y * W + x;
        threadqueue_job_t *dep = pr->rs_jobs[rs];
        if (dep != NULL) {
          kvz_threadqueue_job_dep_add((threadqueue_job_t *)job, dep);
          ++added;
          if (x < ux0) ux0 = x;
          if (y < uy0) uy0 = y;
          if (x > ux1) ux1 = x;
          if (y > uy1) uy1 = y;
        }
      }
    }
  }

  if (added == 0) {
    /* Coarse granularity (WPP disabled, or a single-row tile encoded as one
     * leaf): the previous frame exposes one completion job per column tile
     * and no per-CTU job map.  Motion compensation and loop filtering can
     * reach across the changed split, so conservatively wait for ALL of the
     * previous frame's tile jobs -- the same ordering the stock tile path
     * uses.  Cross-frame overlap is still preserved (frame N waits for
     * frame N-1's tiles, not for its own output or for a drain). */
    for (int ti = 0; ti < pr->num_tiles && ti < 2; ++ti) {
      threadqueue_job_t *dep = pr->tile_jobs[ti];
      if (dep != NULL) {
        kvz_threadqueue_job_dep_add((threadqueue_job_t *)job, dep);
        ++added;
        ux0 = MIN(ux0, pr->tile_rect[ti][0]); uy0 = MIN(uy0, pr->tile_rect[ti][1]);
        ux1 = MAX(ux1, pr->tile_rect[ti][2]); uy1 = MAX(uy1, pr->tile_rect[ti][3]);
      }
    }
  }

  rec->prev_jobs = added;
  if (added > 0) {
    rec->prev_rs_x0 = ux0; rec->prev_rs_y0 = uy0;
    rec->prev_rs_x1 = ux1; rec->prev_rs_y1 = uy1;
  }
}


void kvz_ft_add_tile_job_deps(encoder_state_t *main_state,
                              int child_index, void *job)
{
  if (main_state == NULL || main_state->ft == NULL || job == NULL) return;
  if (child_index < 0 || main_state->children == NULL ||
      main_state->children[child_index].encoder_control == NULL) return;

  encoder_state_t *child = &main_state->children[child_index];
  encoder_state_t *tile = ft_find_tile_descendant(child);

  int x0, y0, x1, y1, tile_id;
  if (tile != NULL && tile->tile != NULL && tile->tile->frame != NULL) {
    x0 = tile->tile->lcu_offset_x;
    y0 = tile->tile->lcu_offset_y;
    x1 = x0 + tile->tile->frame->width_in_lcu - 1;
    y1 = y0 + tile->tile->frame->height_in_lcu - 1;
    tile_id = tile->tile->id;
  } else {
    /* Fallback: the whole frame. */
    x0 = 0; y0 = 0;
    x1 = main_state->ft->width_in_lcu - 1;
    y1 = main_state->ft->height_in_lcu - 1;
    tile_id = child->slice != NULL ? child->slice->id : child_index;
  }

  kvz_ft_dep_rec_t rec;
  memset(&rec, 0, sizeof(rec));
  rec.cur_frame = main_state->frame != NULL ? main_state->frame->num : -1;
  rec.cur_task_kind = 0;
  rec.cur_tile_id = tile_id;
  rec.cur_rs_x = x0;
  rec.cur_rs_y = y0;
  rec.cur_rs_w = x1 - x0 + 1;
  rec.cur_rs_h = y1 - y0 + 1;

  ft_add_region_deps(main_state,
                     x0 - KVZ_FT_REF_MARGIN_CTU,
                     y0 - KVZ_FT_REF_MARGIN_CTU,
                     x1 + KVZ_FT_REF_MARGIN_CTU,
                     y1 + KVZ_FT_REF_MARGIN_CTU,
                     job, 0 /* coarse tile jobs only */, &rec);

  kvz_ft_event_info_t info;
  memset(&info, 0, sizeof(info));
  info.kind = KVZ_FT_EVT_DEP;
  info.frame_num = rec.cur_frame;
  info.poc = rec.cur_frame;
  info.split_ctu = main_state->ft->split_ctu;
  info.width_in_lcu = main_state->ft->width_in_lcu;
  info.height_in_lcu = main_state->ft->height_in_lcu;
  info.tile_id = tile_id;
  info.deps = &rec;
  info.dep_count = 1;
  kvz_ft_emit(&info);
}


void kvz_ft_add_lcu_job_deps(encoder_state_t *leaf_state,
                             const void *lcu_elem, void *job)
{
  if (leaf_state == NULL || lcu_elem == NULL || job == NULL) return;
  encoder_state_t *root = ft_root_main(leaf_state);
  if (root->ft == NULL) return;

  const lcu_order_element_t *el = (const lcu_order_element_t *)lcu_elem;
  if (leaf_state->tile == NULL) return;

  const int gx = leaf_state->tile->lcu_offset_x + el->position.x;
  const int gy = leaf_state->tile->lcu_offset_y + el->position.y;

  kvz_ft_dep_rec_t rec;
  memset(&rec, 0, sizeof(rec));
  rec.cur_frame = root->frame != NULL ? root->frame->num : -1;
  rec.cur_task_kind = 1;
  rec.cur_tile_id = leaf_state->tile->id;
  rec.cur_rs_x = gx;
  rec.cur_rs_y = gy;
  rec.cur_rs_w = 1;
  rec.cur_rs_h = 1;

  ft_add_region_deps(root,
                     gx - KVZ_FT_REF_MARGIN_CTU,
                     gy - KVZ_FT_REF_MARGIN_CTU,
                     gx + KVZ_FT_REF_MARGIN_CTU,
                     gy + KVZ_FT_REF_MARGIN_CTU,
                     job, 1 /* per-CTU WPP job map */, &rec);

  kvz_ft_event_info_t info;
  memset(&info, 0, sizeof(info));
  info.kind = KVZ_FT_EVT_DEP;
  info.frame_num = rec.cur_frame;
  info.poc = rec.cur_frame;
  info.split_ctu = root->ft->split_ctu;
  info.width_in_lcu = root->ft->width_in_lcu;
  info.height_in_lcu = root->ft->height_in_lcu;
  info.tile_id = leaf_state->tile->id;
  info.rs_x = gx;
  info.rs_y = gy;
  info.lcu_id = el->id;
  info.deps = &rec;
  info.dep_count = 1;
  kvz_ft_emit(&info);
}


void kvz_ft_lcu_stage(int begin, encoder_state_t *leaf_state,
                      const void *lcu_elem)
{
  if (g_ft_observer == NULL || leaf_state == NULL || lcu_elem == NULL) return;
  encoder_state_t *root = ft_root_main(leaf_state);
  const lcu_order_element_t *el = (const lcu_order_element_t *)lcu_elem;
  if (leaf_state->tile == NULL) return;

  kvz_ft_event_info_t info;
  memset(&info, 0, sizeof(info));
  info.kind = begin ? KVZ_FT_EVT_LCU_BEGIN : KVZ_FT_EVT_LCU_END;
  info.frame_num = leaf_state->frame != NULL ? leaf_state->frame->num : -1;
  info.poc = info.frame_num;
  if (root->ft != NULL) {
    info.split_ctu = root->ft->split_ctu;
    info.width_in_lcu = root->ft->width_in_lcu;
    info.height_in_lcu = root->ft->height_in_lcu;
  } else if (leaf_state->encoder_control != NULL) {
    info.width_in_lcu = leaf_state->encoder_control->in.width_in_lcu;
    info.height_in_lcu = leaf_state->encoder_control->in.height_in_lcu;
  }
  info.tile_id = leaf_state->tile->id;
  info.rs_x = leaf_state->tile->lcu_offset_x + el->position.x;
  info.rs_y = leaf_state->tile->lcu_offset_y + el->position.y;
  info.lcu_id = el->id;
  kvz_ft_emit(&info);
}
