// Implementation of the natural neighbor (Sibson) weights declared in
// jc_voronoi_natural.h. See that header for the API contract.
//
// Method: the cell a query point q would occupy if inserted into the stored
// diagram is the intersection of the bisector half-planes between q and each
// original site. That cell is convex, so it is built by clipping the
// rectangle with each bisector (Sutherland-Hodgman). The weight of a site is
// the area of the intersection between q's cell and that site's original
// cell, divided by the area of q's cell. Both polygons are convex, so each
// intersection is computed by clipping q's cell with the original cell's
// edges. All geometry here is done in double precision; the stored diagram
// and its polygons are only read, never modified, so one object serves any
// number of queries without rebuilding a diagram.

#include "jc_voronoi_natural.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct jcvn_vec2_
{
    double x;
    double y;
} jcvn_vec2;

struct jcv_natural_
{
    jcv_diagram     diagram;        // Owned base diagram, freed in destroy
    int             count;          // Number of input points
    jcv_rect        rect;           // Clipping rectangle
    jcv_point*      points;         // Copy of the input points, input order
    jcvn_vec2**     cell_polys;     // Per input index, CCW cell polygon
    int*            cell_counts;    // Vertices per cell polygon
    int             max_cell_verts; // Largest cell polygon, for scratch sizing
};

// Keeps the half-plane a*x + b*y <= c of a convex polygon.
// Returns the vertex count of the clipped polygon (at most n + 1).
static int jcvn_clip_halfplane( const jcvn_vec2* in, int n, jcvn_vec2* out, double a, double b, double c )
{
    int m = 0;
    for( int i = 0; i < n; ++i )
    {
        jcvn_vec2 p = in[i];
        jcvn_vec2 q = in[(i + 1) % n];
        double fp = a * p.x + b * p.y - c;
        double fq = a * q.x + b * q.y - c;
        int pin = fp <= 0.0;
        int qin = fq <= 0.0;
        if( pin )
            out[m++] = p;
        if( pin != qin )
        {
            double t = fp / (fp - fq);
            jcvn_vec2 r;
            r.x = p.x + t * (q.x - p.x);
            r.y = p.y + t * (q.y - p.y);
            out[m++] = r;
        }
    }
    return m;
}

static double jcvn_signed_area( const jcvn_vec2* p, int n )
{
    double s = 0.0;
    for( int i = 0; i < n; ++i )
    {
        const jcvn_vec2* a = &p[i];
        const jcvn_vec2* b = &p[(i + 1) % n];
        s += a->x * b->y - b->x * a->y;
    }
    return 0.5 * s;
}

static int jcvn_finite_point( jcv_point p )
{
    return isfinite((double)p.x) && isfinite((double)p.y);
}

