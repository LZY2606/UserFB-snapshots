/* Dump the full SpglibDataset of one or more cell files in a stable textual
 * form, so two library builds can be diffed field by field.
 *
 * Cell file format matches spgbench.c.
 */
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
    for (i = 0; i < *n; i++) {
        if (fscanf(fp, "%d %lf %lf %lf", &(*types)[i], &(*pos)[i][0],
                   &(*pos)[i][1], &(*pos)[i][2]) != 4)
            goto bad;
    }
    fclose(fp);
    return 1;
bad:
    fclose(fp);
    return 0;
}

static void dump_mat3(char const *label, double const m[3][3]) {
    int i, j;
    printf("%s\n", label);
    for (i = 0; i < 3; i++) {
        for (j = 0; j < 3; j++) printf(" %.17g", m[i][j]);
        printf("\n");
    }
}

int main(int argc, char **argv) {
    int a, i, j;
    if (argc < 2) {
        fprintf(stderr, "usage: spgdump cell [cell ...]\n");
        return 2;
    }
    for (a = 1; a < argc; a++) {
        double lattice[3][3], symprec;
        double(*pos)[3] = NULL;
        int *types = NULL, n;
        SpglibDataset *ds;
        if (!read_cell(argv[a], lattice, &pos, &types, &n, &symprec)) {
            fprintf(stderr, "cannot read %s\n", argv[a]);
            return 1;
        }
        printf("==== %s n=%d symprec=%.17g\n", argv[a], n, symprec);
        ds = spg_get_dataset(lattice, pos, types, n, symprec);
        if (ds == NULL) {
            printf("DATASET_NULL error=%d (%s)\n", spg_get_error_code(),
                   spg_get_error_message(spg_get_error_code()));
            free(pos);
            free(types);
            continue;
        }
        printf("spacegroup_number=%d\n", ds->spacegroup_number);
        printf("hall_number=%d\n", ds->hall_number);
        printf("international_symbol=%s\n", ds->international_symbol);
        printf("hall_symbol=%s\n", ds->hall_symbol);
        printf("choice=%s\n", ds->choice);
        dump_mat3("transformation_matrix", ds->transformation_matrix);
        dump_mat3("origin_shift", (double const[3][3]){
                     {ds->origin_shift[0], 0, 0},
                     {ds->origin_shift[1], 0, 0},
                     {ds->origin_shift[2], 0, 0}});
        printf("n_operations=%d\n", ds->n_operations);
        for (i = 0; i < ds->n_operations; i++) {
            printf("op[%d] rot=", i);
            for (j = 0; j < 9; j++)
                printf("%d ", ds->rotations[i][j / 3][j % 3]);
            printf(" trans=");
            for (j = 0; j < 3; j++)
                printf("%.17g ", ds->translations[i][j]);
            printf("\n");
        }
        printf("n_atoms=%d\n", ds->n_atoms);
        printf("wyckoffs=");
        for (i = 0; i < ds->n_atoms; i++) printf("%d ", ds->wyckoffs[i]);
        printf("\n");
        printf("site_symmetry_symbols=");
        for (i = 0; i < ds->n_atoms; i++)
            printf("%s ", ds->site_symmetry_symbols[i]);
        printf("\n");
        printf("equivalent_atoms=");
        for (i = 0; i < ds->n_atoms; i++)
            printf("%d ", ds->equivalent_atoms[i]);
        printf("\n");
        printf("crystallographic_orbits=");
        for (i = 0; i < ds->n_atoms; i++)
            printf("%d ", ds->crystallographic_orbits[i]);
        printf("\n");
        dump_mat3("primitive_lattice", ds->primitive_lattice);
        printf("mapping_to_primitive=");
        for (i = 0; i < ds->n_atoms; i++)
            printf("%d ", ds->mapping_to_primitive[i]);
        printf("\n");
        printf("n_std_atoms=%d\n", ds->n_std_atoms);
        dump_mat3("std_lattice", ds->std_lattice);
        printf("std_types=");
        for (i = 0; i < ds->n_std_atoms; i++)
            printf("%d ", ds->std_types[i]);
        printf("\n");
        printf("std_positions=\n");
        for (i = 0; i < ds->n_std_atoms; i++)
            printf(" %.17g %.17g %.17g\n", ds->std_positions[i][0],
                   ds->std_positions[i][1], ds->std_positions[i][2]);
        printf("std_mapping_to_primitive=");
        for (i = 0; i < ds->n_std_atoms; i++)
            printf("%d ", ds->std_mapping_to_primitive[i]);
        printf("\n");
        dump_mat3("std_rotation_matrix", ds->std_rotation_matrix);
        printf("pointgroup_symbol=%s\n", ds->pointgroup_symbol);
        spg_free_dataset(ds);
        free(pos);
        free(types);
    }
    return 0;
}
