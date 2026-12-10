/*
 * coverage_export: fill delivery service areas with H3 cells and write them
 * out in fixed-size pages, each page compacted before it is stored.
 *
 *   coverage_export [--res N] [--page N] [--regions FILE]
 *
 * Without --regions a built-in set of synthetic service areas is used.
 * Region file format (degrees), one ring per block:
 *   region <name>
 *   outer <n>
 *   lat lng      (n lines)
 *   hole <n>     (optional, any number)
 *   lat lng
 *   end
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "h3api.h"

#define DEG2RAD (M_PI / 180.0)

typedef struct {
    char name[64];
    GeoPolygon poly;
} Region;

static double cpu_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static uint64_t rng_state = 0x2545F4914F6CDD1Dull;
static double frand(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return (rng_state >> 11) * (1.0 / 9007199254740992.0);
}

static void make_ring(GeoLoop *loop, double lat0, double lng0, double radius,
                      int n, double phase, double rough) {
    loop->numVerts = n;
    loop->verts = calloc(n, sizeof(LatLng));
    double coslat = cos(lat0 * DEG2RAD);
    for (int i = 0; i < n; i++) {
        double a = 2 * M_PI * i / n;
        double r = radius * (1 + 0.12 * sin(3 * a + phase) +
                             0.05 * sin(11 * a + 2 * phase) +
                             rough * (frand() - 0.5));
        loop->verts[i].lat = (lat0 + r * sin(a)) * DEG2RAD;
        loop->verts[i].lng = (lng0 + r * cos(a) / coslat) * DEG2RAD;
    }
}

static int builtin_regions(Region **out) {
    static const struct {
        const char *name;
        double lat, lng, radius;
        int verts;
        int hole_verts;
    } spec[] = {
        {"bay-east", 37.80, -122.20, 0.300, 6000, 0},
        {"harbour-north", 59.33, 18.07, 0.380, 4500, 900},
        {"riverside", -33.86, 151.10, 0.260, 7000, 0},
        {"lakeshore", 41.90, -87.70, 0.330, 5200, 1200},
    };
    int n = sizeof(spec) / sizeof(spec[0]);
    Region *r = calloc(n, sizeof(Region));
    for (int i = 0; i < n; i++) {
        snprintf(r[i].name, sizeof(r[i].name), "%s", spec[i].name);
        make_ring(&r[i].poly.geoloop, spec[i].lat, spec[i].lng,
                  spec[i].radius, spec[i].verts, 0.7 * i, 0.03);
        if (spec[i].hole_verts) {
            r[i].poly.numHoles = 1;
            r[i].poly.holes = calloc(1, sizeof(GeoLoop));
            make_ring(&r[i].poly.holes[0], spec[i].lat + 0.2 * spec[i].radius,
                      spec[i].lng - 0.1 * spec[i].radius,
                      0.25 * spec[i].radius, spec[i].hole_verts, 1.3, 0.02);
        }
    }
    *out = r;
    return n;
}

static int read_ring(FILE *f, GeoLoop *loop, int n) {
    loop->numVerts = n;
    loop->verts = calloc(n > 0 ? n : 1, sizeof(LatLng));
    for (int i = 0; i < n; i++) {
        double la, lo;
        if (fscanf(f, "%lf %lf", &la, &lo) != 2) return -1;
        loop->verts[i].lat = la * DEG2RAD;
        loop->verts[i].lng = lo * DEG2RAD;
    }
    return 0;
}

static int file_regions(const char *path, Region **out) {
    FILE *f = fopen(path, "r");
    if (!f) {
        perror(path);
        exit(2);
    }
    int cap = 8, n = 0;
    Region *r = calloc(cap, sizeof(Region));
    char word[64];
    while (fscanf(f, "%63s", word) == 1) {
        if (strcmp(word, "region") == 0) {
            if (n == cap) {
                cap *= 2;
                r = realloc(r, cap * sizeof(Region));
            }
            memset(&r[n], 0, sizeof(Region));
            if (fscanf(f, "%63s", r[n].name) != 1) break;
            n++;
        } else if (strcmp(word, "outer") == 0 || strcmp(word, "hole") == 0) {
            int k;
            if (n == 0 || fscanf(f, "%d", &k) != 1) goto bad;
            GeoPolygon *p = &r[n - 1].poly;
            GeoLoop *loop;
            if (word[0] == 'o') {
                loop = &p->geoloop;
            } else {
                p->holes = realloc(p->holes, (p->numHoles + 1) * sizeof(GeoLoop));
                loop = &p->holes[p->numHoles++];
            }
            if (read_ring(f, loop, k)) goto bad;
        } else if (strcmp(word, "end") != 0) {
            goto bad;
        }
    }
    fclose(f);
    *out = r;
    return n;
bad:
    fprintf(stderr, "%s: malformed region file\n", path);
    exit(2);
}

static int cmp_h3(const void *a, const void *b) {
    H3Index x = *(const H3Index *)a, y = *(const H3Index *)b;
    return x < y ? -1 : x > y;
}

int main(int argc, char **argv) {
    int res = 9;
    int64_t page = 16384;
    const char *regions_path = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--res") && i + 1 < argc)
            res = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--page") && i + 1 < argc)
            page = atoll(argv[++i]);
        else if (!strcmp(argv[i], "--regions") && i + 1 < argc)
            regions_path = argv[++i];
        else {
            fprintf(stderr, "usage: %s [--res N] [--page N] [--regions FILE]\n",
                    argv[0]);
            return 2;
        }
    }
    Region *regions;
    int nreg = regions_path ? file_regions(regions_path, &regions)
                            : builtin_regions(&regions);

    uint64_t checksum = 1469598103934665603ull;
    double fill_total = 0, compact_total = 0;
    int64_t cells_total = 0, stored_total = 0;
    printf("res %d  page %lld cells  regions %d\n", res, (long long)page, nreg);
    for (int r = 0; r < nreg; r++) {
        GeoPolygon *p = &regions[r].poly;
        int64_t sz;
        H3Error e = maxPolygonToCellsSize(p, res, 0, &sz);
        if (e) {
            fprintf(stderr, "%s: maxPolygonToCellsSize error %d\n",
                    regions[r].name, e);
            return 1;
        }
        H3Index *buf = calloc(sz, sizeof(H3Index));
        double t0 = cpu_now();
        e = polygonToCells(p, res, 0, buf);
        double t1 = cpu_now();
        if (e) {
            fprintf(stderr, "%s: polygonToCells error %d\n", regions[r].name, e);
            return 1;
        }
        int64_t n = 0;
        for (int64_t i = 0; i < sz; i++)
            if (buf[i]) buf[n++] = buf[i];
        qsort(buf, n, sizeof(H3Index), cmp_h3);

        int64_t stored = 0, pages = 0;
        H3Index *packed = calloc(page > 0 ? page : 1, sizeof(H3Index));
        double t2 = cpu_now();
        for (int64_t off = 0; off < n; off += page) {
            int64_t m = n - off < page ? n - off : page;
            memset(packed, 0, m * sizeof(H3Index));
            e = compactCells(buf + off, packed, m);
            if (e) {
                fprintf(stderr, "%s: compactCells error %d\n", regions[r].name, e);
                return 1;
            }
            int64_t k = 0;
            for (int64_t i = 0; i < m; i++)
                if (packed[i]) packed[k++] = packed[i];
            qsort(packed, k, sizeof(H3Index), cmp_h3);
            for (int64_t i = 0; i < k; i++) {
                checksum ^= packed[i];
                checksum *= 1099511628211ull;
            }
            stored += k;
            pages++;
        }
        double t3 = cpu_now();
        free(packed);
        free(buf);
        printf("%-14s verts %6d holes %d  cells %7lld  pages %3lld  stored %6lld  "
               "cpu %8.1f ms\n",
               regions[r].name, p->geoloop.numVerts, p->numHoles, (long long)n,
               (long long)pages, (long long)stored, (t3 - t0) * 1e3);
        fill_total += t1 - t0;
        compact_total += t3 - t2;
        cells_total += n;
        stored_total += stored;
    }
    printf("total cells %lld  stored %lld  cpu %.1f ms\n",
           (long long)cells_total, (long long)stored_total,
           (fill_total + compact_total) * 1e3);
    printf("checksum %016llx\n", (unsigned long long)checksum);
    return 0;
}
