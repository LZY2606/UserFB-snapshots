/* Dumps the full public sparse structure of every variable in a MAT file,
 * including nested struct/cell sparse variables, so the output of two matio
 * builds can be compared byte for byte. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "matio.h"

static void dump_numeric(const void *p, enum matio_types t, size_t k)
{
    switch ( t ) {
        case MAT_T_DOUBLE:
            printf("%.17g", ((const double *)p)[k]);
            break;
        case MAT_T_SINGLE:
            printf("%.9g", ((const float *)p)[k]);
            break;
        case MAT_T_INT32:
            printf("%d", ((const mat_int32_t *)p)[k]);
            break;
        case MAT_T_UINT32:
            printf("%u", ((const mat_uint32_t *)p)[k]);
            break;
        case MAT_T_INT16:
            printf("%d", ((const mat_int16_t *)p)[k]);
            break;
        case MAT_T_UINT16:
            printf("%u", ((const mat_uint16_t *)p)[k]);
            break;
        case MAT_T_INT8:
            printf("%d", ((const mat_int8_t *)p)[k]);
            break;
        case MAT_T_UINT8:
            printf("%u", ((const mat_uint8_t *)p)[k]);
            break;
        default:
            printf("?");
    }
}

static void dump_sparse(const matvar_t *v, const char *path)
{
    const mat_sparse_t *s = (const mat_sparse_t *)v->data;
    size_t k;
    const void *re = s->data, *im = NULL;
    printf("SPARSE %s dtype=%d complex=%d logical=%d rank=%d dims=", path, v->data_type,
           v->isComplex, v->isLogical, v->rank);
    for ( k = 0; k < (size_t)v->rank; k++ )
        printf("%s%zu", k ? "x" : "", v->dims[k]);
    printf("\n");
    printf("  nzmax=%u nir=%u njc=%u ndata=%u\n", s->nzmax, s->nir, s->njc, s->ndata);
    printf("  ir=");
    for ( k = 0; k < s->nir; k++ )
        printf("%s%u", k ? "," : "", s->ir[k]);
    printf("\n");
    printf("  jc=");
    for ( k = 0; k < s->njc; k++ )
        printf("%s%u", k ? "," : "", s->jc[k]);
    printf("\n");
    if ( v->isComplex ) {
        const mat_complex_split_t *c = (const mat_complex_split_t *)s->data;
        re = c->Re;
        im = c->Im;
    }
    printf("  data=");
    for ( k = 0; k < s->ndata; k++ ) {
        if ( k )
            printf(",");
        dump_numeric(re, v->data_type, k);
    }
    printf("\n");
    if ( im ) {
        printf("  imag=");
        for ( k = 0; k < s->ndata; k++ ) {
            if ( k )
                printf(",");
            dump_numeric(im, v->data_type, k);
        }
        printf("\n");
    }
}

static void walk(const matvar_t *v, const char *path)
{
    size_t n = 1, i;
    int d;
    char child[512];
    if ( v == NULL )
        return;
    if ( v->class_type == MAT_C_SPARSE ) {
        dump_sparse(v, path);
        return;
    }
    if ( v->class_type != MAT_C_STRUCT && v->class_type != MAT_C_CELL || v->data == NULL )
        return;
    for ( d = 0; d < v->rank; d++ )
        n *= v->dims[d];
    if ( v->class_type == MAT_C_STRUCT )
        n *= Mat_VarGetNumberOfFields((matvar_t *)v);
    for ( i = 0; i < n; i++ ) {
        snprintf(child, sizeof(child), "%s[%zu]", path, i);
        walk(((matvar_t **)v->data)[i], child);
    }
}

int main(int argc, char **argv)
{
    int a;
    for ( a = 1; a < argc; a++ ) {
        mat_t *mat = Mat_Open(argv[a], MAT_ACC_RDONLY);
        matvar_t *v;
        if ( mat == NULL ) {
            printf("OPENFAIL %s\n", argv[a]);
            continue;
        }
        printf("FILE %s ver=%d\n", argv[a], Mat_GetVersion(mat));
        while ( (v = Mat_VarReadNext(mat)) != NULL ) {
            walk(v, v->name ? v->name : "(unnamed)");
            Mat_VarFree(v);
        }
        Mat_Close(mat);
    }
    return 0;
}
