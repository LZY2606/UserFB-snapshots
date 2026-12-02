/// @file light_field.cpp
/// @brief Implementation of the light-field camera channel.
///
/// The render is organized in three stages:
///
/// 1. **World preparation (once per frame).**  Every triangle of every scene
///    instance is transformed to world space exactly once: positions by the
///    instance matrix, normals by its inverse-transpose followed by
///    normalization.  Colors / UVs / texture pointers are gathered with the same
///    rules as `Renderer::render_pipeline()`.
/// 2. **Aperture rectangle hierarchy.**  A binary rectangular tree is built over
///    the `Ns x Nt` aperture cells.  For every source triangle the tree is
///    walked top-down; a conservative triangle-vs-block test decides whether
///    a whole block is excluded or traversed further.  Each candidate check is
///    counted.  Blocks whose homogeneous `w = lambda` can cross zero, or whose
///    rational projection has no bounded corner envelope, are always kept.
/// 3. **Per-candidate-aperture submission.**  A leaf reached through the
///    conservative ancestors is a candidate single aperture: the original
///    `clip_triangle_near_plane()` clipper runs on the custom homogeneous
///    mapping (`w = lambda`, with the `[near, far]` lambda range encoded as
///    the OpenGL-style NDC depth), then the clipped triangles go through the
///    unchanged `Rasterizer::rasterize_triangle()` path (screen barycentrics,
///    attribute interpolation, bilinear texture sampling, ambient +
///    directional diffuse).  Each clipped submitted triangle is counted; the
///    clipper is also the authoritative guard for triangles whose w crosses
///    zero, so no raw-vertex bound can drop them.
///
/// No per-pixel ray caster is written here and no aperture is rendered as an
/// ordinary re-scanned camera: the ray family is encoded directly in the
/// per-aperture projective mapping.

#include <scimesh/renderer.h>
#include <scimesh/light_field.h>
#include <scimesh/clipping.h>
#include <scimesh/rasterizer.h>
#include <scimesh/normals.h>
#include <scimesh/math_utils.h>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/matrix_inverse.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace scimesh {

