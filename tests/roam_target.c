// Target tests for the persistent ROAM heightfield renderer.
// Registered through task_cases/task_case_count; task_support/driver.c
// provides main().
#include "terrain/roam.h"
#include "task_support/check.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- */
/* Shared helpers                                                    */
/* ---------------------------------------------------------------- */

// Orthographic world->clip used by the API probe:
// clip = (2x-1, 2z-1, y, 1). Heights map straight to depth.
static void mat_ortho(double *m)
{
    memset(m, 0, 16*sizeof(*m));
    m[0] = 2; m[3] = -1;
    m[6] = 2; m[7] = -1;
    m[9] = 1;
    m[15] = 1;
}

// Sheared view where heights displace the screen position (so the error
// metric actually reacts to terrain), scaled by s to emulate near/far.
// clip = (s*(2x-1-y), s*(2z-1-y/2), y/2, 1)
static void mat_shear(double *m, double s)
{
    memset(m, 0, 16*sizeof(*m));
    m[0] = 2*s; m[1] = -s;   m[3] = -s;
    m[4] = -0.5*s; m[6] = 2*s; m[7] = -s;
    m[9] = 0.5;
    m[15] = 1;
}

static int point_in_leaf(const Olivec_RoamLeaf *l, double px, double py)
{
    double x[3], y[3];
    for (int i = 0; i < 3; ++i) { x[i] = l->x[i]; y[i] = l->y[i]; }
    double d1 = (x[1]-x[0])*(py-y[0]) - (y[1]-y[0])*(px-x[0]);
    double d2 = (x[2]-x[1])*(py-y[1]) - (y[2]-y[1])*(px-x[1]);
    double d3 = (x[0]-x[2])*(py-y[2]) - (y[0]-y[2])*(px-x[2]);
    int neg = (d1 < 0) || (d2 < 0) || (d3 < 0);
    int pos = (d1 > 0) || (d2 > 0) || (d3 > 0);
    return !(neg && pos);
}

static int on_open_segment(unsigned px, unsigned py,
                           unsigned ax, unsigned ay, unsigned bx, unsigned by)
{
    long long cross = ((long long)bx - ax)*((long long)py - ay)
                    - ((long long)by - ay)*((long long)px - ax);
    if (cross != 0) return 0;
    if ((px == ax && py == ay) || (px == bx && py == by)) return 0;
    unsigned lx = ax < bx ? ax : bx, hx = ax < bx ? bx : ax;
    unsigned ly = ay < by ? ay : by, hy = ay < by ? by : ay;
    return px >= lx && px <= hx && py >= ly && py <= hy;
}

// Independent structural validation of the published leaf mesh: stable
// unique IDs, right-isosceles leaves, exact coverage of the square, no
// duplicate faces, no T-junctions, no ancestor/descendant leaf pairs.
static int check_mesh(const Olivec_Roam *r, unsigned side)
{
    size_t n = olivec_roam_mesh(r, NULL, 0);
    TASK_CHECK(n >= 2);
    Olivec_RoamLeaf *l = (Olivec_RoamLeaf *)malloc(n*sizeof(*l));
    TASK_CHECK(l != NULL);
    TASK_CHECK(olivec_roam_mesh(r, l, n) == n);

    long long area2 = 0;
    for (size_t i = 0; i < n; ++i) {
        TASK_CHECK(l[i].id != 0);
        if (i > 0) TASK_CHECK(l[i].id > l[i-1].id); // ascending, hence unique
        // No other leaf may be an ancestor of this one in the tree.
        for (size_t j = 0; j < n; ++j) {
            if (i == j) continue;
            uint64_t up = l[j].id;
            while (up > l[i].id) up >>= 1;
            TASK_CHECK(up != l[i].id);
        }
        long long ux = (long long)l[i].x[1] - l[i].x[0];
        long long uy = (long long)l[i].y[1] - l[i].y[0];
        long long vx = (long long)l[i].x[2] - l[i].x[0];
        long long vy = (long long)l[i].y[2] - l[i].y[0];
        TASK_CHECK(ux*ux + uy*uy == vx*vx + vy*vy); // equal legs
        TASK_CHECK(ux*vx + uy*vy == 0);             // right angle at apex
        TASK_CHECK(ux*ux + uy*uy > 0);
        area2 += llabs(ux*vy - uy*vx);              // twice the area
        for (int v = 0; v < 3; ++v) {
            TASK_CHECK(l[i].x[v] < side);
            TASK_CHECK(l[i].y[v] < side);
        }
    }
    long long span = (long long)side - 1;
    TASK_CHECK(area2 == 2*span*span); // exact total coverage

    // Point sampling: every interior sample belongs to exactly one leaf.
    for (unsigned j = 0; j + 1 < side; ++j) {
        for (unsigned i = 0; i + 1 < side; ++i) {
            double px = i + 0.125, py = j + 0.375;
            int cnt = 0;
            for (size_t t = 0; t < n; ++t) cnt += point_in_leaf(&l[t], px, py);
            TASK_CHECK(cnt == 1);
        }
    }

    // No T-junctions: no vertex of one leaf strictly on an edge of another.
    for (size_t a = 0; a < n; ++a) {
        for (size_t b = 0; b < n; ++b) {
            if (a == b) continue;
            for (int v = 0; v < 3; ++v) {
                for (int e = 0; e < 3; ++e) {
                    int e2 = (e + 1)%3;
                    TASK_CHECK(!on_open_segment(l[b].x[v], l[b].y[v],
                                                l[a].x[e], l[a].y[e],
                                                l[a].x[e2], l[a].y[e2]));
                }
            }
        }
    }
    free(l);
    return 0;
}

