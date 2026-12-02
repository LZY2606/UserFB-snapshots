#include "check.h"
#include "src/jc_voronoi_natural.h"
#include <math.h>
#include <stddef.h>

// Shared fixture: four sites on a square inside an 8x8 clipping box.
static const jcv_point k_sites[4] = {{2,2},{6,2},{6,6},{2,6}};
static const jcv_rect k_box = {{0,0},{8,8}};

static int nearly(double a, double b, double tol) {
    return fabs(a - b) <= tol;
}

static double weight_of(const jcv_natural_weight* w, int count, int site) {
    for (int i = 0; i < count; ++i)
        if (w[i].site == site)
            return w[i].weight;
    return 0.0;
}

static double sum_weights(const jcv_natural_weight* w, int count) {
    double s = 0.0;
    for (int i = 0; i < count; ++i)
        s += w[i].weight;
    return s;
}

// ---------------------------------------------------------------- weights

static int case_symmetric_quarters(void) {
    jcv_natural* n = jcv_natural_create(k_sites, 4, &k_box);
    TASK_CHECK(n != NULL);
    jcv_natural_weight w[4];
    int count = -1;
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){4,4}, w, 4, &count));
    TASK_CHECK(count == 4);
    for (int i = 0; i < 4; ++i) {
        TASK_CHECK(w[i].site == i); // ascending input order
        TASK_CHECK(nearly(w[i].weight, 0.25, 1e-6));
    }
    TASK_CHECK(nearly(sum_weights(w, count), 1.0, 1e-9));
    jcv_natural_destroy(n);
    return 0;
}

static int case_offcenter_known_shares(void) {
    jcv_natural* n = jcv_natural_create(k_sites, 4, &k_box);
    TASK_CHECK(n != NULL);
    // Inserted cell of (3,3) is the square (4,1),(5,4),(4,5),(1,4) with area
    // 8. Its overlaps with the four original cells are 4.5, 1.5, 0.5, 1.5.
    const double expected[4] = {4.5/8.0, 1.5/8.0, 0.5/8.0, 1.5/8.0};
    jcv_natural_weight w[4];
    int count = -1;
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){3,3}, w, 4, &count));
    TASK_CHECK(count == 4);
    for (int i = 0; i < count; ++i)
        TASK_CHECK(nearly(w[i].weight, expected[w[i].site], 1e-6));
    TASK_CHECK(nearly(sum_weights(w, count), 1.0, 1e-9));
    // Sibson weights reproduce the query position from the site coordinates.
    double rx = 0.0, ry = 0.0;
    for (int i = 0; i < count; ++i) {
        rx += w[i].weight * k_sites[w[i].site].x;
        ry += w[i].weight * k_sites[w[i].site].y;
    }
    TASK_CHECK(nearly(rx, 3.0, 1e-5));
    TASK_CHECK(nearly(ry, 3.0, 1e-5));
    jcv_natural_destroy(n);
    return 0;
}

// ------------------------------------------------------------- continuity

static int case_constant_field_across_edge(void) {
    jcv_natural* n = jcv_natural_create(k_sites, 4, &k_box);
    TASK_CHECK(n != NULL);
    // Sweep q across the cell boundary x = 4; a constant field must stay
    // constant and the weights must stay a partition of unity.
    for (int step = 0; step <= 20; ++step) {
        jcv_point q = {3.5f + 0.05f * step, 4.0f};
        jcv_natural_weight w[4];
        int count = -1;
        TASK_CHECK(jcv_natural_weights(n, q, w, 4, &count));
        TASK_CHECK(count >= 2);
        TASK_CHECK(nearly(sum_weights(w, count), 1.0, 1e-5));
        double value = 0.0;
        for (int i = 0; i < count; ++i)
            value += w[i].weight * 4.0; // every site carries the same color
        TASK_CHECK(nearly(value, 4.0, 1e-5));
    }
    jcv_natural_destroy(n);
    return 0;
}

