/*
 * Regression suite for src/jc_voronoi_natural.{h,c}.
 *
 * Registered groups (consumed by task_support/driver.c):
 *   naturalWeights     - known symmetric shares, exact sites, argument rules
 *   naturalContinuity  - constant and affine colour fields across cell edges
 *   naturalLifetime    - interleaved supported/unsupported/exact queries,
 *                        capacity and output preservation, object stability
 */

#include "check.h"
#include "src/jc_voronoi_natural.h"

#include <math.h>
#include <string.h>

/* The fixed four-site symmetric sample: corners of a 4x4 square inside [0,8]^2. */
static const jcv_point SYM_PTS[4] = {
    { 2.0f, 2.0f }, /* input index 0 */
    { 6.0f, 2.0f }, /* input index 1 */
    { 6.0f, 6.0f }, /* input index 2 */
    { 2.0f, 6.0f }  /* input index 3 */
};
static const jcv_rect SYM_BOX = { { 0.0f, 0.0f }, { 8.0f, 8.0f } };

/* Scaled variant exercising the advertised |coordinate| <= 1e4 preview. */
static const jcv_point BIG_PTS[4] = {
    { 2000.0f, 2000.0f },
    { 6000.0f, 2000.0f },
    { 6000.0f, 6000.0f },
    { 2000.0f, 6000.0f }
};
static const jcv_rect BIG_BOX = { { 0.0f, 0.0f }, { 8000.0f, 8000.0f } };

static int nat_near(double a, double b, double tol)
{
    return fabs(a - b) <= tol;
}

static double nat_weight_sum(const jcv_natural_weight* w, int count)
{
    double sum = 0.0;
    int i;
    for (i = 0; i < count; ++i)
        sum += w[i].weight;
    return sum;
}

/* Affine colour field c(site) = 1.5*x - 0.75*y + 3 evaluated on the samples. */
static double sym_affine_color(int site)
{
    double x = (double)SYM_PTS[site].x;
    double y = (double)SYM_PTS[site].y;
    return 1.5 * x - 0.75 * y + 3.0;
}

static double sym_affine_query(jcv_point q)
{
    return 1.5 * (double)q.x - 0.75 * (double)q.y + 3.0;
}

static double synthesize(const jcv_natural_weight* w, int count,
                         double (*color_of)(int))
{
    double value = 0.0;
    int i;
    for (i = 0; i < count; ++i)
        value += w[i].weight * color_of(w[i].site);
    return value;
}

static double constant_color(int site)
{
    (void)site;
    return 7.5;
}

/* ------------------------------------------------------------------ */
/* naturalWeights                                                      */
/* ------------------------------------------------------------------ */

