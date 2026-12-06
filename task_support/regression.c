// Task regression suite for src/jc_voronoi_natural.{h,c}.
//
// Registers the three groups required by task_support/run.sh:
//   naturalWeights     - known shares on the symmetric four-site example,
//                        exact site hits, nonzero filtering/ordering and
//                        argument / capacity handling
//   naturalContinuity   - queries crossing an original cell edge with constant
//                        and affine colour fields, plus the four-way
//                        cocircular point
//   naturalLifetime     - interleaved unsupported / exact-hit / valid queries,
//                        repeated-query stability, independent handles and
//                        create/destroy cycles

#include "check.h"

#include "src/jc_voronoi_natural.h"

#include <math.h>
#include <string.h>

#define NAT_TEST_EPS 1e-5
#define NAT_FIELD_EPS 1e-3

static const jcv_point kSymPoints[4] = {
    { 2.0f, 2.0f },   // 0 bottom-left
    { 6.0f, 2.0f },   // 1 bottom-right
    { 6.0f, 6.0f },   // 2 top-right
    { 2.0f, 6.0f }    // 3 top-left
};
static const jcv_rect kSymRect = { { 0.0f, 0.0f }, { 8.0f, 8.0f } };

static double nat_synth_const(const jcv_natural_weight* w, int count, double value)
{
    double sum = 0.0;
    int i;
    for (i = 0; i < count; ++i)
        sum += w[i].weight * value;
    return sum;
}

// Affine per-site attribute f(p) = a*p.x + b*p.y + c.
static double nat_site_field(const jcv_point* p, double a, double b, double c)
{
    return a * (double)p->x + b * (double)p->y + c;
}

static double nat_synth_field(const jcv_natural_weight* w, int count,
                              const jcv_point* sites, double a, double b, double c)
{
    double sum = 0.0;
    int i;
    for (i = 0; i < count; ++i)
        sum += w[i].weight * nat_site_field(&sites[w[i].site], a, b, c);
    return sum;
}

static int nat_find_weight(const jcv_natural_weight* w, int count, int site, double* out)
{
    int i;
    for (i = 0; i < count; ++i)
    {
        if (w[i].site == site)
        {
            if (out) *out = w[i].weight;
            return 1;
        }
    }
    return 0;
}

static int nat_weights_equal(const jcv_natural_weight* a, const jcv_natural_weight* b, int count)
{
    int i;
    for (i = 0; i < count; ++i)
    {
        if (a[i].site != b[i].site)
            return 0;
        if (fabs(a[i].weight - b[i].weight) > 1e-12)
            return 0;
    }
    return 1;
}

// ---------------------------------------------------------------------------
// naturalWeights
// ---------------------------------------------------------------------------

static int case_symmetric_known_shares(void)
{
    jcv_natural* n = jcv_natural_create(kSymPoints, 4, &kSymRect);
    jcv_natural_weight w[8];
    int count = 0;
    int i;
    double sum;

    TASK_CHECK(n != 0);

    // Centre of the symmetric four-site square: the four cells meet at the
    // cocircular four-way vertex and the inserted cell is a diamond whose four
    // intersection triangles have equal area -> each share is exactly 1/4.
    count = -1;
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, 4.0f }, w, 8, &count) == 1);
    TASK_CHECK(count == 4);
    sum = 0.0;
    for (i = 0; i < 4; ++i)
    {
        TASK_CHECK(w[i].site == i); // ascending original input order
        TASK_CHECK(fabs(w[i].weight - 0.25) < NAT_TEST_EPS);
        TASK_CHECK(w[i].weight >= 0.0 && w[i].weight <= 1.0);
        sum += w[i].weight;
    }
    TASK_CHECK(fabs(sum - 1.0) < 1e-6);

    // q = (3,3): hand-computed intersection areas are 4.5, 1.5, 0.5, 1.5 over
    // the new cell area 8, i.e. shares 9/16, 3/16, 1/16, 3/16.
    count = 0;
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 3.0f, 3.0f }, w, 8, &count) == 1);
    TASK_CHECK(count == 4);
    {
        const double expected[4] = { 9.0 / 16.0, 3.0 / 16.0, 1.0 / 16.0, 3.0 / 16.0 };
        sum = 0.0;
        for (i = 0; i < 4; ++i)
        {
            TASK_CHECK(w[i].site == i);
            TASK_CHECK(fabs(w[i].weight - expected[i]) < NAT_TEST_EPS);
            sum += w[i].weight;
        }
        TASK_CHECK(fabs(sum - 1.0) < 1e-6);
    }

    // Mirror query q = (5,3) swaps the left/right site roles.
    count = 0;
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 5.0f, 3.0f }, w, 8, &count) == 1);
    TASK_CHECK(count == 4);
    {
        const double expected[4] = { 3.0 / 16.0, 9.0 / 16.0, 3.0 / 16.0, 1.0 / 16.0 };
        for (i = 0; i < 4; ++i)
        {
            TASK_CHECK(w[i].site == i);
            TASK_CHECK(fabs(w[i].weight - expected[i]) < NAT_TEST_EPS);
        }
    }

    jcv_natural_destroy(n);
    return 0;
}

