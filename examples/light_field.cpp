/// @file light_field.cpp
/// @brief Example: render a light field with a tilted focus plane and a
///        foreground occluder, then write the sub-view mosaic and the mean
///        image and print the real hierarchy work counters.
///
/// Build (from the repository root, after `bash task_support/build.sh`):
/// @code
/// c++ -std=c++17 -O2 -Isrc/core -Isrc/third_party -I. \
///     examples/light_field.cpp .task-build/*.o -o .task-build/light_field_example
/// .task-build/light_field_example examples
/// @endcode
///
/// The optional first argument is the output directory (defaults to the
/// current directory).  The program writes `light_field_mosaic.png`
/// (the Ns x Nt sub-view contact sheet) and `light_field_mean.ppm`
/// (the rounded per-channel mean of all sub-views).

#include <scimesh/renderer.h>
#include <scimesh/light_field.h>
#include <scimesh/image.h>
#include <scimesh/types.h>

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace scimesh;

namespace {

/// A small procedural texture: a checkerboard with bright landmark squares
/// and a dark border, so the fixed focus-plane content is easy to spot in
/// the mosaic.  Texture coordinates follow scimesh's image convention
/// (u = 0 left, v = 0 top).
Image make_focus_texture() {
    const int S = 48;
    Image tex(S, S);
    for (int y = 0; y < S; ++y) {
        for (int x = 0; x < S; ++x) {
            const int bx = x / 6;
            const int by = y / 6;
            uint8_t r = (bx + by) % 2 == 0 ? 236 : 70;
            uint8_t g = (bx + by) % 2 == 0 ? 232 : 150;
            uint8_t b = (bx + by) % 2 == 0 ? 220 : 170;
            // Dark frame.
            if (x < 2 || y < 2 || x >= S - 2 || y >= S - 2) {
                r = 20; g = 24; b = 32;
            }
            // Red and green landmark blocks (focus anchors).
            if (x >= 10 && x < 18 && y >= 10 && y < 18) { r = 220; g = 45; b = 45; }
            if (x >= 30 && x < 38 && y >= 30 && y < 38) { r = 40; g = 190; b = 70; }
            tex.set_pixel(x, y, r, g, b, 255);
        }
    }
    return tex;
}

/// Textured quad lying exactly on the (possibly tilted) focal plane.
Mesh make_focus_board(const LightFieldCamera &cam, const Image &tex) {
    Mesh mesh;
    const float hu = cam.fw * 0.5f;
    const float hv = cam.fh * 0.5f;
    auto point = [&](float a, float b) { return cam.O + a * cam.U + b * cam.V; };
    // Vertex order / UVs keep the texture's top-left (v = 0) at the top-left
    // of every sub-view (see src/core/scimesh/light_field.h).
    mesh.vertices = {point(-hu, -hv), point(hu, -hv),
                     point(hu, hv), point(-hu, hv)};
    mesh.triangles = {{0, 1, 2}, {0, 2, 3}};
    mesh.uvs = {Vec2(0.0f, 1.0f), Vec2(1.0f, 1.0f),
                Vec2(1.0f, 0.0f), Vec2(0.0f, 0.0f)};
    mesh.texture = tex;
    return mesh;
}

} // namespace