static int case_weights_symmetric_known_shares(void)
{
    jcv_natural* n = jcv_natural_create(SYM_PTS, 4, &SYM_BOX);
    jcv_natural_weight w[8];
    int count = -1;
    int i;

    TASK_CHECK(n != 0);

    /* Centre of the symmetric four-site example: the inserted query cell is
       the diamond (4,2)-(6,4)-(4,6)-(2,4) of area 8; each original cell owns
       a corner triangle of area 2, so every site gets exactly 1/4. */
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, 4.0f }, w, 8, &count) == 1);
    TASK_CHECK(count == 4);
    for (i = 0; i < 4; ++i)
    {
        TASK_CHECK(w[i].site == i); /* ascending original input index */
        TASK_CHECK(nat_near(w[i].weight, 0.25, 1e-9));
        TASK_CHECK(w[i].weight > 0.0 && w[i].weight <= 1.0);
    }
    TASK_CHECK(nat_near(nat_weight_sum(w, count), 1.0, 1e-12));

    /* q=(4,3) lies exactly on the original x=4 cell edge.  Analytic shares
       are 3/8 for the two bottom sites and 1/8 for the two top sites. */
    count = -1;
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, 3.0f }, w, 8, &count) == 1);
    TASK_CHECK(count == 4);
    TASK_CHECK(w[0].site == 0 && w[1].site == 1 && w[2].site == 2 && w[3].site == 3);
    TASK_CHECK(nat_near(w[0].weight, 3.0 / 8.0, 1e-6));
    TASK_CHECK(nat_near(w[1].weight, 3.0 / 8.0, 1e-6));
    TASK_CHECK(nat_near(w[2].weight, 1.0 / 8.0, 1e-6));
    TASK_CHECK(nat_near(w[3].weight, 1.0 / 8.0, 1e-6));
    TASK_CHECK(nat_near(nat_weight_sum(w, count), 1.0, 1e-6));

    /* q=(3,3): shares 9/16, 3/16, 1/16, 3/16 in input order. */
    count = -1;
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 3.0f, 3.0f }, w, 8, &count) == 1);
    TASK_CHECK(count == 4);
    TASK_CHECK(nat_near(w[0].weight, 9.0 / 16.0, 1e-6));
    TASK_CHECK(nat_near(w[1].weight, 3.0 / 16.0, 1e-6));
    TASK_CHECK(nat_near(w[2].weight, 1.0 / 16.0, 1e-6));
    TASK_CHECK(nat_near(w[3].weight, 3.0 / 16.0, 1e-6));

    /* Same symmetric construction at the advertised coordinate scale. */
    jcv_natural_destroy(n);
    n = jcv_natural_create(BIG_PTS, 4, &BIG_BOX);
    TASK_CHECK(n != 0);
    count = -1;
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4000.0f, 4000.0f }, w, 8, &count) == 1);
    TASK_CHECK(count == 4);
    for (i = 0; i < 4; ++i)
    {
        TASK_CHECK(w[i].site == i);
        TASK_CHECK(nat_near(w[i].weight, 0.25, 1e-5));
    }
    jcv_natural_destroy(n);
    return 0;
}

static int case_weights_exact_sites_and_bad_queries(void)
{
    jcv_natural* n = jcv_natural_create(SYM_PTS, 4, &SYM_BOX);
    jcv_natural_weight w[4];
    int count = 99;
    int s;

    TASK_CHECK(n != 0);

    /* A query identical to an original site is the single-weight shortcut. */
    for (s = 0; s < 4; ++s)
    {
        count = 99;
        TASK_CHECK(jcv_natural_weights(n, SYM_PTS[s], w, 4, &count) == 1);
        TASK_CHECK(count == 1);
        TASK_CHECK(w[0].site == s);
        TASK_CHECK(nat_near(w[0].weight, 1.0, 1e-15));
    }

    /* Capacity one is enough for the shortcut; capacity zero fails and keeps
       the caller's count and buffer untouched. */
    {
        jcv_natural_weight one[1] = { { -7, -1.0 } };
        int c = 42;
        TASK_CHECK(jcv_natural_weights(n, SYM_PTS[1], one, 1, &c) == 1);
        TASK_CHECK(c == 1);
        TASK_CHECK(one[0].site == 1 && nat_near(one[0].weight, 1.0, 1e-15));

        memset(one, 0, sizeof(one));
        one[0].site = -9;
        one[0].weight = -2.0;
        c = 7;
        TASK_CHECK(jcv_natural_weights(n, SYM_PTS[0], one, 0, &c) == 0);
        TASK_CHECK(c == 7);
        TASK_CHECK(one[0].site == -9 && one[0].weight == -2.0);
    }

    /* Null object / output / count are explicit failures, no crash. */
    count = 0;
    TASK_CHECK(jcv_natural_weights(0, (jcv_point){ 4.0f, 4.0f }, w, 4, &count) == 0);
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, 4.0f }, 0, 4, &count) == 0);
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, 4.0f }, w, 4, 0) == 0);

    /* Non-finite queries are rejected and preserve count. */
    count = 123;
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ NAN, 3.0f }, w, 4, &count) == 0);
    TASK_CHECK(count == 123);
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ INFINITY, 3.0f }, w, 4, &count) == 0);
    TASK_CHECK(count == 123);
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, -INFINITY }, w, 4, &count) == 0);
    TASK_CHECK(count == 123);

    jcv_natural_destroy(n);
    return 0;
}

