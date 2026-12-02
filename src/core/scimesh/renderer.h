/// @file renderer.h
/// @brief The Renderer — the main entry point for drawing meshes to images.
///
/// The `Renderer` class takes meshes, a camera, and render options and
/// produces a 2D image.  This is the primary API surface for C++ users.

#pragma once

#include <scimesh/mesh.h>
#include <scimesh/scene.h>
#include <scimesh/camera.h>
#include <scimesh/render_options.h>
#include <scimesh/image.h>
#include <scimesh/light_field.h>

namespace scimesh {

/// @brief The main rendering engine.
///
/// ## Overview
///
/// The `Renderer` produces 2D images from 3D geometry using a software
/// rasterization pipeline:
///
/// 1. **Vertex processing**: transform vertices through the
///    model→view→projection pipeline.
/// 2. **Clipping**: discard or clip triangles outside the view frustum
///    and clip planes.
/// 3. **Rasterization**: convert triangles to pixel fragments, computing
///    color, depth, and lighting per pixel.
/// 4. **Post-processing**: apply anti-aliasing, SSAO, fog, and contrast.
///
/// ## Basic usage
///
/// @code{.cpp}
/// #include <scimesh/core/renderer.h>
///
/// Mesh mesh = scimesh::generate_sphere({0,0,0}, 1.0f, 32,
///                                       Color(0.2f, 0.5f, 0.8f));
/// Camera cam = camera_fit_mesh(mesh, {0,0,1}, {0,1,0}, 45.0f);
/// RenderOptions opts;
/// opts.width = 800;
/// opts.height = 600;
///
/// Renderer renderer;
/// Image result = renderer.render_mesh(mesh, cam, opts);
/// result.write_png("sphere.png");
/// @endcode
///
/// ## Rendering multiple meshes
///
/// For multiple meshes, use a `Scene`:
///
/// @code{.cpp}
/// Scene scene;
/// scene.meshes.push_back(sphere1);
/// scene.meshes.push_back(cube1);
/// Image result = renderer.render_scene(scene, cam, opts);
/// @endcode
///
/// ## Raw rendering (no mesh needed)
///
/// For programmatic point clouds or triangle soups:
///
/// @code{.cpp}
/// // Render 100 random points as a point cloud
/// std::vector<Vec3> positions = /* ... */;
/// std::vector<Color> colors = /* ... */;
/// Image result = renderer.render_points_raw(positions, colors,
///                                            0.02f, cam, opts);
/// @endcode
///
/// @see Mesh, Scene, Camera, RenderOptions, Image, Rasterizer
class Renderer {
public:
    /// @brief Render a single mesh to an image.
    ///
    /// @param mesh    The mesh to render.
    /// @param camera  The camera defining the viewpoint.
    /// @param options Rendering settings (size, lighting, etc.).
    /// @return The rendered image.
    ///
    /// @see render_scene(), render_triangles_raw(), render_points_raw()
    Image render_mesh(const Mesh &mesh, const Camera &camera, const RenderOptions &options);

    /// @brief Render a scene (collection of meshes) to an image.
    ///
    /// All meshes are drawn into the same image in the order they appear
    /// in the scene.  Later meshes are drawn on top of earlier ones.  Line
    /// layers (Scene::add_lines()) and text layers (Scene::add_texts()) of the
    /// scene are drawn after the meshes, in that order.
    ///
    /// @param scene   The scene containing one or more meshes.
    /// @param camera  The camera.
    /// @param options Rendering settings.
    /// @return The rendered image.
    ///
    /// @par Example
    /// @code{.cpp}
    /// Scene scene;
    /// scene.meshes.push_back(background_plane);
    /// scene.meshes.push_back(main_object);
    /// Image result = renderer.render_scene(scene, cam, opts);
    /// @endcode
    ///
    /// @see render_mesh(), Scene
    Image render_scene(const Scene &scene, const Camera &camera, const RenderOptions &options);

    /// @brief Render a light field: one sub-view per aperture-grid cell plus
    ///        the byte-wise mean image and real work counters.
    ///
    /// The camera (`LightFieldCamera`) is described entirely in world
    /// coordinates: aperture centers `A = E + sR + tT` on the aperture
    /// rectangle and a possibly non-parallel focal plane `O + aU + bV` with
    /// physical size `fw × fh`.  Each pixel of sub-view `(i, j)` follows the
    /// exact ray `A + lambda * (B - A)` through its focal-plane point `B`;
    /// the per-aperture projection is a custom homogeneous mapping whose
    /// `w` is the ray parameter `lambda`, so the original triangle clipper,
    /// perspective attribute flow, texture sampling and diffuse rasterizer
    /// are reused unchanged (no per-pixel ray caster, no per-aperture scene
    /// re-scan through an ordinary camera).
    ///
    /// All instance world geometry (positions and inverse-transpose
    /// normals) is prepared once; a rectangular hierarchy over the aperture
    /// grid then drives conservative triangle/block candidate tests, and only
    /// candidate leaf apertures submit clipped triangles to the shared
    /// rasterizer path.  The returned @ref LightFieldResult owns all view
    /// images independently.
    ///
    /// The channel supports opaque double-sided triangles with face/vertex
    /// colors, textures, smooth/flat normals, directional diffuse and
    /// ambient.  Text/line layers, transparent geometry, fog, SSAO,
    /// specular, contrast != 1, wireframe, supersampling and user clip planes
    /// are not enabled; requesting a non-default unsupported setting (or a
    /// scene containing those layers/geometry) throws `std::invalid_argument`.
    /// The ordinary `render_scene()` path is unaffected.
    ///
    /// @param scene   The scene whose meshes and instance transforms supply
    ///                the geometry (line/text layers are rejected).
    /// @param camera  The world-space light-field camera description.
    /// @param options Shading/lighting/background settings (size and
    ///                near/far of the ordinary camera are ignored; the sub-view
    ///                size and `lambda` range come from `camera`).
    /// @return The views in `j * Ns + i` order, the rounded mean image and
    ///         the `transformed_triangles` / `aperture_tests` /
    ///         `raster_submissions` counters.
    /// @throws std::invalid_argument if the camera or options are invalid or
    ///         use an unsupported feature.
    ///
    /// @see LightFieldCamera, LightFieldResult, LightFieldStats
    LightFieldResult render_light_field(const Scene &scene,
                                        const LightFieldCamera &camera,
                                        const RenderOptions &options);