int main(int argc, char **argv) {
    const std::string out_dir = (argc > 1) ? argv[1] : ".";

    // ---- Light-field camera (all coordinates are world space) ------------
    LightFieldCamera cam;
    // Aperture array: 8x8 cell centers over a 2.4 x 2.4 rectangle on the
    // plane z = 3 (axes R = +X, T = +Y).
    cam.E = Vec3(0.0f, 0.0f, 3.0f);
    cam.R = Vec3(1.0f, 0.0f, 0.0f);
    cam.T = Vec3(0.0f, 1.0f, 0.0f);
    cam.s0 = -1.2f;
    cam.s1 = 1.2f;
    cam.t0 = -1.2f;
    cam.t1 = 1.2f;
    cam.Ns = 8;
    cam.Nt = 8;

    // Tilted focus plane: rotate U around Y by 18 degrees; V stays +Y, so
    // n = cross(U, V) tilts and the two planes are deliberately not parallel.
    const float tilt = 18.0f * 3.14159265358979f / 180.0f;
    cam.O = Vec3(0.0f, 0.0f, 0.0f);
    cam.U = Vec3(std::cos(tilt), 0.0f, -std::sin(tilt));
    cam.V = Vec3(0.0f, 1.0f, 0.0f);
    cam.fw = 3.4f;
    cam.fh = 3.4f;

    // Every sub-view is 96x96; keep the ray parameter range broad.
    cam.W = 96;
    cam.H = 96;
    cam.near_lambda = 0.05f;
    cam.far_lambda = 60.0f;

    // ---- Scene: textured tilted focus board + foreground occluders -------
    Scene scene;
    scene.add(make_focus_board(cam, make_focus_texture()));

    // Large warm foreground triangle between the aperture array and the
    // focus plane: it shifts with parallax and occludes the board differently
    // in each sub-view.
    Mesh occluder;
    occluder.vertices = {
        Vec3(-0.55f, -0.45f, 1.55f),
        Vec3(0.65f, -0.40f, 1.55f),
        Vec3(0.05f, 0.60f, 1.55f)};
    occluder.triangles = {{0, 1, 2}};
    occluder.face_colors = {Color(0.85f, 0.16f, 0.12f, 1.0f)};
    scene.add(occluder);

    // Smaller cool marker closer to the aperture plane for extra parallax.
    Mesh marker;
    marker.vertices = {
        Vec3(0.62f, 0.42f, 2.35f),
        Vec3(0.92f, 0.42f, 2.35f),
        Vec3(0.77f, 0.78f, 2.35f)};
    marker.triangles = {{0, 1, 2}};
    marker.face_colors = {Color(0.12f, 0.45f, 0.90f, 1.0f)};
    scene.add(marker);

    // ---- Render with the supported diffuse/ambient channel ---------------
    RenderOptions options;
    options.width = cam.W;
    options.height = cam.H;
    options.shading = ShadingMode::SMOOTH;
    options.ambient = 0.45f;
    options.background_color = Color(1.0f, 1.0f, 1.0f, 1.0f);
    options.default_color = Color(1.0f, 1.0f, 1.0f, 1.0f);
    options.lights.push_back(
        Light{Vec3(0.45f, 0.75f, 0.65f), Color(1.0f, 1.0f, 1.0f, 1.0f),
              1.0f, true});

    Renderer renderer;
    const LightFieldResult lf = renderer.render_light_field(scene, cam, options);

    // ---- Contact sheet (views are ordered j*Ns + i) and the mean image ---
    Image mosaic = grid_arrange(lf.views, cam.Ns, cam.Nt, FitMode::PAD,
                                Color(1.0f, 1.0f, 1.0f, 1.0f));
    const std::string mosaic_path = out_dir + "/light_field_mosaic.png";
    const std::string mean_path = out_dir + "/light_field_mean.ppm";
    const bool mosaic_ok = mosaic.write_png(mosaic_path);
    const bool mean_ok = lf.mean.write_ppm(mean_path);

    std::printf("Light field rendered: %d x %d apertures, each %d x %d RGBA8\n",
                cam.Ns, cam.Nt, cam.W, cam.H);
    std::printf("Real work counters: transformed_triangles=%zu "
                "aperture_tests=%zu raster_submissions=%zu\n",
                lf.stats.transformed_triangles, lf.stats.aperture_tests,
                lf.stats.raster_submissions);
    std::printf("Mosaic (%dx%d) -> %s : %s\n", mosaic.width, mosaic.height,
                mosaic_path.c_str(), mosaic_ok ? "written" : "FAILED");
    std::printf("Mean image (%dx%d PPM) -> %s : %s\n", lf.mean.width,
                lf.mean.height, mean_path.c_str(), mean_ok ? "written" : "FAILED");

    return (mosaic_ok && mean_ok) ? 0 : 1;
}