static long long leaf_leg2(const Olivec_RoamLeaf *l)
{
    long long ux = (long long)l->x[1] - l->x[0];
    long long uy = (long long)l->y[1] - l->y[0];
    return ux*ux + uy*uy;
}

// Leg^2 of the leaf covering a sample point, or -1 when uncovered.
static long long leg2_at(const Olivec_RoamLeaf *l, size_t n, double px, double py)
{
    for (size_t i = 0; i < n; ++i) {
        if (point_in_leaf(&l[i], px, py)) return leaf_leg2(&l[i]);
    }
    return -1;
}

static Olivec_RoamLeaf *mesh_snapshot(const Olivec_Roam *r, size_t *n)
{
    *n = olivec_roam_mesh(r, NULL, 0);
    Olivec_RoamLeaf *l = (Olivec_RoamLeaf *)malloc((*n)*sizeof(*l));
    if (l) olivec_roam_mesh((Olivec_Roam *)r, l, *n);
    return l;
}

static int mesh_equal(const Olivec_RoamLeaf *a, const Olivec_RoamLeaf *b, size_t n)
{
    return memcmp(a, b, n*sizeof(*a)) == 0;
}

static void make_peak_terrain(float *h, unsigned side, unsigned px, unsigned py, float peak)
{
    memset(h, 0, (size_t)side*side*sizeof(*h));
    h[(size_t)py*side + px] = peak;
}

// Smooth local mountain on a flat plane: error magnitudes vary
// continuously, so different thresholds need different leaf counts.
static void make_bump_terrain(float *h, unsigned side, double cx, double cy,
                              float peak, double var)
{
    for (unsigned y = 0; y < side; ++y) {
        for (unsigned x = 0; x < side; ++x) {
            double dx = (double)x - cx, dy = (double)y - cy;
            h[(size_t)y*side + x] = (float)(peak*exp(-(dx*dx + dy*dy)/var));
        }
    }
}

/* ---------------------------------------------------------------- */
/* topology                                                          */
/* ---------------------------------------------------------------- */

static int topo_roots_and_validation(void)
{
    float h3[9] = {0};
    TASK_CHECK(olivec_roam_create(0, h3) == NULL);
    TASK_CHECK(olivec_roam_create(1, h3) == NULL);
    TASK_CHECK(olivec_roam_create(2, h3) == NULL);
    TASK_CHECK(olivec_roam_create(4, h3) == NULL);
    TASK_CHECK(olivec_roam_create(6, h3) == NULL);
    TASK_CHECK(olivec_roam_create(1026, h3) == NULL);
    TASK_CHECK(olivec_roam_create(1027, h3) == NULL);
    TASK_CHECK(olivec_roam_create(3, NULL) == NULL);
    float bad[9] = {0};
    bad[4] = NAN;
    TASK_CHECK(olivec_roam_create(3, bad) == NULL);
    bad[4] = INFINITY;
    TASK_CHECK(olivec_roam_create(3, bad) == NULL);
    bad[4] = -INFINITY;
    TASK_CHECK(olivec_roam_create(3, bad) == NULL);
    olivec_roam_destroy(NULL); // must be a no-op

    Olivec_RoamStats zs = olivec_roam_stats(NULL);
    TASK_CHECK(zs.leaves == 0 && zs.split_diamonds == 0 && zs.merge_diamonds == 0 &&
               zs.forced_splits == 0 && zs.max_error == 0.0);
    double m[16];
    mat_ortho(m);
    TASK_CHECK(!olivec_roam_update(NULL, m, 5, 5, 1.0, 64));
    TASK_CHECK(!olivec_roam_draw(NULL, OLIVEC_CANVAS_NULL, OLIVEC_CANVAS_NULL, 0, 0));
    TASK_CHECK(olivec_roam_mesh(NULL, NULL, 0) == 0);

    Olivec_Roam *r = olivec_roam_create(3, h3);
    TASK_CHECK(r != NULL);

    // The two roots are exposed right after create.
    Olivec_RoamLeaf l[2];
    TASK_CHECK(olivec_roam_mesh(r, l, 2) == 2);
    TASK_CHECK(l[0].id != 0 && l[1].id != 0 && l[0].id < l[1].id);
    // Root A: apex bottom-left (0,2), base (2,2)-(0,0).
    TASK_CHECK(l[0].x[0] == 0 && l[0].y[0] == 2);
    TASK_CHECK(l[0].x[1] == 2 && l[0].y[1] == 2);
    TASK_CHECK(l[0].x[2] == 0 && l[0].y[2] == 0);
    // Root B: apex top-right (2,0), base (0,0)-(2,2).
    TASK_CHECK(l[1].x[0] == 2 && l[1].y[0] == 0);
    TASK_CHECK(l[1].x[1] == 0 && l[1].y[1] == 0);
    TASK_CHECK(l[1].x[2] == 2 && l[1].y[2] == 2);

    // Short capacity / NULL out: count returned, nothing written.
    Olivec_RoamLeaf one;
    memset(&one, 0xAB, sizeof(one));
    TASK_CHECK(olivec_roam_mesh(r, &one, 1) == 2);
    TASK_CHECK(((const unsigned char *)&one)[0] == 0xAB);
    TASK_CHECK(olivec_roam_mesh(r, NULL, 8) == 2);

    Olivec_RoamStats st = olivec_roam_stats(r);
    TASK_CHECK(st.leaves == 2 && st.split_diamonds == 0 && st.merge_diamonds == 0 &&
               st.forced_splits == 0);

    // No camera yet: draw fails without touching the canvas.
    uint32_t px[4] = {0xAAAAAAAAu, 0xBBBBBBBBu, 0xCCCCCCCCu, 0xDDDDDDDDu};
    uint32_t dp[4] = {0x11111111u, 0x22222222u, 0x33333333u, 0x44444444u};
    TASK_CHECK(!olivec_roam_draw(r, olivec_canvas(px, 2, 2, 2),
                                 olivec_canvas(dp, 2, 2, 2), 0, 0));
    TASK_CHECK(px[0] == 0xAAAAAAAAu && px[3] == 0xDDDDDDDDu);
    TASK_CHECK(dp[0] == 0x11111111u && dp[3] == 0x44444444u);

    TASK_CHECK(check_mesh(r, 3) == 0);
    olivec_roam_destroy(r);
    return 0;
}

