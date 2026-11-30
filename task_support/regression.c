#include "check.h"
#include "tessadvection.h"
#include "tesselator.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define ELEM_STRIDE 6 /* 3 vertices + 3 neighbours per triangle */

static TESStesselator* make_mesh(const TESSreal* pts, int count)
{
    TESStesselator* t = tessNewTess(NULL);
    if (!t) return 0;
    tessAddContour(t, 2, pts, 2 * sizeof(TESSreal), count);
    if (!tessTesselate(t, TESS_WINDING_ODD, TESS_CONNECTED_POLYGONS, 3, 2, NULL))
    {
        tessDeleteTess(t);
        return 0;
    }
    return t;
}

static void face_geom(TESStesselator* t, int f, double* area, double* cx, double* cy)
{
    const TESSindex* e = tessGetElements(t) + (size_t)f * ELEM_STRIDE;
    const TESSreal* v = tessGetVertices(t);
    double x[3], y[3];
    int k;
    for (k = 0; k < 3; ++k)
    {
        x[k] = v[e[k] * 2];
        y[k] = v[e[k] * 2 + 1];
    }
    *area = fabs((x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0])) * 0.5;
    *cx = (x[0] + x[1] + x[2]) / 3.0;
    *cy = (y[0] + y[1] + y[2]) / 3.0;
}

static double total_mass(TESStesselator* t, const double* c)
{
    int n = tessGetElementCount(t), i;
    double m = 0.0;
    for (i = 0; i < n; ++i)
    {
        double a, cx, cy;
        face_geom(t, i, &a, &cx, &cy);
        m += c[i] * a;
    }
    return m;
}

/* transportDirection: flux follows the wind, reverses with it, and a
   downstream face may concentrate above the initial maximum. */

static int dir_wind_axis(void)
{
    const TESSreal box[] = {0, 0, 1, 0, 1, 1, 0, 1};
    TESStesselator* t = make_mesh(box, 4);
    double a0, a1, x0, y0, x1, y1, vx;
    double in[2] = {1.0, 0.0};
    double out[2] = {13.0, 13.0};
    double io[2] = {1.0, 0.0};
    TASK_CHECK(t != 0);
    TASK_CHECK(tessGetElementCount(t) == 2);
    face_geom(t, 0, &a0, &x0, &y0);
    face_geom(t, 1, &a1, &x1, &y1);
    vx = x1 > x0 ? 1.0 : -1.0;

    /* Wind from face 0 towards face 1: half the mass crosses in one step. */
    TASK_CHECK(tessAdvect(t, in, NULL, vx, 0.0, 0.25, 1, out));
    TASK_CHECK(fabs(out[0] - 0.5) < 1e-9 && fabs(out[1] - 0.5) < 1e-9);

    /* Flipped wind: the upwind face is empty, nothing may move. */
    TASK_CHECK(tessAdvect(t, in, NULL, -vx, 0.0, 0.25, 1, out));
    TASK_CHECK(out[0] == 1.0 && out[1] == 0.0);

    /* out may alias initial. */
    TASK_CHECK(tessAdvect(t, io, NULL, vx, 0.0, 0.25, 1, io));
    TASK_CHECK(fabs(io[0] - 0.5) < 1e-9 && fabs(io[1] - 0.5) < 1e-9);

    tessDeleteTess(t);
    return 0;
}

