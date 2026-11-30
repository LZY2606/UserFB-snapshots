// Copyright (c) 2026 Mathias Westerdahl
// For LICENSE (MIT) or USAGE, see bottom of file.

#include "jc_voronoi_natural.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

// Natural-neighbour interpolation via Sibson coordinates.
//
// The original diagram is built once with jcv_diagram_generate and kept
// pristine.  A query cell is built analytically from the ordered input sites:
// it is the intersection of the half planes "closer to q than to site i" for
// every site i, clipped against the caller's rectangle.  The query cell is
// convex, so clipping it against each original (already clipped) cell polygon
// with Sutherland-Hodgman gives the overlap area directly.
//
// No second full diagram is generated per query and the original diagram,
// site indices and cell polygons are never mutated by a query.

#define JCV_NATURAL_EPS ((double)1e-12)

typedef struct jcv_natural_polygon_
{
    jcv_point*  points;
    int         count;
} jcv_natural_polygon;

struct jcv_natural_
{
    jcv_point*              points;     // copy of the input, input order
    int                     count;
    jcv_rect                rect;
    double                  rect_area;  // > 0
    jcv_diagram             diagram;    // never modified after create
    jcv_natural_polygon*    cells;      // one clipped cell per retained site
    int*                    cell_index; // retained slot -> input index
};

// --------------------------------------------------------------------------
// Small helpers
// --------------------------------------------------------------------------

static int jcv_natural_is_finite(jcv_real value)
{
    return isfinite((double)value) ? 1 : 0;
}

static int jcv_natural_point_strictly_inside(const jcv_point* p, const jcv_rect* rect)
{
    return p->x > rect->min.x && p->x < rect->max.x &&
           p->y > rect->min.y && p->y < rect->max.y;
}

static double jcv_natural_abs(double value)
{
    return value < 0.0 ? -value : value;
}

static double jcv_natural_cross(const jcv_point* a, const jcv_point* b, const jcv_point* c)
{
    return ((double)b->x - (double)a->x) * ((double)c->y - (double)a->y) -
           ((double)b->y - (double)a->y) * ((double)c->x - (double)a->x);
}

// Twice the signed area of a polygon.  Positive for counter-clockwise.
// The shoelace terms are formed relative to the first vertex and summed with
// compensation, so a small cell far from the origin does not lose precision to
// cancellation.  This matters because the preview coordinates may be ~1e4.
static double jcv_natural_area2(const jcv_point* polygon, int count)
{
    if( count < 3 )
        return 0.0;

    double ox = (double)polygon[0].x;
    double oy = (double)polygon[0].y;
    double sum = 0.0;
    double compensation = 0.0;
    for( int i = 1; i + 1 < count; ++i )
    {
        double ax = (double)polygon[i].x - ox;
        double ay = (double)polygon[i].y - oy;
        double bx = (double)polygon[i + 1].x - ox;
        double by = (double)polygon[i + 1].y - oy;
        double term = ax * by - bx * ay;
        double y = term - compensation;
        double t = sum + y;
        compensation = (t - sum) - y;
        sum = t;
    }
    return sum;
}

// Point-in-convex-polygon test.  `polygon` may be either orientation.
// The inclusive boundary test matters when a line pierces the polygon
// exactly through a vertex, which would otherwise duplicate that point.
static int jcv_natural_point_in_convex(const jcv_point* polygon, int count, const jcv_point* p)
{
    if( count < 3 )
        return 0;

    // Relative tolerance scaled by the polygon's extent, so a point that is
    // exactly on a vertex is accepted at any coordinate magnitude.
    double scale = 1.0;
    for( int i = 0; i < count; ++i )
    {
        double ax = jcv_natural_abs((double)polygon[i].x);
        double ay = jcv_natural_abs((double)polygon[i].y);
        scale = scale > ax ? scale : ax;
        scale = scale > ay ? scale : ay;
    }
    double tolerance = scale * scale * JCV_NATURAL_EPS;

    int has_positive = 0;
    int has_negative = 0;
    for( int i = 0; i < count; ++i )
    {
        double value = jcv_natural_cross(&polygon[i], &polygon[(i + 1) % count], p);
        if( jcv_natural_abs(value) <= tolerance )
            continue;
        if( value > 0.0 )
            has_positive = 1;
        else
            has_negative = 1;
        if( has_positive && has_negative )
            return 0;
    }
    return 1;
}

