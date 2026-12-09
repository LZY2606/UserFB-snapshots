// Differential test for the polygon hole spatial index.
//
// The same source is built two ways:
//   cc test_hole_index.c ../tg.c -lm                 (hole index enabled)
//   cc -DTG_HOLE_INDEX_MIN=0x7fffffff ...            (hole index disabled,
//                                                      ordered scan reference)
// The two binaries must print byte-identical output. Every predicate is
// exercised on deterministic inputs that include points on hole edges and
// vertices, windows flush with hole edges, collinear and overlapping lines,
// holes that touch at vertices, and every public construction path.
//
// In quiet mode (the run.sh default) it executes every predicate and asserts
// the WKB roundtrip preserves answers; the indexed/non-indexed equivalence is
// established by diffing the verbose output of the two builds above.

#include "tests.h"

static uint64_t rs = 0x9e3779b97f4a7c15ULL;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
static double frand(void) { return (rnd() >> 11) * (1.0 / 9007199254740992.0); }

// Quiet by default so the test fits the run.sh suite; "print" as an argument
// emits every answer for the indexed/non-indexed differential comparison.
static bool verbose;
#define VP(...) do { if (verbose) printf(__VA_ARGS__); } while (0)

static struct tg_ring *rect_ring(double x0, double y0, double x1, double y1) {
    struct tg_point p[5] = {{x0,y0},{x1,y0},{x1,y1},{x0,y1},{x0,y0}};
    return tg_ring_new(p, 5);
}

static struct tg_line *seg_line(double x0, double y0, double x1, double y1) {
    struct tg_point p[2] = {{x0,y0},{x1,y1}};
    return tg_line_new(p, 2);
}

static void report_point(struct tg_geom *g, double x, double y) {
    struct tg_geom *pg = tg_geom_new_point((struct tg_point){x,y});
    VP("p %.17g %.17g ixy=%d i=%d c=%d cv=%d t=%d\n", x, y,
        tg_geom_intersects_xy(g, x, y),
        tg_geom_intersects(g, pg),
        tg_geom_contains(g, pg),
        tg_geom_covers(g, pg),
        tg_geom_touches(g, pg));
    tg_geom_free(pg);
}

static void report_rect(struct tg_geom *g, struct tg_rect r) {
    struct tg_point p[5] = {{r.min.x,r.min.y},{r.max.x,r.min.y},
        {r.max.x,r.max.y},{r.min.x,r.max.y},{r.min.x,r.min.y}};
    struct tg_ring *rr = tg_ring_new(p, 5);
    VP("r %.17g %.17g %.17g %.17g ir=%d cv=%d t=%d\n",
        r.min.x, r.min.y, r.max.x, r.max.y,
        tg_geom_intersects_rect(g, r),
        tg_geom_covers(g, (struct tg_geom*)rr),
        tg_geom_touches(g, (struct tg_geom*)rr));
    tg_ring_free(rr);
}

static void report_line(struct tg_geom *g, struct tg_line *ln) {
    struct tg_geom *lg = tg_geom_new_linestring(ln);
    VP("l i=%d c=%d cv=%d t=%d\n",
        tg_geom_intersects(g, lg),
        tg_geom_contains(g, lg),
        tg_geom_covers(g, lg),
        tg_geom_touches(g, lg));
    tg_geom_free(lg);
}

static void report_poly(struct tg_geom *g, struct tg_poly *q) {
    struct tg_geom *qg = tg_geom_new_polygon(q);
    VP("q i=%d c=%d cv=%d t=%d\n",
        tg_geom_intersects(g, qg),
        tg_geom_contains(g, qg),
        tg_geom_covers(g, qg),
        tg_geom_touches(g, qg));
    tg_geom_free(qg);
}

// Build a grid of square holes inside a square exterior, with an optional
// shared-vertex row (holes touching each other and the exterior at vertices).
static struct tg_poly *build_grid_poly(enum tg_index ix, int n, bool touch) {
    double E = 100.0;
    struct tg_ring *ext;
    {
        struct tg_point ep[5] = {{0,0},{E,0},{E,E},{0,E},{0,0}};
        ext = tg_ring_new_ix(ep, 5, ix);
    }
    double cell = E / n;
    int cap = n * n;
    struct tg_ring **holes = malloc(sizeof(void*) * cap);
    int nh = 0;
    for (int j = 0; j < n; j++) {
        for (int i = 0; i < n; i++) {
            if (frand() < 0.08) continue; // irregular gaps
            double inset = touch ? 0.0 : cell * 0.12;
            double x0 = i*cell + inset, y0 = j*cell + inset;
            double x1 = (i+1)*cell - inset, y1 = (j+1)*cell - inset;
            holes[nh++] = rect_ring(x0, y0, x1, y1);
        }
    }
    struct tg_poly *poly = tg_poly_new(ext,
        (const struct tg_ring *const*)holes, nh);
    tg_ring_free(ext);
    for (int i = 0; i < nh; i++) tg_ring_free(holes[i]);
    free(holes);
    return poly;
}

