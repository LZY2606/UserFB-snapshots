// Passive-scalar DG advection in 2D on a periodic unit square.
//
// Flows (-f):
//   swirl : LeVeque deformation flow, psi = sin^2(pi x) sin^2(pi y) cos(pi t/T) / pi.
//           The scalar returns to its initial state at t = T.
//   shear : u = (U sin(2 pi y), 0), exact solution f0(x - u(y) t, y).
//   diag  : u = (1, 1), returns to initial state at t = 1.
//
// Prints mass drift, L2 error against the exact solution, step count and
// CPU time spent in the DG right-hand side.

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

#include <gkyl_alloc.h>
#include <gkyl_array.h>
#include <gkyl_array_ops.h>
#include <gkyl_basis.h>
#include <gkyl_dg_advection.h>
#include <gkyl_hyper_dg.h>
#include <gkyl_proj_on_basis.h>
#include <gkyl_range.h>
#include <gkyl_rect_decomp.h>
#include <gkyl_rect_grid.h>

struct app_ctx {
  int flow; // 0 swirl, 1 shear, 2 diag
  double tend;
  double x0, y0, sig;
  double shear_amp;
};

static double
cpu_seconds(void)
{
  struct rusage ru;
  getrusage(RUSAGE_SELF, &ru);
  return ru.ru_utime.tv_sec + 1e-6 * ru.ru_utime.tv_usec + ru.ru_stime.tv_sec +
         1e-6 * ru.ru_stime.tv_usec;
}

static double
wrap01(double x)
{
  return x - floor(x);
}

static double
bump(const struct app_ctx *app, double x, double y)
{
  // periodic Gaussian bump (sum of nearest images)
  double s = 0.0;
  for (int i = -1; i <= 1; ++i) {
    for (int j = -1; j <= 1; ++j) {
      double dx = x - app->x0 - i, dy = y - app->y0 - j;
      s += exp(-(dx * dx + dy * dy) / (2.0 * app->sig * app->sig));
    }
  }
  return s;
}

static void
eval_init(double t, const double *xn, double *fout, void *ctx)
{
  struct app_ctx *app = ctx;
  fout[0] = bump(app, xn[0], xn[1]);
}

static void
eval_exact(double t, const double *xn, double *fout, void *ctx)
{
  struct app_ctx *app = ctx;
  double x = xn[0], y = xn[1];
  if (app->flow == 1) {
    double u = app->shear_amp * sin(2.0 * M_PI * y);
    x = wrap01(x - u * app->tend);
  }
  fout[0] = bump(app, x, y);
}

static void
eval_vel(double t, const double *xn, double *fout, void *ctx)
{
  struct app_ctx *app = ctx;
  double x = xn[0], y = xn[1];
  if (app->flow == 0) {
    double sx = sin(M_PI * x), sy = sin(M_PI * y);
    fout[0] = sx * sx * sin(2.0 * M_PI * y);
    fout[1] = -sin(2.0 * M_PI * x) * sy * sy;
  } else if (app->flow == 1) {
    fout[0] = app->shear_amp * sin(2.0 * M_PI * y);
    fout[1] = 0.0;
  } else {
    fout[0] = 1.0;
    fout[1] = 1.0;
  }
}

static double
vel_scale(const struct app_ctx *app, double t)
{
  return app->flow == 0 ? cos(M_PI * t / app->tend) : 1.0;
}

// Copy skin cells into the opposite ghost layer in both directions.
static void
sync_periodic(struct gkyl_array *f, const struct gkyl_range *ext, const struct gkyl_range *loc)
{
  int nc = f->ncomp;
  for (int d = 0; d < 2; ++d) {
    int lo = loc->lower[d], up = loc->upper[d];
    struct gkyl_range_iter it;
    gkyl_range_iter_init(&it, ext);
    while (gkyl_range_iter_next(&it)) {
      int idx[2] = {it.idx[0], it.idx[1]};
      int src[2] = {idx[0], idx[1]};
      if (idx[d] == lo - 1) {
        src[d] = up;
      } else if (idx[d] == up + 1) {
        src[d] = lo;
      } else {
        continue;
      }
      // the other direction must already be interior or a ghost filled earlier
      double *out = gkyl_array_fetch(f, gkyl_range_idx(ext, idx));
      const double *in = gkyl_array_cfetch(f, gkyl_range_idx(ext, src));
      memcpy(out, in, sizeof(double) * nc);
    }
  }
}

struct solver {
  struct gkyl_rect_grid grid;
  struct gkyl_range ext, loc;
  struct gkyl_basis basis;
  struct gkyl_array *u0, *u, *cflrate;
  struct gkyl_dg_eqn *eqn;
  gkyl_hyper_dg *slvr;
  double rhs_cpu;
  long rhs_calls;
};

