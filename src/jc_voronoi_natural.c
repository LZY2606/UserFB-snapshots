// Natural-neighbour (Sibson) interpolation weights for jc_voronoi cells.
// See jc_voronoi_natural.h for the contract.

#include "jc_voronoi_natural.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Double-precision polygon helpers (all geometry math is in double)  */
/* ------------------------------------------------------------------ */

typedef struct nat_pt_
{
    double x;
    double y;
} nat_pt;

typedef struct nat_poly_
{
    nat_pt* p;
    int     n;
} nat_poly;

static int nat_finite(double v)
{
    return isfinite(v);
}

static double nat_poly_signed_area(const nat_pt* p, int n)
{
    double twice = 0.0;
    int i;
    for (i = 0; i < n; ++i)
    {
        const nat_pt* a = &p[i];
        const nat_pt* b = &p[(i + 1) % n];
        twice += a->x * b->y - a->y * b->x;
    }
    return twice * 0.5;
}

static void nat_poly_free(nat_poly* poly)
{
    if (poly)
    {
        free(poly->p);
        poly->p = 0;
        poly->n = 0;
    }
}

static int nat_pt_qsort_cmp(const void* a, const void* b)
{
    const nat_pt* pa = (const nat_pt*)a;
    const nat_pt* pb = (const nat_pt*)b;
    if (pa->x < pb->x) return -1;
    if (pa->x > pb->x) return 1;
    if (pa->y < pb->y) return -1;
    if (pa->y > pb->y) return 1;
    return 0;
}

static double nat_orient(const nat_pt* a, const nat_pt* b, const nat_pt* c)
{
    return (b->x - a->x) * (c->y - a->y) - (b->y - a->y) * (c->x - a->x);
}

/*
 * Voronoi cells clipped by a convex rectangle are convex polygons.  The site
 * iterator normally walks the boundary in cyclic order, but near-cocircular
 * inputs can leave tiny degenerate central edges whose ordering does not chain
 * cleanly.  Taking the convex hull of every edge endpoint reconstructs the same
 * cell for well-formed diagrams and stays a valid convex clip polygon in
 * degenerate ones.  The returned hull is counter-clockwise.
 */
static int nat_convex_hull(nat_pt* pts, int n, nat_poly* out)
{
    nat_pt* hull = 0;
    int m = 0;
    int k = 0;
    int lower_start;
    int i;

    out->p = 0;
    out->n = 0;

    if (n < 3)
        return 0;

    qsort(pts, (size_t)n, sizeof(nat_pt), nat_pt_qsort_cmp);

    /* Drop bit-identical duplicates (shared vertices are copied exactly). */
    for (i = 0; i < n; ++i)
    {
        if (m > 0 && pts[m - 1].x == pts[i].x && pts[m - 1].y == pts[i].y)
            continue;
        pts[m++] = pts[i];
    }
    if (m < 3)
        return 0;

    hull = (nat_pt*)malloc((size_t)(2 * m) * sizeof(nat_pt));
    if (!hull)
        return 0;

    for (i = 0; i < m; ++i)
    {
        while (k >= 2 && nat_orient(&hull[k - 2], &hull[k - 1], &pts[i]) <= 0.0)
            --k;
        hull[k++] = pts[i];
    }
    lower_start = k + 1;
    for (i = m - 2; i >= 0; --i)
    {
        while (k >= lower_start && nat_orient(&hull[k - 2], &hull[k - 1], &pts[i]) <= 0.0)
            --k;
        hull[k++] = pts[i];
    }
    /* The first point is repeated at the end of the upper chain. */
    if (k > 0)
        --k;

    if (k < 3)
    {
        free(hull);
        return 0;
    }

    out->p = hull;
    out->n = k;

    {
        double area = nat_poly_signed_area(out->p, out->n);
        if (!nat_finite(area) || fabs(area) < 1e-18)
        {
            nat_poly_free(out);
            return 0;
        }
        if (area < 0.0)
        {
            int a = 0, b = out->n - 1;
            while (a < b)
            {
                nat_pt tmp = out->p[a];
                out->p[a] = out->p[b];
                out->p[b] = tmp;
                ++a;
                --b;
            }
        }
    }
    return 1;
}

