// Task test for GL_QUADRATIC_CURVES_PGL.
//
// This file is intentionally not a standalone program: task_support/driver.c
// supplies main() and links the PortableGL implementation built from
// checks/pgl_impl.cpp.  It only includes the public amalgamated header (no
// PORTABLEGL_IMPLEMENTATION) and registers the geometry / attributes /
// submission case groups through task_cases / task_case_count.
//
// Geometry coverage and the selected parameter are checked against an
// independent double-precision reference that re-derives parameter-domain
// clipping and minimizes the point-to-curve squared distance with a dense
// grid plus golden-section refinement (a different method than the
// implementation's Bernstein-Descartes root isolation).  Varying values,
// gl_FragCoord, depth and callback counts are checked from shader callbacks.

#include "portablegl.h"
#include "task_support/check.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>
#include <algorithm>

/* ------------------------------------------------------------------ */
/* Recording shader callbacks                                          */
/* ------------------------------------------------------------------ */

struct FragRec {
    float fx, fy, fz, fw;
    float in[4];
    int ix, iy;
};

struct Recorder {
    std::vector<FragRec> recs;
    int vs_calls = 0;
    int fs_calls = 0;
    float color[4] = { 1.0f, 0.0f, 0.0f, 1.0f };
    int discard_mode = 0;   /* 0 none, 1 discard all, 2 discard in[0] > 0.5 */
    int write_depth = 0;
    float frag_depth = 0.5f;
};

static void q_vs(float* out, vec4* a, Shader_Builtins* b, void* uniforms)
{
    Recorder* r = (Recorder*)uniforms;
    if (r)
        ++r->vs_calls;
    b->gl_Position = a[0];
    out[0] = a[1].x;
    out[1] = a[1].y;
    out[2] = a[1].z;
    out[3] = a[1].w;
}

static void q_inst_vs(float* out, vec4* a, Shader_Builtins* b, void* uniforms)
{
    Recorder* r = (Recorder*)uniforms;
    if (r)
        ++r->vs_calls;
    b->gl_Position = a[0];
    /* a[2] is the divisor-1 instance offset (NDC x shift, scaled by w). */
    b->gl_Position.x += a[2].x * b->gl_Position.w;
    out[0] = a[1].x;       /* t code */
    out[1] = a[1].y;
    out[2] = a[1].z;
    out[3] = (float)b->gl_InstanceID;
}

static void q_fs(float* in, Shader_Builtins* b, void* uniforms)
{
    Recorder* r = (Recorder*)uniforms;
    if (r) {
        ++r->fs_calls;
        FragRec rec;
        rec.fx = b->gl_FragCoord.x;
        rec.fy = b->gl_FragCoord.y;
        rec.fz = b->gl_FragCoord.z;
        rec.fw = b->gl_FragCoord.w;
        rec.ix = (int)floorf(b->gl_FragCoord.x);
        rec.iy = (int)floorf(b->gl_FragCoord.y);
        memset(rec.in, 0, sizeof(rec.in));
        memcpy(rec.in, in, sizeof(float) * 4);
        r->recs.push_back(rec);
        b->gl_FragColor = make_v4(r->color[0], r->color[1], r->color[2], r->color[3]);
        if (r->write_depth)
            b->gl_FragDepth = r->frag_depth;
        if (r->discard_mode == 1)
            b->discard = GL_TRUE;
        else if (r->discard_mode == 2 && in[0] > 0.5f)
            b->discard = GL_TRUE;
    } else {
        b->gl_FragColor = make_v4(1.0f, 0.0f, 0.0f, 1.0f);
    }
}

static void pos_vs(float* out, vec4* a, Shader_Builtins* b, void*)
{
    (void)out;
    b->gl_Position = a[0];
}

static void green_fs(float*, Shader_Builtins* b, void*)
{
    b->gl_FragColor = make_v4(0.0f, 1.0f, 0.0f, 1.0f);
}

/* ------------------------------------------------------------------ */
/* Independent double-precision reference                              */
/* ------------------------------------------------------------------ */

namespace qref {

struct V4 { double x, y, z, w; };
struct Iv { double a, b; };

static void hom(const V4 C[3], double t, V4& h)
{
    double u = 1.0 - t;
    double B0 = u*u, B1 = 2.0*t*u, B2 = t*t;
    h.x = B0*C[0].x + B1*C[1].x + B2*C[2].x;
    h.y = B0*C[0].y + B1*C[1].y + B2*C[2].y;
    h.z = B0*C[0].z + B1*C[1].z + B2*C[2].z;
    h.w = B0*C[0].w + B1*C[1].w + B2*C[2].w;
}

static double bern(const double b[3], double t)
{
    double u = 1.0 - t;
    return b[0]*u*u + b[1]*2.0*t*u + b[2]*t*t;
}

/* Reference parameter-domain clipping (six fixed half spaces). */
static int clip_intervals(const V4 C[3], Iv out[8])
{
    double plane[6][3];
    double bp[40];
    int nbp = 0;
    int ax, side, i, j;
    bp[nbp++] = 0.0;
    bp[nbp++] = 1.0;
    for (ax = 0; ax < 3; ++ax) {
        for (side = 0; side < 2; ++side) {
            int jp = ax*2 + side;
            for (i = 0; i < 3; ++i) {
                double c = (ax == 0 ? C[i].x : ax == 1 ? C[i].y : C[i].z);
                double w = C[i].w;
                plane[jp][i] = (side == 0) ? c + w : w - c;
            }
            /* quadratic roots of the plane polynomial */
            double p0 = plane[jp][0];
            double p1 = -2.0*plane[jp][0] + 2.0*plane[jp][1];
            double p2 = plane[jp][0] - 2.0*plane[jp][1] + plane[jp][2];
            double sc = fabs(p0) + fabs(p1) + fabs(p2);
            if (sc > 1e-300) {
                if (fabs(p2) <= 1e-14*sc) {
                    if (fabs(p1) > 1e-14*sc) {
                        double r = -p0/p1;
                        if (r > 1e-12 && r < 1-1e-12) bp[nbp++] = r;
                    }
                } else {
                    double disc = p1*p1 - 4.0*p2*p0;
                    double ds = p1*p1 + 4.0*fabs(p2*p0) + 1e-300;
                    if (disc < 0.0 && disc > -1e-12*ds) disc = 0.0;
                    if (disc >= 0.0) {
                        double sq = sqrt(disc);
                        double q = -0.5*(p1 + (p1 >= 0 ? sq : -sq));
                        double rr[2] = { q/p2, (q != 0.0 ? p0/q : (-p1-sq)/(2.0*p2)) };
                        for (int k = 0; k < 2; ++k)
                            if (rr[k] > 1e-12 && rr[k] < 1-1e-12) bp[nbp++] = rr[k];
                    }
                }
            }
        }
    }
    std::sort(bp, bp + nbp);
    double br[40];
    int nbr = 0;
    for (i = 0; i < nbp; ++i) {
        if (nbr == 0 || fabs(bp[i] - br[nbr-1]) > 1e-11)
            br[nbr++] = bp[i];
        else
            br[nbr-1] = 0.5*(br[nbr-1] + bp[i]);
    }
    int niv = 0, open = 0;
    double ca = 0.0;
    for (j = 0; j + 1 < nbr; ++j) {
        double mid = 0.5*(br[j] + br[j+1]);
        int ok = 1;
        for (int p = 0; p < 6; ++p)
            if (bern(plane[p], mid) < -1e-11) { ok = 0; break; }
        if (ok) {
            if (!open) { open = 1; ca = br[j]; }
        } else if (open) {
            if (br[j] - ca > 1e-12 && niv < 8) { out[niv].a = ca; out[niv].b = br[j]; ++niv; }
            open = 0;
        }
    }
    if (open && br[nbr-1] - ca > 1e-12 && niv < 8) {
        out[niv].a = ca; out[niv].b = br[nbr-1]; ++niv;
    }
    return niv;
}

static void project(const V4 C[3], const double M[16], double t,
                    double& qx, double& qy, double& qz, double& cw)
{
    V4 h;
    hom(C, t, h);
    double sx = M[0]*h.x + M[4]*h.y + M[8]*h.z + M[12]*h.w;
    double sy = M[1]*h.x + M[5]*h.y + M[9]*h.z + M[13]*h.w;
    double sz = M[2]*h.x + M[6]*h.y + M[10]*h.z + M[14]*h.w;
    double sw = M[3]*h.x + M[7]*h.y + M[11]*h.z + M[15]*h.w;
    qx = sx/sw; qy = sy/sw; qz = sz/sw; cw = h.w;
}

static double d2at(const V4 C[3], const double M[16], double t, double px, double py)
{
    double qx, qy, qz, cw;
    project(C, M, t, qx, qy, qz, cw);
    double dx = qx - px, dy = qy - py;
    return dx*dx + dy*dy;
}

/* Independent global minimizer: dense grid + golden refinement of every grid
 * local minimum and of the two endpoint cells.  Accurate far beyond 1e-6.
 * Tie handling mirrors the spec: on an (essentially) equal squared distance
 * the smallest parameter wins (this matters for constant / duplicated curves). */
static double best_t(const V4 C[3], const double M[16], const Iv* iv, int niv,
                     double px, double py, double& tbest)
{
    const int N = 2048;
    const double TIE = 1e-12;
    double bestD = 1e300;
    double bt = 0.0;
    auto consider = [&](double t, double d) {
        if (d < bestD - TIE) { bestD = d; bt = t; }
        else if (fabs(d - bestD) <= TIE && t < bt) { bt = t; }
    };
    for (int k = 0; k < niv; ++k) {
        double a = iv[k].a, b = iv[k].b;
        double gt[2049], gd[2049];
        for (int i = 0; i <= N; ++i) {
            double t = a + (b-a)*(double)i/(double)N;
            gt[i] = t;
            gd[i] = d2at(C, M, t, px, py);
            consider(t, gd[i]);
        }
        auto golden = [&](double l, double r) {
            for (int it = 0; it < 90; ++it) {
                double m1 = l + (r-l)*0.3819660112501051;
                double m2 = l + (r-l)*0.6180339887498949;
                if (d2at(C, M, m1, px, py) < d2at(C, M, m2, px, py))
                    r = m2;
                else
                    l = m1;
            }
            double t = 0.5*(l+r);
            consider(t, d2at(C, M, t, px, py));
        };
        for (int i = 1; i < N; ++i)
            if (gd[i] <= gd[i-1] && gd[i] <= gd[i+1])
                golden(gt[i-1], gt[i+1]);
        golden(gt[0], gt[2]);
        golden(gt[N-2], gt[N]);
        consider(a, gd[0]);
        consider(b, gd[N]);
    }
    tbest = bt;
    return bestD;
}

static void weights(double t, double B[3])
{
    double u = 1.0 - t;
    B[0] = u*u; B[1] = 2.0*t*u; B[2] = t*t;
}

} /* namespace qref */

