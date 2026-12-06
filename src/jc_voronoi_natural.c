// jc_voronoi_natural.c - Natural-neighbour interpolation weights on top of
// the normal jc_voronoi diagram generator.
//
// This translation unit only consumes the public jc_voronoi API. The
// JC_VORONOI_IMPLEMENTATION is emitted by the task's upstream-unit.c (or by
// exactly one other translation unit), so it must not be defined here.

#include "jc_voronoi_natural.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

// ---------------------------------------------------------------------------
// Small double-precision polygon helpers.
//
// The jc_voronoi geometry is built with its configured real type (float in
// the task build). All polygon clipping and area bookkeeping is promoted to
// double here, so the reported weights are not limited to float precision.
// ---------------------------------------------------------------------------

typedef struct nat_poly_
{
    int     n;
    int     cap;
    double* x;
    double* y;
} nat_poly;

static void nat_poly_init(nat_poly* p)
{
    p->n = 0;
    p->cap = 0;
    p->x = 0;
    p->y = 0;
}

static void nat_poly_free(nat_poly* p)
{
    free(p->x);
    free(p->y);
    nat_poly_init(p);
}

static int nat_poly_reserve(nat_poly* p, int cap)
{
    double* nx;
    double* ny;
    if (cap <= p->cap)
        return 1;
    // On realloc failure the original block stays valid; only update the
    // handle once the new block is known to exist.
    nx = (double*)realloc(p->x, (size_t)cap * sizeof(double));
    if (nx == 0)
        return 0;
    p->x = nx;
    ny = (double*)realloc(p->y, (size_t)cap * sizeof(double));
    if (ny == 0)
        return 0;
    p->y = ny;
    p->cap = cap;
    return 1;
}

static int nat_poly_push(nat_poly* p, double x, double y)
{
    if (p->n >= p->cap)
    {
        int newcap = p->cap == 0 ? 8 : p->cap * 2;
        if (newcap < p->n + 1)
            newcap = p->n + 1;
        if (!nat_poly_reserve(p, newcap))
            return 0;
    }
    p->x[p->n] = x;
    p->y[p->n] = y;
    ++p->n;
    return 1;
}

static int nat_poly_dup(nat_poly* dst, const nat_poly* src)
{
    nat_poly_init(dst);
    if (src->n == 0)
        return 1;
    if (!nat_poly_reserve(dst, src->n))
        return 0;
    memcpy(dst->x, src->x, (size_t)src->n * sizeof(double));
    memcpy(dst->y, src->y, (size_t)src->n * sizeof(double));
    dst->n = src->n;
    return 1;
}

// Twice the signed area; positive for counter-clockwise vertex order.
static double nat_poly_signed_area2(const nat_poly* p)
{
    double a2 = 0.0;
    int i;
    if (p->n < 3)
        return 0.0;
    for (i = 0; i < p->n; ++i)
    {
        int j = (i + 1 == p->n) ? 0 : i + 1;
        a2 += p->x[i] * p->y[j] - p->y[i] * p->x[j];
    }
    return a2;
}

static void nat_poly_reverse(nat_poly* p)
{
    int i, j;
    for (i = 0, j = p->n - 1; i < j; ++i, --j)
    {
        double tx = p->x[i];
        double ty = p->y[i];
        p->x[i] = p->x[j];
        p->y[i] = p->y[j];
        p->x[j] = tx;
        p->y[j] = ty;
    }
}

// Forces CCW orientation (the jc_voronoi cell edges are documented CCW, but
// never rely on that for the clipping half-plane test).
static int nat_poly_ensure_ccw(nat_poly* p)
{
    if (p->n < 3)
        return 0;
    if (nat_poly_signed_area2(p) < 0.0)
        nat_poly_reverse(p);
    return nat_poly_signed_area2(p) > 0.0;
}

static int nat_finite_double(double v)
{
    return isfinite(v) != 0;
}

// Cross product (B - A) x (P - A).
static double nat_cross(double ax, double ay, double bx, double by,
                        double px, double py)
{
    return (bx - ax) * (py - ay) - (by - ay) * (px - ax);
}

// Tolerance for a cross product: a generous multiple of the floating-point
// rounding scale of the product, so vertices exactly on a clip line (shared
// geometry from the same integer coordinates) classify as inside.
static double nat_cross_eps(double ax, double ay, double bx, double by,
                            double px, double py)
{
    double dx = bx - ax;
    double dy = by - ay;
    double scale = 1.0 + fabs(dx * (py - ay)) + fabs(dy * (px - ax));
    return 1e-12 * scale;
}