jcv_natural* jcv_natural_create( const jcv_point* points, int count, const jcv_rect* rect )
{
    if( !points || !rect || count < 3 )
        return 0;
    if( !jcvn_finite_point(rect->min) || !jcvn_finite_point(rect->max) )
        return 0;
    if( !(rect->min.x < rect->max.x) || !(rect->min.y < rect->max.y) )
        return 0;

    for( int i = 0; i < count; ++i )
    {
        if( !jcvn_finite_point(points[i]) )
            return 0;
        if( !(points[i].x > rect->min.x && points[i].x < rect->max.x &&
              points[i].y > rect->min.y && points[i].y < rect->max.y) )
            return 0;
        for( int j = 0; j < i; ++j )
            if( points[i].x == points[j].x && points[i].y == points[j].y )
                return 0;
    }

    // Reject collinear inputs: the inserted cell of a query is only bounded
    // when the sites span the plane.
    int collinear = 1;
    for( int i = 2; i < count && collinear; ++i )
    {
        double ux = (double)points[1].x - (double)points[0].x;
        double uy = (double)points[1].y - (double)points[0].y;
        double vx = (double)points[i].x - (double)points[0].x;
        double vy = (double)points[i].y - (double)points[0].y;
        if( ux * vy - uy * vx != 0.0 )
            collinear = 0;
    }
    if( collinear )
        return 0;

    jcv_natural* natural = (jcv_natural*)calloc(1, sizeof(jcv_natural));
    if( !natural )
        return 0;
    natural->count = count;
    natural->rect = *rect;
    natural->points = (jcv_point*)malloc((size_t)count * sizeof(jcv_point));
    natural->cell_polys = (jcvn_vec2**)calloc((size_t)count, sizeof(jcvn_vec2*));
    natural->cell_counts = (int*)calloc((size_t)count, sizeof(int));
    if( !natural->points || !natural->cell_polys || !natural->cell_counts )
    {
        jcv_natural_destroy(natural);
        return 0;
    }
    memcpy(natural->points, points, (size_t)count * sizeof(jcv_point));

    jcv_diagram_generate(count, points, rect, 0, &natural->diagram);
    if( natural->diagram.numsites != count )
    {
        // A site was pruned (e.g. near-duplicates); the input order mapping
        // would be ambiguous, so refuse the whole object.
        jcv_natural_destroy(natural);
        return 0;
    }

    const jcv_site* sites = jcv_diagram_get_sites(&natural->diagram);
    for( int s = 0; s < natural->diagram.numsites; ++s )
    {
        const jcv_site* site = &sites[s];
        int input_index = (int)site->index;

        int num_edges = 0;
        jcv_edge_iter iter;
        jcv_edge edge;
        jcv_site_get_edges(&natural->diagram, site, &iter);
        while( jcv_edge_next(&iter, &edge) )
            ++num_edges;
        if( num_edges < 3 )
        {
            jcv_natural_destroy(natural);
            return 0;
        }

        jcvn_vec2* poly = (jcvn_vec2*)malloc((size_t)num_edges * sizeof(jcvn_vec2));
        if( !poly )
        {
            jcv_natural_destroy(natural);
            return 0;
        }
        int k = 0;
        jcv_site_get_edges(&natural->diagram, site, &iter);
        while( jcv_edge_next(&iter, &edge) )
        {
            poly[k].x = (double)edge.pos[0].x;
            poly[k].y = (double)edge.pos[0].y;
            ++k;
        }
        // Edges arrive counter-clockwise; guard against a flipped loop so the
        // clip below can always assume CCW.
        if( jcvn_signed_area(poly, k) < 0.0 )
        {
            for( int a = 0, b = k - 1; a < b; ++a, --b )
            {
                jcvn_vec2 tmp = poly[a];
                poly[a] = poly[b];
                poly[b] = tmp;
            }
        }
        natural->cell_polys[input_index] = poly;
        natural->cell_counts[input_index] = k;
        if( k > natural->max_cell_verts )
            natural->max_cell_verts = k;
    }

    for( int i = 0; i < count; ++i )
    {
        if( !natural->cell_polys[i] )
        {
            jcv_natural_destroy(natural);
            return 0;
        }
    }

    return natural;
}

void jcv_natural_destroy( jcv_natural* natural )
{
    if( !natural )
        return;
    if( natural->cell_polys )
    {
        for( int i = 0; i < natural->count; ++i )
            free(natural->cell_polys[i]);
    }
    free(natural->cell_polys);
    free(natural->cell_counts);
    free(natural->points);
    if( natural->diagram.internal )
        jcv_diagram_free(&natural->diagram);
    free(natural);
}