static int case_exact_site_hit(void)
{
    jcv_natural* n = jcv_natural_create(kSymPoints, 4, &kSymRect);
    jcv_natural_weight w[4];
    int count = -1;
    int i;

    TASK_CHECK(n != 0);

    // A query identical to an original site returns the single weight 1 for
    // that site, regardless of the general area machinery.
    for (i = 0; i < 4; ++i)
    {
        count = -7;
        w[0].site = -100;
        w[0].weight = -1.0;
        TASK_CHECK(jcv_natural_weights(n, kSymPoints[i], w, 4, &count) == 1);
        TASK_CHECK(count == 1);
        TASK_CHECK(w[0].site == i);
        TASK_CHECK(w[0].weight == 1.0);
    }

    // Same coordinates written as fresh literals still match exactly.
    count = 0;
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 6.0f, 6.0f }, w, 4, &count) == 1);
    TASK_CHECK(count == 1 && w[0].site == 2 && w[0].weight == 1.0);

    jcv_natural_destroy(n);
    return 0;
}

static int case_nonzero_filtering_and_order(void)
{
    // Five sites: the symmetric square plus a distant top-left site whose
    // original cell does not overlap the central query's inserted cell.
    const jcv_point pts[5] = {
        { 2.0f, 2.0f }, { 6.0f, 2.0f }, { 6.0f, 6.0f }, { 2.0f, 6.0f },
        { 0.5f, 7.5f }
    };
    jcv_natural* n = jcv_natural_create(pts, 5, &kSymRect);
    jcv_natural_weight w[8];
    int count = 0;
    int i;
    double sum = 0.0;

    TASK_CHECK(n != 0);
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, 4.0f }, w, 8, &count) == 1);
    // Only the four square sites have positive overlap; site 4 is dropped.
    TASK_CHECK(count == 4);
    for (i = 0; i < count; ++i)
    {
        TASK_CHECK(w[i].site == i);
        TASK_CHECK(fabs(w[i].weight - 0.25) < NAT_TEST_EPS);
        sum += w[i].weight;
    }
    TASK_CHECK(fabs(sum - 1.0) < 1e-6);
    TASK_CHECK(nat_find_weight(w, count, 4, 0) == 0);

    jcv_natural_destroy(n);
    return 0;
}