// --------------------------------------------------------------------------
// Cell construction
// --------------------------------------------------------------------------

// Writes capacity-bounded output.  Returns the number of points written.
static int jcv_natural_emit(jcv_point* output, int capacity, int* count, const jcv_point* p)
{
    if( *count >= capacity )
        return 0;
    output[(*count)++] = *p;
    return 1;
}

// Intersects a (convex, any orientation) polygon with the half plane
//  (x - site)^2 <= (x - q)^2
// i.e. the Voronoi condition of the query cell.  This is equivalent to
//   (x - m) . (site - q) <= 0
// with m the midpoint of q and site.  Since
//   (x - m).(site - q) = (|x - site|^2 - |x - q|^2) / 2,
// the predicate's sign is robust in double precision.  The polygon is walked
// once around its closed loop and emitted as a Sutherland-Hodgman pass.
static int jcv_natural_clip_halfplane(const jcv_point* input, int input_count,
                                      const jcv_point* site, const jcv_point* q,
                                      jcv_point* output, int capacity, int* output_count)
{
    double dx = (double)site->x - (double)q->x;
    double dy = (double)site->y - (double)q->y;
    // The query coincides with the site; handled before the cell is built.
    if( dx * dx + dy * dy == 0.0 )
        return 0;
    if( input_count <= 0 )
    {
        *output_count = 0;
        return 1;
    }

    double midx = ((double)site->x + (double)q->x) * 0.5;
    double midy = ((double)site->y + (double)q->y) * 0.5;

    #define JCV_HALFPLANE(_P_) \
        (((double)(_P_).x - midx) * dx + ((double)(_P_).y - midy) * dy)

    int count = 0;
    jcv_point current = input[input_count - 1];
    double current_value = JCV_HALFPLANE(current);
    int current_inside = current_value <= 0.0;

    for( int i = 0; i < input_count; ++i )
    {
        const jcv_point* s = &input[i];
        double value = JCV_HALFPLANE(*s);
        int inside = value <= 0.0;

        if( current_inside && inside )
        {
            if( !jcv_natural_emit(output, capacity, &count, &current) )
            {
                #undef JCV_HALFPLANE
                return 0;
            }
        }
        else if( current_inside && !inside )
        {
            // Exiting: keep the current vertex and then the crossing.
            double denom = current_value - value;
            double t = (denom == 0.0) ? 0.5 : current_value / denom;
            jcv_point crossing;
            crossing.x = (jcv_real)((double)current.x + ((double)s->x - (double)current.x) * t);
            crossing.y = (jcv_real)((double)current.y + ((double)s->y - (double)current.y) * t);
            if( !jcv_natural_emit(output, capacity, &count, &current) ||
                !jcv_natural_emit(output, capacity, &count, &crossing) )
            {
                #undef JCV_HALFPLANE
                return 0;
            }
        }
        else if( !current_inside && inside )
        {
            // Entering: the crossing, then the vertex that entered.
            double denom = current_value - value;
            double t = (denom == 0.0) ? 0.5 : current_value / denom;
            jcv_point crossing;
            crossing.x = (jcv_real)((double)current.x + ((double)s->x - (double)current.x) * t);
            crossing.y = (jcv_real)((double)current.y + ((double)s->y - (double)current.y) * t);
            if( !jcv_natural_emit(output, capacity, &count, &crossing) ||
                !jcv_natural_emit(output, capacity, &count, s) )
            {
                #undef JCV_HALFPLANE
                return 0;
            }
        }
        // Both outside: nothing to emit.

        current = *s;
        current_value = value;
        current_inside = inside;
    }

    #undef JCV_HALFPLANE

    *output_count = count;
    return 1;
}

