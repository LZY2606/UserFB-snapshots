// Copyright (C) 2017 Atsushi Togo
// This file is part of spglib.
// SPDX-License-Identifier: BSD-3-Clause

#include "cell.h"
#include "mathfunc.h"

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

    /* Reusable work array for the fallback sorted-overlap matching. */
    int *match_found;

    /* Spatial hash for neighbor lookup with the unchanged distance predicate.
     * Atom indices stored in the grid refer to pos_sorted/types_sorted. The
     * grid lives in fractional coordinates so periodic wrapping is exact. It
     * is a direct-indexed CSR grid: a bucket is reached by arithmetic on the
     * grid coordinates, there are no collision chains, and atoms in a bucket
     * are stored contiguously for cache locality. */
    double hash_symprec;      /* tolerance the grid was built with */
    double hash_bmin[3];      /* fractional grid origin (aperiodic axes) */
    double hash_inv_edge[3];  /* inverse grid spacing per fractional axis */
    double hash_edge[3];      /* grid spacing per fractional axis */
    double hash_delta[3];     /* largest fractional displacement per axis that
                                 can still be within symprec */
    int hash_n[3];            /* grid cells along each axis */
    int hash_periodic[3];     /* 1 for periodic axes, 0 otherwise */
    int hash_nbuckets;
    int *hash_bucket_start;   /* CSR offsets, length hash_nbuckets + 1 */
    int *hash_bucket_atoms;   /* atom indices, length size */
    int *hash_bucket_count;   /* build scratch, length hash_nbuckets */
    /* 1 when no same-type atom pair lies within 2*symprec, guaranteeing every
     * query has at most one within-symprec match. */
    int hash_uniqueness_certain;

    /* Cache of rot . pos_sorted for the rotation currently being tested, so the
     * matrix product is evaluated once per rotation rather than once per
     * candidate translation. */
    int rot_cached;
    int cached_rot[3][3];
    double (*rotated_base)[3];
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
