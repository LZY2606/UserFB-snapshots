/* Fuzz-style verifier: reads a MAT file the same way the import service does
 * and, for every sparse variable that is read successfully (including nested
 * struct/cell ones), asserts the full CSC contract directly. Exits non-zero on
 * any contract violation so a corpus can be swept for silent corruption. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "matio.h"

static int failures;

static void check_sparse(const matvar_t *v, const char *path)
{
    const mat_sparse_t *s = (const mat_sparse_t *)v->data;
    size_t nrows = v->dims[0], ncols = v->dims[1], j, k;
    char buf[256];
    snprintf(buf, sizeof(buf), "%s/%s", path, v->name ? v->name : "?");
    if ( s == NULL || s->jc == NULL ) {
        printf("CONTRACT %s: null sparse/jc\n", buf);
        failures++;
        return;
    }
    if ( s->njc != ncols + 1 ) {
        printf("CONTRACT %s: njc=%u != ncols+1=%zu\n", buf, s->njc, ncols + 1);
        failures++;
    }
    if ( s->jc[0] != 0 ) {
        printf("CONTRACT %s: jc[0]=%u != 0\n", buf, s->jc[0]);
        failures++;
    }
    for ( j = 1; j < (size_t)s->njc; j++ ) {
        if ( s->jc[j] < s->jc[j - 1] ) {
            printf("CONTRACT %s: jc non-monotonic at %zu\n", buf, j);
            failures++;
            break;
        }
    }
    {
        mat_uint32_t nnz = s->jc[s->njc - 1];
        if ( nnz > s->nir ) {
            printf("CONTRACT %s: nnz=%u > nir=%u\n", buf, nnz, s->nir);
            failures++;
        }
        if ( nnz > s->ndata ) {
            printf("CONTRACT %s: nnz=%u > ndata=%u\n", buf, nnz, s->ndata);
            failures++;
        }
        for ( k = 0; k < nnz; k++ ) {
            if ( s->ir[k] >= nrows ) {
                printf("CONTRACT %s: ir[%zu]=%u >= nrows=%zu\n", buf, k, s->ir[k], nrows);
                failures++;
                break;
            }
        }
    }
}

static void walk(const matvar_t *v, const char *path)
{
    size_t n = 1, i;
    int d;
    if ( v == NULL )
        return;
    if ( v->class_type == MAT_C_SPARSE ) {
        check_sparse(v, path);
        return;
    }
    if ( v->class_type != MAT_C_STRUCT && v->class_type != MAT_C_CELL || v->data == NULL )
        return;
    for ( d = 0; d < v->rank; d++ )
        n *= v->dims[d];
    if ( v->class_type == MAT_C_STRUCT )
        n *= Mat_VarGetNumberOfFields((matvar_t *)v);
    for ( i = 0; i < n; i++ )
        walk(((matvar_t **)v->data)[i], path);
}

int main(int argc, char **argv)
{
    int a;
    for ( a = 1; a < argc; a++ ) {
        mat_t *mat = Mat_Open(argv[a], MAT_ACC_RDONLY);
        matvar_t *v;
        if ( mat == NULL )
            continue;
        while ( (v = Mat_VarReadNext(mat)) != NULL ) {
            walk(v, argv[a]);
            Mat_VarFree(v);
        }
        Mat_Close(mat);
    }
    if ( failures ) {
        printf("TOTAL CONTRACT FAILURES: %d\n", failures);
        return 2;
    }
    return 0;
}