// Strips exactly duplicated consecutive vertices, which floating-point
// clipping can introduce at shared corners.
static int jcv_natural_compact_polygon(jcv_point* polygon, int count)
{
    int out = 0;
    for( int i = 0; i < count; ++i )
    {
        if( out > 0 && polygon[out - 1].x == polygon[i].x && polygon[out - 1].y == polygon[i].y )
            continue;
        polygon[out++] = polygon[i];
    }
    if( out > 1 && polygon[0].x == polygon[out - 1].x && polygon[0].y == polygon[out - 1].y )
        --out;
    return out;
}

// Merges consecutive vertices that are one unit in the last place apart, which
// identical clipping of a shared feature can produce.  Without this, a query
// exactly on a cell edge would see a degenerate zero-width sliver and the
// weights would drift.  Returns the new vertex count.
static int jcv_natural_merge_vertices(jcv_point* polygon, int count)
{
    if( count < 2 )
        return count;

    double scale = 1.0;
    for( int i = 0; i < count; ++i )
    {
        double ax = jcv_natural_abs((double)polygon[i].x);
        double ay = jcv_natural_abs((double)polygon[i].y);
        scale = scale > ax ? scale : ax;
        scale = scale > ay ? scale : ay;
    }
    double tolerance = scale * 1e-9;

    int out = 0;
    for( int i = 0; i < count; ++i )
    {
        if( out > 0 &&
            jcv_natural_abs((double)polygon[out - 1].x - (double)polygon[i].x) <= tolerance &&
            jcv_natural_abs((double)polygon[out - 1].y - (double)polygon[i].y) <= tolerance )
            continue;
        polygon[out++] = polygon[i];
    }
    // The wrap-around pair counts too.
    while( out > 2 &&
           jcv_natural_abs((double)polygon[out - 1].x - (double)polygon[0].x) <= tolerance &&
           jcv_natural_abs((double)polygon[out - 1].y - (double)polygon[0].y) <= tolerance )
        --out;
    return out;
}

// Builds the query cell of `query` into `cell` (capacity vertices).
// Returns the vertex count, or 0 if unsupported.
static int jcv_natural_build_query_cell(const jcv_natural* natural, jcv_point query,
                                        jcv_point* cell, int capacity)
{
    jcv_point* scratch = (jcv_point*)malloc(sizeof(jcv_point) * (size_t)capacity);
    if( !scratch )
        return 0;

    int count = 4;
    cell[0] = natural->rect.min;
    cell[1].x = natural->rect.max.x;
    cell[1].y = natural->rect.min.y;
    cell[2] = natural->rect.max;
    cell[3].x = natural->rect.min.x;
    cell[3].y = natural->rect.max.y;

    for( int i = 0; i < natural->count; ++i )
    {
        jcv_point site = natural->points[i];
        if( site.x == query.x && site.y == query.y )
            continue; // handled outside; guard anyway
        int scratch_count = 0;
        if( !jcv_natural_clip_halfplane(cell, count, &site, &query, scratch, capacity, &scratch_count) )
        {
            free(scratch);
            return 0;
        }
        memcpy(cell, scratch, sizeof(jcv_point) * (size_t)scratch_count);
        count = scratch_count;
        if( count < 3 )
        {
            free(scratch);
            return 0;
        }
    }

    free(scratch);

    count = jcv_natural_compact_polygon(cell, count);
    count = jcv_natural_merge_vertices(cell, count);
    if( count < 3 )
        return 0;

    // The query must be strictly inside its own cell and the cell must be
    // strictly inside the rectangle.  A cell touching the rectangle means the
    // true (unclipped) cell extends beyond it, so the weights are unsupported.
    if( !jcv_natural_point_strictly_inside(&query, &natural->rect) )
        return 0;

    double area = jcv_natural_abs(jcv_natural_area2(cell, count)) * 0.5;
    double rect_area_epsilon = natural->rect_area * JCV_NATURAL_EPS * 0.25;
    if( area <= rect_area_epsilon )
        return 0;
    if( area >= natural->rect_area - rect_area_epsilon )
        return 0;

    for( int i = 0; i < count; ++i )
    {
        if( !jcv_natural_point_strictly_inside(&cell[i], &natural->rect) )
            return 0;
    }

    if( !jcv_natural_point_in_convex(cell, count, &query) )
        return 0;

    return count;
}

