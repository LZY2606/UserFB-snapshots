/*========================================================================================
 calligraphic nib stroke example.

 Builds a small RGB888_PACKED_32 canvas, draws two moving-ellipse nib strokes
 with drawNibStroke (an opaque curved stroke and a translucent turning one)
 and writes the result as a binary PPM (P6).

 Build (from the repository root):
   c++ -std=c++17 -O2 -Iinclude examples/nib_stroke.cpp -o nib_stroke
 Run:
   ./nib_stroke nib_stroke.ppm
========================================================================================*/
#define MICROGL_USE_STD_MATH
#include <microgl/canvas.h>
#include <microgl/bitmaps/bitmap.h>
#include <microgl/pixel_coders/RGB888_PACKED_32.h>
#include <microgl/samplers/flat_color.h>
#include <microgl/nib_stroke.h>

#include <cstdio>
#include <vector>
#include <cstdlib>

using namespace microgl;
using Canvas = canvas<bitmap<coder::RGB888_PACKED_32>, CANVAS_OPT_64_BIT_FREE>;

// sampler that maps the normalized sampling rectangle to a horizontal color
// gradient, using the sampler fixed-point coordinate convention.
struct GradientSampler {
    using rgba = microgl::rgba_t<8,8,8,8>;
    void sample(const int u, const int v, unsigned bits, color_t &out) const {
        double fu = double(u) / double(1 << bits);   // 0..1 across the rect
        out.r = channel_t(40 + 180*fu);
        out.g = channel_t(70);
        out.b = channel_t(220 - 160*fu);
        out.a = 255;
    }
};

int main(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : "nib_stroke.ppm";
    const int W = 200, H = 120;
    Canvas canvas(W, H);
    canvas.clear({245, 245, 240, 255});

    auto xf = matrix_3x3<float>::identity();

    // 1) opaque curved stroke with a slim, slowly turning nib.
    //    knots store center (x,y), semi axes (a,b) and unwrapped angle.
    NibKnot curved[] = {
        { 20,  90, 7.0, 2.2, 0.2},
        { 60,  30, 7.0, 2.2, 0.9},
        {110,  60, 6.0, 2.6, 1.8},
        {170,  25, 5.0, 2.0, 2.6},
    };
    GradientSampler gradient;
    canvas.drawNibStroke(gradient, curved, 4, xf,
                         0.03, 255,                 // epsilon, opacity
                         0.f, 0.f, float(W), float(H)); // sampling rectangle

    // 2) translucent in-place multi-turn nib: 0 -> 4pi rotates twice, which
    //    paints a filled rotated disk rather than a shortest-angle arc.
    NibKnot turning[] = {
        {150, 92, 12.0, 3.0, 0.0},
        {150, 92, 12.0, 3.0, 4.0*3.14159265358979323846},
    };
    sampling::flat_color<> rose({200, 40, 90, 140});
    canvas.drawNibStroke(rose, turning, 2, xf,
                         0.03, 255,
                         0.f, 0.f, float(W), float(H));

    // read back the packed 32-bit pixels (0x00RRGGBB) and emit a P6 PPM
    std::FILE *f = std::fopen(path, "wb");
    if (!f) { std::perror(path); return 1; }
    std::fprintf(f, "P6\n%d %d\n255\n", W, H);
    color_t px;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            canvas.getPixelColor(x, y, px);
            unsigned char rgb[3] = {
                static_cast<unsigned char>(px.r),
                static_cast<unsigned char>(px.g),
                static_cast<unsigned char>(px.b)};
            std::fwrite(rgb, 1, 3, f);
        }
    std::fclose(f);
    std::printf("wrote %s (%dx%d PPM)\n", path, W, H);
    return 0;
}
