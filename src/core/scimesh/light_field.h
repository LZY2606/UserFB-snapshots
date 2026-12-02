/// @file light_field.h
/// @brief Light-field camera and the result of a light-field render.
///
/// A @ref LightFieldCamera describes a whole array of sub-aperture views in
/// **world coordinates**.  Unlike a ordinary @ref Camera, which has one center
/// of projection and one image plane perpendicular to its view axis, a light
/// field has:
///
/// - an **aperture plane** carrying an `Ns × Nt` grid of aperture centers
///   `A = E + s*R + t*T` inside the rectangle `[s0,s1] × [t0,t1]`;
/// - a **focal (focus) plane** with center `O` and orthonormal axes `U`, `V`,
///   physical width `fw` and height `fh`.
///
/// The two planes are allowed to be non-parallel.  Every sub-view has size
/// `W × H`; pixel `(x, y)` (top-left origin, y down) looks along the ray
///
/// @code
/// B = O + ((x + 0.5)/W - 0.5) * fw * U
///       + (0.5 - (y + 0.5)/H) * fh * V
/// ray: P(lambda) = A + lambda * (B - A)
/// @endcode
///
/// and only surfaces with `near <= lambda <= far` are kept.  `lambda` is the
/// parameter of *this* ray family (the homogeneous `w` of the custom
/// projection), not a world distance and not the depth of the central camera.
///
/// @see Renderer::render_light_field(), LightFieldResult, LightFieldStats

#pragma once

#include <scimesh/types.h>
#include <scimesh/image.h>

#include <cstddef>
#include <vector>

namespace scimesh {

// ---------------------------------------------------------------------------
//  LightFieldCamera
// ---------------------------------------------------------------------------

/// @brief World-space description of a light-field capture array.
///
/// All vectors are in world space.  The two axis pairs `(R, T)` and `(U, V)`
/// must each be orthonormal (unit length and mutually perpendicular); the
/// aperture rectangle may degenerate to a point (`s0 == s1` and/or
/// `t0 == t1`), in which case every grid cell center coincides and all
/// sub-views are identical.
///
/// The invariant that makes the custom projection well defined for every
/// aperture is
///
/// @code
/// n = cross(U, V)
/// dot(n, O - A)  has the same sign for every A in the aperture rectangle
///                and |dot(n, O - A)| >= 1e-4
/// @endcode
///
/// Violating any of these conditions makes
/// `Renderer::render_light_field()` throw `std::invalid_argument`.
struct LightFieldCamera {
    /// @name Aperture plane (world coordinates)
    /// @{

    /// @brief Origin (center) of the aperture parameter rectangle.
    Vec3 E = Vec3(0.0f, 0.0f, 3.0f);

    /// @brief Unit axis along the aperture `s` coordinate (columns of the grid).
    Vec3 R = Vec3(1.0f, 0.0f, 0.0f);

    /// @brief Unit axis along the aperture `t` coordinate (rows of the grid).
    Vec3 T = Vec3(0.0f, 1.0f, 0.0f);

    /// @brief Aperture rectangle range along @ref R (may have `s0 == s1`).
    float s0 = -1.0f;
    /// @brief Aperture rectangle range along @ref R.
    float s1 = 1.0f;
    /// @brief Aperture rectangle range along @ref T (may have `t0 == t1`).
    float t0 = -1.0f;
    /// @brief Aperture rectangle range along @ref T.
    float t1 = 1.0f;

    /// @brief Number of equal-area cells along `s` (positive).
    int Ns = 4;
    /// @brief Number of equal-area cells along `t` (positive).
    int Nt = 4;

    /// @}

    /// @name Focal (focus) plane (world coordinates)
    /// @{

    /// @brief Center of the focal plane.
    Vec3 O = Vec3(0.0f, 0.0f, 0.0f);

    /// @brief Unit focal-plane axis mapped to increasing pixel x (right).
    Vec3 U = Vec3(1.0f, 0.0f, 0.0f);

    /// @brief Unit focal-plane axis mapped to increasing image-up.
    ///
    /// Pixel rows grow downward, so the `V` coefficient in the pixel-to-plane
    /// formula is `0.5 - (y + 0.5)/H`.
    Vec3 V = Vec3(0.0f, 1.0f, 0.0f);

    /// @brief Physical focal-plane width along @ref U (must be positive).
    float fw = 2.0f;

    /// @brief Physical focal-plane height along @ref V (must be positive).
    float fh = 2.0f;

    /// @}

    /// @name Sub-view image size and ray parameter range
    /// @{

    /// @brief Width in pixels of every sub-view (positive).
    int W = 64;

