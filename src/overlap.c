// Copyright (C) 2017 Atsushi Togo
// This file is part of spglib.
// SPDX-License-Identifier: BSD-3-Clause

#include "overlap.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "debug.h"
#include "mathfunc.h"

/* 'a++' generalized to an arbitrary increment. */
/* Performs 'a += b' and returns the old value of a. */
#ifndef SPG_POST_INCREMENT
    #define SPG_POST_INCREMENT(a, b) ((a) += (b), (a) - (b))
#endif

/* deal with inline */
#if defined(_MSC_VER)
    #define OVL_INLINE __forceinline
#elif defined(__clang__)
    #define OVL_INLINE __inline__ __attribute__((__always_inline__))
#elif defined(__GNUC__) &&                                   \
    (defined(__GNUC_STDC_INLINE__) ||                        \
     (defined(__STDC__) && (__STDC_VERSION__ >= 199901L)) || \
     (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 2)))
    #define OVL_INLINE __inline__ __attribute__((__always_inline__))
#else
    #define OVL_INLINE /* empty */
#endif

/* Number of atoms probed by the cheap pre-filter in check_possible_overlap.
 * A few evenly spaced probes reject most bad operators at negligible cost
 * while never rejecting an operator the full check would accept. */
#define PRECHECK_ATOMS 3

/* Upper bound on grid cells along one axis. */
#define GRID_MAX_CELLS 32

/* Note: data_out and data_in MUST NOT ALIAS. */
static void permute(void *data_out, void const *data_in, int const *perm,
                    int value_size, int n);

static void permute_int(int *data_out, int const *data_in, int const *perm,
                        int const n);

static void permute_double_3(double (*data_out)[3], double const (*data_in)[3],
                             int const *perm, int const n);

static int ValueWithIndex_comparator(void const *pa, void const *pb);

static void *perm_argsort_work_malloc(int n);

static void perm_argsort_work_free(void *work);

static int perm_argsort(int *perm, int const *types, double const *values,
                        void *provided_work, int const n);

static int check_possible_overlap(OverlapChecker *checker,
                                  double const test_trans[3],
                                  int const rot[3][3], double const symprec);

static int argsort_by_lattice_point_distance(
    int *perm, double const lattice[3][3], double const (*positions)[3],
    int const *types, double *distance_temp, void *argsort_work,
    int const size);

static OverlapChecker *overlap_checker_alloc(int size);

static int check_total_overlap_for_sorted(
    double const lattice[3][3], double const (*pos_original)[3],
    double const (*pos_rotated)[3], int const types_original[],
    int const types_rotated[], int const num_pos, double const symprec);
/* ovl_check_total_overlap ,check_total_overlap_for_sorted, layer_has_overlap */
/* and layer_has_overlap_with_same_type are copied to get rid of some if
 * statement */
/* I have not tested if it is better in efficiency. */
static int check_layer_total_overlap_for_sorted(
    double const lattice[3][3], double const (*pos_original)[3],
    double const (*pos_rotated)[3], int const types_original[],
    int const types_rotated[], int const num_pos, int const periodic_axes[3],
    double const symprec);

/* Spatial grid over the sorted atoms. It only narrows down candidate atoms;
 * every overlap decision is still made by the unchanged distance predicates,
 * so tolerance semantics and floating point results are identical to the
 * brute-force / sorted paths. */
static int ensure_spatial_grid(OverlapChecker *checker, double const symprec);
static void free_spatial_grid(OverlapChecker *checker);
static int grid_has_no_close_same_type_pairs(OverlapChecker *checker,
                                             double const symprec);
static void ensure_rotated_base(OverlapChecker *checker,
                                int const rot[3][3], int const is_identity);
static void rotated_position(OverlapChecker *checker, int const i,
                             double const test_trans[3], double out[3]);
static int grid_has_overlap(OverlapChecker *checker, double const frac[3],
                            int const target_type, double const symprec);
static int grid_layer_has_overlap(OverlapChecker *checker, double const frac[3],
                                  int const target_type,
                                  double const symprec);
/* Greedy matching through the grid.
 * Returns 1 if every rotated position has a matching atom and the matching is
 * unambiguous, 0 if the operator is definitely not a symmetry, and -1 if an
 * ambiguous situation was hit so the sorted fallback must be run. */
static int check_total_overlap_grid(OverlapChecker *checker,
                                    double const test_trans[3],
                                    int const rot[3][3], double const symprec,
                                    int const is_identity);
static int check_layer_total_overlap_grid(OverlapChecker *checker,
                                          double const test_trans[3],
                                          int const rot[3][3],
                                          double const symprec,
                                          int const is_identity);

/* Note that some compilers apparently don't like it
 * when you have a separate prototype with a function
 * marked inline, so no prototypes here.
 *
 * As an aside, yes, significant performance is lost
 * for large structures if these functions aren't inlined. */

static OVL_INLINE double cartesian_norm(double const lat[3][3],
                                        double const v[3]) {
    double temp[3];
    temp[0] = lat[0][0] * v[0] + lat[0][1] * v[1] + lat[0][2] * v[2];
    temp[1] = lat[1][0] * v[0] + lat[1][1] * v[1] + lat[1][2] * v[2];
    temp[2] = lat[2][0] * v[0] + lat[2][1] * v[1] + lat[2][2] * v[2];

    return sqrt(temp[0] * temp[0] + temp[1] * temp[1] + temp[2] * temp[2]);
}

/* Squared Cartesian length of a fractional vector. */
static OVL_INLINE double cartesian_norm_sq(double const lat[3][3],
                                           double const v[3]) {
    double temp[3];
    temp[0] = lat[0][0] * v[0] + lat[0][1] * v[1] + lat[0][2] * v[2];
    temp[1] = lat[1][0] * v[0] + lat[1][1] * v[1] + lat[1][2] * v[2];
    temp[2] = lat[2][0] * v[0] + lat[2][1] * v[1] + lat[2][2] * v[2];

    return temp[0] * temp[0] + temp[1] * temp[1] + temp[2] * temp[2];
}

static OVL_INLINE int Nint(double const a) {
    if (a < 0.0)
        return (int)(a - 0.5);
    else
        return (int)(a + 0.5);
}

static OVL_INLINE int has_overlap(double const a[3], double const b[3],
                                  double const lattice[3][3],
                                  double const symprec) {
    double v_diff[3];
    v_diff[0] = a[0] - b[0];
    v_diff[2] = a[2] - b[2];
    v_diff[1] = a[1] - b[1];

    v_diff[0] -= Nint(v_diff[0]);
    v_diff[1] -= Nint(v_diff[1]);
    v_diff[2] -= Nint(v_diff[2]);

    if (cartesian_norm(lattice, v_diff) <= symprec) {
        return 1;
    } else {
        return 0;
    }
}

static OVL_INLINE int has_overlap_with_same_type(
    double const a[3], double const b[3], int const type_a, int const type_b,
    double const lattice[3][3], double const symprec) {
    if (type_a == type_b) {
        return has_overlap(a, b, lattice, symprec);
    } else {
        return 0;
    }
}