static int case_invalid_arguments_and_capacity(void)
{
    const jcv_point collinear[3] = { { 1.0f, 1.0f }, { 3.0f, 3.0f }, { 5.0f, 5.0f } };
    const jcv_point duplicate[3] = { { 2.0f, 2.0f }, { 2.0f, 2.0f }, { 6.0f, 6.0f } };
    const jcv_point outside[3] = { { 2.0f, 2.0f }, { 6.0f, 2.0f }, { 9.0f, 6.0f } };
    const jcv_point on_boundary[3] = { { 0.0f, 2.0f }, { 6.0f, 2.0f }, { 6.0f, 6.0f } };
    const jcv_point nanp[3] = { { (float)NAN, 2.0f }, { 6.0f, 2.0f }, { 6.0f, 6.0f } };
    const jcv_point infp[3] = { { 2.0f, (float)INFINITY }, { 6.0f, 2.0f }, { 6.0f, 6.0f } };
    const jcv_rect degenerate = { { 4.0f, 4.0f }, { 4.0f, 8.0f } };
    const jcv_rect inverted = { { 8.0f, 8.0f }, { 0.0f, 0.0f } };
    const jcv_rect nanrect = { { (float)NAN, 0.0f }, { 8.0f, 8.0f } };

    TASK_CHECK(jcv_natural_create(0, 4, &kSymRect) == 0);
    TASK_CHECK(jcv_natural_create(kSymPoints, 4, 0) == 0);
    TASK_CHECK(jcv_natural_create(kSymPoints, 2, &kSymRect) == 0);
    TASK_CHECK(jcv_natural_create(kSymPoints, 0, &kSymRect) == 0);
    TASK_CHECK(jcv_natural_create(collinear, 3, &kSymRect) == 0);
    TASK_CHECK(jcv_natural_create(duplicate, 3, &kSymRect) == 0);
    TASK_CHECK(jcv_natural_create(outside, 3, &kSymRect) == 0);
    TASK_CHECK(jcv_natural_create(on_boundary, 3, &kSymRect) == 0);
    TASK_CHECK(jcv_natural_create(nanp, 3, &kSymRect) == 0);
    TASK_CHECK(jcv_natural_create(infp, 3, &kSymRect) == 0);
    TASK_CHECK(jcv_natural_create(kSymPoints, 4, &degenerate) == 0);
    TASK_CHECK(jcv_natural_create(kSymPoints, 4, &inverted) == 0);
    TASK_CHECK(jcv_natural_create(kSymPoints, 4, &nanrect) == 0);
    jcv_natural_destroy(0);

    {
        jcv_natural* n = jcv_natural_create(kSymPoints, 4, &kSymRect);
        jcv_natural_weight w[4];
        int count = 123;
        int i;
        TASK_CHECK(n != 0);

        // Bad call shapes must fail without touching output/count.
        w[0].site = -5; w[0].weight = -9.0;
        TASK_CHECK(jcv_natural_weights(0, (jcv_point){ 4.0f, 4.0f }, w, 4, &count) == 0);
        TASK_CHECK(count == 123 && w[0].site == -5 && w[0].weight == -9.0);
        TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, 4.0f }, 0, 4, &count) == 0);
        TASK_CHECK(count == 123);
        TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, 4.0f }, w, 0, &count) == 0);
        TASK_CHECK(count == 123);
        TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, 4.0f }, w, -1, &count) == 0);
        TASK_CHECK(count == 123);
        TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, 4.0f }, w, 4, 0) == 0);
        TASK_CHECK(jcv_natural_weights(n, (jcv_point){ (float)NAN, 4.0f }, w, 4, &count) == 0);
        TASK_CHECK(count == 123 && w[0].site == -5 && w[0].weight == -9.0);

        // Capacity smaller than the four results: fail and preserve the
        // caller's array and count.
        for (i = 0; i < 4; ++i) { w[i].site = -7; w[i].weight = -3.0; }
        count = 55;
        TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, 4.0f }, w, 1, &count) == 0);
        TASK_CHECK(count == 55);
        for (i = 0; i < 4; ++i) TASK_CHECK(w[i].site == -7 && w[i].weight == -3.0);
        TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, 4.0f }, w, 3, &count) == 0);
        TASK_CHECK(count == 55);
        for (i = 0; i < 4; ++i) TASK_CHECK(w[i].site == -7 && w[i].weight == -3.0);

        // Exactly the right capacity succeeds.
        count = 0;
        TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, 4.0f }, w, 4, &count) == 1);
        TASK_CHECK(count == 4);
        for (i = 0; i < 4; ++i) TASK_CHECK(w[i].site == i);

        jcv_natural_destroy(n);
    }
    return 0;
}

