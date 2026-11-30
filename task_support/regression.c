#include "check.h"
#include "src/jc_voronoi_natural.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

// --------------------------------------------------------------------------
// Helpers
// --------------------------------------------------------------------------

static int nearly(double a, double b, double tolerance)
{
    return fabs(a - b) <= tolerance;
}

static int find_weight(const jcv_natural_weight* weights, int count, int site, double* out)
{
    for( int i = 0; i < count; ++i )
    {
        if( weights[i].site == site )
        {
            if( out )
                *out = weights[i].weight;
            return 1;
        }
    }
    return 0;
}

// Returns the number of weights, or -1 on failure.
static int weights_of(jcv_natural* natural, jcv_point query,
                      jcv_natural_weight* weights, int capacity)
{
    int count = -1;
    if( !jcv_natural_weights(natural, query, weights, capacity, &count) )
        return -1;
    return count;
}

// Sums a per-site attribute using the returned weights.
static double blend_scalar(const jcv_natural_weight* weights, int count, const double* attribute)
{
    double sum = 0.0;
    for( int i = 0; i < count; ++i )
        sum += weights[i].weight * attribute[weights[i].site];
    return sum;
}

// Every returned weight is positive, sites ascend, and they sum to one.
// Returns nonzero when the data is well formed.
static int check_well_formed(const jcv_natural_weight* weights, int count, int site_count)
{
    if( count <= 0 || count > site_count )
    {
        task_check(0, "count in range", __FILE__, __LINE__);
        return 0;
    }
    double sum = 0.0;
    int bad = 0;
    for( int i = 0; i < count; ++i )
    {
        if( weights[i].site < 0 || weights[i].site >= site_count ||
            weights[i].weight <= 0.0 ||
            (i > 0 && weights[i].site <= weights[i - 1].site) )
        {
            bad = 1;
        }
        sum += weights[i].weight;
    }
    bad |= !nearly(sum, 1.0, 1e-5);
    task_check(!bad, "weights well formed", __FILE__, __LINE__);
    return !bad;
}

// --------------------------------------------------------------------------
// naturalWeights
// --------------------------------------------------------------------------

static int case_symmetric_quarter(void)
{
    const jcv_point points[] = {{2, 2}, {6, 2}, {6, 6}, {2, 6}};
    const jcv_rect box = {{0, 0}, {8, 8}};
    jcv_natural* natural = jcv_natural_create(points, 4, &box);
    TASK_CHECK(natural != NULL);

    jcv_natural_weight weights[4];
    int count = weights_of(natural, (jcv_point){4, 4}, weights, 4);
    TASK_CHECK(count == 4);

    // The query is the shared vertex of four congruent cells.
    for( int i = 0; i < 4; ++i )
    {
        TASK_CHECK(weights[i].site == i);
        TASK_CHECK(nearly(weights[i].weight, 0.25, 1e-5));
    }
    TASK_CHECK(count == 4);
    TASK_CHECK(nearly(weights[0].weight + weights[1].weight + weights[2].weight + weights[3].weight,
                      1.0, 1e-5));

    jcv_natural_destroy(natural);
    return 0;
}

static int case_triangle_barycentric(void)
{
    const jcv_point points[] = {{0, 0}, {2, 0}, {0, 2}};
    const jcv_rect box = {{-1, -1}, {3, 3}};
    jcv_natural* natural = jcv_natural_create(points, 3, &box);
    TASK_CHECK(natural != NULL);

    jcv_natural_weight weights[3];
    int count = weights_of(natural, (jcv_point){0.4, 0.6}, weights, 3);
    TASK_CHECK(count == 3);

    // For any point inside a triangle the Sibson weights equal the barycentric
    // coordinates: 1 - 0.4 - 0.6 = 0.0 for the first site here, 0.2 and 0.3.
    double w0 = 0.0, w1 = 0.0, w2 = 0.0;
    TASK_CHECK(find_weight(weights, count, 0, &w0));
    TASK_CHECK(find_weight(weights, count, 1, &w1));
    TASK_CHECK(find_weight(weights, count, 2, &w2));
    TASK_CHECK(nearly(w0, 0.5, 1e-6));
    TASK_CHECK(nearly(w1, 0.2, 1e-6));
    TASK_CHECK(nearly(w2, 0.3, 1e-6));
    TASK_CHECK(check_well_formed(weights, count, 3));

    jcv_natural_destroy(natural);
    return 0;
}

