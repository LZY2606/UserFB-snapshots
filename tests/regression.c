#include "task_support/check.h"
#include "plutovg.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Independent geometric integration reference.                               */
/*                                                                            */
/* Unlike the production code (which clips the source footprint parallelogram */
/* against each texel cell), this reference clips each texel cell square      */
/* against the four half-planes of the footprint parallelogram and integrates */
/* premultiplied ARGB by exact polygon areas.                                 */
/* ------------------------------------------------------------------------- */

typedef struct {
    double x, y;
} ref_point_t;

static double ref_cross(double ax, double ay, double bx, double by)
{
    return ax * by - ay * bx;
}

/* Keeps the polygon vertices with cross(P - anchor, dir) >= bound
 * (keep_ge != 0) or <= bound (keep_ge == 0). */
static int ref_clip_halfplane(const ref_point_t* in, int nin, ref_point_t* out,
    double ax, double ay, double dx, double dy, double bound, int keep_ge)
{
    int nout = 0;
    for(int i = 0, j = nin - 1; i < nin; j = i++) {
        double fi = ref_cross(in[i].x - ax, in[i].y - ay, dx, dy);
        double fj = ref_cross(in[j].x - ax, in[j].y - ay, dx, dy);
        int ini = keep_ge ? (fi >= bound) : (fi <= bound);
        int inj = keep_ge ? (fj >= bound) : (fj <= bound);
        if(ini != inj) {
            double t = (bound - fj) / (fi - fj);
            ref_point_t p = {in[j].x + t * (in[i].x - in[j].x), in[j].y + t * (in[i].y - in[j].y)};
            out[nout++] = p;
        }

        if(ini)
            out[nout++] = in[i];
    }

    return nout;
}

/* Exact area of texel cell [i, i+1] x [j, j+1] intersected with the
 * parallelogram rooted at (u0, v0) with edge vectors (ua, va), (uc, vc). */
static double ref_cell_area(double u0, double v0, double ua, double va, double uc, double vc, long i, long j)
{
    ref_point_t p1[8], p2[8];
    p1[0] = (ref_point_t){(double)i, (double)j};
    p1[1] = (ref_point_t){(double)(i + 1), (double)j};
    p1[2] = (ref_point_t){(double)(i + 1), (double)(j + 1)};
    p1[3] = (ref_point_t){(double)i, (double)(j + 1)};

    /* P = P0 + s * e1 + t * e2 with 0 <= s, t <= 1.
     * cross(P - P0, e2) = s * D and cross(P - P0, e1) = -t * D. */
    double D = ref_cross(ua, va, uc, vc);
    double lo = D < 0 ? D : 0.0;
    double hi = D < 0 ? 0.0 : D;

    int n = ref_clip_halfplane(p1, 4, p2, u0, v0, uc, vc, lo, 1);
    n = ref_clip_halfplane(p2, n, p1, u0, v0, uc, vc, hi, 0);
    n = ref_clip_halfplane(p1, n, p2, u0, v0, ua, va, -hi, 1);
    n = ref_clip_halfplane(p2, n, p1, u0, v0, ua, va, -lo, 0);

    double s = 0;
    for(int k = 0, m = n - 1; k < n; m = k++)
        s += p1[m].x * p1[k].y - p1[k].x * p1[m].y;
    return fabs(s) * 0.5;
}

/* Integrates the image over the footprint parallelogram, normalized by the
 * whole footprint area. out = {alpha, red, green, blue} in [0, 255]. */
static void ref_integrate(const uint32_t* img, int w, int h, int tiled,
    double u0, double v0, double ua, double va, double uc, double vc, double out[4])
{
    out[0] = out[1] = out[2] = out[3] = 0;
    double area = fabs(ua * vc - uc * va);
    if(!(area > 0))
        return;

    double us[4] = {u0, u0 + ua, u0 + ua + uc, u0 + uc};
    double vs[4] = {v0, v0 + va, v0 + va + vc, v0 + vc};
    double umin = us[0], umax = us[0], vmin = vs[0], vmax = vs[0];
    for(int k = 1; k < 4; ++k) {
        if(us[k] < umin) umin = us[k];
        if(us[k] > umax) umax = us[k];
        if(vs[k] < vmin) vmin = vs[k];
        if(vs[k] > vmax) vmax = vs[k];
    }

    double sa = 0, sr = 0, sg = 0, sb = 0;
    for(long j = (long)floor(vmin); j < (long)ceil(vmax); ++j) {
        for(long i = (long)floor(umin); i < (long)ceil(umax); ++i) {
            double wt = ref_cell_area(u0, v0, ua, va, uc, vc, i, j);
            if(wt <= 0)
                continue;
            long ti = i, tj = j;
            if(tiled) {
                ti %= w;
                tj %= h;
                if(ti < 0) ti += w;
                if(tj < 0) tj += h;
            } else if(i < 0 || i >= w || j < 0 || j >= h) {
                continue;
            }

            uint32_t t = img[tj * w + ti];
            sa += wt * ((t >> 24) & 0xff);
            sr += wt * ((t >> 16) & 0xff);
            sg += wt * ((t >> 8) & 0xff);
            sb += wt * (t & 0xff);
        }
    }

    out[0] = sa / area;
    out[1] = sr / area;
    out[2] = sg / area;
    out[3] = sb / area;
}