    /// @brief Height in pixels of every sub-view (positive).
    int H = 64;

    /// @brief Minimum retained ray parameter `lambda` (must be `> 0`).
    float near_lambda = 0.1f;

    /// @brief Maximum retained ray parameter `lambda` (must be `> near_lambda`).
    float far_lambda = 10000.0f;

    /// @}
};

/// @brief The aperture center of grid cell `(i, j)`.
///
/// Cells are equal-area: the `s` step is `(s1 - s0) / Ns` and cell `i` is
/// centered at `s0 + (i + 0.5) * (s1 - s0) / Ns` (and analogously for `t`).
/// When the range degenerates the step is zero and every center is the same
/// point.
///
/// @param cam The light-field camera.
/// @param i   Column index in `[0, Ns)`.
/// @param j   Row index in `[0, Nt)`.
/// @return The world-space aperture center `A`.
inline Vec3 light_field_aperture_center(const LightFieldCamera &cam, int i, int j) {
    const float ds = (cam.s1 - cam.s0) / static_cast<float>(cam.Ns);
    const float dt = (cam.t1 - cam.t0) / static_cast<float>(cam.Nt);
    const float s = cam.s0 + (static_cast<float>(i) + 0.5f) * ds;
    const float t = cam.t0 + (static_cast<float>(j) + 0.5f) * dt;
    return cam.E + s * cam.R + t * cam.T;
}

/// @brief The focal-plane point `B` seen by pixel `(x, y)` of every sub-view.
///
/// This is the exact inverse of the pixel grid mapping used by
/// `Renderer::render_light_field()`: the ray of pixel `(x, y)` of aperture
/// `A` is `A + lambda * (B - A)`.  Coordinates are floats; the renderer's
/// internal projection and the test oracle use the same formula.
///
/// @param cam The light-field camera.
/// @param x   Pixel column in `[0, W)`.
/// @param y   Pixel row in `[0, H)`.
/// @return The world-space focal-plane point `B` at the pixel center.
inline Vec3 light_field_focal_point(const LightFieldCamera &cam, int x, int y) {
    const float su = (static_cast<float>(x) + 0.5f) / static_cast<float>(cam.W) - 0.5f;
    const float sv = 0.5f - (static_cast<float>(y) + 0.5f) / static_cast<float>(cam.H);
    return cam.O + su * cam.fw * cam.U + sv * cam.fh * cam.V;
}

// ---------------------------------------------------------------------------
//  LightFieldStats
// ---------------------------------------------------------------------------

/// @brief Real work counters of one `Renderer::render_light_field()` frame.
///
/// The counters are computed by the hierarchical aperture traversal and are
/// intended for performance diagnostics and for tests that verify the
/// rectangle hierarchy actually prunes instead of scanning every aperture.
struct LightFieldStats {
    /// @brief Number of source triangles whose world geometry was prepared.
    ///
    /// Every triangle of every non-empty scene mesh instance is transformed
    /// exactly once (instance positions and inverse-transpose normals); this
    /// is the total source-triangle count across all instances, regardless of
    /// how many apertures later reject it.
    size_t transformed_triangles = 0;

    /// @brief Number of candidate checks of one triangle against an aperture
    /// rectangle (internal hierarchy node) or against one single aperture
    /// (leaf).  Early rejections count too.
    size_t aperture_tests = 0;

    /// @brief Number of clipped triangles handed to the shared rasterizer
    /// path (one per clipped output triangle submitted at a candidate leaf
    /// aperture).
    size_t raster_submissions = 0;
};

// ---------------------------------------------------------------------------
//  LightFieldResult
// ---------------------------------------------------------------------------

/// @brief The complete output of a light-field render.
///
/// `views` is ordered as `views[j * Ns + i]` for aperture grid cell
/// `(i, j)`; every view is an independent @ref Image of size `W × H` RGBA8
/// that owns its pixels (later renders, scene mutations or destroying the
/// input scene never change a returned frame).  `mean` is the `W × H` image
/// whose channels are the arithmetic means of the corresponding bytes of all
/// sub-views, rounded to the nearest byte.
struct LightFieldResult {
    /// @brief `Ns * Nt` sub-view images, index `j * Ns + i`.
    std::vector<Image> views;

    /// @brief Per-channel rounded arithmetic mean of all sub-view bytes.
    Image mean;

    /// @brief The three real work counters of the frame.
    LightFieldStats stats;

    /// @brief Grid and image dimensions echoed from the camera.
    int Ns = 0;
    int Nt = 0;
    int W = 0;
    int H = 0;
};

} // namespace scimesh