/* ------------------------------------------------------------------ */
/* Small test rig: own context + user pixel buffer + recorder           */
/* ------------------------------------------------------------------ */

struct Rig {
    int W, H;
    glContext ctx;
    std::vector<pix_t> fb;
    pix_t* fbptr;
    GLuint vbo = 0;
    Recorder rec;
    bool alive = false;

    Rig(int w, int h) : W(w), H(h), fb((size_t)w*h, 0), fbptr(fb.data()) {
        alive = init_glContext(&ctx, &fbptr, w, h) ? true : false;
        set_glContext(&ctx);
    }
    ~Rig() {
        if (alive)
            free_glContext(&ctx);
    }
    void clear(float r, float g, float b, float a = 1.0f) {
        glClearColor(r, g, b, a);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    }
    GLuint make_program(Recorder& r, vert_func vs, frag_func fs, int n,
                        const GLenum* interp, GLboolean fragdepth_flag = GL_FALSE) {
        GLuint p = pglCreateProgram(vs, fs, n, (GLenum*)interp, fragdepth_flag);
        glUseProgram(p);
        pglSetUniform(&r);
        return p;
    }
    GLuint flex_program(int n, const GLenum* interp, GLboolean fd = GL_FALSE) {
        return make_program(rec, q_vs, q_fs, n, interp, fd);
    }
    void upload(const float* data, size_t nfloats, int stride_floats) {
        if (!vbo)
            glGenBuffers(1, &vbo);
        glBindBuffer(GL_ARRAY_BUFFER, vbo);
        glBufferData(GL_ARRAY_BUFFER, nfloats*sizeof(float), data, GL_STATIC_DRAW);
        glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE,
                              stride_floats*sizeof(float), (void*)0);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE,
                              stride_floats*sizeof(float), (void*)(4*sizeof(float)));
        glEnableVertexAttribArray(1);
    }
    pix_t at(int ix, int iy) const {
        return fb[(size_t)(H - 1 - iy)*W + ix];
    }
    int red_byte(int ix, int iy) const { return (int)((at(ix,iy) & PGL_RMASK) >> PGL_RSHIFT); }
    int green_byte(int ix, int iy) const { return (int)((at(ix,iy) & PGL_GMASK) >> PGL_GSHIFT); }
    int blue_byte(int ix, int iy) const { return (int)((at(ix,iy) & PGL_BMASK) >> PGL_BSHIFT); }
    int alpha_byte(int ix, int iy) const { return (int)((at(ix,iy) & PGL_AMASK) >> PGL_ASHIFT); }
};

static void controls_from_verts(const float v[3][8], qref::V4 C[3])
{
    for (int i = 0; i < 3; ++i)
        C[i] = { (double)v[i][0], (double)v[i][1], (double)v[i][2], (double)v[i][3] };
}

static void matrix_from_ctx(const Rig& rig, double M[16])
{
    for (int i = 0; i < 16; ++i)
        M[i] = (double)rig.ctx.vp_mat[i];
}

/* Compare one single-curve draw's records against the double reference over
 * the whole buffer.  Pixels inside the 1e-4 squared-distance error band are
 * skipped for the coverage equality (the task keeps tests out of that band;
 * the scenes here are chosen with clear margins elsewhere). */
static int compare_map(Rig& rig, const float verts[3][8], double width,
                       bool check_tcode, int* out_niv = nullptr)
{
    qref::V4 C[3];
    double M[16];
    qref::Iv iv[8];
    controls_from_verts(verts, C);
    matrix_from_ctx(rig, M);
    int niv = qref::clip_intervals(C, iv);
    if (out_niv) *out_niv = niv;
    double R2 = (width*0.5)*(width*0.5);

    std::vector<int> index((size_t)rig.W*rig.H, -1);
    for (size_t i = 0; i < rig.rec.recs.size(); ++i) {
        const FragRec& r = rig.rec.recs[i];
        int k = r.iy*rig.W + r.ix;
        TASK_CHECK(r.ix >= 0 && r.ix < rig.W && r.iy >= 0 && r.iy < rig.H);
        TASK_CHECK(index[k] == -1); /* one curve: at most one callback per pixel */
        index[k] = (int)i;
    }

    long strong = 0, band = 0;
    for (int iy = 0; iy < rig.H; ++iy) {
        for (int ix = 0; ix < rig.W; ++ix) {
            double px = ix + 0.5, py = iy + 0.5, tref = 0.0;
            double d2 = qref::best_t(C, M, iv, niv, px, py, tref);
            bool ref_cov = d2 <= R2;
            bool near_band = fabs(d2 - R2) < 1e-4;
            int ri = index[iy*rig.W + ix];
            bool has = (ri >= 0);
            if (near_band) { ++band; continue; }
            TASK_CHECK(ref_cov == has);
            if (ref_cov) {
                ++strong;
                const FragRec& r = rig.rec.recs[ri];
                TASK_CHECK(fabs(r.fx - (float)(ix + 0.5)) < 1e-3f);
                TASK_CHECK(fabs(r.fy - (float)(iy + 0.5)) < 1e-3f);
                if (check_tcode)
                    TASK_CHECK(fabs(r.in[0] - (float)tref) <= 1e-6f);
            }
        }
    }
    TASK_CHECK(rig.rec.fs_calls == (int)rig.rec.recs.size());
    TASK_CHECK((long)rig.rec.recs.size() >= strong);
    printf("    map niv=%d strong=%ld band=%ld records=%zu vs=%d\n",
           niv, strong, band, rig.rec.recs.size(), rig.rec.vs_calls);
    return 0;
}