// --------------------------------------------------------------------------
// Overlap area
// --------------------------------------------------------------------------

// Clips `subject` (convex, capacity vertices) against the convex `clip` and
// returns the area of the intersection.  `scratch_a` and `scratch_b` must each
// hold at least capacity vertices.
static double jcv_natural_overlap_area(const jcv_point* subject, int subject_count,
                                       const jcv_natural_polygon* clip,
                                       jcv_point* scratch_a, jcv_point* scratch_b, int capacity)
{
    if( clip->count < 3 )
        return 0.0;

    // Work in scratch_a so the query cell is left untouched between sites.
    memcpy(scratch_a, subject, sizeof(jcv_point) * (size_t)subject_count);
    int count = subject_count;

    // ((p - a) x (b - a)) is negative inside a counter-clockwise polygon,
    // positive inside a clockwise one.  `inside_sign` makes the tested value
    // positive for interior points either way.
    double orientation = jcv_natural_area2(clip->points, clip->count);
    double inside_sign = orientation >= 0.0 ? -1.0 : 1.0;

    for( int e = 0; e < clip->count && count > 0; ++e )
    {
        const jcv_point* a = &clip->points[e];
        const jcv_point* b = &clip->points[(e + 1) % clip->count];

        double ex = (double)b->x - (double)a->x;
        double ey = (double)b->y - (double)a->y;
        double len = sqrt(ex * ex + ey * ey);
        if( len == 0.0 )
            continue;

        int out = 0;
        jcv_point prev = scratch_a[count - 1];
        double prev_value = inside_sign *
            (((double)prev.x - (double)a->x) * ey - ((double)prev.y - (double)a->y) * ex);
        double tolerance = len * (jcv_natural_abs((double)a->x) + jcv_natural_abs((double)a->y) +
                                  jcv_natural_abs((double)b->x) + jcv_natural_abs((double)b->y) +
                                  jcv_natural_abs((double)prev.x) + jcv_natural_abs((double)prev.y) + 1.0) *
                           JCV_NATURAL_EPS;
        int prev_inside = prev_value >= -tolerance;

        for( int i = 0; i < count; ++i )
        {
            jcv_point cur = scratch_a[i];
            double cur_value = inside_sign *
                (((double)cur.x - (double)a->x) * ey - ((double)cur.y - (double)a->y) * ex);
            int cur_inside = cur_value >= -tolerance;

            if( prev_inside && cur_inside )
            {
                if( out >= capacity )
                    return 0.0;
                scratch_b[out++] = cur;
            }
            else if( prev_inside && !cur_inside )
            {
                double denom = prev_value - cur_value;
                double t = (denom == 0.0) ? 0.0 : prev_value / denom;
                if( out >= capacity )
                    return 0.0;
                scratch_b[out].x = (jcv_real)((double)prev.x + ((double)cur.x - (double)prev.x) * t);
                scratch_b[out].y = (jcv_real)((double)prev.y + ((double)cur.y - (double)prev.y) * t);
                ++out;
            }
            else if( !prev_inside && cur_inside )
            {
                double denom = prev_value - cur_value;
                double t = (denom == 0.0) ? 0.0 : prev_value / denom;
                if( out >= capacity )
                    return 0.0;
                scratch_b[out].x = (jcv_real)((double)prev.x + ((double)cur.x - (double)prev.x) * t);
                scratch_b[out].y = (jcv_real)((double)prev.y + ((double)cur.y - (double)prev.y) * t);
                ++out;
                if( out >= capacity )
                    return 0.0;
                scratch_b[out++] = cur;
            }
            // else both outside: nothing.

            prev = cur;
            prev_value = cur_value;
            prev_inside = cur_inside;
        }

        if( out < 3 )
            return 0.0;

        memcpy(scratch_a, scratch_b, sizeof(jcv_point) * (size_t)out);
        count = out;
    }

    return jcv_natural_abs(jcv_natural_area2(scratch_a, count)) * 0.5;
}