/* Inverse of paint * canvas (same composition order as the library). */
static void ref_inverse(const plutovg_matrix_t* paint, const plutovg_matrix_t* canvas, double inv[6])
{
    double a = paint->a * canvas->a + paint->b * canvas->c;
    double b = paint->a * canvas->b + paint->b * canvas->d;
    double c = paint->c * canvas->a + paint->d * canvas->c;
    double d = paint->c * canvas->b + paint->d * canvas->d;
    double e = paint->e * canvas->a + paint->f * canvas->c + canvas->e;
    double f = paint->e * canvas->b + paint->f * canvas->d + canvas->f;
    double det = a * d - b * c;
    double id = 1.0 / det;
    inv[0] = d * id;
    inv[1] = -b * id;
    inv[2] = -c * id;
    inv[3] = a * id;
    inv[4] = (c * f - d * e) * id;
    inv[5] = (b * e - a * f) * id;
}

static uint32_t ref_pixel(const uint32_t* img, int w, int h, int tiled, const double inv[6], int x, int y)
{
    double out[4];
    ref_integrate(img, w, h, tiled,
        inv[0] * x + inv[2] * y + inv[4], inv[1] * x + inv[3] * y + inv[5],
        inv[0], inv[1], inv[2], inv[3], out);
    uint32_t channels[4];
    for(int k = 0; k < 4; ++k) {
        uint32_t v = (uint32_t)(out[k] + 0.5);
        channels[k] = v > 255 ? 255 : v;
    }

    return (channels[0] << 24) | (channels[1] << 16) | (channels[2] << 8) | channels[3];
}

static int pixel_close(uint32_t got, uint32_t want, int tol)
{
    for(int k = 0; k < 4; ++k) {
        int d = (int)((got >> (k * 8)) & 0xff) - (int)((want >> (k * 8)) & 0xff);
        if(d < 0)
            d = -d;
        if(d > tol)
            return 0;
    }

    return 1;
}

static uint32_t surface_pixel(const plutovg_surface_t* surface, int x, int y)
{
    uint32_t px;
    memcpy(&px, plutovg_surface_get_data(surface) + y * plutovg_surface_get_stride(surface) + x * 4, 4);
    return px;
}

/* Replicas of the library's integer compositing primitives, used to derive
 * expected values for the compositing group. */
static uint32_t ref_byte_mul(uint32_t x, uint32_t a)
{
    uint32_t t = (x & 0xff00ff) * a;
    t = (t + ((t >> 8) & 0xff00ff) + 0x800080) >> 8;
    t &= 0xff00ff;
    x = ((x >> 8) & 0xff00ff) * a;
    x = (x + ((x >> 8) & 0xff00ff) + 0x800080);
    x &= 0xff00ff00;
    x |= t;
    return x;
}

static uint32_t ref_interpolate_255(uint32_t x, uint32_t a, uint32_t y, uint32_t b)
{
    uint32_t t = (x & 0xff00ff) * a + (y & 0xff00ff) * b;
    t = (t + ((t >> 8) & 0xff00ff) + 0x800080) >> 8;
    t &= 0xff00ff;
    x = ((x >> 8) & 0xff00ff) * a + ((y >> 8) & 0xff00ff) * b;
    x = (x + ((x >> 8) & 0xff00ff) + 0x800080);
    x &= 0xff00ff00;
    x |= t;
    return x;
}

/* Candidate texel count of one device pixel, per the budget contract:
 * integer cells with positive-area intersection inside the half-open
 * footprint bounding box. */
static long ref_cell_span(double lo, double hi)
{
    if(!(hi > lo))
        return 0;
    double n = ceil(hi) - floor(lo);
    return n > 0 ? (long)n : 0;
}