static int case_affine_field_across_edge(void) {
    jcv_natural* n = jcv_natural_create(k_sites, 4, &k_box);
    TASK_CHECK(n != NULL);
    // f(x,y) = 2x - 3y + 5 must be reproduced exactly by the weights, also
    // while crossing the cell boundary x = 4, and weights must move smoothly.
    jcv_natural_weight prev[4];
    int prev_count = 0;
    for (int step = 0; step <= 20; ++step) {
        jcv_point q = {3.5f + 0.05f * step, 4.0f};
        jcv_natural_weight w[4];
        int count = -1;
        TASK_CHECK(jcv_natural_weights(n, q, w, 4, &count));
        double value = 0.0;
        for (int i = 0; i < count; ++i) {
            const jcv_point* s = &k_sites[w[i].site];
            value += w[i].weight * (2.0 * s->x - 3.0 * s->y + 5.0);
        }
        TASK_CHECK(nearly(value, 2.0 * q.x - 3.0 * q.y + 5.0, 1e-3));
        if (step > 0) {
            for (int site = 0; site < 4; ++site) {
                double d = weight_of(w, count, site) - weight_of(prev, prev_count, site);
                TASK_CHECK(fabs(d) < 0.2); // no nearest-site style jumps
            }
        }
        for (int i = 0; i < count; ++i)
            prev[i] = w[i];
        prev_count = count;
    }
    jcv_natural_destroy(n);
    return 0;
}

// --------------------------------------------------------------- lifetime

static int case_interleaved_support(void) {
    jcv_natural* n = jcv_natural_create(k_sites, 4, &k_box);
    TASK_CHECK(n != NULL);
    jcv_natural_weight w[4];
    int count = -1;

    // Valid query first.
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){4,4}, w, 4, &count));
    TASK_CHECK(count == 4);
    jcv_natural_weight first[4];
    for (int i = 0; i < 4; ++i)
        first[i] = w[i];

    // Unsupported: the inserted cell of (1,1) reaches the clipping
    // rectangle. Output and count must survive the failure.
    TASK_CHECK(!jcv_natural_weights(n, (jcv_point){1,1}, w, 4, &count));
    TASK_CHECK(count == 4);
    for (int i = 0; i < 4; ++i)
        TASK_CHECK(w[i].site == first[i].site && w[i].weight == first[i].weight);

    // Exact hit on a site collapses to a single weight of 1.
    TASK_CHECK(jcv_natural_weights(n, k_sites[2], w, 4, &count));
    TASK_CHECK(count == 1 && w[0].site == 2 && w[0].weight == 1.0);

    // Another unsupported point keeps the exact-hit output readable.
    TASK_CHECK(!jcv_natural_weights(n, (jcv_point){7,7}, w, 4, &count));
    TASK_CHECK(count == 1 && w[0].site == 2 && w[0].weight == 1.0);

    // The base diagram is untouched by queries: repeating the first query
    // reproduces it exactly.
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){4,4}, w, 4, &count));
    TASK_CHECK(count == 4);
    for (int i = 0; i < 4; ++i)
        TASK_CHECK(w[i].site == first[i].site && w[i].weight == first[i].weight);

    jcv_natural_destroy(n);
    return 0;
}