// --------------------------------------------------------------------------
// Creation and destruction
// --------------------------------------------------------------------------

static void jcv_natural_free_cells(jcv_natural* natural)
{
    if( !natural->cells )
        return;
    for( int i = 0; i < natural->diagram.numsites; ++i )
        free(natural->cells[i].points);
    free(natural->cells);
    natural->cells = 0;
}

static int jcv_natural_capture_cell(jcv_natural_polygon* cell, const jcv_diagram* diagram,
                                    const jcv_site* site, int initial_capacity)
{
    jcv_point* points = (jcv_point*)malloc(sizeof(jcv_point) * (size_t)initial_capacity);
    if( !points )
        return 0;

    int capacity = initial_capacity;
    int count = 0;
    jcv_edge_iter iter;
    jcv_edge edge;
    jcv_site_get_edges(diagram, site, &iter);
    while( jcv_edge_next(&iter, &edge) )
    {
        if( count >= capacity )
        {
            int grown = capacity * 2;
            jcv_point* larger = (jcv_point*)realloc(points, sizeof(jcv_point) * (size_t)grown);
            if( !larger )
            {
                free(points);
                return 0;
            }
            points = larger;
            capacity = grown;
        }
        points[count++] = edge.pos[0];
    }

    if( count < 3 )
    {
        free(points);
        return 0;
    }

    cell->points = points;
    cell->count = count;
    return 1;
}

jcv_natural* jcv_natural_create(const jcv_point* points, int count, const jcv_rect* rect)
{
    if( !points || !rect || count < 3 )
        return 0;
    if( !jcv_natural_is_finite(rect->min.x) || !jcv_natural_is_finite(rect->min.y) ||
        !jcv_natural_is_finite(rect->max.x) || !jcv_natural_is_finite(rect->max.y) )
        return 0;
    if( rect->min.x >= rect->max.x || rect->min.y >= rect->max.y )
        return 0;

    for( int i = 0; i < count; ++i )
    {
        if( !jcv_natural_is_finite(points[i].x) || !jcv_natural_is_finite(points[i].y) )
            return 0;
        if( !jcv_natural_point_strictly_inside(&points[i], rect) )
            return 0;
        for( int j = 0; j < i; ++j )
        {
            if( points[i].x == points[j].x && points[i].y == points[j].y )
                return 0;
        }
    }

    // At least three non-collinear points are required for a meaningful cell.
    // The tolerance scales with the coordinate magnitude so the test behaves
    // the same near the origin and at the ~1e4 preview coordinates.
    double scale = 1.0;
    for( int i = 0; i < count; ++i )
    {
        scale = jcv_natural_abs((double)points[i].x) > scale ? jcv_natural_abs((double)points[i].x) : scale;
        scale = jcv_natural_abs((double)points[i].y) > scale ? jcv_natural_abs((double)points[i].y) : scale;
    }
    double collinear_tolerance = scale * scale * JCV_NATURAL_EPS;

    int non_collinear = 0;
    for( int i = 0; i < count && !non_collinear; ++i )
        for( int j = i + 1; j < count && !non_collinear; ++j )
            for( int k = j + 1; k < count; ++k )
                if( jcv_natural_abs(jcv_natural_cross(&points[i], &points[j], &points[k])) > collinear_tolerance )
                {
                    non_collinear = 1;
                    break;
                }
    if( !non_collinear )
        return 0;

    jcv_natural* natural = (jcv_natural*)calloc(1, sizeof(jcv_natural));
    if( !natural )
        return 0;

    natural->points = (jcv_point*)malloc(sizeof(jcv_point) * (size_t)count);
    if( !natural->points )
    {
        free(natural);
        return 0;
    }
    for( int i = 0; i < count; ++i )
        natural->points[i] = points[i];
    natural->count = count;
    natural->rect = *rect;
    natural->rect_area = ((double)rect->max.x - (double)rect->min.x) *
                         ((double)rect->max.y - (double)rect->min.y);

    memset(&natural->diagram, 0, sizeof(natural->diagram));
    jcv_diagram_generate(count, natural->points, &natural->rect, 0, &natural->diagram);

    if( natural->diagram.numsites != count || !jcv_diagram_get_sites(&natural->diagram) )
    {
        jcv_diagram_free(&natural->diagram);
        free(natural->points);
        free(natural);
        return 0;
    }

    natural->cells = (jcv_natural_polygon*)calloc((size_t)count, sizeof(jcv_natural_polygon));
    natural->cell_index = (int*)malloc(sizeof(int) * (size_t)count);
    if( !natural->cells || !natural->cell_index )
    {
        jcv_natural_free_cells(natural);
        free(natural->cell_index);
        jcv_diagram_free(&natural->diagram);
        free(natural->points);
        free(natural);
        return 0;
    }

    const jcv_site* sites = jcv_diagram_get_sites(&natural->diagram);
    for( int k = 0; k < count; ++k )
    {
        natural->cell_index[k] = (int)sites[k].index;
        // Interior cells have far fewer edges, but a boundary cell can have
        // several per clip corner; start small and let the capture grow.
        if( !jcv_natural_capture_cell(&natural->cells[k], &natural->diagram, &sites[k], 8) )
        {
            jcv_natural_free_cells(natural);
            free(natural->cell_index);
            jcv_diagram_free(&natural->diagram);
            free(natural->points);
            free(natural);
            return 0;
        }
    }

    return natural;
}

