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

/* Periodic hash grid over the sorted positions. */
/* The grid only shortlists candidate atom pairs; every accepted pair is */
/* still verified with the exact same has_overlap() test as the sorted path, */
/* so no distance criterion or tolerance is changed. */
static int grid_build(OverlapChecker *checker);
static void grid_free(OverlapChecker *checker);
/* Returns 1 if every rotated atom has a unique feasible partner, */
/* 0 if at least one has no feasible partner, -1 if a partner choice is */
/* ambiguous and the caller must run the sorted algorithm. */
static int check_total_overlap_grid(OverlapChecker *checker,
                                    int const rot[3][3],
                                    double const test_trans[3],
                                    double const symprec);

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
        grid_free(checker);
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

    /* The grid path supports fully periodic (3D) cells only and is built */
    /* lazily on the first overlap check; layer cells use the sorted path. */
    checker->grid_enabled = (cell->aperiodic_axis == -1) ? 0 : -1;
    checker->grid.head = NULL;
    checker->grid.next = NULL;
    checker->grid.mark = NULL;
    checker->grid.mark_gen = 0;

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
    int i, k, check, grid_result;

    /* Fast path: periodic hash grid. Built lazily; layer cells and */
    /* unsuitable geometries keep grid_enabled < 0 and use the original */
    /* sorted algorithm below. The grid supersedes the brute-force */
    /* check_possible_overlap pre-filter, which is O(size) per call. */
    if (checker->grid_enabled == 0) {
        grid_build(checker);
    }
    if (checker->grid_enabled == 1) {
        grid_result =
            check_total_overlap_grid(checker, rot, test_trans, symprec);
        if (grid_result != -1) {
            return grid_result;
        }
        /* Ambiguous matching: run the exact sorted algorithm below. */
    }

    /* Check a few atoms by brute force before continuing. */
    /* For bad translations, this can be much cheaper than sorting. */
    if (!check_possible_overlap(checker, test_trans, rot, symprec)) {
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
    int i, k, check;

    /* Check a few atoms by brute force before continuing. */
    /* For bad translations, this can be much cheaper than sorting. */
    if (!check_possible_overlap(checker, test_trans, rot, symprec)) {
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
    int offset_periodic_axes;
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

    /* Initialise the lazily-built grid state here so that ovl_overlap_ */
    /* checker_free() is safe even if ovl_overlap_checker_init() returns */
    /* early before reaching its own grid initialisation. */
    checker->grid_enabled = 0;
    checker->grid.head = NULL;
    checker->grid.next = NULL;
    checker->grid.mark = NULL;
    checker->grid.rotated = NULL;
    checker->grid.mark_gen = 0;
    checker->grid.cache_valid = 0;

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
    int i, i_test, k, max_search_num, search_num;
    int type_rot, is_found;

    max_search_num = 3;
    search_num =
        checker->size <= max_search_num ? checker->size : max_search_num;

    /* Check a few rotated positions. */
    /* (this could be optimized by focusing on the min_atom_type) */
    for (i_test = 0; i_test < search_num; i_test++) {
        type_rot = checker->types_sorted[i_test];
        mat_multiply_matrix_vector_id3(pos_rot, rot,
                                       checker->pos_sorted[i_test]);
        for (k = 0; k < 3; k++) {
            pos_rot[k] += test_trans[k];
        }

        /* Brute-force search for the rotated position. */
        /* (this could be optimized by saving the sorted ValueWithIndex data */
        /*  for the original Cell and using it to binary search for lower and */
        /*  upper bounds on 'i'. For now though, brute force is good enough) */
        is_found = 0;
        for (i = 0; i < checker->size; i++) {
            if (has_overlap_with_same_type(pos_rot, checker->pos_sorted[i],
                                           type_rot, checker->types_sorted[i],
                                           checker->lattice, symprec)) {
                is_found = 1;
                break;
            }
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



/* ============================================================ */
/* Periodic hash grid fast path (fully periodic 3D cells only)  */
/*                                                              */
/* The grid never decides overlaps by itself: it only produces  */
/* a strict superset of candidate partners.  Every accepted     */
/* pair is verified with the identical has_overlap() test used  */
/* by the sorted algorithm, so tolerances and distance criteria */
/* are unchanged.  If a source atom has more than one feasible  */
/* unused partner the matching is genuinely ambiguous and the   */
/* caller runs the original sorted algorithm.                   */
/* ============================================================ */

/* Keep the grid table cache-friendly; larger cells fall back. */
#define OVL_GRID_MAX_CELLS 4000000
/* Atoms per grid cell on average. Fine cells keep the candidate */
/* list short when the tolerance radius is much smaller than a cell. */
#define OVL_GRID_ATOMS_PER_CELL 0.5
/* grid_enabled tri-state: 0 = not built yet, 1 = usable, -1 = unusable */

static void grid_free(OverlapChecker *checker) {
    if (checker->grid.head != NULL) {
        free(checker->grid.head);
        checker->grid.head = NULL;
    }
    if (checker->grid.next != NULL) {
        free(checker->grid.next);
        checker->grid.next = NULL;
    }
    if (checker->grid.mark != NULL) {
        free(checker->grid.mark);
        checker->grid.mark = NULL;
    }
    if (checker->grid.rotated != NULL) {
        free(checker->grid.rotated);
        checker->grid.rotated = NULL;
    }
    checker->grid.mark_gen = 0;
    checker->grid.cache_valid = 0;
    checker->grid_enabled = 0;
}

/* Wrapped fractional coordinate in [0, 1), matching has_overlap's Nint. */
static OVL_INLINE double grid_wrap(double q) {
    double u = q - Nint(q);
    if (u < 0.0) u += 1.0;
    return u;
}

/* Grid cell of q along one axis whose origin is shifted by 'origin'. */
static OVL_INLINE int grid_cell_of(double q, int n, double origin) {
    double u = grid_wrap(q - origin);
    int v = (int)(u * n);
    if (v >= n) v = n - 1;
    return v;
}

/* Build once per OverlapChecker. Grid resolution follows the atom density */
/* only, so it is independent of the symprec used in individual checks. */
static int grid_build(OverlapChecker *checker) {
    int n_atoms, i, g;
    double inv_lattice[3][3], target_cells, cells_per_axis;
    OverlapGrid *grid;

    n_atoms = checker->size;
    grid = &checker->grid;
    grid->head = NULL;
    grid->next = NULL;
    grid->mark = NULL;
    grid->rotated = NULL;
    grid->mark_gen = 0;
    grid->cache_valid = 0;

    if (n_atoms < 8) {
        checker->grid_enabled = -1;
        return 0;
    }

    /* Aim for OVL_GRID_ATOMS_PER_CELL atoms per grid cell on average. */
    target_cells = (double)n_atoms / OVL_GRID_ATOMS_PER_CELL;
    cells_per_axis = pow(target_cells, 1.0 / 3.0);
    for (i = 0; i < 3; i++) {
        grid->n[i] = (int)(cells_per_axis + 0.5);
        if (grid->n[i] < 1) grid->n[i] = 1;
        if (grid->n[i] > 8192) grid->n[i] = 8192;
        /* Half-cell origin shift so lattice-aligned atoms do not pile */
        /* up onto grid boundaries. */
        grid->origin[i] = 0.5 / (double)grid->n[i];
    }
    grid->total = grid->n[0] * grid->n[1] * grid->n[2];
    if (grid->total > OVL_GRID_MAX_CELLS) {
        checker->grid_enabled = -1;
        return 0;
    }

    grid->head = (int *)malloc(sizeof(int) * (size_t)grid->total);
    grid->next = (int *)malloc(sizeof(int) * (size_t)n_atoms);
    grid->mark = (int *)calloc((size_t)n_atoms, sizeof(int));
    grid->rotated = (double(*)[3])malloc(sizeof(double[3]) * (size_t)n_atoms);
    if (grid->head == NULL || grid->next == NULL || grid->mark == NULL ||
        grid->rotated == NULL) {
        grid_free(checker);
        checker->grid_enabled = -1;
        warning_memory("overlap grid");
        return 0;
    }

    for (g = 0; g < grid->total; g++) grid->head[g] = -1;

    for (i = 0; i < n_atoms; i++) {
        int c[3];
        for (int d = 0; d < 3; d++) {
            c[d] = grid_cell_of(checker->pos_sorted[i][d], grid->n[d],
                                grid->origin[d]);
        }
        g = (c[0] * grid->n[1] + c[1]) * grid->n[2] + c[2];
        grid->next[i] = grid->head[g];
        grid->head[g] = i;
    }

    /* Fractional bound on a Cartesian displacement of length symprec: */
    /* |dfrac_i| <= symprec * ||row i of L^-1||_2. */
    if (!mat_inverse_matrix_d3(inv_lattice, checker->lattice, 0.0)) {
        grid_free(checker);
        checker->grid_enabled = -1;
        return 0;
    }
    for (i = 0; i < 3; i++) {
        grid->radius_frac[i] =
            sqrt(inv_lattice[i][0] * inv_lattice[i][0] +
                 inv_lattice[i][1] * inv_lattice[i][1] +
                 inv_lattice[i][2] * inv_lattice[i][2]);
    }

    checker->grid_enabled = 1;
    return 1;
}

/* Recompute the rotated-position cache only when the rotation changes. */
/* Every check sharing one OverlapChecker reuses a single rotation. */
static OVL_INLINE void grid_ensure_rotated(OverlapChecker *checker,
                                           int const rot[3][3]) {
    OverlapGrid *grid = &checker->grid;
    int d1, d2;
    if (grid->cache_valid) {
        for (d1 = 0; d1 < 3; d1++)
            for (d2 = 0; d2 < 3; d2++)
                if (grid->cache_rot[d1][d2] != rot[d1][d2]) goto recompute;
        return;
    }
recompute:
    for (int i = 0; i < checker->size; i++) {
        mat_multiply_matrix_vector_id3(grid->rotated[i], rot,
                                       checker->pos_sorted[i]);
    }
    for (d1 = 0; d1 < 3; d1++)
        for (d2 = 0; d2 < 3; d2++) grid->cache_rot[d1][d2] = rot[d1][d2];
    grid->cache_valid = 1;
}

/* Returns 1 if every source has a unique feasible partner, */
/* 0 if a source has no feasible partner (authoritative reject), */
/* -1 if a partner choice is ambiguous and the sorted path must run. */
static int check_total_overlap_grid(OverlapChecker *checker,
                                    int const rot[3][3],
                                    double const test_trans[3],
                                    double const symprec) {
    int n_atoms, i, d;
    double r_frac[3], r_g[3];
    OverlapGrid *grid;

    n_atoms = checker->size;
    grid = &checker->grid;

    /* Fractional neighbourhood radius per axis, and its size in grid cells. */
    for (d = 0; d < 3; d++) {
        r_frac[d] = grid->radius_frac[d] * symprec;
        r_g[d] = r_frac[d] * (double)grid->n[d];
        if (r_g[d] >= 1.0) {
            /* The neighbourhood spans a full axis: no pruning possible. */
            return -1;
        }
    }

    grid_ensure_rotated(checker, rot);

    /* A fresh generation marks "used" atoms without clearing the array. */
    if (++grid->mark_gen <= 0) {
        memset(grid->mark, 0, sizeof(int) * (size_t)n_atoms);
        grid->mark_gen = 1;
    }

    for (i = 0; i < n_atoms; i++) {
        double query[3];
        int type_i, match, n_matches;
        /* Up to three intersected cells per axis (centre +/- 1). */
        int axis_cells[3][3], axis_count[3];
        int a, b, c;

        type_i = checker->types_sorted[i];
        for (d = 0; d < 3; d++) {
            query[d] = grid->rotated[i][d] + test_trans[d];
        }

        /* Find the centre cell and any neighbour cells touched by the */
        /* local interval along each axis. r_g < 1 guarantees the interval */
        /* cannot skip a cell, so only ctr and its immediate wraparound */
        /* neighbours are needed. Wrapping uses conditional adds, keeping */
        /* integer division/modulo out of this hot loop. */
        for (d = 0; d < 3; d++) {
            double u = grid_wrap(query[d] - grid->origin[d]);
            int ctr = (int)(u * grid->n[d]);
            double f;
            int k = 0;
            if (ctr >= grid->n[d]) ctr = grid->n[d] - 1;
            f = u * (double)grid->n[d] - (double)ctr; /* in [0, 1) */

            /* Lower neighbour when the interval reaches the low edge. */
            if (f <= r_g[d]) {
                axis_cells[d][k++] = (ctr == 0) ? grid->n[d] - 1 : ctr - 1;
            }
            axis_cells[d][k++] = ctr;
            /* Upper neighbour when the interval reaches the high edge. */
            if (f + r_g[d] >= 1.0) {
                axis_cells[d][k++] = (ctr == grid->n[d] - 1) ? 0 : ctr + 1;
            }
            axis_count[d] = k;
        }

        match = -1;
        n_matches = 0;

        for (a = 0; a < axis_count[0]; a++) {
            int g0 = axis_cells[0][a];
            for (b = 0; b < axis_count[1]; b++) {
                int g01 = (g0 * grid->n[1] + axis_cells[1][b]) * grid->n[2];
                for (c = 0; c < axis_count[2]; c++) {
                    int g = g01 + axis_cells[2][c];
                    int j;
                    for (j = grid->head[g]; j != -1; j = grid->next[j]) {
                        double diff[3];
                        if (grid->mark[j] == grid->mark_gen) continue;
                        if (checker->types_sorted[j] != type_i) continue;

                        /* Cheap axis-wise necessary condition in fractional */
                        /* coordinates; rejects most non-overlapping candidates */
                        /* before the Cartesian norm test. */
                        for (d = 0; d < 3; d++) {
                            diff[d] = query[d] - checker->pos_sorted[j][d];
                            diff[d] -= Nint(diff[d]);
                            if (mat_Dabs(diff[d]) > r_frac[d]) goto next_j;
                        }

                        if (has_overlap(query, checker->pos_sorted[j],
                                        checker->lattice, symprec)) {
                            n_matches++;
                            match = j;
                            if (n_matches >= 2) return -1;
                        }
                    next_j:;
                    }
                }
            }
        }

        if (n_matches == 0) {
            /* No feasible partner: every valid bijection fails here. */
            return 0;
        }
        /* Unique feasible unused partner is forced in every valid match. */
        grid->mark[match] = grid->mark_gen;
    }

    return 1;
}