static long ref_budget_total(int width, int height, const double inv[6])
{
    long total = 0;
    for(int y = 0; y < height; ++y) {
        for(int x = 0; x < width; ++x) {
            double u0 = inv[0] * x + inv[2] * y + inv[4];
            double v0 = inv[1] * x + inv[3] * y + inv[5];
            double u1 = u0 + inv[0], u2 = u0 + inv[2], u3 = u0 + inv[0] + inv[2];
            double v1 = v0 + inv[1], v2 = v0 + inv[3], v3 = v0 + inv[1] + inv[3];
            double umin = u0, umax = u0, vmin = v0, vmax = v0;
            double us[3] = {u1, u2, u3};
            double vs[3] = {v1, v2, v3};
            for(int k = 0; k < 3; ++k) {
                if(us[k] < umin) umin = us[k];
                if(us[k] > umax) umax = us[k];
                if(vs[k] < vmin) vmin = vs[k];
                if(vs[k] > vmax) vmax = vs[k];
            }

            total += ref_cell_span(umin, umax) * ref_cell_span(vmin, vmax);
        }
    }

    return total;
}

static plutovg_surface_t* make_texture(uint32_t* pixels, int w, int h)
{
    return plutovg_surface_create_for_data((unsigned char*)pixels, w, h, w * 4);
}

/* ------------------------------------------------------------------------- */
/* area group                                                                 */
/* ------------------------------------------------------------------------- */

static int case_area_checkerboard_rotated(void)
{
    static uint32_t img[4] = {0xffffffffu, 0xff000000u, 0xff000000u, 0xffffffffu};
    plutovg_surface_t* tex = make_texture(img, 2, 2);
    plutovg_surface_t* surface = plutovg_surface_create(8, 8);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);

    plutovg_matrix_t m = PLUTOVG_IDENTITY_MATRIX;
    plutovg_matrix_translate(&m, -1.25f, 0.5f);
    plutovg_matrix_rotate(&m, 0.35f);
    plutovg_matrix_scale(&m, 0.4f, 0.4f);

    plutovg_canvas_set_texture_quality(canvas, PLUTOVG_TEXTURE_QUALITY_AREA);
    plutovg_canvas_set_texture(canvas, tex, PLUTOVG_TEXTURE_TYPE_TILED, 1.f, &m);
    plutovg_canvas_fill_rect(canvas, 0, 0, 8, 8);
    TASK_CHECK(plutovg_canvas_get_texture_status(canvas) == PLUTOVG_TEXTURE_STATUS_OK);

    plutovg_matrix_t cm;
    plutovg_canvas_get_matrix(canvas, &cm);
    double inv[6];
    ref_inverse(&m, &cm, inv);
    for(int y = 0; y < 8; ++y) {
        for(int x = 0; x < 8; ++x) {
            uint32_t want = ref_pixel(img, 2, 2, 1, inv, x, y);
            TASK_CHECK(pixel_close(surface_pixel(surface, x, y), want, 1));
        }
    }

    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    plutovg_surface_destroy(tex);
    return 0;
}

static int case_area_thin_stripes(void)
{
    static uint32_t img[4] = {0xffff0000u, 0xff00ff00u, 0xffff0000u, 0xff00ff00u};
    plutovg_surface_t* tex = make_texture(img, 4, 1);
    plutovg_surface_t* surface = plutovg_surface_create(10, 3);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);

    plutovg_matrix_t m = PLUTOVG_IDENTITY_MATRIX;
    plutovg_matrix_translate(&m, 0.13f, 0.f);
    plutovg_matrix_scale(&m, 0.3f, 1.f);

    plutovg_canvas_set_texture_quality(canvas, PLUTOVG_TEXTURE_QUALITY_AREA);
    plutovg_canvas_set_texture(canvas, tex, PLUTOVG_TEXTURE_TYPE_TILED, 1.f, &m);
    plutovg_canvas_fill_rect(canvas, 0, 0, 10, 3);
    TASK_CHECK(plutovg_canvas_get_texture_status(canvas) == PLUTOVG_TEXTURE_STATUS_OK);

    plutovg_matrix_t cm;
    plutovg_canvas_get_matrix(canvas, &cm);
    double inv[6];
    ref_inverse(&m, &cm, inv);
    for(int y = 0; y < 3; ++y) {
        for(int x = 0; x < 10; ++x) {
            uint32_t want = ref_pixel(img, 4, 1, 1, inv, x, y);
            uint32_t got = surface_pixel(surface, x, y);
            TASK_CHECK(pixel_close(got, want, 1));
            /* Each device pixel covers more than three texels: both stripes
             * must contribute, no row of cells may flash full red or green. */
            TASK_CHECK((got & 0x00ff0000u) != 0);
            TASK_CHECK((got & 0x0000ff00u) != 0);
        }
    }

    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    plutovg_surface_destroy(tex);
    return 0;
}