void jcv_natural_destroy(jcv_natural* natural)
{
    if( !natural )
        return;
    jcv_natural_free_cells(natural);
    free(natural->cell_index);
    jcv_diagram_free(&natural->diagram);
    free(natural->points);
    free(natural);
}

// --------------------------------------------------------------------------
// Query
// --------------------------------------------------------------------------

int jcv_natural_weights(const jcv_natural* natural, jcv_point query,
                        jcv_natural_weight* weights, int capacity, int* count)
{
    if( !natural || !weights || !count || capacity < 0 )
        return 0;
    if( !jcv_natural_is_finite(query.x) || !jcv_natural_is_finite(query.y) )
        return 0;
    if( !jcv_natural_point_strictly_inside(&query, &natural->rect) )
        return 0;

    // Exact hit on an input site is the natural interpolation's own data.
    for( int i = 0; i < natural->count; ++i )
    {
        if( natural->points[i].x == query.x && natural->points[i].y == query.y )
        {
            if( capacity < 1 )
                return 0;
            weights[0].site = i;
            weights[0].weight = 1.0;
            *count = 1;
            return 1;
        }
    }

    const int vertex_capacity = 4 * natural->count + 16;
    jcv_point* cell = (jcv_point*)malloc(sizeof(jcv_point) * (size_t)vertex_capacity);
    jcv_point* scratch_a = (jcv_point*)malloc(sizeof(jcv_point) * (size_t)vertex_capacity);
    jcv_point* scratch_b = (jcv_point*)malloc(sizeof(jcv_point) * (size_t)vertex_capacity);
    jcv_natural_weight* local = (jcv_natural_weight*)malloc(sizeof(jcv_natural_weight) * (size_t)natural->count);
    if( !cell || !scratch_a || !scratch_b || !local )
    {
        free(cell);
        free(scratch_a);
        free(scratch_b);
        free(local);
        return 0;
    }

    int cell_count = jcv_natural_build_query_cell(natural, query, cell, vertex_capacity);
    if( cell_count < 3 )
    {
        free(cell);
        free(scratch_a);
        free(scratch_b);
        free(local);
        return 0;
    }

    double query_area = jcv_natural_abs(jcv_natural_area2(cell, cell_count)) * 0.5;
    if( query_area <= 0.0 )
    {
        free(cell);
        free(scratch_a);
        free(scratch_b);
        free(local);
        return 0;
    }

    int local_count = 0;
    double sum = 0.0;
    for( int k = 0; k < natural->diagram.numsites; ++k )
    {
        double overlap = jcv_natural_overlap_area(cell, cell_count, &natural->cells[k],
                                                  scratch_a, scratch_b, vertex_capacity);
        if( overlap <= 0.0 )
            continue;
        double weight = overlap / query_area;
        if( weight <= JCV_NATURAL_EPS )
            continue;
        // Overlap can never exceed either polygon's area; a value above the
        // geometric bound is a numerical failure, not a neighbour.
        double cell_area = jcv_natural_abs(jcv_natural_area2(natural->cells[k].points,
                                                             natural->cells[k].count)) * 0.5;
        if( overlap > cell_area * (1.0 + 1e-9) || overlap > query_area * (1.0 + 1e-9) )
        {
            free(cell);
            free(scratch_a);
            free(scratch_b);
            free(local);
            return 0;
        }

        local[local_count].site = natural->cell_index[k];
        local[local_count].weight = weight;
        ++local_count;
        sum += weight;
    }

    // Eating clipped area to make the weights sum to one is exactly the
    // behaviour this API refuses to hide.
    if( local_count == 0 || jcv_natural_abs(sum - 1.0) > 1e-5 )
    {
        free(cell);
        free(scratch_a);
        free(scratch_b);
        free(local);
        return 0;
    }

    if( capacity < local_count )
    {
        free(cell);
        free(scratch_a);
        free(scratch_b);
        free(local);
        return 0;
    }

    // Order by ascending input index.  The diagram stores sites in sweep
    // order, so the retained slots must be sorted explicitly.
    for( int i = 0; i < local_count; ++i )
        for( int j = i + 1; j < local_count; ++j )
            if( local[j].site < local[i].site )
            {
                jcv_natural_weight tmp = local[i];
                local[i] = local[j];
                local[j] = tmp;
            }

    for( int i = 0; i < local_count; ++i )
        weights[i] = local[i];
    *count = local_count;

    free(cell);
    free(scratch_a);
    free(scratch_b);
    free(local);
    return 1;
}