static double
rhs_eval(struct solver *s, const struct app_ctx *app, double t, struct gkyl_array *f,
  struct gkyl_array *rhs)
{
  gkyl_array_set(s->u, vel_scale(app, t), s->u0);
  sync_periodic(s->u, &s->ext, &s->loc);
  sync_periodic(f, &s->ext, &s->loc);
  gkyl_array_clear(rhs, 0.0);
  gkyl_array_clear(s->cflrate, 0.0);
  double t0 = cpu_seconds();
  gkyl_hyper_dg_advance(s->slvr, &s->loc, f, s->cflrate, rhs);
  s->rhs_cpu += cpu_seconds() - t0;

  double maxr = 0.0;
  struct gkyl_range_iter it;
  gkyl_range_iter_init(&it, &s->loc);
  while (gkyl_range_iter_next(&it)) {
    const double *c = gkyl_array_cfetch(s->cflrate, gkyl_range_idx(&s->loc, it.idx));
    if (c[0] > maxr) {
      maxr = c[0];
    }
  }
  s->rhs_calls += 1;
  return maxr;
}

static void
integrals(const struct solver *s, const struct gkyl_array *f, const struct gkyl_array *g,
  double *mass, double *l2err, double *fmax_abs)
{
  int nb = s->basis.num_basis;
  double vol = s->grid.dx[0] * s->grid.dx[1];
  double m = 0.0, e = 0.0, fm = 0.0;
  struct gkyl_range_iter it;
  gkyl_range_iter_init(&it, &s->loc);
  while (gkyl_range_iter_next(&it)) {
    long li = gkyl_range_idx(&s->loc, it.idx);
    const double *fc = gkyl_array_cfetch(f, li);
    m += fc[0] * vol / 2.0;
    if (fabs(fc[0] / 2.0) > fm) {
      fm = fabs(fc[0] / 2.0);
    }
    if (g) {
      const double *gc = gkyl_array_cfetch(g, li);
      for (int k = 0; k < nb; ++k) {
        e += (fc[k] - gc[k]) * (fc[k] - gc[k]) * vol / 4.0;
      }
    }
  }
  *mass = m;
  *l2err = sqrt(e);
  *fmax_abs = fm;
}

static void
usage(const char *prog)
{
  fprintf(stderr,
    "usage: %s [-f swirl|shear|diag] [-n cells] [-p poly_order] [-t tend] [-c cfl_frac]\n"
    "          [-s sigma] [-a shear_amp] [-x x0] [-y y0]\n",
    prog);
}

