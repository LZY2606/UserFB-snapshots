#ifndef FRAME_TILES_H_
#define FRAME_TILES_H_
/*****************************************************************************
 * Per-picture vertical tile split mode for Kvazaar.
 *
 * This module implements the optional, default-off "frame tiles" feature:
 * every input picture may carry its own vertical tile split
 * (kvz_picture::tile_split_ctu) and the encoder binds that layout to the
 * picture at acceptance time.  Layouts may change between consecutive
 * pictures without inserting an IDR, restarting the encoder or draining the
 * OWF pipeline: each in-flight encoder state keeps its own geometry tables,
 * state tree and task identity, and cross-frame task dependencies are mapped
 * by spatial CTU coordinates instead of child index.
 *
 * The public entry point is kvz_picture_set_tile_split().  The remaining
 * declarations are used by the Kvazaar encoder core and by the dedicated
 * tests / example built through task_support/run.sh.
 ****************************************************************************/

#include <stddef.h>
#include <stdint.h>

#include "kvazaar.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ======================================================================
 * Public API
 * ====================================================================== */

/**
 * \brief Set the per-picture vertical tile split.
 *
 * \param pic        picture allocated with kvz_api::picture_alloc (or any
 *                   kvz_picture produced by the API)
 * \param split_ctu  0 means a single column tile.  A positive value s means
 *                   that the picture is split into two column tiles immediately
 *                   before CTU column s of the whole picture.  The legal
 *                   range is 0 <= s < ceil(width / 64).
 *
 * \return 1 when the value is legal and the field was copied, 0 when the
 *         value is illegal (the old value is left untouched) or pic is NULL.
 */
KVZ_PUBLIC int kvz_picture_set_tile_split(kvz_picture *pic, int split_ctu);

/**
 * \brief Check a split value against a picture width in pixels.
 *
 * Legal range: 0 <= split_ctu < CEILDIV(width, LCU_WIDTH) with LCU_WIDTH
 * equal to 64.
 */
int kvz_frame_tiles_split_valid(int split_ctu, int width);

/* ======================================================================
 * Geometry description (also used by the independent tests)
 * ====================================================================== */

/**
 * \brief Fully resolved vertical-only tile geometry for one picture.
 *
 * All tables are indexed by CTB address.  rs_to_ts maps a raster-scan CTB
 * address (y * width_in_lcu + x) to tile-scan order; ts_to_rs is the
 * reverse map; tile_id is indexed by tile-scan address, matching the rest of
 * Kvazaar's tile machinery.
 */
typedef struct kvz_ft_geom {
  int width_px;
  int height_px;
  int width_in_lcu;
  int height_in_lcu;
  int num_cols;                 /*!< 1 (split == 0) or 2 (split > 0) */
  int split_ctu;                /*!< Bound split value. */
  int col_bd[3];                /*!< Column boundaries in CTU units. */
  int col_width[2];             /*!< Column widths in CTU units. */
  int32_t *rs_to_ts;            /*!< [width_in_lcu * height_in_lcu] */
  int32_t *ts_to_rs;            /*!< [width_in_lcu * height_in_lcu] */
  int32_t *tile_id;             /*!< [num_ctbs], indexed by TS. */
  int slice_addr_ts[2];         /*!< First TS address of each column tile. */
} kvz_ft_geom_t;

/**
 * \brief Build the geometry for a split.
 *
 * \return 1 on success, 0 for an illegal split or allocation failure.
 *         The caller must release the tables with kvz_ft_geom_free().
 */
int kvz_ft_geom_build(int split_ctu, int width_px, int height_px,
                     kvz_ft_geom_t *geom);

void kvz_ft_geom_free(kvz_ft_geom_t *geom);

/* ======================================================================
 * Encoder integration (used by the Kvazaar encoder sources, not part of
 * the stable ABI)
 * ====================================================================== */

struct encoder_state_t;
struct encoder_control_t;

/**
 * \brief Validate the configuration when cfg->frame_tiles is enabled.
 *
 * Returns 1 if the restricted supported profile is satisfied, 0 otherwise so
 * that kvz_encoder_open() rejects the combination.
 */
int kvz_frame_tiles_config_supported(const kvz_config *cfg);

/**
 * \brief Force the frame-tiles baseline topology on a config copy.
 *
 * Frame tiles always starts from a single whole-frame tile description in
 * the shared control, uses one independent slice per column tile
 * (KVZ_SLICES_TILES) and MV constraint NONE; the per-picture layout supplies
 * the actual 1- or 2-column geometry.
 */
void kvz_frame_tiles_normalize_config(kvz_config *cfg);

/**
 * \brief Create a per-ring-slot private encoder control.
 *
 * The returned control is a shallow copy of the master control with its own
 * owned tile/slice geometry tables.  Shared resources (thread queue, work tree
 * pool, scaling lists, ...) are shared with the master and must not be freed
 * through this handle.
 */
struct encoder_control_t *kvz_frame_tiles_slot_control_new(
    const struct encoder_control_t *master);

/**
 * \brief Free a slot control created by kvz_frame_tiles_slot_control_new().
 *        Only the slot-owned geometry arrays and the struct itself are freed.
 */
void kvz_frame_tiles_slot_control_free(struct encoder_control_t *slot);

/**
 * \brief Validate the split carried by an input picture at encode entry.
 *
 * This is the check that makes encoder_encode() return 0 before consuming
 * the input when a caller wrote an illegal value directly into the field.
 */
int kvz_frame_tiles_picture_valid(const kvz_picture *pic);

