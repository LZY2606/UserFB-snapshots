#pragma once

#include <gkyl_array.h>
#include <gkyl_range.h>

struct gkyl_hyper_dg;

/**
 * Lean CPU RHS for the 2D serendipity p=2 periodic passive-advection case
 * used by rt_dg_swirl_2x. It mirrors the generic gkyl_hyper_dg_advance cell
 * loop for the all-periodic, zero-flux configuration but invokes the
 * specialized compact 2x ser p2 surface kernels directly, avoiding the
 * equation-wrapper indirection and redundant range/cell-center setup. The
 * volume kernel and CFL-rate accumulation are identical to the generic path,
 * so the timestep and discrete operator are unchanged (the compact surface
 * kernels themselves reproduce the generated upwind kernels to roundoff).
 */
void gkyl_hyper_dg_2xserp2_fused_advance(
  struct gkyl_hyper_dg *up, const struct gkyl_range *update_range,
  const struct gkyl_array *fIn, struct gkyl_array *cflrate,
  struct gkyl_array *rhs);