/*
 * Extracts one site's closed cell polygon from a jcv diagram by collecting
 * all edge endpoints and taking their convex hull.
 */
static int nat_cell_from_site(const jcv_diagram* diagram, const jcv_site* site,
                              nat_poly* out)
{
    jcv_edge_iter iter;
    jcv_edge edge;
    int cap = 0;
    int n = 0;
    nat_pt* pts = 0;
    int ok = 0;

    out->p = 0;
    out->n = 0;

    jcv_site_get_edges(diagram, site, &iter);
    while (jcv_edge_next(&iter, &edge))
    {
        int endpoint;
        for (endpoint = 0; endpoint < 2; ++endpoint)
        {
            if (n >= cap)
            {
                int newcap = cap ? cap * 2 : 16;
                nat_pt* grown = (nat_pt*)realloc(pts, (size_t)newcap * sizeof(nat_pt));
                if (!grown)
                    goto done;
                pts = grown;
                cap = newcap;
            }
            pts[n].x = (double)edge.pos[endpoint].x;
            pts[n].y = (double)edge.pos[endpoint].y;
            ++n;
        }
    }

    ok = nat_convex_hull(pts, n, out);

done:
    free(pts);
    return ok;
}

/* True if any polygon vertex lies exactly on the clip rectangle border. */
static int nat_poly_touches_rect(const nat_poly* poly, const jcv_rect* rect)
{
    double minx = (double)rect->min.x;
    double miny = (double)rect->min.y;
    double maxx = (double)rect->max.x;
    double maxy = (double)rect->max.y;
    int i;
    for (i = 0; i < poly->n; ++i)
    {
        double x = poly->p[i].x;
        double y = poly->p[i].y;
        if (x == minx || x == maxx || y == miny || y == maxy)
            return 1;
    }
    return 0;
}

/*
 * Sutherland-Hodgman clipping of subject polygon S against the convex,
 * counter-clockwise clip polygon C.  Returns 1 and fills *out with the
 * intersection polygon when it has positive area, otherwise returns 0.
 */
static int nat_intersect_area(const nat_poly* subject, const nat_poly* clip,
                              double* area_out)
{
    nat_pt* cur = 0;
    int ncur = subject->n;
    int i;
    double area = 0.0;
    int result = 0;

    cur = (nat_pt*)malloc((size_t)ncur * sizeof(nat_pt));
    if (!cur)
        return 0;
    memcpy(cur, subject->p, (size_t)ncur * sizeof(nat_pt));

    for (i = 0; i < clip->n; ++i)
    {
        const nat_pt* a = &clip->p[i];
        const nat_pt* b = &clip->p[(i + 1) % clip->n];
        double ex = b->x - a->x;
        double ey = b->y - a->y;
        nat_pt* next = 0;
        int nnext = 0;
        int j;

        if (ex == 0.0 && ey == 0.0)
            continue;

        next = (nat_pt*)malloc((size_t)(ncur * 2 + 4) * sizeof(nat_pt));
        if (!next)
            goto cleanup;

        for (j = 0; j < ncur; ++j)
        {
            const nat_pt* p = &cur[j];
            const nat_pt* q = &cur[(j + 1) % ncur];
            double fp = ex * (p->y - a->y) - ey * (p->x - a->x);
            double fq = ex * (q->y - a->y) - ey * (q->x - a->x);
            double tol = 1e-12 * fmax(1.0, fmax(fabs(ex * (p->y - a->y)),
                                                fabs(ey * (p->x - a->x))));
            int pin = fp >= -tol;
            int qin = fq >= -tol;

            if (qin)
            {
                if (!pin)
                {
                    double denom = fp - fq;
                    if (denom != 0.0)
                    {
                        double t = fp / denom;
                        next[nnext].x = p->x + t * (q->x - p->x);
                        next[nnext].y = p->y + t * (q->y - p->y);
                        ++nnext;
                    }
                }
                next[nnext++] = *q;
            }
            else if (pin)
            {
                double denom = fp - fq;
                if (denom != 0.0)
                {
                    double t = fp / denom;
                    next[nnext].x = p->x + t * (q->x - p->x);
                    next[nnext].y = p->y + t * (q->y - p->y);
                    ++nnext;
                }
            }
        }

        free(cur);
        cur = next;
        ncur = nnext;
        if (ncur == 0)
            break;

        /* Remove consecutive duplicates produced at boundary crossings. */
        {
            int write = 0;
            for (j = 0; j < ncur; ++j)
            {
                if (write > 0 && cur[write - 1].x == cur[j].x &&
                    cur[write - 1].y == cur[j].y)
                    continue;
                cur[write++] = cur[j];
            }
            if (write > 1 && cur[write - 1].x == cur[0].x &&
                cur[write - 1].y == cur[0].y)
                --write;
            ncur = write;
        }
        if (ncur < 3)
            break;
    }

    if (ncur >= 3)
    {
        area = fabs(nat_poly_signed_area(cur, ncur));
        if (nat_finite(area) && area > 0.0)
        {
            *area_out = area;
            result = 1;
        }
    }

cleanup:
    free(cur);
    return result;
}

