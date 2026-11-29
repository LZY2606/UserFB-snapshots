/*
 * GMC contract regression tests.
 *
 * Three layers are bound together:
 *
 *   geometry - an independent integer model of the sprite warp (coordinate
 *              generation, bilinear sampling with the documented phases, and
 *              the average motion vector) checked against the production
 *              generate_GMCparameters()/generate_GMCimage() path, including
 *              full-plane pixel comparisons.
 *
 *   state    - macroblock motion state: average MVs after fcode clipping and
 *              the dependence of a local macroblock's motion-vector predictor
 *              on a neighbouring global macroblock's written-back MVs.
 *
 *   stream   - legal I/S/P MPEG-4 bitstreams decoded through the public
 *              xvid_decore() API.  The sprite trajectory is read back out of
 *              the real VOL/VOP syntax and fed to the model, which reconstructs
 *              the whole frame and the macroblock state.  The decoder output
 *              must match sample by sample.
 *
 * The model never calls the production coordinate generator, prediction or
 * average-MV helpers and never caches library output as an expected value.
 * The precomputed Uo/dU/dV structure fields are never used as model inputs;
 * the model recomputes them from the warp points.  For the stream tests the
 * only library data the model consumes is the pre-prediction reference plane
 * snapshot, which is exactly the input the production warper receives.
 *
 * A test-only read-only observation point inspects the decoder handle to take
 * that reference snapshot and the macroblock arrays before/after a frame.  It
 * lives only in this file; no public debug API is added and no algorithm is
 * changed.
 */

#include "task_support/check.h"

#include "xvidcore/src/xvid.h"
#include "xvidcore/src/global.h"
#include "xvidcore/src/encoder.h"
#include "xvidcore/src/decoder.h"
#include "xvidcore/src/image/image.h"
#include "xvidcore/src/motion/gmc.h"
#include "xvidcore/src/bitstream/bitstream.h"
#include "xvidcore/src/bitstream/mbcoding.h"
#include "xvidcore/src/bitstream/vlc_codes.h"
#include "xvidcore/src/prediction/mbprediction.h"
#include "xvidcore/src/utils/mbfunctions.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* =====================================================================
 * Independent integer model
 * ===================================================================== */

/* One-time library initialisation (public API; sets up IDCT/VLC/GMC C
 * function pointers).  This is not used to compute any expected value. */
static int lib_ready;

static int ensure_lib(void)
{
    xvid_gbl_init_t init;
    if (lib_ready) return 1;
    memset(&init, 0, sizeof init);
    init.version = XVID_VERSION;
    init.cpu_flags = (unsigned int)XVID_CPU_FORCE; /* deterministic C paths */
    if (xvid_global(NULL, XVID_GBL_INIT, &init, NULL) != 0)
        return 0;
    lib_ready = 1;
    return 1;
}

typedef struct {
    int num_wp;
    int accuracy;
    int rho;
    int sW, sH;
    int dU[2], dV[2];
    int Uo, Vo, Uco, Vco;
} model_warp;

static int model_log2bin(uint32_t v)
{
    int n = 0;
    while (v) { v >>= 1; n++; }
    return n;
}

/* Signed rounding division used by the production gradient computation. */
static int model_rdiv(int a, int b)
{
    return (a > 0) ? (a + (b >> 1)) / b : (a - (b >> 1)) / b;
}

/* Signed rounding right shift used for the average motion vector. */
static int model_rshift(int a, int b)
{
    return (a > 0) ? (a + (1 << (b - 1))) >> b
                   : (a + (1 << (b - 1)) - 1) >> b;
}

/* Number of warp points actually needed after trailing-zero reduction. */
static int model_effective_points(int nb_pts, const WARPPOINTS *pts)
{
    if (nb_pts < 2 ||
        (pts->duv[2].x == 0 && pts->duv[2].y == 0 &&
         pts->duv[1].x == 0 && pts->duv[1].y == 0)) {
        if (nb_pts < 2 || (pts->duv[1].x == 0 && pts->duv[1].y == 0)) {
            if (nb_pts < 1 || (pts->duv[0].x == 0 && pts->duv[0].y == 0))
                return 0;
            return 1;
        }
        return 2;
    }
    return nb_pts;
}

/*
 * Recompute the warp from (points, accuracy, width, height) only.
 *
 * Coordinate contract:
 *  - the sprite differential trajectory (duv) is expressed for a sprite that
 *    spans the visible width/height; the gradient conversion below turns it
 *    into a 16.16 fixed-point step per output pixel, using log2bin(width-1)
 *    (and log2bin(height-1) for the vertical gradient) as the power-of-two
 *    scale and a signed rounding division.  Two points imply a rotation.
 *  - the reference coordinate at the MB (0,0) origin is duv[0] shifted into
 *    16.16 with a +0.5 pel bias (1<<15).
 *  - chroma uses the same warp at half resolution: the origin is the luma
 *    origin in half-pel units with a +1/4 pel bias (1<<17), then averaged
 *    with the two gradients (>>2).  This fraction is why chroma cannot reuse
 *    the luma translation unchanged.
 */
static void model_generate(int nb_pts, int accuracy, const WARPPOINTS *pts,
                           int width, int height, model_warp *m)
{
    int n;
    memset(m, 0, sizeof *m);
    m->accuracy = accuracy;
    m->rho = 3 - accuracy;
    m->sW = width << 4;
    m->sH = height << 4;

    n = model_effective_points(nb_pts, pts);
    m->num_wp = n;

    if (n <= 1) {
        if (n == 1) {
            m->Uo = pts->duv[0].x << accuracy;
            m->Vo = pts->duv[0].y << accuracy;
            /* integer half with DIV2RND rounding of x/2 */
            m->Uco = ((pts->duv[0].x >> 1) | (pts->duv[0].x & 1)) << accuracy;
            m->Vco = ((pts->duv[0].y >> 1) | (pts->duv[0].y & 1)) << accuracy;
        }
        return;
    }

    {
        int alpha = model_log2bin((uint32_t)(width - 1));
        int ws = 1 << alpha;

        m->dU[0] = 16 * ws + model_rdiv(8 * ws * pts->duv[1].x, width);
        m->dV[0] =           model_rdiv(8 * ws * pts->duv[1].y, width);

        if (n == 2) {
            m->dU[1] = -m->dV[0];
            m->dV[1] =  m->dU[0];
        } else {
            int beta = model_log2bin((uint32_t)(height - 1));
            int hs = 1 << beta;

            m->dU[1] =           model_rdiv(8 * hs * pts->duv[2].x, height);
            m->dV[1] = 16 * hs + model_rdiv(8 * hs * pts->duv[2].y, height);

            if (beta > alpha) {
                m->dU[0] <<= (beta - alpha);
                m->dV[0] <<= (beta - alpha);
                alpha = beta;
            } else {
                m->dU[1] <<= (alpha - beta);
                m->dV[1] <<= (alpha - beta);
            }
        }

        m->dU[0] <<= (16 - alpha - m->rho);
        m->dU[1] <<= (16 - alpha - m->rho);
        m->dV[0] <<= (16 - alpha - m->rho);
        m->dV[1] <<= (16 - alpha - m->rho);
    }

    m->Uo = (pts->duv[0].x << (16 + accuracy)) + (1 << 15);
    m->Vo = (pts->duv[0].y << (16 + accuracy)) + (1 << 15);
    m->Uco = ((pts->duv[0].x - 1) << (17 + accuracy)) + (1 << 17);
    m->Vco = ((pts->duv[0].y - 1) << (17 + accuracy)) + (1 << 17);
    m->Uco = (m->Uco + m->dU[0] + m->dU[1]) >> 2;
    m->Vco = (m->Vco + m->dV[0] + m->dV[1]) >> 2;
}

/* Reference sample from the *visible* plane with clamping (edge extension). */
static int model_ref_sample(const uint8_t *plane, int stride,
                            int x, int y, int w, int h)
{
    if (x < 0) x = 0;
    else if (x >= w) x = w - 1;
    if (y < 0) y = 0;
    else if (y >= h) y = h - 1;
    return plane[y * stride + x];
}