static int dir_downstream_grows(void)
{
    const TESSreal quad[] = {0, 0, 4, 0, 4, 1, 0, 2};
    TESStesselator* t = make_mesh(quad, 4);
    const TESSindex* e;
    const TESSreal* v;
    double a[2], cx[2], cy[2];
    double ex, ey, len, nx, ny, area2, dt, mass;
    double in[2] = {0.0, 0.0};
    double out[2] = {0.0, 0.0};
    int big, small, j, jn;
    TASK_CHECK(t != 0);
    TASK_CHECK(tessGetElementCount(t) == 2);
    face_geom(t, 0, &a[0], &cx[0], &cy[0]);
    face_geom(t, 1, &a[1], &cx[1], &cy[1]);
    big = a[0] > a[1] ? 0 : 1;
    small = 1 - big;
    TASK_CHECK(a[big] >= 2.0 * a[small]); /* 4 vs 2: downstream can exceed 1 */

    /* Wind = unit outward normal of the big face across the shared edge. */
    e = tessGetElements(t);
    v = tessGetVertices(t);
    for (j = 0; j < 3; ++j)
        if (e[big * ELEM_STRIDE + 3 + j] == small) break;
    TASK_CHECK(j < 3);
    jn = (j + 1) % 3;
    ex = v[e[big * ELEM_STRIDE + jn] * 2] - v[e[big * ELEM_STRIDE + j] * 2];
    ey = v[e[big * ELEM_STRIDE + jn] * 2 + 1] - v[e[big * ELEM_STRIDE + j] * 2 + 1];
    len = sqrt(ex * ex + ey * ey);
    TASK_CHECK(len > 0.0);
    {
        double x0 = v[e[big * ELEM_STRIDE] * 2], y0 = v[e[big * ELEM_STRIDE] * 2 + 1];
        double x1 = v[e[big * ELEM_STRIDE + 1] * 2], y1 = v[e[big * ELEM_STRIDE + 1] * 2 + 1];
        double x2 = v[e[big * ELEM_STRIDE + 2] * 2], y2 = v[e[big * ELEM_STRIDE + 2] * 2 + 1];
        area2 = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
    }
    nx = (area2 > 0.0 ? ey : -ey) / len;
    ny = (area2 > 0.0 ? -ex : ex) / len;

    in[big] = 1.0;
    dt = a[big] / len; /* transfers (1 - 1/e) of the big face mass */
    TASK_CHECK(tessAdvect(t, in, NULL, nx, ny, dt, 1000, out));
    TASK_CHECK(out[big] >= 0.0 && out[small] >= 0.0);
    TASK_CHECK(out[small] > 1.0); /* merge downstream may exceed initial max */
    mass = out[0] * a[0] + out[1] * a[1];
    TASK_CHECK(fabs(mass - a[big]) < 1e-9);

    tessDeleteTess(t);
    return 0;
}

/* transportSealed: blocked shared edges and hole contours stop the ink. */

static int sealed_blocked_edge(void)
{
    const TESSreal box[] = {0, 0, 1, 0, 1, 1, 0, 1};
    TESStesselator* t = make_mesh(box, 4);
    const TESSindex* e;
    double a0, a1, x0, y0, x1, y1, vx;
    double in[2] = {1.0, 0.0};
    double out[2] = {13.0, 13.0};
    unsigned char blocked[6] = {0, 0, 0, 0, 0, 0};
    int side, other;
    TASK_CHECK(t != 0);
    TASK_CHECK(tessGetElementCount(t) == 2);
    face_geom(t, 0, &a0, &x0, &y0);
    face_geom(t, 1, &a1, &x1, &y1);
    vx = x1 > x0 ? 1.0 : -1.0;
    e = tessGetElements(t);
    for (side = 0; side < 3; ++side)
        if (e[3 + side] != TESS_UNDEF) break;
    TASK_CHECK(side < 3);
    for (other = 0; other < 3; ++other)
        if (e[ELEM_STRIDE + 3 + other] == 0) break;
    TASK_CHECK(other < 3);

    /* Flag on the upwind side seals the edge. */
    blocked[side] = 1;
    TASK_CHECK(tessAdvect(t, in, blocked, vx, 0.0, 0.75, 2, out));
    TASK_CHECK(out[0] == 1.0 && out[1] == 0.0);

    /* Flag on the downwind side alone seals it just as well. */
    blocked[side] = 0;
    blocked[3 + other] = 1;
    TASK_CHECK(tessAdvect(t, in, blocked, vx, 0.0, 0.75, 2, out));
    TASK_CHECK(out[0] == 1.0 && out[1] == 0.0);

    /* Unblocked mesh still transports across the same edge. */
    memset(blocked, 0, sizeof(blocked));
    TASK_CHECK(tessAdvect(t, in, blocked, vx, 0.0, 0.75, 2, out));
    TASK_CHECK(fabs(out[0] - 0.0625) < 1e-9 && fabs(out[1] - 0.9375) < 1e-9);

    tessDeleteTess(t);
    return 0;
}