static int topo_refine_cover_conforming(void)
{
    enum { SIDE = 9 };
    float h[SIDE*SIDE];
    make_peak_terrain(h, SIDE, 6, 1, 1.0f); // off-diagonal peak
    Olivec_Roam *r = olivec_roam_create(SIDE, h);
    TASK_CHECK(r != NULL);
    double m[16];
    mat_shear(m, 1.0);
    TASK_CHECK(olivec_roam_update(r, m, 64, 64, 0.5, 1000));
    Olivec_RoamStats st = olivec_roam_stats(r);
    TASK_CHECK(st.leaves > 2);
    TASK_CHECK(st.split_diamonds > 0);
    TASK_CHECK(isfinite(st.max_error));
    TASK_CHECK(st.max_error <= 0.5);
    TASK_CHECK(check_mesh(r, SIDE) == 0);

    // Refinement is local: finest leaves near the peak, coarse far away.
    size_t n;
    Olivec_RoamLeaf *l = mesh_snapshot(r, &n);
    TASK_CHECK(l != NULL);
    long long min_leg2 = -1, max_leg2 = 0;
    for (size_t i = 0; i < n; ++i) {
        long long g = leaf_leg2(&l[i]);
        if (min_leg2 < 0 || g < min_leg2) min_leg2 = g;
        if (g > max_leg2) max_leg2 = g;
    }
    TASK_CHECK(min_leg2 == 1);      // reached the finest grid level
    TASK_CHECK(max_leg2 >= 16);     // far away stays coarse
    TASK_CHECK(leg2_at(l, n, 0.125, 0.375) >= 4);   // corner far from peak
    TASK_CHECK(leg2_at(l, n, 6.125, 1.375) <= 2);   // refined around peak
    free(l);
    olivec_roam_destroy(r);
    return 0;
}

static int topo_id_reuse_after_merge(void)
{
    enum { SIDE = 9 };
    float h[SIDE*SIDE];
    make_peak_terrain(h, SIDE, 4, 4, 1.0f);
    Olivec_Roam *r = olivec_roam_create(SIDE, h);
    TASK_CHECK(r != NULL);
    double m[16];
    mat_shear(m, 1.0);

    TASK_CHECK(olivec_roam_update(r, m, 64, 64, 0.5, 1000));
    size_t n1;
    Olivec_RoamLeaf *first = mesh_snapshot(r, &n1);
    TASK_CHECK(first != NULL && n1 > 2);

    // Huge threshold: everything merges back to the two roots.
    TASK_CHECK(olivec_roam_update(r, m, 64, 64, 1e9, 1000));
    Olivec_RoamStats st = olivec_roam_stats(r);
    TASK_CHECK(st.leaves == 2);
    TASK_CHECK(st.merge_diamonds > 0);
    TASK_CHECK(st.split_diamonds == 0);

    // Refine again with the original threshold: identical mesh, same IDs.
    TASK_CHECK(olivec_roam_update(r, m, 64, 64, 0.5, 1000));
    size_t n2;
    Olivec_RoamLeaf *second = mesh_snapshot(r, &n2);
    TASK_CHECK(second != NULL);
    TASK_CHECK(n2 == n1);
    TASK_CHECK(mesh_equal(first, second, n1));

    free(first);
    free(second);
    olivec_roam_destroy(r);
    return 0;
}

static int topo_side_limits(void)
{
    // Largest legal side works.
    unsigned big = 1025;
    float *h = (float *)calloc((size_t)big*big, sizeof(float));
    TASK_CHECK(h != NULL);
    Olivec_Roam *r = olivec_roam_create(big, h);
    TASK_CHECK(r != NULL);
    TASK_CHECK(olivec_roam_mesh(r, NULL, 0) == 2);
    TASK_CHECK(check_mesh(r, big) == 0);
    olivec_roam_destroy(r);
    free(h);

    // Smallest side with a center peak: roots split once, then the error
    // is gone because the peak is only visible through the root midpoint.
    float h3[9] = {0};
    h3[4] = 1.0f;
    r = olivec_roam_create(3, h3);
    TASK_CHECK(r != NULL);
    double m[16];
    mat_shear(m, 1.0);
    TASK_CHECK(olivec_roam_update(r, m, 64, 64, 0.5, 64));
    Olivec_RoamStats st = olivec_roam_stats(r);
    TASK_CHECK(st.leaves == 4);
    TASK_CHECK(st.split_diamonds == 1);
    TASK_CHECK(check_mesh(r, 3) == 0);

    // Flat side=3 may stay at two leaves.
    memset(h3, 0, sizeof(h3));
    Olivec_Roam *flat = olivec_roam_create(3, h3);
    TASK_CHECK(flat != NULL);
    TASK_CHECK(olivec_roam_update(flat, m, 64, 64, 0.5, 64));
    st = olivec_roam_stats(flat);
    TASK_CHECK(st.leaves == 2);
    TASK_CHECK(check_mesh(flat, 3) == 0);
    olivec_roam_destroy(flat);
    olivec_roam_destroy(r);
    return 0;
}