namespace {

// ---------------------------------------------------------------------------
//  Validation
// ---------------------------------------------------------------------------

bool lf_finite_vec(const Vec3 &v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

/// @brief Validate the world-space light-field camera and the lambda range.
/// @throws std::invalid_argument on any malformed / degenerate invariant.
void validate_light_field_camera(const LightFieldCamera &c) {
    if (!lf_finite_vec(c.E) || !lf_finite_vec(c.R) || !lf_finite_vec(c.T) ||
        !lf_finite_vec(c.O) || !lf_finite_vec(c.U) || !lf_finite_vec(c.V)) {
        throw std::invalid_argument(
            "LightFieldCamera: E, R, T, O, U, V must all be finite");
    }

    auto check_orthonormal_pair = [](const Vec3 &a, const Vec3 &b,
                                     const char *pair_name) {
        const float la = glm::length(a);
        const float lb = glm::length(b);
        // Inputs are documented as unit-orthogonal; a small tolerance absorbs
        // float construction (e.g. rotated axis pairs).
        if (std::fabs(la - 1.0f) > 1e-3f || std::fabs(lb - 1.0f) > 1e-3f ||
            std::fabs(glm::dot(a, b)) > 1e-3f) {
            throw std::invalid_argument(
                std::string("LightFieldCamera: axis pair (") + pair_name +
                ") must be unit-length and mutually orthogonal");
        }
    };
    check_orthonormal_pair(c.R, c.T, "R,T");
    check_orthonormal_pair(c.U, c.V, "U,V");

    if (c.Ns <= 0 || c.Nt <= 0 || c.W <= 0 || c.H <= 0) {
        throw std::invalid_argument(
            "LightFieldCamera: Ns, Nt, W, H must all be positive integers");
    }
    if (!(c.fw > 0.0f) || !(c.fh > 0.0f)) {
        throw std::invalid_argument(
            "LightFieldCamera: fw and fh must be positive");
    }
    if (!(c.s0 <= c.s1) || !(c.t0 <= c.t1)) {
        throw std::invalid_argument(
            "LightFieldCamera: aperture ranges must satisfy s0 <= s1 and "
            "t0 <= t1 (a degenerate point range s0 == s1 / t0 == t1 is "
            "allowed)");
    }
    if (!(c.near_lambda > 0.0f) || !(c.far_lambda > c.near_lambda)) {
        throw std::invalid_argument(
            "LightFieldCamera: near_lambda must be > 0 and far_lambda must "
            "be > near_lambda");
    }

    // n = cross(U, V); because U,V are orthonormal this is a unit vector.
    const Vec3 n = glm::cross(c.U, c.V);

    // dot(n, O - A(s,t)) is affine in (s,t), so its extrema over the
    // rectangle are at the four corners.  Require one common sign and a
    // magnitude of at least 1e-4 everywhere.
    float corner_value[4];
    int q = 0;
    const float ss[2] = {c.s0, c.s1};
    const float tt[2] = {c.t0, c.t1};
    for (int ai = 0; ai < 2; ++ai) {
        for (int bi = 0; bi < 2; ++bi) {
            const Vec3 A = c.E + ss[ai] * c.R + tt[bi] * c.T;
            corner_value[q++] = glm::dot(n, c.O - A);
        }
    }
    const bool positive = corner_value[0] > 0.0f;
    for (float v : corner_value) {
        if ((v > 0.0f) != positive || std::fabs(v) < 1e-4f) {
            throw std::invalid_argument(
                "LightFieldCamera: dot(cross(U,V), O - A) over the whole "
                "aperture rectangle must have one sign and absolute value "
                "at least 1e-4");
        }
    }
}

/// @brief Reject RenderOptions settings the light-field channel does not do.
void validate_light_field_options(const RenderOptions &o) {
    if (o.aa_samples != 1) {
        throw std::invalid_argument(
            "render_light_field: supersampling (aa_samples != 1) is not "
            "supported by the light-field channel");
    }
    if (o.wireframe) {
        throw std::invalid_argument(
            "render_light_field: wireframe overlay is not supported");
    }
    if (o.specular_color.a > 1e-6f || o.shininess != 0.0f) {
        throw std::invalid_argument(
            "render_light_field: specular highlights are not supported");
    }
    if (o.fog_enabled) {
        throw std::invalid_argument("render_light_field: fog is not supported");
    }
    if (o.ssao_enabled) {
        throw std::invalid_argument(
            "render_light_field: SSAO is not supported");
    }
    if (std::fabs(o.contrast - 1.0f) > 1e-6f) {
        throw std::invalid_argument(
            "render_light_field: contrast adjustment is not supported");
    }
    if (!o.clip_planes.empty()) {
        throw std::invalid_argument(
            "render_light_field: user clip planes are not supported; the "
            "camera's near_lambda/far_lambda define the ray range");
    }
}

// ---------------------------------------------------------------------------
//  Prepared world geometry
// ---------------------------------------------------------------------------

/// @brief One source triangle with all attributes in the shading frame.
///
/// Positions are world space.  `nrmF` holds the smooth per-vertex normals
/// transformed into the orthonormal focal-plane frame `(U, V, n)` (so the
/// reused rasterizer's dot products with likewise transformed light
/// directions are exact world-space diffuse terms); `flat_nrm_f` is the
/// single face normal used for `ShadingMode::FLAT`.
struct LfSourceTri {
    int source_order = 0;        ///< Global (mesh order, triangle order) id.
    const Image *texture = nullptr;
    Vec3 pos[3] = {Vec3(0.0f), Vec3(0.0f), Vec3(0.0f)};
    Color col[3];
    Vec3 nrm_f[3] = {Vec3(0.0f), Vec3(0.0f), Vec3(1.0f)};
    Vec3 flat_nrm_f = Vec3(0.0f, 0.0f, 1.0f);
    Vec2 uv[3] = {Vec2(0.0f), Vec2(0.0f), Vec2(0.0f)};
};

// ---------------------------------------------------------------------------
//  Per-aperture projection geometry
// ---------------------------------------------------------------------------

struct LfViewGeom {
    Vec3 A = Vec3(0.0f);             ///< Aperture center (world).
    glm::mat3 minv = glm::mat3(1.0f); ///< World-delta -> q coordinates.
    float depth_a = 1.0f;            ///< clip.z = depth_a * lambda + depth_b
    float depth_b = 0.0f;
};

struct LfProjected {
    Vec4 clip;
    float sx = 0.0f;
    float sy = 0.0f;
    float depth = 1.0f;  ///< NDC z encoding lambda ordering.
    float lambda = 0.0f; ///< Homogeneous w / ray parameter.
};

/// @brief Custom projective mapping for one aperture.
///
/// With `ex = (fw/2) U`, `ey = (fh/2) V`, `ez = O - A` and
/// `M = [ex ey ez]` (columns), `q = M^{-1}(P - A)` has
/// `q = (lambda*nx, lambda*ny, lambda)` for the pixel NDC coordinates
/// `(nx, ny)` of the ray through `B`.  Hence `clip.w = q.z = lambda` — the
/// inverse-w used by clipping and interpolation is exactly the ray
/// parameter.  `clip.z` maps `[near_lambda, far_lambda]` linearly in
/// `1/lambda` onto NDC `[-1, 1]` (the same hyperbolic mapping a
/// perspective projection uses), so the stock near-plane clipper
/// (`z + w >= 0`) keeps exactly `lambda >= near_lambda` and the depth
/// buffer orders by lambda.
LfProjected lf_project(const LfViewGeom &g, int width, int height,
                       const Vec3 &p) {
    const Vec3 q = g.minv * (p - g.A);
    const float lambda = q.z;
    const Vec4 clip(q.x, q.y, g.depth_a * q.z + g.depth_b, q.z);
    const Vec3 ndc = perspective_divide(clip);
    float sx = 0.0f, sy = 0.0f, sz = 1.0f;
    ndc_to_screen(ndc, width, height, sx, sy, sz);
    return {clip, sx, sy, sz, lambda};
}

// ---------------------------------------------------------------------------
//  Aperture rectangle hierarchy
// ---------------------------------------------------------------------------

struct LfNode {
    int i0 = 0, i1 = 0; ///< Cell column range [i0, i1).
    int j0 = 0, j1 = 0; ///< Cell row range [j0, j1).
    float s_lo = 0.0f, s_hi = 0.0f; ///< Cell-union parameter rectangle.
    float t_lo = 0.0f, t_hi = 0.0f;
    int child[2] = {-1, -1};
    bool leaf = false;
    int view_index = -1; ///< Leaf: j * Ns + i.
};

/// @brief The light-field frame: prepared geometry, hierarchy, per-view
///        rasterizers/images and the live counters.
struct LfFrame {
    const LightFieldCamera &cam;
    const RenderOptions &opt;
    Vec3 focal_n = Vec3(0.0f, 0.0f, 1.0f);

    std::vector<LfSourceTri> tris;
    std::vector<LfNode> nodes;
    int root = 0;

    std::vector<LfViewGeom> views_geom;
    std::vector<Rasterizer> rasterizers;
    std::vector<Image> images;

    LightFieldStats stats;
    Vec3 light_dir_f = Vec3(0.0f, 0.0f, 1.0f);

    LfFrame(const LightFieldCamera &c, const RenderOptions &o)
        : cam(c), opt(o), focal_n(glm::cross(c.U, c.V)) {}

    // -- hierarchy construction --------------------------------------------

    int build_node(int i0, int i1, int j0, int j1) {
        LfNode node;
        node.i0 = i0;
        node.i1 = i1;
        node.j0 = j0;
        node.j1 = j1;
        const float ds = (cam.s1 - cam.s0) / static_cast<float>(cam.Ns);
        const float dt = (cam.t1 - cam.t0) / static_cast<float>(cam.Nt);
        // The union of the cells in this node, which contains every cell
        // center (a conservative superset of the discrete apertures).
        node.s_lo = cam.s0 + static_cast<float>(i0) * ds;
        node.s_hi = cam.s0 + static_cast<float>(i1) * ds;
        node.t_lo = cam.t0 + static_cast<float>(j0) * dt;
        node.t_hi = cam.t0 + static_cast<float>(j1) * dt;

        const int id = static_cast<int>(nodes.size());
        nodes.push_back(node);

        const int wi = i1 - i0;
        const int hj = j1 - j0;
        if (wi == 1 && hj == 1) {
            nodes[id].leaf = true;
            nodes[id].view_index = j0 * cam.Ns + i0;
            return id;
        }

        // Binary rectangular split along the longer cell range.
        if (wi >= hj) {
            const int im = i0 + wi / 2;
            const int c0 = build_node(i0, im, j0, j1);
            const int c1 = build_node(im, i1, j0, j1);
            nodes[id].child[0] = c0;
            nodes[id].child[1] = c1;
        } else {
            const int jm = j0 + hj / 2;
            const int c0 = build_node(i0, i1, j0, jm);
            const int c1 = build_node(i0, i1, jm, j1);
            nodes[id].child[0] = c0;
            nodes[id].child[1] = c1;
        }
        return id;
    }

    // -- conservative candidate tests --------------------------------------

    /// @brief Project world point P for aperture A to screen pixels using the
    ///        same custom mapping as the leaf path (temporary basis; used only
    ///        for block-bound evaluation at rectangle corners).
    Vec2 corner_project(const Vec3 &A, const Vec3 &P) const {
        const Vec3 ex = (cam.fw * 0.5f) * cam.U;
        const Vec3 ey = (cam.fh * 0.5f) * cam.V;
        const Vec3 ez = cam.O - A;
        glm::mat3 m;
        m[0] = ex;
        m[1] = ey;
        m[2] = ez;
        const Vec3 q = glm::inverse(m) * (P - A);
        // q.z is the ray parameter lambda; the caller guarantees it is not
        // zero at the evaluated corner.
        const float nx = q.x / q.z;
        const float ny = q.y / q.z;
        const float sx = (nx + 1.0f) * 0.5f * static_cast<float>(cam.W);
        const float sy = (1.0f - ny) * 0.5f * static_cast<float>(cam.H);
        return Vec2(sx, sy);
    }

    /// @brief Conservative triangle-vs-aperture-rectangle test.
    ///
    /// For a block whose apertures keep every triangle vertex on the kept
    /// side of the lambda near bound (checked at the four rectangle corners;
    /// both `lambda = dot(n,P-A)/dot(n,O-A)` and the near comparison are
    /// affine in the aperture parameters because camera validation fixes the
    /// sign of `dot(n,O-A)` over the whole aperture rectangle), the
    /// projection is continuous with w = lambda > 0 over the triangle, and
    /// each vertex's screen coordinate is a fractional-linear function of
    /// the aperture parameters whose extrema over the rectangle are attained
    /// at the corners.  The corner envelopes of the three vertices therefore
    /// bound the triangle's screen footprint for every aperture in the block;
    /// the block is excluded only when that envelope cannot touch the image
    /// (a 2-pixel margin absorbs rounding and rasterizer coverage).
    ///
    /// If the triangle can cross the near / homogeneous-w = 0 plane for some
    /// aperture of the block, the raw vertex envelope no longer bounds the
    /// *clipped* footprint (the clipper invents intersection vertices whose
    /// projections can lie far outside the raw envelope).  Such a block is
    /// always kept and traversed further — corner cameras must never delete a
    /// triangle that is only visible after clipping.
    bool block_candidate(const LfNode &node, const LfSourceTri &tri) const {
        const float ss[2] = {node.s_lo, node.s_hi};
        const float tt[2] = {node.t_lo, node.t_hi};

        float env_min_x = 1e30f, env_max_x = -1e30f;
        float env_min_y = 1e30f, env_max_y = -1e30f;

        for (int k = 0; k < 3; ++k) {
            const Vec3 &p = tri.pos[k];
            bool h_pos = false, h_neg = false;
            float h_corner[4];
            int q = 0;
            for (int ai = 0; ai < 2; ++ai) {
                for (int bi = 0; bi < 2; ++bi) {
                    const Vec3 A = cam.E + ss[ai] * cam.R + tt[bi] * cam.T;
                    const float h = glm::dot(focal_n, p - A);
                    h_corner[q++] = h;
                    if (h > 0.0f) h_pos = true;
                    if (h < 0.0f) h_neg = true;

                    // Clipping-complexity escape: lambda = h / d_A with
                    // d_A = dot(n, O - A) bounded away from zero and of fixed
                    // sign over the aperture rectangle (camera validation).
                    const float d_a = glm::dot(focal_n, cam.O - A);
                    const float lam = h / d_a;
                    if (!std::isfinite(lam) || lam < cam.near_lambda + 1e-3f) {
                        return true;
                    }
                }
            }
            // w = lambda crosses zero inside the block for this vertex's
            // projection singularity (defensive; the lambda escape above
            // already covers near-side crossings).
            if (h_pos && h_neg) return true;
            for (float h : h_corner) {
                if (std::fabs(h) < 1e-9f) return true;
            }

            for (int ai = 0; ai < 2; ++ai) {
                for (int bi = 0; bi < 2; ++bi) {
                    const Vec3 A = cam.E + ss[ai] * cam.R + tt[bi] * cam.T;
                    const Vec2 sp = corner_project(A, p);
                    env_min_x = std::min(env_min_x, sp.x);
                    env_max_x = std::max(env_max_x, sp.x);
                    env_min_y = std::min(env_min_y, sp.y);
                    env_max_y = std::max(env_max_y, sp.y);
                }
            }
        }

        const float margin = 2.0f;
        return env_max_x >= -margin && env_min_x <= static_cast<float>(cam.W) + margin &&
               env_max_y >= -margin && env_min_y <= static_cast<float>(cam.H) + margin;
    }

    /// @brief Exact per-leaf evaluation is done by the original near-plane
    /// clipper inside submit_to_view(): a triangle whose homogeneous w =
    /// lambda crosses zero must not be rejected by a raw-vertex screen bound
    /// (its behind-eye vertices project to infinity and can move the raw
    /// AABB away from the image even though the clipped piece is visible).

    // -- submission to the original raster path ----------------------------

    void submit_to_view(int view_index, const LfSourceTri &tri) {
        const LfViewGeom &g = views_geom[view_index];
        Rasterizer &rast = rasterizers[view_index];
        Image &out = images[view_index];

        ClipVertex cv[3];
        for (int k = 0; k < 3; ++k) {
            const LfProjected pr = lf_project(g, cam.W, cam.H, tri.pos[k]);
            cv[k].position = pr.clip;
            cv[k].color = tri.col[k];
            cv[k].normal = tri.nrm_f[k];
            cv[k].uv = tri.uv[k];
        }

        std::vector<ClipVertex> clipped_vertices;
        std::vector<Triangle> clipped_triangles;
        const int num_clipped = clip_triangle_near_plane(
            cv[0], cv[1], cv[2], clipped_vertices, clipped_triangles);
        if (num_clipped == 0 || clipped_triangles.empty()) return;

        rast.active_texture = const_cast<Image *>(tri.texture);
        const bool smooth = (opt.shading == ShadingMode::SMOOTH);

        for (const Triangle &ct : clipped_triangles) {
            const ClipVertex &a = clipped_vertices[ct.v0];
            const ClipVertex &b = clipped_vertices[ct.v1];
            const ClipVertex &c = clipped_vertices[ct.v2];

            const Vec3 ndc_a = perspective_divide(a.position);
            const Vec3 ndc_b = perspective_divide(b.position);
            const Vec3 ndc_c = perspective_divide(c.position);
            float ax, ay, az, bx, by, bz, cx, cy, cz;
            ndc_to_screen(ndc_a, cam.W, cam.H, ax, ay, az);
            ndc_to_screen(ndc_b, cam.W, cam.H, bx, by, bz);
            ndc_to_screen(ndc_c, cam.W, cam.H, cx, cy, cz);

            // Flat shading uses the single world face normal (transformed
            // into the focal frame), exactly like render_pipeline() uses the
            // view-space face normal for every clipped piece.
            const Vec3 &na = smooth ? a.normal : tri.flat_nrm_f;
            const Vec3 &nb = smooth ? b.normal : tri.flat_nrm_f;
            const Vec3 &nc = smooth ? c.normal : tri.flat_nrm_f;

            rast.rasterize_triangle(
                Vec3(ax, ay, az), a.color, na, a.uv,
                Vec3(bx, by, bz), b.color, nb, b.uv,
                Vec3(cx, cy, cz), c.color, nc, c.uv,
                /*backface_culling=*/false,
                smooth,
                light_dir_f,
                /*wireframe=*/false,
                Color(0.0f, 0.0f, 0.0f, 1.0f),
                out);

            ++stats.raster_submissions;
        }
    }

    void visit(int node_id, const LfSourceTri &tri) {
        ++stats.aperture_tests;  // one candidate check per rectangle/leaf
        const LfNode &node = nodes[node_id];
        if (node.leaf) {
            // Reached through conservative ancestor block tests: this is a
            // candidate single aperture.  Run the original clipping path;
            // only the resulting clipped triangles are submitted.
            submit_to_view(node.view_index, tri);
            return;
        }
        if (!block_candidate(node, tri)) return;
        visit(node.child[0], tri);
        visit(node.child[1], tri);
    }

    // -- frame setup and entry ---------------------------------------------

    void prepare_views() {
        const int count = cam.Ns * cam.Nt;
        views_geom.resize(count);
        rasterizers.reserve(count);
        images.reserve(count);

        const float ad = (cam.far_lambda + cam.near_lambda) /
                          (cam.far_lambda - cam.near_lambda);
        const float bd = -2.0f * cam.near_lambda * cam.far_lambda /
                         (cam.far_lambda - cam.near_lambda);

        for (int j = 0; j < cam.Nt; ++j) {
            for (int i = 0; i < cam.Ns; ++i) {
                const int idx = j * cam.Ns + i;
                const Vec3 A = light_field_aperture_center(cam, i, j);
                LfViewGeom &g = views_geom[idx];
                g.A = A;
                g.depth_a = ad;
                g.depth_b = bd;
                const Vec3 ex = (cam.fw * 0.5f) * cam.U;
                const Vec3 ey = (cam.fh * 0.5f) * cam.V;
                const Vec3 ez = cam.O - A;
                glm::mat3 m;
                m[0] = ex;
                m[1] = ey;
                m[2] = ez;
                g.minv = glm::inverse(m);

                images.emplace_back(cam.W, cam.H);
                images.back().clear_float(opt.background_color.r,
                                          opt.background_color.g,
                                          opt.background_color.b,
                                          opt.background_color.a);

                rasterizers.emplace_back(cam.W, cam.H);
                Rasterizer &rast = rasterizers.back();
                rast.clear(1.0f);
                rast.ambient = opt.ambient;
                rast.contrast = 1.0f;
                rast.specular_color = Color(0.0f, 0.0f, 0.0f, 0.0f);
                rast.shininess = 0.0f;
                rast.fog_enabled = false;
                rast.ssao_enabled = false;
                rast.set_blend_mode(false);

                // Lights live in the same orthonormal focal frame as the
                // normals passed to the rasterizer; dots are therefore the
                // exact world-space diffuse terms.
                rast.lights = opt.lights;
                for (Light &l : rast.lights) {
                    const Vec3 ld = glm::normalize(l.position);
                    l.position = Vec3(glm::dot(ld, cam.U),
                                      glm::dot(ld, cam.V),
                                      glm::dot(ld, focal_n));
                }
            }
        }

        if (!rasterizers.empty() && !rasterizers[0].lights.empty()) {
            light_dir_f = rasterizers[0].lights[0].position;
        } else {
            // No explicit lights: the channel still applies ambient through
            // shade_pixel_multi; supply the default +Z-world directional
            // light expressed in the focal frame (the main pipeline's
            // empty-light fallback direction is (0,0,1) in its view space).
            Light def;
            def.position = Vec3(glm::dot(Vec3(0.0f, 0.0f, 1.0f), cam.U),
                                glm::dot(Vec3(0.0f, 0.0f, 1.0f), cam.V),
                                glm::dot(Vec3(0.0f, 0.0f, 1.0f), focal_n));
            def.color = Color(1.0f, 1.0f, 1.0f, 1.0f);
            def.intensity = 1.0f;
            def.is_directional = true;
            for (Rasterizer &rast : rasterizers) rast.lights.push_back(def);
            light_dir_f = def.position;
        }
    }

    LightFieldResult run(const Scene &scene) {
        validate_light_field_camera(cam);
        validate_light_field_options(opt);

        if (!scene.lines.empty() || !scene.texts.empty()) {
            throw std::invalid_argument(
                "render_light_field: Scene line and text layers are not "
                "supported by the light-field channel");
        }

        // ---- Stage 1: prepare all instance world geometry once ----------
        std::vector<Vec3> computed_normals;
        int source_order = 0;
        for (size_t ni = 0; ni < scene.meshes.size(); ++ni) {
            const Mesh &mesh = scene.meshes[ni];
            if (mesh.empty()) continue;
            if (!mesh.is_valid()) {
                throw std::invalid_argument(
                    "render_light_field: mesh " + std::to_string(ni) +
                    " failed validation");
            }
            if (mesh.is_transparent()) {
                throw std::invalid_argument(
                    "render_light_field: only opaque double-sided triangles "
                    "are supported (transparent colors / textures / flags "
                    "are not)");
            }

            const Mat4 &model = scene.transform(ni);
            const glm::mat3 normal_matrix =
                glm::inverse(glm::transpose(glm::mat3(model)));

            const std::vector<Vec3> *normals_ptr;
            if (mesh.has_normals()) {
                normals_ptr = &mesh.normals;
            } else {
                compute_vertex_normals(mesh, computed_normals);
                normals_ptr = &computed_normals;
            }

            const bool has_tex = mesh.has_uvs() && mesh.has_texture();

            for (int ti = 0; ti < static_cast<int>(mesh.triangles.size()); ++ti) {
                const Triangle &tr = mesh.triangles[ti];
                LfSourceTri st;
                st.source_order = source_order++;
                st.texture = has_tex ? &mesh.texture : nullptr;

                const uint32_t idx[3] = {tr.v0, tr.v1, tr.v2};
                for (int k = 0; k < 3; ++k) {
                    const uint32_t vi = idx[k];
                    st.pos[k] = transform_point(model, mesh.vertices[vi]);

                    Vec3 nw = normal_matrix * (*normals_ptr)[vi];
                    const float nl = glm::length(nw);
                    if (nl > 1e-12f) nw /= nl;
                    else nw = Vec3(0.0f, 0.0f, 1.0f);
                    st.nrm_f[k] = Vec3(glm::dot(nw, cam.U),
                                       glm::dot(nw, cam.V),
                                       glm::dot(nw, focal_n));

                    if (mesh.has_face_colors()) {
                        st.col[k] = mesh.face_colors[ti];
                    } else if (mesh.has_colors()) {
                        st.col[k] = mesh.colors[vi];
                    } else {
                        st.col[k] = opt.default_color;
                    }
                    st.uv[k] = mesh.has_uvs() ? mesh.uvs[vi] : Vec2(0.0f, 0.0f);
                }

                const Vec3 face_world = compute_face_normal(
                    st.pos[0], st.pos[1], st.pos[2]);
                st.flat_nrm_f = Vec3(glm::dot(face_world, cam.U),
                                     glm::dot(face_world, cam.V),
                                     glm::dot(face_world, focal_n));

                tris.push_back(std::move(st));
                ++stats.transformed_triangles;
            }
        }

        // ---- Stage 2/3: hierarchy + traversal -----------------------------
        root = build_node(0, cam.Ns, 0, cam.Nt);
        prepare_views();

        for (const LfSourceTri &tri : tris) {
            visit(root, tri);
        }

        // ---- Mean image: for each pixel/channel, arithmetic mean over all
        //      sub-view bytes, rounded to the nearest byte -----------------
        LightFieldResult result;
        result.Ns = cam.Ns;
        result.Nt = cam.Nt;
        result.W = cam.W;
        result.H = cam.H;
        result.stats = stats;
        result.views = std::move(images);

        const size_t pixel_channels =
            static_cast<size_t>(cam.W) * static_cast<size_t>(cam.H) * 4u;
        std::vector<uint64_t> pixel_sums(pixel_channels, 0);
        for (const Image &v : result.views) {
            for (size_t p = 0; p < pixel_channels; ++p) {
                pixel_sums[p] += v.pixels[p];
            }
        }
        Image mean(cam.W, cam.H);
        const double view_count = static_cast<double>(result.views.size());
        for (size_t p = 0; p < pixel_channels; ++p) {
            mean.pixels[p] = static_cast<uint8_t>(
                std::lround(static_cast<double>(pixel_sums[p]) / view_count));
        }
        result.mean = std::move(mean);
        return result;
    }
};

} // anonymous namespace

LightFieldResult Renderer::render_light_field(const Scene &scene,
                                              const LightFieldCamera &camera,
                                              const RenderOptions &options) {
    LfFrame frame(camera, options);
    return frame.run(scene);
}

} // namespace scimesh