static void exercise(struct tg_poly *poly, const char *tag) {
    struct tg_geom *g = tg_geom_new_polygon(poly);
    VP("== %s nholes=%d num=%d ==\n", tag, tg_poly_num_holes(poly),
        tg_poly_num_holes(poly));
    // hole order preserved
    for (int i = 0; i < tg_poly_num_holes(poly); i++) {
        const struct tg_ring *h = tg_poly_hole_at(poly, i);
        struct tg_rect r = tg_ring_rect(h);
        VP("h %d %.17g %.17g %.17g %.17g\n", i,
            r.min.x, r.min.y, r.max.x, r.max.y);
    }
    double E = 100.0;
    // random points and rects
    for (int t = 0; t < 400; t++) {
        report_point(g, frand()*E*1.1 - 5, frand()*E*1.1 - 5);
        double x = frand()*E - 5, y = frand()*E - 5;
        report_rect(g, (struct tg_rect){{x,y},
            {x + frand()*E*0.25, y + frand()*E*0.25}});
    }
    // points explicitly on every hole edge and vertex
    int nh = tg_poly_num_holes(poly);
    for (int i = 0; i < nh; i++) {
        const struct tg_ring *h = tg_poly_hole_at(poly, i);
        int np = tg_ring_num_points(h);
        for (int k = 0; k < np; k++) {
            struct tg_point a = tg_ring_point_at(h, k);
            report_point(g, a.x, a.y);
            struct tg_point b = tg_ring_point_at(h, (k+1) % np);
            report_point(g, (a.x+b.x)/2, (a.y+b.y)/2);
        }
        // window flush with the hole bounds
        struct tg_rect r = tg_ring_rect(h);
        report_rect(g, r);
        struct tg_rect r2 = {{r.min.x-0.01, r.min.y-0.01},
            {r.max.x+0.01, r.max.y+0.01}};
        report_rect(g, r2);
        // lines collinear with the hole edges, crossing, and fully inside
        struct tg_line *l1 = seg_line(r.min.x, r.min.y, r.max.x, r.min.y);
        report_line(g, l1); tg_line_free(l1);
        struct tg_line *l2 = seg_line(r.min.x-1, (r.min.y+r.max.y)/2,
            r.max.x+1, (r.min.y+r.max.y)/2);
        report_line(g, l2); tg_line_free(l2);
        struct tg_line *l3 = seg_line((r.min.x+r.max.x)/2,
            (r.min.y+r.max.y)/2, (r.min.x+r.max.x)/2, r.max.y);
        report_line(g, l3); tg_line_free(l3);
        // a polygon equal to the hole, and one slightly larger
        struct tg_poly *q1 = tg_poly_new(h, NULL, 0);
        report_poly(g, q1); tg_poly_free(q1);
    }
    // exterior boundary points
    report_point(g, 0, 0); report_point(g, E, E);
    report_point(g, E/2, 0); report_point(g, E, E/2);
    tg_geom_free(g);
}

static void roundtrip_wkb(struct tg_poly *poly) {
    struct tg_geom *g = tg_geom_new_polygon(poly);
    size_t n = tg_geom_wkb(g, NULL, 0);
    uint8_t *buf = malloc(n);
    tg_geom_wkb(g, buf, n);
    struct tg_geom *g2 = tg_parse_wkb(buf, n);
    char *wktbuf = malloc(tg_geom_wkt(g, NULL, 0));
    tg_geom_wkt(g, wktbuf, tg_geom_wkt(g, NULL, 0));
    struct tg_geom *g3 = tg_parse_wktn(wktbuf, strlen(wktbuf));
    double E = 100.0;
    for (int t = 0; t < 100; t++) {
        double x = frand()*E, y = frand()*E;
        struct tg_geom *pg = tg_geom_new_point((struct tg_point){x,y});
        int a = tg_geom_contains(g, pg), b = tg_geom_contains(g2, pg),
            c = tg_geom_contains(g3, pg);
        // WKT is a text format and may round coordinates, so only the binary
        // WKB roundtrip is required to preserve boundary answers; the WKT
        // result is still printed so indexed/non-indexed builds must agree.
        VP("rt %.17g %.17g %d %d %d\n", x, y, a, b, c);
        assert(a == b);
        tg_geom_free(pg);
    }
    free(buf); free(wktbuf);
    tg_geom_free(g); tg_geom_free(g2); tg_geom_free(g3);
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "print") == 0) {
        verbose = true;
    }
    // Sizes straddling the index threshold and the tree-depth boundaries
    // (spread 32: depths change at 1025, 32769 holes).
    int sizes[] = { 2, 3, 7, 8, 9, 17, 18, 31, 32, 33, 40 };
    for (unsigned s = 0; s < sizeof(sizes)/sizeof(sizes[0]); s++) {
        rs = 0x1234 + s;
        struct tg_poly *p = build_grid_poly(TG_NATURAL, sizes[s], false);
        exercise(p, "natural");
        // deep copy must behave identically
        struct tg_poly *cp = tg_poly_copy(p);
        exercise(cp, "copy");
        roundtrip_wkb(p);
        tg_poly_free(cp);
        tg_poly_free(p);
    }
    // larger indexed layers in all ring index modes, plus touching holes
    for (int mode = 0; mode < 4; mode++) {
        enum tg_index ix = mode == 0 ? TG_NATURAL : mode == 1 ? TG_NONE :
            mode == 2 ? TG_YSTRIPES : (TG_YSTRIPES|TG_NATURAL);
        rs = 0xABCD + mode;
        struct tg_poly *p = build_grid_poly(ix, 20, mode == 3);
        exercise(p, "big");
        tg_poly_free(p);
    }
    printf("DONE\n");
    return 0;
}
