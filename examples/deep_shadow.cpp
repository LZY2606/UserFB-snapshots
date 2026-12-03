// examples/deep_shadow.cpp
//
// Self-contained in-memory demo of the deep transmissive shadow map.
//
// Scene (all geometry is generated in memory; no GPU / external libraries):
//   * Instance A (sigma = 0.6) is ONE oriented mesh containing TWO overlapping
//     box shells. Overlapping shells of the same instance occupy a ray interval
//     only once (winding != 0), so the overlap band attenuates with the union
//     depth, not twice the sigma.
//   * Instance B (sigma = 0.9) is a single box placed with a non-identity
//     reversible affine translation. Where B overlaps A, the two instances'
//     extinction coefficients add.
//   * A receiver plane is drawn with the production Renderer + Program path;
//     its fragment shader queries the published compressed map with the
//     required four-pixel bilinear reconstruction and multiplies the receiver
//     RGB by the resulting transmittance.
//
// Output: <argv[1]>/deep_shadow.ppm (argument defaults to ./deep_shadow_out).
// It also prints one light pixel's compression before/after node counts and
// the certified error bound, plus representative region transmissions.

#include "deep_shadow.h"
#include "renderer.h"

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using deep_shadow::DMat4;
using deep_shadow::DVec3;
using deep_shadow::DVec4;
using deep_shadow::DeepShadowMap;
using deep_shadow::Instance;
using deep_shadow::LightSetup;
using deep_shadow::Mesh;

namespace {

constexpr int kMapSize = 128;
constexpr int kRenderSize = 256;
constexpr double kTolerance = 0.01;

// Append an axis-aligned outward-oriented box to an existing mesh (used to
// put several shells of one instance into a single closed triangle mesh).
void appendBox(Mesh& mesh, double x0, double y0, double z0,
               double x1, double y1, double z1)
{
    int base = static_cast<int>(mesh.vertices.size());
    mesh.vertices.insert(mesh.vertices.end(), {
        DVec3(x0, y0, z0), DVec3(x1, y0, z0), DVec3(x1, y1, z0), DVec3(x0, y1, z0),
        DVec3(x0, y0, z1), DVec3(x1, y0, z1), DVec3(x1, y1, z1), DVec3(x0, y1, z1)});
    const int tri[] = {
        0, 2, 1, 0, 3, 2,   // low z  (-z)
        4, 5, 6, 4, 6, 7,   // high z (+z)
        0, 1, 5, 0, 5, 4,   // y0 (-y)
        3, 6, 2, 3, 7, 6,   // y1 (+y)
        0, 7, 3, 0, 4, 7,   // x0 (-x)
        1, 2, 6, 1, 6, 5};  // x1 (+x)
    for (int t : tri) mesh.triangles.push_back(base + t);
}

struct ExVertex
{
    Vec4 p;       // clip/NDC position for the production Renderer
    DVec4 light;  // receiver point in light-view double coordinates
};

struct ExVarying
{
    Vec4 position;
    DVec4 light;
    VARYING(position, light);
};

struct ExUniforms
{
    Vec4 baseColor{0.93f, 0.90f, 0.82f, 1.0f};
    const DeepShadowMap* shadow = nullptr;
};

void writePpm(const std::string& path, const Texture<RGBA8>& color)
{
    int w = color.width(), h = color.height();
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) throw std::runtime_error("cannot open PPM for writing: " + path);
    out << "P6\n" << w << ' ' << h << "\n255\n";
    // Framebuffer row y=0 is the bottom (Renderer viewport convention); write
    // top-down so light +Y appears at the top of the image.
    for (int y = h - 1; y >= 0; --y)
    {
        for (int x = 0; x < w; ++x)
        {
            const RGBA8& c = color(x, y);
            char rgb[3] = {static_cast<char>(c.x), static_cast<char>(c.y),
                           static_cast<char>(c.z)};
            out.write(rgb, 3);
        }
    }
}

} // namespace