/* Standard scene vertex tables: columns are
 * [clip x,y,z,w, tCode(slot0), slot1, slot2, slot3].
 * tCode values 0/0.5/1 make smooth slot0 equal the selected parameter t. */

static const float ARC64[3][8] = {
    { -0.75f, -0.20f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f },
    {  0.00f,  0.70f, 0.0f, 1.0f, 0.5f, 0.0f, 0.0f, 0.0f },
    {  0.75f, -0.20f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f },
};

static const float DIFF_W[3][8] = {
    { -0.80f, -0.20f,  0.10f, 1.0f, 0.0f, 1.0f, 10.0f, 0.25f },
    {  0.00f,  0.90f, -0.30f, 2.0f, 0.5f, 2.0f, 20.0f, 0.75f },
    {  0.80f, -0.20f,  0.20f, 1.5f, 1.0f, 3.0f, 30.0f, 0.50f },
};

static const float ENDPOINTS_OUT[3][8] = {
    { -1.60f, 0.00f, 0.0f, 1.0f, 0.0f, 0.0f, 77.0f, 0.0f },
    {  0.00f, 0.30f, 0.0f, 1.0f, 0.5f, 0.0f, 78.0f, 0.0f },
    {  1.60f, 0.00f, 0.0f, 1.0f, 1.0f, 0.0f, 79.0f, 0.0f },
};

static const float TWO_SEG[3][8] = {
    { -0.50f, 0.20f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f },
    {  0.00f, 2.50f, 0.0f, 1.0f, 0.5f, 0.0f, 0.0f, 0.0f },
    {  0.50f, 0.20f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f },
};

static const float TANGENT_IN[3][8] = {
    { -0.50f, 0.20f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f },
    {  0.00f, 1.80f, 0.0f, 1.0f, 0.5f, 0.0f, 0.0f, 0.0f },
    {  0.50f, 0.20f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f },
};

static const float TANGENT_ISO[3][8] = {
    { 0.0f, -2.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f },
    { 0.0f,  0.0f, 0.0f, 1.0f, 0.5f, 0.0f, 0.0f, 0.0f },
    { 0.0f, -2.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f },
};

static const float FOLD[3][8] = {
    { -0.80f, -0.50f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f },
    {  1.20f,  0.00f, 0.0f, 1.0f, 0.5f, 0.0f, 0.0f, 0.0f },
    { -0.60f,  0.80f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f },
};

static const float CONSTANT[3][8] = {
    { 0.20f, 0.10f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f },
    { 0.20f, 0.10f, 0.0f, 1.0f, 0.5f, 0.0f, 0.0f, 0.0f },
    { 0.20f, 0.10f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f },
};

static const float LINE[3][8] = {
    { -0.70f, -0.40f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f },
    {  0.00f,  0.10f, 0.0f, 1.0f, 0.5f, 0.0f, 0.0f, 0.0f },
    {  0.70f,  0.60f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f },
};

static const GLenum INTERP_T1[1] = { PGL_SMOOTH };
static const GLenum INTERP_4[4] = { PGL_SMOOTH, PGL_NOPERSPECTIVE, PGL_FLAT, PGL_SMOOTH };
static const GLenum INTERP_FLAT3[3] = { PGL_SMOOTH, PGL_SMOOTH, PGL_FLAT };

/* ------------------------------------------------------------------ */
/* geometry group                                                      */
/* ------------------------------------------------------------------ */

static int case_geo_arc(void)
{
    Rig rig(64, 64);
    TASK_CHECK(rig.alive);
    rig.clear(0, 0, 0, 1);
    rig.flex_program(1, INTERP_T1);
    rig.upload(&ARC64[0][0], 24, 8);
    glLineWidth(2.0f);
    glDrawArrays(GL_QUADRATIC_CURVES_PGL, 0, 3);
    TASK_CHECK(glGetError() == GL_NO_ERROR);
    TASK_CHECK(rig.rec.vs_calls == 3);
    TASK_CHECK(compare_map(rig, ARC64, 2.0, true) == 0);
    TASK_CHECK(rig.rec.recs.size() > 40);
    return 0;
}

static int case_geo_different_w(void)
{
    Rig rig(64, 64);
    TASK_CHECK(rig.alive);
    rig.clear(0, 0, 0, 1);
    rig.flex_program(4, INTERP_4);
    rig.upload(&DIFF_W[0][0], 24, 8);
    glLineWidth(2.0f);
    glDrawArrays(GL_QUADRATIC_CURVES_PGL, 0, 3);
    TASK_CHECK(glGetError() == GL_NO_ERROR);

    qref::V4 C[3]; double M[16];
    controls_from_verts(DIFF_W, C);
    matrix_from_ctx(rig, M);
    TASK_CHECK(rig.rec.recs.size() > 20);
    for (size_t i = 0; i < rig.rec.recs.size(); ++i) {
        const FragRec& r = rig.rec.recs[i];
        qref::Iv iv[8]; int niv = qref::clip_intervals(C, iv);
        double tref = 0.0;
        qref::best_t(C, M, iv, niv, r.ix + 0.5, r.iy + 0.5, tref);
        double B[3]; qref::weights(tref, B);
        double cw = B[0]*C[0].w + B[1]*C[1].w + B[2]*C[2].w;
        double zndc = (B[0]*C[0].z + B[1]*C[1].z + B[2]*C[2].z) / cw;
        double zmap = 0.5*(zndc + 1.0); /* default depth range 0..1 */
        TASK_CHECK(fabs(r.fw - (float)(1.0/cw)) <= 2e-5f*(float)(1.0/cw) + 1e-6f);
        TASK_CHECK(fabs(r.fz - (float)zmap) <= 2e-5f);
        TASK_CHECK(fabs(r.in[0] - (float)tref) <= 1e-6f);
        TASK_CHECK(fabs(r.fx - (float)(r.ix + 0.5)) < 1e-3f);
        TASK_CHECK(fabs(r.fy - (float)(r.iy + 0.5)) < 1e-3f);
    }
    return 0;
}

static int case_geo_endpoints_outside(void)
{
    Rig rig(64, 64);
    TASK_CHECK(rig.alive);
    rig.clear(0, 0, 0, 1);
    rig.flex_program(1, INTERP_T1);
    rig.upload(&ENDPOINTS_OUT[0][0], 24, 8);
    glLineWidth(2.0f);
    glDrawArrays(GL_QUADRATIC_CURVES_PGL, 0, 3);
    int niv = -1;
    TASK_CHECK(compare_map(rig, ENDPOINTS_OUT, 2.0, true, &niv) == 0);
    /* Analytic config: x(t) is linear from -1.6 to 1.6, so the visible
     * middle interval is [0.1875, 0.8125] in the x frustum planes. */
    TASK_CHECK(niv == 1);
    qref::V4 C[3]; double M[16]; qref::Iv iv[8];
    controls_from_verts(ENDPOINTS_OUT, C); matrix_from_ctx(rig, M);
    TASK_CHECK(qref::clip_intervals(C, iv) == 1);
    TASK_CHECK(fabs(iv[0].a - 0.1875) < 1e-4);
    TASK_CHECK(fabs(iv[0].b - 0.8125) < 1e-4);
    TASK_CHECK(rig.rec.recs.size() > 20);
    return 0;
}

static int case_geo_two_segments(void)
{
    Rig rig(64, 64);
    TASK_CHECK(rig.alive);
    rig.clear(0, 0, 0, 1);
    rig.flex_program(1, INTERP_T1);
    rig.upload(&TWO_SEG[0][0], 24, 8);
    glLineWidth(2.0f);
    glDrawArrays(GL_QUADRATIC_CURVES_PGL, 0, 3);
    int niv = -1;
    TASK_CHECK(compare_map(rig, TWO_SEG, 2.0, true, &niv) == 0);
    TASK_CHECK(niv == 2);
    qref::V4 C[3]; double M[16]; qref::Iv iv[8];
    controls_from_verts(TWO_SEG, C); matrix_from_ctx(rig, M);
    int n2 = qref::clip_intervals(C, iv);
    TASK_CHECK(n2 == 2);
    /* The y hump (control y=2.5) crosses y=1 twice around t=0.24/0.76,
     * leaving the two end segments visible. */
    TASK_CHECK(iv[0].a < 0.05 && iv[0].b > 0.20 && iv[0].b < 0.30);
    TASK_CHECK(iv[1].a > 0.70 && iv[1].a < 0.80 && iv[1].b > 0.95);
    TASK_CHECK(rig.rec.recs.size() > 20);
    return 0;
}