static int case_area_semitransparent_edges(void)
{
    static uint32_t img[16];
    for(int y = 0; y < 4; ++y) {
        for(int x = 0; x < 4; ++x) {
            bool border = (x == 0 || x == 3 || y == 0 || y == 3);
            img[y * 4 + x] = border ? 0x80808080u : 0xffffffffu;
        }
    }

    plutovg_surface_t* tex = make_texture(img, 4, 4);
    plutovg_surface_t* surface = plutovg_surface_create(6, 6);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);

    plutovg_matrix_t m = PLUTOVG_MAKE_TRANSLATE(-0.5f, -0.5f);
    plutovg_canvas_set_texture_quality(canvas, PLUTOVG_TEXTURE_QUALITY_AREA);
    plutovg_canvas_set_texture(canvas, tex, PLUTOVG_TEXTURE_TYPE_PLAIN, 1.f, &m);
    plutovg_canvas_fill_rect(canvas, 0, 0, 6, 6);
    TASK_CHECK(plutovg_canvas_get_texture_status(canvas) == PLUTOVG_TEXTURE_STATUS_OK);

    plutovg_matrix_t cm;
    plutovg_canvas_get_matrix(canvas, &cm);
    double inv[6];
    ref_inverse(&m, &cm, inv);
    for(int y = 0; y < 6; ++y) {
        for(int x = 0; x < 6; ++x) {
            uint32_t want = ref_pixel(img, 4, 4, 0, inv, x, y);
            uint32_t got = surface_pixel(surface, x, y);
            TASK_CHECK(pixel_close(got, want, 1));
            if(x >= 4 || y >= 4) /* footprint fully outside the source */
                TASK_CHECK(got == 0);
        }
    }

    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    plutovg_surface_destroy(tex);
    return 0;
}

static int case_area_budget_reject(void)
{
    static uint32_t img[4] = {0xffff0000u, 0xff00ff00u, 0xff0000ffu, 0xffffffffu};
    plutovg_surface_t* tex = make_texture(img, 2, 2);
    plutovg_surface_t* surface = plutovg_surface_create(16, 16);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);

    uint32_t* data = (uint32_t*)plutovg_surface_get_data(surface);
    for(int i = 0; i < 16 * 16; ++i)
        data[i] = 0xff000000u + (uint32_t)i * 0x00030711u;
    uint32_t snapshot[16 * 16];
    memcpy(snapshot, data, sizeof(snapshot));

    /* canvas scale 0.25 -> each device pixel footprint is exactly 4x4 texels */
    plutovg_canvas_scale(canvas, 0.25f, 0.25f);
    plutovg_canvas_set_texture_quality(canvas, PLUTOVG_TEXTURE_QUALITY_AREA);
    plutovg_canvas_set_texture(canvas, tex, PLUTOVG_TEXTURE_TYPE_TILED, 1.f, NULL);

    plutovg_matrix_t cm;
    plutovg_canvas_get_matrix(canvas, &cm);
    plutovg_matrix_t identity = PLUTOVG_IDENTITY_MATRIX;
    double inv[6];
    ref_inverse(&identity, &cm, inv);
    long total = ref_budget_total(16, 16, inv);
    TASK_CHECK(total == 16 * 16 * 16);

    /* The first 255 pixels accumulate 4080 candidate texels, within a budget
     * of 4095; only the cumulative total of 4096 exceeds it. The whole draw
     * must be rejected without touching a single byte of the target. */
    plutovg_canvas_set_texture_budget(canvas, 4095);
    plutovg_canvas_fill_rect(canvas, 0, 0, 64, 64);
    TASK_CHECK(plutovg_canvas_get_texture_status(canvas) == PLUTOVG_TEXTURE_STATUS_BUDGET_EXCEEDED);
    TASK_CHECK(memcmp(data, snapshot, sizeof(snapshot)) == 0);

    /* Budget exactly equal to the accumulated total: allowed. */
    plutovg_canvas_set_texture_budget(canvas, 4096);
    plutovg_canvas_fill_rect(canvas, 0, 0, 64, 64);
    TASK_CHECK(plutovg_canvas_get_texture_status(canvas) == PLUTOVG_TEXTURE_STATUS_OK);

    /* Budget counts only device pixels surviving span clipping: clipping to
     * 15 of 16 rows accumulates 3840 texels and fits the same budget. */
    memcpy(data, snapshot, sizeof(snapshot));
    plutovg_canvas_save(canvas);
    plutovg_canvas_clip_rect(canvas, 0, 0, 64, 60);
    plutovg_canvas_set_texture_budget(canvas, 4095);
    plutovg_canvas_fill_rect(canvas, 0, 0, 64, 64);
    TASK_CHECK(plutovg_canvas_get_texture_status(canvas) == PLUTOVG_TEXTURE_STATUS_OK);
    plutovg_canvas_restore(canvas);

    /* Zero budget means no limit. */
    plutovg_canvas_set_texture_budget(canvas, 0);
    plutovg_canvas_fill_rect(canvas, 0, 0, 64, 64);
    TASK_CHECK(plutovg_canvas_get_texture_status(canvas) == PLUTOVG_TEXTURE_STATUS_OK);

    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    plutovg_surface_destroy(tex);
    return 0;
}

