#include "rasterizer/glint.h"
#include "rasterizer/glint_material.h"
#include "rasterizer/renderer.h"
#include "rasterizer/math/matrix3.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace
{
struct Vertex { Vec4 position; Vec2 uv; };

struct Varying
{
    Vec4 position;
    Vec2 uv;
    Mat3 tbn;
    VARYING(position, uv, tbn);
};

struct Uniforms
{
    Mat3 tbn;
    Vec3 worldView;
    Vec3 worldLight;
    glint::Distribution* distribution;
    double uvScale; /* texture scale: larger = wider per-pixel footprint */
    double sigma;
    double roughness;
    double tolerance;
    double radiance;
};

/* A dense in-memory micro-facet asset (no model or image files are loaded):
 * a small patch of glints around the quad's UV range and the reflected
 * half-vector slope. */
std::vector<glint::Facet> makeAsset()
{
    std::vector<glint::Facet> facets;
    facets.reserve(900);
    for(int i = 0; i < 900; i++)
    {
        /* deterministic pseudo-random layout, no <random> needed */
        const double a = std::fmod(1.0 * i * 1.6180339887, 1.0);
        const double b = std::fmod(1.0 * i * 2.4142135623, 1.0);
        const double c = std::fmod(1.0 * i * 0.7320508075, 1.0);
        const double d = std::fmod(1.0 * i * 0.1234567890, 1.0);
        facets.push_back({{ 0.5 + (a - 0.5) * 0.5,
                            0.5 + (b - 0.5) * 0.5 },
                          { -0.168 + (c - 0.5) * 0.5,
                            (d - 0.5) * 0.5 }, 1.0 });
    }
    return facets;
}

struct Image
{
    std::vector<unsigned char> pixels;
};

/* Renders the quad at the given size and writes both a P6 file and returns
 * the finite peak/mean of the HDR image. */
void renderAndWrite(const std::string& path, unsigned size, double uvScale,
                    glint::Distribution& distribution,
                    std::vector<unsigned char>& outPixels,
                    double& peak, double& mean)
{
    Renderer renderer(size, size);
    renderer.options().culling = false;

    /* HDR target so the light colour above 1 is preserved */
    Framebuffer<Vec4, Depth> fb(size, size);
    fb.clear();

    Program<Vertex, Varying, Uniforms, Framebuffer<Vec4, Depth>> program;
    program.onVertex([](const Uniforms& u, const Vertex& v, Varying& o)
    {
        o.position = v.position;
        /* the texture scale lives in the UV, so the derivative callback
         * reports the real enlarged footprint */
        o.uv = { v.uv.x * (float)u.uvScale + 0.5f * (float)(1.0 - u.uvScale),
                 v.uv.y * (float)u.uvScale + 0.5f * (float)(1.0 - u.uvScale) };
        o.tbn = u.tbn;
    });
    program.onFragmentDifferential([](const Uniforms& u, const Varying& in,
                                      const Varying& dx, const Varying& dy, auto& out)
    {
        glint::Sample s;
        s.uv = { in.uv.x, in.uv.y };
        s.duvdx = { dx.uv.x, dx.uv.y };
        s.duvdy = { dy.uv.x, dy.uv.y };
        const Vec3 lv = in.tbn * u.worldView;
        const Vec3 ll = in.tbn * u.worldLight;
        s.view = { lv.x, lv.y, lv.z };
        s.light = { ll.x, ll.y, ll.z };
        s.f0 = { 0.15, 0.15, 0.15 };
        s.radiance = { u.radiance, u.radiance, u.radiance };
        s.sigma = u.sigma;
        s.roughness = u.roughness;
        s.tolerance = u.tolerance;

        const auto rgb = glint::shade(*u.distribution, s);
        std::get<0>(out) = Vec4((float)rgb[0], (float)rgb[1], (float)rgb[2], 1.0f);
    });

    Vec3 worldView = normalize(Vec3(0.08f, -0.10f, 1.0f));
    Vec3 worldLight = normalize(Vec3(0.30f, -0.45f, 0.84f));

    Uniforms uniforms;
    uniforms.tbn = Mat3::identity();
    uniforms.worldView = worldView;
    uniforms.worldLight = worldLight;
    uniforms.distribution = &distribution;
    uniforms.uvScale = uvScale;
    uniforms.sigma = 0.0003;
    uniforms.roughness = 0.06;
    uniforms.tolerance = 1e-5;
    uniforms.radiance = 4.0;
    program.uniforms() = uniforms;

    Vertex quad[4] = {
        { {-0.9f, -0.9f, 0.0f, 1.0f}, {0.2f, 0.2f} },
        { { 0.9f, -0.9f, 0.0f, 1.0f}, {0.8f, 0.2f} },
        { { 0.9f,  0.9f, 0.0f, 1.0f}, {0.8f, 0.8f} },
        { {-0.9f,  0.9f, 0.0f, 1.0f}, {0.2f, 0.8f} }
    };
    BufferIndexed<Vertex, unsigned> buffer;
    buffer.primitive = ePrimitive::TRIANGLES;
    buffer.vertices = { quad[0], quad[1], quad[2], quad[3] };
    buffer.indices = { 0, 1, 2, 0, 2, 3 };
    renderer.draw(program, buffer, fb);

    peak = 0.0;
    mean = 0.0;
    std::size_t count = 0;
    outPixels.assign(size * size * 3, 0);
    for(int y = 0; y < (int)size; y++)
        for(int x = 0; x < (int)size; x++)
        {
            const auto c = fb.target<0>()(x, y);
            const double lum = 0.2126 * c.x + 0.7152 * c.y + 0.0722 * c.z;
            if(lum > 1e-12) { peak = std::max(peak, lum); mean += lum; count++; }
            /* tone-map only for the byte PPM output; the HDR values above 1
             * are preserved in the float framebuffer */
            const float scale = 1.0f / (1.0f + 0.35f * lum);
            outPixels[(y * size + x) * 3 + 0] = (unsigned char)(std::min(1.0f, c.x * scale) * 255.0f);
            outPixels[(y * size + x) * 3 + 1] = (unsigned char)(std::min(1.0f, c.y * scale) * 255.0f);
            outPixels[(y * size + x) * 3 + 2] = (unsigned char)(std::min(1.0f, c.z * scale) * 255.0f);
        }
    mean = count ? mean / count : 0.0;

    FILE* f = std::fopen(path.c_str(), "wb");
    if(!f)
    {
        std::fprintf(stderr, "cannot write %s\n", path.c_str());
        std::exit(2);
    }
    std::fprintf(f, "P6\n%u %u\n255\n", size, size);
    std::fwrite(outPixels.data(), 1, outPixels.size(), f);
    std::fclose(f);
}
} // namespace