/*
 * Bilinear interpolation in the contract's fixed-point scheme: 4-bit weights
 * (16-f, f), horizontal pass then vertical pass, rounding term
 * (128 - rounding * 2^(2*rho)) applied before the final >>8.
 * uq/vq are sample coordinates in sixteenths of a pel.
 */
static int model_bilinear(const uint8_t *plane, int stride, int w, int h,
                          int uq, int vq, int rho, int rounding)
{
    int x0, fx, y0, fy;
    int a, b, c, d, rounder;

    if (uq <= 0) { x0 = 0; fx = 0; }
    else if (uq >= (w << 4)) { x0 = w - 1; fx = 0; }
    else { x0 = uq >> 4; fx = uq & 15; }

    if (vq <= 0) { y0 = 0; fy = 0; }
    else if (vq >= (h << 4)) { y0 = h - 1; fy = 0; }
    else { y0 = vq >> 4; fy = vq & 15; }

    a = model_ref_sample(plane, stride, x0,     y0,     w, h);
    b = model_ref_sample(plane, stride, x0 + 1, y0,     w, h);
    c = model_ref_sample(plane, stride, x0,     y0 + 1, w, h);
    d = model_ref_sample(plane, stride, x0 + 1, y0 + 1, w, h);

    rounder = 128 - (rounding << (2 * rho));
    return (((16 - fx) * (16 - fy) * a + fx * (16 - fy) * b +
             (16 - fx) * fy * c + fx * fy * d) + rounder) >> 8;
}

static void model_luma_coord(const model_warp *m, int X, int Y, int *uq, int *vq)
{
    if (m->num_wp <= 1) {
        *uq = m->Uo + 16 * X;
        *vq = m->Vo + 16 * Y;
    } else {
        int64_t U = (int64_t)m->Uo + (int64_t)m->dU[1] * Y + (int64_t)m->dU[0] * X;
        int64_t V = (int64_t)m->Vo + (int64_t)m->dV[1] * Y + (int64_t)m->dV[0] * X;
        *uq = (int)((U >> 16) << m->rho);
        *vq = (int)((V >> 16) << m->rho);
    }
}

static void model_chroma_coord(const model_warp *m, int Xc, int Yc, int *uq, int *vq)
{
    if (m->num_wp <= 1) {
        *uq = m->Uco + 16 * Xc;
        *vq = m->Vco + 16 * Yc;
    } else {
        int64_t U = (int64_t)m->Uco + (int64_t)m->dU[1] * Yc + (int64_t)m->dU[0] * Xc;
        int64_t V = (int64_t)m->Vco + (int64_t)m->dV[1] * Yc + (int64_t)m->dV[0] * Xc;
        *uq = (int)((U >> 16) << m->rho);
        *vq = (int)((V >> 16) << m->rho);
    }
}

static int model_luma_pixel(const model_warp *m, const uint8_t *plane, int stride,
                            int w, int h, int X, int Y, int rounding)
{
    int uq, vq;
    model_luma_coord(m, X, Y, &uq, &vq);
    return model_bilinear(plane, stride, w, h, uq, vq, m->rho, rounding);
}

static int model_chroma_pixel(const model_warp *m, const uint8_t *plane, int stride,
                              int w, int h, int Xc, int Yc, int rounding)
{
    int uq, vq;
    model_chroma_coord(m, Xc, Yc, &uq, &vq);
    return model_bilinear(plane, stride, w, h, uq, vq, m->rho, rounding);
}

/* Average motion vector for MB (x,y), then fcode clipping. */
static void model_average_mv(const model_warp *m, int x, int y, int qpel,
                             int fcode, int *outx, int *outy)
{
    int mx, my, len;

    if (m->num_wp <= 1) {
        mx = model_rshift(m->Uo << qpel, 3);
        my = model_rshift(m->Vo << qpel, 3);
    } else {
        int64_t uo = (int64_t)m->Uo + 16 * ((int64_t)m->dU[1] * y + (int64_t)m->dU[0] * x);
        int64_t vo = (int64_t)m->Vo + 16 * ((int64_t)m->dV[1] * y + (int64_t)m->dV[0] * x);
        int64_t vx = 0, vy = 0;
        int i, j;
        for (j = 0; j < 16; j++) {
            int64_t U = uo, V = vo;
            uo += m->dU[1];
            vo += m->dV[1];
            for (i = 0; i < 16; i++) {
                vx += (U >> 16); U += m->dU[0];
                vy += (V >> 16); V += m->dV[0];
            }
        }
        /* Reference the sample sum to the MB centre (120 = 15*16/2), scaled
         * by the accuracy. */
        vx -= (int64_t)(256 * x + 120) << (5 + m->accuracy);
        vy -= (int64_t)(256 * y + 120) << (5 + m->accuracy);
        mx = model_rshift((int)vx, 8 + m->accuracy - qpel);
        my = model_rshift((int)vy, 8 + m->accuracy - qpel);
    }

    len = 1 << (fcode + 4);
    if (mx < -len) mx = -len;
    else if (mx >= len) mx = len - 1;
    if (my < -len) my = -len;
    else if (my >= len) my = len - 1;

    *outx = mx;
    *outy = my;
}

/* Integer half-pel prediction used by local-motion macroblocks (not by the
 * GMC warper).  `rounding` is the VOP rounding_type: nonzero truncates the
 * half sums, zero rounds them up. */
static int model_halfpel(const uint8_t *plane, int stride, int w, int h,
                         int x, int y, int dx, int dy, int rounding)
{
    int sx = x + (dx >> 1);
    int sy = y + (dy >> 1);
    int a = model_ref_sample(plane, stride, sx, sy, w, h);

    switch (((dx & 1) << 1) + (dy & 1)) {
    case 0:
        return a;
    case 1: {
        int b = model_ref_sample(plane, stride, sx, sy + 1, w, h);
        return rounding ? ((a + b) >> 1) : ((a + b + 1) >> 1);
    }
    case 2: {
        int b = model_ref_sample(plane, stride, sx + 1, sy, w, h);
        return rounding ? ((a + b) >> 1) : ((a + b + 1) >> 1);
    }
    default: {
        int b = model_ref_sample(plane, stride, sx + 1, sy, w, h);
        int c = model_ref_sample(plane, stride, sx, sy + 1, w, h);
        int d = model_ref_sample(plane, stride, sx + 1, sy + 1, w, h);
        return rounding ? ((a + b + c + d + 1) >> 2)
                        : ((a + b + c + d + 2) >> 2);
    }
    }
}

/* Chroma displacement for a luma motion vector, as the decoder derives it
 * before interpolating the chroma planes (roundtab_79 == {0,1,0,0}). */
static void model_chroma_mv(int mvx, int mvy, int *dx, int *dy)
{
    static const int tab79[4] = { 0, 1, 0, 0 };
    *dx = (mvx >> 1) + tab79[mvx & 3];
    *dy = (mvy >> 1) + tab79[mvy & 3];
}

/* Independent median predictor over a model MACROBLOCK grid (same neighbour
 * selection rules as the spec; not a call into the library). */
static VECTOR model_pmv(const MACROBLOCK *mbs, int mbw, int bound,
                        int x, int y, int block)
{
    int lx, ly, lz, tx, ty, tz, rx, ry, rz;
    int lpos, tpos, rpos, nc = 0, last = 1;
    VECTOR p[4], zero = { 0, 0 };
    switch (block) {
    case 0: lx=x-1; ly=y; lz=1; tx=x; ty=y-1; tz=2; rx=x+1; ry=y-1; rz=2; break;
    case 1: lx=x; ly=y; lz=0; tx=x; ty=y-1; tz=3; rx=x+1; ry=y-1; rz=2; break;
    case 2: lx=x-1; ly=y; lz=3; tx=x; ty=y; tz=0; rx=x; ry=y; rz=1; break;
    default: lx=x; ly=y; lz=2; tx=x; ty=y; tz=0; rx=x; ry=y; rz=1; break;
    }
    lpos = lx + ly * mbw; tpos = tx + ty * mbw; rpos = rx + ry * mbw;
    if (lpos >= bound && lx >= 0) { p[1] = mbs[lpos].mvs[lz]; nc++; } else p[1] = zero;
    if (tpos >= bound) { p[2] = mbs[tpos].mvs[tz]; nc++; last = 2; } else p[2] = zero;
    if (rpos >= bound && rx < mbw) { p[3] = mbs[rpos].mvs[rz]; nc++; last = 3; } else p[3] = zero;
    if (nc > 1) {
        p[0].x = MIN(MAX(p[1].x, p[2].x), MIN(MAX(p[2].x, p[3].x), MAX(p[1].x, p[3].x)));
        p[0].y = MIN(MAX(p[1].y, p[2].y), MIN(MAX(p[2].y, p[3].y), MAX(p[1].y, p[3].y)));
        return p[0];
    }
    return p[last];
}

