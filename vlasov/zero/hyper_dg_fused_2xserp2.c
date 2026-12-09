// Lean fast RHS for the 2D serendipity p=2 periodic passive-advection slice
// (rt_dg_swirl_2x). It mirrors the generic gkyl_hyper_dg_advance cell loop for
// the all-periodic, zero-flux case but calls the specialized compact surface
// kernels directly (no per-cell equation-wrapper indirection or redundant
// range re-indexing / cell-center work). The volume term and CFL rate are
// handled exactly as in the generic advance, so the timestep and the discrete
// operator are unchanged.

#include <math.h>

#include <gkyl_util.h>
#include <gkyl_array.h>
#include <gkyl_range.h>
#include <gkyl_rect_grid.h>
#include <gkyl_hyper_dg_priv.h>
#include <gkyl_dg_advection.h>
#include <gkyl_dg_advection_priv.h>
#include <gkyl_hyper_dg_fused.h>
#include <gkyl_advection_kernels.h>

void
gkyl_hyper_dg_2xserp2_fused_advance(
  struct gkyl_hyper_dg *up, const struct gkyl_range *update_range,
  const struct gkyl_array *fIn, struct gkyl_array *cflrate,
  struct gkyl_array *rhs)
{
  struct dg_advection *adv = container_of(up->equation, struct dg_advection, eqn);
  const struct gkyl_array *u = adv->auxfields.u_i;

  int idxc[GKYL_MAX_DIM];
  double xcc[GKYL_MAX_DIM];

  struct gkyl_range_iter iter;
  gkyl_range_iter_init(&iter, update_range);
  while (gkyl_range_iter_next(&iter)) {
    gkyl_copy_int_arr(up->ndim, iter.idx, idxc);
    gkyl_rect_grid_cell_center(&up->grid, idxc, xcc);
    long linc = gkyl_range_idx(update_range, idxc);

    // Volume term (unchanged kernel and CFL contribution).
    double cflr = up->equation->vol_term(
      up->equation, xcc, up->grid.dx, idxc, gkyl_array_cfetch(fIn, linc),
      gkyl_array_fetch(rhs, linc));
    double *cflrate_d = gkyl_array_fetch(cflrate, linc);
    cflrate_d[0] += cflr;

    const double *fc = gkyl_array_cfetch(fIn, linc);
    double *rc = gkyl_array_fetch(rhs, linc);
    const double *uc = gkyl_array_cfetch(u, linc);

    // x direction: left/center/right cells (indices include the periodic
    // ghost layer synced by the regression driver).
    int idxL[2] = {idxc[0] - 1, idxc[1]};
    int idxR[2] = {idxc[0] + 1, idxc[1]};
    long lL = gkyl_range_idx(update_range, idxL);
    long lR = gkyl_range_idx(update_range, idxR);
    advection_surfx_2x_ser_p2(NULL, up->grid.dx,
      gkyl_array_cfetch(u, lL), uc, gkyl_array_cfetch(u, lR),
      gkyl_array_cfetch(fIn, lL), fc, gkyl_array_cfetch(fIn, lR), rc);

    // y direction.
    int idxD[2] = {idxc[0], idxc[1] - 1};
    int idxU[2] = {idxc[0], idxc[1] + 1};
    long lD = gkyl_range_idx(update_range, idxD);
    long lU = gkyl_range_idx(update_range, idxU);
    advection_surfy_2x_ser_p2(NULL, up->grid.dx,
      gkyl_array_cfetch(u, lD), uc, gkyl_array_cfetch(u, lU),
      gkyl_array_cfetch(fIn, lD), fc, gkyl_array_cfetch(fIn, lU), rc);
  }
}