// Sutherland-Hodgman clipping of a convex subject polygon against the single
// directed half-plane A->B whose interior is the left side. The result is
// written into out (its previous contents are replaced; capacity is kept).
static int nat_clip_halfplane(const nat_poly* subj,
                             double ax, double ay, double bx, double by,
                             nat_poly* out)
{
    int i;
    out->n = 0;
    if (subj->n == 0)
        return 1;

    for (i = 0; i < subj->n; ++i)
    {
        int j = (i + 1 == subj->n) ? 0 : i + 1;
        double sx = subj->x[i], sy = subj->y[i];
        double ex = subj->x[j], ey = subj->y[j];
        double fs = nat_cross(ax, ay, bx, by, sx, sy);
        double fe = nat_cross(ax, ay, bx, by, ex, ey);
        double eps_s = nat_cross_eps(ax, ay, bx, by, sx, sy);
        double eps_e = nat_cross_eps(ax, ay, bx, by, ex, ey);
        int sin = fs >= -eps_s;
        int ein = fe >= -eps_e;

        if (ein)
        {
            if (!sin)
            {
                double denom = fs - fe;
                double t = (fabs(denom) > 1e-300) ? fs / denom : 0.0;
                double ix = sx + t * (ex - sx);
                double iy = sy + t * (ey - sy);
                if (!nat_poly_push(out, ix, iy))
                    return 0;
            }
            if (!nat_poly_push(out, ex, ey))
                return 0;
        }
        else if (sin)
        {
            double denom = fs - fe;
            double t = (fabs(denom) > 1e-300) ? fs / denom : 0.0;
            double ix = sx + t * (ex - sx);
            double iy = sy + t * (ey - sy);
            if (!nat_poly_push(out, ix, iy))
                return 0;
        }
    }
    return 1;
}

// Intersection area of two CCW convex polygons. Returns 0 (and ok=1) when the
// polygons do not overlap with positive area.
static double nat_intersection_area(const nat_poly* q, const nat_poly* clip, int* ok)
{
    nat_poly cur;
    int e;
    double area = 0.0;
    *ok = 1;

    nat_poly_init(&cur);
    if (!nat_poly_dup(&cur, q))
    {
        *ok = 0;
        return 0.0;
    }

    for (e = 0; e < clip->n; ++e)
    {
        nat_poly nxt;
        nat_poly_init(&nxt);
        if (!nat_clip_halfplane(&cur,
                                clip->x[e], clip->y[e],
                                clip->x[(e + 1) % clip->n], clip->y[(e + 1) % clip->n],
                                &nxt))
        {
            nat_poly_free(&cur);
            *ok = 0;
            return 0.0;
        }
        nat_poly_free(&cur);
        cur = nxt; // Transfer the arrays owned by nxt.
        if (cur.n == 0)
            break;
    }

    if (cur.n >= 3)
        area = 0.5 * fabs(nat_poly_signed_area2(&cur));

    nat_poly_free(&cur);
    return area;
}

// Extracts the closed CCW polygon of one diagram site from its ordered edge
// iterator. Each oriented edge starts at the next boundary vertex, so the
// sequence of edge pos[0] values is the cell polygon (the final edge ends at
// the first vertex).
static int nat_extract_cell(const jcv_diagram* diagram, const jcv_site* site,
                            nat_poly* out)
{
    jcv_edge_iter iter;
    jcv_edge edge;

    nat_poly_init(out);
    jcv_site_get_edges(diagram, site, &iter);
    while (jcv_edge_next(&iter, &edge))
    {
        if (!nat_poly_push(out, (double)edge.pos[0].x, (double)edge.pos[0].y))
        {
            nat_poly_free(out);
            return 0;
        }
    }
    return nat_poly_ensure_ccw(out);
}

static int nat_point_strictly_inside(const nat_poly* poly, const jcv_rect* rect)
{
    double minx = (double)rect->min.x;
    double maxx = (double)rect->max.x;
    double miny = (double)rect->min.y;
    double maxy = (double)rect->max.y;
    int i;
    for (i = 0; i < poly->n; ++i)
    {
        if (!(poly->x[i] > minx && poly->x[i] < maxx &&
              poly->y[i] > miny && poly->y[i] < maxy))
            return 0;
    }
    return 1;
}

// ---------------------------------------------------------------------------
// Owning query object
// ---------------------------------------------------------------------------