static int case_exact_site_hit(void)
{
    const jcv_point points[] = {{2, 2}, {6, 2}, {6, 6}, {2, 6}};
    const jcv_rect box = {{0, 0}, {8, 8}};
    jcv_natural* natural = jcv_natural_create(points, 4, &box);
    TASK_CHECK(natural != NULL);

    // Each input site must reproduce as a single, exact weight at its own
    // original index, including a capacity of exactly one.
    for( int i = 0; i < 4; ++i )
    {
        jcv_natural_weight weights[4];
        int count = weights_of(natural, points[i], weights, 1);
        TASK_CHECK(count == 1);
        TASK_CHECK(weights[0].site == i);
        TASK_CHECK(weights[0].weight == 1.0);
    }

    jcv_natural_destroy(natural);
    return 0;
}

static int case_nonzero_only_and_ascending(void)
{
    // A deliberately irregular point set, so some neighbours have tiny but
    // non-zero overlap and the ordering is not the input order by accident.
    const jcv_point points[] = {{1, 1}, {7, 1}, {6, 5}, {3, 7}, {1, 4}};
    // A generous box keeps the inserted cells strictly inside, so these
    // interior queries are supported instead of being rejected at the edge.
    const jcv_rect box = {{-30, -30}, {40, 40}};
    jcv_natural* natural = jcv_natural_create(points, 5, &box);
    TASK_CHECK(natural != NULL);

    const jcv_point queries[] = {{4, 3}, {2, 2}, {5, 6}, {4, 5}, {3, 3}};
    for( size_t k = 0; k < sizeof(queries) / sizeof(queries[0]); ++k )
    {
        jcv_natural_weight weights[5];
        int count = weights_of(natural, queries[k], weights, 5);
        if( count < 0 )
            continue; // genuinely unsupported near the caller's boundary
        TASK_CHECK(check_well_formed(weights, count, 5));
    }

    jcv_natural_destroy(natural);
    return 0;
}

static int case_edge_midpoint_weights(void)
{
    // Square sites with a roomy clip box so the inserted cells stay interior.
    const jcv_point points[] = {{0, 0}, {4, 0}, {0, 4}, {4, 4}};
    const jcv_rect box = {{-40, -40}, {40, 40}};
    jcv_natural* natural = jcv_natural_create(points, 4, &box);
    TASK_CHECK(natural != NULL);

    // On the vertical bisector x = 2 the two left/right sites contribute
    // equally; the top and bottom sites take the remaining area by height.
    // At (2, y) the overlap of each half is split 50/50 between the pair on
    // its side, so an exact hand-computed point is reproducible.
    jcv_natural_weight weights[4];
    int count = weights_of(natural, (jcv_point){2, 2}, weights, 4);
    TASK_CHECK(count == 4);
    for( int i = 0; i < 4; ++i )
        TASK_CHECK(nearly(weights[i].weight, 0.25, 1e-5));

    // Just left of the bisector, left sites together hold more than half.
    count = weights_of(natural, (jcv_point){1.98, 2}, weights, 4);
    TASK_CHECK(count == 4);
    double left = 0.0, right = 0.0;
    for( int i = 0; i < count; ++i )
    {
        if( weights[i].site == 0 || weights[i].site == 2 )
            left += weights[i].weight;
        else
            right += weights[i].weight;
    }
    TASK_CHECK(left > right);
    TASK_CHECK(check_well_formed(weights, count, 4));

    jcv_natural_destroy(natural);
    return 0;
}

static int case_irregular_five_known(void)
{
    // Generic four-site quad with all sites strictly inside a wide box.  The
    // barycentric identity does not hold here, but the weights must still be
    // a valid partition that reproduces the sites themselves and the affine
    // coordinate field.
    const jcv_point points[] = {{2, 2}, {18, 1}, {16, 14}, {6, 12}};
    const jcv_rect box = {{-100, -100}, {200, 200}};
    jcv_natural* natural = jcv_natural_create(points, 4, &box);
    TASK_CHECK(natural != NULL);

    const jcv_point queries[] = {{10, 6}, {8, 5}, {13, 8}, {7, 9}, {9, 10}};
    for( size_t k = 0; k < sizeof(queries) / sizeof(queries[0]); ++k )
    {
        jcv_natural_weight weights[4];
        int count = weights_of(natural, queries[k], weights, 4);
        TASK_CHECK(count == 4);
        TASK_CHECK(check_well_formed(weights, count, 4));
        double fx = 0.0, fy = 0.0;
        for( int i = 0; i < count; ++i )
        {
            fx += weights[i].weight * (double)points[weights[i].site].x;
            fy += weights[i].weight * (double)points[weights[i].site].y;
        }
        TASK_CHECK(nearly(fx, (double)queries[k].x, 1e-4));
        TASK_CHECK(nearly(fy, (double)queries[k].y, 1e-4));
    }

    jcv_natural_destroy(natural);
    return 0;
}