static int sealed_isolated_face(void)
{
    const TESSreal outer[] = {0, 0, 4, 0, 4, 4, 0, 4};
    const TESSreal hole[] = {1.5f, 1.5f, 2.5f, 1.5f, 2.5f, 2.5f, 1.5f, 2.5f};
    TESStesselator* t = tessNewTess(NULL);
    int n, i, changed;
    double *in, *out, *fill;
    unsigned char* blocked;
    double m0, m1, cmax;
    TASK_CHECK(t != 0);
    tessAddContour(t, 2, outer, 2 * sizeof(TESSreal), 4);
    tessAddContour(t, 2, hole, 2 * sizeof(TESSreal), 4);
    TASK_CHECK(tessTesselate(t, TESS_WINDING_ODD, TESS_CONNECTED_POLYGONS, 3, 2, NULL));
    n = tessGetElementCount(t);
    TASK_CHECK(n > 2);
    in = (double*)malloc(sizeof(double) * (size_t)n);
    out = (double*)malloc(sizeof(double) * (size_t)n);
    fill = (double*)malloc(sizeof(double) * (size_t)n);
    blocked = (unsigned char*)calloc((size_t)n * 3, 1);
    TASK_CHECK(in && out && fill && blocked);

    /* Ink on the left half of the courtyard; face 0 is sealed off. */
    for (i = 0; i < n; ++i)
    {
        double a, cx, cy;
        face_geom(t, i, &a, &cx, &cy);
        in[i] = cx < 2.0 ? 1.0 : 0.0;
    }
    blocked[0] = blocked[1] = blocked[2] = 1;
    m0 = total_mass(t, in);
    TASK_CHECK(tessAdvect(t, in, blocked, 1.0, 0.25, 2.0, 256, out));

    /* Sealed room keeps its exact concentration, nothing leaks in or out. */
    TASK_CHECK(out[0] == in[0]);
    /* Closed region: total mass conserved, concentrations stay non-negative. */
    m1 = total_mass(t, out);
    TASK_CHECK(fabs(m1 - m0) < 1e-9);
    changed = 0;
    cmax = 0.0;
    for (i = 0; i < n; ++i)
    {
        TASK_CHECK(out[i] >= 0.0);
        if (out[i] != in[i]) changed = 1;
        if (out[i] > cmax) cmax = out[i];
    }
    TASK_CHECK(changed);
    TASK_CHECK(cmax > 0.0);

    /* Per-face fill values for the drawing preview. */
    for (i = 0; i < n; ++i)
    {
        fill[i] = out[i] / cmax;
        TASK_CHECK(fill[i] >= 0.0 && fill[i] <= 1.0);
    }

    free(in); free(out); free(fill); free(blocked);
    tessDeleteTess(t);
    return 0;
}

/* transportBudget: sub-step counting, rejection and argument validation. */