static int case_geo_tangent_inside(void)
{
    Rig rig(64, 64);
    TASK_CHECK(rig.alive);
    rig.clear(0, 0, 0, 1);
    rig.flex_program(1, INTERP_T1);
    rig.upload(&TANGENT_IN[0][0], 24, 8);
    glLineWidth(2.0f);
    glDrawArrays(GL_QUADRATIC_CURVES_PGL, 0, 3);
    int niv = -1;
    TASK_CHECK(compare_map(rig, TANGENT_IN, 2.0, true, &niv) == 0);
    /* Double root at t=0.5 is an interior tangency to y=1 but the curve
     * stays inside; the two kept cells merge into one interval. */
    TASK_CHECK(niv == 1);
    TASK_CHECK(rig.rec.recs.size() > 40);
    return 0;
}

static int case_geo_tangent_isolated(void)
{
    Rig rig(64, 64);
    TASK_CHECK(rig.alive);
    rig.clear(0, 0, 0, 1);
    rig.flex_program(1, INTERP_T1);
    rig.upload(&TANGENT_ISO[0][0], 24, 8);
    glLineWidth(2.0f);
    glDrawArrays(GL_QUADRATIC_CURVES_PGL, 0, 3);
    TASK_CHECK(glGetError() == GL_NO_ERROR);
    TASK_CHECK(rig.rec.fs_calls == 0);
    TASK_CHECK(rig.rec.recs.empty());
    const pix_t black = RGBA_TO_PIXEL(0, 0, 0, PGL_AMAX);
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x)
            TASK_CHECK(rig.at(x, y) == black);
    return 0;
}

static int case_geo_foldback(void)
{
    Rig rig(64, 64);
    TASK_CHECK(rig.alive);
    rig.clear(0, 0, 0, 1);
    rig.flex_program(1, INTERP_T1);
    rig.upload(&FOLD[0][0], 24, 8);
    glLineWidth(3.0f);
    glDrawArrays(GL_QUADRATIC_CURVES_PGL, 0, 3);
    TASK_CHECK(compare_map(rig, FOLD, 3.0, true) == 0);
    /* Every pixel gets exactly one callback even though two branches of the
     * fold can meet in the same pixel neighborhood. */
    TASK_CHECK(rig.rec.fs_calls == (int)rig.rec.recs.size());
    TASK_CHECK(rig.rec.recs.size() > 30);
    return 0;
}

static int case_geo_constant_point(void)
{
    Rig rig(64, 64);
    TASK_CHECK(rig.alive);
    rig.clear(0, 0, 0, 1);
    rig.flex_program(1, INTERP_T1);
    rig.upload(&CONSTANT[0][0], 24, 8);
    glLineWidth(3.0f);
    glDrawArrays(GL_QUADRATIC_CURVES_PGL, 0, 3);
    TASK_CHECK(compare_map(rig, CONSTANT, 3.0, true) == 0);
    /* Degenerate constant curve: all distances tie, the smallest t (0) wins,
     * so the t code (which equals t) must read ~0 on every fragment. */
    TASK_CHECK(!rig.rec.recs.empty());
    for (size_t i = 0; i < rig.rec.recs.size(); ++i)
        TASK_CHECK(rig.rec.recs[i].in[0] < 1e-4f);
    /* Width 3 -> half 1.5 disk around (38.39, 35.19): a handful of pixels. */
    TASK_CHECK(rig.rec.recs.size() >= 5 && rig.rec.recs.size() <= 40);
    return 0;
}

static int check_width(float width)
{
    Rig rig(64, 64);
    TASK_CHECK(rig.alive);
    rig.clear(0, 0, 0, 1);
    rig.flex_program(1, INTERP_T1);
    rig.upload(&LINE[0][0], 24, 8);
    glLineWidth(width);
    glDrawArrays(GL_QUADRATIC_CURVES_PGL, 0, 3);
    TASK_CHECK(glGetError() == GL_NO_ERROR);
    TASK_CHECK(compare_map(rig, LINE, width, true) == 0);
    TASK_CHECK(rig.rec.recs.size() > 0);
    return 0;
}

static int case_geo_width_range(void)
{
    TASK_CHECK(check_width(0.5f) == 0);
    TASK_CHECK(check_width(1.0f) == 0);
    TASK_CHECK(check_width(2.0f) == 0);
    TASK_CHECK(check_width(4.0f) == 0);
    TASK_CHECK(check_width(8.0f) == 0);
    return 0;
}

/* ------------------------------------------------------------------ */
/* attributes group                                                    */
/* ------------------------------------------------------------------ */

static int case_attr_varyings(void)
{
    Rig rig(64, 64);
    TASK_CHECK(rig.alive);
    rig.clear(0, 0, 0, 1);
    rig.flex_program(4, INTERP_4);
    rig.upload(&DIFF_W[0][0], 24, 8);
    glLineWidth(2.0f);
    glDrawArrays(GL_QUADRATIC_CURVES_PGL, 0, 3);
    TASK_CHECK(glGetError() == GL_NO_ERROR);
    TASK_CHECK(rig.rec.vs_calls == 3);
    TASK_CHECK(rig.rec.recs.size() > 20);

    qref::V4 C[3]; double M[16];
    controls_from_verts(DIFF_W, C);
    matrix_from_ctx(rig, M);

    /* Default provoking convention is LAST for GL_TRIANGLES-style state. */
    TASK_CHECK(rig.ctx.provoking_vert == GL_LAST_VERTEX_CONVENTION);

    for (size_t i = 0; i < rig.rec.recs.size(); ++i) {
        const FragRec& r = rig.rec.recs[i];
        qref::Iv iv[8]; int niv = qref::clip_intervals(C, iv);
        double tref = 0.0;
        qref::best_t(C, M, iv, niv, r.ix + 0.5, r.iy + 0.5, tref);
        double B[3]; qref::weights(tref, B);
        double cw = B[0]*C[0].w + B[1]*C[1].w + B[2]*C[2].w;
        /* slot0 smooth t code */
        TASK_CHECK(fabs(r.in[0] - (float)tref) <= 1e-6f);
        /* slot1 noperspective: sum Bi wi fi / Cw, f = 1,2,3 */
        double e1 = (B[0]*C[0].w*1.0 + B[1]*C[1].w*2.0 + B[2]*C[2].w*3.0)/cw;
        TASK_CHECK(fabs(r.in[1] - (float)e1) <= 3e-5f);
        /* slot2 flat, last provoking vertex -> f2 = 30 exactly */
        TASK_CHECK(r.in[2] == 30.0f);
        /* slot3 smooth plain Bernstein, f = .25,.75,.5 */
        double e3 = B[0]*0.25 + B[1]*0.75 + B[2]*0.50;
        TASK_CHECK(fabs(r.in[3] - (float)e3) <= 2e-6f);
    }

    /* Switch to FIRST provoking: flat slot must come from the first triple
     * vertex (f2 = 10) even though the curve geometry is unchanged. */
    glProvokingVertex(GL_FIRST_VERTEX_CONVENTION);
    TASK_CHECK(glGetError() == GL_NO_ERROR);
    rig.rec.recs.clear();
    rig.rec.fs_calls = 0;
    glDrawArrays(GL_QUADRATIC_CURVES_PGL, 0, 3);
    TASK_CHECK(rig.rec.recs.size() > 20);
    for (size_t i = 0; i < rig.rec.recs.size(); ++i)
        TASK_CHECK(rig.rec.recs[i].in[2] == 10.0f);

    glProvokingVertex(GL_LAST_VERTEX_CONVENTION);
    return 0;
}