static int case_area_non_invertible(void)
{
    static uint32_t img[4] = {0xffff0000u, 0xff00ff00u, 0xff0000ffu, 0xffffffffu};
    plutovg_surface_t* tex = make_texture(img, 2, 2);
    plutovg_surface_t* surface = plutovg_surface_create(4, 4);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);

    uint32_t* data = (uint32_t*)plutovg_surface_get_data(surface);
    for(int i = 0; i < 16; ++i)
        data[i] = 0xff112233u + (uint32_t)i;
    uint32_t snapshot[16];
    memcpy(snapshot, data, sizeof(snapshot));

    plutovg_matrix_t singular = PLUTOVG_MAKE_SCALE(0.f, 1.f);
    plutovg_canvas_set_texture_quality(canvas, PLUTOVG_TEXTURE_QUALITY_AREA);
    plutovg_canvas_set_texture(canvas, tex, PLUTOVG_TEXTURE_TYPE_TILED, 1.f, &singular);
    plutovg_canvas_fill_rect(canvas, 0, 0, 4, 4);
    TASK_CHECK(plutovg_canvas_get_texture_status(canvas) == PLUTOVG_TEXTURE_STATUS_NON_INVERTIBLE);
    TASK_CHECK(memcmp(data, snapshot, sizeof(snapshot)) == 0);

    /* A subsequent valid draw updates the status again. */
    plutovg_canvas_set_texture(canvas, tex, PLUTOVG_TEXTURE_TYPE_TILED, 1.f, NULL);
    plutovg_canvas_fill_rect(canvas, 0, 0, 4, 4);
    TASK_CHECK(plutovg_canvas_get_texture_status(canvas) == PLUTOVG_TEXTURE_STATUS_OK);

    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    plutovg_surface_destroy(tex);
    return 0;
}

static int case_area_magnify(void)
{
    static uint32_t img[4] = {0xffff0000u, 0xff00ff00u, 0xff0000ffu, 0xffffffffu};
    plutovg_surface_t* tex = make_texture(img, 2, 2);
    plutovg_surface_t* surface = plutovg_surface_create(7, 5);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);

    /* Magnification: each device pixel footprint is 0.4 x 0.4 texels, the
     * same area integral contract applies. */
    plutovg_matrix_t m = PLUTOVG_IDENTITY_MATRIX;
    plutovg_matrix_translate(&m, -0.3f, 0.15f);
    plutovg_matrix_scale(&m, 2.5f, 2.5f);

    plutovg_canvas_set_texture_quality(canvas, PLUTOVG_TEXTURE_QUALITY_AREA);
    plutovg_canvas_set_texture(canvas, tex, PLUTOVG_TEXTURE_TYPE_TILED, 1.f, &m);
    plutovg_canvas_fill_rect(canvas, 0, 0, 7, 5);
    TASK_CHECK(plutovg_canvas_get_texture_status(canvas) == PLUTOVG_TEXTURE_STATUS_OK);

    plutovg_matrix_t cm;
    plutovg_canvas_get_matrix(canvas, &cm);
    double inv[6];
    ref_inverse(&m, &cm, inv);
    for(int y = 0; y < 5; ++y) {
        for(int x = 0; x < 7; ++x) {
            uint32_t want = ref_pixel(img, 2, 2, 1, inv, x, y);
            TASK_CHECK(pixel_close(surface_pixel(surface, x, y), want, 1));
        }
    }

    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    plutovg_surface_destroy(tex);
    return 0;
}

static int case_area_state_save_restore(void)
{
    plutovg_surface_t* surface = plutovg_surface_create(2, 2);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);

    TASK_CHECK(plutovg_canvas_get_texture_quality(canvas) == PLUTOVG_TEXTURE_QUALITY_FAST);
    TASK_CHECK(plutovg_canvas_get_texture_budget(canvas) == 0);
    TASK_CHECK(plutovg_canvas_get_texture_status(canvas) == PLUTOVG_TEXTURE_STATUS_NONE);

    plutovg_canvas_save(canvas);
    plutovg_canvas_set_texture_quality(canvas, PLUTOVG_TEXTURE_QUALITY_AREA);
    plutovg_canvas_set_texture_budget(canvas, 7);
    TASK_CHECK(plutovg_canvas_get_texture_quality(canvas) == PLUTOVG_TEXTURE_QUALITY_AREA);
    TASK_CHECK(plutovg_canvas_get_texture_budget(canvas) == 7);
    plutovg_canvas_restore(canvas);
    TASK_CHECK(plutovg_canvas_get_texture_quality(canvas) == PLUTOVG_TEXTURE_QUALITY_FAST);
    TASK_CHECK(plutovg_canvas_get_texture_budget(canvas) == 0);

    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* wrap group                                                                 */