/* Squared-distance variant. For non-negative s and t, sqrt(s) <= t is exactly
 * equivalent to s <= t*t, so the boolean decisions are bit-for-bit identical
 * while avoiding a sqrt in the hot grid loops. */
static OVL_INLINE int has_overlap_sq(double const a[3], double const b[3],
                                     double const lattice[3][3],
                                     double const symprec_sq) {
    double v_diff[3];
    v_diff[0] = a[0] - b[0];
    v_diff[1] = a[1] - b[1];
    v_diff[2] = a[2] - b[2];

    v_diff[0] -= Nint(v_diff[0]);
    v_diff[1] -= Nint(v_diff[1]);
    v_diff[2] -= Nint(v_diff[2]);

    return cartesian_norm_sq(lattice, v_diff) <= symprec_sq;
}

/* Modified from has_overlap */
static OVL_INLINE int layer_has_overlap(double const a[3], double const b[3],
                                        double const lattice[3][3],
                                        int const periodic_axes[2],
                                        double const symprec) {
    double v_diff[3];
    v_diff[0] = a[0] - b[0];
    v_diff[1] = a[1] - b[1];
    v_diff[2] = a[2] - b[2];

    v_diff[periodic_axes[0]] -= Nint(v_diff[periodic_axes[0]]);
    v_diff[periodic_axes[1]] -= Nint(v_diff[periodic_axes[1]]);

    if (cartesian_norm(lattice, v_diff) <= symprec) {
        return 1;
    } else {
        return 0;
    }
}

static OVL_INLINE int layer_has_overlap_with_same_type(
    double const a[3], double const b[3], int const type_a, int const type_b,
    double const lattice[3][3], int const periodic_axes[2],
    double const symprec) {
    if (type_a == type_b) {
        return layer_has_overlap(a, b, lattice, periodic_axes, symprec);
    } else {
        return 0;
    }
}

static OVL_INLINE int layer_has_overlap_sq(
    double const a[3], double const b[3], double const lattice[3][3],
    int const periodic_axes[2], double const symprec_sq) {
    double v_diff[3];
    v_diff[0] = a[0] - b[0];
    v_diff[1] = a[1] - b[1];
    v_diff[2] = a[2] - b[2];

    v_diff[periodic_axes[0]] -= Nint(v_diff[periodic_axes[0]]);
    v_diff[periodic_axes[1]] -= Nint(v_diff[periodic_axes[1]]);

    return cartesian_norm_sq(lattice, v_diff) <= symprec_sq;
}

/* ------------------------------------- */
/*          arg-sorting                  */

/* Helper type used to get sorted indices of values. */
typedef struct {
    double value;
    int type;
    int index;
} ValueWithIndex;

void ovl_overlap_checker_free(OverlapChecker *checker) {
    if (checker != NULL) {
        free_spatial_grid(checker);
        if (checker->argsort_work != NULL) {
            free(checker->argsort_work);
            checker->argsort_work = NULL;
        }
        if (checker->blob != NULL) {
            free(checker->blob);
            checker->blob = NULL;
        }
        free(checker);
    }
}

OverlapChecker *ovl_overlap_checker_init(Cell const *cell) {
    int i, lattice_rank;
    OverlapChecker *checker;
    checker = NULL;

    /* Allocate */
    if ((checker = overlap_checker_alloc(cell->size)) == NULL) {
        return NULL;
    }

    mat_copy_matrix_d3(checker->lattice, cell->lattice);

    /* Get the permutation that sorts the original cell. */
    if (!argsort_by_lattice_point_distance(
            checker->perm_temp, cell->lattice, cell->position, cell->types,
            checker->distance_temp, checker->argsort_work, checker->size)) {
        ovl_overlap_checker_free(checker);
        return NULL;
    }

    /* Use the perm to sort the cell. */
    /* The sorted cell is saved for as long as the OverlapChecker lives. */
    permute_double_3(checker->pos_sorted, cell->position, checker->perm_temp,
                     cell->size);

    permute_int(checker->types_sorted, cell->types, checker->perm_temp,
                cell->size);

    lattice_rank = 0;
    for (i = 0; i < 3; i++) {
        if (i != cell->aperiodic_axis) {
            checker->periodic_axes[lattice_rank] = i;
            lattice_rank++;
        }
    }

    /* Mark the periodic axes for the grid. Layer cells have one aperiodic
     * axis; space-group cells are periodic along all three. */
    checker->hash_periodic[0] = 1;
    checker->hash_periodic[1] = 1;
    checker->hash_periodic[2] = 1;
    if (cell->aperiodic_axis != -1) {
        checker->hash_periodic[cell->aperiodic_axis] = 0;
    }

    /* The grid is built lazily on the first check, which is when the
     * applicable symprec is known. */
    checker->hash_symprec = -1.0;
    checker->hash_nbuckets = 0;
    checker->hash_bucket_start = NULL;
    checker->hash_bucket_atoms = NULL;
    checker->hash_bucket_count = NULL;
    checker->hash_uniqueness_certain = 0;

    return checker;
}

/* Uses a OverlapChecker to efficiently--but thoroughly--confirm that a given
 * symmetry operator */
/* is a symmetry of the cell. If you need to test many symmetry operators on the
 * same cell, */
/* you can create one OverlapChecker from the Cell and call this function many
 * times. */
/* -1: Error.  0:  Not a symmetry.   1. Is a symmetry. */
int ovl_check_total_overlap(OverlapChecker *checker, double const test_trans[3],
                            int const rot[3][3], double const symprec,
                            int const is_identity) {
    int i, k, check, grid_check;

    if (!ensure_spatial_grid(checker, symprec)) {
        return -1;
    }
    ensure_rotated_base(checker, rot, is_identity);

    /* Check a few atoms by brute force before continuing. */
    /* For bad translations, this can be much cheaper than sorting. */
    if (!check_possible_overlap(checker, test_trans, rot, symprec)) {
        return 0;
    }

    /* Fast path: match the rotated positions through the grid. The distance
     * predicate is unchanged, so an unambiguous result is exact. */
    grid_check = check_total_overlap_grid(checker, test_trans, rot, symprec,
                                          is_identity);
    if (grid_check == 1) {
        return 1;
    }
    if (grid_check == 0) {
        return 0;
    }

    /* Ambiguous neighborhood: fall back to the original sorted matching, whose
     * greedy resolution can differ from the grid's. */

    /* Write rotated positions to 'pos_temp_1' */
    for (i = 0; i < checker->size; i++) {
        if (is_identity) {
            for (k = 0; k < 3; k++) {
                checker->pos_temp_1[i][k] = checker->pos_sorted[i][k];
            }
        } else {
            mat_multiply_matrix_vector_id3(checker->pos_temp_1[i], rot,
                                           checker->pos_sorted[i]);
        }

        for (k = 0; k < 3; k++) {
            checker->pos_temp_1[i][k] += test_trans[k];
        }
    }

    /* Get permutation that sorts these positions. */
    if (!argsort_by_lattice_point_distance(
            checker->perm_temp, checker->lattice, checker->pos_temp_1,
            checker->types_sorted, checker->distance_temp,
            checker->argsort_work, checker->size)) {
        return -1;
    }

    /* Use the permutation to sort them. Write to 'pos_temp_2'. */
    permute_double_3(checker->pos_temp_2, checker->pos_temp_1,
                     checker->perm_temp, checker->size);

    /* Do optimized check for overlap between sorted coordinates. */
    check = check_total_overlap_for_sorted(
        checker->lattice, checker->pos_sorted, /* pos_original */
        checker->pos_temp_2,                   /* pos_rotated */
        checker->types_sorted,                 /* types_original */
        checker->types_sorted,                 /* types_original */
        checker->size, symprec);
    if (check == -1) {
        /* Error! */
        return -1;
    }

    return check;
}