static int budget_substeps(void)
{
    const TESSreal box[] = {0, 0, 1, 0, 1, 1, 0, 1};
    TESStesselator* t = make_mesh(box, 4);
    double a0, a1, x0, y0, x1, y1, vx;
    double in[2] = {1.0, 0.0};
    double out[2] = {13.0, 13.0};
    TASK_CHECK(t != 0);
    face_geom(t, 0, &a0, &x0, &y0);
    face_geom(t, 1, &a1, &x1, &y1);
    vx = x1 > x0 ? 1.0 : -1.0;

    /* dt = 0.75 needs ceil(0.75 * 2) = 2 sub-steps: budget 1 refuses. */
    TASK_CHECK(!tessAdvect(t, in, NULL, vx, 0.0, 0.75, 1, out));
    TASK_CHECK(out[0] == 13.0 && out[1] == 13.0); /* not partially advanced */

    /* Budget 2 accepts and lands on the two-step solution. */
    TASK_CHECK(tessAdvect(t, in, NULL, vx, 0.0, 0.75, 2, out));
    TASK_CHECK(fabs(out[0] - 0.0625) < 1e-9 && fabs(out[1] - 0.9375) < 1e-9);

    /* dt = 0.5 needs exactly one sub-step and empties the upwind face. */
    TASK_CHECK(tessAdvect(t, in, NULL, vx, 0.0, 0.5, 1, out));
    TASK_CHECK(fabs(out[0]) < 1e-9 && fabs(out[1] - 1.0) < 1e-9);

    tessDeleteTess(t);
    return 0;
}

static int budget_long_run_rejected(void)
{
    const TESSreal box[] = {0, 0, 1, 0, 1, 1, 0, 1};
    TESStesselator* t = make_mesh(box, 4);
    double in[2] = {1.0, 0.0};
    double bad_in[2] = {-1.0, 0.0};
    double nan_in[2] = {NAN, 0.0};
    double out[2] = {13.0, 13.0};
    TASK_CHECK(t != 0);

    /* A long duration blows the sub-step budget: refused, out untouched. */
    TASK_CHECK(!tessAdvect(t, in, NULL, 1.0, 0.0, 1e6, 100, out));
    TASK_CHECK(out[0] == 13.0 && out[1] == 13.0);

    /* Invalid arguments are refused without touching out. */
    TASK_CHECK(!tessAdvect(t, in, NULL, 1.0, 0.0, -1.0, 100, out));
    TASK_CHECK(!tessAdvect(t, in, NULL, NAN, 0.0, 0.25, 100, out));
    TASK_CHECK(!tessAdvect(t, in, NULL, 0.0, INFINITY, 0.25, 100, out));
    TASK_CHECK(!tessAdvect(t, in, NULL, 1.0, 0.0, INFINITY, 1000000, out));
    TASK_CHECK(!tessAdvect(t, bad_in, NULL, 1.0, 0.0, 0.25, 100, out));
    TASK_CHECK(!tessAdvect(t, nan_in, NULL, 1.0, 0.0, 0.25, 100, out));
    TASK_CHECK(!tessAdvect(NULL, in, NULL, 1.0, 0.0, 0.25, 100, out));
    TASK_CHECK(!tessAdvect(t, NULL, NULL, 1.0, 0.0, 0.25, 100, out));
    TASK_CHECK(!tessAdvect(t, in, NULL, 1.0, 0.0, 0.25, 100, NULL));
    TASK_CHECK(out[0] == 13.0 && out[1] == 13.0);

    /* Zero duration copies straight through, even with a zero budget. */
    TASK_CHECK(tessAdvect(t, in, NULL, 1.0, 0.0, 0.0, 0, out));
    TASK_CHECK(out[0] == 1.0 && out[1] == 0.0);

    tessDeleteTess(t);
    return 0;
}

const struct task_case task_cases[] = {
    {"transportDirection", "windAxisAndFlip", dir_wind_axis},
    {"transportDirection", "downstreamMayGrow", dir_downstream_grows},
    {"transportSealed", "blockedSharedEdge", sealed_blocked_edge},
    {"transportSealed", "isolatedFaceAndFill", sealed_isolated_face},
    {"transportBudget", "substepCounting", budget_substeps},
    {"transportBudget", "longRunRejected", budget_long_run_rejected},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