/* ---------------------------------------------------------------- */
/* adaptation                                                        */
/* ---------------------------------------------------------------- */

static int adapt_near_far_near(void)
{
    enum { SIDE = 33 };
    float *h = (float *)calloc((size_t)SIDE*SIDE, sizeof(float));
    TASK_CHECK(h != NULL);
    make_peak_terrain(h, SIDE, 4, 4, 2.0f); // local mountain, flat elsewhere
    Olivec_Roam *r = olivec_roam_create(SIDE, h);
    TASK_CHECK(r != NULL);
    double near_m[16], far_m[16];
    mat_shear(near_m, 8.0);
    mat_shear(far_m, 0.001); // errors scale with s: far enough to merge all

    TASK_CHECK(olivec_roam_update(r, near_m, 128, 128, 1.0, 100000));
    Olivec_RoamStats st = olivec_roam_stats(r);
    TASK_CHECK(st.leaves > 2);
    TASK_CHECK(st.split_diamonds > 0);
    TASK_CHECK(st.forced_splits > 0); // dependency splits really happened
    TASK_CHECK(st.merge_diamonds == 0);
    TASK_CHECK(st.max_error <= 1.0);
    size_t n1;
    Olivec_RoamLeaf *near_mesh = mesh_snapshot(r, &n1);
    TASK_CHECK(near_mesh != NULL);
    TASK_CHECK(check_mesh(r, SIDE) == 0);

    // Refinement concentrates on the mountain, the far side stays coarse.
    long long min_leg2 = -1;
    for (size_t i = 0; i < n1; ++i) {
        long long g = leaf_leg2(&near_mesh[i]);
        if (min_leg2 < 0 || g < min_leg2) min_leg2 = g;
    }
    TASK_CHECK(min_leg2 == 1);
    TASK_CHECK(leg2_at(near_mesh, n1, 28.125, 28.375) >= 16);

    // Move far away: the mesh coarsens back.
    TASK_CHECK(olivec_roam_update(r, far_m, 128, 128, 1.0, 100000));
    st = olivec_roam_stats(r);
    TASK_CHECK(st.merge_diamonds > 0);
    TASK_CHECK(st.split_diamonds == 0);
    TASK_CHECK(st.leaves < n1);
    TASK_CHECK(check_mesh(r, SIDE) == 0);

    // Move near again: exactly the first mesh reappears, IDs included.
    TASK_CHECK(olivec_roam_update(r, near_m, 128, 128, 1.0, 100000));
    st = olivec_roam_stats(r);
    TASK_CHECK(st.split_diamonds > 0);
    size_t n3;
    Olivec_RoamLeaf *near_again = mesh_snapshot(r, &n3);
    TASK_CHECK(near_again != NULL);
    TASK_CHECK(n3 == n1);
    TASK_CHECK(mesh_equal(near_mesh, near_again, n1));
    TASK_CHECK(check_mesh(r, SIDE) == 0);

    free(near_again);
    free(near_mesh);
    olivec_roam_destroy(r);
    free(h);
    return 0;
}

static int adapt_budget_failure_atomic(void)
{
    enum { SIDE = 33 };
    float *h = (float *)calloc((size_t)SIDE*SIDE, sizeof(float));
    TASK_CHECK(h != NULL);
    make_bump_terrain(h, SIDE, 4.0, 4.0, 2.0f, 8.0); // smooth local mountain
    Olivec_Roam *r = olivec_roam_create(SIDE, h);
    TASK_CHECK(r != NULL);
    double m[16];
    mat_shear(m, 8.0);

    TASK_CHECK(olivec_roam_update(r, m, 64, 64, 1.0, 200000));
    Olivec_RoamStats st0 = olivec_roam_stats(r);
    size_t n0;
    Olivec_RoamLeaf *mesh0 = mesh_snapshot(r, &n0);
    TASK_CHECK(mesh0 != NULL);

    // Draw with the committed camera for a later camera-preservation check.
    uint32_t pix_a[64*64], pix_b[64*64], dep_a[64*64], dep_b[64*64];
    float inf = INFINITY;
    for (int i = 0; i < 64*64; ++i) {
        pix_a[i] = pix_b[i] = 0xff000000u;
        memcpy(dep_a + i, &inf, 4);
        memcpy(dep_b + i, &inf, 4);
    }
    TASK_CHECK(olivec_roam_draw(r, olivec_canvas(pix_a, 64, 64, 64),
                                olivec_canvas(dep_a, 64, 64, 64), 0xff102030u, 0xffc0d0e0u));

    // A tighter threshold needs more leaves than the budget allows.
    size_t need = olivec_roam_mesh(r, NULL, 0);
    TASK_CHECK(!olivec_roam_update(r, m, 64, 64, 0.05, need));

    // Nothing changed: mesh, stats, camera, future IDs.
    size_t n1;
    Olivec_RoamLeaf *mesh1 = mesh_snapshot(r, &n1);
    TASK_CHECK(mesh1 != NULL);
    TASK_CHECK(n1 == n0);
    TASK_CHECK(mesh_equal(mesh0, mesh1, n0));
    Olivec_RoamStats st1 = olivec_roam_stats(r);
    TASK_CHECK(memcmp(&st0, &st1, sizeof(st0)) == 0);
    TASK_CHECK(olivec_roam_draw(r, olivec_canvas(pix_b, 64, 64, 64),
                                olivec_canvas(dep_b, 64, 64, 64), 0xff102030u, 0xffc0d0e0u));
    TASK_CHECK(memcmp(pix_a, pix_b, sizeof(pix_a)) == 0);
    TASK_CHECK(memcmp(dep_a, dep_b, sizeof(dep_a)) == 0);
    free(mesh1);

    // Invalid arguments are rejected the same way, state intact.
    double bad[16];
    mat_shear(bad, 8.0);
    bad[0] = NAN;
    TASK_CHECK(!olivec_roam_update(r, bad, 64, 64, 1.0, 1000));
    bad[0] = INFINITY;
    TASK_CHECK(!olivec_roam_update(r, bad, 64, 64, 1.0, 1000));
    TASK_CHECK(!olivec_roam_update(r, NULL, 64, 64, 1.0, 1000));
    TASK_CHECK(!olivec_roam_update(r, m, 0, 64, 1.0, 1000));
    TASK_CHECK(!olivec_roam_update(r, m, 64, 0, 1.0, 1000));
    TASK_CHECK(!olivec_roam_update(r, m, 64, 64, 0.0, 1000));
    TASK_CHECK(!olivec_roam_update(r, m, 64, 64, -1.0, 1000));
    TASK_CHECK(!olivec_roam_update(r, m, 64, 64, NAN, 1000));
    TASK_CHECK(!olivec_roam_update(r, m, 64, 64, INFINITY, 1000));
    TASK_CHECK(!olivec_roam_update(r, m, 64, 64, 1.0, 0));
    TASK_CHECK(!olivec_roam_update(r, m, 64, 64, 1.0, 1));
    mesh1 = mesh_snapshot(r, &n1);
    TASK_CHECK(mesh1 != NULL && n1 == n0 && mesh_equal(mesh0, mesh1, n0));
    free(mesh1);

    // Retrying with enough budget succeeds and matches a roam that never
    // saw the failed attempt, node for node (IDs are not consumed).
    TASK_CHECK(olivec_roam_update(r, m, 64, 64, 0.05, 200000));
    Olivec_Roam *r2 = olivec_roam_create(SIDE, h);
    TASK_CHECK(r2 != NULL);
    TASK_CHECK(olivec_roam_update(r2, m, 64, 64, 1.0, 200000));
    TASK_CHECK(olivec_roam_update(r2, m, 64, 64, 0.05, 200000));
    size_t na, nb;
    Olivec_RoamLeaf *ma = mesh_snapshot(r, &na);
    Olivec_RoamLeaf *mb = mesh_snapshot(r2, &nb);
    TASK_CHECK(ma != NULL && mb != NULL);
    TASK_CHECK(na == nb);
    TASK_CHECK(mesh_equal(ma, mb, na));
    free(ma);
    free(mb);
    olivec_roam_destroy(r2);

    free(mesh0);
    olivec_roam_destroy(r);
    free(h);
    return 0;
}