/* Uses a OverlapChecker to efficiently--but thoroughly--confirm that a given
 * symmetry operator */
/* is a symmetry of the cell. If you need to test many symmetry operators on the
 * same cell, */
/* you can create one OverlapChecker from the Cell and call this function many
 * times. */
/* -1: Error.  0:  Not a symmetry.   1. Is a symmetry. */
int ovl_check_layer_total_overlap(OverlapChecker *checker,
                                  double const test_trans[3],
                                  int const rot[3][3], double const symprec,
                                  int const is_identity) {
    int i, k, check, grid_check;

    if (!ensure_spatial_grid(checker, symprec)) {
        return -1;
    }
    ensure_rotated_base(checker, rot, is_identity);

    /* Check a few atoms by brute force before continuing. */
    /* For bad translations, this can be much cheaper than sorting. */
    if (!check_possible_overlap(checker, test_trans, rot, symprec)) {
        return 0;
    }

    /* Fast path with the spatial grid. */
    grid_check = check_layer_total_overlap_grid(checker, test_trans, rot,
                                                symprec, is_identity);
    if (grid_check == 1) {
        return 1;
    }
    if (grid_check == 0) {
        return 0;
    }

    /* Write rotated positions to 'pos_temp_1' */
    for (i = 0; i < checker->size; i++) {
        if (is_identity) {
            for (k = 0; k < 3; k++) {
                checker->pos_temp_1[i][k] = checker->pos_sorted[i][k];
            }
        } else {
            mat_multiply_matrix_vector_id3(checker->pos_temp_1[i], rot,
                                           checker->pos_sorted[i]);
        }

        for (k = 0; k < 3; k++) {
            checker->pos_temp_1[i][k] += test_trans[k];
        }
    }

    /* Get permutation that sorts these positions. */
    if (!argsort_by_lattice_point_distance(
            checker->perm_temp, checker->lattice, checker->pos_temp_1,
            checker->types_sorted, checker->distance_temp,
            checker->argsort_work, checker->size)) {
        return -1;
    }

    /* Use the permutation to sort them. Write to 'pos_temp_2'. */
    permute_double_3(checker->pos_temp_2, checker->pos_temp_1,
                     checker->perm_temp, checker->size);

    /* Do optimized check for overlap between sorted coordinates. */
    check = check_layer_total_overlap_for_sorted(
        checker->lattice, checker->pos_sorted, /* pos_original */
        checker->pos_temp_2,                   /* pos_rotated */
        checker->types_sorted,                 /* types_original */
        checker->types_sorted,                 /* types_original */
        checker->size, checker->periodic_axes, symprec);
    if (check == -1) {
        /* Error! */
        return -1;
    }

    return check;
}

static int ValueWithIndex_comparator(void const *pa, void const *pb) {
    int cmp;
    ValueWithIndex a, b;

    a = *((ValueWithIndex *)pa);
    b = *((ValueWithIndex *)pb);

    /* order by atom type, then by value */
    cmp = (b.type < a.type) - (a.type < b.type);
    if (!cmp) {
        cmp = (b.value < a.value) - (a.value < b.value);
    }

    return cmp;
}

static void *perm_argsort_work_malloc(int n) {
    ValueWithIndex *work;

    work = NULL;

    if ((work = (ValueWithIndex *)(malloc(sizeof(ValueWithIndex) * n))) ==
        NULL) {
        warning_memory("work");
        return NULL;
    }
    return work;
}

static void perm_argsort_work_free(void *work) { free(work); }

/* Compute a permutation that sorts values first by atom type, */
/* and then by value.  If types is NULL, all atoms are assumed */
/* to have the same type. */
/* */
/* Returns 0 on failure. */
static int perm_argsort(int *perm, int const *types, double const *values,
                        void *provided_work, int const n) {
    int i;
    ValueWithIndex *work;

    work = NULL;

    if (provided_work) {
        work = (ValueWithIndex *)provided_work;
    } else if ((work = perm_argsort_work_malloc(n)) == NULL) {
        return 0;
    }

    /* Make array of all data for each value. */
    for (i = 0; i < n; i++) {
        work[i].value = values[i];
        work[i].index = i;
        work[i].type = types ? types[i] : 0;
    }

    /* Sort by type and value. */
    qsort(work, n, sizeof(ValueWithIndex), &ValueWithIndex_comparator);

    /* Retrieve indices.  This is the permutation. */
    for (i = 0; i < n; i++) {
        perm[i] = work[i].index;
    }

    if (!provided_work) {
        perm_argsort_work_free(work);
        work = NULL;
    }

    return 1;
}

/* Permute an array. */
/* data_out and data_in MUST NOT ALIAS. */
static void permute(void *data_out, void const *data_in, int const *perm,
                    int value_size, int n) {
    int i;
    void const *read;
    void *write;

    for (i = 0; i < n; i++) {
        read = (void *)((char *)data_in + perm[i] * value_size);
        write = (void *)((char *)data_out + i * value_size);
        memcpy(write, read, value_size);
    }
}

/* ***************************************** */
/*             OverlapChecker                */

static void permute_int(int *data_out, int const *data_in, int const *perm,
                        int const n) {
    permute(data_out, data_in, perm, sizeof(int), n);
}

static void permute_double_3(double (*data_out)[3], double const (*data_in)[3],
                             int const *perm, int const n) {
    permute(data_out, data_in, perm, sizeof(double[3]), n);
}