static int case_create_validation(void)
{
    const jcv_rect box = { { 0.0f, 0.0f }, { 8.0f, 8.0f } };
    const jcv_point duplicates[4] = {
        { 2.0f, 2.0f }, { 2.0f, 2.0f }, { 6.0f, 6.0f }, { 2.0f, 6.0f }
    };
    const jcv_point nan_point[4] = {
        { NAN, 2.0f }, { 6.0f, 2.0f }, { 6.0f, 6.0f }, { 2.0f, 6.0f }
    };
    const jcv_point inf_point[4] = {
        { 2.0f, INFINITY }, { 6.0f, 2.0f }, { 6.0f, 6.0f }, { 2.0f, 6.0f }
    };
    const jcv_point on_border[4] = {
        { 0.0f, 2.0f }, { 6.0f, 2.0f }, { 6.0f, 6.0f }, { 2.0f, 6.0f }
    };
    const jcv_point outside[4] = {
        { -1.0f, 2.0f }, { 6.0f, 2.0f }, { 6.0f, 6.0f }, { 2.0f, 6.0f }
    };
    const jcv_point above_box[4] = {
        { 2.0f, 2.0f }, { 6.0f, 2.0f }, { 6.0f, 9.0f }, { 2.0f, 6.0f }
    };
    const jcv_rect zero_width = { { 0.0f, 0.0f }, { 0.0f, 8.0f } };
    const jcv_rect inverted = { { 8.0f, 8.0f }, { 0.0f, 0.0f } };
    const jcv_rect nan_rect = { { NAN, 0.0f }, { 8.0f, 8.0f } };
    const jcv_point collinear[4] = {
        { 1.0f, 1.0f }, { 3.0f, 3.0f }, { 5.0f, 5.0f }, { 7.0f, 7.0f }
    };
    const jcv_rect collinear_box = { { 0.0f, 0.0f }, { 8.0f, 8.0f } };
    const jcv_point triangle[3] = {
        { 2.0f, 2.0f }, { 8.0f, 2.0f }, { 5.0f, 9.0f }
    };
    const jcv_rect triangle_box = { { 0.0f, 0.0f }, { 12.0f, 12.0f } };

    /* Invalid arguments produce a clear NULL result. */
    TASK_CHECK(jcv_natural_create(0, 4, &box) == 0);
    TASK_CHECK(jcv_natural_create(SYM_PTS, 4, 0) == 0);
    TASK_CHECK(jcv_natural_create(SYM_PTS, 2, &box) == 0);
    TASK_CHECK(jcv_natural_create(SYM_PTS, 0, &box) == 0);
    TASK_CHECK(jcv_natural_create(SYM_PTS, -3, &box) == 0);
    TASK_CHECK(jcv_natural_create(duplicates, 4, &box) == 0);
    TASK_CHECK(jcv_natural_create(nan_point, 4, &box) == 0);
    TASK_CHECK(jcv_natural_create(inf_point, 4, &box) == 0);
    TASK_CHECK(jcv_natural_create(on_border, 4, &box) == 0);
    TASK_CHECK(jcv_natural_create(outside, 4, &box) == 0);
    TASK_CHECK(jcv_natural_create(above_box, 4, &box) == 0);
    TASK_CHECK(jcv_natural_create(SYM_PTS, 4, &zero_width) == 0);
    TASK_CHECK(jcv_natural_create(SYM_PTS, 4, &inverted) == 0);
    TASK_CHECK(jcv_natural_create(SYM_PTS, 4, &nan_rect) == 0);

    /* A legal but degenerate collinear set is accepted; the exact-site
       shortcut still works. */
    {
        jcv_natural* line = jcv_natural_create(collinear, 4, &collinear_box);
        jcv_natural_weight w[4];
        int count = 0;
        TASK_CHECK(line != 0);
        TASK_CHECK(jcv_natural_weights(line, collinear[2], w, 4, &count) == 1);
        TASK_CHECK(count == 1 && w[0].site == 2 && nat_near(w[0].weight, 1.0, 1e-15));
        jcv_natural_destroy(line);
    }

    /* The minimum supported configuration: three non-collinear sites. */
    {
        jcv_natural* tri = jcv_natural_create(triangle, 3, &triangle_box);
        jcv_natural_weight w[4];
        int count = 0;
        TASK_CHECK(tri != 0);
        TASK_CHECK(jcv_natural_weights(tri, (jcv_point){ 5.0f, 4.0f }, w, 4, &count) == 1);
        TASK_CHECK(count == 3);
        TASK_CHECK(w[0].site == 0 && w[1].site == 1 && w[2].site == 2);
        TASK_CHECK(w[0].weight > 0.0 && w[1].weight > 0.0 && w[2].weight > 0.0);
        TASK_CHECK(nat_near(nat_weight_sum(w, count), 1.0, 1e-5));
        jcv_natural_destroy(tri);
    }

    /* Destroying NULL is a safe no-op. */
    jcv_natural_destroy(0);
    return 0;
}