static int case_attr_clipped_provoking(void)
{
    /* First provoking source is the outside frustum control C0 (x=-1.6);
     * the visible middle interval does not include t=0, but FLAT must still
     * take the original triple's first vertex value 77. */
    {
        Rig rig(64, 64);
        TASK_CHECK(rig.alive);
        rig.clear(0, 0, 0, 1);
        rig.flex_program(3, INTERP_FLAT3);
        glProvokingVertex(GL_FIRST_VERTEX_CONVENTION);
        rig.upload(&ENDPOINTS_OUT[0][0], 24, 8);
        glLineWidth(2.0f);
        glDrawArrays(GL_QUADRATIC_CURVES_PGL, 0, 3);
        TASK_CHECK(glGetError() == GL_NO_ERROR);
        TASK_CHECK(compare_map(rig, ENDPOINTS_OUT, 2.0, true) == 0);
        TASK_CHECK(!rig.rec.recs.empty());
        for (size_t i = 0; i < rig.rec.recs.size(); ++i)
            TASK_CHECK(rig.rec.recs[i].in[2] == 77.0f);
        glProvokingVertex(GL_LAST_VERTEX_CONVENTION);
    }
    /* Last provoking source is the outside control C2 (x=+1.6), value 79. */
    {
        Rig rig(64, 64);
        TASK_CHECK(rig.alive);
        rig.clear(0, 0, 0, 1);
        rig.flex_program(3, INTERP_FLAT3);
        glProvokingVertex(GL_LAST_VERTEX_CONVENTION);
        rig.upload(&ENDPOINTS_OUT[0][0], 24, 8);
        glLineWidth(2.0f);
        glDrawArrays(GL_QUADRATIC_CURVES_PGL, 0, 3);
        TASK_CHECK(glGetError() == GL_NO_ERROR);
        TASK_CHECK(compare_map(rig, ENDPOINTS_OUT, 2.0, true) == 0);
        TASK_CHECK(!rig.rec.recs.empty());
        for (size_t i = 0; i < rig.rec.recs.size(); ++i)
            TASK_CHECK(rig.rec.recs[i].in[2] == 79.0f);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* submission group                                                    */
/* ------------------------------------------------------------------ */

static int case_sub_indexed(void)
{
    Rig rig(96, 96);
    TASK_CHECK(rig.alive);
    rig.clear(0, 0, 0, 1);
    rig.flex_program(1, INTERP_T1);

    /* Six pool vertices: indices 0..2 = left arc A, 3..5 = right arc B. */
    static const float pool[6][8] = {
        { -0.85f, -0.30f, 0, 1, 0.0f, 0, 0, 0 },
        { -0.15f,  0.55f, 0, 1, 0.5f, 0, 0, 0 },
        { -0.45f, -0.35f, 0, 1, 1.0f, 0, 0, 0 },
        {  0.45f, -0.35f, 0, 1, 0.0f, 0, 0, 0 },
        {  0.15f,  0.55f, 0, 1, 0.5f, 0, 0, 0 },
        {  0.85f, -0.30f, 0, 1, 1.0f, 0, 0, 0 },
    };
    static const GLuint idx[6] = { 0, 1, 2, 3, 4, 5 };

    GLuint vbo; glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(pool), pool, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 8*sizeof(float), (void*)0);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 8*sizeof(float), (void*)(4*sizeof(float)));
    glEnableVertexAttribArray(1);

    GLuint ibo; glGenBuffers(1, &ibo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(idx), idx, GL_STATIC_DRAW);

    glLineWidth(2.0f);
    glDrawElements(GL_QUADRATIC_CURVES_PGL, 6, GL_UNSIGNED_INT, (const void*)0);
    TASK_CHECK(glGetError() == GL_NO_ERROR);
    /* Six indexed vertices -> exactly six vertex callback invocations. */
    TASK_CHECK(rig.rec.vs_calls == 6);

    qref::V4 CA[3] = {
        { pool[0][0],pool[0][1],pool[0][2],pool[0][3] },
        { pool[1][0],pool[1][1],pool[1][2],pool[1][3] },
        { pool[2][0],pool[2][1],pool[2][2],pool[2][3] },
    };
    qref::V4 CB[3] = {
        { pool[3][0],pool[3][1],pool[3][2],pool[3][3] },
        { pool[4][0],pool[4][1],pool[4][2],pool[4][3] },
        { pool[5][0],pool[5][1],pool[5][2],pool[5][3] },
    };
    double M[16]; matrix_from_ctx(rig, M);
    long expect = 0;
    const qref::V4* curves[2] = { CA, CB };
    for (int c = 0; c < 2; ++c) {
        qref::Iv iv[8]; int niv = qref::clip_intervals(curves[c], iv);
        for (int iy = 0; iy < rig.H; ++iy)
            for (int ix = 0; ix < rig.W; ++ix) {
                double t; double d2 = qref::best_t(curves[c], M, iv, niv, ix+0.5, iy+0.5, t);
                if (d2 <= 1.0) ++expect; /* width 2 -> half 1 */
            }
    }
    TASK_CHECK((long)rig.rec.fs_calls == expect);
    TASK_CHECK(rig.rec.fs_calls > 40);
    return 0;
}

static int case_sub_multidraw_arrays(void)
{
    Rig rig(96, 96);
    TASK_CHECK(rig.alive);
    rig.clear(0, 0, 0, 1);
    rig.flex_program(1, INTERP_T1);

    static const float pool[9][8] = {
        /* draw 0: one curve (vertices 0..2), left */
        { -0.85f, 0.55f, 0, 1, 0,0,0,0 },
        { -0.30f, 0.90f, 0, 1, .5f,0,0,0 },
        { -0.55f, 0.20f, 0, 1, 1,0,0,0 },
        /* draw 1: two curves (vertices 3..8), middle and right */
        { -0.20f,-0.55f, 0, 1, 0,0,0,0 },
        {  0.20f,-0.90f, 0, 1, .5f,0,0,0 },
        {  0.05f,-0.20f, 0, 1, 1,0,0,0 },
        {  0.35f, 0.55f, 0, 1, 0,0,0,0 },
        {  0.85f, 0.90f, 0, 1, .5f,0,0,0 },
        {  0.70f, 0.20f, 0, 1, 1,0,0,0 },
    };
    rig.upload(&pool[0][0], 9*8, 8);
    const GLint first[2] = { 0, 3 };
    const GLsizei count[2] = { 3, 6 };
    glLineWidth(2.0f);
    glMultiDrawArrays(GL_QUADRATIC_CURVES_PGL, first, count, 2);
    TASK_CHECK(glGetError() == GL_NO_ERROR);
    TASK_CHECK(rig.rec.vs_calls == 9);
    TASK_CHECK(rig.rec.fs_calls > 60);
    /* Three independent curves were submitted in order; each produced
     * records and the total is the sum of the three reference covers. */
    double M[16]; matrix_from_ctx(rig, M);
    long expect = 0;
    for (int c = 0; c < 3; ++c) {
        const float (*v)[8] = &pool[c*3];
        qref::V4 C[3];
        for (int i = 0; i < 3; ++i)
            C[i] = { (double)v[i][0],(double)v[i][1],(double)v[i][2],(double)v[i][3] };
        qref::Iv iv[8]; int niv = qref::clip_intervals(C, iv);
        for (int iy = 0; iy < rig.H; ++iy)
            for (int ix = 0; ix < rig.W; ++ix) {
                double t; double d2 = qref::best_t(C, M, iv, niv, ix+0.5, iy+0.5, t);
                if (d2 <= 1.0) ++expect;
            }
    }
    TASK_CHECK((long)rig.rec.fs_calls == expect);
    return 0;
}