static OverlapChecker *overlap_checker_alloc(int size) {
    int offset_pos_temp_1, offset_pos_temp_2, offset_distance_temp;
    int offset_perm_temp, offset_pos_sorted, offset_types_sorted,
        offset_lattice;
    int offset_periodic_axes, offset_match_found, offset_rotated_base;
    int offset, blob_size;
    char *chr_blob;
    OverlapChecker *checker;

    chr_blob = NULL;
    checker = NULL;

    /* checker->blob is going to contain lots of things. */
    /* Compute its total size and the number of bytes before each thing. */
    offset = 0;
    offset_pos_temp_1 = SPG_POST_INCREMENT(offset, size * sizeof(double[3]));
    offset_pos_temp_2 = SPG_POST_INCREMENT(offset, size * sizeof(double[3]));
    offset_distance_temp = SPG_POST_INCREMENT(offset, size * sizeof(double));
    offset_perm_temp = SPG_POST_INCREMENT(offset, size * sizeof(int));
    offset_lattice = SPG_POST_INCREMENT(offset, 9 * sizeof(double));
    offset_pos_sorted = SPG_POST_INCREMENT(offset, size * sizeof(double[3]));
    offset_types_sorted = SPG_POST_INCREMENT(offset, size * sizeof(int));
    offset_periodic_axes = SPG_POST_INCREMENT(offset, 3 * sizeof(int));
    offset_match_found = SPG_POST_INCREMENT(offset, size * sizeof(int));
    offset_rotated_base = SPG_POST_INCREMENT(offset, size * sizeof(double[3]));
    blob_size = offset;

    if ((checker = (OverlapChecker *)malloc(sizeof(OverlapChecker))) == NULL) {
        warning_memory("checker");
        return NULL;
    }

    if ((checker->blob = malloc(blob_size)) == NULL) {
        warning_memory("checker->blob");
        free(checker);
        checker = NULL;
        return NULL;
    }

    if ((checker->argsort_work = perm_argsort_work_malloc(size)) == NULL) {
        free(checker->blob);
        checker->blob = NULL;
        free(checker);
        checker = NULL;
        return NULL;
    }

    checker->size = size;
    checker->hash_bucket_start = NULL;
    checker->hash_bucket_atoms = NULL;
    checker->hash_bucket_count = NULL;
    checker->hash_nbuckets = 0;
    checker->rot_cached = 0;

    /* Create the pointers to the things contained in checker->blob. */
    /* The C spec doesn't allow arithmetic directly on 'void *', */
    /* so a 'char *' is used. */
    chr_blob = (char *)checker->blob;
    checker->pos_temp_1 = (double (*)[3])(chr_blob + offset_pos_temp_1);
    checker->pos_temp_2 = (double (*)[3])(chr_blob + offset_pos_temp_2);
    checker->distance_temp = (double *)(chr_blob + offset_distance_temp);
    checker->perm_temp = (int *)(chr_blob + offset_perm_temp);
    checker->lattice = (double (*)[3])(chr_blob + offset_lattice);
    checker->pos_sorted = (double (*)[3])(chr_blob + offset_pos_sorted);
    checker->types_sorted = (int *)(chr_blob + offset_types_sorted);
    checker->periodic_axes = (int *)(chr_blob + offset_periodic_axes);
    checker->match_found = (int *)(chr_blob + offset_match_found);
    checker->rotated_base = (double (*)[3])(chr_blob + offset_rotated_base);

    return checker;
}

static int argsort_by_lattice_point_distance(
    int *perm, double const lattice[3][3], double const (*positions)[3],
    int const *types, double *distance_temp, void *argsort_work,
    int const size) {
    double diff[3];
    int i, k;
    double x;

    /* Fill distance_temp with distances. */
    for (i = 0; i < size; i++) {
        /* Fractional vector to nearest lattice point. */
        for (k = 0; k < 3; k++) {
            x = positions[i][k];
            diff[k] = x - mat_Nint(x);
        }

        /* Squared distance to lattice point. */
        mat_multiply_matrix_vector_d3(diff, lattice, diff);
        distance_temp[i] = mat_norm_squared_d3(diff);
    }

    return perm_argsort(perm, types, distance_temp, argsort_work, size);
}

/* Tests if an operator COULD be a symmetry of the cell, */
/* without the cost of sorting the rotated positions. */
/* It only inspects a few atoms. */
/* 0:  Not a symmetry.   1. Possible symmetry. */
static int check_possible_overlap(OverlapChecker *checker,
                                  double const test_trans[3],
                                  int const rot[3][3], double const symprec) {
    double pos_rot[3];
    int i_test, search_num;
    int type_rot, is_found;

    /* rot is already applied into the cached rotated_base positions. */
    (void)rot;

    /* Inspect atoms spread across the whole cell rather than only the first
     * few: defects and thermally displaced atoms can sit anywhere in the
     * sorted order, and a rotated atom without a same-type overlap proves the
     * operator invalid. This stays a pure pre-filter--every surviving
     * operator is still validated by the full overlap check with the same
     * predicate, so results are unchanged. */
    search_num = checker->size < PRECHECK_ATOMS ? checker->size
                                                : PRECHECK_ATOMS;

    for (i_test = 0; i_test < search_num; i_test++) {
        int const atom_index =
            (int)(((long long)i_test * checker->size) / search_num);
        type_rot = checker->types_sorted[atom_index];
        rotated_position(checker, atom_index, test_trans, pos_rot);

        /* Search for the rotated position through the spatial grid. The
         * enumerated candidates are a superset of the brute-force scan's and
         * the exact overlap predicate is unchanged, so the boolean result
         * matches. */
        if (checker->hash_periodic[0] && checker->hash_periodic[1] &&
            checker->hash_periodic[2]) {
            is_found = grid_has_overlap(checker, pos_rot, type_rot, symprec);
        } else {
            is_found =
                grid_layer_has_overlap(checker, pos_rot, type_rot, symprec);
        }

        /* The rotated position is not in the structure! */
        /* This symmetry operator is therefore clearly invalid. */
        if (!is_found) {
            return 0;
        }
    }

    return 1;
}

/* Optimized for the case where the max difference in index */
/* between pos_original and pos_rotated is small. */
/* -1: Error.  0: False.  1:  True. */
static int check_total_overlap_for_sorted(
    double const lattice[3][3], double const (*pos_original)[3],
    double const (*pos_rotated)[3], int const types_original[],
    int const types_rotated[], int const num_pos, double const symprec) {
    int *found;
    int i, i_orig, i_rot;
    int search_start;

    found = NULL;

    if ((found = (int *)malloc(num_pos * sizeof(int))) == NULL) {
        warning_memory("found");
        return -1;
    }

    /* found[i] = 1 if pos_rotated[i] has been found in pos_original */
    for (i = 0; i < num_pos; i++) {
        found[i] = 0;
    }

    search_start = 0;
    for (i_orig = 0; i_orig < num_pos; i_orig++) {
        /* Permanently skip positions filled near the beginning. */
        while ((search_start < num_pos) && found[search_start]) {
            search_start++;
        }

        for (i_rot = search_start; i_rot < num_pos; i_rot++) {
            /* Skip any filled positions that aren't near the beginning. */
            if (found[i_rot]) {
                continue;
            }

            if (has_overlap_with_same_type(
                    pos_original[i_orig], pos_rotated[i_rot],
                    types_original[i_orig], types_rotated[i_rot], lattice,
                    symprec)) {
                found[i_rot] = 1;
                break;
            }
        }

        if (i_rot == num_pos) {
            /* We never hit the 'break'. */
            /* Failure; a position in pos_original does not */
            /* overlap with any position in pos_rotated. */
            free(found);
            found = NULL;
            return 0;
        }
    }

    free(found);
    found = NULL;

    /* Success */
    return 1;
}