    /// @brief Render raw triangles (no Mesh wrapper) to an image.
    ///
    /// Each consecutive triplet of positions forms a triangle.
    /// `positions.size()` must be a multiple of 3, and `colors` must have
    /// the same number of elements.
    ///
    /// @param positions Flat array of vertex positions (3 per triangle).
    /// @param colors    Per-vertex colors (same size as `positions`).
    /// @param camera    The camera.
    /// @param options   Rendering settings.
    /// @return The rendered image.
    ///
    /// @see render_points_raw(), render_mesh()
    Image render_triangles_raw(const std::vector<Vec3> &positions,
                                const std::vector<Color> &colors,
                                const Camera &camera,
                                const RenderOptions &options);

    /// @brief Render a point cloud (spheres at each position) to an image.
    ///
    /// Each point is drawn as a small filled circle of the given radius
    /// (in screen-space pixels).  Points are depth-tested against each other
    /// and against previously drawn geometry.
    ///
    /// Note: `options.clip_planes` are not applied to point clouds.
    ///
    /// @param positions Point positions in world space.
    /// @param colors    Per-point colors (same size as `positions`).
    /// @param radius    Screen-space radius of each point in pixels.
    /// @param camera    The camera.
    /// @param options   Rendering settings.
    /// @return The rendered image.
    ///
    /// @par Example
    /// @code{.cpp}
    /// std::vector<Vec3> pts = {{0,0,0}, {1,0,0}, {0,1,0}};
    /// std::vector<Color> cols = {Color(1,0,0), Color(0,1,0), Color(0,0,1)};
    /// Image result = renderer.render_points_raw(pts, cols, 3.0f, cam, opts);
    /// @endcode
    ///
    /// @see render_triangles_raw(), render_mesh()
    Image render_points_raw(const std::vector<Vec3> &positions,
                            const std::vector<Color> &colors,
                            float radius,
                            const Camera &camera,
                            const RenderOptions &options);

    /// @brief Render line segments with a screen-space width to an image.
    ///
    /// Each (from, to) pair is drawn as a line of `width` pixels, optionally
    /// shaded (usually not: lines are drawn flat, like hardware lines).  Lines
    /// are depth-tested against each other and against previously drawn
    /// geometry, and they are clipped against the near plane and the user
    /// clip planes of `options`.
    ///
    /// This is the raw counterpart of adding a LineLayer to a Scene: use it for
    /// standalone line/edge images, and Scene::add_lines() to combine lines
    /// with meshes.
    ///
    /// @param from      Segment start points in world space.
    /// @param to        Segment end points in world space (same size as `from`).
    /// @param colors    Per-segment colors (same size as `from`).
    /// @param width     Line width in output pixels.
    /// @param camera    The camera.
    /// @param options   Rendering settings (size, background, clip planes, ...).
    /// @return The rendered image.
    ///
    /// @par Example
    /// @code{.cpp}
    /// std::vector<Vec3> from = {{-1,0,0}, {0,-1,0}};
    /// std::vector<Vec3> to   = {{1,0,0},  {0,1,0}};
    /// std::vector<Color> cols = {Color(1,0,0), Color(0,0,1)};
    /// Image result = renderer.render_lines_raw(from, to, cols, 2.0f, cam, opts);
    /// @endcode
    ///
    /// @see render_points_raw(), Scene::add_lines(), LineLayer
    Image render_lines_raw(const std::vector<Vec3> &from,
                           const std::vector<Vec3> &to,
                           const std::vector<Color> &colors,
                           float width,
                           const Camera &camera,
                           const RenderOptions &options);

private:
    /// @brief Internal pipeline: transforms, clips, and rasterizes meshes.
    ///
    /// Each node's placement transform is applied as a model matrix before
    /// the view transform.  Line layers (`line_nodes`) are drawn in the same
    /// pass, after the meshes and against the same depth buffer, followed by
    /// the text layers (`text_nodes`), which optionally use that depth buffer
    /// to hide labels sitting behind the rendered geometry.
    void render_pipeline(const std::vector<SceneNodeRef> &nodes,
                         const std::vector<LineNodeRef> &line_nodes,
                         const std::vector<TextNodeRef> &text_nodes,
                         const Camera &camera,
                         const RenderOptions &options,
                         Image &output);
};

} // namespace scimesh