struct jcv_natural
{
    jcv_rect      rect;    // Validated copy of the clipping rectangle
    int           count;   // Number of original sites
    jcv_point*    points;  // Owned copy of the original site coordinates
    jcv_diagram   diagram; // The original diagram, generated once and retained
    nat_poly*     cells;   // count cached CCW original cell polygons, by input index
};

jcv_natural* jcv_natural_create(const jcv_point* points, int count, const jcv_rect* rect)
{
    jcv_natural* n;
    int i, j, k;
    int non_collinear = 0;

    if (points == 0 || rect == 0 || count < 3)
        return 0;

    if (!nat_finite_double((double)rect->min.x) || !nat_finite_double((double)rect->min.y) ||
        !nat_finite_double((double)rect->max.x) || !nat_finite_double((double)rect->max.y))
        return 0;
    if (!(rect->min.x < rect->max.x) || !(rect->min.y < rect->max.y))
        return 0; // Degenerate or inverted clipping range

    for (i = 0; i < count; ++i)
    {
        if (!nat_finite_double((double)points[i].x) || !nat_finite_double((double)points[i].y))
            return 0;
        if (!(points[i].x > rect->min.x && points[i].x < rect->max.x &&
              points[i].y > rect->min.y && points[i].y < rect->max.y))
            return 0; // Site must be strictly inside the rectangle
    }

    // Pairwise distinct, using exact value equality of the received coordinates.
    for (i = 0; i < count; ++i)
    {
        for (j = i + 1; j < count; ++j)
        {
            if (points[i].x == points[j].x && points[i].y == points[j].y)
                return 0;
        }
    }

    // At least three non-collinear sites. points[0] and points[1] are distinct
    // (checked above); every further point must not lie on their line. The
    // cross product is computed in double from promoted float values and is
    // exact for those values.
    {
        double ax = (double)points[0].x;
        double ay = (double)points[0].y;
        double bx = (double)points[1].x;
        double by = (double)points[1].y;
        double dx = bx - ax;
        double dy = by - ay;
        for (k = 2; k < count; ++k)
        {
            double cr = dx * ((double)points[k].y - ay) - dy * ((double)points[k].x - ax);
            if (cr != 0.0)
            {
                non_collinear = 1;
                break;
            }
        }
    }
    if (!non_collinear)
        return 0; // All sites collinear: no 2D cells to interpolate

    n = (jcv_natural*)calloc(1, sizeof(*n));
    if (n == 0)
        return 0;
    n->rect = *rect;
    n->count = count;
    n->points = (jcv_point*)malloc((size_t)count * sizeof(jcv_point));
    n->cells = (nat_poly*)calloc((size_t)count, sizeof(nat_poly));
    if (n->points == 0 || n->cells == 0)
    {
        jcv_natural_destroy(n);
        return 0;
    }
    memcpy(n->points, points, (size_t)count * sizeof(jcv_point));

    // Build the original diagram once with the normal generator and the same
    // rectangle. The object owns it for its whole lifetime.
    jcv_diagram_generate(count, n->points, &n->rect, 0, &n->diagram);

    if (n->diagram.internal == 0 || n->diagram.numsites != count)
    {
        jcv_natural_destroy(n);
        return 0;
    }

    {
        const jcv_site* sites = jcv_diagram_get_sites(&n->diagram);
        unsigned char* present = (unsigned char*)calloc((size_t)count, 1);
        const jcv_site** by_index = (const jcv_site**)calloc((size_t)count, sizeof(jcv_site*));
        int si;
        if (present == 0 || by_index == 0)
        {
            free(present);
            free(by_index);
            jcv_natural_destroy(n);
            return 0;
        }
        for (si = 0; si < n->diagram.numsites; ++si)
        {
            uint32_t idx = sites[si].index;
            if (idx < (uint32_t)count)
            {
                present[idx] = 1;
                by_index[idx] = &sites[si];
            }
        }
        for (i = 0; i < count; ++i)
        {
            if (!present[i] || by_index[i] == 0)
            {
                free(present);
                free(by_index);
                jcv_natural_destroy(n);
                return 0;
            }
            // Cache the original cell polygon under its original input index.
            if (!nat_extract_cell(&n->diagram, by_index[i], &n->cells[i]))
            {
                free(present);
                free(by_index);
                jcv_natural_destroy(n);
                return 0;
            }
        }
        free(present);
        free(by_index);
    }

    return n;
}

void jcv_natural_destroy(jcv_natural* n)
{
    int i;
    if (n == 0)
        return;
    if (n->cells != 0)
    {
        for (i = 0; i < n->count; ++i)
            nat_poly_free(&n->cells[i]);
        free(n->cells);
    }
    if (n->diagram.internal != 0)
        jcv_diagram_free(&n->diagram);
    free(n->points);
    free(n);
}

