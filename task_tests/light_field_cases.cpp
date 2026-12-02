/// @file light_field_cases.cpp
/// @brief Registration of the light-field acceptance cases.
///
/// Three groups are registered through task_support/check.h:
///   - projection : world-coordinate ray/projection checks against an
///                  independent double-precision ray-triangle oracle, tilted
///                  focal planes, textures, non-uniform mirror instances,
///                  degenerate apertures and argument validation;
///   - visibility : occlusion / parallax, cross eye-plane and near clipping,
///                  the empty scene, mean rounding and frame ownership, and
///                  two-sided ambient + directional diffuse shading;
///   - pruning    : the 32x32 aperture bucket with the mandated real counters
///                  and an independent coverage enumeration, byte-exact
///                  agreement with exhaustive single-aperture renders, and a
///                  tilted focal plane with homogeneous w = lambda crossing
///                  zero inside candidate blocks.
///
/// The file defines task_cases / task_case_count consumed by
/// task_support/driver.c and intentionally defines no main().

#include "task_support/check.h"

#include <scimesh/renderer.h>
#include <scimesh/light_field.h>
#include <scimesh/image.h>
#include <scimesh/math_utils.h>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <string>
#include <vector>

using namespace scimesh;

namespace {

constexpr double kPi = 3.14159265358979323846;

// ---------------------------------------------------------------------------
// Double-precision geometry used by the independent oracle
// ---------------------------------------------------------------------------

struct D3 {
    double x = 0.0, y = 0.0, z = 0.0;
};

D3 operator+(const D3 &a, const D3 &b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
D3 operator-(const D3 &a, const D3 &b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
D3 operator*(const D3 &a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot3(const D3 &a, const D3 &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
D3 cross3(const D3 &a, const D3 &b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
double clampd(double v, double lo, double hi) { return std::max(lo, std::min(hi, v)); }

/// Pixel-center focal point B from the spec formula, in double.
D3 oracle_focal_point(const LightFieldCamera &c, int x, int y) {
    const double su = (static_cast<double>(x) + 0.5) / c.W - 0.5;
    const double sv = 0.5 - (static_cast<double>(y) + 0.5) / c.H;
    return D3{
        c.O.x + su * c.fw * c.U.x + sv * c.fh * c.V.x,
        c.O.y + su * c.fw * c.U.y + sv * c.fh * c.V.y,
        c.O.z + su * c.fw * c.U.z + sv * c.fh * c.V.z};
}

/// Aperture cell center A = E + sR + tT with the equal-area cell centers.
D3 oracle_aperture_center(const LightFieldCamera &c, int i, int j) {
    const double ds = (static_cast<double>(c.s1) - c.s0) / c.Ns;
    const double dt = (static_cast<double>(c.t1) - c.t0) / c.Nt;
    const double s = c.s0 + (static_cast<double>(i) + 0.5) * ds;
    const double t = c.t0 + (static_cast<double>(j) + 0.5) * dt;
    return D3{c.E.x + s * c.R.x + t * c.T.x,
              c.E.y + s * c.R.y + t * c.T.y,
              c.E.z + s * c.R.z + t * c.T.z};
}

/// Möller-Trumbore against ray O + lambda * D (D = B - A, unnormalized, so
/// the returned parameter IS the light-field lambda).  Bary weights are
/// w0 = 1-u-v for p0, w1 = u for p1, w2 = v for p2.
bool ray_triangle(const D3 &o, const D3 &d, const D3 &p0, const D3 &p1,
                  const D3 &p2, double &lambda, double &u, double &v) {
    const D3 e1 = p1 - p0;
    const D3 e2 = p2 - p0;
    const D3 h = cross3(d, e2);
    const double det = dot3(e1, h);
    if (std::fabs(det) < 1e-14) return false;
    const double inv = 1.0 / det;
    const D3 s = o - p0;
    u = dot3(s, h) * inv;
    if (u < 0.0 || u > 1.0) return false;
    const D3 q = cross3(s, e1);
    v = dot3(d, q) * inv;
    if (v < 0.0 || u + v > 1.0) return false;
    lambda = dot3(e2, q) * inv;
    return lambda > 0.0;
}

// ---------------------------------------------------------------------------
// Reference world built from the same Scene (instance transforms included)
// ---------------------------------------------------------------------------

struct RTri {
    int order = 0;
    D3 p[3];
    double cr[3] = {1, 1, 1}, cg[3] = {1, 1, 1}, cb[3] = {1, 1, 1}, ca[3] = {1, 1, 1};
    double tu[3] = {0, 0, 0}, tv[3] = {0, 0, 0};
    const Image *tex = nullptr;
};

struct RWorld {
    std::vector<RTri> tris;
};

RWorld build_ref_world(const Scene &scene, const RenderOptions &o) {
    RWorld w;
    int order = 0;
    for (size_t ni = 0; ni < scene.meshes.size(); ++ni) {
        const Mesh &m = scene.meshes[ni];
        if (m.empty()) continue;
        const Mat4 model = scene.transform(ni);
        for (int ti = 0; ti < static_cast<int>(m.triangles.size()); ++ti) {
            const Triangle &tr = m.triangles[ti];
            RTri r;
            r.order = order++;
            r.tex = (m.has_uvs() && m.has_texture()) ? &m.texture : nullptr;
            const uint32_t vi[3] = {tr.v0, tr.v1, tr.v2};
            for (int k = 0; k < 3; ++k) {
                const Vec3 wp = transform_point(model, m.vertices[vi[k]]);
                r.p[k] = D3{wp.x, wp.y, wp.z};
                Color cc;
                if (m.has_face_colors()) cc = m.face_colors[ti];
                else if (m.has_colors()) cc = m.colors[vi[k]];
                else cc = o.default_color;
                r.cr[k] = cc.r;
                r.cg[k] = cc.g;
                r.cb[k] = cc.b;
                r.ca[k] = cc.a;
                if (m.has_uvs()) {
                    r.tu[k] = m.uvs[vi[k]].x;
                    r.tv[k] = m.uvs[vi[k]].y;
                }
            }
            w.tris.push_back(r);
        }
    }
    return w;
}

struct RTrace {
    bool hit = false;
    int idx = -1;
    double lam = 0.0, u = 0.0, v = 0.0;
    std::vector<double> all_lam;
};

RTrace trace_pixel(const LightFieldCamera &c, const RWorld &w, int view_index,
                   int x, int y) {
    const int j = view_index / c.Ns;
    const int i = view_index % c.Ns;
    const D3 A = oracle_aperture_center(c, i, j);
    const D3 B = oracle_focal_point(c, x, y);
    const D3 d = B - A;
    RTrace tr;
    for (const RTri &t : w.tris) {
        double lam, u, v;
        if (!ray_triangle(A, d, t.p[0], t.p[1], t.p[2], lam, u, v)) continue;
        if (lam < c.near_lambda || lam > c.far_lambda) continue;
        tr.all_lam.push_back(lam);
        // Strictly smaller only: an exact tie keeps the earlier (mesh order,
        // then triangle order) source triangle.
        if (!tr.hit || lam < tr.lam) {
            tr.hit = true;
            tr.idx = t.order;
            tr.lam = lam;
            tr.u = u;
            tr.v = v;
        }
    }
    return tr;
}

double tex_channel_double(const Image &tex, double u, double v, int ch) {
    u = clampd(u, 0.0, 1.0);
    v = clampd(v, 0.0, 1.0);
    const double fx = u * (tex.width - 1);
    const double fy = v * (tex.height - 1);
    const int x0 = static_cast<int>(std::floor(fx));
    const int y0 = static_cast<int>(std::floor(fy));
    const int x1 = std::min(x0 + 1, tex.width - 1);
    const int y1 = std::min(y0 + 1, tex.height - 1);
    const double sx = fx - x0;
    const double sy = fy - y0;
    auto byte = [&](int px, int py) -> double {
        return tex.pixels[(static_cast<size_t>(py) * tex.width + px) * 4 + ch] / 255.0;
    };
    const double c00 = byte(x0, y0), c10 = byte(x1, y0);
    const double c01 = byte(x0, y1), c11 = byte(x1, y1);
    return c00 * (1 - sx) * (1 - sy) + c10 * sx * (1 - sy) +
           c01 * (1 - sx) * sy + c11 * sx * sy;
}

/// Expected RGBA8 bytes for a traced hit under the ambient=1/white-light
/// convention used by the comparison scenes (albedo only; the engine's
/// shade_pixel_multi returns the base color at ambient 1).  Quantization is
/// the engine's truncation after *255.
void oracle_hit_bytes(const RWorld &w, const RTrace &tr, uint8_t out[4]) {
    const RTri &t = w.tris[tr.idx];
    const double w0 = 1.0 - tr.u - tr.v;
    const double w1 = tr.u;
    const double w2 = tr.v;
    double r = w0 * t.cr[0] + w1 * t.cr[1] + w2 * t.cr[2];
    double g = w0 * t.cg[0] + w1 * t.cg[1] + w2 * t.cg[2];
    double b = w0 * t.cb[0] + w1 * t.cb[1] + w2 * t.cb[2];
    double a = w0 * t.ca[0] + w1 * t.ca[1] + w2 * t.ca[2];
    if (t.tex) {
        const double u = w0 * t.tu[0] + w1 * t.tu[1] + w2 * t.tu[2];
        const double v = w0 * t.tv[0] + w1 * t.tv[1] + w2 * t.tv[2];
        r *= tex_channel_double(*t.tex, u, v, 0);
        g *= tex_channel_double(*t.tex, u, v, 1);
        b *= tex_channel_double(*t.tex, u, v, 2);
        a *= tex_channel_double(*t.tex, u, v, 3);
    }
    auto q = [](double x) -> uint8_t {
        return static_cast<uint8_t>(clampd(x, 0.0, 1.0) * 255.0);
    };
    out[0] = q(r);
    out[1] = q(g);
    out[2] = q(b);
    out[3] = q(a);
}

struct CompareReport {
    int checked = 0;
    int worst = 0;
    int bad = 0;
    int bad_view = -1;
    int bad_x = -1, bad_y = -1;
    int exp[4] = {0, 0, 0, 0};
    int got[4] = {0, 0, 0, 0};
};

/// Compare all safely-interior hit pixels of one view against the oracle.
/// Pixels within 7% barycentric margin of an edge and pixels at a depth tie /
/// near depth switch are skipped (the spec's "away from contours and
/// equal-depth switches" rule).
void compare_view_safe(const Image &img, const LightFieldCamera &c,
                       const RWorld &w, int view_index, CompareReport &rep) {
    for (int y = 0; y < c.H; ++y) {
        for (int x = 0; x < c.W; ++x) {
            const RTrace tr = trace_pixel(c, w, view_index, x, y);
            if (!tr.hit) continue;
            const double margin = std::min({tr.u, tr.v, 1.0 - tr.u - tr.v});
            if (margin < 0.07) continue;
            // Skip pixels where another surface lands at essentially the same
            // lambda (tie / z-switch zone).
            double gap = 1e300;
            for (double l : tr.all_lam) {
                if (std::fabs(l - tr.lam) > 1e-12)
                    gap = std::min(gap, std::fabs(l - tr.lam));
            }
            if (gap < 1e-3 * std::max(1.0, tr.lam)) continue;

            uint8_t expb[4];
            oracle_hit_bytes(w, tr, expb);
            uint8_t gotb[4];
            img.get_pixel(x, y, gotb[0], gotb[1], gotb[2], gotb[3]);
            ++rep.checked;
            for (int ch = 0; ch < 4; ++ch) {
                const int d = std::abs(static_cast<int>(gotb[ch]) -
                                       static_cast<int>(expb[ch]));
                rep.worst = std::max(rep.worst, d);
                if (d > 2) {
                    ++rep.bad;
                    if (rep.bad == 1) {
                        rep.bad_view = view_index;
                        rep.bad_x = x;
                        rep.bad_y = y;
                        for (int k = 0; k < 4; ++k) {
                            rep.exp[k] = expb[k];
                            rep.got[k] = gotb[k];
                        }
                    }
                }
            }
        }
    }
}

bool pixel_is(const Image &im, int x, int y, int r, int g, int b, int tol) {
    uint8_t pr, pg, pb, pa;
    im.get_pixel(x, y, pr, pg, pb, pa);
    // Alpha is compared with the same tolerance: the reused raster path
    // quantizes barycentrically interpolated constant alpha and can land one
    // level below 255 (within the spec's per-channel +/-2 allowance).
    return std::abs(int(pr) - r) <= tol && std::abs(int(pg) - g) <= tol &&
           std::abs(int(pb) - b) <= tol && std::abs(int(pa) - 255) <= tol;
}

/// Centroid of pixels matching a color mask (for parallax measurements).
void mask_centroid(const Image &im, std::function<bool(uint8_t, uint8_t, uint8_t)> pred,
                   double &cx, double &cy, int &count) {
    double sx = 0, sy = 0;
    count = 0;
    for (int y = 0; y < im.height; ++y) {
        for (int x = 0; x < im.width; ++x) {
            uint8_t r, g, b, a;
            im.get_pixel(x, y, r, g, b, a);
            if (pred(r, g, b) && a >= 250) {
                sx += x + 0.5;
                sy += y + 0.5;
                ++count;
            }
        }
    }
    cx = count ? sx / count : -1.0;
    cy = count ? sy / count : -1.0;
}

bool expect_invalid_argument(std::function<void()> fn) {
    try {
        fn();
    } catch (const std::invalid_argument &) {
        return true;
    } catch (...) {
        return false;
    }
    return false;
}

RenderOptions oracle_options() {
    RenderOptions o;
    o.width = 64;
    o.height = 64;
    o.ambient = 1.0f;  // albedo-only comparisons
    o.lights.push_back(Light{Vec3(0.0f, 0.0f, 1.0f), Color(1, 1, 1, 1), 1.0f, true});
    o.background_color = Color(1, 1, 1, 1);
    o.default_color = Color(1, 1, 1, 1);
    return o;
}

LightFieldCamera tilted_camera(int Ns, int Nt, int W, int H, float angle_deg,
                               float fw, float fh, float aperture_half) {
    LightFieldCamera c;
    const double a = angle_deg * kPi / 180.0;
    c.E = Vec3(0, 0, 3);
    c.R = Vec3(1, 0, 0);
    c.T = Vec3(0, 1, 0);
    c.s0 = -aperture_half;
    c.s1 = aperture_half;
    c.t0 = -aperture_half;
    c.t1 = aperture_half;
    c.Ns = Ns;
    c.Nt = Nt;
    c.O = Vec3(0, 0, 0);
    c.U = Vec3(static_cast<float>(std::cos(a)), 0.0f,
               static_cast<float>(-std::sin(a)));
    c.V = Vec3(0, 1, 0);
    c.fw = fw;
    c.fh = fh;
    c.W = W;
    c.H = H;
    c.near_lambda = 0.1f;
    c.far_lambda = 100.0f;
    return c;
}

/// A 16x16 RGBA test texture: four quadrants plus a dark center marker.
Image make_test_texture() {
    Image tex(16, 16);
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            uint8_t r, g, b;
            if (x < 8 && y < 8) { r = 220; g = 40; b = 40; }        // red TL
            else if (x >= 8 && y < 8) { r = 40; g = 180; b = 60; }   // green TR
            else if (x < 8 && y >= 8) { r = 40; g = 80; b = 220; }   // blue BL
            else { r = 230; g = 200; b = 40; }                        // yellow BR
            if ((x == 7 || x == 8) && (y == 7 || y == 8)) { r = 10; g = 10; b = 10; }
            tex.set_pixel(x, y, r, g, b, 255);
        }
    }
    return tex;
}

/// Textured quad lying exactly on the camera's focal plane, UVs chosen so the
/// texture's top-left (v=0) lands on the image top-left (see light_field.h
/// coordinate convention).
Mesh make_focal_texture_board(const LightFieldCamera &c, const Image &tex) {
    Mesh m;
    const float hu = c.fw * 0.5f;
    const float hv = c.fh * 0.5f;
    auto P = [&](float a, float b) {
        return c.O + a * c.U + b * c.V;
    };
    // v0: (a=-, b=-) bottom-left  -> uv (0,1)
    // v1: (a=+, b=-) bottom-right -> uv (1,1)
    // v2: (a=+, b=+) top-right    -> uv (1,0)
    // v3: (a=-, b=+) top-left     -> uv (0,0)
    m.vertices = {P(-hu, -hv), P(hu, -hv), P(hu, hv), P(-hu, hv)};
    m.triangles = {{0, 1, 2}, {0, 2, 3}};
    m.uvs = {Vec2(0, 1), Vec2(1, 1), Vec2(1, 0), Vec2(0, 0)};
    m.texture = tex;
    return m;
}

Mesh make_focal_color_board(const LightFieldCamera &c, const Color &col,
                             float extent_fraction = 1.0f) {
    Mesh m;
    const float hu = c.fw * 0.5f * extent_fraction;
    const float hv = c.fh * 0.5f * extent_fraction;
    auto P = [&](float a, float b) { return c.O + a * c.U + b * c.V; };
    m.vertices = {P(-hu, -hv), P(hu, -hv), P(hu, hv), P(-hu, hv)};
    m.triangles = {{0, 1, 2}, {0, 2, 3}};
    m.face_colors = {col, col};
    return m;
}

Mesh make_flat_triangle(const std::vector<Vec3> &v, const Color &col) {
    Mesh m;
    m.vertices = v;
    m.triangles = {{0, 1, 2}};
    m.face_colors.push_back(col);
    return m;
}

/// Render every aperture as its own Ns=Nt=1 light field with the aperture
/// center pinned to the grid cell center; returns the number of views whose
/// bytes differ from the hierarchical frame's corresponding view.
int exhaustive_single_aperture_mismatches(Renderer &renderer, const Scene &scene,
                                          const LightFieldCamera &cam,
                                          const RenderOptions &o,
                                          const LightFieldResult &hier) {
    int mismatches = 0;
    for (int j = 0; j < cam.Nt; ++j) {
        for (int i = 0; i < cam.Ns; ++i) {
            const Vec3 A = light_field_aperture_center(cam, i, j);
            LightFieldCamera one = cam;
            one.Ns = 1;
            one.Nt = 1;
            one.s0 = one.s1 = 0.0f;
            one.t0 = one.t1 = 0.0f;
            one.E = A;
            const LightFieldResult single = renderer.render_light_field(scene, one, o);
            const Image &a = hier.views[j * cam.Ns + i];
            const Image &b = single.views[0];
            if (a.width != b.width || a.height != b.height || a.pixels != b.pixels) {
                ++mismatches;
                if (mismatches <= 3) {
                    std::printf("  exhaustive mismatch view %d (size %dx%d vs %dx%d)\n",
                                j * cam.Ns + i, a.width, a.height, b.width, b.height);
                }
            }
        }
    }
    return mismatches;
}

} // anonymous namespace

// ===========================================================================
// projection group
// ===========================================================================

static int case_projection_tilted_texture(void) {
    Renderer renderer;
    const Image tex = make_test_texture();
    LightFieldCamera cam = tilted_camera(3, 3, 56, 56, 18.0f, 3.0f, 3.0f, 1.0f);
    RenderOptions o = oracle_options();

    // Frame A: textured focal board only — focal-plane content must land at
    // the same pixels in every aperture view.
    Scene board_scene;
    board_scene.add(make_focal_texture_board(cam, tex));
    const LightFieldResult board_res =
        renderer.render_light_field(board_scene, cam, o);
    TASK_CHECK(board_res.views.size() == 9);
    int inv_worst = 0;
    for (size_t v = 1; v < board_res.views.size(); ++v) {
        for (size_t p = 0; p < board_res.views[0].pixels.size(); ++p) {
            inv_worst = std::max(inv_worst,
                                 std::abs(int(board_res.views[v].pixels[p]) -
                                          int(board_res.views[0].pixels[p])));
        }
    }
    std::printf("PROJ tilted-texture focal invariance worst byte diff=%d\n", inv_worst);
    TASK_CHECK(inv_worst <= 2);

    // Frame B: same board plus an off-focal magenta marker that must parallax.
    Scene scene;
    scene.add(make_focal_texture_board(cam, tex));
    Mesh marker = make_flat_triangle(
        {Vec3(-0.28f, -0.22f, 1.20f), Vec3(0.30f, -0.22f, 1.20f),
         Vec3(0.01f, 0.32f, 1.20f)},
        Color(1.0f, 0.0f, 1.0f, 1.0f));
    scene.add(marker);
    const LightFieldResult res = renderer.render_light_field(scene, cam, o);

    const RWorld world = build_ref_world(scene, o);
    CompareReport rep;
    for (int v = 0; v < 9; ++v) compare_view_safe(res.views[v], cam, world, v, rep);
    std::printf("PROJ tilted-texture oracle checked=%d worst=%d bad=%d "
                "(view=%d at %d,%d exp=%d,%d,%d,%d got=%d,%d,%d,%d)\n",
                rep.checked, rep.worst, rep.bad, rep.bad_view, rep.bad_x, rep.bad_y,
                rep.exp[0], rep.exp[1], rep.exp[2], rep.exp[3],
                rep.got[0], rep.got[1], rep.got[2], rep.got[3]);
    TASK_CHECK(rep.checked > 1500);
    TASK_CHECK(rep.bad == 0);
    TASK_CHECK(rep.worst <= 2);

    // The off-focal marker shifts between opposite corner apertures.
    double cx00, cy00, cx22, cy22;
    int n00, n22;
    auto magenta = [](uint8_t r, uint8_t g, uint8_t b) {
        return r > 200 && b > 200 && g < 90;
    };
    mask_centroid(res.views[0], magenta, cx00, cy00, n00);       // (i=0,j=0)
    mask_centroid(res.views[8], magenta, cx22, cy22, n22);       // (i=2,j=2)
    std::printf("PROJ marker centroids view0=(%.1f,%.1f) n=%d view8=(%.1f,%.1f) n=%d\n",
                cx00, cy00, n00, cx22, cy22, n22);
    TASK_CHECK(n00 > 20 && n22 > 20);
    TASK_CHECK(std::hypot(cx00 - cx22, cy00 - cy22) > 3.0);

    // Focal texture landmarks stay put: the texture's red quadrant (top-left
    // of the texture) must occupy the top-left region of every view.
    for (int v = 0; v < 9; ++v) {
        TASK_CHECK(pixel_is(res.views[v], 6, 6, 220, 40, 40, 60));
    }
    return 0;
}

static int case_projection_degenerate_and_helpers(void) {
    Renderer renderer;
    LightFieldCamera cam;
    cam.E = Vec3(0, 0, 3);
    cam.R = Vec3(1, 0, 0);
    cam.T = Vec3(0, 1, 0);
    cam.s0 = cam.s1 = 0.35f;   // degenerate point range along s
    cam.t0 = cam.t1 = -0.25f;  // ... and along t
    cam.Ns = 3;
    cam.Nt = 2;
    cam.O = Vec3(0, 0, 0);
    cam.U = Vec3(1, 0, 0);
    cam.V = Vec3(0, 1, 0);
    cam.fw = 2.0f;
    cam.fh = 2.0f;
    cam.W = 32;
    cam.H = 32;
    RenderOptions o = oracle_options();

    Scene scene;
    scene.add(make_focal_color_board(cam, Color(0.2f, 0.5f, 0.9f)));
    scene.add(make_flat_triangle(
        {Vec3(-0.3f, -0.3f, 1.5f), Vec3(0.3f, -0.3f, 1.5f), Vec3(0.0f, 0.3f, 1.5f)},
        Color(1, 0, 0)));

    const LightFieldResult res = renderer.render_light_field(scene, cam, o);
    TASK_CHECK(res.views.size() == 6);
    for (size_t v = 1; v < res.views.size(); ++v) {
        TASK_CHECK(res.views[v].pixels == res.views[0].pixels);
    }

    // The degenerate point must equal a single-aperture camera pinned there.
    LightFieldCamera one = cam;
    one.Ns = 1;
    one.Nt = 1;
    const LightFieldResult single = renderer.render_light_field(scene, one, o);
    TASK_CHECK(single.views.size() == 1);
    TASK_CHECK(single.views[0].pixels == res.views[0].pixels);

    // Header inline helpers agree with the double-precision spec formulas.
    for (int i = 0; i < cam.Ns; ++i) {
        for (int j = 0; j < cam.Nt; ++j) {
            const Vec3 af = light_field_aperture_center(cam, i, j);
            const D3 ad = oracle_aperture_center(cam, i, j);
            TASK_CHECK(std::fabs(af.x - ad.x) < 1e-5 &&
                       std::fabs(af.y - ad.y) < 1e-5 &&
                       std::fabs(af.z - ad.z) < 1e-5);
        }
    }
    for (int y = 0; y < cam.H; y += 7) {
        for (int x = 0; x < cam.W; x += 5) {
            const Vec3 bf = light_field_focal_point(cam, x, y);
            const D3 bd = oracle_focal_point(cam, x, y);
            TASK_CHECK(std::fabs(bf.x - bd.x) < 1e-5 &&
                       std::fabs(bf.y - bd.y) < 1e-5 &&
                       std::fabs(bf.z - bd.z) < 1e-5);
        }
    }
    // With a point aperture all cell centers are exactly E + s0 R + t0 T.
    const Vec3 expected_A = cam.E + cam.s0 * cam.R + cam.t0 * cam.T;
    TASK_CHECK(light_field_aperture_center(cam, 0, 0) == expected_A);
    return 0;
}

static int case_projection_validation(void) {
    Renderer renderer;
    RenderOptions o = oracle_options();
    const LightFieldCamera good = tilted_camera(2, 2, 16, 16, 0.0f, 2.0f, 2.0f, 1.0f);
    Scene empty;

    auto render_cam = [&](const LightFieldCamera &c) {
        return renderer.render_light_field(empty, c, o);
    };

    LightFieldCamera c;
    c = good;
    c.E.x = std::numeric_limits<float>::quiet_NaN();
    TASK_CHECK(expect_invalid_argument([&] { render_cam(c); }));

    c = good;
    c.R = Vec3(2, 0, 0);  // not unit
    TASK_CHECK(expect_invalid_argument([&] { render_cam(c); }));

    c = good;
    c.R = Vec3(1, 0, 0);
    c.T = Vec3(0.7f, 0.7f, 0);  // not orthogonal to R and not unit
    TASK_CHECK(expect_invalid_argument([&] { render_cam(c); }));

    c = good;
    c.U = Vec3(1, 0, 0);
    c.V = Vec3(0, 1, 0.2f);  // not unit / orthogonal pair
    TASK_CHECK(expect_invalid_argument([&] { render_cam(c); }));

    c = good;
    c.Ns = 0;
    TASK_CHECK(expect_invalid_argument([&] { render_cam(c); }));
    c = good;
    c.W = -3;
    TASK_CHECK(expect_invalid_argument([&] { render_cam(c); }));
    c = good;
    c.fw = 0.0f;
    TASK_CHECK(expect_invalid_argument([&] { render_cam(c); }));
    c = good;
    c.near_lambda = 0.0f;
    TASK_CHECK(expect_invalid_argument([&] { render_cam(c); }));
    c = good;
    c.far_lambda = c.near_lambda;
    TASK_CHECK(expect_invalid_argument([&] { render_cam(c); }));

    // dot(n, O-A) == 0 everywhere: focal plane contains the aperture plane.
    c = good;
    c.U = Vec3(1, 0, 0);
    c.V = Vec3(0, 1, 0);
    c.E = Vec3(0, 0, 3);
    c.O = Vec3(0, 0, 3);
    c.R = Vec3(1, 0, 0);
    c.T = Vec3(0, 1, 0);
    TASK_CHECK(expect_invalid_argument([&] { render_cam(c); }));

    // Mixed-sign d_n over the aperture rectangle (aperture axes tilted
    // relative to the focal normal).
    c = good;
    c.U = Vec3(1, 0, 0);
    c.V = Vec3(0, 1, 0);  // n = +Z
    c.O = Vec3(0, 0, 0);
    c.E = Vec3(0, 0, 0);
    c.R = Vec3(0, 0, 1);  // aperture s along Z -> d = -s changes sign
    c.T = Vec3(0, 1, 0);
    c.s0 = -1; c.s1 = 1; c.t0 = -1; c.t1 = 1;
    TASK_CHECK(expect_invalid_argument([&] { render_cam(c); }));

    // Unsupported non-default RenderOptions.
    auto render_opt = [&](const RenderOptions &oo) {
        return renderer.render_light_field(empty, good, oo);
    };
    RenderOptions bad = o;
    bad.aa_samples = 2;
    TASK_CHECK(expect_invalid_argument([&] { render_opt(bad); }));
    bad = o;
    bad.wireframe = true;
    TASK_CHECK(expect_invalid_argument([&] { render_opt(bad); }));
    bad = o;
    bad.specular_color = Color(1, 1, 1, 1);
    bad.shininess = 32.0f;
    TASK_CHECK(expect_invalid_argument([&] { render_opt(bad); }));
    bad = o;
    bad.fog_enabled = true;
    TASK_CHECK(expect_invalid_argument([&] { render_opt(bad); }));
    bad = o;
    bad.ssao_enabled = true;
    TASK_CHECK(expect_invalid_argument([&] { render_opt(bad); }));
    bad = o;
    bad.contrast = 1.4f;
    TASK_CHECK(expect_invalid_argument([&] { render_opt(bad); }));
    bad = o;
    bad.clip_planes.push_back(ClipPlane{Vec3(0, 0, -1), 0.0f});
    TASK_CHECK(expect_invalid_argument([&] { render_opt(bad); }));

    // Scene content the channel does not support.
    Scene line_scene;
    LineLayer layer;
    layer.from = {Vec3(0, 0, 0)};
    layer.to = {Vec3(1, 1, 0)};
    layer.colors = {Color(1, 0, 0)};
    layer.width = 1.0f;
    line_scene.add_lines(layer);
    TASK_CHECK(expect_invalid_argument([&] {
        renderer.render_light_field(line_scene, good, o);
    }));

    Scene text_scene;
    text_scene.add_texts(TextLayer{});
    TASK_CHECK(expect_invalid_argument([&] {
        renderer.render_light_field(text_scene, good, o);
    }));

    Scene trans_scene;
    Mesh tm = make_flat_triangle(
        {Vec3(-1, -1, 0), Vec3(1, -1, 0), Vec3(0, 1, 0)}, Color(1, 0, 0, 0.4f));
    trans_scene.add(tm);
    TASK_CHECK(expect_invalid_argument([&] {
        renderer.render_light_field(trans_scene, good, o);
    }));

    // A plain valid call on an empty scene works and returns one view.
    const LightFieldResult ok = renderer.render_light_field(empty, good, o);
    TASK_CHECK(ok.views.size() == 4);  // good has Ns=Nt=2
    return 0;
}

static int case_projection_mirror_instance(void) {
    Renderer renderer;
    LightFieldCamera cam = tilted_camera(2, 2, 40, 40, 0.0f, 3.0f, 3.0f, 1.0f);
    RenderOptions o = oracle_options();

    Mesh m;
    m.vertices = {{-0.8f, -0.6f, 0.0f}, {0.8f, -0.6f, 0.0f}, {0.0f, 0.8f, 0.0f}};
    m.triangles = {{0, 1, 2}};
    m.colors = {Color(1, 0, 0), Color(0, 1, 0), Color(0, 0, 1)};

    // Non-uniform mirror instance: T(0.2,0.1,0) * S(-1.6, 1, 1).  The x
    // flip reverses winding; inverse-transpose normals and the two-sided
    // path must still produce correct coverage/colors.
    Mat4 model = glm::translate(Mat4(1.0f), Vec3(0.2f, 0.1f, 0.0f));
    model = glm::scale(model, Vec3(-1.6f, 1.0f, 1.0f));

    Scene scene;
    scene.add(m, model);
    const LightFieldResult res = renderer.render_light_field(scene, cam, o);
    TASK_CHECK(res.stats.transformed_triangles == 1);

    int non_background = 0;
    for (const Image &im : res.views) {
        for (size_t p = 0; p < im.pixels.size(); p += 4) {
            if (!(im.pixels[p] == 255 && im.pixels[p + 1] == 255 &&
                  im.pixels[p + 2] == 255))
                ++non_background;
        }
    }
    TASK_CHECK(non_background > 200);

    const RWorld world = build_ref_world(scene, o);
    CompareReport rep;
    for (int v = 0; v < 4; ++v) compare_view_safe(res.views[v], cam, world, v, rep);
    std::printf("PROJ mirror oracle checked=%d worst=%d bad=%d\n",
                rep.checked, rep.worst, rep.bad);
    TASK_CHECK(rep.checked > 60);
    TASK_CHECK(rep.bad == 0);
    TASK_CHECK(rep.worst <= 2);
    return 0;
}

// ===========================================================================
// visibility group
// ===========================================================================

static int case_visibility_occlusion_parallax(void) {
    Renderer renderer;
    LightFieldCamera cam = tilted_camera(4, 4, 48, 48, 0.0f, 3.0f, 3.0f, 1.0f);
    RenderOptions o = oracle_options();

    Scene scene;
    scene.add(make_focal_color_board(cam, Color(0.62f, 0.76f, 0.95f)));
    // Foreground occluder (red), between aperture plane z=3 and focal z=0.
    scene.add(make_flat_triangle(
        {Vec3(-0.45f, -0.35f, 1.6f), Vec3(0.55f, -0.35f, 1.6f),
         Vec3(0.05f, 0.55f, 1.6f)},
        Color(0.92f, 0.10f, 0.10f)));
    // Closer green marker for extra parallax.
    scene.add(make_flat_triangle(
        {Vec3(0.55f, 0.45f, 2.3f), Vec3(0.85f, 0.45f, 2.3f),
         Vec3(0.70f, 0.75f, 2.3f)},
        Color(0.10f, 0.75f, 0.20f)));

    const LightFieldResult res = renderer.render_light_field(scene, cam, o);
    TASK_CHECK(res.views.size() == 16);
    // board quad = 2 triangles + red marker + green marker = 4 source tris.
    TASK_CHECK(res.stats.transformed_triangles == 4);

    const RWorld world = build_ref_world(scene, o);
    CompareReport rep;
    for (int v = 0; v < 16; ++v) compare_view_safe(res.views[v], cam, world, v, rep);
    std::printf("VIS occlusion oracle checked=%d worst=%d bad=%d "
                "(view=%d at %d,%d exp=%d,%d,%d got=%d,%d,%d)\n",
                rep.checked, rep.worst, rep.bad, rep.bad_view, rep.bad_x, rep.bad_y,
                rep.exp[0], rep.exp[1], rep.exp[2], rep.got[0], rep.got[1], rep.got[2]);
    TASK_CHECK(rep.checked > 2500);
    TASK_CHECK(rep.bad == 0);
    TASK_CHECK(rep.worst <= 2);

    // The red occluder centroid shifts across the aperture array; there must
    // be pixels that are red in one view and board-blue in another (the
    // foreground hides / reveals background per the real depth).
    auto red = [](uint8_t r, uint8_t g, uint8_t b) {
        return r > 180 && g < 90 && b < 90;
    };
    double cx0, cy0, cx15, cy15;
    int n0, n15;
    mask_centroid(res.views[0], red, cx0, cy0, n0);
    mask_centroid(res.views[15], red, cx15, cy15, n15);
    std::printf("VIS red occluder centroid view0=(%.1f,%.1f) n=%d view15=(%.1f,%.1f) n=%d\n",
                cx0, cy0, n0, cx15, cy15, n15);
    TASK_CHECK(n0 > 20 && n15 > 20);
    TASK_CHECK(std::hypot(cx0 - cx15, cy0 - cy15) > 4.0);

    int reveal_pixels = 0;
    const Image &v0 = res.views[0];
    const Image &v15 = res.views[15];
    for (int y = 0; y < cam.H; ++y) {
        for (int x = 0; x < cam.W; ++x) {
            uint8_t r0, g0, b0, a0, r1, g1, b1, a1;
            v0.get_pixel(x, y, r0, g0, b0, a0);
            v15.get_pixel(x, y, r1, g1, b1, a1);
            const bool red0 = r0 > 180 && g0 < 90 && b0 < 90;
            const bool blue1 = b1 > 180 && r1 < 190 && g1 > 150;
            const bool blue0 = b0 > 180 && r0 < 190 && g0 > 150;
            const bool red1 = r1 > 180 && g1 < 90 && b1 < 90;
            if ((red0 && blue1) || (blue0 && red1)) ++reveal_pixels;
        }
    }
    std::printf("VIS hide/reveal pixels between corner views=%d\n", reveal_pixels);
    TASK_CHECK(reveal_pixels > 20);

    // Background board corners stay background-ish at the image corners for
    // every view (the board covers the focal rect exactly; its color is blue).
    for (int v = 0; v < 16; ++v) {
        TASK_CHECK(pixel_is(res.views[v], 2, 2, 158, 194, 242, 12));
    }
    return 0;
}

static int case_visibility_cross_eye_clipping(void) {
    Renderer renderer;
    LightFieldCamera cam = tilted_camera(1, 1, 48, 48, 0.0f, 4.0f, 4.0f, 0.0f);
    // Single aperture at the origin cell center: with s0=s1=0 etc. the center
    // is E=(0,0,3).  Tighten the lambda near bound so the triangle crosses
    // the near plane and the homogeneous w = lambda zero.
    cam.near_lambda = 0.15f;
    cam.far_lambda = 50.0f;
    RenderOptions o = oracle_options();

    Scene scene;
    // A large triangle straddling the near/eye planes around the central ray:
    //   V0 lambda ~ 0.10 (in front of the aperture but below near=0.15),
    //   V1 lambda ~ 0.60 (kept, lower and spread to the right),
    //   V2 lambda ~ -0.13 (behind the aperture: homogeneous w = lambda < 0).
    // Two edges cross lambda = 0.15; the stock clipper keeps a large triangle
    // whose projection spans the middle of the 48x48 view.
    scene.add(make_flat_triangle(
        {Vec3(-1.20f, -0.90f, 2.70f), Vec3(1.20f, -0.90f, 1.20f),
         Vec3(0.00f, 1.30f, 3.40f)},
        Color(0.95f, 0.80f, 0.10f, 1.0f)));

    const LightFieldResult res = renderer.render_light_field(scene, cam, o);
    TASK_CHECK(res.views.size() == 1);
    TASK_CHECK(res.stats.transformed_triangles == 1);
    TASK_CHECK(res.stats.aperture_tests >= 1);
    TASK_CHECK(res.stats.raster_submissions >= 1);  // clipped piece(s) submitted

    int yellow = 0, white = 0;
    for (size_t p = 0; p < res.views[0].pixels.size(); p += 4) {
        if (res.views[0].pixels[p] > 200 && res.views[0].pixels[p + 1] > 150 &&
            res.views[0].pixels[p + 2] < 120)
            ++yellow;
        if (res.views[0].pixels[p] > 245 && res.views[0].pixels[p + 1] > 245 &&
            res.views[0].pixels[p + 2] > 245)
            ++white;
    }
    std::printf("VIS cross-eye clipped yellow pixels=%d white=%d submissions=%zu\n",
                yellow, white, res.stats.raster_submissions);
    TASK_CHECK(yellow > 200);
    TASK_CHECK(white > 100);

    const RWorld world = build_ref_world(scene, o);
    CompareReport rep;
    compare_view_safe(res.views[0], cam, world, 0, rep);
    std::printf("VIS cross-eye oracle checked=%d worst=%d bad=%d "
                "(at %d,%d exp=%d,%d,%d got=%d,%d,%d)\n",
                rep.checked, rep.worst, rep.bad, rep.bad_x, rep.bad_y,
                rep.exp[0], rep.exp[1], rep.exp[2], rep.got[0], rep.got[1], rep.got[2]);
    TASK_CHECK(rep.checked > 60);
    TASK_CHECK(rep.bad == 0);
    TASK_CHECK(rep.worst <= 2);
    return 0;
}

static int case_visibility_empty_mean_ownership(void) {
    Renderer renderer;
    LightFieldCamera cam = tilted_camera(2, 3, 24, 24, 0.0f, 2.0f, 2.0f, 1.0f);
    RenderOptions o = oracle_options();

    // Empty scene: every view is the background, counters are zero.
    Scene empty;
    const LightFieldResult empty_res = renderer.render_light_field(empty, cam, o);
    TASK_CHECK(empty_res.views.size() == 6);
    for (const Image &im : empty_res.views) {
        TASK_CHECK(im.width == 24 && im.height == 24);
        for (uint8_t b : im.pixels) TASK_CHECK(b == 255);
    }
    TASK_CHECK(empty_res.mean.width == 24 && empty_res.mean.height == 24);
    for (uint8_t b : empty_res.mean.pixels) TASK_CHECK(b == 255);
    TASK_CHECK(empty_res.stats.transformed_triangles == 0);
    TASK_CHECK(empty_res.stats.aperture_tests == 0);
    TASK_CHECK(empty_res.stats.raster_submissions == 0);

    // Mean is the rounded per-pixel average across all sub-view bytes.
    Scene scene;
    scene.add(make_focal_color_board(cam, Color(0.3f, 0.6f, 0.9f)));
    scene.add(make_flat_triangle(
        {Vec3(-0.3f, -0.3f, 1.4f), Vec3(0.3f, -0.3f, 1.4f), Vec3(0.0f, 0.3f, 1.4f)},
        Color(1, 0, 0)));
    LightFieldResult res = renderer.render_light_field(scene, cam, o);
    TASK_CHECK(res.views.size() == 6);

    Image expected_mean(24, 24);
    const double nv = static_cast<double>(res.views.size());
    for (int y = 0; y < 24; ++y) {
        for (int x = 0; x < 24; ++x) {
            for (int ch = 0; ch < 4; ++ch) {
                long sum = 0;
                for (const Image &v : res.views) {
                    uint8_t r, g, b, a;
                    v.get_pixel(x, y, r, g, b, a);
                    const uint8_t bytes[4] = {r, g, b, a};
                    sum += bytes[ch];
                }
                expected_mean.pixels[static_cast<size_t>((y * 24 + x) * 4 + ch)] =
                    static_cast<uint8_t>(std::lround(sum / nv));
            }
        }
    }
    TASK_CHECK(res.mean.pixels == expected_mean.pixels);

    // The mean is an independent buffer: mutating one view never touches it.
    const uint8_t mean_before = res.mean.pixels[0];
    res.views[0].pixels[0] ^= 0xFF;
    TASK_CHECK(res.mean.pixels[0] == mean_before);
    res.views[0].pixels[0] ^= 0xFF;  // restore

    // Frames own their pixels and survive Scene mutation / destruction.
    std::vector<uint8_t> snapshot = res.views[0].pixels;
    {
        Scene dying;
        dying.add(make_focal_color_board(cam, Color(0.1f, 0.9f, 0.2f)));
        dying.add(make_flat_triangle(
            {Vec3(-1, -1, 1), Vec3(1, -1, 1), Vec3(0, 1, 1)}, Color(0, 1, 1)));
        LightFieldResult kept = renderer.render_light_field(dying, cam, o);
        TASK_CHECK(kept.views.size() == 6);
        // `dying` is destroyed at the block end; `kept` stays valid.
        TASK_CHECK(kept.views[0].pixels.size() == 24u * 24u * 4u);
    }
    // Mutate the original scene after rendering; the old frame is unchanged.
    scene.meshes.clear();
    scene.transforms.clear();
    TASK_CHECK(res.views[0].pixels == snapshot);
    return 0;
}

static int case_visibility_diffuse_two_sided(void) {
    Renderer renderer;
    LightFieldCamera cam = tilted_camera(1, 1, 48, 48, 0.0f, 4.0f, 4.0f, 0.0f);
    cam.near_lambda = 0.1f;
    cam.far_lambda = 100.0f;

    auto make_opts = [](float ambient, Vec3 light_dir) {
        RenderOptions o;
        o.width = 48;
        o.height = 48;
        o.shading = ShadingMode::FLAT;
        o.ambient = ambient;
        o.lights.push_back(Light{light_dir, Color(1, 1, 1, 1), 1.0f, true});
        o.background_color = Color(1, 1, 1, 1);
        o.default_color = Color(1, 1, 1, 1);
        return o;
    };

    const Color surface(0.8f, 0.2f, 0.1f, 1.0f);
    const std::vector<Vec3> tri_ccw = {
        Vec3(-0.9f, -0.7f, 0.0f), Vec3(0.9f, -0.7f, 0.0f), Vec3(0.0f, 0.9f, 0.0f)};
    const std::vector<Vec3> tri_cw = {
        Vec3(-0.9f, -0.7f, 0.0f), Vec3(0.0f, 0.9f, 0.0f), Vec3(0.9f, -0.7f, 0.0f)};

    // Full diffuse (normal +Z toward the +Z aperture and +Z light).
    {
        RenderOptions o = make_opts(0.35f, Vec3(0, 0, 1));
        Scene scene;
        scene.add(make_flat_triangle(tri_ccw, surface));
        const LightFieldResult res = renderer.render_light_field(scene, cam, o);
        uint8_t r, g, b, a;
        res.views[0].get_pixel(24, 24, r, g, b, a);
        std::printf("VIS diffuse front center rgba=%u,%u,%u,%u (expect ~204,51,25)\n",
                    r, g, b, a);
        TASK_CHECK(std::abs(int(r) - 204) <= 2);
        TASK_CHECK(std::abs(int(g) - 51) <= 2);
        TASK_CHECK(std::abs(int(b) - 25) <= 2);
        TASK_CHECK(a >= 253);
    }

    // Ambient-only: light perpendicular to the +Z face normal.
    {
        RenderOptions o = make_opts(0.40f, Vec3(0, 1, 0));
        Scene scene;
        scene.add(make_flat_triangle(tri_ccw, surface));
        const LightFieldResult res = renderer.render_light_field(scene, cam, o);
        uint8_t r, g, b, a;
        res.views[0].get_pixel(24, 24, r, g, b, a);
        // factor = ambient = 0.40 -> R trunc(0.8*0.4*255)=81, G=20, B=10.
        std::printf("VIS ambient-only center rgba=%u,%u,%u,%u (expect ~81,20,10)\n",
                    r, g, b, a);
        TASK_CHECK(std::abs(int(r) - 81) <= 2);
        TASK_CHECK(std::abs(int(g) - 20) <= 2);
        TASK_CHECK(std::abs(int(b) - 10) <= 2);
    }

    // Reversed winding (back side) must be shaded two-sided identically: the
    // rasterizer flips the face normal toward the viewer.
    {
        RenderOptions o = make_opts(0.35f, Vec3(0, 0, 1));
        Scene scene;
        scene.add(make_flat_triangle(tri_cw, surface));
        const LightFieldResult res = renderer.render_light_field(scene, cam, o);
        uint8_t r, g, b, a;
        res.views[0].get_pixel(24, 24, r, g, b, a);
        std::printf("VIS diffuse back-side center rgba=%u,%u,%u,%u (expect ~204,51,25)\n",
                    r, g, b, a);
        TASK_CHECK(std::abs(int(r) - 204) <= 2);
        TASK_CHECK(std::abs(int(g) - 51) <= 2);
        TASK_CHECK(std::abs(int(b) - 25) <= 2);
    }
    return 0;
}

// ===========================================================================
// pruning group
// ===========================================================================

/// The mandated 32x32 bucket: 64 mutually disjoint tiny triangles, each
/// calibrated (independent double-projection ray enumeration) to cover at
/// most 8 apertures with disjoint coverage sets.  Geometry matches the
/// calibrated tuning: tight parallax design (alpha=0.95, radius 0.02).
static int case_pruning_bucket_counts(void) {
    Renderer renderer;
    const int NS = 32, NT = 32, W = 16, H = 16;
    const double D = 4.0, AP_HALF = 1.6, DS = 2.0 * AP_HALF / NS;
    const double ZT = 3.8, ALPHA = ZT / D, RR = 0.02;

    LightFieldCamera cam;
    cam.E = Vec3(0, 0, static_cast<float>(D));
    cam.R = Vec3(1, 0, 0);
    cam.T = Vec3(0, 1, 0);
    cam.s0 = cam.t0 = -static_cast<float>(AP_HALF);
    cam.s1 = cam.t1 = static_cast<float>(AP_HALF);
    cam.Ns = NS;
    cam.Nt = NT;
    cam.O = Vec3(0, 0, 0);
    cam.U = Vec3(1, 0, 0);
    cam.V = Vec3(0, 1, 0);
    cam.fw = 1.0f;
    cam.fh = 1.0f;
    cam.W = W;
    cam.H = H;
    cam.near_lambda = 0.01f;
    cam.far_lambda = 20.0f;
    RenderOptions o = oracle_options();

    Scene scene;
    Mesh mesh;
    std::vector<D3> tri_vertices[64];
    for (int k = 0; k < 64; ++k) {
        const int a = k % 8;
        const int b = k / 8;
        const int ci = a * 4;
        const int cj = b * 4;
        const double sk = -AP_HALF + (ci + 0.5) * DS;
        const double tk = -AP_HALF + (cj + 0.5) * DS;
        const double cx = ALPHA * sk;
        const double cy = ALPHA * tk;
        const double cz = ZT;
        const double ang0 = 0.3 * k;
        D3 p0{cx + RR * std::cos(ang0), cy + RR * std::sin(ang0), cz};
        D3 p1{cx + RR * std::cos(ang0 + 2.0943951), cy + RR * std::sin(ang0 + 2.0943951), cz};
        D3 p2{cx + RR * std::cos(ang0 + 4.1887902), cy + RR * std::sin(ang0 + 4.1887902), cz};
        tri_vertices[k] = {p0, p1, p2};
        mesh.vertices.push_back(Vec3((float)p0.x, (float)p0.y, (float)p0.z));
        mesh.vertices.push_back(Vec3((float)p1.x, (float)p1.y, (float)p1.z));
        mesh.vertices.push_back(Vec3((float)p2.x, (float)p2.y, (float)p2.z));
        mesh.triangles.push_back({static_cast<uint32_t>(3 * k),
                                  static_cast<uint32_t>(3 * k + 1),
                                  static_cast<uint32_t>(3 * k + 2)});
        mesh.face_colors.push_back(
            Color(0.2f + 0.7f * ((k * 37 % 256) / 255.0f), 0.3f, 0.7f, 1.0f));
    }
    scene.add(mesh);

    const LightFieldResult res = renderer.render_light_field(scene, cam, o);
    std::printf("PRUNE bucket stats transformed=%zu aperture_tests=%zu "
                "raster_submissions=%zu\n",
                res.stats.transformed_triangles, res.stats.aperture_tests,
                res.stats.raster_submissions);

    // The three real work counters with the mandated bounds.
    TASK_CHECK(res.stats.transformed_triangles == 64);
    TASK_CHECK(res.stats.aperture_tests <= static_cast<size_t>(160) * 64u);
    TASK_CHECK(res.stats.raster_submissions <= static_cast<size_t>(32) * 64u);
    TASK_CHECK(res.stats.aperture_tests > 0);
    TASK_CHECK(res.stats.raster_submissions > 0);

    // Independent coverage enumeration (double ray over every pixel center
    // of every aperture) confirming the <=8-aperture / disjoint premise.
    std::vector<int> coverage_count(64, 0);
    std::vector<int> coverage_owner(NS * NT, -1);
    int coverage_overlaps = 0;
    int max_per_tri = 0;
    for (int j = 0; j < NT; ++j) {
        for (int i = 0; i < NS; ++i) {
            const D3 A = oracle_aperture_center(cam, i, j);
            for (int t = 0; t < 64; ++t) {
                bool covered = false;
                for (int y = 0; y < H && !covered; ++y) {
                    for (int x = 0; x < W && !covered; ++x) {
                        const D3 B = oracle_focal_point(cam, x, y);
                        double lam, u, v;
                        if (ray_triangle(A, B - A, tri_vertices[t][0],
                                         tri_vertices[t][1], tri_vertices[t][2],
                                         lam, u, v) &&
                            lam >= cam.near_lambda && lam <= cam.far_lambda) {
                            covered = true;
                        }
                    }
                }
                if (covered) {
                    ++coverage_count[t];
                    const int view = j * NS + i;
                    if (coverage_owner[view] != -1) ++coverage_overlaps;
                    coverage_owner[view] = t;
                }
            }
        }
    }
    long total_coverage = 0;
    for (int t = 0; t < 64; ++t) {
        max_per_tri = std::max(max_per_tri, coverage_count[t]);
        total_coverage += coverage_count[t];
    }
    std::printf("PRUNE bucket calibration max_apertures/tri=%d total=%ld overlaps=%d\n",
                max_per_tri, total_coverage, coverage_overlaps);
    TASK_CHECK(max_per_tri <= 8);
    TASK_CHECK(coverage_overlaps == 0);
    TASK_CHECK(total_coverage >= 64);

    // The hierarchical frame must agree exactly with exhaustive rendering of
    // every aperture as its own single-aperture light field.
    const int mismatches =
        exhaustive_single_aperture_mismatches(renderer, scene, cam, o, res);
    std::printf("PRUNE bucket exhaustive mismatched views=%d / %d\n",
                mismatches, NS * NT);
    TASK_CHECK(mismatches == 0);
    return 0;
}

static int case_pruning_tilted_wcross_conservative(void) {
    Renderer renderer;
    LightFieldCamera cam = tilted_camera(16, 16, 32, 32, 25.0f, 4.0f, 4.0f, 1.0f);
    cam.near_lambda = 0.1f;
    cam.far_lambda = 60.0f;
    RenderOptions o = oracle_options();

    Scene scene;
    // Tilted focal board (background) plus a large triangle that crosses the
    // homogeneous w = lambda zero plane for several blocks of apertures:
    // its vertices sit on both sides of the plane through A0 parallel to
    // the tilted focal plane.
    Mesh m;
    m.vertices = {
        Vec3(-2.0f, -1.0f, 1.0f),  // h < 0 -> lambda > 0 (visible side)
        Vec3(2.0f, -1.0f, 5.0f),   // h > 0 -> lambda < 0 for central A
        Vec3(0.0f, 2.0f, 3.0f),    // h ~ 0 on the eye plane for central A
        // tilted focal board quad (2 triangles)
        Vec3(-2.0f, -2.0f, 0.0f),
        Vec3(2.0f, -2.0f, 0.0f),
        Vec3(2.0f, 2.0f, 0.0f),
        Vec3(-2.0f, 2.0f, 0.0f)};
    // Board vertices must lie on the tilted focal plane: rebuild them with U,V.
    const Vec3 U = cam.U;
    const Vec3 V = cam.V;
    auto boardP = [&](float a, float b) { return cam.O + a * U + b * V; };
    m.vertices[3] = boardP(-2.0f, -2.0f);
    m.vertices[4] = boardP(2.0f, -2.0f);
    m.vertices[5] = boardP(2.0f, 2.0f);
    m.vertices[6] = boardP(-2.0f, 2.0f);
    m.triangles = {
        {0, 1, 2},
        {3, 4, 5},
        {3, 5, 6}};
    m.face_colors = {Color(0.95f, 0.75f, 0.10f, 1.0f),   // crossing triangle
                     Color(0.25f, 0.75f, 0.90f, 1.0f),   // board
                     Color(0.25f, 0.75f, 0.90f, 1.0f)};
    scene.add(m);

    const LightFieldResult res = renderer.render_light_field(scene, cam, o);
    TASK_CHECK(res.views.size() == 256);
    TASK_CHECK(res.stats.transformed_triangles == 3);
    TASK_CHECK(res.stats.aperture_tests > 0);
    TASK_CHECK(res.stats.raster_submissions > 0);
    std::printf("PRUNE wcross stats at=%zu sub=%zu\n",
                res.stats.aperture_tests, res.stats.raster_submissions);

    // Exhaustive single-aperture agreement: no block may be pruned just
    // because corner cameras look clean when w crosses zero inside the block.
    const int mismatches =
        exhaustive_single_aperture_mismatches(renderer, scene, cam, o, res);
    std::printf("PRUNE wcross exhaustive mismatched views=%d / 256\n", mismatches);
    TASK_CHECK(mismatches == 0);

    // Independent double-oracle spot checks on central and corner views.
    const RWorld world = build_ref_world(scene, o);
    CompareReport rep;
    const int spot_views[] = {0, 8 * 16 + 8, 15 * 16 + 15, 15 * 16};
    for (int vi : spot_views) compare_view_safe(res.views[vi], cam, world, vi, rep);
    std::printf("PRUNE wcross oracle spot checked=%d worst=%d bad=%d "
                "(view=%d at %d,%d exp=%d,%d,%d got=%d,%d,%d)\n",
                rep.checked, rep.worst, rep.bad, rep.bad_view, rep.bad_x, rep.bad_y,
                rep.exp[0], rep.exp[1], rep.exp[2], rep.got[0], rep.got[1], rep.got[2]);
    TASK_CHECK(rep.checked > 120);
    TASK_CHECK(rep.bad == 0);
    TASK_CHECK(rep.worst <= 2);

    // The crossing yellow triangle must contribute real pixels in the
    // hierarchical frames (it must not have been dropped by aggressive
    // pruning).
    long yellow_pixels = 0;
    for (const Image &im : res.views) {
        for (size_t p = 0; p < im.pixels.size(); p += 4) {
            if (im.pixels[p] > 200 && im.pixels[p + 1] > 140 &&
                im.pixels[p + 2] < 130)
                ++yellow_pixels;
        }
    }
    std::printf("PRUNE wcross total yellow pixels across views=%ld\n", yellow_pixels);
    TASK_CHECK(yellow_pixels > 2000);
    return 0;
}

// ---------------------------------------------------------------------------
// Registration (consumed by task_support/driver.c)
// ---------------------------------------------------------------------------

const struct task_case task_cases[] = {
    {"projection", "tilted_focal_texture_oracle", case_projection_tilted_texture},
    {"projection", "degenerate_aperture_and_helpers", case_projection_degenerate_and_helpers},
    {"projection", "camera_and_options_validation", case_projection_validation},
    {"projection", "nonuniform_mirror_instance", case_projection_mirror_instance},
    {"visibility", "occlusion_parallax_oracle", case_visibility_occlusion_parallax},
    {"visibility", "cross_eye_near_clipping", case_visibility_cross_eye_clipping},
    {"visibility", "empty_mean_ownership", case_visibility_empty_mean_ownership},
    {"visibility", "diffuse_ambient_two_sided", case_visibility_diffuse_two_sided},
    {"pruning", "bucket_32x32_counts_exhaustive", case_pruning_bucket_counts},
    {"pruning", "tilted_wcross_conservative", case_pruning_tilted_wcross_conservative},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