/* Optimized for the case where the max difference in index */
/* between pos_original and pos_rotated is small. */
/* -1: Error.  0: False.  1:  True. */
static int check_layer_total_overlap_for_sorted(
    double const lattice[3][3], double const (*pos_original)[3],
    double const (*pos_rotated)[3], int const types_original[],
    int const types_rotated[], int const num_pos, int const periodic_axes[3],
    double const symprec) {
    int *found;
    int i, i_orig, i_rot;
    int search_start;

    found = NULL;

    if ((found = (int *)malloc(num_pos * sizeof(int))) == NULL) {
        warning_memory("found");
        return -1;
    }

    /* found[i] = 1 if pos_rotated[i] has been found in pos_original */
    for (i = 0; i < num_pos; i++) {
        found[i] = 0;
    }

    search_start = 0;
    for (i_orig = 0; i_orig < num_pos; i_orig++) {
        /* Permanently skip positions filled near the beginning. */
        while (found[search_start]) {
            search_start++;
        }

        for (i_rot = search_start; i_rot < num_pos; i_rot++) {
            /* Skip any filled positions that aren't near the beginning. */
            if (found[i_rot]) {
                continue;
            }

            if (layer_has_overlap_with_same_type(
                    pos_original[i_orig], pos_rotated[i_rot],
                    types_original[i_orig], types_rotated[i_rot], lattice,
                    periodic_axes, symprec)) {
                found[i_rot] = 1;
                break;
            }
        }

        if (i_rot == num_pos) {
            /* We never hit the 'break'. */
            /* Failure; a position in pos_original does not */
            /* overlap with any position in pos_rotated. */
            free(found);
            found = NULL;
            return 0;
        }
    }

    free(found);
    found = NULL;

    /* Success */
    return 1;
}

/* ***************************************** */
/*          Direct-indexed CSR grid          */

static void free_spatial_grid(OverlapChecker *checker) {
    if (checker->hash_bucket_start != NULL) {
        free(checker->hash_bucket_start);
        checker->hash_bucket_start = NULL;
    }
    if (checker->hash_bucket_atoms != NULL) {
        free(checker->hash_bucket_atoms);
        checker->hash_bucket_atoms = NULL;
    }
    if (checker->hash_bucket_count != NULL) {
        free(checker->hash_bucket_count);
        checker->hash_bucket_count = NULL;
    }
    checker->hash_nbuckets = 0;
}

/* Wrap a grid coordinate into the cells of one period. All periodic axis
 * counts are powers of two, so this is a bitmask plus a cheap fixup. */
static OVL_INLINE int grid_mod_period(int const c, int const n) {
    int r = c & (n - 1);
    if (r < 0) r += n;
    return r;
}

static OVL_INLINE int grid_bucket_index(OverlapChecker const *checker,
                                        int const c[3]) {
    return c[0] * checker->hash_n[1] * checker->hash_n[2] +
           c[1] * checker->hash_n[2] + c[2];
}

/* Returns 1 if the query point lies more than the tolerance-scaled
 * displacement delta away from every boundary of its grid cell on every axis.
 * No atom in any of the 26 neighbor cells can then be within symprec, so a
 * center-cell miss already proves there is no match. */
static OVL_INLINE int query_is_cell_interior(OverlapChecker const *checker,
                                             double const frac[3],
                                             int const cell[3]) {
    int e;
    for (e = 0; e < 3; e++) {
        double r; /* coordinate of frac within its cell, in [0, edge) */
        if (checker->hash_periodic[e]) {
            double const scaled = frac[e] * checker->hash_inv_edge[e];
            r = (scaled - floor(scaled)) / checker->hash_inv_edge[e];
        } else {
            double const edge = 1.0 / checker->hash_inv_edge[e];
            r = frac[e] - (checker->hash_bmin[e] + cell[e] * edge);
        }
        {
            double const edge = 1.0 / checker->hash_inv_edge[e];
            if (r <= checker->hash_delta[e] ||
                edge - r <= checker->hash_delta[e]) {
                return 0;
            }
        }
    }
    return 1;
}

/* Grid cell coordinates of a fractional point. Periodic axes wrap into one
 * period; the aperiodic axis clamps to the occupied range. */
static OVL_INLINE void grid_query_cell(OverlapChecker const *checker,
                                       double const frac[3], int cell[3]) {
    int e;
    for (e = 0; e < 3; e++) {
        if (checker->hash_periodic[e]) {
            int c = (int)floor(frac[e] * checker->hash_inv_edge[e]);
            cell[e] = grid_mod_period(c, checker->hash_n[e]);
        } else {
            int c = (int)floor((frac[e] - checker->hash_bmin[e]) *
                               checker->hash_inv_edge[e]);
            if (c < 0) c = 0;
            if (c >= checker->hash_n[e]) c = checker->hash_n[e] - 1;
            cell[e] = c;
        }
    }
}

/* Combined query localization. In one pass per axis it computes:
 *   cell[e]  : wrapped/clamped grid coordinate,
 *   local[e] : position of frac within that cell in [0, edge),
 *   *interior: set to 0 as soon as frac is within delta of a cell boundary.
 * The caller can skip the 26 neighbor cells entirely when interior stays 1. */
static OVL_INLINE void grid_locate(OverlapChecker const *checker,
                                   double const frac[3], int cell[3],
                                   double local[3], int *interior) {
    int e;
    *interior = 1;
    for (e = 0; e < 3; e++) {
        double r;
        if (checker->hash_periodic[e]) {
            double const scaled = frac[e] * checker->hash_inv_edge[e];
            double const fl = floor(scaled);
            cell[e] = grid_mod_period((int)fl, checker->hash_n[e]);
            r = (scaled - fl) * checker->hash_edge[e];
        } else {
            double const rel =
                (frac[e] - checker->hash_bmin[e]) *
                checker->hash_inv_edge[e];
            int c = (int)floor(rel);
            if (c < 0) c = 0;
            if (c >= checker->hash_n[e]) c = checker->hash_n[e] - 1;
            cell[e] = c;
            r = (rel - c) * checker->hash_edge[e];
        }
        local[e] = r;
        if (r <= checker->hash_delta[e] ||
            checker->hash_edge[e] - r <= checker->hash_delta[e]) {
            *interior = 0;
        }
    }
}

/* Translate a neighbor offset into wrapped grid coordinates. Returns 0 if the
 * cell lies outside the occupied range on an aperiodic axis. */
static OVL_INLINE int grid_neighbor_cell(OverlapChecker const *checker,
                                         int const cell[3], int const d[3],
                                         int out[3]) {
    int e;
    for (e = 0; e < 3; e++) {
        int const coord = cell[e] + d[e];
        if (checker->hash_periodic[e]) {
            out[e] = grid_mod_period(coord, checker->hash_n[e]);
        } else {
            if (coord < 0 || coord >= checker->hash_n[e]) {
                return 0;
            }
            out[e] = coord;
        }
    }
    return 1;
}