static int adapt_repeat_update_noop(void)
{
    enum { SIDE = 17 };
    float h[SIDE*SIDE];
    make_peak_terrain(h, SIDE, 8, 8, 1.5f);
    Olivec_Roam *r = olivec_roam_create(SIDE, h);
    TASK_CHECK(r != NULL);
    double m[16];
    mat_shear(m, 2.0);
    TASK_CHECK(olivec_roam_update(r, m, 64, 64, 0.75, 10000));
    size_t n1;
    Olivec_RoamLeaf *first = mesh_snapshot(r, &n1);
    TASK_CHECK(first != NULL);
    Olivec_RoamStats st1 = olivec_roam_stats(r);

    // Same view again: topology and error stay, no split/merge happens.
    TASK_CHECK(olivec_roam_update(r, m, 64, 64, 0.75, 10000));
    Olivec_RoamStats st2 = olivec_roam_stats(r);
    TASK_CHECK(st2.split_diamonds == 0);
    TASK_CHECK(st2.merge_diamonds == 0);
    TASK_CHECK(st2.forced_splits == 0);
    TASK_CHECK(st2.leaves == st1.leaves);
    TASK_CHECK(st2.max_error == st1.max_error);
    size_t n2;
    Olivec_RoamLeaf *second = mesh_snapshot(r, &n2);
    TASK_CHECK(second != NULL);
    TASK_CHECK(n2 == n1);
    TASK_CHECK(mesh_equal(first, second, n1));

    free(second);
    free(first);
    olivec_roam_destroy(r);
    return 0;
}

static int adapt_error_threshold(void)
{
    enum { SIDE = 17 };
    float h[SIDE*SIDE];
    make_peak_terrain(h, SIDE, 8, 8, 1.5f);
    Olivec_Roam *r = olivec_roam_create(SIDE, h);
    TASK_CHECK(r != NULL);
    double m[16];
    mat_shear(m, 2.0);

    // Enormous threshold: the roots already satisfy it, nothing splits.
    TASK_CHECK(olivec_roam_update(r, m, 64, 64, 1e9, 100));
    Olivec_RoamStats st = olivec_roam_stats(r);
    TASK_CHECK(st.leaves == 2);
    TASK_CHECK(st.split_diamonds == 0);
    TASK_CHECK(isfinite(st.max_error));
    TASK_CHECK(st.max_error < 1e9);

    // A tight threshold refines; the published max error respects it.
    TASK_CHECK(olivec_roam_update(r, m, 64, 64, 0.25, 100000));
    st = olivec_roam_stats(r);
    TASK_CHECK(st.leaves > 2);
    TASK_CHECK(isfinite(st.max_error));
    TASK_CHECK(st.max_error <= 0.25);
    TASK_CHECK(check_mesh(r, SIDE) == 0);

    olivec_roam_destroy(r);
    return 0;
}

/* ---------------------------------------------------------------- */
/* render                                                            */
/* ---------------------------------------------------------------- */