// ---------------------------------------------------------------------------
// naturalContinuity
// ---------------------------------------------------------------------------

static int case_constant_field_across_edge(void)
{
    jcv_natural* n = jcv_natural_create(kSymPoints, 4, &kSymRect);
    jcv_natural_weight w[8];
    int count = 0;
    int k;
    const double colour = 0.731; // Constant attribute shared by every site
    double previous = 0.0;
    double max_step = 0.0;

    TASK_CHECK(n != 0);

    // Sweep horizontally through q=(4,3), which lies on the original edge
    // x=4 separating sites 0 and 1. Range stays inside the supported region.
    for (k = 0; k <= 100; ++k)
    {
        double x = 3.0 + 2.0 * (double)k / 100.0;
        jcv_point q = { (float)x, 3.0f };
        double blended;
        TASK_CHECK(jcv_natural_weights(n, q, w, 8, &count) == 1);
        TASK_CHECK(count == 4);
        blended = nat_synth_const(w, count, colour);
        TASK_CHECK(fabs(blended - colour) < 1e-6); // weights sum to one
        if (k > 0)
        {
            double step = fabs(blended - previous);
            if (step > max_step) max_step = step;
        }
        previous = blended;
    }
    // A constant field must stay exactly constant along the whole sweep; the
    // nearest-cell scheme would switch colour at x=4 instead.
    TASK_CHECK(max_step < 1e-6);

    // One-sided samples immediately around the edge point agree with the
    // edge value (no jump at the cell boundary).
    {
        jcv_natural_weight wl[8], wr[8], we[8];
        int cl = 0, cr = 0, ce = 0;
        double vl, vr, ve;
        TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 3.99f, 3.0f }, wl, 8, &cl) == 1);
        TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.01f, 3.0f }, wr, 8, &cr) == 1);
        TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, 3.0f }, we, 8, &ce) == 1);
        vl = nat_synth_const(wl, cl, colour);
        vr = nat_synth_const(wr, cr, colour);
        ve = nat_synth_const(we, ce, colour);
        TASK_CHECK(fabs(vl - colour) < 1e-6);
        TASK_CHECK(fabs(vr - colour) < 1e-6);
        TASK_CHECK(fabs(ve - colour) < 1e-6);
        TASK_CHECK(fabs(vl - vr) < 1e-6);
    }

    jcv_natural_destroy(n);
    return 0;
}