static int case_sub_multidraw_elements(void)
{
    Rig rig(64, 64);
    TASK_CHECK(rig.alive);
    rig.clear(0, 0, 0, 1);
    rig.flex_program(1, INTERP_T1);
    /* Client vertex array (no ARRAY_BUFFER needed for attribs when a pointer
     * is supplied via glVertexAttribPointer); two element draws. */
    static const float verts[6][8] = {
        { -0.7f, 0.0f, 0, 1, 0, 0,0,0 },
        {  0.0f, 0.6f, 0, 1, .5f,0,0,0 },
        {  0.7f, 0.0f, 0, 1, 1, 0,0,0 },
        { -0.7f,-0.6f, 0, 1, 0, 0,0,0 },
        {  0.0f, 0.0f, 0, 1, .5f,0,0,0 },
        {  0.7f,-0.6f, 0, 1, 1, 0,0,0 },
    };
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 8*sizeof(float), (void*)verts);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 8*sizeof(float), (void*)(verts + 4));
    glEnableVertexAttribArray(1);

    static const GLuint idxA[3] = { 0, 1, 2 };
    static const GLuint idxB[3] = { 3, 4, 5 };
    const GLsizei counts[2] = { 3, 3 };
    const GLvoid* indices[2] = { idxA, idxB };
    glLineWidth(2.0f);
    glMultiDrawElements(GL_QUADRATIC_CURVES_PGL, counts, GL_UNSIGNED_INT, indices, 2);
    TASK_CHECK(glGetError() == GL_NO_ERROR);
    TASK_CHECK(rig.rec.vs_calls == 6);
    TASK_CHECK(rig.rec.fs_calls > 20);
    return 0;
}

static int case_sub_instanced(void)
{
    Rig rig(96, 96);
    TASK_CHECK(rig.alive);
    rig.clear(0, 0, 0, 1);
    /* Four outputs: t code, two unused varyings, encoded gl_InstanceID. */
    GLenum inst_interp[4] = { PGL_SMOOTH, PGL_SMOOTH, PGL_SMOOTH, PGL_SMOOTH };
    rig.make_program(rig.rec, q_inst_vs, q_fs, 4, inst_interp, GL_FALSE);

    static const float base[3][8] = {
        { -0.50f, -0.20f, 0, 1, 0.0f,0,0,0 },
        {  0.00f,  0.50f, 0, 1, 0.5f,0,0,0 },
        {  0.50f, -0.20f, 0, 1, 1.0f,0,0,0 },
    };
    rig.upload(&base[0][0], 24, 8);

    static const float offsets[6] = { -0.75f, -0.25f, 0.25f, 0.75f, -0.9f, 0.9f };
    GLuint ibuf; glGenBuffers(1, &ibuf);
    glBindBuffer(GL_ARRAY_BUFFER, ibuf);
    glBufferData(GL_ARRAY_BUFFER, sizeof(offsets), offsets, GL_STATIC_DRAW);
    glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, 0, (void*)0);
    glEnableVertexAttribArray(2);
    glVertexAttribDivisor(2, 1);

    glLineWidth(2.0f);
    glDrawArraysInstanced(GL_QUADRATIC_CURVES_PGL, 0, 3, 4);
    TASK_CHECK(glGetError() == GL_NO_ERROR);
    TASK_CHECK(rig.rec.vs_calls == 12); /* 3 vertices * 4 instances */
    TASK_CHECK(rig.rec.fs_calls > 80);

    /* Group records by the encoded gl_InstanceID (0..3) and check each
     * instance's t code against the shifted double reference. */
    double M[16]; matrix_from_ctx(rig, M);
    long per_inst[4] = { 0, 0, 0, 0 };
    for (size_t i = 0; i < rig.rec.recs.size(); ++i) {
        const FragRec& r = rig.rec.recs[i];
        int id = (int)r.in[3];
        TASK_CHECK(id >= 0 && id < 4);
        ++per_inst[id];
        qref::V4 C[3];
        for (int j = 0; j < 3; ++j) {
            C[j] = { (double)base[j][0] + (double)offsets[id]*(double)base[j][3],
                     (double)base[j][1], (double)base[j][2], (double)base[j][3] };
        }
        qref::Iv iv[8]; int niv = qref::clip_intervals(C, iv);
        double tref = 0.0;
        qref::best_t(C, M, iv, niv, r.ix + 0.5, r.iy + 0.5, tref);
        TASK_CHECK(fabs(r.in[0] - (float)tref) <= 1e-6f);
    }
    for (int i = 0; i < 4; ++i)
        TASK_CHECK(per_inst[i] > 5);

    /* Base instance: divisor fetch index = instance_id + base_instance. */
    rig.rec.recs.clear(); rig.rec.fs_calls = 0; rig.rec.vs_calls = 0;
    glDrawArraysInstancedBaseInstance(GL_QUADRATIC_CURVES_PGL, 0, 3, 2, 2);
    TASK_CHECK(glGetError() == GL_NO_ERROR);
    TASK_CHECK(rig.rec.vs_calls == 6);
    TASK_CHECK(rig.rec.recs.size() > 10);
    for (size_t i = 0; i < rig.rec.recs.size(); ++i) {
        const FragRec& r = rig.rec.recs[i];
        int local_id = (int)r.in[3];
        int off_idx = local_id + 2; /* baseinstance = 2 */
        TASK_CHECK(off_idx >= 2 && off_idx < 6);
        qref::V4 C[3];
        for (int j = 0; j < 3; ++j) {
            C[j] = { (double)base[j][0] + (double)offsets[off_idx]*(double)base[j][3],
                     (double)base[j][1], (double)base[j][2], (double)base[j][3] };
        }
        qref::Iv iv[8]; int niv = qref::clip_intervals(C, iv);
        double tref = 0.0;
        qref::best_t(C, M, iv, niv, r.ix + 0.5, r.iy + 0.5, tref);
        TASK_CHECK(fabs(r.in[0] - (float)tref) <= 1e-6f);
    }
    glVertexAttribDivisor(2, 0);
    glDisableVertexAttribArray(2);
    return 0;
}

static int case_sub_scissor(void)
{
    Rig rig(96, 96);
    TASK_CHECK(rig.alive);
    rig.clear(0, 0, 0, 1);
    glEnable(GL_SCISSOR_TEST);
    glScissor(20, 24, 40, 32); /* pixel index box [20,60) x [24,56) */
    rig.flex_program(1, INTERP_T1);
    rig.upload(&FOLD[0][0], 24, 8);
    glLineWidth(3.0f);
    glDrawArrays(GL_QUADRATIC_CURVES_PGL, 0, 3);
    TASK_CHECK(glGetError() == GL_NO_ERROR);
    TASK_CHECK(!rig.rec.recs.empty());
    for (size_t i = 0; i < rig.rec.recs.size(); ++i) {
        const FragRec& r = rig.rec.recs[i];
        TASK_CHECK(r.ix >= 20 && r.ix < 60);
        TASK_CHECK(r.iy >= 24 && r.iy < 56);
    }
    const pix_t black = RGBA_TO_PIXEL(0, 0, 0, PGL_AMAX);
    /* Outside the scissor box the framebuffer is untouched clear color. */
    TASK_CHECK(rig.at(5, 5) == black);
    TASK_CHECK(rig.at(90, 90) == black);
    TASK_CHECK(rig.at(19, 40) == black);
    TASK_CHECK(rig.at(40, 23) == black);
    /* Inside the scissor box the reference count (coverage AND scissor) matches. */
    qref::V4 C[3]; double M[16];
    controls_from_verts(FOLD, C); matrix_from_ctx(rig, M);
    qref::Iv iv[8]; int niv = qref::clip_intervals(C, iv);
    long expect = 0;
    for (int iy = 24; iy < 56; ++iy)
        for (int ix = 20; ix < 60; ++ix) {
            double t; double d2 = qref::best_t(C, M, iv, niv, ix+0.5, iy+0.5, t);
            if (d2 <= 2.25) ++expect; /* width 3 -> R=1.5 */
        }
    TASK_CHECK((long)rig.rec.fs_calls == expect);
    glDisable(GL_SCISSOR_TEST);
    return 0;
}

