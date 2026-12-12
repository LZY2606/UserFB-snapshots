// Copyright (C) 2017 Atsushi Togo
// This file is part of spglib.
// SPDX-License-Identifier: BSD-3-Clause

#include "cell.h"
#include "mathfunc.h"

/* Periodic spatial hash grid used to shortlist overlap candidates. */
/* Built once per OverlapChecker from the (sorted) cell positions. */
typedef struct {
    /* Number of grid cells along each fractional axis. */
    int n[3];
    /* Number of grid cells (n[0] * n[1] * n[2]). */
    int total;
    /* Shift of the grid origin along each axis, in fractional coordinates. */
    /* The half-cell offset keeps lattice-aligned atoms from piling onto */
    /* grid boundaries. */
    double origin[3];
    /* head[g] = first atom index in grid cell g, or -1. */
    int *head;
    /* next[i] = next atom index in the same grid cell as atom i, or -1. */
    int *next;
    /* mark[i] / mark_gen implement per-query "atom already used" flags */
    /* without clearing an array on every check. */
    int *mark;
    int mark_gen;
    /* Cache of rotated positions for the current rotation matrix. All */
    /* overlap checks sharing one OverlapChecker reuse one rotation, so */
    /* the positions are computed once instead of once per check. */
    double (*rotated)[3];
    int cache_valid;
    int cache_rot[3][3];
    /* Fractional neighbourhood radius that is guaranteed to contain */
    /* every atom within Cartesian distance symprec. */
    double radius_frac[3];
} OverlapGrid;

/* Contains pre-allocated memory and precomputed data for check_total_overlap.
 */
typedef struct {
    /* Number of atoms. */
    int size;

    /* Pre-allocated memory for various things. */
    void *argsort_work;
    void *blob;

    /* Temp areas for writing stuff. (points into blob) */
    double (*pos_temp_1)[3];
    double (*pos_temp_2)[3];

    /* Temp area for writing lattice point distances. (points into blob) */
    double *distance_temp; /* for lattice point distances */
    int *perm_temp;        /* for permutations during sort */

    /* Sorted data of original cell. (points into blob)*/
    double (*lattice)[3];
    double (*pos_sorted)[3];
    int *types_sorted;

    /* Using array reference to avoid redundant loop */
    int *periodic_axes;

    /* Periodic hash grid over pos_sorted; grid_enabled == 0 means the */
    /* geometry is not grid-friendly and callers must use the sorted path. */
    OverlapGrid grid;
    int grid_enabled;
} OverlapChecker;

OverlapChecker *ovl_overlap_checker_init(Cell const *cell);

int ovl_check_total_overlap(OverlapChecker *checker, double const test_trans[3],
                            int const rot[3][3], double const symprec,
                            int const is_identity);

int ovl_check_layer_total_overlap(OverlapChecker *checker,
                                  double const test_trans[3],
                                  int const rot[3][3], double const symprec,
                                  int const is_identity);

void ovl_overlap_checker_free(OverlapChecker *checker);