int
main(int argc, char **argv)
{
  struct app_ctx app = {.flow = 0, .tend = 1.0, .x0 = 0.5, .y0 = 0.75, .sig = 0.08, .shear_amp = 1.0};
  int nc = 32, poly_order = 2;
  double cfl_frac = 0.4;
  int c;
  while ((c = getopt(argc, argv, "f:n:p:t:c:s:a:x:y:h")) != -1) {
    switch (c) {
      case 'f':
        app.flow = strcmp(optarg, "swirl") == 0 ? 0 : strcmp(optarg, "shear") == 0 ? 1 : strcmp(optarg, "diag") == 0 ? 2 : -1;
        if (app.flow < 0) {
          usage(argv[0]);
          return 2;
        }
        break;
      case 'n': nc = atoi(optarg); break;
      case 'p': poly_order = atoi(optarg); break;
      case 't': app.tend = atof(optarg); break;
      case 'c': cfl_frac = atof(optarg); break;
      case 's': app.sig = atof(optarg); break;
      case 'a': app.shear_amp = atof(optarg); break;
      case 'x': app.x0 = atof(optarg); break;
      case 'y': app.y0 = atof(optarg); break;
      default: usage(argv[0]); return 2;
    }
  }

  struct solver s = {0};
  double lower[] = {0.0, 0.0}, upper[] = {1.0, 1.0};
  int cells[] = {nc, nc};
  int ghost[] = {1, 1};
  gkyl_rect_grid_init(&s.grid, 2, lower, upper, cells);
  gkyl_create_grid_ranges(&s.grid, ghost, &s.ext, &s.loc);
  gkyl_cart_modal_serendip(&s.basis, 2, poly_order);
  int nb = s.basis.num_basis;

  struct gkyl_array *f = gkyl_array_new(GKYL_DOUBLE, nb, s.ext.volume);
  struct gkyl_array *f1 = gkyl_array_new(GKYL_DOUBLE, nb, s.ext.volume);
  struct gkyl_array *f2 = gkyl_array_new(GKYL_DOUBLE, nb, s.ext.volume);
  struct gkyl_array *rhs = gkyl_array_new(GKYL_DOUBLE, nb, s.ext.volume);
  struct gkyl_array *fex = gkyl_array_new(GKYL_DOUBLE, nb, s.ext.volume);
  s.u0 = gkyl_array_new(GKYL_DOUBLE, 2 * nb, s.ext.volume);
  s.u = gkyl_array_new(GKYL_DOUBLE, 2 * nb, s.ext.volume);
  s.cflrate = gkyl_array_new(GKYL_DOUBLE, 1, s.ext.volume);

  gkyl_proj_on_basis *proj_f = gkyl_proj_on_basis_new(&s.grid, &s.basis, poly_order + 2, 1, eval_init, &app);
  gkyl_proj_on_basis *proj_ex = gkyl_proj_on_basis_new(&s.grid, &s.basis, poly_order + 2, 1, eval_exact, &app);
  gkyl_proj_on_basis *proj_u = gkyl_proj_on_basis_new(&s.grid, &s.basis, poly_order + 2, 2, eval_vel, &app);
  gkyl_proj_on_basis_advance(proj_f, 0.0, &s.loc, f);
  gkyl_proj_on_basis_advance(proj_ex, app.tend, &s.loc, fex);
  gkyl_proj_on_basis_advance(proj_u, 0.0, &s.loc, s.u0);

  s.eqn = gkyl_dg_advection_new(&s.basis, &s.ext, false);
  gkyl_advection_set_auxfields(s.eqn, (struct gkyl_dg_advection_auxfields){.u_i = s.u});
  int up_dirs[] = {0, 1};
  int zero_flux[2 * GKYL_MAX_DIM] = {0};
  s.slvr = gkyl_hyper_dg_new(&s.grid, &s.basis, s.eqn, 2, up_dirs, zero_flux, 1, false);

  double mass0, err, fm;
  integrals(&s, f, NULL, &mass0, &err, &fm);

  double t = 0.0;
  long steps = 0;
  int blown = 0;
  double rmax = 0.0;
  while (t < app.tend * (1.0 - 1e-14)) {
    double r = rhs_eval(&s, &app, t, f, rhs);
    // the swirl speed passes through zero at t = T/2: never let the step grow
    // beyond what the largest rate seen so far allows
    if (r > rmax) {
      rmax = r;
    }
    double dt = rmax > 0.0 ? cfl_frac / rmax : app.tend;
    if (t + dt > app.tend) {
      dt = app.tend - t;
    }
    // SSP-RK3
    gkyl_array_set(f1, 1.0, f);
    gkyl_array_accumulate(f1, dt, rhs);
    rhs_eval(&s, &app, t + dt, f1, rhs);
    gkyl_array_set(f2, 0.75, f);
    gkyl_array_accumulate(f2, 0.25, f1);
    gkyl_array_accumulate(f2, 0.25 * dt, rhs);
    rhs_eval(&s, &app, t + 0.5 * dt, f2, rhs);
    gkyl_array_set(f1, 1.0 / 3.0, f);
    gkyl_array_accumulate(f1, 2.0 / 3.0, f2);
    gkyl_array_accumulate(f1, 2.0 / 3.0 * dt, rhs);
    gkyl_array_copy(f, f1);
    t += dt;
    steps += 1;
    double m, e, fmx;
    integrals(&s, f, NULL, &m, &e, &fmx);
    if (!isfinite(m) || fmx > 1e3) {
      blown = 1;
      break;
    }
  }

  double mass1;
  integrals(&s, f, fex, &mass1, &err, &fm);
  double ex_mass, ex_err, ex_fm;
  integrals(&s, fex, NULL, &ex_mass, &ex_err, &ex_fm);

  printf("flow=%s cells=%d p=%d tend=%g cfl=%g\n",
    app.flow == 0 ? "swirl" : app.flow == 1 ? "shear" : "diag", nc, poly_order, app.tend, cfl_frac);
  printf("steps=%ld rhs_calls=%ld status=%s\n", steps, s.rhs_calls, blown ? "BLOWUP" : "ok");
  printf("mass_rel_drift=%.6e\n", fabs(mass1 - mass0) / fabs(mass0));
  printf("l2_error=%.6e\n", err);
  printf("max_cell_avg=%.6e exact_max_cell_avg=%.6e\n", fm, ex_fm);
  printf("dg_update_cpu_s=%.6f\n", s.rhs_cpu);

  gkyl_proj_on_basis_release(proj_f);
  gkyl_proj_on_basis_release(proj_ex);
  gkyl_proj_on_basis_release(proj_u);
  gkyl_hyper_dg_release(s.slvr);
  gkyl_dg_eqn_release(s.eqn);
  gkyl_array_release(f);
  gkyl_array_release(f1);
  gkyl_array_release(f2);
  gkyl_array_release(rhs);
  gkyl_array_release(fex);
  gkyl_array_release(s.u0);
  gkyl_array_release(s.u);
  gkyl_array_release(s.cflrate);
  return blown ? 3 : 0;
}