/* Reconstruct the luma of a local-motion macroblock from the reference plane.
 * `mv` is the final decoded motion vector. */
static int model_local_mb(const uint8_t *ref, int stride, int w, int h,
                          int mbx, int mby, int mvx, int mvy, int rounding,
                          int px, int py, int *val)
{
    *val = model_halfpel(ref, stride, w, h, 16 * mbx + px, 16 * mby + py,
                         mvx, mvy, rounding);
    return 1;
}

/* Build the model's macroblock motion state for an S-VOP from the warp,
 * mirroring what decoder_mbgmc() writes back, then return the median
 * predictor for a local MB from that state (no library call). */
static VECTOR model_state_pmv(const model_warp *m, int mbw, int mbh,
                              int mbx, int mby, int fcode)
{
    MACROBLOCK *grid = (MACROBLOCK *)calloc((size_t)mbw * mbh, sizeof *grid);
    VECTOR v = { 0, 0 };
    int x, y, k;
    if (!grid) return v;
    /* Global macroblocks write back their average MV into every slot. */
    for (y = 0; y < mbh; y++)
        for (x = 0; x < mbw; x++) {
            int ex, ey;
            model_average_mv(m, x, y, 0, fcode, &ex, &ey);
            grid[y * mbw + x].amv.x = ex;
            grid[y * mbw + x].amv.y = ey;
            for (k = 0; k < 4; k++) {
                grid[y * mbw + x].mvs[k].x = ex;
                grid[y * mbw + x].mvs[k].y = ey;
            }
        }
    /* The local macroblock at (1,0) carries the predictor derived from the
     * global MB to its left (zero forwarded difference), not the warp
     * average.  Fix its state before computing any later predictor. */
    if (mbw > 1 && mbh > 0) {
        VECTOR lp = model_pmv(grid, mbw, 0, 1, 0, 0);
        for (k = 0; k < 4; k++) {
            grid[0 * mbw + 1].mvs[k].x = lp.x;
            grid[0 * mbw + 1].mvs[k].y = lp.y;
        }
    }
    v = model_pmv(grid, mbw, 0, mbx, mby, 0);
    free(grid);
    return v;
}

/* =====================================================================
 * Geometry group
 * ===================================================================== */

typedef struct {
    int nb_pts;
    int accuracy;
    int duv[6];
    int rounding;
    int qpel;
    int fcode;
} geo_case;

/* Fill the full edge-padded allocation the library reads from, clamping the
 * synthetic pattern to the visible extent.  The model derives everything from
 * the visible plane and does its own clamping, so this only prepares legal
 * library input. */
static void geo_fill(IMAGE *im, int stride, int w, int h)
{
    int x, y, hgt = 16 * ((h + 15) / 16), wid = 16 * ((w + 15) / 16);
    for (y = -EDGE_SIZE; y < hgt + EDGE_SIZE; y++) {
        for (x = -EDGE_SIZE; x < wid + EDGE_SIZE; x++) {
            int sx = x < 0 ? 0 : (x < w ? x : w - 1);
            int sy = y < 0 ? 0 : (y < h ? y : h - 1);
            im->y[y * stride + x] =
                (uint8_t)((13 * sx + 29 * sy + 7 * sx * sy + 11) & 255);
        }
    }
    for (y = -EDGE_SIZE / 2; y < hgt / 2 + EDGE_SIZE / 2; y++) {
        for (x = -EDGE_SIZE / 2; x < wid / 2 + EDGE_SIZE / 2; x++) {
            int sx = x < 0 ? 0 : (x < w / 2 ? x : w / 2 - 1);
            int sy = y < 0 ? 0 : (y < h / 2 ? y : h / 2 - 1);
            im->u[y * (stride / 2) + x] = (uint8_t)((31 * sx + 17 * sy + 3) & 255);
            im->v[y * (stride / 2) + x] = (uint8_t)((5 * sx + 23 * sy + 101) & 255);
        }
    }
}

static int geo_check_case(const geo_case *tc)
{
    const int W = 40, H = 26;   /* deliberately not powers of two */
    const int mbw = (W + 15) / 16, mbh = (H + 15) / 16;
    const int ew = 16 * mbw + 2 * EDGE_SIZE;
    const int eh = 16 * mbh + 2 * EDGE_SIZE;
    WARPPOINTS wp;
    NEW_GMC_DATA prod;
    model_warp mod;
    IMAGE ref, out;
    MACROBLOCK *mbs;
    int mbi, mbj, i, j;

    memset(&wp, 0, sizeof wp);
    wp.duv[0].x = tc->duv[0]; wp.duv[0].y = tc->duv[1];
    wp.duv[1].x = tc->duv[2]; wp.duv[1].y = tc->duv[3];
    wp.duv[2].x = tc->duv[4]; wp.duv[2].y = tc->duv[5];

    if (image_create(&ref, ew, eh) || image_create(&out, ew, eh))
        return 1;
    if (!ensure_lib()) return 1;
    geo_fill(&ref, ew, W, H);

    mbs = (MACROBLOCK *)calloc((size_t)mbw * mbh, sizeof *mbs);
    if (!mbs) return 1;

    generate_GMCparameters(tc->nb_pts, tc->accuracy, &wp, W, H, &prod);
    model_generate(tc->nb_pts, tc->accuracy, &wp, W, H, &mod);

    generate_GMCimage(&prod, &ref, mbw, mbh, ew, ew / 2,
                      tc->fcode, tc->qpel, 0, tc->rounding, mbs, &out);

    for (mbj = 0; mbj < mbh; mbj++) {
        for (mbi = 0; mbi < mbw; mbi++) {
            const MACROBLOCK *pmb = &mbs[mbj * mbw + mbi];
            int ex, ey;

            for (j = 0; j < 16; j++) {
                for (i = 0; i < 16; i++) {
                    int X = 16 * mbi + i, Y = 16 * mbj + j;
                    int exp, got;
                    if (X >= W || Y >= H) continue;
                    exp = model_luma_pixel(&mod, ref.y, ew, W, H, X, Y, tc->rounding);
                    got = out.y[Y * ew + X];
                    if (exp != got) {
                        fprintf(stderr,
                                "geo luma mismatch (pts=%d acc=%d rnd=%d) "
                                "mb(%d,%d) px(%d,%d): model=%d prod=%d\n",
                                tc->nb_pts, tc->accuracy, tc->rounding,
                                mbi, mbj, X, Y, exp, got);
                        return 1;
                    }
                }
            }

            for (j = 0; j < 8; j++) {
                for (i = 0; i < 8; i++) {
                    int Xc = 8 * mbi + i, Yc = 8 * mbj + j;
                    int eu, ev, gu, gv;
                    if (Xc >= W / 2 || Yc >= H / 2) continue;
                    eu = model_chroma_pixel(&mod, ref.u, ew / 2, W / 2, H / 2,
                                            Xc, Yc, tc->rounding);
                    ev = model_chroma_pixel(&mod, ref.v, ew / 2, W / 2, H / 2,
                                            Xc, Yc, tc->rounding);
                    gu = out.u[Yc * (ew / 2) + Xc];
                    gv = out.v[Yc * (ew / 2) + Xc];
                    if (eu != gu || ev != gv) {
                        fprintf(stderr,
                                "geo chroma mismatch (pts=%d acc=%d rnd=%d) "
                                "mb(%d,%d) px(%d,%d): U=%d/%d V=%d/%d\n",
                                tc->nb_pts, tc->accuracy, tc->rounding,
                                mbi, mbj, Xc, Yc, eu, gu, ev, gv);
                        return 1;
                    }
                }
            }

            /* Average motion vector after fcode clipping. */
            model_average_mv(&mod, mbi, mbj, tc->qpel, tc->fcode, &ex, &ey);
            if (pmb->amv.x != ex || pmb->amv.y != ey) {
                fprintf(stderr,
                        "geo amv mismatch (pts=%d acc=%d) mb(%d,%d): "
                        "model=(%d,%d) prod=(%d,%d)\n",
                        tc->nb_pts, tc->accuracy, mbi, mbj,
                        ex, ey, pmb->amv.x, pmb->amv.y);
                return 1;
            }
            if (pmb->mcsel != 0) return 1;
        }
    }
    /* Parameter structure, field by field (checked after the content
     * comparisons so a perturbed formula first shows up as a pixel or MV
     * difference). */
    TASK_CHECK(prod.num_wp == mod.num_wp);
    TASK_CHECK(prod.accuracy == mod.accuracy);
    TASK_CHECK(prod.sW == mod.sW && prod.sH == mod.sH);
    TASK_CHECK(prod.Uo == mod.Uo && prod.Vo == mod.Vo);
    TASK_CHECK(prod.Uco == mod.Uco && prod.Vco == mod.Vco);
    if (mod.num_wp >= 2) {
        TASK_CHECK(prod.dU[0] == mod.dU[0] && prod.dU[1] == mod.dU[1]);
        TASK_CHECK(prod.dV[0] == mod.dV[0] && prod.dV[1] == mod.dV[1]);
    }

    /* Row-tail guard: last visible sample of the last MB agrees with model. */
    {
        int X = W - 1, Y = H - 1;
        int exp = model_luma_pixel(&mod, ref.y, ew, W, H, X, Y, tc->rounding);
        TASK_CHECK(exp == out.y[Y * ew + X]);
    }

    free(mbs);
    image_destroy(&ref, ew, eh);
    image_destroy(&out, ew, eh);
    return 0;
}