/**
 * \brief Make an independent pixel copy of an input picture.
 *
 * The copy owns its pixels so that modifying or freeing the caller's picture
 * after encoder_encode() returns cannot affect the in-flight frame.
 */
kvz_picture *kvz_frame_tiles_clone_picture(const kvz_picture *src);

/**
 * \brief Bind a picture's layout to a main encoder state.
 *
 * Updates the slot control geometry, tears down the previous per-frame state
 * tree and rebuilds it for the new layout, and attaches a fresh per-frame
 * runtime.  Must be called on the API thread before kvz_encoder_prepare() /
 * kvz_encode_one_frame() for the state's next frame.
 */
int kvz_frame_tiles_bind(struct encoder_state_t *main_state,
                         const kvz_picture *pic);

/**
 * \brief Free the per-frame runtime attached to a main state (if any).
 */
void kvz_frame_tiles_runtime_free(struct encoder_state_t *main_state);

/**
 * \brief Index the jobs of the frame just encoded so the next frame can map
 *        its reference support onto the previous frame's real tasks.
 */
void kvz_frame_tiles_index_jobs(struct encoder_state_t *main_state);

/**
 * \brief Let the bitstream writer know whether parameter sets must be
 *        (re)written for this frame: frame 0 and every frame whose layout key
 *        differs from the previous coding frame.
 */
int kvz_ft_must_write_parameter_sets(const struct encoder_state_t *main_state);

/**
 * \brief Wait for the previous coding frame's async reconstruction to finish
 *        before a frame-tiles MAIN state encodes on the calling thread via
 *        the synchronous single-child path (which creates no cross-frame job
 *        dependencies of its own).  No-op for frame 0, OWF=0 (already
 *        drained) or when the previous output was collected.
 */
void kvz_ft_wait_previous_frame(const struct encoder_state_t *main_state);

/**
 * \brief Add spatial-mapped cross-frame dependencies for a coarse tile job
 *        (wpp disabled, or a single-row tile encoded as one leaf).
 *
 * \param main_state  the CURRENT frame's MAIN state
 * \param child_index index of the tile/slice child job in main_state->children
 * \param job         the newly created current tile completion job
 *                    (threadqueue_job_t *)
 */
void kvz_ft_add_tile_job_deps(struct encoder_state_t *main_state,
                              int child_index, void *job);

/**
 * \brief Add spatial-mapped cross-frame dependencies for one wavefront LCU
 *        job.
 *
 * \param leaf_state the CURRENT WAVEFRONT_ROW (or tile leaf) state
 * \param lcu_elem   const lcu_order_element_t * of the current LCU
 * \param job        the newly created current LCU job (threadqueue_job_t *)
 */
void kvz_ft_add_lcu_job_deps(struct encoder_state_t *leaf_state,
                             const void *lcu_elem, void *job);

/**
 * \brief Stage observation hook for an LCU task entering/leaving execution.
 *        begin != 0 marks the start (worker thread), begin == 0 the end.
 */
void kvz_ft_lcu_stage(int begin, struct encoder_state_t *leaf_state,
                      const void *lcu_elem);

/* ======================================================================
 * Test-only stage observation points.
 *
 * The hooks are always compiled in but inert until an observer is
 * registered.  The dedicated test uses them together with bounded pthread
 * condition-variable handshakes to prove cross-layout overlap and targeted
 * reference waiting without sleeps or wall-clock measurements.
 * ====================================================================== */

typedef enum kvz_ft_event_kind {
  KVZ_FT_EVT_BIND = 1,        /* A layout was bound on the API thread. */
  KVZ_FT_EVT_DEP = 2,         /* Spatial dependency mapping for one task. */
  KVZ_FT_EVT_LCU_BEGIN = 3,  /* An LCU task starts on a worker. */
  KVZ_FT_EVT_LCU_END = 4     /* An LCU task finished. */
} kvz_ft_event_kind;

/** One spatial dependency mapping record (current task -> old region). */
typedef struct kvz_ft_dep_rec {
  int cur_frame;              /*!< Current coding frame number. */
  int cur_task_kind;          /*!< 0: tile job, 1: wavefront LCU job. */
  int cur_tile_id;
  int cur_rs_x;               /*!< Current task rectangle in raster CTU. */
  int cur_rs_y;
  int cur_rs_w;
  int cur_rs_h;
  int prev_frame;             /*!< Previous coding frame number. */
  int prev_rs_x0;             /*!< Union of mapped previous CTU range. */
  int prev_rs_y0;
  int prev_rs_x1;
  int prev_rs_y1;
  int prev_jobs;              /*!< Number of previous jobs depended on. */
} kvz_ft_dep_rec_t;

typedef struct kvz_ft_event_info {
  int kind;
  int frame_num;
  int poc;
  int split_ctu;
  int width_in_lcu;
  int height_in_lcu;

  /* LCU stage events. */
  int tile_id;
  int rs_x;                   /*!< Global raster CTU coordinate. */
  int rs_y;
  int lcu_id;                 /*!< Tile-local LCU id. */

  /* DEP events. */
  const kvz_ft_dep_rec_t *deps;
  int dep_count;
} kvz_ft_event_info_t;

typedef struct kvz_ft_observer {
  void (*on_event)(void *user, const kvz_ft_event_info_t *info);
  void *user;
} kvz_ft_observer_t;

/** Register (or clear with NULL) the global stage observer. */
void kvz_ft_set_observer(const kvz_ft_observer_t *observer);

/** Emit an event to the registered observer (no-op when none is set). */
void kvz_ft_emit(const kvz_ft_event_info_t *info);

#ifdef __cplusplus
}
#endif

#endif /* FRAME_TILES_H_ */