static int render_flat_full_coverage_stride(void)
{
    float h3[9] = {0};
    Olivec_Roam *r = olivec_roam_create(3, h3);
    TASK_CHECK(r != NULL);
    double m[16];
    mat_ortho(m);
    TASK_CHECK(olivec_roam_update(r, m, 7, 5, 1.0, 64));

    enum { W = 7, H = 5, STRIDE = 9 };
    uint32_t px[H*STRIDE], dp[H*STRIDE];
    float inf = INFINITY;
    for (int i = 0; i < H*STRIDE; ++i) {
        px[i] = 0xDEADBEEFu;
        memcpy(dp + i, &inf, 4);
    }
    // Alpha of low/high is ignored; colors come out opaque.
    TASK_CHECK(olivec_roam_draw(r, olivec_canvas(px, W, H, STRIDE),
                                olivec_canvas(dp, W, H, STRIDE),
                                0x120000ffu, 0x3400ff00u));
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < STRIDE; ++x) {
            uint32_t c = px[y*STRIDE + x];
            float z;
            memcpy(&z, dp + y*STRIDE + x, 4);
            if (x < W) {
                TASK_CHECK(c == 0xff0000ffu); // flat terrain takes low, opaque
                TASK_CHECK(isfinite(z) && fabsf(z - 0.5f) < 1e-6f);
            } else {
                TASK_CHECK(c == 0xDEADBEEFu); // padding untouched
                TASK_CHECK(isinf(z));
            }
        }
    }
    olivec_roam_destroy(r);
    return 0;
}

static int render_draw_rejections(void)
{
    float h3[9] = {0};
    Olivec_Roam *r = olivec_roam_create(3, h3);
    TASK_CHECK(r != NULL);
    uint32_t px[16], dp[16];
    for (int i = 0; i < 16; ++i) { px[i] = 0x55555555u; dp[i] = 0x66666666u; }

    // No successful update yet.
    TASK_CHECK(!olivec_roam_draw(r, olivec_canvas(px, 4, 4, 4),
                                 olivec_canvas(dp, 4, 4, 4), 0, 0));
    TASK_CHECK(px[0] == 0x55555555u && dp[15] == 0x66666666u);

    double m[16];
    mat_ortho(m);
    TASK_CHECK(olivec_roam_update(r, m, 4, 4, 1.0, 64));

    // Dimensions must match the update's.
    uint32_t big[25], bigd[25];
    TASK_CHECK(!olivec_roam_draw(r, olivec_canvas(big, 5, 5, 5),
                                 olivec_canvas(bigd, 5, 5, 5), 0, 0));
    // Invalid canvases are rejected wholesale.
    TASK_CHECK(!olivec_roam_draw(r, OLIVEC_CANVAS_NULL,
                                 olivec_canvas(dp, 4, 4, 4), 0, 0));
    TASK_CHECK(!olivec_roam_draw(r, olivec_canvas(px, 4, 4, 4),
                                 OLIVEC_CANVAS_NULL, 0, 0));
    TASK_CHECK(!olivec_roam_draw(r, olivec_canvas(px, 4, 4, 3),
                                 olivec_canvas(dp, 4, 4, 4), 0, 0));
    TASK_CHECK(!olivec_roam_draw(r, olivec_canvas(px, 4, 4, 4),
                                 olivec_canvas(dp, 4, 3, 4), 0, 0));
    TASK_CHECK(!olivec_roam_draw(r, olivec_canvas(px, 0, 4, 4),
                                 olivec_canvas(dp, 4, 4, 4), 0, 0));
    TASK_CHECK(px[0] == 0x55555555u && px[15] == 0x55555555u);
    TASK_CHECK(dp[0] == 0x66666666u && dp[15] == 0x66666666u);
    olivec_roam_destroy(r);
    return 0;
}

static int render_occlusion_two_cameras(void)
{
    float h3[9] = {0};
    Olivec_Roam *r = olivec_roam_create(3, h3);
    TASK_CHECK(r != NULL);
    double near_m[16], far_m[16];
    mat_ortho(near_m); // depth 0.5 everywhere on flat terrain
    // Same view but pushed back: depth 0.625 everywhere.
    mat_ortho(far_m);
    far_m[9] = 0.5; far_m[11] = 0.25;

    enum { W = 5, H = 5 };
    uint32_t px[W*H], dp[W*H];
    float inf = INFINITY;
    for (int i = 0; i < W*H; ++i) { px[i] = 0; memcpy(dp + i, &inf, 4); }

    TASK_CHECK(olivec_roam_update(r, near_m, W, H, 1.0, 64));
    TASK_CHECK(olivec_roam_draw(r, olivec_canvas(px, W, H, W),
                                olivec_canvas(dp, W, H, W), 0xff0000ffu, 0xff0000ffu));
    for (int i = 0; i < W*H; ++i) TASK_CHECK(px[i] == 0xff0000ffu);

    // The farther camera loses the depth test everywhere: nothing changes.
    TASK_CHECK(olivec_roam_update(r, far_m, W, H, 1.0, 64));
    TASK_CHECK(olivec_roam_draw(r, olivec_canvas(px, W, H, W),
                                olivec_canvas(dp, W, H, W), 0xff00ff00u, 0xff00ff00u));
    for (int i = 0; i < W*H; ++i) {
        float z;
        memcpy(&z, dp + i, 4);
        TASK_CHECK(px[i] == 0xff0000ffu);
        TASK_CHECK(isfinite(z) && fabsf(z - 0.5f) < 1e-6f);
    }

    // Reverse order: the near camera wins back every pixel.
    for (int i = 0; i < W*H; ++i) { px[i] = 0; memcpy(dp + i, &inf, 4); }
    TASK_CHECK(olivec_roam_update(r, far_m, W, H, 1.0, 64));
    TASK_CHECK(olivec_roam_draw(r, olivec_canvas(px, W, H, W),
                                olivec_canvas(dp, W, H, W), 0xff00ff00u, 0xff00ff00u));
    for (int i = 0; i < W*H; ++i) TASK_CHECK(px[i] == 0xff00ff00u);
    TASK_CHECK(olivec_roam_update(r, near_m, W, H, 1.0, 64));
    TASK_CHECK(olivec_roam_draw(r, olivec_canvas(px, W, H, W),
                                olivec_canvas(dp, W, H, W), 0xff0000ffu, 0xff0000ffu));
    for (int i = 0; i < W*H; ++i) {
        float z;
        memcpy(&z, dp + i, 4);
        TASK_CHECK(px[i] == 0xff0000ffu);
        TASK_CHECK(isfinite(z) && fabsf(z - 0.5f) < 1e-6f);
    }
    olivec_roam_destroy(r);
    return 0;
}