/* ------------------------------------------------------------------ */
/* naturalContinuity                                                   */
/* ------------------------------------------------------------------ */

static int case_continuity_constant_field(void)
{
    jcv_natural* n = jcv_natural_create(SYM_PTS, 4, &SYM_BOX);
    /* Path crosses the original x=4 cell edge (between sites 0/1 below and
       3/2 above) at y=3, including points on both sides and on the edge. */
    static const jcv_point path[] = {
        { 3.8f, 3.0f }, { 3.9f, 3.0f }, { 3.95f, 3.0f }, { 3.99f, 3.0f },
        { 4.0f, 3.0f }, { 4.01f, 3.0f }, { 4.05f, 3.0f }, { 4.1f, 3.0f },
        { 4.2f, 3.0f }
    };
    jcv_natural_weight w[8];
    size_t k;

    TASK_CHECK(n != 0);
    for (k = 0; k < sizeof(path) / sizeof(path[0]); ++k)
    {
        int count = 0;
        double value;
        TASK_CHECK(jcv_natural_weights(n, path[k], w, 8, &count) == 1);
        TASK_CHECK(count == 4);
        TASK_CHECK(nat_near(nat_weight_sum(w, count), 1.0, 1e-6));
        value = synthesize(w, count, constant_color);
        /* A constant colour field must come out constant everywhere, which is
           exactly the property that removes the old cell-edge colour jumps. */
        TASK_CHECK(nat_near(value, 7.5, 1e-5));
    }
    jcv_natural_destroy(n);
    return 0;
}

static int case_continuity_affine_field(void)
{
    jcv_natural* n = jcv_natural_create(SYM_PTS, 4, &SYM_BOX);
    static const jcv_point across_x_edge[] = {
        { 3.98f, 3.0f }, { 3.99f, 3.0f }, { 4.0f, 3.0f },
        { 4.01f, 3.0f }, { 4.02f, 3.0f }
    };
    static const jcv_point across_y_edge[] = {
        { 3.0f, 3.98f }, { 3.0f, 4.0f }, { 3.0f, 4.02f }
    };
    jcv_natural_weight w[8];
    size_t k;

    TASK_CHECK(n != 0);

    /* Sibson weights reproduce affine fields exactly: synthesising
       c_i = 1.5*x_i - 0.75*y_i + 3 must recover the same affine function of
       the query, on both sides of (and on) the crossed cell edge. */
    for (k = 0; k < sizeof(across_x_edge) / sizeof(across_x_edge[0]); ++k)
    {
        int count = 0;
        double got, expected;
        TASK_CHECK(jcv_natural_weights(n, across_x_edge[k], w, 8, &count) == 1);
        got = synthesize(w, count, sym_affine_color);
        expected = sym_affine_query(across_x_edge[k]);
        TASK_CHECK(nat_near(got, expected, 2e-4));
    }
    for (k = 0; k < sizeof(across_y_edge) / sizeof(across_y_edge[0]); ++k)
    {
        int count = 0;
        double got, expected;
        TASK_CHECK(jcv_natural_weights(n, across_y_edge[k], w, 8, &count) == 1);
        got = synthesize(w, count, sym_affine_color);
        expected = sym_affine_query(across_y_edge[k]);
        TASK_CHECK(nat_near(got, expected, 2e-4));
    }

    /* Crossing pair: the affine synthesis must move by the field gradient
       times the query displacement rather than jump between cell colours. */
    {
        const jcv_point ql = { 3.98f, 3.0f };
        const jcv_point qr = { 4.02f, 3.0f };
        jcv_natural_weight wl[8], wr[8];
        int cl = 0, cr = 0;
        double vl, vr, dq;
        TASK_CHECK(jcv_natural_weights(n, ql, wl, 8, &cl) == 1);
        TASK_CHECK(jcv_natural_weights(n, qr, wr, 8, &cr) == 1);
        vl = synthesize(wl, cl, sym_affine_color);
        vr = synthesize(wr, cr, sym_affine_color);
        dq = (double)qr.x - (double)ql.x;
        TASK_CHECK(nat_near(vr - vl, 1.5 * dq, 1e-4));
    }

    jcv_natural_destroy(n);
    return 0;
}