static int case_affine_field_linear_precision(void)
{
    jcv_natural* n = jcv_natural_create(kSymPoints, 4, &kSymRect);
    jcv_natural_weight w[8];
    int count = 0;
    int k;
    const double a = 0.5;
    const double b = -1.25;
    const double c = 3.0;
    double max_err = 0.0;
    double max_step = 0.0;
    double previous = 0.0;

    TASK_CHECK(n != 0);

    // Horizontal sweep crossing the x=4 cell edge at y=3. Sibson weights
    // reproduce affine fields exactly (up to the float geometry pipeline).
    for (k = 0; k <= 100; ++k)
    {
        double x = 3.0 + 2.0 * (double)k / 100.0;
        jcv_point q = { (float)x, 3.0f };
        double blended, expected, err;
        TASK_CHECK(jcv_natural_weights(n, q, w, 8, &count) == 1);
        blended = nat_synth_field(w, count, kSymPoints, a, b, c);
        expected = nat_site_field(&q, a, b, c);
        err = fabs(blended - expected);
        if (err > max_err) max_err = err;
        TASK_CHECK(err < NAT_FIELD_EPS);
        if (k > 0)
        {
            double step = fabs(blended - previous);
            if (step > max_step) max_step = step;
            // Step is dx=0.02 with gradient x-coefficient 0.5 -> ~0.01; a
            // hard cell switch would produce steps of order 1-2.
            TASK_CHECK(step < 0.05);
        }
        previous = blended;
    }
    TASK_CHECK(max_err < NAT_FIELD_EPS);
    TASK_CHECK(max_step < 0.05);

    // At the edge crossing itself the two bordering sites get equal shares
    // by the square's reflection symmetry.
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, 3.0f }, w, 8, &count) == 1);
    {
        double w0 = 0.0, w1 = 0.0;
        TASK_CHECK(nat_find_weight(w, count, 0, &w0));
        TASK_CHECK(nat_find_weight(w, count, 1, &w1));
        TASK_CHECK(fabs(w0 - w1) < 1e-6);
        TASK_CHECK(fabs(w0 - 0.375) < NAT_TEST_EPS);
        TASK_CHECK(fabs(w1 - 0.375) < NAT_TEST_EPS);
    }

    // One-sided continuity of the affine synthesis across the edge.
    {
        jcv_natural_weight wl[8], wr[8];
        int cl = 0, cr = 0;
        double vl, vr, edge_value;
        TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 3.99f, 3.0f }, wl, 8, &cl) == 1);
        TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.01f, 3.0f }, wr, 8, &cr) == 1);
        vl = nat_synth_field(wl, cl, kSymPoints, a, b, c);
        vr = nat_synth_field(wr, cr, kSymPoints, a, b, c);
        edge_value = a * 4.0 + b * 3.0 + c;
        TASK_CHECK(fabs(vl - edge_value) < 0.02);
        TASK_CHECK(fabs(vr - edge_value) < 0.02);
        TASK_CHECK(fabs(vl - vr) < 0.02);
    }

    jcv_natural_destroy(n);
    return 0;
}

static int case_affine_through_cocircular_center(void)
{
    jcv_natural* n = jcv_natural_create(kSymPoints, 4, &kSymRect);
    jcv_natural_weight w[8];
    int count = 0;
    int k;
    const double a = -0.7;
    const double b = 1.1;
    const double c = -2.0;
    double max_err = 0.0;

    TASK_CHECK(n != 0);

    // Diagonal sweep x=y through (4,4), the four-site equidistant point that
    // makes nearest-cell colouring swap blocks. Our area weights stay valid
    // and the affine field is reproduced on every sample.
    for (k = 0; k <= 64; ++k)
    {
        double t = 3.2 + 1.6 * (double)k / 64.0;
        jcv_point q = { (float)t, (float)t };
        double blended, expected, err;
        TASK_CHECK(jcv_natural_weights(n, q, w, 8, &count) == 1);
        TASK_CHECK(count == 4);
        blended = nat_synth_field(w, count, kSymPoints, a, b, c);
        expected = a * t + b * t + c;
        err = fabs(blended - expected);
        if (err > max_err) max_err = err;
        TASK_CHECK(err < NAT_FIELD_EPS);
    }
    TASK_CHECK(max_err < NAT_FIELD_EPS);

    // Exactly at the four-way point the known symmetric shares hold.
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, 4.0f }, w, 8, &count) == 1);
    TASK_CHECK(count == 4);
    for (k = 0; k < 4; ++k)
        TASK_CHECK(w[k].site == k && fabs(w[k].weight - 0.25) < NAT_TEST_EPS);

    jcv_natural_destroy(n);
    return 0;
}

// ---------------------------------------------------------------------------
// naturalLifetime
// ---------------------------------------------------------------------------