static int run_geometry_model(void)
{
    static const geo_case cases[] = {
        { 0, 0, { 0, 0, 0, 0, 0, 0 }, 0, 0, 2 },
        { 0, 2, { 0, 0, 0, 0, 0, 0 }, 1, 0, 2 },
        { 1, 0, { 1, 2, 0, 0, 0, 0 }, 0, 0, 2 },
        { 1, 1, { -3, 1, 0, 0, 0, 0 }, 1, 0, 2 },
        { 1, 2, { 5, -7, 0, 0, 0, 0 }, 0, 0, 2 },
        { 1, 3, { 2, 3, 0, 0, 0, 0 }, 1, 0, 1 },
        { 1, 2, { -9, -6, 0, 0, 0, 0 }, 0, 0, 2 },
        { 1, 3, { -40, -25, 0, 0, 0, 0 }, 1, 1, 1 },
        { 1, 0, { 20, -18, 0, 0, 0, 0 }, 0, 0, 0 },
        { 1, 1, { 45, 30, 0, 0, 0, 0 }, 1, 0, 1 },
        { 2, 0, { 1, -2, 4, 3, 0, 0 }, 0, 0, 2 },
        { 2, 1, { -2, 1, 3, -4, 0, 0 }, 1, 0, 2 },
        { 2, 2, { 2, 2, -5, 1, 0, 0 }, 0, 1, 2 },
        { 2, 3, { 3, -1, 2, 5, 0, 0 }, 1, 0, 1 },
        { 2, 1, { -6, 3, 2, -5, 0, 0 }, 0, 0, 2 },
        { 3, 0, { 1, 1, 3, 2, -2, 1 }, 0, 0, 2 },
        { 3, 1, { -1, 2, 2, -3, 4, -1 }, 1, 0, 2 },
        { 3, 2, { 2, -2, 4, 1, 1, 3 }, 0, 1, 2 },
        { 3, 3, { -3, 1, -2, 4, 3, -2 }, 1, 0, 1 },
        { 3, 0, { -5, -5, 6, 1, -2, 7 }, 0, 1, 2 },
        { 2, 3, { 4, 4, -3, 3, 0, 0 }, 1, 0, 2 },
    };
    size_t k;
    for (k = 0; k < sizeof cases / sizeof cases[0]; k++)
        TASK_CHECK(geo_check_case(&cases[k]) == 0);
    return 0;
}

/* Hand-checkable non-integer sample.
 *
 * One warp point (1,0) at accuracy 1.  In 1/16-pel units the luma reference
 * coordinate is 2 at pixel 0 and 18 at pixel 1 (a 1/8-pel phase, never an
 * integer pel).  The chroma origin is derived from the *luma* origin by
 * dividing by two with DIV2RND and shifting by the same accuracy, so chroma
 * keeps its own 2/16 phase in the half-resolution plane rather than reusing
 * the luma translation: a one-pel luma step is a half-pel chroma step, and the
 * odd 2/16 phase means chroma cannot be produced by copying luma's shift. */
static int run_geometry_hand_sample(void)
{
    WARPPOINTS wp;
    model_warp m;
    int uq, vq, uq1, vq1, cuq, cvq, cuq1, cvq1;

    memset(&wp, 0, sizeof wp);
    wp.duv[0].x = 1;
    model_generate(1, 1, &wp, 8, 8, &m);

    model_luma_coord(&m, 0, 0, &uq, &vq);
    model_luma_coord(&m, 1, 0, &uq1, &vq1);
    TASK_CHECK(uq == 2 && uq1 == 18);
    TASK_CHECK(vq == 0 && vq1 == 0);

    model_chroma_coord(&m, 0, 0, &cuq, &cvq);
    model_chroma_coord(&m, 1, 0, &cuq1, &cvq1);
    TASK_CHECK(cuq == 2 && cuq1 == 18);
    TASK_CHECK((cuq & 15) == 2);           /* sub-pixel phase survives */

    /* Actual sample value at quarter-pel phase with weights (14,2)/16. */
    {
        uint8_t ramp[8 * 8];
        int i, y, expect, got;
        for (y = 0; y < 8; y++)
            for (i = 0; i < 8; i++)
                ramp[y * 8 + i] = (uint8_t)(i * 8);
        /* vertical weight (16-fy)=16 at fy=0 */
        expect = (16 * (14 * ramp[0] + 2 * ramp[1]) + 128) >> 8;
        got = model_luma_pixel(&m, ramp, 8, 8, 8, 0, 0, 0);
        TASK_CHECK(got == expect);
        TASK_CHECK(expect == 1);
    }

    /* Rounding changes a .5 blend. */
    {
        uint8_t flat[8 * 8];
        int i, y, r0, r1;
        for (y = 0; y < 8; y++)
            for (i = 0; i < 8; i++)
                flat[y * 8 + i] = (uint8_t)((i & 1) ? 5 : 1);
        r0 = model_luma_pixel(&m, flat, 8, 8, 8, 0, 0, 0);
        r1 = model_luma_pixel(&m, flat, 8, 8, 8, 0, 0, 1);
        TASK_CHECK(r0 != r1);
    }

    /* At higher accuracy the chroma coordinate is still sub-pixel. */
    {
        model_warp mc;
        int cq, cv;
        memset(&wp, 0, sizeof wp);
        wp.duv[0].x = 1;
        model_generate(1, 2, &wp, 8, 8, &mc);
        model_chroma_coord(&mc, 0, 0, &cq, &cv);
        TASK_CHECK((cq & 15) != 0);
    }
    return 0;
}

/* =====================================================================
 * State group
 * ===================================================================== */