static int case_continuity_weight_vectors(void)
{
    jcv_natural* n = jcv_natural_create(SYM_PTS, 4, &SYM_BOX);
    const jcv_point q_left = { 3.98f, 3.0f };
    const jcv_point q_edge = { 4.0f, 3.0f };
    const jcv_point q_right = { 4.02f, 3.0f };
    jcv_natural_weight wl[8], we[8], wr[8];
    int cl = 0, ce = 0, cr = 0;
    double map_l[4] = { 0, 0, 0, 0 };
    double map_e[4] = { 0, 0, 0, 0 };
    double map_r[4] = { 0, 0, 0, 0 };
    int i;

    TASK_CHECK(n != 0);
    TASK_CHECK(jcv_natural_weights(n, q_left, wl, 8, &cl) == 1);
    TASK_CHECK(jcv_natural_weights(n, q_edge, we, 8, &ce) == 1);
    TASK_CHECK(jcv_natural_weights(n, q_right, wr, 8, &cr) == 1);
    TASK_CHECK(cl == 4 && ce == 4 && cr == 4);

    for (i = 0; i < cl; ++i)
        map_l[wl[i].site] = wl[i].weight;
    for (i = 0; i < ce; ++i)
        map_e[we[i].site] = we[i].weight;
    for (i = 0; i < cr; ++i)
        map_r[wr[i].site] = wr[i].weight;

    /* On the edge the symmetric shares are 3/8,3/8,1/8,1/8. */
    TASK_CHECK(nat_near(map_e[0], 3.0 / 8.0, 1e-5));
    TASK_CHECK(nat_near(map_e[1], 3.0 / 8.0, 1e-5));
    TASK_CHECK(nat_near(map_e[2], 1.0 / 8.0, 1e-5));
    TASK_CHECK(nat_near(map_e[3], 1.0 / 8.0, 1e-5));

    /* A small crossing step must move every weight slightly; a nearest-cell
       hard switch would instead flip a weight all the way to 1. */
    for (i = 0; i < 4; ++i)
    {
        TASK_CHECK(map_l[i] > 0.0 && map_r[i] > 0.0);
        TASK_CHECK(fabs(map_l[i] - map_e[i]) < 0.02);
        TASK_CHECK(fabs(map_r[i] - map_e[i]) < 0.02);
    }

    /* The ordering of outputs is always input-index ascending. */
    for (i = 1; i < ce; ++i)
        TASK_CHECK(we[i - 1].site < we[i].site);

    jcv_natural_destroy(n);
    return 0;
}

/* ------------------------------------------------------------------ */
/* naturalLifetime                                                     */
/* ------------------------------------------------------------------ */