static int case_interleaved_unsupported_hit_valid(void)
{
    jcv_natural* n = jcv_natural_create(kSymPoints, 4, &kSymRect);
    jcv_natural_weight w[4];
    jcv_natural_weight saved[4];
    int count = 42;
    int saved_count;
    int i;

    TASK_CHECK(n != 0);

    // 1) Unsupported point near the bottom-left rectangle corner: the inserted
    //    cell touches the clip rectangle. Failure must preserve sentinel output.
    w[0].site = -11; w[0].weight = -0.5;
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 1.0f, 1.0f }, w, 4, &count) == 0);
    TASK_CHECK(count == 42);
    TASK_CHECK(w[0].site == -11 && w[0].weight == -0.5);

    // 2) Exact site hit (top-right site index 2).
    count = -1;
    TASK_CHECK(jcv_natural_weights(n, kSymPoints[2], w, 4, &count) == 1);
    TASK_CHECK(count == 1 && w[0].site == 2 && w[0].weight == 1.0);

    // 3) Valid central query with the known four-way shares.
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, 4.0f }, w, 4, &count) == 1);
    TASK_CHECK(count == 4);
    for (i = 0; i < 4; ++i)
        TASK_CHECK(w[i].site == i && fabs(w[i].weight - 0.25) < NAT_TEST_EPS);

    // 4) Another unsupported point must leave the quarter result readable.
    saved_count = count;
    memcpy(saved, w, sizeof(w));
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 0.2f, 0.2f }, w, 4, &count) == 0);
    TASK_CHECK(count == saved_count);
    for (i = 0; i < 4; ++i)
        TASK_CHECK(w[i].site == saved[i].site && w[i].weight == saved[i].weight);

    // 5) Exact hit of a different site, then a valid off-centre query.
    TASK_CHECK(jcv_natural_weights(n, kSymPoints[0], w, 4, &count) == 1);
    TASK_CHECK(count == 1 && w[0].site == 0 && w[0].weight == 1.0);
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 3.0f, 3.0f }, w, 4, &count) == 1);
    TASK_CHECK(count == 4);
    TASK_CHECK(w[0].site == 0 && fabs(w[0].weight - 9.0 / 16.0) < NAT_TEST_EPS);
    TASK_CHECK(w[1].site == 1 && fabs(w[1].weight - 3.0 / 16.0) < NAT_TEST_EPS);
    TASK_CHECK(w[2].site == 2 && fabs(w[2].weight - 1.0 / 16.0) < NAT_TEST_EPS);
    TASK_CHECK(w[3].site == 3 && fabs(w[3].weight - 3.0 / 16.0) < NAT_TEST_EPS);

    // 6) Unsupported near the opposite corner, preserving the last result.
    saved_count = count;
    memcpy(saved, w, sizeof(w));
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 7.5f, 7.5f }, w, 4, &count) == 0);
    TASK_CHECK(count == saved_count);
    for (i = 0; i < 4; ++i)
        TASK_CHECK(w[i].site == saved[i].site && w[i].weight == saved[i].weight);

    // 7) The object is still fully usable after all the interleaving.
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, 4.0f }, w, 4, &count) == 1);
    TASK_CHECK(count == 4);
    for (i = 0; i < 4; ++i)
        TASK_CHECK(w[i].site == i && fabs(w[i].weight - 0.25) < NAT_TEST_EPS);

    jcv_natural_destroy(n);
    return 0;
}

static int case_repeated_queries_and_independent_handles(void)
{
    const jcv_point input_backup[4] = {
        kSymPoints[0], kSymPoints[1], kSymPoints[2], kSymPoints[3]
    };
    jcv_natural* a = jcv_natural_create(kSymPoints, 4, &kSymRect);
    jcv_natural* b = 0;
    jcv_natural_weight first[8], again[8], other[8];
    int first_count = 0, again_count = 0, other_count = 0;
    int rep;

    TASK_CHECK(a != 0);

    // Repeated queries on the same owning object are deterministic and do not
    // mutate the original point data.
    TASK_CHECK(jcv_natural_weights(a, (jcv_point){ 3.7f, 4.2f }, first, 8, &first_count) == 1);
    TASK_CHECK(first_count == 4);
    for (rep = 0; rep < 20; ++rep)
    {
        int c = 0;
        TASK_CHECK(jcv_natural_weights(a, (jcv_point){ 3.7f, 4.2f }, again, 8, &c) == 1);
        TASK_CHECK(c == first_count);
        TASK_CHECK(nat_weights_equal(again, first, first_count));
        // Interleave with a different query and a failure.
        TASK_CHECK(jcv_natural_weights(a, (jcv_point){ 1.0f, 1.0f }, other, 8, &c) == 0);
    }
    TASK_CHECK(memcmp(kSymPoints, input_backup, sizeof(kSymPoints)) == 0);

    // A second independent handle from the same inputs yields the same weights.
    b = jcv_natural_create(kSymPoints, 4, &kSymRect);
    TASK_CHECK(b != 0);
    TASK_CHECK(jcv_natural_weights(b, (jcv_point){ 3.7f, 4.2f }, other, 8, &other_count) == 1);
    TASK_CHECK(other_count == first_count);
    TASK_CHECK(nat_weights_equal(other, first, first_count));

    // Destroying one handle must not affect the other.
    jcv_natural_destroy(b);
    b = 0;
    TASK_CHECK(jcv_natural_weights(a, (jcv_point){ 4.0f, 4.0f }, again, 8, &again_count) == 1);
    TASK_CHECK(again_count == 4);
    for (rep = 0; rep < 4; ++rep)
        TASK_CHECK(again[rep].site == rep && fabs(again[rep].weight - 0.25) < NAT_TEST_EPS);

    jcv_natural_destroy(a);
    return 0;
}