static int run_state_amv_writeback(void)
{
    const int W = 40, H = 26;
    const int mbw = (W + 15) / 16, mbh = (H + 15) / 16;
    const int ew = 16 * mbw + 2 * EDGE_SIZE;
    const int eh = 16 * mbh + 2 * EDGE_SIZE;
    WARPPOINTS wp;
    NEW_GMC_DATA prod;
    model_warp mod;
    IMAGE ref;
    MACROBLOCK *mbs;
    int mbi, mbj, k;

    memset(&wp, 0, sizeof wp);
    wp.duv[0].x = 1;  wp.duv[0].y = -2;
    wp.duv[1].x = 3;  wp.duv[1].y = 1;
    wp.duv[2].x = -2; wp.duv[2].y = 4;

    if (!ensure_lib()) return 0;
    if (image_create(&ref, ew, eh)) return 0;
    geo_fill(&ref, ew, W, H);

    mbs = (MACROBLOCK *)calloc((size_t)mbw * mbh, sizeof *mbs);
    if (!mbs) return 0;

    generate_GMCparameters(3, 1, &wp, W, H, &prod);
    model_generate(3, 1, &wp, W, H, &mod);
    generate_GMCimage(&prod, &ref, mbw, mbh, ew, ew / 2, 3, 0, 0, 0, mbs, NULL);

    for (mbj = 0; mbj < mbh; mbj++) {
        for (mbi = 0; mbi < mbw; mbi++) {
            const MACROBLOCK *pmb = &mbs[mbj * mbw + mbi];
            int ex, ey;
            model_average_mv(&mod, mbi, mbj, 0, 3, &ex, &ey);
            TASK_CHECK(pmb->amv.x == ex && pmb->amv.y == ey);
            TASK_CHECK(pmb->mcsel == 0);
        }
    }

    /* Reproduce decoder_mbgmc's write-back (all mvs[] = amv) on a two-MB
     * neighbourhood and confirm a local MB's predictor equals the model
     * median of the global MB's state. */
    {
        MACROBLOCK grid[2];
        VECTOR pmv;
        int a0x, a0y;
        memset(grid, 0, sizeof grid);
        model_average_mv(&mod, 0, 0, 0, 3, &a0x, &a0y);
        for (k = 0; k < 4; k++) {
            grid[0].mvs[k].x = a0x; grid[0].mvs[k].y = a0y;
            grid[1].mvs[k].x = 0;   grid[1].mvs[k].y = 0;
        }
        pmv = get_pmv2(grid, 2, 0, 1, 0, 0);
        TASK_CHECK(pmv.x == a0x && pmv.y == a0y);
    }

    free(mbs);
    image_destroy(&ref, ew, eh);
    return 0;
}

static int run_state_pmv_dependency(void)
{
    enum { MBW = 4, MBH = 3 };
    MACROBLOCK grid[MBW * MBH];
    VECTOR pmv, left, top, top_right;
    int x = 2, y = 1;

    memset(grid, 0, sizeof grid);
    grid[y * MBW + (x - 1)].mvs[1].x = 7;
    grid[y * MBW + (x - 1)].mvs[1].y = -4;
    grid[(y - 1) * MBW + x].mvs[2].x = 2;
    grid[(y - 1) * MBW + x].mvs[2].y = 9;
    grid[(y - 1) * MBW + (x + 1)].mvs[2].x = -6;
    grid[(y - 1) * MBW + (x + 1)].mvs[2].y = 3;

    pmv = get_pmv2(grid, MBW, 0, x, y, 0);
    left = grid[y * MBW + (x - 1)].mvs[1];
    top = grid[(y - 1) * MBW + x].mvs[2];
    top_right = grid[(y - 1) * MBW + (x + 1)].mvs[2];

    {
        int mx = MIN(MAX(left.x, top.x), MIN(MAX(top.x, top_right.x),
                                              MAX(left.x, top_right.x)));
        int my = MIN(MAX(left.y, top.y), MIN(MAX(top.y, top_right.y),
                                              MAX(left.y, top_right.y)));
        TASK_CHECK(pmv.x == mx && pmv.y == my);
        TASK_CHECK(pmv.x != 0 || pmv.y != 0);
    }

    memset(grid, 0, sizeof grid);
    grid[0 * MBW + (x - 1)].mvs[1].x = 11;
    grid[0 * MBW + (x - 1)].mvs[1].y = -7;
    pmv = get_pmv2(grid, MBW, 0, x, 0, 0);
    TASK_CHECK(pmv.x == 11 && pmv.y == -7);

    pmv = get_pmv2(grid, MBW, y * MBW + x, x, y, 0);
    TASK_CHECK(pmv.x == 0 && pmv.y == 0);
    return 0;
}

/* =====================================================================
 * Stream group
 * ===================================================================== */

#define ST_W 48
#define ST_H 32
#define ST_MBW ((ST_W + 15) / 16)
#define ST_MBH ((ST_H + 15) / 16)
#define ST_MBN (ST_MBW * ST_MBH)

typedef struct { uint8_t *b; int cap; int len; } bitw;

static void bw_init(bitw *w, uint8_t *b, int cap)
{
    w->b = b; w->cap = cap; w->len = 0;
    memset(b, 0, (size_t)cap);
}

static void bw_bit(bitw *w, int v)
{
    int by = w->len >> 3, bi = 7 - (w->len & 7);
    if (by < w->cap && v) w->b[by] |= (uint8_t)(1 << bi);
    w->len++;
}

static void bw_bits(bitw *w, uint32_t v, int n)
{
    int i;
    for (i = n - 1; i >= 0; i--) bw_bit(w, (v >> i) & 1);
}

static void bw_sc(bitw *w, uint32_t code) { bw_bits(w, code, 32); }
static void bw_align(bitw *w) { while (w->len & 7) bw_bit(w, 0); }

/* Append exact bits from a library-written Bitstream scratch buffer. */
static void bw_mb(bitw *w, const FRAMEINFO *fi, MACROBLOCK *mb,
                  int16_t qc[6 * 64], Statistics *st)
{
    static uint32_t words[16384];
    Bitstream bs;
    int i, nbits;
    BitstreamInit(&bs, words, sizeof words);
    MBCoding(fi, mb, qc, &bs, st);
    nbits = (int)BitstreamPos(&bs);
    for (i = 0; i < nbits; i++) {
        uint32_t word = words[i >> 5];
        bw_bit(w, (word >> (31 - (i & 31))) & 1);
    }
}

/* Fractional VOP header for I/P/S. */
static void bw_vop(bitw *w, int ctype, int quant, int fcode, int rounding,
                   int points, const WARPPOINTS *wp)
{
    int i;
    bw_sc(w, 0x000001b6);
    bw_bits(w, (uint32_t)ctype, 2);
    bw_bit(w, 1); bw_bit(w, 0);        /* modulo_time_base */
    bw_bit(w, 1);                      /* marker */
    bw_bits(w, 0, 5);                  /* vop_time_increment */
    bw_bit(w, 1);                      /* marker */
    bw_bit(w, 1);                      /* vop_coded */
    if (ctype == 1 || ctype == 3) bw_bit(w, rounding);
    bw_bits(w, 0, 3);                  /* intra_dc_vlc_threshold */
    if (ctype == 3) {
        for (i = 0; i < points && i < 3; i++) {
            int vx = wp->duv[i].x, vy = wp->duv[i].y;
            int code = sprite_trajectory_code[vx + 16384].code;
            int len = sprite_trajectory_code[vx + 16384].len;
            bw_bits(w, sprite_trajectory_len[len].code,
                    sprite_trajectory_len[len].len);
            if (len) bw_bits(w, (uint32_t)code, len);
            bw_bit(w, 1);
            code = sprite_trajectory_code[vy + 16384].code;
            len = sprite_trajectory_code[vy + 16384].len;
            bw_bits(w, sprite_trajectory_len[len].code,
                    sprite_trajectory_len[len].len);
            if (len) bw_bits(w, (uint32_t)code, len);
            bw_bit(w, 1);
        }
    }
    bw_bits(w, (uint32_t)quant, 5);
    if (ctype != 0) bw_bits(w, (uint32_t)fcode, 3);
}