/* ------------------------------------------------------------------ */
/* Public object                                                       */
/* ------------------------------------------------------------------ */

struct jcv_natural
{
    jcv_point*    points;  /* Copied original site coordinates. */
    int          count;
    jcv_rect     rect;     /* Copied clipping rectangle. */
    jcv_diagram  diagram;  /* The one owned original diagram. */
    nat_poly*    cells;    /* Original cell polygons, indexed by input index. */
};

jcv_natural* jcv_natural_create(const jcv_point* points, int count,
                                const jcv_rect* rect)
{
    jcv_natural* n = 0;
    const jcv_site* sites;
    const jcv_site** by_index = 0;
    int i;

    if (!points || !rect || count < 3)
        return 0;

    if (!nat_finite((double)rect->min.x) || !nat_finite((double)rect->min.y) ||
        !nat_finite((double)rect->max.x) || !nat_finite((double)rect->max.y))
        return 0;
    if (!(rect->min.x < rect->max.x) || !(rect->min.y < rect->max.y))
        return 0;

    for (i = 0; i < count; ++i)
    {
        double x = (double)points[i].x;
        double y = (double)points[i].y;
        if (!nat_finite(x) || !nat_finite(y))
            return 0;
        /* Strictly inside the rectangle: border sites are not supported. */
        if (!(x > (double)rect->min.x && x < (double)rect->max.x &&
              y > (double)rect->min.y && y < (double)rect->max.y))
            return 0;
    }

    for (i = 0; i < count; ++i)
    {
        int j;
        for (j = i + 1; j < count; ++j)
        {
            if (points[i].x == points[j].x && points[i].y == points[j].y)
                return 0;
        }
    }

    /* The required working domain contains a non-collinear triple; degenerate
       (e.g. collinear) legal sets are still accepted and handled by the same
       query path, with boundary support reported per query. */

    n = (jcv_natural*)calloc(1, sizeof(*n));
    if (!n)
        return 0;

    n->count = count;
    n->rect = *rect;
    n->points = (jcv_point*)malloc((size_t)count * sizeof(jcv_point));
    n->cells = (nat_poly*)calloc((size_t)count, sizeof(nat_poly));
    by_index = (const jcv_site**)calloc((size_t)count, sizeof(const jcv_site*));
    if (!n->points || !n->cells || !by_index)
        goto fail;
    memcpy(n->points, points, (size_t)count * sizeof(jcv_point));

    /* Build the original diagram exactly once, with the supplied rectangle
       and the default box clipper. */
    jcv_diagram_generate(count, n->points, &n->rect, 0, &n->diagram);

    if (n->diagram.numsites != count)
        goto fail;

    sites = jcv_diagram_get_sites(&n->diagram);
    for (i = 0; i < n->diagram.numsites; ++i)
    {
        uint32_t idx = sites[i].index;
        if ((int)idx < 0 || (int)idx >= count || by_index[idx])
            goto fail;
        by_index[idx] = &sites[i];
    }

    for (i = 0; i < count; ++i)
    {
        if (!by_index[i])
            goto fail;
        if (!nat_cell_from_site(&n->diagram, by_index[i], &n->cells[i]))
            goto fail;
    }

    free(by_index);
    return n;

fail:
    free(by_index);
    if (n)
    {
        if (n->cells)
        {
            for (i = 0; i < n->count; ++i)
                nat_poly_free(&n->cells[i]);
            free(n->cells);
        }
        free(n->points);
        if (n->diagram.internal)
            jcv_diagram_free(&n->diagram);
        free(n);
    }
    return 0;
}