static int case_sub_blend(void)
{
    /* Part A: one self-overlapping fold curve with alpha blending.  The
     * single-callback-per-pixel guarantee means each covered pixel is blended
     * exactly once (no darkening/accumulation from duplicated segments). */
    {
        Rig rig(64, 64);
        TASK_CHECK(rig.alive);
        rig.clear(0, 0, 0, 1);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        rig.rec.color[0] = 1.0f; rig.rec.color[1] = 0.0f;
        rig.rec.color[2] = 0.0f; rig.rec.color[3] = 0.5f;
        rig.flex_program(1, INTERP_T1);
        rig.upload(&FOLD[0][0], 24, 8);
        glLineWidth(3.0f);
        glDrawArrays(GL_QUADRATIC_CURVES_PGL, 0, 3);
        TASK_CHECK(glGetError() == GL_NO_ERROR);
        std::vector<int> seen((size_t)64*64, 0);
        for (size_t i = 0; i < rig.rec.recs.size(); ++i) {
            const FragRec& r = rig.rec.recs[i];
            int k = r.iy*64 + r.ix;
            TASK_CHECK(seen[k] == 0);
            seen[k] = 1;
            int rr = rig.red_byte(r.ix, r.iy);
            TASK_CHECK(rig.green_byte(r.ix, r.iy) == 0);
            TASK_CHECK(rig.blue_byte(r.ix, r.iy) == 0);
            /* single 50% blend over black -> ~127, never a second blend (~191) */
            TASK_CHECK(rr >= 118 && rr <= 136);
            TASK_CHECK(rr < 170);
        }
        TASK_CHECK(rig.rec.fs_calls == (int)rig.rec.recs.size());
        glDisable(GL_BLEND);
    }
    /* Part B: two distinct curves submitted in order, both blending; the
     * final bytes must match an independent sequential blend model and each
     * curve keeps its own callback count. */
    {
        Rig rig(64, 64);
        TASK_CHECK(rig.alive);
        rig.clear(0, 0, 0, 1);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        GLenum interp[1] = { PGL_SMOOTH };
        Recorder ra, rb;
        ra.color[0]=1; ra.color[1]=0; ra.color[2]=0; ra.color[3]=0.6f;
        rb.color[0]=0; rb.color[1]=0; rb.color[2]=1; rb.color[3]=0.6f;
        rig.make_program(ra, q_vs, q_fs, 1, interp, GL_FALSE);
        rig.upload(&ARC64[0][0], 24, 8);
        glLineWidth(2.0f);
        glDrawArrays(GL_QUADRATIC_CURVES_PGL, 0, 3);
        rig.make_program(rb, q_vs, q_fs, 1, interp, GL_FALSE);
        /* same geometry, second submission (a distinct original curve) */
        glDrawArrays(GL_QUADRATIC_CURVES_PGL, 0, 3);
        TASK_CHECK(glGetError() == GL_NO_ERROR);
        TASK_CHECK(ra.fs_calls > 30 && rb.fs_calls == ra.fs_calls);
        /* Independent double sequential blend with PGL's truncating U8 path. */
        for (int iy = 0; iy < 64; ++iy)
            for (int ix = 0; ix < 64; ++ix) {
                const FragRec* pa = nullptr; const FragRec* pb = nullptr;
                for (size_t i = 0; i < ra.recs.size(); ++i)
                    if (ra.recs[i].ix == ix && ra.recs[i].iy == iy) pa = &ra.recs[i];
                for (size_t i = 0; i < rb.recs.size(); ++i)
                    if (rb.recs[i].ix == ix && rb.recs[i].iy == iy) pb = &rb.recs[i];
                if (!pa || !pb) continue;
                /* Sequential blend model matching PGL's
                 * GL_SRC_ALPHA / GL_ONE_MINUS_SRC_ALPHA path: the destination
                 * factor is (1 - src alpha) for RGB and alpha alike, and the
                 * U8 write truncates (v*255).  A is red alpha .6 over the
                 * opaque black clear; B is blue alpha .6 over A's result. */
                const double sa = 0.6;
                int rA = (int)(sa * 1.0 * 255.0);
                double dr = rA / 255.0;
                double er = sa*0.0 + (1.0-sa)*dr;   /* B red source = 0 */
                double eb = sa*1.0 + (1.0-sa)*0.0;  /* B blue source = 1 */
                int rr = rig.red_byte(ix,iy), bb = rig.blue_byte(ix,iy);
                TASK_CHECK(fabs(rr - (int)(er*255.0)) <= 4);
                TASK_CHECK(fabs(bb - (int)(eb*255.0)) <= 4);
            }
        glDisable(GL_BLEND);
    }
    return 0;
}

static int case_sub_discard(void)
{
    const pix_t blue = RGBA_TO_PIXEL(0, 0, PGL_BMAX, PGL_AMAX);
    /* All fragments discarded: shader still invoked, framebuffer stays clear. */
    {
        Rig rig(64, 64);
        TASK_CHECK(rig.alive);
        rig.clear(0, 0, 1, 1);
        rig.rec.discard_mode = 1;
        rig.flex_program(1, INTERP_T1, GL_TRUE); /* shader may discard */
        rig.upload(&ARC64[0][0], 24, 8);
        glLineWidth(2.0f);
        glDrawArrays(GL_QUADRATIC_CURVES_PGL, 0, 3);
        TASK_CHECK(glGetError() == GL_NO_ERROR);
        TASK_CHECK(rig.rec.fs_calls > 30);
        TASK_CHECK(rig.rec.recs.size() == rig.rec.fs_calls);
        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 64; ++x)
                TASK_CHECK(rig.at(x,y) == blue);
    }
    /* Partial discard by t code: t > 0.5 half is discarded. */
    {
        Rig rig(64, 64);
        TASK_CHECK(rig.alive);
        rig.clear(0, 0, 1, 1);
        rig.rec.discard_mode = 2;
        rig.flex_program(1, INTERP_T1, GL_FALSE);
        rig.upload(&ARC64[0][0], 24, 8);
        glLineWidth(2.0f);
        glDrawArrays(GL_QUADRATIC_CURVES_PGL, 0, 3);
        TASK_CHECK(glGetError() == GL_NO_ERROR);
        int kept = 0, dropped = 0, band = 0;
        for (size_t i = 0; i < rig.rec.recs.size(); ++i) {
            const FragRec& r = rig.rec.recs[i];
            pix_t p = rig.at(r.ix, r.iy);
            if (r.in[0] > 0.5f + 1e-3f) {
                ++dropped;
                TASK_CHECK(p == blue);
            } else if (r.in[0] < 0.5f - 1e-3f) {
                ++kept;
                TASK_CHECK((p & PGL_RMASK) != 0);
                TASK_CHECK((p & PGL_BMASK) == 0);
            } else {
                ++band;
            }
        }
        TASK_CHECK(kept > 10);
        TASK_CHECK(dropped > 10);
        printf("    partial discard kept=%d dropped=%d band=%d\n", kept, dropped, band);
    }
    return 0;
}

static int case_sub_color_mask(void)
{
    Rig rig(32, 32);
    TASK_CHECK(rig.alive);
    rig.clear(0, 0, 0, 1);
    glColorMask(GL_TRUE, GL_FALSE, GL_FALSE, GL_TRUE);
    rig.flex_program(1, INTERP_T1);
    rig.upload(&ARC64[0][0], 24, 8);
    glLineWidth(2.0f);
    glDrawArrays(GL_QUADRATIC_CURVES_PGL, 0, 3);
    TASK_CHECK(glGetError() == GL_NO_ERROR);
    TASK_CHECK(!rig.rec.recs.empty());
    for (size_t i = 0; i < rig.rec.recs.size(); ++i) {
        const FragRec& r = rig.rec.recs[i];
        TASK_CHECK(rig.red_byte(r.ix, r.iy) > 100);
        TASK_CHECK(rig.green_byte(r.ix, r.iy) == 0);
        TASK_CHECK(rig.blue_byte(r.ix, r.iy) == 0);
    }
    TASK_CHECK(rig.at(0, 0) == RGBA_TO_PIXEL(0,0,0,PGL_AMAX));
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    return 0;
}

/* Draw the green depth occluder triangle (clip z=-0.4 -> depth 0.3).
 * Left-strip triangle with a vertical-ish inner edge so the ambiguity band
 * around its rasterized edge stays away from most of the arc. */
static void draw_green_occluder(Rig& rig)
{
    (void)rig;
    static const float tri[12] = {
        -1.0f, -1.0f, -0.4f, 1.0f,
        -0.3f, -1.0f, -0.4f, 1.0f,
        -1.0f,  1.0f, -0.4f, 1.0f,
    };
    GLuint vbo; glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(tri), tri, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 4*sizeof(float), (void*)0);
    glEnableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
    GLuint p = pglCreateProgram(pos_vs, green_fs, 0, nullptr, GL_FALSE);
    glUseProgram(p);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