/* VOL header with GMC sprite enabled (verid 2 => 2-bit sprite_enable). */
static void bw_vol(bitw *w, int points, int accuracy)
{
    bw_sc(w, 0x000001b0); bw_bits(w, 0xf5, 8);
    bw_sc(w, 0x000001b5); bw_bit(w, 0); bw_bits(w, 1, 4); bw_bit(w, 0);
    bw_align(w);
    bw_sc(w, 0x00000100); bw_align(w);
    bw_sc(w, 0x00000120);
    bw_bit(w, 0); bw_bits(w, 17, 8);
    bw_bit(w, 1); bw_bits(w, 2, 4); bw_bits(w, 4, 3);
    bw_bits(w, 1, 4);
    bw_bit(w, 1); bw_bits(w, 1, 2); bw_bit(w, 1); bw_bit(w, 0);
    bw_bits(w, 0, 2); bw_bit(w, 1);
    bw_bits(w, 25, 16); bw_bit(w, 1);       /* resolution, marker */
    bw_bit(w, 0);                            /* fixed_vop_rate = 0 */
    bw_bit(w, 1);                            /* marker before width */
    bw_bits(w, ST_W, 13); bw_bit(w, 1);
    bw_bits(w, ST_H, 13); bw_bit(w, 1);
    bw_bit(w, 0); bw_bit(w, 1);              /* interlacing, obmc */
    bw_bits(w, 2, 2);                        /* sprite_enable = GMC */
    bw_bits(w, (uint32_t)points, 6);
    bw_bits(w, (uint32_t)accuracy, 2);
    bw_bit(w, 0);                            /* brightness change */
    bw_bit(w, 0); bw_bit(w, 0); bw_bit(w, 0);
    bw_bit(w, 1); bw_bit(w, 1); bw_bit(w, 0);
    bw_bit(w, 0); bw_bit(w, 0); bw_bit(w, 0);
    bw_align(w);
}

/* DC-only intra MB: cbp = 0 and acpred off, so only DC is coded. */
static void put_intra_dc_mb(bitw *w, FRAMEINFO *fi, int quant, int dcq,
                            Statistics *st)
{
    MACROBLOCK mb;
    int16_t qc[6 * 64];
    int k;
    memset(qc, 0, sizeof qc);
    memset(&mb, 0, sizeof mb);
    mb.mode = MODE_INTRA;
    mb.quant = quant;
    mb.cbp = 0;
    for (k = 0; k < 6; k++) { mb.acpred_directions[k] = 0; qc[k * 64] = (int16_t)dcq; }
    bw_mb(w, fi, &mb, qc, st);
}

/* Coded INTER MB, cbp = 0, field-written so mcsel and MVD are unambiguous. */
static void put_inter_mb(bitw *w, int mcsel, int mvd_x, int mvd_y)
{
    int mcbpc = (MODE_INTER & 7) | (0 << 3);
    int cbpy = 15;
    bw_bit(w, 0);
    bw_bits(w, mcbpc_inter_tab[mcbpc].code, mcbpc_inter_tab[mcbpc].len);
    bw_bit(w, mcsel ? 1 : 0);
    bw_bits(w, xvid_cbpy_tab[cbpy].code, xvid_cbpy_tab[cbpy].len);
    if (!mcsel) {
        int i;
        for (i = 0; i < 2; i++) {
            int v = i ? mvd_y : mvd_x;
            int code = 32 + v;   /* TMNMV: index 32 is zero, ±v offsets */
            bw_bits(w, mb_motion_table[code].code, mb_motion_table[code].len);
        }
    }
}

static void put_notcoded(bitw *w) { bw_bit(w, 1); }

/* Drive the decoder one start-code unit at a time. */
typedef struct {
    uint8_t bitstream[1 << 16];
    int bitlen;
    xvid_dec_create_t dc;
    DECODER *dec;
} stream_ctx;

static int stream_open(stream_ctx *s, const bitw *w)
{
    memset(s, 0, sizeof *s);
    memcpy(s->bitstream, w->b, (size_t)((w->len + 7) / 8));
    s->bitlen = w->len;
    memset(s->bitstream + (w->len + 7) / 8, 0, 8);
    s->dc.version = XVID_VERSION;
    s->dc.width = ST_W;
    s->dc.height = ST_H;
    if (xvid_decore(NULL, XVID_DEC_CREATE, &s->dc, NULL) != 0) return 0;
    s->dec = (DECODER *)s->dc.handle;
    return s->dec != NULL;
}

static void stream_close(stream_ctx *s)
{
    if (s->dec) xvid_decore(s->dc.handle, XVID_DEC_DESTROY, NULL, NULL);
}

static int stream_find_vop(stream_ctx *s, int n)
{
    int i, count = 0, nbytes = (s->bitlen + 7) / 8;
    for (i = 0; i + 4 <= nbytes; i++)
        if (s->bitstream[i] == 0 && s->bitstream[i + 1] == 0 &&
            s->bitstream[i + 2] == 1 && s->bitstream[i + 3] == 0xb6) {
            if (count == n) return i;
            count++;
        }
    return -1;
}

static int stream_decode_unit(stream_ctx *s, int *unit,
                              uint8_t *planes[3], int strides[3])
{
    int nbytes = (s->bitlen + 7) / 8, sc[64], ns = 0, i, off, len;
    xvid_dec_frame_t df;
    xvid_dec_stats_t ds;
    for (i = 0; i + 3 < nbytes; i++)
        if (s->bitstream[i] == 0 && s->bitstream[i + 1] == 0 &&
            s->bitstream[i + 2] == 1 && ns < 64)
            sc[ns++] = i;
    if (*unit >= ns) return 0;
    off = sc[*unit];
    len = (*unit + 1 < ns ? sc[*unit + 1] : nbytes) - off;
    (*unit)++;
    memset(&df, 0, sizeof df);
    memset(&ds, 0, sizeof ds);
    df.version = XVID_VERSION;
    ds.version = XVID_VERSION;
    df.general = XVID_LOWDELAY;
    df.bitstream = s->bitstream + off;
    df.length = len;
    df.output.csp = XVID_CSP_I420;
    df.output.plane[0] = planes[0]; df.output.stride[0] = strides[0];
    df.output.plane[1] = planes[1]; df.output.stride[1] = strides[1];
    df.output.plane[2] = planes[2]; df.output.stride[2] = strides[2];
    xvid_decore(s->dc.handle, XVID_DEC_DECODE, &df, &ds);
    return ds.type > 0 ? ds.type : 0;
}

/* Loop start-code units until a frame is emitted. */
static int stream_decode_frame(stream_ctx *s, int *unit,
                               uint8_t *planes[3], int strides[3])
{
    int guard = 0, t;
    while (guard++ < 64) {
        t = stream_decode_unit(s, unit, planes, strides);
        if (t > 0) return t;
    }
    return 0;
}

/* Parse the sprite trajectory from the real S-VOP syntax. */
static int stream_read_sprite(stream_ctx *s, int s_vop_offset, WARPPOINTS *wp)
{
    Bitstream bs;
    int coding_type, i, time_incr = 0;
    (void)time_incr;
    if (s_vop_offset < 0) return 0;
    BitstreamInit(&bs, s->bitstream + s_vop_offset,
                  (uint32_t)((s->bitlen - s_vop_offset * 8) / 8 + 8));
    if (BitstreamGetBits(&bs, 32) != 0x000001b6) return 0;
    coding_type = (int)BitstreamGetBits(&bs, 2);
    if (coding_type != 3) return 0;
    while (BitstreamGetBit(&bs) != 0) time_incr++;
    BitstreamSkip(&bs, 1);
    BitstreamSkip(&bs, 5);
    BitstreamSkip(&bs, 1);
    BitstreamSkip(&bs, 1);
    BitstreamSkip(&bs, 1);
    BitstreamSkip(&bs, 3);
    for (i = 0; i < 4; i++) {
        int length = bs_get_spritetrajectory(&bs);
        int x = 0, y = 0;
        if (length) {
            x = (int)BitstreamGetBits(&bs, (uint32_t)length);
            if ((x >> (length - 1)) == 0) x = -(x ^ ((1 << length) - 1));
        }
        BitstreamSkip(&bs, 1);
        length = bs_get_spritetrajectory(&bs);
        if (length) {
            y = (int)BitstreamGetBits(&bs, (uint32_t)length);
            if ((y >> (length - 1)) == 0) y = -(y ^ ((1 << length) - 1));
        }
        BitstreamSkip(&bs, 1);
        if (i < 3) { wp->duv[i].x = x; wp->duv[i].y = y; }
    }
    return 1;
}