static int case_lifetime_interleaved_example(void)
{
    jcv_natural* n = jcv_natural_create(SYM_PTS, 4, &SYM_BOX);
    jcv_natural_weight w[4];
    jcv_natural_weight snapshot[4];
    jcv_natural_weight exact_snapshot;
    int count = 0;

    TASK_CHECK(n != 0);

    /* 1) Valid symmetric query: four quarters. */
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, 4.0f }, w, 4, &count) == 1);
    TASK_CHECK(count == 4);
    TASK_CHECK(w[0].site == 0 && nat_near(w[0].weight, 0.25, 1e-9));
    memcpy(snapshot, w, sizeof(snapshot));

    /* 2) Unsupported point near the real border ((1,1) cell touches [0,8]^2):
       failure must report 0 and preserve the previous output and count. */
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 1.0f, 1.0f }, w, 4, &count) == 0);
    TASK_CHECK(count == 4);
    TASK_CHECK(memcmp(w, snapshot, sizeof(snapshot)) == 0);

    /* 3) Exactly hitting an original site in between: single weight 1. */
    TASK_CHECK(jcv_natural_weights(n, SYM_PTS[2], w, 4, &count) == 1);
    TASK_CHECK(count == 1);
    TASK_CHECK(w[0].site == 2 && nat_near(w[0].weight, 1.0, 1e-15));
    exact_snapshot = w[0];

    /* 4) Another unsupported point ((7,7) likewise touches the border):
       the one-site result must remain readable. */
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 7.0f, 7.0f }, w, 4, &count) == 0);
    TASK_CHECK(count == 1);
    TASK_CHECK(w[0].site == exact_snapshot.site);
    TASK_CHECK(nat_near(w[0].weight, exact_snapshot.weight, 0.0));

    /* 5) A valid query after the failures works and returns known shares. */
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, 3.0f }, w, 4, &count) == 1);
    TASK_CHECK(count == 4);
    TASK_CHECK(w[0].site == 0 && nat_near(w[0].weight, 3.0 / 8.0, 1e-6));
    TASK_CHECK(w[1].site == 1 && nat_near(w[1].weight, 3.0 / 8.0, 1e-6));
    TASK_CHECK(w[2].site == 2 && nat_near(w[2].weight, 1.0 / 8.0, 1e-6));
    TASK_CHECK(w[3].site == 3 && nat_near(w[3].weight, 1.0 / 8.0, 1e-6));

    jcv_natural_destroy(n);
    return 0;
}

static int case_lifetime_capacity_preservation(void)
{
    jcv_natural* n = jcv_natural_create(SYM_PTS, 4, &SYM_BOX);
    jcv_natural_weight w[4];
    int count;
    int i;

    TASK_CHECK(n != 0);
    for (i = 0; i < 4; ++i)
    {
        w[i].site = -999;
        w[i].weight = -1234.5;
    }
    count = 12345;

    /* Centre needs four weights but capacity is two: explicit failure with the
       caller's buffer and count completely untouched. */
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, 4.0f }, w, 2, &count) == 0);
    TASK_CHECK(count == 12345);
    for (i = 0; i < 2; ++i)
    {
        TASK_CHECK(w[i].site == -999);
        TASK_CHECK(w[i].weight == -1234.5);
    }

    /* Exactly fitting capacity succeeds. */
    count = 0;
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, 4.0f }, w, 4, &count) == 1);
    TASK_CHECK(count == 4);
    TASK_CHECK(w[0].site == 0 && w[3].site == 3);

    /* Zero/negative capacity with a general query and with an exact site all
       fail and preserve the last successful output/count. */
    count = 55;
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, 4.0f }, w, 0, &count) == 0);
    TASK_CHECK(count == 55);
    TASK_CHECK(w[0].site == 0 && nat_near(w[0].weight, 0.25, 1e-9));
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, 4.0f }, w, -1, &count) == 0);
    TASK_CHECK(count == 55);
    TASK_CHECK(jcv_natural_weights(n, SYM_PTS[0], w, 0, &count) == 0);
    TASK_CHECK(count == 55);
    TASK_CHECK(w[0].site == 0 && nat_near(w[0].weight, 0.25, 1e-9));

    /* Capacity larger than needed reports the actual weight count. */
    count = -1;
    TASK_CHECK(jcv_natural_weights(n, SYM_PTS[3], w, 16, &count) == 1);
    TASK_CHECK(count == 1);
    TASK_CHECK(w[0].site == 3 && nat_near(w[0].weight, 1.0, 1e-15));

    jcv_natural_destroy(n);
    return 0;
}