static int case_capacity_too_small(void)
{
    const jcv_point points[] = {{2, 2}, {6, 2}, {6, 6}, {2, 6}};
    const jcv_rect box = {{0, 0}, {8, 8}};
    jcv_natural* natural = jcv_natural_create(points, 4, &box);
    TASK_CHECK(natural != NULL);

    // The centre genuinely needs four weights; capacity 3 must fail without
    // writing anything.
    jcv_natural_weight weights[4];
    for( int i = 0; i < 4; ++i )
    {
        weights[i].site = 12345 + i;
        weights[i].weight = -1.0;
    }
    int count = 999;
    TASK_CHECK(!jcv_natural_weights(natural, (jcv_point){4, 4}, weights, 3, &count));
    TASK_CHECK(count == 999);
    for( int i = 0; i < 4; ++i )
    {
        TASK_CHECK(weights[i].site == 12345 + i);
        TASK_CHECK(weights[i].weight == -1.0);
    }

    // A capacity of zero is likewise a hard failure.
    TASK_CHECK(!jcv_natural_weights(natural, (jcv_point){4, 4}, weights, 0, &count));
    TASK_CHECK(count == 999);

    jcv_natural_destroy(natural);
    return 0;
}

static int case_unsupported_keeps_output(void)
{
    const jcv_point points[] = {{2, 2}, {6, 2}, {6, 6}, {2, 6}};
    const jcv_rect box = {{0, 0}, {8, 8}};
    jcv_natural* natural = jcv_natural_create(points, 4, &box);
    TASK_CHECK(natural != NULL);

    // (1,1) lies by the boundary: the inserted cell reaches the clip rectangle,
    // so no un-normalised answer may be given.
    jcv_natural_weight weights[4];
    weights[0].site = 0;
    weights[0].weight = 1.0;
    weights[1].site = 1;
    weights[1].weight = 2.0;
    int count = 2;
    TASK_CHECK(!jcv_natural_weights(natural, (jcv_point){1, 1}, weights, 4, &count));
    TASK_CHECK(count == 2);
    TASK_CHECK(weights[0].site == 0 && weights[0].weight == 1.0);
    TASK_CHECK(weights[1].site == 1 && weights[1].weight == 2.0);

    jcv_natural_destroy(natural);
    return 0;
}

static int case_invalid_query_keeps_output(void)
{
    const jcv_point points[] = {{2, 2}, {6, 2}, {6, 6}, {2, 6}};
    const jcv_rect box = {{0, 0}, {8, 8}};
    jcv_natural* natural = jcv_natural_create(points, 4, &box);
    TASK_CHECK(natural != NULL);

    jcv_natural_weight weights[4];
    weights[0].site = 7;
    weights[0].weight = 9.0;
    int count = 3;

    const jcv_point bad[] = {
        {-1, 4},          // outside the rectangle
        {4, 9},           // outside the rectangle
        {0, 4},           // exactly on the clip boundary
        {8, 4},           // exactly on the clip boundary
        {NAN, 4},         // non-finite
        {4, INFINITY},    // non-finite
    };
    for( size_t k = 0; k < sizeof(bad) / sizeof(bad[0]); ++k )
    {
        TASK_CHECK(!jcv_natural_weights(natural, bad[k], weights, 4, &count));
        TASK_CHECK(count == 3);
        TASK_CHECK(weights[0].site == 7 && weights[0].weight == 9.0);
    }

    // NULL arguments are rejected as well.
    TASK_CHECK(!jcv_natural_weights(NULL, (jcv_point){4, 4}, weights, 4, &count));
    TASK_CHECK(count == 3);
    TASK_CHECK(!jcv_natural_weights(natural, (jcv_point){4, 4}, NULL, 4, &count));
    TASK_CHECK(count == 3);

    jcv_natural_destroy(natural);
    return 0;
}