int main(int argc, char** argv)
{
    try
    {
        std::string outDir = (argc > 1 && argv[1] != nullptr) ? argv[1] : "deep_shadow_out";
        std::filesystem::create_directories(outDir);
        std::string ppmPath = outDir + "/deep_shadow.ppm";

        // --- Light: orthographic, identity rigid light_view (a valid rigid
        // transform); rays travel along light-view +Z. ---------------------
        LightSetup light;
        light.lightView = DMat4::identity();
        light.rect = deep_shadow::DRect(-4.0, -4.0, 4.0, 4.0);
        light.width = light.height = kMapSize;
        light.nearZ = 0.0;
        light.farZ = 9.0;

        // --- Instance A: one mesh, two overlapping shells, one sigma. -------
        Instance instanceA;
        instanceA.sigma = 0.6;
        instanceA.placement = DMat4::identity();
        appendBox(instanceA.mesh, -2.7, -1.6, 1.4, 0.7, 1.6, 3.4); // shell A1
        appendBox(instanceA.mesh, -0.7, -1.6, 2.0, 2.7, 1.6, 4.2); // shell A2
        // A1 and A2 overlap in XY on x in [-0.7, 0.7] and in Z on [2.0,3.4];
        // their union along such a ray is z in [1.4, 4.2] (length 2.8).

        // --- Instance B: one box with a reversible translation placement. --
        Instance instanceB;
        instanceB.sigma = 0.9;
        instanceB.mesh = Mesh();
        appendBox(instanceB.mesh, -1.3, -1.1, -1.3, 1.3, 1.1, 1.3); // local centered box
        instanceB.placement = DMat4::translation(1.0, 0.0, 3.9);
        // Placed footprint: x[-0.3,2.3], y[-1.1,1.1], z[2.6,5.2].

        std::string error;
        auto mapOpt = DeepShadowMap::build(light, {instanceA, instanceB},
                                           kTolerance, &error);
        if (!mapOpt)
        {
            std::cerr << "DeepShadowMap build failed: " << error << "\n";
            return 2;
        }
        DeepShadowMap map = std::move(*mapOpt);

        // --- Report compression for one complex overlap pixel. --------------
        // Pixel (67,64) center is light (0.21875, 0.03125): inside both A
        // shells and B -> six raw events, eight candidate depths.
        const int probeX = 67, probeY = 64;
        const auto& probe = map.curve(probeX, probeY);
        std::cout << "deep_shadow example\n";
        std::cout << "  light map: " << kMapSize << "x" << kMapSize
                  << " rect=[-4,4]^2 near=" << light.nearZ << " far=" << light.farZ
                  << " tolerance=" << kTolerance << "\n";
        std::cout << "  probe pixel (" << probeX << "," << probeY << "): "
                  << "raw_events=" << probe.originalEventCount
                  << " nodes_before_compression=" << probe.candidateCount
                  << " nodes_after_compression=" << probe.knotZ.size()
                  << " error_bound=" << probe.errorBound << "\n";

        auto regionT = [&](int px, int py, double z) {
            return map.sampleBilinear(
                light.rect.minX + (px + 0.5) / kMapSize * light.rect.width(),
                light.rect.minY + (py + 0.5) / kMapSize * light.rect.height(), z);
        };
        std::cout << "  representative compressed transmissions at receiver z=6:\n";
        std::cout << "    empty background        pixel (4,4)   T=" << regionT(4, 4, 6.0) << "\n";
        std::cout << "    A single shell (A1)     pixel (36,64)  T~exp(-0.6*2.0)="
                  << std::exp(-1.2) << " map=" << regionT(36, 64, 6.0) << "\n";
        std::cout << "    A two-shell overlap     pixel (56,64) T~exp(-0.6*2.8)="
                  << std::exp(-1.68) << " map=" << regionT(56, 64, 6.0) << "\n";
        std::cout << "    A+B instance overlap    pixel (67,64) T~exp(-(0.6*2.8+0.9*2.6))="
                  << std::exp(-4.02) << " map=" << regionT(67, 64, 6.0) << "\n";

        // --- Real Renderer draw of the receiver plane with shadow shader. ---
        Renderer renderer(kRenderSize, kRenderSize);
        renderer.options().culling = false; // double-sided receiver coverage

        Program<ExVertex, ExVarying, ExUniforms> program;
        program.uniforms().shadow = &map;

        program.onVertex([](const ExUniforms&, const ExVertex& v, ExVarying& out) {
            out.position = v.p;
            out.light = v.light;
        });
        program.onFragment([](const ExUniforms& u, const ExVarying& in, Vec4& out) {
            // The receiver point is already in light-view double coordinates.
            // Query the four adjacent light pixels at THIS z and bilinearly
            // blend transmittance in pixel-center coordinates.
            double T = u.shadow->sampleBilinear(in.light.x, in.light.y, in.light.z);
            out = Vec4(static_cast<float>(u.baseColor.x * T),
                       static_cast<float>(u.baseColor.y * T),
                       static_cast<float>(u.baseColor.z * T), 1.0f);
        });

        Buffer<ExVertex> receiver;
        auto makeVertex = [&](double lx, double ly, double lz) {
            ExVertex v;
            double ndcX = 2.0 * (lx - light.rect.minX) / light.rect.width() - 1.0;
            double ndcY = 2.0 * (ly - light.rect.minY) / light.rect.height() - 1.0;
            v.p = Vec4(static_cast<float>(ndcX), static_cast<float>(ndcY), 0.0f, 1.0f);
            v.light = DVec4(lx, ly, lz, 1.0);
            return v;
        };
        const double rz = 6.0; // receiver behind every caster (max caster z 5.2)
        DVec3 c00(-4.0, -4.0, rz), c10(4.0, -4.0, rz);
        DVec3 c11(4.0, 4.0, rz), c01(-4.0, 4.0, rz);
        receiver.vertices = {
            makeVertex(c00.x, c00.y, c00.z),
            makeVertex(c10.x, c10.y, c10.z),
            makeVertex(c11.x, c11.y, c11.z),
            makeVertex(c00.x, c00.y, c00.z),
            makeVertex(c11.x, c11.y, c11.z),
            makeVertex(c01.x, c01.y, c01.z)};

        renderer.draw(program, receiver);

        writePpm(ppmPath, renderer.framebuffer().color());
        std::cout << "  wrote " << ppmPath << " (" << kRenderSize << "x"
                  << kRenderSize << " PPM)\n";
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << "example failed: " << e.what() << "\n";
        return 1;
    }
}