void jcv_natural_destroy(jcv_natural* natural)
{
    int i;
    if (!natural)
        return;
    for (i = 0; i < natural->count; ++i)
        nat_poly_free(&natural->cells[i]);
    free(natural->cells);
    free(natural->points);
    if (natural->diagram.internal)
        jcv_diagram_free(&natural->diagram);
    free(natural);
}

/* Relative overlap below this share is treated as numerical dust. */
#define NAT_WEIGHT_EPS 1e-12

int jcv_natural_weights(const jcv_natural* natural, jcv_point q,
                        jcv_natural_weight* out, int capacity, int* count)
{
    jcv_point* augmented = 0;
    jcv_diagram query_diagram;
    nat_poly query_cell;
    jcv_natural_weight* computed = 0;
    int nweights = 0;
    int result = 0;
    int i;

    memset(&query_diagram, 0, sizeof(query_diagram));
    query_cell.p = 0;
    query_cell.n = 0;

    if (!natural || !out || !count || capacity < 0)
        return 0;

    if (!nat_finite((double)q.x) || !nat_finite((double)q.y))
        return 0;

    /* Exact site hit: the query is one of the original samples. */
    for (i = 0; i < natural->count; ++i)
    {
        if (q.x == natural->points[i].x && q.y == natural->points[i].y)
        {
            if (capacity < 1)
                return 0; /* Preserve the caller's output and count. */
            out[0].site = i;
            out[0].weight = 1.0;
            *count = 1;
            return 1;
        }
    }

    computed = (jcv_natural_weight*)malloc((size_t)natural->count *
                                           sizeof(jcv_natural_weight));
    augmented = (jcv_point*)malloc((size_t)(natural->count + 1) *
                                   sizeof(jcv_point));
    if (!computed || !augmented)
        goto done;

    memcpy(augmented, natural->points,
           (size_t)natural->count * sizeof(jcv_point));
    augmented[natural->count] = q;

    /* One extra diagram per query; the original diagram stays untouched. */
    jcv_diagram_generate(natural->count + 1, augmented, &natural->rect, 0,
                         &query_diagram);
    free(augmented);
    augmented = 0;

    {
        const jcv_site* sites = jcv_diagram_get_sites(&query_diagram);
        const jcv_site* qsite = 0;
        int si;
        for (si = 0; si < query_diagram.numsites; ++si)
        {
            if ((int)sites[si].index == natural->count)
            {
                qsite = &sites[si];
                break;
            }
        }
        if (!qsite)
            goto done; /* Query was pruned (outside/duplicate): no cell. */

        if (!nat_cell_from_site(&query_diagram, qsite, &query_cell))
            goto done;
    }

    /* Only support a query cell that stays strictly inside the rectangle.
       A border touch means the area would be clipped and normalisation would
       be biased; report unsupported instead. */
    if (nat_poly_touches_rect(&query_cell, &natural->rect))
        goto done;

    {
        double qarea = fabs(nat_poly_signed_area(query_cell.p, query_cell.n));
        if (!nat_finite(qarea) || qarea <= 0.0)
            goto done;

        for (i = 0; i < natural->count; ++i)
        {
            double overlap = 0.0;
            if (nat_intersect_area(&query_cell, &natural->cells[i], &overlap))
            {
                double w = overlap / qarea;
                if (nat_finite(w) && w > NAT_WEIGHT_EPS)
                {
                    computed[nweights].site = i;
                    computed[nweights].weight = w;
                    ++nweights;
                }
            }
        }
    }

    if (nweights == 0)
        goto done;

    /* Capacity is checked only after all weights are known, so an overflowing
       call leaves the previous output buffer and *count untouched. */
    if (capacity < nweights)
        goto done;

    memcpy(out, computed, (size_t)nweights * sizeof(jcv_natural_weight));
    *count = nweights;
    result = 1;

done:
    nat_poly_free(&query_cell);
    if (query_diagram.internal)
        jcv_diagram_free(&query_diagram);
    free(computed);
    free(augmented);
    return result;
}