/* Build the direct-indexed fractional grid and decide whether within-tolerance
 * matches are guaranteed unique.
 *
 * Grid spacing is chosen far larger than the largest fractional displacement
 * delta_e = symprec * ||invL_e|| that can produce a Cartesian distance <=
 * symprec. Every within-tolerance atom therefore lies in one of the 27
 * neighboring cells, which is all the queries ever inspect.
 *
 * Uniqueness: if no two same-type atoms are within 2*symprec of each other,
 * the triangle inequality guarantees no query point can have two same-type
 * atoms within symprec at once. In that common case the greedy matcher never
 * has to resolve an ambiguous choice, so it only looks for a single partner.
 * Near-overlap inputs flip the flag and route through the conservative path
 * plus the original sorted fallback, keeping the boundary behavior exact. */
static int build_spatial_grid(OverlapChecker *checker,
                               double const symprec) {
    int i, e, d;
    int target_cells, table_size;
    double inv_lattice[3][3];
    double recip_norm[3], delta[3], edge[3], bmin[3], bmax[3];
    int cell_coord[3];

    free_spatial_grid(checker);

    if (!mat_inverse_matrix_d3(inv_lattice, checker->lattice, 0)) {
        return 0;
    }

    for (e = 0; e < 3; e++) {
        double s = 0.0;
        for (d = 0; d < 3; d++) {
            s += inv_lattice[d][e] * inv_lattice[d][e];
        }
        recip_norm[e] = sqrt(s);
        delta[e] = symprec * recip_norm[e];
        checker->hash_delta[e] = delta[e];
    }

    /* Roughly one atom per cell, capped so dense cells stay cheap. Power-of-two
     * counts give mask-based periodic wrapping. */
    target_cells = (int)mat_Nint(cbrt((double)checker->size));
    if (target_cells < 1) target_cells = 1;
    if (target_cells > GRID_MAX_CELLS) target_cells = GRID_MAX_CELLS;
    {
        int p = 1;
        while (p < target_cells) p <<= 1;
        target_cells = p;
    }

    for (e = 0; e < 3; e++) {
        bmin[e] = checker->pos_sorted[0][e];
        bmax[e] = checker->pos_sorted[0][e];
    }
    for (i = 1; i < checker->size; i++) {
        for (e = 0; e < 3; e++) {
            if (checker->pos_sorted[i][e] < bmin[e]) {
                bmin[e] = checker->pos_sorted[i][e];
            }
            if (checker->pos_sorted[i][e] > bmax[e]) {
                bmax[e] = checker->pos_sorted[i][e];
            }
        }
    }

    checker->hash_nbuckets = 1;
    for (e = 0; e < 3; e++) {
        int n = target_cells;
        if (checker->hash_periodic[e]) {
            checker->hash_n[e] = n;
            checker->hash_bmin[e] = 0.0;
            edge[e] = 1.0 / n;
            checker->hash_edge[e] = edge[e];
            checker->hash_inv_edge[e] = (double)n;
        } else {
            double span = bmax[e] - bmin[e];
            if (span <= 0.0) n = 1;
            checker->hash_n[e] = n;
            checker->hash_bmin[e] = bmin[e];
            edge[e] = span > 0.0 ? span / n : 1.0;
            checker->hash_edge[e] = edge[e];
            checker->hash_inv_edge[e] = edge[e] > 0.0 ? 1.0 / edge[e] : 1.0;
        }
        checker->hash_nbuckets *= checker->hash_n[e];
    }

    table_size = checker->hash_nbuckets;
    checker->hash_bucket_start =
        (int *)malloc(sizeof(int) * (table_size + 1));
    checker->hash_bucket_atoms =
        (int *)malloc(sizeof(int) * checker->size);
    checker->hash_bucket_count =
        (int *)malloc(sizeof(int) * table_size);
    if (checker->hash_bucket_start == NULL ||
        checker->hash_bucket_atoms == NULL ||
        checker->hash_bucket_count == NULL) {
        warning_memory("spatial grid");
        free_spatial_grid(checker);
        return 0;
    }

    for (i = 0; i < table_size; i++) {
        checker->hash_bucket_count[i] = 0;
    }

    /* Count atoms per cell. */
    for (i = 0; i < checker->size; i++) {
        int flat = 0;
        for (e = 0; e < 3; e++) {
            double const x = checker->pos_sorted[i][e];
            int c;
            if (checker->hash_periodic[e]) {
                c = grid_mod_period(
                    (int)floor(x * checker->hash_inv_edge[e]),
                    checker->hash_n[e]);
            } else {
                c = (int)floor((x - checker->hash_bmin[e]) *
                               checker->hash_inv_edge[e]);
                if (c < 0) c = 0;
                if (c >= checker->hash_n[e]) c = checker->hash_n[e] - 1;
            }
            cell_coord[e] = c;
            flat = flat * checker->hash_n[e] + c;
        }
        checker->hash_bucket_count[flat]++;
    }

    /* Prefix sums into CSR cell offsets. */
    checker->hash_bucket_start[0] = 0;
    for (i = 0; i < table_size; i++) {
        checker->hash_bucket_start[i + 1] =
            checker->hash_bucket_start[i] + checker->hash_bucket_count[i];
        checker->hash_bucket_count[i] = 0;
    }

    /* Fill cells; indices within a cell stay increasing. */
    for (i = 0; i < checker->size; i++) {
        int flat = 0;
        for (e = 0; e < 3; e++) {
            double const x = checker->pos_sorted[i][e];
            int c;
            if (checker->hash_periodic[e]) {
                c = grid_mod_period(
                    (int)floor(x * checker->hash_inv_edge[e]),
                    checker->hash_n[e]);
            } else {
                c = (int)floor((x - checker->hash_bmin[e]) *
                               checker->hash_inv_edge[e]);
                if (c < 0) c = 0;
                if (c >= checker->hash_n[e]) c = checker->hash_n[e] - 1;
            }
            cell_coord[e] = c;
            flat = flat * checker->hash_n[e] + c;
        }
        checker->hash_bucket_atoms[checker->hash_bucket_start[flat] +
                                   checker->hash_bucket_count[flat]] = i;
        checker->hash_bucket_count[flat]++;
    }

    /* One-time near-pair test for the uniqueness guarantee. A pair within
     * 2*symprec makes dual within-symprec matches possible; such cells take
     * the conservative path. */
    checker->hash_uniqueness_certain =
        grid_has_no_close_same_type_pairs(checker, symprec);

    return 1;
}

/* Scan every atom's neighboring cells for another same-type atom within
 * 2*symprec. Returns 1 if no such pair exists (uniqueness is certain), 0
 * otherwise. Self comparisons are skipped. */