static int case_invalid_inputs(void) {
    const jcv_point too_few[2] = {{2,2},{6,2}};
    const jcv_point collinear[3] = {{1,1},{4,4},{6,6}};
    const jcv_point duplicate[3] = {{2,2},{2,2},{5,5}};
    const jcv_point outside[3] = {{2,2},{6,2},{9,4}};
    const jcv_point on_border[3] = {{2,2},{6,2},{0,4}};
    const jcv_point nan_point[3] = {{2,2},{6,2},{NAN,4}};
    const jcv_rect degenerate = {{0,0},{0,8}};
    const jcv_rect inverted = {{8,8},{0,0}};

    TASK_CHECK(jcv_natural_create(NULL, 4, &k_box) == NULL);
    TASK_CHECK(jcv_natural_create(k_sites, 4, NULL) == NULL);
    TASK_CHECK(jcv_natural_create(too_few, 2, &k_box) == NULL);
    TASK_CHECK(jcv_natural_create(k_sites, 4, &degenerate) == NULL);
    TASK_CHECK(jcv_natural_create(k_sites, 4, &inverted) == NULL);
    TASK_CHECK(jcv_natural_create(collinear, 3, &k_box) == NULL);
    TASK_CHECK(jcv_natural_create(duplicate, 3, &k_box) == NULL);
    TASK_CHECK(jcv_natural_create(outside, 3, &k_box) == NULL);
    TASK_CHECK(jcv_natural_create(on_border, 3, &k_box) == NULL);
    TASK_CHECK(jcv_natural_create(nan_point, 3, &k_box) == NULL);

    jcv_natural* n = jcv_natural_create(k_sites, 4, &k_box);
    TASK_CHECK(n != NULL);
    jcv_natural_weight w[4];
    int count = -1;
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){4,4}, w, 4, &count));
    TASK_CHECK(count == 4);
    jcv_natural_weight kept[4];
    for (int i = 0; i < 4; ++i)
        kept[i] = w[i];

    // Non-finite query: failure keeps previous output readable.
    TASK_CHECK(!jcv_natural_weights(n, (jcv_point){NAN,4}, w, 4, &count));
    TASK_CHECK(count == 4);
    for (int i = 0; i < 4; ++i)
        TASK_CHECK(w[i].site == kept[i].site && w[i].weight == kept[i].weight);

    // Insufficient capacity: same contract.
    TASK_CHECK(!jcv_natural_weights(n, (jcv_point){4,4}, w, 3, &count));
    TASK_CHECK(count == 4);
    for (int i = 0; i < 4; ++i)
        TASK_CHECK(w[i].site == kept[i].site && w[i].weight == kept[i].weight);

    // Bad arguments.
    TASK_CHECK(!jcv_natural_weights(NULL, (jcv_point){4,4}, w, 4, &count));
    TASK_CHECK(!jcv_natural_weights(n, (jcv_point){4,4}, NULL, 4, &count));
    TASK_CHECK(!jcv_natural_weights(n, (jcv_point){4,4}, w, 4, NULL));
    TASK_CHECK(!jcv_natural_weights(n, (jcv_point){4,4}, w, -1, &count));

    // Exact capacity suffices.
    TASK_CHECK(jcv_natural_weights(n, (jcv_point){4,4}, w, 4, &count));
    TASK_CHECK(count == 4);

    jcv_natural_destroy(n);
    jcv_natural_destroy(NULL);
    return 0;
}

static int case_independent_objects(void) {
    const jcv_point tri[3] = {{2,2},{6,2},{4,6}};
    jcv_natural* a = jcv_natural_create(k_sites, 4, &k_box);
    jcv_natural* b = jcv_natural_create(tri, 3, &k_box);
    TASK_CHECK(a != NULL && b != NULL);

    jcv_natural_weight wa[4], wb[3];
    int ca = -1, cb = -1;
    TASK_CHECK(jcv_natural_weights(a, (jcv_point){4,4}, wa, 4, &ca));
    TASK_CHECK(ca == 4);
    TASK_CHECK(jcv_natural_weights(b, (jcv_point){4,3}, wb, 3, &cb));
    TASK_CHECK(cb == 3);
    TASK_CHECK(nearly(sum_weights(wb, cb), 1.0, 1e-5));
    // Affine reproduction on the second object while the first is alive.
    double v = 0.0;
    for (int i = 0; i < cb; ++i) {
        const jcv_point* s = &tri[wb[i].site];
        v += wb[i].weight * (s->x + 2.0 * s->y);
    }
    TASK_CHECK(nearly(v, 4.0 + 2.0 * 3.0, 1e-3));

    // Destroying one object must not affect the other.
    jcv_natural_destroy(a);
    TASK_CHECK(jcv_natural_weights(b, (jcv_point){4,3}, wb, 3, &cb));
    TASK_CHECK(cb == 3);
    TASK_CHECK(nearly(sum_weights(wb, cb), 1.0, 1e-5));
    TASK_CHECK(jcv_natural_weights(b, tri[0], wb, 3, &cb));
    TASK_CHECK(cb == 1 && wb[0].site == 0 && wb[0].weight == 1.0);
    jcv_natural_destroy(b);
    return 0;
}

const struct task_case task_cases[] = {
    {"naturalWeights",   "symmetric_quarters",        case_symmetric_quarters},
    {"naturalWeights",   "offcenter_known_shares",    case_offcenter_known_shares},
    {"naturalContinuity","constant_field_across_edge",case_constant_field_across_edge},
    {"naturalContinuity","affine_field_across_edge",  case_affine_field_across_edge},
    {"naturalLifetime",  "interleaved_support",       case_interleaved_support},
    {"naturalLifetime",  "invalid_inputs",            case_invalid_inputs},
    {"naturalLifetime",  "independent_objects",       case_independent_objects},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