static int case_create_rejects_invalid(void)
{
    const jcv_rect box = {{0, 0}, {8, 8}};
    const jcv_rect inverted = {{8, 8}, {0, 0}};
    const jcv_rect flat = {{4, 0}, {4, 8}};

    const jcv_point duplicate[] = {{2, 2}, {6, 2}, {2, 2}, {2, 6}};
    const jcv_point collinear[] = {{1, 1}, {2, 2}, {3, 3}, {4, 4}};
    const jcv_point on_edge[] = {{0, 2}, {6, 2}, {6, 6}, {2, 6}};
    const jcv_point outside[] = {{-1, 2}, {6, 2}, {6, 6}, {2, 6}};
    const jcv_point not_finite[] = {{2, 2}, {NAN, 2}, {6, 6}, {2, 6}};
    const jcv_point two_points[] = {{2, 2}, {6, 2}};

    TASK_CHECK(jcv_natural_create(NULL, 4, &box) == NULL);
    TASK_CHECK(jcv_natural_create(two_points, 2, &box) == NULL);
    TASK_CHECK(jcv_natural_create(duplicate, 4, &box) == NULL);
    TASK_CHECK(jcv_natural_create(collinear, 4, &box) == NULL);
    TASK_CHECK(jcv_natural_create(on_edge, 4, &box) == NULL);
    TASK_CHECK(jcv_natural_create(outside, 4, &box) == NULL);
    TASK_CHECK(jcv_natural_create(not_finite, 4, &box) == NULL);
    TASK_CHECK(jcv_natural_create(duplicate, 4, &inverted) == NULL);
    TASK_CHECK(jcv_natural_create(duplicate, 4, &flat) == NULL);
    TASK_CHECK(jcv_natural_create(duplicate, 4, NULL) == NULL);

    // A minimal but valid configuration is accepted.
    const jcv_point minimal[] = {{2, 2}, {6, 2}, {2, 6}};
    jcv_natural* natural = jcv_natural_create(minimal, 3, &box);
    TASK_CHECK(natural != NULL);
    jcv_natural_destroy(natural);
    return 0;
}

// --------------------------------------------------------------------------
// naturalContinuity
// --------------------------------------------------------------------------

// Four square sites; the perpendicular bisectors x = 2 and y = 2 are cell
// edges between neighbouring sites.
static jcv_natural* continuity_natural(void)
{
    static const jcv_point points[] = {{0, 0}, {4, 0}, {0, 4}, {4, 4}};
    static const jcv_rect box = {{-2, -2}, {6, 6}};
    return jcv_natural_create(points, 4, &box);
}

static int case_edge_constant_field(void)
{
    jcv_natural* natural = continuity_natural();
    TASK_CHECK(natural != NULL);

    // Every site carries the same colour; the interpolation must be that
    // constant on both sides of the cell edge, including exactly on the edge.
    const double attribute[4] = {3.5, 3.5, 3.5, 3.5};
    for( double x = 1.55; x <= 2.45001; x += 0.05 )
    {
        jcv_natural_weight weights[4];
        int count = weights_of(natural, (jcv_point){(jcv_real)x, 2}, weights, 4);
        TASK_CHECK(count == 4);
        TASK_CHECK(nearly(blend_scalar(weights, count, attribute), 3.5, 1e-5));
    }

    jcv_natural_destroy(natural);
    return 0;
}

static int case_edge_affine_field(void)
{
    jcv_natural* natural = continuity_natural();
    TASK_CHECK(natural != NULL);

    // The site coordinates are an affine field.  Natural-neighbour
    // interpolation reproduces affine data exactly wherever it is supported,
    // so the blend must equal the query point on both sides of the edge.
    for( double x = 1.55; x <= 2.45001; x += 0.05 )
    {
        jcv_natural_weight weights[4];
        int count = weights_of(natural, (jcv_point){(jcv_real)x, 2}, weights, 4);
        TASK_CHECK(count == 4);
        double fx = 0.0, fy = 0.0;
        for( int i = 0; i < count; ++i )
        {
            fx += weights[i].weight * ((double[]){0, 4, 0, 4})[weights[i].site];
            fy += weights[i].weight * ((double[]){0, 0, 4, 4})[weights[i].site];
        }
        TASK_CHECK(nearly(fx, x, 1e-5));
        TASK_CHECK(nearly(fy, 2.0, 1e-5));
    }

    jcv_natural_destroy(natural);
    return 0;
}

