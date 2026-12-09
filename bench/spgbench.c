/* Run spg_get_dataset on one or more cell files and report CPU time.
 *
 * Cell file format (whitespace separated):
 *   symprec
 *   a1x a1y a1z      <- lattice vectors as rows, Angstrom
 *   a2x a2y a2z
 *   a3x a3y a3z
 *   natoms
 *   type x y z       <- fractional coordinates, natoms lines
 */
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>

#include "spglib.h"

static double cpu_seconds(void) {
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    return ru.ru_utime.tv_sec + ru.ru_utime.tv_usec * 1e-6 +
           ru.ru_stime.tv_sec + ru.ru_stime.tv_usec * 1e-6;
}

static int read_cell(char const *path, double lattice[3][3], double (**pos)[3],
                     int **types, int *n, double *symprec) {
    FILE *fp = fopen(path, "r");
    double rows[3][3];
    int i, j;
    if (fp == NULL) return 0;
    if (fscanf(fp, "%lf", symprec) != 1) goto bad;
    for (i = 0; i < 3; i++)
        for (j = 0; j < 3; j++)
            if (fscanf(fp, "%lf", &rows[i][j]) != 1) goto bad;
    /* spglib wants lattice vectors as columns */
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

int main(int argc, char **argv) {
    int a, reps = 1, first = 1;
    double total = 0.0;
    if (argc > 2 && argv[1][0] == '-' && argv[1][1] == 'r') {
        reps = atoi(argv[2]);
        first = 3;
    }
    if (first >= argc) {
        fprintf(stderr, "usage: spgbench [-r reps] cell [cell ...]\n");
        return 2;
    }
    for (a = first; a < argc; a++) {
        double lattice[3][3], symprec, t0, dt;
        double(*pos)[3] = NULL;
        int *types = NULL, n, r;
        SpglibDataset *ds = NULL;
        if (!read_cell(argv[a], lattice, &pos, &types, &n, &symprec)) {
            fprintf(stderr, "cannot read %s\n", argv[a]);
            return 1;
        }
        t0 = cpu_seconds();
        for (r = 0; r < reps; r++) {
            if (ds) spg_free_dataset(ds);
            ds = spg_get_dataset(lattice, pos, types, n, symprec);
        }
        dt = (cpu_seconds() - t0) / reps;
        total += dt;
        if (ds == NULL) {
            printf("%-28s atoms=%-5d dataset=NULL (%s) cpu=%.3fs\n", argv[a],
                   n, spg_get_error_message(spg_get_error_code()), dt);
        } else {
            printf("%-28s atoms=%-5d sg=%-3d %-10s hall=%-3d ops=%-6d cpu=%.3fs\n",
                   argv[a], n, ds->spacegroup_number,
                   ds->international_symbol, ds->hall_number,
                   ds->n_operations, dt);
            spg_free_dataset(ds);
        }
        free(pos);
        free(types);
    }
    printf("total cpu=%.3fs\n", total);
    return 0;
}