/* ------------------------------------------------------------------------- */

static int case_wrap_negative_seam(void)
{
    static uint32_t img[2] = {0xffff0000u, 0xff00ff00u};
    plutovg_surface_t* tex = make_texture(img, 2, 1);
    plutovg_surface_t* surface = plutovg_surface_create(6, 2);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);

    /* texture = user * 2 - 0.625: the first device pixels sample negative
     * source coordinates and must wrap continuously across the seam. */
    plutovg_matrix_t m = PLUTOVG_IDENTITY_MATRIX;
    plutovg_matrix_translate(&m, 0.3125f, 0.f);
    plutovg_matrix_scale(&m, 0.5f, 1.f);

    plutovg_canvas_set_texture_quality(canvas, PLUTOVG_TEXTURE_QUALITY_AREA);
    plutovg_canvas_set_texture(canvas, tex, PLUTOVG_TEXTURE_TYPE_TILED, 1.f, &m);
    plutovg_canvas_fill_rect(canvas, 0, 0, 6, 2);
    TASK_CHECK(plutovg_canvas_get_texture_status(canvas) == PLUTOVG_TEXTURE_STATUS_OK);

    plutovg_matrix_t cm;
    plutovg_canvas_get_matrix(canvas, &cm);
    double inv[6];
    ref_inverse(&m, &cm, inv);
    for(int y = 0; y < 2; ++y) {
        for(int x = 0; x < 6; ++x) {
            uint32_t want = ref_pixel(img, 2, 1, 1, inv, x, y);
            TASK_CHECK(pixel_close(surface_pixel(surface, x, y), want, 1));
        }
    }

    /* Pixel (0,0) straddles the seam at u = 0: negative side wraps to the
     * green texel, positive side starts at the red texel. */
    uint32_t seam = surface_pixel(surface, 0, 0);
    TASK_CHECK((seam & 0x00ff0000u) != 0);
    TASK_CHECK((seam & 0x0000ff00u) != 0);

    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    plutovg_surface_destroy(tex);
    return 0;
}

static int case_wrap_tiled_period(void)
{
    static uint32_t img[6] = {
        0xffff0000u, 0xff00ff00u, 0xff0000ffu,
        0xffffff00u, 0xff00ffffu, 0xffff00ffu
    };
    plutovg_surface_t* tex = make_texture(img, 3, 2);
    plutovg_surface_t* surface = plutovg_surface_create(10, 8);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);

    plutovg_matrix_t m = PLUTOVG_IDENTITY_MATRIX;
    plutovg_matrix_translate(&m, -2.3f, -1.7f);
    plutovg_matrix_rotate(&m, 0.25f);
    plutovg_matrix_scale(&m, 0.6f, 0.6f);

    plutovg_canvas_set_texture_quality(canvas, PLUTOVG_TEXTURE_QUALITY_AREA);
    plutovg_canvas_set_texture(canvas, tex, PLUTOVG_TEXTURE_TYPE_TILED, 1.f, &m);
    plutovg_canvas_fill_rect(canvas, 0, 0, 10, 8);
    TASK_CHECK(plutovg_canvas_get_texture_status(canvas) == PLUTOVG_TEXTURE_STATUS_OK);

    plutovg_matrix_t cm;
    plutovg_canvas_get_matrix(canvas, &cm);
    double inv[6];
    ref_inverse(&m, &cm, inv);
    for(int y = 0; y < 8; ++y) {
        for(int x = 0; x < 10; ++x) {
            uint32_t want = ref_pixel(img, 3, 2, 1, inv, x, y);
            TASK_CHECK(pixel_close(surface_pixel(surface, x, y), want, 1));
        }
    }

    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    plutovg_surface_destroy(tex);
    return 0;
}