static int case_sub_depth(void)
{
    /* Early depth test: curve depth 0.5 loses to occluder depth 0.3 where the
     * triangle covers the pixel; outside it passes against cleared depth 1. */
    {
        Rig rig(64, 64);
        TASK_CHECK(rig.alive);
        rig.clear(0, 0, 0, 1);
        glEnable(GL_DEPTH_TEST);
        draw_green_occluder(rig);

        GLenum interp[1] = { PGL_SMOOTH };
        rig.flex_program(1, interp, GL_FALSE);
        rig.upload(&ARC64[0][0], 24, 8);
        glLineWidth(2.0f);
        glDrawArrays(GL_QUADRATIC_CURVES_PGL, 0, 3);
        TASK_CHECK(glGetError() == GL_NO_ERROR);

        qref::V4 C[3]; double M[16]; qref::Iv iv[8];
        controls_from_verts(ARC64, C); matrix_from_ctx(rig, M);
        int niv = qref::clip_intervals(C, iv);
        long expect_visible = 0, ref_cov = 0;
        for (int iy = 0; iy < 64; ++iy)
            for (int ix = 0; ix < 64; ++ix) {
                double px = ix+0.5, py = iy+0.5, t;
                double d2 = qref::best_t(C, M, iv, niv, px, py, t);
                if (d2 > 1.0) continue;
                ++ref_cov;
                double nx = (px - M[12]) / M[0];
                double ny = (py - M[13]) / M[5];
                /* Left-strip occluder: (-1,-1), (-0.3,-1), (-1,1). */
                bool tri = (nx >= -1.0 - 1e-6) && (ny >= -1.0 - 1e-6) &&
                           (nx <= -0.65 - 0.35*ny + 1e-6);
                if (!tri) ++expect_visible;
            }
        TASK_CHECK(ref_cov > 40);
        /* Allow a handful of pixels where PGL's subpixel-snapped triangle
         * edge ownership differs from the analytic half-space model. */
        TASK_CHECK(rig.rec.fs_calls >= (int)expect_visible - 6);
        TASK_CHECK(rig.rec.fs_calls <= (int)expect_visible + 6);
        /* A well-inside occluder pixel stays green (curve rejected early). */
        TASK_CHECK(rig.green_byte(8, 25) > 200);
        TASK_CHECK(rig.red_byte(8, 25) < 80);
        /* Every surviving curve fragment wrote red over the background. */
        for (size_t i = 0; i < rig.rec.recs.size(); ++i) {
            const FragRec& r = rig.rec.recs[i];
            TASK_CHECK(rig.red_byte(r.ix, r.iy) > 100);
            TASK_CHECK(rig.green_byte(r.ix, r.iy) < 120);
        }
        glDisable(GL_DEPTH_TEST);
    }
    /* Shader-written gl_FragDepth (program flagged fragdepth/discard) takes
     * effect through the late depth path and beats the 0.3 occluder. */
    {
        Rig rig(64, 64);
        TASK_CHECK(rig.alive);
        rig.clear(0, 0, 0, 1);
        glEnable(GL_DEPTH_TEST);
        draw_green_occluder(rig);

        GLenum interp[1] = { PGL_SMOOTH };
        rig.rec.write_depth = 1;
        rig.rec.frag_depth = 0.05f;
        rig.flex_program(1, interp, GL_TRUE);
        rig.upload(&ARC64[0][0], 24, 8);
        glLineWidth(2.0f);
        glDrawArrays(GL_QUADRATIC_CURVES_PGL, 0, 3);
        TASK_CHECK(glGetError() == GL_NO_ERROR);

        qref::V4 C[3]; double M[16]; qref::Iv iv[8];
        controls_from_verts(ARC64, C); matrix_from_ctx(rig, M);
        int niv = qref::clip_intervals(C, iv);
        long ref_cov = 0;
        for (int iy = 0; iy < 64; ++iy)
            for (int ix = 0; ix < 64; ++ix) {
                double t; double d2 = qref::best_t(C, M, iv, niv, ix+0.5, iy+0.5, t);
                if (d2 <= 1.0) ++ref_cov;
            }
        /* No early rejection: the FS runs for every covered pixel. */
        TASK_CHECK((long)rig.rec.fs_calls == ref_cov);
        /* Over the occluder the closer shader depth wins and red is written. */
        TASK_CHECK(rig.red_byte(8, 25) > 100);
        glDisable(GL_DEPTH_TEST);
    }
    return 0;
}

static int case_sub_two_contexts(void)
{
    Rig a(64, 64), b(64, 64);
    TASK_CHECK(a.alive && b.alive);

    GLenum interp[1] = { PGL_SMOOTH };

    set_glContext(&a.ctx);
    a.rec.color[0]=1; a.rec.color[1]=0; a.rec.color[2]=0; a.rec.color[3]=1;
    a.flex_program(1, interp);
    a.upload(&ARC64[0][0], 24, 8);
    glLineWidth(2.0f);
    glDrawArrays(GL_QUADRATIC_CURVES_PGL, 0, 3);
    TASK_CHECK(glGetError() == GL_NO_ERROR);
    TASK_CHECK(a.rec.fs_calls > 30);

    set_glContext(&b.ctx);
    b.rec.color[0]=0; b.rec.color[1]=1; b.rec.color[2]=0; b.rec.color[3]=1;
    b.flex_program(1, interp);
    b.upload(&FOLD[0][0], 24, 8);
    glLineWidth(3.0f);
    glDrawArrays(GL_QUADRATIC_CURVES_PGL, 0, 3);
    TASK_CHECK(glGetError() == GL_NO_ERROR);
    TASK_CHECK(b.rec.fs_calls > 30);

    /* Context A holds only red, context B only green. */
    int a_red = 0, a_green = 0, b_red = 0, b_green = 0;
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x) {
            if (a.red_byte(x,y) > 100) ++a_red;
            if (a.green_byte(x,y) > 100) ++a_green;
            if (b.red_byte(x,y) > 100) ++b_red;
            if (b.green_byte(x,y) > 100) ++b_green;
        }
    TASK_CHECK(a_red > 30 && a_green == 0);
    TASK_CHECK(b_green > 30 && b_red == 0);

    /* Snapshot B, switch back to A and redraw; B's pixels must not change. */
    std::vector<pix_t> b_snap = b.fb;
    set_glContext(&a.ctx);
    a.rec.recs.clear(); a.rec.fs_calls = 0; a.rec.vs_calls = 0;
    a.clear(0,0,0,1);
    glDrawArrays(GL_QUADRATIC_CURVES_PGL, 0, 3);
    TASK_CHECK(a.rec.fs_calls > 30);
    TASK_CHECK(b.fb == b_snap);
    TASK_CHECK(a_red > 30);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Case registration                                                    */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    { "geometry", "arc_reference",            case_geo_arc },
    { "geometry", "different_w",             case_geo_different_w },
    { "geometry", "endpoints_outside",       case_geo_endpoints_outside },
    { "geometry", "two_segments",            case_geo_two_segments },
    { "geometry", "interior_tangent",       case_geo_tangent_inside },
    { "geometry", "isolated_tangent",        case_geo_tangent_isolated },
    { "geometry", "foldback",                case_geo_foldback },
    { "geometry", "constant_point",          case_geo_constant_point },
    { "geometry", "width_range_0p5_to_8",     case_geo_width_range },

    { "attributes", "varying_interpolation", case_attr_varyings },
    { "attributes", "clipped_provoking",    case_attr_clipped_provoking },

    { "submission", "indexed_elements",      case_sub_indexed },
    { "submission", "multidraw_arrays",     case_sub_multidraw_arrays },
    { "submission", "multidraw_elements",   case_sub_multidraw_elements },
    { "submission", "instanced",             case_sub_instanced },
    { "submission", "scissor",               case_sub_scissor },
    { "submission", "blend_and_order",       case_sub_blend },
    { "submission", "discard_background",    case_sub_discard },
    { "submission", "color_mask",           case_sub_color_mask },
    { "submission", "depth_and_fragdepth",  case_sub_depth },
    { "submission", "two_contexts",          case_sub_two_contexts },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