static int grid_has_no_close_same_type_pairs(OverlapChecker *checker,
                                             double const symprec) {
    int i;
    double const tol2 = (2.0 * symprec) * (2.0 * symprec);
    static int const offsets[3] = {-1, 0, 1};

    for (i = 0; i < checker->size; i++) {
        int cell[3], ia, ib, ic;
        grid_query_cell(checker, checker->pos_sorted[i], cell);
        for (ia = 0; ia < 3; ia++) {
            for (ib = 0; ib < 3; ib++) {
                for (ic = 0; ic < 3; ic++) {
                    int d[3] = {offsets[ia], offsets[ib], offsets[ic]};
                    int nc[3], flat, j, j_end;
                    if (!grid_neighbor_cell(checker, cell, d, nc)) {
                        continue;
                    }
                    flat = grid_bucket_index(checker, nc);
                    j_end = checker->hash_bucket_start[flat + 1];
                    for (j = checker->hash_bucket_start[flat]; j < j_end;
                         j++) {
                        int const atom = checker->hash_bucket_atoms[j];
                        if (atom <= i ||
                            checker->types_sorted[atom] !=
                                checker->types_sorted[i]) {
                            continue;
                        }
                        if (checker->hash_periodic[0] &&
                            checker->hash_periodic[1] &&
                            checker->hash_periodic[2]) {
                            if (has_overlap_sq(checker->pos_sorted[i],
                                               checker->pos_sorted[atom],
                                               checker->lattice, tol2)) {
                                return 0;
                            }
                        } else {
                            if (layer_has_overlap_sq(
                                    checker->pos_sorted[i],
                                    checker->pos_sorted[atom],
                                    checker->lattice, checker->periodic_axes,
                                    tol2)) {
                                return 0;
                            }
                        }
                    }
                }
            }
        }
    }

    return 1;
}

/* (Re)build the grid whenever the tolerance changes. Returns 0 on allocation
 * failure. */
static int ensure_spatial_grid(OverlapChecker *checker,
                               double const symprec) {
    if (checker->hash_nbuckets > 0 && checker->hash_symprec == symprec) {
        return 1;
    }
    if (!build_spatial_grid(checker, symprec)) {
        return 0;
    }
    checker->hash_symprec = symprec;
    return 1;
}

/* Find one same-type atom within symprec of frac. Center cell first. Fully
 * periodic cell. */
static int grid_has_overlap(OverlapChecker *checker, double const frac[3],
                            int const target_type, double const symprec) {
    int cell[3], ia, ib, ic;
    double const symprec_sq = symprec * symprec;
    static int const offsets[3] = {-1, 0, 1};

    grid_query_cell(checker, frac, cell);

    /* Center cell first: a genuine match usually lands there. */
    {
        int const flat = grid_bucket_index(checker, cell);
        int j;
        int const j_end = checker->hash_bucket_start[flat + 1];
        for (j = checker->hash_bucket_start[flat]; j < j_end; j++) {
            int const atom = checker->hash_bucket_atoms[j];
            if (checker->types_sorted[atom] == target_type &&
                has_overlap_sq(frac, checker->pos_sorted[atom],
                               checker->lattice, symprec_sq)) {
                return 1;
            }
        }
    }

    /* Then the 26 neighbor cells. */
    if (query_is_cell_interior(checker, frac, cell)) {
        return 0;
    }
    for (ia = 0; ia < 3; ia++) {
        for (ib = 0; ib < 3; ib++) {
            for (ic = 0; ic < 3; ic++) {
                int d[3] = {offsets[ia], offsets[ib], offsets[ic]};
                int nc[3], flat, j, j_end;
                if (ia == 1 && ib == 1 && ic == 1) continue;
                if (!grid_neighbor_cell(checker, cell, d, nc)) {
                    continue;
                }
                flat = grid_bucket_index(checker, nc);
                j_end = checker->hash_bucket_start[flat + 1];
                for (j = checker->hash_bucket_start[flat]; j < j_end; j++) {
                    int const atom = checker->hash_bucket_atoms[j];
                    if (checker->types_sorted[atom] == target_type &&
                        has_overlap_sq(frac, checker->pos_sorted[atom],
                                       checker->lattice, symprec_sq)) {
                        return 1;
                    }
                }
            }
        }
    }

    return 0;
}

/* Layer variant of grid_has_overlap. */
static int grid_layer_has_overlap(OverlapChecker *checker, double const frac[3],
                                  int const target_type,
                                  double const symprec) {
    int cell[3], ia, ib, ic;
    double const symprec_sq = symprec * symprec;
    static int const offsets[3] = {-1, 0, 1};

    grid_query_cell(checker, frac, cell);

    /* Center cell first. */
    {
        int const flat = grid_bucket_index(checker, cell);
        int j;
        int const j_end = checker->hash_bucket_start[flat + 1];
        for (j = checker->hash_bucket_start[flat]; j < j_end; j++) {
            int const atom = checker->hash_bucket_atoms[j];
            if (checker->types_sorted[atom] == target_type &&
                layer_has_overlap_sq(
                    frac, checker->pos_sorted[atom], checker->lattice,
                    checker->periodic_axes, symprec_sq)) {
                return 1;
            }
        }
    }

    if (query_is_cell_interior(checker, frac, cell)) {
        return 0;
    }
    for (ia = 0; ia < 3; ia++) {
        for (ib = 0; ib < 3; ib++) {
            for (ic = 0; ic < 3; ic++) {
                int d[3] = {offsets[ia], offsets[ib], offsets[ic]};
                int nc[3], flat, j, j_end;
                if (ia == 1 && ib == 1 && ic == 1) continue;
                if (!grid_neighbor_cell(checker, cell, d, nc)) {
                    continue;
                }
                flat = grid_bucket_index(checker, nc);
                j_end = checker->hash_bucket_start[flat + 1];
                for (j = checker->hash_bucket_start[flat]; j < j_end; j++) {
                    int const atom = checker->hash_bucket_atoms[j];
                    if (checker->types_sorted[atom] == target_type &&
                        layer_has_overlap_sq(
                            frac, checker->pos_sorted[atom],
                            checker->lattice, checker->periodic_axes,
                            symprec_sq)) {
                        return 1;
                    }
                }
            }
        }
    }

    return 0;
}

/* Ensure rotated_base holds rot . pos_sorted for every atom. The product is
 * reused across all candidate translations sharing this rotation within one
 * get_translation call. */
static void ensure_rotated_base(OverlapChecker *checker,
                                int const rot[3][3], int const is_identity) {
    int same, i, j;

    if (checker->rot_cached) {
        same = 1;
        for (i = 0; i < 3 && same; i++) {
            for (j = 0; j < 3; j++) {
                if (checker->cached_rot[i][j] != rot[i][j]) {
                    same = 0;
                    break;
                }
            }
        }
        if (same) {
            return;
        }
    }

    for (i = 0; i < checker->size; i++) {
        if (is_identity) {
            for (j = 0; j < 3; j++) {
                checker->rotated_base[i][j] = checker->pos_sorted[i][j];
            }
        } else {
            mat_multiply_matrix_vector_id3(checker->rotated_base[i], rot,
                                           checker->pos_sorted[i]);
        }
    }
    mat_copy_matrix_i3(checker->cached_rot, rot);
    checker->rot_cached = 1;
}