static int case_wrap_plain_outside_zero(void)
{
    static uint32_t img[4] = {0xffff0000u, 0xff00ff00u, 0xff0000ffu, 0xffffffffu};
    plutovg_surface_t* tex = make_texture(img, 2, 2);
    plutovg_surface_t* surface = plutovg_surface_create(5, 5);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);

    plutovg_canvas_set_texture_quality(canvas, PLUTOVG_TEXTURE_QUALITY_AREA);
    plutovg_canvas_set_texture(canvas, tex, PLUTOVG_TEXTURE_TYPE_PLAIN, 1.f, NULL);
    plutovg_canvas_fill_rect(canvas, -1, -1, 7, 7);
    TASK_CHECK(plutovg_canvas_get_texture_status(canvas) == PLUTOVG_TEXTURE_STATUS_OK);

    plutovg_matrix_t identity = PLUTOVG_IDENTITY_MATRIX;
    plutovg_matrix_t cm;
    plutovg_canvas_get_matrix(canvas, &cm);
    double inv[6];
    ref_inverse(&identity, &cm, inv);
    for(int y = 0; y < 5; ++y) {
        for(int x = 0; x < 5; ++x) {
            uint32_t want = ref_pixel(img, 2, 2, 0, inv, x, y);
            uint32_t got = surface_pixel(surface, x, y);
            TASK_CHECK(pixel_close(got, want, 1));
            if(x >= 2 || y >= 2) /* footprint fully outside the source */
                TASK_CHECK(got == 0);
        }
    }

    TASK_CHECK(surface_pixel(surface, 0, 0) == img[0]);
    TASK_CHECK(surface_pixel(surface, 1, 1) == img[3]);

    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    plutovg_surface_destroy(tex);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* compositing group                                                          */
/* ------------------------------------------------------------------------- */

static int case_compositing_src_over_opacity(void)
{
    static uint32_t img[4] = {0x80808080u, 0x80402010u, 0x80102040u, 0x80404040u};
    plutovg_surface_t* tex = make_texture(img, 2, 2);
    plutovg_surface_t* surface = plutovg_surface_create(6, 6);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);

    const uint32_t dest_color = 0xff204060u;
    uint32_t* data = (uint32_t*)plutovg_surface_get_data(surface);
    for(int i = 0; i < 36; ++i)
        data[i] = dest_color;

    plutovg_matrix_t m = PLUTOVG_IDENTITY_MATRIX;
    plutovg_matrix_rotate(&m, 0.15f);
    plutovg_matrix_scale(&m, 0.8f, 0.8f);

    plutovg_canvas_set_texture_quality(canvas, PLUTOVG_TEXTURE_QUALITY_AREA);
    plutovg_canvas_set_texture(canvas, tex, PLUTOVG_TEXTURE_TYPE_TILED, 0.5f, &m);
    plutovg_canvas_set_operator(canvas, PLUTOVG_OPERATOR_SRC_OVER);
    plutovg_canvas_fill_rect(canvas, 0, 0, 6, 6);
    TASK_CHECK(plutovg_canvas_get_texture_status(canvas) == PLUTOVG_TEXTURE_STATUS_OK);

    /* const_alpha = round(1 * 0.5 * 256) = 128, coverage 255 -> ca = 127 */
    const uint32_t ca = (255u * 128u) >> 8;
    plutovg_matrix_t cm;
    plutovg_canvas_get_matrix(canvas, &cm);
    double inv[6];
    ref_inverse(&m, &cm, inv);
    for(int y = 0; y < 6; ++y) {
        for(int x = 0; x < 6; ++x) {
            uint32_t src = ref_pixel(img, 2, 2, 1, inv, x, y);
            uint32_t s = ref_byte_mul(src, ca);
            uint32_t want = s + ref_byte_mul(dest_color, 255u - (s >> 24));
            TASK_CHECK(pixel_close(surface_pixel(surface, x, y), want, 2));
        }
    }

    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    plutovg_surface_destroy(tex);
    return 0;
}