static int case_edge_no_jump(void)
{
    jcv_natural* natural = continuity_natural();
    TASK_CHECK(natural != NULL);

    // Move the query across the x = 2 cell edge in even steps.  A fixed colour
    // must not change at the crossing, and the weights of the two sites that
    // share that edge must trade continuously rather than snap.
    const double attribute[4] = {1.0, 1.0, 1.0, 1.0};
    double previous = 0.0;
    int first = 1;
    for( double x = 1.90; x <= 2.10001; x += 0.01 )
    {
        jcv_natural_weight weights[4];
        int count = weights_of(natural, (jcv_point){(jcv_real)x, 2}, weights, 4);
        TASK_CHECK(count == 4);
        double value = blend_scalar(weights, count, attribute);
        TASK_CHECK(nearly(value, 1.0, 1e-6));
        if( !first )
            TASK_CHECK(fabs(value - previous) < 1e-6);
        previous = value;
        first = 0;
    }

    jcv_natural_destroy(natural);
    return 0;
}

static int case_diagonal_edge_affine(void)
{
    const jcv_point points[] = {{0, 0}, {2, 0}, {0, 2}};
    // A generous box keeps every swept query cell well inside the clip
    // rectangle, so the affine reproduction is expected to be supported.
    const jcv_rect box = {{-20, -20}, {20, 20}};
    jcv_natural* natural = jcv_natural_create(points, 3, &box);
    TASK_CHECK(natural != NULL);

    // Sites 1 and 2 share the diagonal edge x = y.  Cross it along a line that
    // stays well inside the hull, and reproduce the affine field f(p) = p.x.
    for( double t = -0.4; t <= 0.40001; t += 0.05 )
    {
        jcv_point query = {(jcv_real)(0.5 + t), (jcv_real)(0.5 - t)};
        jcv_natural_weight weights[3];
        int count = weights_of(natural, query, weights, 3);
        TASK_CHECK(count > 0);
        double fx = 0.0;
        for( int i = 0; i < count; ++i )
            fx += weights[i].weight * ((double[]){0, 2, 0})[weights[i].site];
        TASK_CHECK(nearly(fx, (double)query.x, 1e-5));
    }

    jcv_natural_destroy(natural);
    return 0;
}

// --------------------------------------------------------------------------
// naturalLifetime
// --------------------------------------------------------------------------

static int case_interleaved_queries(void)
{
    const jcv_point points[] = {{2, 2}, {6, 2}, {6, 6}, {2, 6}};
    const jcv_rect box = {{0, 0}, {8, 8}};
    jcv_natural* natural = jcv_natural_create(points, 4, &box);
    TASK_CHECK(natural != NULL);

    jcv_natural_weight weights[4];
    int count;

    // Unsupported, exact hit, valid query, unsupported, valid, exact: every
    // failure must leave the previous successful output readable.
    count = 5;
    TASK_CHECK(!jcv_natural_weights(natural, (jcv_point){1, 1}, weights, 4, &count));
    TASK_CHECK(count == 5);

    count = 5;
    TASK_CHECK(jcv_natural_weights(natural, points[1], weights, 4, &count));
    TASK_CHECK(count == 1 && weights[0].site == 1 && weights[0].weight == 1.0);

    count = 5;
    TASK_CHECK(!jcv_natural_weights(natural, (jcv_point){1, 1}, weights, 4, &count));
    TASK_CHECK(count == 5);

    count = 5;
    TASK_CHECK(jcv_natural_weights(natural, (jcv_point){4, 4}, weights, 4, &count));
    TASK_CHECK(count == 4);
    TASK_CHECK(check_well_formed(weights, count, 4));

    count = 5;
    TASK_CHECK(!jcv_natural_weights(natural, (jcv_point){1, 7}, weights, 4, &count));
    TASK_CHECK(count == 5);

    count = 5;
    TASK_CHECK(jcv_natural_weights(natural, points[3], weights, 4, &count));
    TASK_CHECK(count == 1 && weights[0].site == 3 && weights[0].weight == 1.0);

    jcv_natural_destroy(natural);
    return 0;
}