static int render_near_plane_clipping(void)
{
    enum { SIDE = 5 };
    float h[SIDE*SIDE];
    for (int i = 0; i < SIDE*SIDE; ++i) h[i] = 0.3f; // flat but off the camera plane
    Olivec_Roam *r = olivec_roam_create(SIDE, h);
    TASK_CHECK(r != NULL);
    // Camera sitting inside the terrain slab: clip = (x, y, z-0.7, z-0.4).
    // Vertices with z <= 0.4 are behind the camera (w <= 0), the z slab
    // [0.55, 1] is visible, so triangles cross every frustum boundary.
    double m[16] = {0};
    m[0] = 1; m[5] = 1; m[10] = 1; m[11] = -0.7; m[14] = 1; m[15] = -0.4;
    TASK_CHECK(olivec_roam_update(r, m, 32, 32, 1.0, 512));
    Olivec_RoamStats st = olivec_roam_stats(r);
    TASK_CHECK(st.leaves > 2); // w<=1e-6 forced refinement to the finest level
    TASK_CHECK(isfinite(st.max_error));
    TASK_CHECK(check_mesh(r, SIDE) == 0);

    enum { W = 32, H = 32, STRIDE = 34 };
    uint32_t px[H*STRIDE], dp[H*STRIDE];
    float inf = INFINITY;
    for (int i = 0; i < H*STRIDE; ++i) { px[i] = 0xCAFEBABEu; memcpy(dp + i, &inf, 4); }
    TASK_CHECK(olivec_roam_draw(r, olivec_canvas(px, W, H, STRIDE),
                                olivec_canvas(dp, W, H, STRIDE), 0xff336699u, 0xff996633u));
    int drawn = 0;
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < STRIDE; ++x) {
            uint32_t c = px[y*STRIDE + x];
            float z;
            memcpy(&z, dp + y*STRIDE + x, 4);
            if (x >= W) {
                TASK_CHECK(c == 0xCAFEBABEu);
                TASK_CHECK(isinf(z));
                continue;
            }
            if (c != 0xCAFEBABEu) {
                ++drawn;
                TASK_CHECK((c >> 24) == 0xff);
                TASK_CHECK(isfinite(z) && z >= 0.0f && z <= 1.0f);
            }
        }
    }
    TASK_CHECK(drawn > 0);
    olivec_roam_destroy(r);
    return 0;
}

static int render_height_gradient_colors(void)
{
    float h3[9] = {0};
    h3[8] = 1.0f; // grid (2,2): the single high corner
    Olivec_Roam *r = olivec_roam_create(3, h3);
    TASK_CHECK(r != NULL);
    double m[16];
    mat_ortho(m);
    TASK_CHECK(olivec_roam_update(r, m, 7, 5, 1e9, 64)); // stays at two leaves

    enum { W = 7, H = 5 };
    uint32_t px[W*H], dp[W*H];
    float inf = INFINITY;
    for (int i = 0; i < W*H; ++i) { px[i] = 0; memcpy(dp + i, &inf, 4); }
    TASK_CHECK(olivec_roam_draw(r, olivec_canvas(px, W, H, W),
                                olivec_canvas(dp, W, H, W),
                                0x00000000u, 0x00ffffffu)); // alpha ignored

    float z;
    // Grid (2,2) -> pixel (6,0): the high corner is pure high (white).
    TASK_CHECK(px[0*W + 6] == 0xffffffffu);
    memcpy(&z, dp + 0*W + 6, 4);
    TASK_CHECK(isfinite(z) && fabsf(z - 1.0f) < 1e-6f);
    // Grid (0,0) -> pixel (0,4): the low corner is pure low (black, opaque).
    TASK_CHECK(px[4*W + 0] == 0xff000000u);
    memcpy(&z, dp + 4*W + 0, 4);
    TASK_CHECK(isfinite(z) && fabsf(z - 0.5f) < 1e-6f);
    // Center pixel (3,2): barycentric mix of black/black/white.
    TASK_CHECK(px[2*W + 3] == 0xff7f7f7fu);
    memcpy(&z, dp + 2*W + 3, 4);
    TASK_CHECK(isfinite(z) && fabsf(z - 0.75f) < 1e-6f);
    olivec_roam_destroy(r);
    return 0;
}

