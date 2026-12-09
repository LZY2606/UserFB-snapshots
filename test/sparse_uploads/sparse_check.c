/* Loads every variable of the given MAT files the way our import service does:
 * sparse variables (also inside structs/cells) are expanded column by column
 * into a dense buffer using the CSC arrays (ir/jc/data) returned by matio.
 * Built with WITH_HEAPSTAT it only reads and reports the peak heap used
 * while reading each file.
 *
 *   sparse_check file.mat ...
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "matio.h"

#ifdef WITH_HEAPSTAT
size_t heapstat_current(void);
size_t heapstat_peak(void);
void heapstat_reset_peak(void);
#endif

static size_t n_sparse;

static void expand(const matvar_t *v)
{
    const mat_sparse_t *s = (const mat_sparse_t *)v->data;
    size_t nrows = v->dims[0], ncols = v->dims[1], j, k, es = Mat_SizeOf(v->data_type);
    unsigned char *dense;
    const unsigned char *vals;

    if ( s == NULL || s->jc == NULL )
        return;
    n_sparse++;
#ifdef WITH_HEAPSTAT
    /* heap figures cover reading only, not our own expansion */
    (void)nrows;
    (void)ncols;
    (void)j;
    (void)k;
    (void)es;
    (void)dense;
    (void)vals;
    return;
#endif
    if ( nrows * ncols > (1u << 22) ) /* too large to expand in this tool */
        return;
    dense = (unsigned char *)calloc(nrows * ncols + 1, es);
    vals = (const unsigned char *)(v->isComplex ? ((mat_complex_split_t *)s->data)->Re : s->data);
    for ( j = 0; j < ncols; j++ )
        for ( k = s->jc[j]; k < s->jc[j + 1]; k++ )
            memcpy(dense + (j * nrows + s->ir[k]) * es, vals + k * es, es);
    free(dense);
}

static void walk(const matvar_t *v, int depth)
{
    size_t n = 1, i;
    int d;
    if ( v == NULL || depth > 8 )
        return;
    if ( v->class_type == MAT_C_SPARSE ) {
        expand(v);
        return;
    }
    if ( v->class_type != MAT_C_STRUCT && v->class_type != MAT_C_CELL )
        return;
    for ( d = 0; d < v->rank; d++ )
        n *= v->dims[d];
    if ( v->class_type == MAT_C_STRUCT )
        n *= Mat_VarGetNumberOfFields((matvar_t *)v);
    if ( v->data == NULL )
        return;
    for ( i = 0; i < n; i++ )
        walk(((matvar_t **)v->data)[i], depth + 1);
}

int main(int argc, char **argv)
{
    int a;
    for ( a = 1; a < argc; a++ ) {
        mat_t *mat;
        matvar_t *v;
        int nvars = 0;
        const char *base = strrchr(argv[a], '/');
#ifdef WITH_HEAPSTAT
        size_t start = heapstat_current();
        heapstat_reset_peak();
#endif
        base = base ? base + 1 : argv[a];
        n_sparse = 0;
        mat = Mat_Open(argv[a], MAT_ACC_RDONLY);
        if ( mat == NULL ) {
            printf("%-26s cannot open\n", base);
            continue;
        }
        while ( (v = Mat_VarReadNext(mat)) != NULL ) {
            nvars++;
            walk(v, 0);
            Mat_VarFree(v);
        }
        Mat_Close(mat);
#ifdef WITH_HEAPSTAT
        printf("%-26s vars=%d sparse=%zu  peak heap %.1f MiB\n", base, nvars, n_sparse,
               (heapstat_peak() - start) / 1048576.0);
#else
        printf("%-26s vars=%d sparse=%zu\n", base, nvars, n_sparse);
#endif
        fflush(stdout);
    }
    return 0;
}
