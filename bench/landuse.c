// Land-use layer lookup benchmark.
//
// Builds one polygon shaped like a city land-use boundary: a long, wiggly
// exterior ring with tens of thousands of parcels cut out as holes. Then runs
// point lookups and small window lookups against it, the way the tile and
// geofence services do.
//
//   make -C bench run
//   ./bench/landuse [holes] [exterior_points]

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <sys/resource.h>
#include "tg.h"

static uint64_t rs = 88172645463325252ULL;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
static double frand(void) { return (rnd() >> 11) * (1.0 / 9007199254740992.0); }
static int irand(int n) { return (int)(rnd() % (uint64_t)n); }

static double cpu_us(void) {
    struct rusage ru; getrusage(RUSAGE_SELF, &ru);
    return ru.ru_utime.tv_sec * 1e6 + ru.ru_utime.tv_usec +
        ru.ru_stime.tv_sec * 1e6 + ru.ru_stime.tv_usec;
}

int main(int argc, char **argv) {
    int target_holes = argc > 1 ? atoi(argv[1]) : 20000;
    int next = argc > 2 ? atoi(argv[2]) : 30000;
    double cx = 113.2644361, cy = 23.1291658, R = 0.09;

    struct tg_point *pts = malloc(sizeof(*pts) * (next + 1));
    for (int i = 0; i < next; i++) {
        double t = 2 * M_PI * i / next;
        double r = R * (1 + 0.03 * sin(31 * t) + 0.01 * sin(97 * t) +
            0.004 * (frand() - 0.5));
        pts[i] = (struct tg_point){cx + r * cos(t), cy + r * sin(t)};
    }
    pts[next] = pts[0];
    struct tg_ring *ext = tg_ring_new(pts, next + 1);

    double Rin = R * 0.9;
    double g = sqrt(M_PI * Rin * Rin * 0.78 / target_holes);
    int n = (int)(2 * Rin / g) + 1;
    struct tg_ring **holes = malloc(sizeof(void*) * n * n);
    struct tg_rect *hr = malloc(sizeof(struct tg_rect) * n * n);
    int nholes = 0;
    struct tg_point hp[200];
    for (int j = 0; j < n; j++) {
        for (int i = 0; i < n; i++) {
            double x0 = cx - Rin + i * g, y0 = cy - Rin + j * g;
            double dx = fmax(fabs(x0 - cx), fabs(x0 + g - cx));
            double dy = fmax(fabs(y0 - cy), fabs(y0 + g - cy));
            if (dx * dx + dy * dy > Rin * Rin || frand() < 0.1) continue;
            int k = 0;
            if (frand() < 0.97) {
                double a = x0 + g * 0.15, b = x0 + g * 0.85;
                double c = y0 + g * 0.15, d = y0 + g * 0.85;
                hp[k++] = (struct tg_point){a, c};
                hp[k++] = (struct tg_point){(a + b) / 2, c};
                hp[k++] = (struct tg_point){b, c};
                hp[k++] = (struct tg_point){b, d};
                hp[k++] = (struct tg_point){a, d};
            } else {
                int m = 40 + irand(60);
                for (int e = 0; e < m; e++) {
                    double t = 2 * M_PI * e / m, r = g * (0.2 + 0.2 * frand());
                    hp[k++] = (struct tg_point){x0 + g / 2 + r * cos(t), y0 + g / 2 + r * sin(t)};
                }
            }
            hp[k++] = hp[0];
            hr[nholes] = (struct tg_rect){hp[0], hp[0]};
            for (int e = 1; e < k; e++) hr[nholes] = tg_rect_expand_point(hr[nholes], hp[e]);
            holes[nholes++] = tg_ring_new(hp, k);
        }
    }
    double t0 = cpu_us();
    struct tg_poly *poly = tg_poly_new(ext, (const struct tg_ring *const*)holes, nholes);
    struct tg_geom *geom = tg_geom_new_polygon(poly);
    double tbuild = cpu_us() - t0;

    // point lookups: random positions, parcel corners and edges, parcel centers
    int NP = 4000;
    int phits = 0, pin = 0;
    t0 = cpu_us();
    for (int i = 0; i < NP; i++) {
        struct tg_point p;
        int h = irand(nholes), t = irand(10);
        if (t < 5) p = (struct tg_point){cx - R + 2 * R * frand(), cy - R + 2 * R * frand()};
        else if (t < 7) p = hr[h].min;
        else if (t < 8) p = (struct tg_point){(hr[h].min.x + hr[h].max.x) / 2, hr[h].min.y};
        else p = tg_rect_center(hr[h]);
        struct tg_geom *pg = tg_geom_new_point(p);
        phits += tg_geom_intersects_xy(geom, p.x, p.y);
        pin += tg_geom_contains(geom, pg);
        tg_geom_free(pg);
    }
    double tp = cpu_us() - t0;

    // window lookups: map-tile sized boxes, some exactly a parcel
    int NW = 1000;
    int whits = 0, wcov = 0;
    t0 = cpu_us();
    for (int i = 0; i < NW; i++) {
        struct tg_rect r;
        if (irand(2)) {
            double x = cx - R + 2 * R * frand(), y = cy - R + 2 * R * frand();
            r = (struct tg_rect){{x, y}, {x + g * frand(), y + g * frand()}};
        } else {
            r = hr[irand(nholes)];
        }
        struct tg_point rp[5] = {{r.min.x, r.min.y}, {r.max.x, r.min.y},
            {r.max.x, r.max.y}, {r.min.x, r.max.y}, {r.min.x, r.min.y}};
        struct tg_ring *rr = tg_ring_new(rp, 5);
        whits += tg_geom_intersects_rect(geom, r);
        wcov += tg_geom_covers(geom, (struct tg_geom*)rr);
        tg_ring_free(rr);
    }
    double tw = cpu_us() - t0;

    printf("polygon: exterior=%d points, holes=%d, memsize=%zu bytes, build=%.1f ms\n",
        next, nholes, tg_geom_memsize(geom), tbuild / 1000);
    printf("points:  %d lookups, intersects=%d contains=%d, %.2f us/lookup (cpu)\n",
        NP, phits, pin, tp / NP);
    printf("windows: %d lookups, intersects=%d covers=%d, %.2f us/lookup (cpu)\n",
        NW, whits, wcov, tw / NW);

    tg_geom_free(geom);
    tg_poly_free(poly);
    tg_ring_free(ext);
    for (int i = 0; i < nholes; i++) tg_ring_free(holes[i]);
    free(holes); free(hr); free(pts);
    return 0;
}