int jcv_natural_weights( const jcv_natural* natural, jcv_point q, jcv_natural_weight* out, int capacity, int* count )
{
    if( !natural || !out || !count || capacity < 0 )
        return 0;
    if( !jcvn_finite_point(q) )
        return 0;

    const int n = natural->count;

    // Exact hit on an input site: that site takes the full weight.
    for( int i = 0; i < n; ++i )
    {
        if( q.x == natural->points[i].x && q.y == natural->points[i].y )
        {
            if( capacity < 1 )
                return 0;
            out[0].site = i;
            out[0].weight = 1.0;
            *count = 1;
            return 1;
        }
    }

    // Scratch: q's cell has at most n + 4 vertices (rectangle plus one per
    // bisector). Clipping it against a cell adds at most one vertex per cell
    // edge. Two buffers are ping-ponged per clip stage.
    const int qcap = n + 8;
    const int ccap = n + natural->max_cell_verts + 8;
    jcvn_vec2* qbuf  = (jcvn_vec2*)malloc((size_t)qcap * sizeof(jcvn_vec2));
    jcvn_vec2* tmp   = (jcvn_vec2*)malloc((size_t)ccap * sizeof(jcvn_vec2));
    jcvn_vec2* tmp2  = (jcvn_vec2*)malloc((size_t)ccap * sizeof(jcvn_vec2));
    double* areas    = (double*)calloc((size_t)n, sizeof(double));
    if( !qbuf || !tmp || !tmp2 || !areas )
    {
        free(qbuf); free(tmp); free(tmp2); free(areas);
        return 0;
    }

    // Build q's inserted cell: start from the clipping rectangle, then clip
    // by the perpendicular bisector towards every site (points at least as
    // close to q as to the site).
    double qx = (double)q.x;
    double qy = (double)q.y;
    double minx = (double)natural->rect.min.x;
    double miny = (double)natural->rect.min.y;
    double maxx = (double)natural->rect.max.x;
    double maxy = (double)natural->rect.max.y;

    jcvn_vec2* cur = tmp;
    jcvn_vec2* nxt = tmp2;
    cur[0].x = minx; cur[0].y = miny;
    cur[1].x = maxx; cur[1].y = miny;
    cur[2].x = maxx; cur[2].y = maxy;
    cur[3].x = minx; cur[3].y = maxy;
    int m = 4;
    for( int i = 0; i < n && m > 0; ++i )
    {
        double sx = (double)natural->points[i].x;
        double sy = (double)natural->points[i].y;
        // |p - q|^2 <= |p - s|^2  <=>  2 p.(s - q) <= |s|^2 - |q|^2
        double a = 2.0 * (sx - qx);
        double b = 2.0 * (sy - qy);
        double c = sx * sx + sy * sy - qx * qx - qy * qy;
        m = jcvn_clip_halfplane(cur, m, nxt, a, b, c);
        jcvn_vec2* swap = cur; cur = nxt; nxt = swap;
    }

    int ok = 0;
    double total = 0.0;
    int needed = 0;
    if( m >= 3 )
    {
        total = jcvn_signed_area(cur, m);
        if( total > 0.0 )
        {
            // Supported only if the inserted cell stays strictly inside the
            // clipping rectangle. A cell cut by the rectangle has a vertex on
            // its boundary; report no support for those rather than
            // normalizing clipped-away area.
            double scale = maxx - minx;
            if( maxy - miny > scale )
                scale = maxy - miny;
            if( scale < 1.0 )
                scale = 1.0;
            double eps = 1e-6 * scale;
            ok = 1;
            for( int i = 0; i < m; ++i )
            {
                if( cur[i].x < minx + eps || cur[i].x > maxx - eps ||
                    cur[i].y < miny + eps || cur[i].y > maxy - eps )
                {
                    ok = 0;
                    break;
                }
            }
        }
    }

    if( ok )
    {
        memcpy(qbuf, cur, (size_t)m * sizeof(jcvn_vec2));

        // Each site's share: area of (q's cell intersected with the site's
        // original cell). Both are convex; clip by the cell's CCW edges.
        double threshold = total * 1e-9;
        for( int i = 0; i < n; ++i )
        {
            const jcvn_vec2* cell = natural->cell_polys[i];
            int k = natural->cell_counts[i];
            memcpy(tmp, qbuf, (size_t)m * sizeof(jcvn_vec2));
            jcvn_vec2* ccur = tmp;
            jcvn_vec2* cnxt = tmp2;
            int cm = m;
            for( int e = 0; e < k && cm > 0; ++e )
            {
                jcvn_vec2 va = cell[e];
                jcvn_vec2 vb = cell[(e + 1) % k];
                // Interior is left of the CCW edge: cross(vb-va, p-va) >= 0
                double ex = vb.x - va.x;
                double ey = vb.y - va.y;
                double a = ey;
                double b = -ex;
                double c = ey * va.x - ex * va.y;
                cm = jcvn_clip_halfplane(ccur, cm, cnxt, a, b, c);
                jcvn_vec2* swap = ccur; ccur = cnxt; cnxt = swap;
            }
            double area = (cm >= 3) ? jcvn_signed_area(ccur, cm) : 0.0;
            if( area < 0.0 )
                area = -area;
            if( area > threshold )
            {
                areas[i] = area;
                ++needed;
            }
        }
        ok = needed <= capacity;
    }

    if( ok )
    {
        int w = 0;
        for( int i = 0; i < n; ++i )
        {
            if( areas[i] > 0.0 )
            {
                out[w].site = i;
                out[w].weight = areas[i] / total;
                ++w;
            }
        }
        *count = w;
    }

    free(qbuf);
    free(tmp);
    free(tmp2);
    free(areas);
    return ok;
}