static int case_create_destroy_cycles(void)
{
    // Alternate small valid configurations and exercise every query outcome.
    const jcv_point tri[3] = { { 2.0f, 2.0f }, { 8.0f, 2.0f }, { 5.0f, 8.0f } };
    const jcv_rect tri_rect = { { 0.0f, 0.0f }, { 10.0f, 10.0f } };
    jcv_natural_weight w[8];
    int cycle;

    for (cycle = 0; cycle < 200; ++cycle)
    {
        jcv_natural* n;
        int count = 0;
        if ((cycle & 1) == 0)
        {
            n = jcv_natural_create(kSymPoints, 4, &kSymRect);
            TASK_CHECK(n != 0);
            TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 4.0f, 4.0f }, w, 8, &count) == 1);
            TASK_CHECK(count == 4);
            TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 1.0f, 1.0f }, w, 8, &count) == 0);
            TASK_CHECK(jcv_natural_weights(n, kSymPoints[cycle & 3], w, 8, &count) == 1);
            TASK_CHECK(count == 1);
        }
        else
        {
            n = jcv_natural_create(tri, 3, &tri_rect);
            TASK_CHECK(n != 0);
            // Interior query of the triangle: three positive weights.
            TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 5.0f, 4.0f }, w, 8, &count) == 1);
            TASK_CHECK(count == 3);
            TASK_CHECK(w[0].site == 0 && w[1].site == 1 && w[2].site == 2);
            TASK_CHECK(jcv_natural_weights(n, (jcv_point){ 0.2f, 0.2f }, w, 8, &count) == 0);
        }
        jcv_natural_destroy(n);
        jcv_natural_destroy(0);
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Registration consumed by task_support/driver.c
// ---------------------------------------------------------------------------

const struct task_case task_cases[] = {
    { "naturalWeights", "symmetricFourKnownShares",       case_symmetric_known_shares },
    { "naturalWeights", "exactSiteHitSingleWeight",        case_exact_site_hit },
    { "naturalWeights", "nonzeroFilteringAndOrder",        case_nonzero_filtering_and_order },
    { "naturalWeights", "invalidArgumentsAndCapacity",     case_invalid_arguments_and_capacity },

    { "naturalContinuity", "constantFieldAcrossEdge",      case_constant_field_across_edge },
    { "naturalContinuity", "affineFieldLinearPrecision",   case_affine_field_linear_precision },
    { "naturalContinuity", "affineThroughCocircularCenter", case_affine_through_cocircular_center },

    { "naturalLifetime", "interleavedUnsupportedHitValid", case_interleaved_unsupported_hit_valid },
    { "naturalLifetime", "repeatedQueriesAndHandles",      case_repeated_queries_and_independent_handles },
    { "naturalLifetime", "createDestroyCycles",            case_create_destroy_cycles }
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