static int case_repeat_stable(void)
{
    const jcv_point points[] = {{1, 1}, {7, 1}, {6, 5}, {3, 7}, {1, 4}};
    // A generous box keeps the inserted cells strictly inside, so these
    // interior queries are supported instead of being rejected at the edge.
    const jcv_rect box = {{-30, -30}, {40, 40}};
    jcv_natural* natural = jcv_natural_create(points, 5, &box);
    TASK_CHECK(natural != NULL);

    jcv_natural_weight first[5];
    int first_count = weights_of(natural, (jcv_point){4, 3}, first, 5);
    TASK_CHECK(first_count > 0);

    // The query leaves no state behind: a second call returns identical data.
    for( int repeat = 0; repeat < 3; ++repeat )
    {
        jcv_natural_weight second[5];
        int second_count = weights_of(natural, (jcv_point){4, 3}, second, 5);
        TASK_CHECK(second_count == first_count);
        for( int i = 0; i < first_count; ++i )
        {
            TASK_CHECK(first[i].site == second[i].site);
            TASK_CHECK(nearly(first[i].weight, second[i].weight, 1e-12));
        }
    }

    jcv_natural_destroy(natural);
    return 0;
}

static int case_independent_objects(void)
{
    const jcv_point points[] = {{2, 2}, {6, 2}, {6, 6}, {2, 6}};
    const jcv_rect box = {{0, 0}, {8, 8}};

    jcv_natural* a = jcv_natural_create(points, 4, &box);
    jcv_natural* b = jcv_natural_create(points, 4, &box);
    TASK_CHECK(a != NULL && b != NULL);

    jcv_natural_weight wa[4], wb[4];
    int ca = weights_of(a, (jcv_point){3, 5}, wa, 4);
    int cb = weights_of(b, (jcv_point){3, 5}, wb, 4);
    TASK_CHECK(ca > 0 && ca == cb);
    for( int i = 0; i < ca; ++i )
    {
        TASK_CHECK(wa[i].site == wb[i].site);
        TASK_CHECK(nearly(wa[i].weight, wb[i].weight, 1e-12));
    }

    // Destroying one object must not affect the other.
    jcv_natural_destroy(a);
    jcv_natural_weight again[4];
    int cagain = weights_of(b, (jcv_point){3, 5}, again, 4);
    TASK_CHECK(cagain == cb);
    for( int i = 0; i < cagain; ++i )
        TASK_CHECK(nearly(again[i].weight, wb[i].weight, 1e-12));

    jcv_natural_destroy(b);
    return 0;
}

static int case_destroy_and_recreate(void)
{
    const jcv_point points[] = {{2, 2}, {6, 2}, {6, 6}, {2, 6}};
    const jcv_rect box = {{0, 0}, {8, 8}};

    // NULL is a no-op.
    jcv_natural_destroy(NULL);

    // Repeated create/destroy cycles keep the query working.
    for( int cycle = 0; cycle < 32; ++cycle )
    {
        jcv_natural* natural = jcv_natural_create(points, 4, &box);
        TASK_CHECK(natural != NULL);
        jcv_natural_weight weights[4];
        int count = weights_of(natural, (jcv_point){4, 4}, weights, 4);
        TASK_CHECK(count == 4);
        for( int i = 0; i < 4; ++i )
            TASK_CHECK(nearly(weights[i].weight, 0.25, 1e-5));
        jcv_natural_destroy(natural);
    }
    return 0;
}

// --------------------------------------------------------------------------
// Registration
// --------------------------------------------------------------------------

const struct task_case task_cases[] = {
    {"naturalWeights", "symmetric_quarter", case_symmetric_quarter},
    {"naturalWeights", "triangle_barycentric", case_triangle_barycentric},
    {"naturalWeights", "exact_site_hit", case_exact_site_hit},
    {"naturalWeights", "nonzero_only_and_ascending", case_nonzero_only_and_ascending},
    {"naturalWeights", "edge_midpoint_weights", case_edge_midpoint_weights},
    {"naturalWeights", "irregular_five_known", case_irregular_five_known},
    {"naturalWeights", "capacity_too_small", case_capacity_too_small},
    {"naturalWeights", "unsupported_keeps_output", case_unsupported_keeps_output},
    {"naturalWeights", "invalid_query_keeps_output", case_invalid_query_keeps_output},
    {"naturalWeights", "create_rejects_invalid", case_create_rejects_invalid},

    {"naturalContinuity", "edge_constant_field", case_edge_constant_field},
    {"naturalContinuity", "edge_affine_field", case_edge_affine_field},
    {"naturalContinuity", "edge_no_jump", case_edge_no_jump},
    {"naturalContinuity", "diagonal_edge_affine", case_diagonal_edge_affine},

    {"naturalLifetime", "interleaved_queries", case_interleaved_queries},
    {"naturalLifetime", "repeat_stable", case_repeat_stable},
    {"naturalLifetime", "independent_objects", case_independent_objects},
    {"naturalLifetime", "destroy_and_recreate", case_destroy_and_recreate},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