int main(int argc, char** argv)
{
    if(argc < 2)
    {
        std::fprintf(stderr, "usage: %s <output-directory>\n", argv[0]);
        return 1;
    }
    const std::string outDir = argv[1];

    auto facets = makeAsset();
    glint::Distribution distribution(facets);

    /* narrow footprint: many pixels across the same UV span -> crisp glints.
     * wide footprint: few pixels -> the footprint filter smooths them out. */
    std::vector<unsigned char> narrowPixels, widePixels;
    double narrowPeak = 0.0, narrowMean = 0.0;
    double widePeak = 0.0, wideMean = 0.0;
    /* same 64x64 image and the same in-memory asset; only the texture scale
     * changes, which widens the per-pixel UV footprint */
    renderAndWrite(outDir + "/narrow.ppm", 64, 1.0, distribution, narrowPixels, narrowPeak, narrowMean);
    renderAndWrite(outDir + "/wide.ppm", 64, 9.0, distribution, widePixels, widePeak, wideMean);

    std::printf("GLINT_EXAMPLE narrow.ppm peak=%.6f mean=%.6f\n", narrowPeak, narrowMean);
    std::printf("GLINT_EXAMPLE wide.ppm peak=%.6f mean=%.6f\n", widePeak, wideMean);
    if(!std::isfinite(narrowPeak) || !std::isfinite(narrowMean) ||
       !std::isfinite(widePeak) || !std::isfinite(wideMean))
    {
        std::puts("GLINT_EXAMPLE_REJECT nonfinite");
        return 3;
    }
    return 0;
}