/*
ABOUT:

    Natural-neighbour (Sibson) coordinates for jc_voronoi.

    The query cell is the Voronoi cell of a hypothetical point inserted into the
    original diagram.  Its intersection with each original site's (clipped)
    cell, as a fraction of the query cell's total area, gives that site's
    weight.  The original diagram and cells are never modified.

USAGE:

    #define JC_VORONOI_IMPLEMENTATION
    #include "jc_voronoi.h"
    #include "jc_voronoi_natural.h"

    jcv_natural* natural = jcv_natural_create(points, count, &rect);

    jcv_natural_weight weights[8];
    int weight_count = 0;
    if( jcv_natural_weights(natural, query, weights, 8, &weight_count) )
    {
        for( int i = 0; i < weight_count; ++i )
            blend_attribute(points[weights[i].site], weights[i].weight);
    }

    jcv_natural_destroy(natural);

LICENSE:

    The MIT License (MIT)

    Copyright (c) 2026 Mathias Westerdahl

    Permission is hereby granted, free of charge, to any person obtaining a copy
    of this software and associated documentation files (the "Software"), to deal
    in the Software without restriction, including without limitation the rights
    to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
    copies of the Software, and to permit persons to whom the Software is
    furnished to do so, subject to the following conditions:

    The above copyright notice and this permission notice shall be included in all
    copies or substantial portions of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
    IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
    FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
    AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
    LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
    OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
    SOFTWARE.

DISCLAIMER:

    This software is supplied "AS IS" without any warranties and support
*/