/* Rotated position of sorted atom i for the current rotation, translated by
 * test_trans. Uses the cached rot . pos_sorted product. */
static OVL_INLINE void rotated_position(OverlapChecker *checker,
                                        int const i,
                                        double const test_trans[3],
                                        double out[3]) {
    int k;
    for (k = 0; k < 3; k++) {
        out[k] = checker->rotated_base[i][k] + test_trans[k];
    }
}

/* Test one candidate cell against query i.
 *
 * In uniqueness-certain mode at most one geometric match can exist; it is
 * returned without consulting occupancy, because the one-to-one assignment is
 * verified once at the end of the whole matching instead of per query. In
 * uncertain mode candidates are counted, returning -1 on an ambiguous choice.
 *
 * Returns: 1 = a geometric match was recorded in *best, 0 = none in this cell,
 * -1 = ambiguous (uncertain mode only). */
static OVL_INLINE int scan_grid_cell(OverlapChecker *checker, int const nc[3],
                                     double const query[3], int const type_rot,
                                     int const is_layer,
                                     double const symprec_sq, int *best,
                                     int *num_match) {
    int const flat = grid_bucket_index(checker, nc);
    int j;
    int const j_end = checker->hash_bucket_start[flat + 1];

    for (j = checker->hash_bucket_start[flat]; j < j_end; j++) {
        int const atom = checker->hash_bucket_atoms[j];
        int hit;
        if (checker->types_sorted[atom] != type_rot) {
            continue;
        }
        hit = is_layer
                  ? layer_has_overlap_sq(
                        query, checker->pos_sorted[atom], checker->lattice,
                        checker->periodic_axes, symprec_sq)
                  : has_overlap_sq(query, checker->pos_sorted[atom],
                                   checker->lattice, symprec_sq);
        if (!hit) {
            continue;
        }
        if (checker->hash_uniqueness_certain) {
            /* The near-pair test guarantees this is the only geometric
             * partner; occupancy is validated after the full sweep. */
            *best = atom;
            *num_match = 1;
            return 1;
        }
        if (!checker->match_found[atom]) {
            if (*num_match == 0) {
                *best = atom;
            }
            (*num_match)++;
            if (*num_match > 1) {
                return -1;
            }
        }
    }
    return 0;
}

/* Greedy one-to-one matching through the CSR grid.
 *
 * Uniqueness-certain cells only need a single partner per query (center cell
 * first, neighbors on a center miss), which makes valid operators cost ~one
 * probe per atom; the one-to-one assignment is checked in one pass at the end.
 * Uncertain cells count all candidates and return -1 on an ambiguous choice so
 * the sorted fallback can decide exactly as before. Rotated positions are
 * computed lazily so rejected operators do not pay for atoms never inspected. */
static int check_overlap_grid_impl(OverlapChecker *checker,
                                   double const test_trans[3],
                                   double const symprec, int const is_layer) {
    int i;
    double const symprec_sq = symprec * symprec;
    static int const offsets[3] = {-1, 0, 1};

    for (i = 0; i < checker->size; i++) {
        int cell[3], ia, ib, ic;
        int best, num_match, rc, interior;
        double query[3], local[3];
        best = -1;
        num_match = 0;

        rotated_position(checker, i, test_trans, query);
        /* Cheap cell coordinates only; the interior/local analysis is deferred
         * until a center-cell miss, which almost never happens for a genuine
         * symmetry mapping. */
        grid_query_cell(checker, query, cell);

        /* Center cell first. */
        rc = scan_grid_cell(checker, cell, query, checker->types_sorted[i],
                            is_layer, symprec_sq, &best, &num_match);
        if (rc == -1) {
            return -1;
        }
        if (rc == 1 && checker->hash_uniqueness_certain) {
            checker->match_found[best] = 1;
            continue;
        }
        if (rc == 0 && checker->hash_uniqueness_certain) {
            /* Compute interior status only on a center miss. */
            grid_locate(checker, query, cell, local, &interior);
            if (interior) {
                /* Interior point whose own cell has no partner: the neighbor
                 * cells cannot contain one either. */
                return 0;
            }
        }

        /* Then the 26 neighbor cells. */
        for (ia = 0; ia < 3; ia++) {
            for (ib = 0; ib < 3; ib++) {
                for (ic = 0; ic < 3; ic++) {
                    int d[3] = {offsets[ia], offsets[ib], offsets[ic]};
                    int nc[3];
                    if (ia == 1 && ib == 1 && ic == 1) continue;
                    if (!grid_neighbor_cell(checker, cell, d, nc)) {
                        continue;
                    }
                    rc = scan_grid_cell(checker, nc, query,
                                        checker->types_sorted[i], is_layer,
                                        symprec_sq, &best, &num_match);
                    if (rc == -1) {
                        return -1;
                    }
                    if (rc == 1 && checker->hash_uniqueness_certain) {
                        checker->match_found[best] = 1;
                        goto next_atom;
                    }
                }
            }
        }

    next_atom:
        if (num_match == 0) {
            if (checker->hash_uniqueness_certain) {
                /* No partner at all: the operator is certainly invalid. */
                return 0;
            }
            /* A geometrically unique partner could already be consumed. Let
             * the sorted fallback resolve this exactly. */
            return -1;
        }
        if (!checker->hash_uniqueness_certain) {
            checker->match_found[best] = 1;
        }
    }

    if (checker->hash_uniqueness_certain) {
        /* Every query found its unique geometric partner. Verify the partners
         * form a bijection; any duplicate target means the sorted matcher must
         * resolve the assignment. */
        for (i = 0; i < checker->size; i++) {
            if (checker->match_found[i] == 0) {
                /* Unused target with all queries matched implies a duplicate
                 * assignment somewhere. */
                return -1;
            }
        }
    }

    return 1;
}

/* Greedy matching through the fully periodic grid. */
static int check_total_overlap_grid(OverlapChecker *checker,
                                    double const test_trans[3],
                                    int const rot[3][3], double const symprec,
                                    int const is_identity) {
    (void)rot;
    (void)is_identity;
    memset(checker->match_found, 0, sizeof(int) * checker->size);
    return check_overlap_grid_impl(checker, test_trans, symprec, 0);
}

/* Greedy matching through the layer grid. */
static int check_layer_total_overlap_grid(OverlapChecker *checker,
                                          double const test_trans[3],
                                          int const rot[3][3],
                                          double const symprec,
                                          int const is_identity) {
    (void)rot;
    (void)is_identity;
    memset(checker->match_found, 0, sizeof(int) * checker->size);
    return check_overlap_grid_impl(checker, test_trans, symprec, 1);
}