static int case_lifetime_stability_and_reuse(void)
{
    jcv_point points_copy[4];
    jcv_natural* n;
    jcv_natural_weight first[4], again[4], w[8];
    int c_first = 0, c_again = 0;
    static const struct
    {
        jcv_point q;
        int expected_ok;
        int expected_count;
    } batch[] = {
        { { 4.0f, 4.0f }, 1, 4 },
        { { 4.0f, 3.0f }, 1, 4 },
        { { 3.0f, 3.0f }, 1, 4 },
        { { 3.5f, 3.5f }, 1, 4 },
        { { 3.99f, 3.0f }, 1, 4 },
        { { 1.0f, 1.0f }, 0, 0 },  /* unsupported: count preserved by caller */
        { { 6.0f, 6.0f }, 1, 1 },  /* exact site index 2 */
        { { 4.0f, 4.0f }, 1, 4 },
        { { 4.0f, 4.0f }, 1, 4 },
        { { 4.0f, 3.0f }, 1, 4 }
    };
    size_t k;

    memcpy(points_copy, SYM_PTS, sizeof(SYM_PTS));

    n = jcv_natural_create(SYM_PTS, 4, &SYM_BOX);
    TASK_CHECK(n != 0);

    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, 4.0f }, first, 4, &c_first) == 1);
    TASK_CHECK(c_first == 4);

    /* A mixed batch of queries on one long-lived object must stay stable and
       must not mutate the caller's point array. */
    for (k = 0; k < sizeof(batch) / sizeof(batch[0]); ++k)
    {
        int count = (int)k; /* sentinel: failures must preserve it */
        int ok = jcv_natural_weights(n, batch[k].q, w, 8, &count);
        TASK_CHECK(ok == batch[k].expected_ok);
        if (ok)
            TASK_CHECK(count == batch[k].expected_count);
        else
            TASK_CHECK(count == (int)k); /* untouched sentinel */
    }

    /* Repeated identical queries return byte-identical weights: no hidden
       per-query state or accumulating mutation of the owned original diagram. */
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, 4.0f }, again, 4, &c_again) == 1);
    TASK_CHECK(c_again == c_first);
    TASK_CHECK(memcmp(first, again, sizeof(first)) == 0);

    /* The caller's master data is unchanged. */
    TASK_CHECK(memcmp(points_copy, SYM_PTS, sizeof(SYM_PTS)) == 0);

    /* The same weights can drive arbitrary colour fields: reuse the centre
       weights for a constant and an affine field without re-querying. */
    {
        double constant_value = synthesize(first, c_first, constant_color);
        double affine_value = synthesize(first, c_first, sym_affine_color);
        TASK_CHECK(nat_near(constant_value, 7.5, 1e-12));
        TASK_CHECK(nat_near(affine_value, sym_affine_query((jcv_point){ 4.0f, 4.0f }), 1e-9));
    }

    /* Destroy and create again: no global state carries over. */
    jcv_natural_destroy(n);
    n = jcv_natural_create(SYM_PTS, 4, &SYM_BOX);
    TASK_CHECK(n != 0);
    {
        int count = 0;
        TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, 4.0f }, w, 4, &count) == 1);
        TASK_CHECK(count == 4);
        TASK_CHECK(nat_near(w[0].weight, 0.25, 1e-12));
    }
    jcv_natural_destroy(n);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Case registration                                                   */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    { "naturalWeights", "symmetricKnownShares",
      case_weights_symmetric_known_shares },
    { "naturalWeights", "exactSitesAndBadQueries",
      case_weights_exact_sites_and_bad_queries },
    { "naturalWeights", "createValidation",
      case_create_validation },
    { "naturalContinuity", "constantColorAcrossEdge",
      case_continuity_constant_field },
    { "naturalContinuity", "affineColorAcrossEdge",
      case_continuity_affine_field },
    { "naturalContinuity", "weightVectorsStayContinuous",
      case_continuity_weight_vectors },
    { "naturalLifetime", "interleavedFailureExactValid",
      case_lifetime_interleaved_example },
    { "naturalLifetime", "capacityPreservesOutput",
      case_lifetime_capacity_preservation },
    { "naturalLifetime", "stabilityAndWeightReuse",
      case_lifetime_stability_and_reuse }
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