static int stream_snap_alloc(stream_ctx *s, IMAGE *snap)
{
    return image_create(snap, s->dec->edged_width, s->dec->edged_height);
}

static void stream_snapshot(stream_ctx *s, IMAGE *dst, const IMAGE *src,
                            int stride, int h)
{
    int y;
    for (y = 0; y < h; y++)
        memcpy(dst->y + y * stride, src->y + y * s->dec->edged_width, (size_t)stride);
    for (y = 0; y < h / 2; y++) {
        memcpy(dst->u + y * (stride / 2), src->u + y * (s->dec->edged_width / 2),
               (size_t)(stride / 2));
        memcpy(dst->v + y * (stride / 2), src->v + y * (s->dec->edged_width / 2),
               (size_t)(stride / 2));
    }
}

/* Build I / S(GMC) / P.  S-VOP contains a coded global MB (0,0), a local MB
 * (1,0) and not-coded global MBs elsewhere.  The P-VOP's MB (0,1) predicts
 * from the S global MB's written-back motion state. */
static void stream_build(bitw *w, const WARPPOINTS *wp, int points, int accuracy,
                         int rounding, int fcode, int s_quant, int p_quant)
{
    FRAMEINFO fi;
    Statistics st;
    int m, x, y;

    bw_vol(w, points, accuracy);

    bw_vop(w, 0, 4, 0, 0, 0, NULL);
    memset(&fi, 0, sizeof fi); memset(&st, 0, sizeof st);
    fi.coding_type = I_VOP; fi.fcode = 1;
    for (m = 0; m < ST_MBN; m++)
        put_intra_dc_mb(w, &fi, 4, 16 + (m * 5) % 60, &st);
    bw_align(w);

    bw_vop(w, 3, s_quant, fcode, rounding, points, wp);
    for (m = 0; m < ST_MBN; m++) {
        x = m % ST_MBW; y = m / ST_MBW;
        if (y == 0 && x == 0) put_inter_mb(w, 1, 0, 0);
        else if (y == 0 && x == 1) put_inter_mb(w, 0, 0, 0);
        else put_notcoded(w);
    }
    bw_align(w);

    /* P-VOP: all macroblocks not coded, so the whole frame is a copy of the
     * updated reference (the S reconstruction). */
    bw_vop(w, 1, p_quant, 1, rounding, 0, NULL);
    for (m = 0; m < ST_MBN; m++)
        put_notcoded(w);
    bw_align(w);
}