static int case_compositing_partial_coverage(void)
{
    static uint32_t img[4] = {0xffff0000u, 0xff00ff00u, 0xff0000ffu, 0xffffffffu};
    plutovg_surface_t* tex = make_texture(img, 2, 2);
    plutovg_surface_t* surface = plutovg_surface_create(5, 5);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);

    plutovg_matrix_t m = PLUTOVG_MAKE_SCALE(0.7f, 0.7f);
    plutovg_canvas_set_texture_quality(canvas, PLUTOVG_TEXTURE_QUALITY_AREA);
    plutovg_canvas_set_texture(canvas, tex, PLUTOVG_TEXTURE_TYPE_TILED, 1.f, &m);
    plutovg_canvas_set_operator(canvas, PLUTOVG_OPERATOR_SRC);
    plutovg_canvas_fill_rect(canvas, 0.5f, 0.5f, 3.f, 3.f);
    TASK_CHECK(plutovg_canvas_get_texture_status(canvas) == PLUTOVG_TEXTURE_STATUS_OK);

    /* Probe the exact span coverages with an opaque white fill. */
    plutovg_surface_t* probe_surface = plutovg_surface_create(5, 5);
    plutovg_canvas_t* probe = plutovg_canvas_create(probe_surface);
    plutovg_canvas_set_rgb(probe, 1.f, 1.f, 1.f);
    plutovg_canvas_set_operator(probe, PLUTOVG_OPERATOR_SRC);
    plutovg_canvas_fill_rect(probe, 0.5f, 0.5f, 3.f, 3.f);
    TASK_CHECK((surface_pixel(probe_surface, 1, 1) >> 24) == 0xff);

    plutovg_matrix_t cm;
    plutovg_canvas_get_matrix(canvas, &cm);
    double inv[6];
    ref_inverse(&m, &cm, inv);
    for(int y = 0; y < 5; ++y) {
        for(int x = 0; x < 5; ++x) {
            uint32_t coverage = surface_pixel(probe_surface, x, y) >> 24;
            uint32_t src = ref_pixel(img, 2, 2, 1, inv, x, y);
            uint32_t want;
            if(coverage == 0) {
                want = 0;
            } else if(coverage == 255) {
                want = src;
            } else {
                uint32_t ca = (coverage * 256u) >> 8;
                want = ref_interpolate_255(src, ca, 0, 255u - ca);
            }

            TASK_CHECK(pixel_close(surface_pixel(surface, x, y), want, 2));
        }
    }

    plutovg_canvas_destroy(probe);
    plutovg_surface_destroy(probe_surface);
    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    plutovg_surface_destroy(tex);
    return 0;
}

static int case_compositing_dst_over(void)
{
    static uint32_t img[4] = {0x80808080u, 0x80402010u, 0x80102040u, 0x80404040u};
    plutovg_surface_t* tex = make_texture(img, 2, 2);
    plutovg_surface_t* surface = plutovg_surface_create(6, 6);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);

    const uint32_t dest_color = 0x7f305090u;
    uint32_t* data = (uint32_t*)plutovg_surface_get_data(surface);
    for(int i = 0; i < 36; ++i)
        data[i] = dest_color;

    plutovg_matrix_t m = PLUTOVG_IDENTITY_MATRIX;
    plutovg_matrix_translate(&m, 0.2f, -0.35f);
    plutovg_matrix_scale(&m, 0.9f, 0.9f);

    plutovg_canvas_set_texture_quality(canvas, PLUTOVG_TEXTURE_QUALITY_AREA);
    plutovg_canvas_set_texture(canvas, tex, PLUTOVG_TEXTURE_TYPE_TILED, 0.75f, &m);
    plutovg_canvas_set_operator(canvas, PLUTOVG_OPERATOR_DST_OVER);
    plutovg_canvas_fill_rect(canvas, 0, 0, 6, 6);
    TASK_CHECK(plutovg_canvas_get_texture_status(canvas) == PLUTOVG_TEXTURE_STATUS_OK);

    /* const_alpha = round(1 * 0.75 * 256) = 192, coverage 255 -> ca = 191 */
    const uint32_t ca = (255u * 192u) >> 8;
    plutovg_matrix_t cm;
    plutovg_canvas_get_matrix(canvas, &cm);
    double inv[6];
    ref_inverse(&m, &cm, inv);
    for(int y = 0; y < 6; ++y) {
        for(int x = 0; x < 6; ++x) {
            uint32_t src = ref_pixel(img, 2, 2, 1, inv, x, y);
            uint32_t s = ref_byte_mul(src, ca);
            uint32_t want = dest_color + ref_byte_mul(s, 255u - (dest_color >> 24));
            TASK_CHECK(pixel_close(surface_pixel(surface, x, y), want, 2));
        }
    }

    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    plutovg_surface_destroy(tex);
    return 0;
}

/* ------------------------------------------------------------------------- */

const struct task_case task_cases[] = {
    {"area", "checkerboard_rotated", case_area_checkerboard_rotated},
    {"area", "thin_stripes", case_area_thin_stripes},
    {"area", "semitransparent_edges", case_area_semitransparent_edges},
    {"area", "budget_reject", case_area_budget_reject},
    {"area", "non_invertible", case_area_non_invertible},
    {"area", "magnify", case_area_magnify},
    {"area", "state_save_restore", case_area_state_save_restore},
    {"wrap", "negative_seam", case_wrap_negative_seam},
    {"wrap", "tiled_period", case_wrap_tiled_period},
    {"wrap", "plain_outside_zero", case_wrap_plain_outside_zero},
    {"compositing", "src_over_opacity", case_compositing_src_over_opacity},
    {"compositing", "partial_coverage", case_compositing_partial_coverage},
    {"compositing", "dst_over", case_compositing_dst_over},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