static int render_triangle3cz_direct(void)
{
    enum { W = 4, H = 4 };
    uint32_t px[W*H], dp[W*H];
    float inf = INFINITY;
    for (int i = 0; i < W*H; ++i) { px[i] = 0xff101010u; memcpy(dp + i, &inf, 4); }
    Olivec_Canvas c = olivec_canvas(px, W, H, W);
    Olivec_Canvas d = olivec_canvas(dp, W, H, W);

    // Closer wins, farther loses, and the color follows the depth test.
    olivec_triangle3cz(c, d, 0, 0, 3, 0, 0, 3, 0.5f, 0.5f, 0.5f,
                       0xff0000ffu, 0xff0000ffu, 0xff0000ffu);
    TASK_CHECK(px[0] == 0xff0000ffu);
    float z;
    memcpy(&z, dp + 0, 4);
    TASK_CHECK(isfinite(z) && fabsf(z - 0.5f) < 1e-6f);
    olivec_triangle3cz(c, d, 0, 0, 3, 0, 0, 3, 0.7f, 0.7f, 0.7f,
                       0xff00ff00u, 0xff00ff00u, 0xff00ff00u);
    TASK_CHECK(px[0] == 0xff0000ffu); // 0.7 loses to 0.5
    olivec_triangle3cz(c, d, 0, 0, 3, 0, 0, 3, 0.3f, 0.3f, 0.3f,
                       0xffff0000u, 0xffff0000u, 0xffff0000u);
    TASK_CHECK(px[0] == 0xffff0000u); // 0.3 wins
    memcpy(&z, dp + 0, 4);
    TASK_CHECK(isfinite(z) && fabsf(z - 0.3f) < 1e-6f);

    // Non-finite incoming z never writes.
    olivec_triangle3cz(c, d, 0, 0, 3, 0, 0, 3, NAN, NAN, NAN,
                       0xffffffffu, 0xffffffffu, 0xffffffffu);
    TASK_CHECK(px[0] == 0xffff0000u);
    olivec_triangle3cz(c, d, 0, 0, 3, 0, 0, 3, INFINITY, 0.1f, 0.1f,
                       0xffffffffu, 0xffffffffu, 0xffffffffu);
    TASK_CHECK(px[0] == 0xffff0000u);
    // Degenerate triangle: no write.
    olivec_triangle3cz(c, d, 0, 0, 1, 1, 2, 2, 0.1f, 0.1f, 0.1f,
                       0xffffffffu, 0xffffffffu, 0xffffffffu);
    TASK_CHECK(px[0] == 0xffff0000u);
    memcpy(&z, dp + 0, 4);
    TASK_CHECK(isfinite(z) && fabsf(z - 0.3f) < 1e-6f);

    // Invalid canvases: no write, no crash.
    olivec_triangle3cz(OLIVEC_CANVAS_NULL, d, 0, 0, 3, 0, 0, 3,
                       0.1f, 0.1f, 0.1f, 0, 0, 0);
    olivec_triangle3cz(c, OLIVEC_CANVAS_NULL, 0, 0, 3, 0, 0, 3,
                       0.1f, 0.1f, 0.1f, 0, 0, 0);
    olivec_triangle3cz(olivec_canvas(px, W, H, W - 1), d, 0, 0, 3, 0, 0, 3,
                       0.1f, 0.1f, 0.1f, 0, 0, 0);
    olivec_triangle3cz(c, olivec_canvas(dp, W, H - 1, W), 0, 0, 3, 0, 0, 3,
                       0.1f, 0.1f, 0.1f, 0, 0, 0);
    TASK_CHECK(px[0] == 0xffff0000u);

    // A non-finite incoming depth does not win: the write happens.
    {
        uint32_t nan_bits = 0x7fc00000u;
        memcpy(dp + 5, &nan_bits, 4);
        olivec_triangle3cz(c, d, 0, 0, 3, 0, 0, 3, 0.9f, 0.9f, 0.9f,
                           0xffabcdefu, 0xffabcdefu, 0xffabcdefu);
        memcpy(&z, dp + 5, 4);
        TASK_CHECK(isfinite(z) && fabsf(z - 0.9f) < 1e-6f);
        TASK_CHECK(px[5] == 0xffabcdefu);
    }

    // Cross-check with the old API: olivec_triangle3z still writes depth
    // unconditionally (visualization, not a depth test)...
    olivec_triangle3z(d, 0, 0, 3, 0, 0, 3, 0.8f, 0.8f, 0.8f);
    memcpy(&z, dp + 0, 4);
    TASK_CHECK(isfinite(z) && fabsf(z - 0.8f) < 1e-6f);
    TASK_CHECK(px[0] == 0xffff0000u); // ...and never touches color.
    // ...while triangle3cz keeps testing against whatever depth holds.
    olivec_triangle3cz(c, d, 0, 0, 3, 0, 0, 3, 0.9f, 0.9f, 0.9f,
                       0xffffffffu, 0xffffffffu, 0xffffffffu);
    TASK_CHECK(px[0] == 0xffff0000u); // 0.9 loses to the 0.8 left by 3z
    return 0;
}

/* ---------------------------------------------------------------- */
/* Registration                                                      */
/* ---------------------------------------------------------------- */

const struct task_case task_cases[] = {
    { "topology", "roots_and_validation", topo_roots_and_validation },
    { "topology", "refine_cover_conforming", topo_refine_cover_conforming },
    { "topology", "id_reuse_after_merge", topo_id_reuse_after_merge },
    { "topology", "side_limits", topo_side_limits },
    { "adaptation", "near_far_near", adapt_near_far_near },
    { "adaptation", "budget_failure_atomic", adapt_budget_failure_atomic },
    { "adaptation", "repeat_update_noop", adapt_repeat_update_noop },
    { "adaptation", "error_threshold", adapt_error_threshold },
    { "render", "flat_full_coverage_stride", render_flat_full_coverage_stride },
    { "render", "draw_rejections", render_draw_rejections },
    { "render", "occlusion_two_cameras", render_occlusion_two_cameras },
    { "render", "near_plane_clipping", render_near_plane_clipping },
    { "render", "height_gradient_colors", render_height_gradient_colors },
    { "render", "triangle3cz_direct", render_triangle3cz_direct },
};
const size_t task_case_count = sizeof(task_cases)/sizeof(task_cases[0]);
