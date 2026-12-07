// ============================================================================
// examples/nib_stroke.cpp
//
// Generates a PPM image with the calligraphy nib stroke entry:
//   1. tessellate_nib_stroke() builds the device-space union mesh and reports
//      its size / boundary rings (the same geometry that drawNibStroke
//      renders analytically with 8x8 supersampling);
//   2. canvas::drawNibStroke() rasterizes one or more ink strokes with a
//      sampler, the affine transform, epsilon, opacity and the user-space
//      sampling rectangle;
//   3. the RGB888_PACKED_32 canvas is written as a binary PPM (P6).
//
// Build (from the repository root):
//   c++ -std=c++17 -O2 -Iinclude examples/nib_stroke.cpp -o nib_stroke
//   ./nib_stroke [output.ppm]
// Default output is nib_stroke.ppm in the current working directory.
// ============================================================================

#define MICROGL_USE_STD_MATH

#include <microgl/nib_stroke.h>
#include <microgl/canvas.h>
#include <microgl/bitmaps/bitmap.h>
#include <microgl/pixel_coders/RGB888_PACKED_32.h>
#include <microgl/samplers/flat_color.h>

#include <cstdio>
#include <fstream>
#include <vector>
#include <string>

using namespace microgl;

using NibCanvas = canvas<bitmap<coder::RGB888_PACKED_32>, CANVAS_OPT_64_BIT_FREE>;

static bool write_ppm(const char * path, const NibCanvas & c) {
    const int W = c.width(), H = c.height();
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    out << "P6\n" << W << ' ' << H << "\n255\n";
    std::vector<unsigned char> rgb(static_cast<std::size_t>(W) * 3);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            color_t px;
            c.coder().decode(c.pixels()[static_cast<std::size_t>(y) * W + x], px);
            rgb[static_cast<std::size_t>(x) * 3 + 0] = px.r;
            rgb[static_cast<std::size_t>(x) * 3 + 1] = px.g;
            rgb[static_cast<std::size_t>(x) * 3 + 2] = px.b;
        }
        out.write(reinterpret_cast<const char *>(rgb.data()),
                  static_cast<std::streamsize>(rgb.size()));
    }
    return static_cast<bool>(out);
}

int main(int argc, char ** argv) {
    const char * out_path = (argc > 1) ? argv[1] : "nib_stroke.ppm";

    const int W = 360, H = 220;
    const double epsilon = 1.0 / 64.0;
    const matrix_3x3<double> transform = matrix_3x3<double>::identity();

    // Main calligraphy sweep: five quantities linearly interpolated between
    // knots; the unwrapped angle lets the thin nib rotate along the gesture.
    const NibKnot main_stroke[] = {
        { 38.0, 158.0, 27.0, 7.0, -0.18 },
        { 92.0, 128.0, 24.0, 6.0, -0.52 },
        { 152.0, 108.0, 20.0, 5.0, -0.22 },
        { 212.0, 112.0, 22.0, 6.0,  0.28 },
        { 272.0, 134.0, 26.0, 7.0,  0.58 },
        { 322.0, 108.0, 17.0, 5.0,  0.95 },
    };
    const std::size_t main_count = sizeof(main_stroke) / sizeof(main_stroke[0]);

    // The tessellation entry returns the owned device mesh + oriented rings.
    NibMesh mesh = tessellate_nib_stroke(main_stroke, main_count, transform, epsilon);
    double ring_area = 0.0;
    std::size_t holes = 0;
    for (const NibBoundaryLoop & loop : mesh.boundaries) {
        ring_area += loop.signed_area;
        if (loop.hole) ++holes;
    }
    std::printf("nib tessellation: vertices=%zu triangles=%zu loops=%zu (holes=%zu) "
                "net_area=%.1f construction_bound=%.4f\n",
                mesh.vertices.size(), mesh.triangles.size() / 3,
                mesh.boundaries.size(), holes, ring_area, mesh.construction_bound);

    NibCanvas c(W, H);
    c.clear({252, 248, 240, 255}); // warm paper

    // Primary ink: deep indigo, fully opaque, Normal + FastSourceOverOnOpaque.
    sampling::flat_color<> ink({24, 32, 64, 255});
    c.drawNibStroke(ink, main_stroke, main_count, transform, epsilon, 255,
                    0.0, 0.0, static_cast<double>(W), static_cast<double>(H));

    // A vermilion accent dot / short second gesture, drawn with the same
    // entry to show multiple strokes composite independently.
    const NibKnot accent[] = {
        { 300.0, 62.0, 11.0, 6.0, 0.7 },
        { 318.0, 48.0,  7.0, 4.0, 1.1 },
    };
    sampling::flat_color<> vermilion({176, 42, 38, 255});
    c.drawNibStroke(vermilion, accent, sizeof(accent) / sizeof(accent[0]),
                    transform, epsilon, 235,
                    0.0, 0.0, static_cast<double>(W), static_cast<double>(H));

    if (!write_ppm(out_path, c)) {
        std::fprintf(stderr, "failed to write %s\n", out_path);
        return 1;
    }
    std::printf("wrote %s (%dx%d P6 PPM)\n", out_path, W, H);
    return 0;
}