// Relative area below which an overlap is treated as exactly zero.
#define NAT_WEIGHT_AREA_REL_EPS 1e-12

int jcv_natural_weights(const jcv_natural* natural, jcv_point q,
                        jcv_natural_weight* weights, int capacity, int* count)
{
    const int N = natural ? natural->count : 0;
    jcv_point* query_points = 0;
    jcv_diagram query_diagram;
    const jcv_site* qsite = 0;
    nat_poly qpoly;
    jcv_natural_weight* found = 0;
    int out_count = 0;
    int i;
    int result = 0;

    nat_poly_init(&qpoly);
    memset(&query_diagram, 0, sizeof(query_diagram));

    // Invalid call: never touch the caller's output or count.
    if (natural == 0 || count == 0 || weights == 0 || capacity <= 0)
        return 0;
    if (!nat_finite_double((double)q.x) || !nat_finite_double((double)q.y))
        return 0;

    // Exact hit on an original site: the query is that site, so its cell is
    // the original cell and the only weight is 1 for that input index.
    for (i = 0; i < N; ++i)
    {
        if (q.x == natural->points[i].x && q.y == natural->points[i].y)
        {
            weights[0].site = i;
            weights[0].weight = 1.0;
            *count = 1;
            return 1;
        }
    }

    // Build the augmented point set: the original sites in input order plus
    // the query at array index N (which becomes the new site's input index).
    query_points = (jcv_point*)malloc((size_t)(N + 1) * sizeof(jcv_point));
    if (query_points == 0)
        return 0;
    memcpy(query_points, natural->points, (size_t)N * sizeof(jcv_point));
    query_points[N] = q;

    // One extra full diagram per query; the original diagram is reused and
    // never modified.
    jcv_diagram_generate(N + 1, query_points, &natural->rect, 0, &query_diagram);
    free(query_points);
    query_points = 0;

    if (query_diagram.internal == 0)
        goto cleanup;

    {
        const jcv_site* sites = jcv_diagram_get_sites(&query_diagram);
        int si;
        for (si = 0; si < query_diagram.numsites; ++si)
        {
            if (sites[si].index == (uint32_t)N)
            {
                qsite = &sites[si];
                break;
            }
        }
    }

    // If the query was pruned (e.g. it lies outside the rectangle) or its
    // cell touches the clipping boundary, the requested support does not
    // exist: report failure without normalising against clipped area.
    if (qsite == 0 || qsite->boundary != 0)
        goto cleanup;

    if (!nat_extract_cell(&query_diagram, qsite, &qpoly))
        goto cleanup;

    if (qpoly.n < 3)
        goto cleanup;
    {
        double q_area2 = nat_poly_signed_area2(&qpoly);
        double q_area;
        if (q_area2 <= 0.0)
        {
            if (q_area2 < 0.0)
                nat_poly_reverse(&qpoly);
            q_area2 = nat_poly_signed_area2(&qpoly);
        }
        if (!(q_area2 > 0.0) || !nat_finite_double(q_area2))
            goto cleanup;
        q_area = 0.5 * q_area2;

        // The inserted cell must be completely inside the rectangle. The
        // boundary flag above is the library's own touch detection; this
        // vertex check independently enforces the strict-interior contract.
        if (!nat_point_strictly_inside(&qpoly, &natural->rect))
            goto cleanup;

        found = (jcv_natural_weight*)malloc((size_t)N * sizeof(jcv_natural_weight));
        if (found == 0)
            goto cleanup;

        for (i = 0; i < N; ++i)
        {
            int ok = 1;
            double area = nat_intersection_area(&qpoly, &natural->cells[i], &ok);
            if (!ok)
                goto cleanup;
            if (area > NAT_WEIGHT_AREA_REL_EPS * q_area)
            {
                // Iteration is by ascending input index, so `found` is already
                // in the required order.
                found[out_count].site = i;
                found[out_count].weight = area / q_area;
                ++out_count;
            }
        }

        if (out_count == 0)
            goto cleanup;

        // Capacity is checked only after all weights are known; on shortage the
        // caller's array and *count remain untouched.
        if (capacity < out_count)
            goto cleanup;

        for (i = 0; i < out_count; ++i)
            weights[i] = found[i];
        *count = out_count;
        result = 1;
    }

cleanup:
    free(found);
    nat_poly_free(&qpoly);
    if (query_diagram.internal != 0)
        jcv_diagram_free(&query_diagram);
    free(query_points);
    return result;
}