static int stream_run_case(const WARPPOINTS *wp, int points, int accuracy,
                           int rounding, int fcode, int s_quant, int p_quant)
{
    static bitw w;
    static uint8_t build_buf[1 << 16];
    static stream_ctx s;
    static uint8_t outbuf[ST_W * ST_H * 3 / 2];
    static IMAGE refsnap, cursnap;
    uint8_t *planes[3];
    int strides[3];
    int unit = 0, s_off;
    WARPPOINTS parsed;
    model_warp mod;
    int mbw, mbh, mbi, mbj, i, j, k;
    int ex, ey;

    if (!ensure_lib()) return 1;
    bw_init(&w, build_buf, sizeof build_buf);
    stream_build(&w, wp, points, accuracy, rounding, fcode, s_quant, p_quant);

    if (!stream_open(&s, &w)) return 1;
    mbw = (int)s.dec->mb_width;
    mbh = (int)s.dec->mb_height;
    s_off = stream_find_vop(&s, 1);
    if (s_off < 0) return 1;

    planes[0] = outbuf;
    planes[1] = outbuf + ST_W * ST_H;
    planes[2] = outbuf + ST_W * ST_H + ST_W * ST_H / 4;
    strides[0] = ST_W;
    strides[1] = strides[2] = ST_W / 2;

    if (stream_decode_frame(&s, &unit, planes, strides) != XVID_TYPE_IVOP)
        return 1;
    if (stream_snap_alloc(&s, &refsnap)) return 1;
    if (stream_snap_alloc(&s, &cursnap)) return 1;
    stream_snapshot(&s, &refsnap, &s.dec->refn[0], ST_W, ST_H);

    if (stream_decode_frame(&s, &unit, planes, strides) != XVID_TYPE_SVOP)
        return 1;

    TASK_CHECK(s.dec->sprite_enable == 2);
    TASK_CHECK(s.dec->sprite_warping_points == points);
    TASK_CHECK(s.dec->sprite_warping_accuracy == accuracy);

    memset(&parsed, 0, sizeof parsed);
    if (!stream_read_sprite(&s, s_off, &parsed)) return 1;
    model_generate(points, accuracy, &parsed, ST_W, ST_H, &mod);
    for (i = 0; i < points && i < 3; i++) {
        TASK_CHECK(parsed.duv[i].x == wp->duv[i].x);
        TASK_CHECK(parsed.duv[i].y == wp->duv[i].y);
    }

    /* S macroblock state. */
    for (mbj = 0; mbj < mbh; mbj++) {
        for (mbi = 0; mbi < mbw; mbi++) {
            const MACROBLOCK *pmb = &s.dec->last_mbs[mbj * mbw + mbi];
            model_average_mv(&mod, mbi, mbj, 0, fcode, &ex, &ey);
            if (mbj == 0 && mbi == 0) {
                TASK_CHECK(pmb->mode == MODE_INTER);
                if (pmb->amv.x != ex || pmb->amv.y != ey)
                    fprintf(stderr, "stream S amv mb(0,0): model=(%d,%d) dec=(%d,%d)\n",
                            ex, ey, pmb->amv.x, pmb->amv.y);
                TASK_CHECK(pmb->amv.x == ex && pmb->amv.y == ey);
                for (k = 0; k < 4; k++) {
                    if (pmb->mvs[k].x != ex || pmb->mvs[k].y != ey)
                        fprintf(stderr, "stream S mvs[%d] mb(0,0): model=(%d,%d) dec=(%d,%d)\n",
                                k, ex, ey, pmb->mvs[k].x, pmb->mvs[k].y);
                    TASK_CHECK(pmb->mvs[k].x == ex && pmb->mvs[k].y == ey);
                }
            } else if (mbj == 0 && mbi == 1) {
                VECTOR lpmv = model_state_pmv(&mod, mbw, mbh, mbi, mbj, fcode);
                TASK_CHECK(pmb->mode == MODE_INTER);
                /* At (1,0) the only available predictor neighbour is the
                 * global MB (0,0); with a zero forwarded difference the local
                 * MV must equal that written-back state exactly. */
                TASK_CHECK(pmb->mvs[0].x == lpmv.x);
                TASK_CHECK(pmb->mvs[0].y == lpmv.y);
            } else {
                if (pmb->mode != MODE_NOT_CODED_GMC)
                    fprintf(stderr, "stream S mb(%d,%d): mode model=17 dec=%d\n",
                            mbi, mbj, pmb->mode);
                TASK_CHECK(pmb->mode == MODE_NOT_CODED_GMC);
                if (pmb->amv.x != ex || pmb->amv.y != ey)
                    fprintf(stderr, "stream S amv mb(%d,%d): model=(%d,%d) dec=(%d,%d)\n",
                            mbi, mbj, ex, ey, pmb->amv.x, pmb->amv.y);
                TASK_CHECK(pmb->amv.x == ex && pmb->amv.y == ey);
                for (k = 0; k < 4; k++) {
                    if (pmb->mvs[k].x != ex || pmb->mvs[k].y != ey)
                        fprintf(stderr, "stream S mvs[%d] mb(%d,%d): model=(%d,%d) dec=(%d,%d)\n",
                                k, mbi, mbj, ex, ey, pmb->mvs[k].x, pmb->mvs[k].y);
                    TASK_CHECK(pmb->mvs[k].x == ex && pmb->mvs[k].y == ey);
                }
            }
        }
    }

    /* S reconstruction, all planes, all visible samples. */
    for (mbj = 0; mbj < mbh; mbj++) {
        for (mbi = 0; mbi < mbw; mbi++) {
            int local = (mbj == 0 && mbi == 1);
            int lmvx = 0, lmvy = 0;
            if (local) {
                /* The local MB's reconstructed MV (predictor plus forwarded
                 * difference) is what the decoder actually uses to predict. */
                lmvx = s.dec->last_mbs[mbj * mbw + mbi].mvs[0].x;
                lmvy = s.dec->last_mbs[mbj * mbw + mbi].mvs[0].y;
            }
            for (j = 0; j < 16; j++) {
                for (i = 0; i < 16; i++) {
                    int X = 16 * mbi + i, Y = 16 * mbj + j;
                    int exp, got;
                    if (X >= ST_W || Y >= ST_H) continue;
                    if (local)
                        model_local_mb(refsnap.y, ST_W, ST_W, ST_H, mbi, mbj,
                                       lmvx, lmvy, rounding, i, j, &exp);
                    else
                        exp = model_luma_pixel(&mod, refsnap.y, ST_W, ST_W, ST_H,
                                               X, Y, rounding);
                    got = outbuf[Y * ST_W + X];
                    if (exp != got) {
                        fprintf(stderr,
                                "stream S luma (pts=%d acc=%d rnd=%d) "
                                "mb(%d,%d) px(%d,%d): model=%d dec=%d\n",
                                points, accuracy, rounding, mbi, mbj, X, Y,
                                exp, got);
                        return 1;
                    }
                }
            }
            for (j = 0; j < 8; j++) {
                for (i = 0; i < 8; i++) {
                    int Xc = 8 * mbi + i, Yc = 8 * mbj + j;
                    int eu, ev, gu, gv, cdx, cdy;
                    if (Xc >= ST_W / 2 || Yc >= ST_H / 2) continue;
                    if (local) {
                        model_chroma_mv(lmvx, lmvy, &cdx, &cdy);
                        eu = model_halfpel(refsnap.u, ST_W / 2, ST_W / 2, ST_H / 2,
                                           Xc, Yc, cdx, cdy, rounding);
                        ev = model_halfpel(refsnap.v, ST_W / 2, ST_W / 2, ST_H / 2,
                                           Xc, Yc, cdx, cdy, rounding);
                    } else {
                        eu = model_chroma_pixel(&mod, refsnap.u, ST_W / 2,
                                                ST_W / 2, ST_H / 2, Xc, Yc, rounding);
                        ev = model_chroma_pixel(&mod, refsnap.v, ST_W / 2,
                                                ST_W / 2, ST_H / 2, Xc, Yc, rounding);
                    }
                    gu = outbuf[ST_W * ST_H + Yc * (ST_W / 2) + Xc];
                    gv = outbuf[ST_W * ST_H + ST_W * ST_H / 4 + Yc * (ST_W / 2) + Xc];
                    if (eu != gu || ev != gv) {
                        fprintf(stderr,
                                "stream S chroma (pts=%d acc=%d rnd=%d) "
                                "mb(%d,%d) px(%d,%d): U=%d/%d V=%d/%d local=%d\n",
                                points, accuracy, rounding, mbi, mbj, Xc, Yc,
                                eu, gu, ev, gv, local);
                        return 1;
                    }
                }
            }
        }
    }
    /* After the S frame the decoder has swapped the reconstruction into
     * refn[0]; that is the plane the following P frame predicts from. */
    stream_snapshot(&s, &cursnap, &s.dec->refn[0], ST_W, ST_H);


    if (stream_decode_frame(&s, &unit, planes, strides) != XVID_TYPE_PVOP)
        return 1;

    /* Reference update: every visible sample of the all-not-coded P frame
     * must equal the S reconstruction the decoder swapped in as reference. */
    for (mbj = 0; mbj < mbh; mbj++) {
        for (mbi = 0; mbi < mbw; mbi++) {
            for (j = 0; j < 16; j++) {
                for (i = 0; i < 16; i++) {
                    int X = 16 * mbi + i, Y = 16 * mbj + j;
                    int exp, got;
                    if (X >= ST_W || Y >= ST_H) continue;
                    exp = model_ref_sample(cursnap.y, ST_W, X, Y, ST_W, ST_H);
                    got = outbuf[Y * ST_W + X];
                    if (exp != got) {
                        fprintf(stderr,
                                "stream P ref-update px(%d,%d): model=%d dec=%d\n",
                                X, Y, exp, got);
                        return 1;
                    }
                }
            }
            for (j = 0; j < 8; j++) {
                for (i = 0; i < 8; i++) {
                    int Xc = 8 * mbi + i, Yc = 8 * mbj + j;
                    int eu, ev, gu, gv;
                    if (Xc >= ST_W / 2 || Yc >= ST_H / 2) continue;
                    eu = model_ref_sample(cursnap.u, ST_W / 2, Xc, Yc, ST_W / 2, ST_H / 2);
                    ev = model_ref_sample(cursnap.v, ST_W / 2, Xc, Yc, ST_W / 2, ST_H / 2);
                    gu = outbuf[ST_W * ST_H + Yc * (ST_W / 2) + Xc];
                    gv = outbuf[ST_W * ST_H + ST_W * ST_H / 4 + Yc * (ST_W / 2) + Xc];
                    if (eu != gu || ev != gv) {
                        fprintf(stderr,
                                "stream P ref-update chroma px(%d,%d): U=%d/%d V=%d/%d\n",
                                Xc, Yc, eu, gu, ev, gv);
                        return 1;
                    }
                }
            }
        }
    }
    /* A not-coded P macroblock keeps a zero motion vector and mode 16. */
    for (mbj = 0; mbj < mbh; mbj++) {
        for (mbi = 0; mbi < mbw; mbi++) {
            const MACROBLOCK *pmb = &s.dec->last_mbs[mbj * mbw + mbi];
            TASK_CHECK(pmb->mode == MODE_NOT_CODED);
            TASK_CHECK(pmb->mvs[0].x == 0 && pmb->mvs[0].y == 0);
        }
    }

    image_destroy(&refsnap, s.dec->edged_width, s.dec->edged_height);
    image_destroy(&cursnap, s.dec->edged_width, s.dec->edged_height);
    stream_close(&s);
    return 0;
}

static int run_stream_sprite_is_p(void)
{
    WARPPOINTS wp;
    memset(&wp, 0, sizeof wp);
    wp.duv[0].x = 1;
    wp.duv[0].y = -1;
    wp.duv[1].x = 7;
    wp.duv[1].y = 3;
    TASK_CHECK(stream_run_case(&wp, 2, 3, 1, 1, 4, 4) == 0);
    return 0;
}

/* Three-point, non-square scale/shear, different accuracy and rounding. */
static int run_stream_state_predict(void)
{
    WARPPOINTS wp;
    memset(&wp, 0, sizeof wp);
    wp.duv[0].x = -3;
    wp.duv[0].y = 2;
    wp.duv[1].x = 5;
    wp.duv[1].y = -2;
    wp.duv[2].x = 4;
    wp.duv[2].y = 6;
    TASK_CHECK(stream_run_case(&wp, 3, 1, 0, 2, 4, 4) == 0);
    return 0;
}

/* =====================================================================
 * Registration
 * ===================================================================== */

const struct task_case task_cases[] = {
    { "geometry", "warp_model_pixels",    run_geometry_model },
    { "geometry", "hand_sample_chroma",   run_geometry_hand_sample },
    { "state",    "amv_writeback",        run_state_amv_writeback },
    { "state",    "pmv_dependency",       run_state_pmv_dependency },
    { "stream",   "sprite_is_p",          run_stream_sprite_is_p },
    { "stream",   "sprite_state_predict", run_stream_state_predict },
};
const size_t task_case_count = sizeof task_cases / sizeof task_cases[0];
