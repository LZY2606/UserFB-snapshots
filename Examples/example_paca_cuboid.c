#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "basic.h"
#include "hmatrix.h"
#include "laplacebem3d.h"
#include "macrosurface3d.h"
#include "matrixnorms.h"

/****************************************************
 * Assembles the Laplace single or double layer potential on a
 * cuboid (or sphere) as an H-matrix with partial ACA and compares
 * it with the dense Galerkin matrix.
 *
 * usage: example_paca_cuboid <geometry> <refinement> <slp|dlp> <eps>
 *   geometry: sphere | cube | lx,ly,lz (edge lengths of a cuboid)
 ****************************************************/

static size_t entries_far;
static void (*nearfield_far_orig) (const uint *, const uint *, pcbem3d,
				   bool, pamatrix);

static void
counted_nearfield_far(const uint * ridx, const uint * cidx, pcbem3d bem,
		      bool ntrans, pamatrix N)
{
  entries_far += (size_t) N->rows * N->cols;
  nearfield_far_orig(ridx, cidx, bem, ntrans, N);
}

static size_t
lowrank_storage(pchmatrix H)
{
  size_t    s = 0;
  uint      i, j;

  if (H->son) {
    for (j = 0; j < H->csons; j++)
      for (i = 0; i < H->rsons; i++)
	s += lowrank_storage(H->son[i + j * H->rsons]);
  }
  else if (H->r) {
    s = (size_t) H->r->k * (H->r->A.rows + H->r->B.rows);
  }
  return s;
}

int
main(int argc, char **argv)
{
  pmacrosurface3d mg;
  psurface3d gr;
  pbem3d    bem;
  pcluster  root;
  pblock    broot;
  phmatrix  H;
  pamatrix  G;
  pstopwatch sw;
  const char *geo;
  double    lx, ly, lz;
  uint      split, n;
  bool      dlp;
  real      eps, eta, err, t;

  init_h2lib(&argc, &argv);

  geo = (argc > 1 ? argv[1] : "cube");
  split = (argc > 2 ? (uint) atoi(argv[2]) : 16);
  dlp = (argc > 3 ? strcmp(argv[3], "slp") != 0 : true);
  eps = (argc > 4 ? atof(argv[4]) : 1.0e-4);
  eta = 1.4;

  if (strcmp(geo, "sphere") == 0)
    mg = new_sphere_macrosurface3d();
  else if (strcmp(geo, "cube") == 0)
    mg = new_cube_macrosurface3d();
  else if (sscanf(geo, "%lf,%lf,%lf", &lx, &ly, &lz) == 3)
    mg = new_cuboid_macrosurface3d(-0.5 * lx, 0.5 * lx, -0.5 * ly, 0.5 * ly,
				   -0.5 * lz, 0.5 * lz);
  else {
    fprintf(stderr, "unknown geometry \"%s\"\n", geo);
    return 1;
  }

  gr = build_from_macrosurface3d_surface3d(mg, split);
  n = gr->triangles;
  bem = (dlp ?
	 new_dlp_laplace_bem3d(gr, 2, 4, BASIS_CONSTANT_BEM3D,
			       BASIS_CONSTANT_BEM3D, 0.5) :
	 new_slp_laplace_bem3d(gr, 2, 4, BASIS_CONSTANT_BEM3D,
			       BASIS_CONSTANT_BEM3D));

  root = build_bem3d_cluster(bem, 32, BASIS_CONSTANT_BEM3D);
  broot = build_nonstrict_block(root, root, &eta, admissible_2_cluster);
  setup_hmatrix_aprx_paca_bem3d(bem, root, root, broot, eps);

  nearfield_far_orig = bem->nearfield_far;
  bem->nearfield_far = counted_nearfield_far;

  sw = new_stopwatch();
  H = build_from_block_hmatrix(broot, 0);
  start_stopwatch(sw);
  assemble_bem3d_hmatrix(bem, broot, H);
  t = stop_stopwatch(sw);

  bem->nearfield_far = nearfield_far_orig;
  G = new_amatrix(n, n);
  assemble_bem3d_amatrix(bem, G);
  err = norm2diff_amatrix_hmatrix(H, G) / norm2_amatrix(G);

  printf("%-10s %s n=%-5u eps=%.0e  rel.err=%.2e  far-field entries=%zu"
	 "  low-rank storage=%zu  assembly %.2f s\n",
	 geo, dlp ? "dlp" : "slp", n, eps, err, entries_far,
	 lowrank_storage(H), t);

  del_amatrix(G);
  del_hmatrix(H);
  del_block(broot);
  del_cluster(root);
  del_bem3d(bem);
  del_surface3d(gr);
  del_macrosurface3d(mg);
  del_stopwatch(sw);

  uninit_h2lib();
  return 0;
}
