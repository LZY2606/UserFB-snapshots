/* Dump layer datasets (all three aperiodic axes) for diffing two builds. */
#include <stdio.h>
#include <stdlib.h>

#include "spglib.h"

static int read_cell(char const *path, double lattice[3][3],
                     double (**pos)[3], int **types, int *n,
                     double *symprec) {
    FILE *fp = fopen(path, "r");
    double rows[3][3];
    int i, j;
    if (fp == NULL) return 0;
    if (fscanf(fp, "%lf", symprec) != 1) goto bad;
    for (i = 0; i < 3; i++)
        for (j = 0; j < 3; j++)
            if (fscanf(fp, "%lf", &rows[i][j]) != 1) goto bad;
    for (i = 0; i < 3; i++)
        for (j = 0; j < 3; j++) lattice[i][j] = rows[j][i];
    if (fscanf(fp, "%d", n) != 1 || *n <= 0) goto bad;
    *pos = malloc(sizeof(double[3]) * (size_t)*n);
    *types = malloc(sizeof(int) * (size_t)*n);
    for (i = 0; i < *n; i++)
        if (fscanf(fp, "%d %lf %lf %lf", &(*types)[i], &(*pos)[i][0],
                   &(*pos)[i][1], &(*pos)[i][2]) != 4)
            goto bad;
    fclose(fp);
    return 1;
bad:
    fclose(fp);
    return 0;
}

int main(int argc, char **argv) {
    int a, ax;
    if (argc < 2) return 2;
    for (a = 1; a < argc; a++) {
        double lattice[3][3], symprec;
        double(*pos)[3] = NULL;
        int *types = NULL, n, i;
        if (!read_cell(argv[a], lattice, &pos, &types, &n, &symprec)) {
            fprintf(stderr, "cannot read %s\n", argv[a]);
            return 1;
        }
        for (ax = 0; ax < 3; ax++) {
            SpglibDataset *ds = spg_get_layer_dataset(
                lattice, pos, types, n, ax, symprec);
            printf("==== %s axis=%d\n", argv[a], ax);
            if (ds == NULL) {
                printf("DATASET_NULL error=%d\n", spg_get_error_code());
                continue;
            }
            printf("sg=%d hall=%d sym=%s nops=%d\n", ds->spacegroup_number,
                   ds->hall_number, ds->international_symbol,
                   ds->n_operations);
            for (i = 0; i < ds->n_operations; i++) {
                int j;
                printf("op[%d] rot=", i);
                for (j = 0; j < 9; j++)
                    printf("%d ", ds->rotations[i][j / 3][j % 3]);
                printf(" trans=");
                for (j = 0; j < 3; j++)
                    printf("%.17g ", ds->translations[i][j]);
                printf("\n");
            }
            printf("equiv=");
            for (i = 0; i < ds->n_atoms; i++)
                printf("%d ", ds->equivalent_atoms[i]);
            printf("\n");
            spg_free_dataset(ds);
        }
        free(pos);
        free(types);
    }
    return 0;
}
