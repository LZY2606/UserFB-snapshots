/*
 * Glint material example.
 *
 * Renders a 64x64 in-memory quad with the finite micro-facet distribution
 * material through the real Renderer::draw path and writes two HDR-tonemapped
 * P6 images to the given output directory:
 *
 *   narrow.ppm - camera close to the surface (small footprint; sharp facets)
 *   wide.ppm   - camera further away (large footprint; smoothed highlight)
 *
 * Both images come from the same distribution and the same material code as
 * the checks; no second shading path is implemented here.
 */
#include <rasterizer/renderer.h>
#include <rasterizer/math/matrix3.h>
#include <rasterizer/glint.h>
#include <rasterizer/glint_material.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

namespace
{

struct Uniforms
{
    glint::Distribution distribution;
    Mat3 tangent_to_world;   // orthonormal TBN basis
    Vec3 world_view;
    Vec3 world_light;
    Vec3 camera;             // camera position for the finite-difference footprint
    Vec3 f0;
    Vec3 radiance;
    double sigma = 0.0;
    double roughness = 1.0;
    double tolerance = 0.0;
    double texture_scale = 1.0;
};

struct Vertex
{
    Vec4 position;
    Vec2 uv;
};

struct Varying
{
    Vec4 position;
    Vec2 uv;
    Vec3 world_position;
    Mat3 tbn;

    VARYING(position, uv, world_position, tbn);
};

/* projection of a world-space point in front of the camera (camera looks -z) */
Vec4 project(const Vec3& p, const Vec3& camera, float half_extent)
{
    const Vec3 local = p - camera;
    const float depth = -local.z;
    const float scale = 1.0f / std::max(depth, 1e-4f);
    return Vec4(local.x * scale / half_extent, local.y * scale / half_extent, 0.0f, 1.0f / depth);
}

void render_one(const std::string& path, const Uniforms& uniforms,
                float camera_distance, float half_extent,
                const Vec3& quad_origin, const Vec3& quad_du, const Vec3& quad_dv)
{
    Renderer renderer(64, 64);
    renderer.options().culling = false;

    /* HDR target: float RGBA colour + depth, matching the HDR path of the
     * rasterizer (no RGBA8 quantisation) */
    Framebuffer<Vec4, Depth> target(64, 64);
    target.clear(Vec4(0.0f, 0.0f, 0.0f, 0.0f));

    Program<Vertex, Varying, Uniforms, Framebuffer<Vec4, Depth>> program;
    program.uniforms() = uniforms;
    program.uniforms().camera = Vec3(0.0f, 0.0f, camera_distance);

    const Vec3 camera = program.uniforms().camera;

    program.onVertex([camera, half_extent, quad_origin, quad_du, quad_dv]
                     (const Uniforms& u, const Vertex& in, Varying& out)
    {
        const Vec3 world = quad_origin + in.uv.x * quad_du + in.uv.y * quad_dv;
        out.position = project(world, camera, half_extent);
        out.uv = in.uv * static_cast<float>(u.texture_scale);
        out.world_position = world;
        out.tbn = u.tangent_to_world;
    });

    program.onFragmentDifferential([](const Uniforms& u, const Varying& in,
                                      const Varying& dx, const Varying& dy,
                                      Framebuffer<Vec4, Depth>::TargetFragments& out)
    {
        /* camera rays through the interpolated world position; view direction
         * in the tangent frame */
        const Vec3 view_world = normalize(u.camera - in.world_position);
        const Vec3 light_world = normalize(u.world_light);
        /* world -> tangent is the transpose of the TBN columns; the matrix is
         * orthonormal so this is a plain dot product per column */
        auto to_tangent = [&](const Vec3& w) -> Vec3
        {
            return Vec3(dot(w, Vec3(u.tangent_to_world(0, 0), u.tangent_to_world(1, 0), u.tangent_to_world(2, 0))),
                        dot(w, Vec3(u.tangent_to_world(0, 1), u.tangent_to_world(1, 1), u.tangent_to_world(2, 1))),
                        dot(w, Vec3(u.tangent_to_world(0, 2), u.tangent_to_world(1, 2), u.tangent_to_world(2, 2))));
        };
        const Vec3 view_tangent = normalize(to_tangent(view_world));
        const Vec3 light_tangent = normalize(to_tangent(light_world));

        glint::Sample sample;
        sample.uv = { in.uv.x, in.uv.y };
        sample.duvdx = { dx.uv.x, dx.uv.y };
        sample.duvdy = { dy.uv.x, dy.uv.y };
        sample.view = { view_tangent.x, view_tangent.y, view_tangent.z };
        sample.light = { light_tangent.x, light_tangent.y, light_tangent.z };
        sample.f0 = { u.f0.x, u.f0.y, u.f0.z };
        sample.radiance = { u.radiance.x, u.radiance.y, u.radiance.z };
        sample.sigma = u.sigma;
        sample.roughness = u.roughness;
        sample.tolerance = u.tolerance;

        const std::array<double, 3> color = glint::shade(u.distribution, sample);
        std::get<0>(out) = Vec4(static_cast<float>(color[0]),
                                static_cast<float>(color[1]),
                                static_cast<float>(color[2]), 1.0f);
    });

    Buffer<Vertex> buffer;
    buffer.primitive = ePrimitive::TRIANGLES;
    buffer.vertices = {
        { { -1.0f, -1.0f, 0.0f, 1.0f }, { 0.0f, 0.0f } },
        { {  1.0f, -1.0f, 0.0f, 1.0f }, { 1.0f, 0.0f } },
        { {  1.0f,  1.0f, 0.0f, 1.0f }, { 1.0f, 1.0f } },
        { { -1.0f, -1.0f, 0.0f, 1.0f }, { 0.0f, 0.0f } },
        { {  1.0f,  1.0f, 0.0f, 1.0f }, { 1.0f, 1.0f } },
        { { -1.0f,  1.0f, 0.0f, 1.0f }, { 0.0f, 1.0f } },
    };

    renderer.draw(program, buffer, target);

    /* tone map the HDR target into a P6 image; keep finite peaks */
    std::vector<unsigned char> pixels(64 * 64 * 3);
    for(int y = 0; y < 64; y++)
    {
        for(int x = 0; x < 64; x++)
        {
            const Vec4 c = target.target<0>()(x, y);
            const double values[3] = { c.x, c.y, c.z };
            for(int k = 0; k < 3; k++)
            {
                double v = values[k];
                if(!std::isfinite(v)) v = 0.0;
                v = v / (1.0 + v);            // Reinhard
                v = std::pow(std::max(0.0, v), 1.0 / 2.2);
                pixels[static_cast<std::size_t>((y * 64 + x) * 3 + k)] =
                    static_cast<unsigned char>(std::clamp(v, 0.0, 1.0) * 255.0 + 0.5);
            }
        }
    }

    std::ofstream file(path, std::ios::binary);
    file << "P6\n64 64\n255\n";
    file.write(reinterpret_cast<const char*>(pixels.data()),
               static_cast<std::streamsize>(pixels.size()));
}

/* a fixed, deterministic micro-facet asset: a tight cluster of facets with
 * slightly varying slopes, plus a few outliers, over the unit UV square */
std::vector<glint::Facet> build_asset()
{
    std::vector<glint::Facet> facets;
    constexpr int kGrid = 24;
    for(int i = 0; i < kGrid; i++)
    {
        for(int j = 0; j < kGrid; j++)
        {
            const double u = 0.08 + 0.84 * static_cast<double>(i) / (kGrid - 1);
            const double v = 0.08 + 0.84 * static_cast<double>(j) / (kGrid - 1);
            /* neighbouring facets get slightly different slopes; the pattern
             * is deterministic and fixed */
            const double slope_u = 0.18 * std::sin(9.0 * u) * std::cos(7.0 * v);
            const double slope_v = 0.18 * std::cos(6.0 * u) * std::sin(11.0 * v);
            facets.push_back(glint::Facet{ { u, v }, { slope_u, slope_v },
                                           0.6 + 0.4 * std::sin(5.0 * u + 3.0 * v) });
        }
    }
    return facets;
}

} // namespace

int main(int argc, char** argv)
{
    if(argc < 2)
    {
        std::fprintf(stderr, "usage: glint <output-directory>\n");
        return 1;
    }
    const std::string output = argv[1];

    Uniforms uniforms;
    uniforms.distribution = glint::Distribution(build_asset());
    /* tangent frame: uv axes lie in the surface plane, normal is +z */
    uniforms.tangent_to_world = Mat3::identity();
    uniforms.world_light = Vec3(-0.35f, 0.45f, 0.82f);
    uniforms.world_view = Vec3(0.0f, 0.0f, 1.0f);
    uniforms.f0 = Vec3(0.04f, 0.04f, 0.04f);
    uniforms.radiance = Vec3(6.0f, 5.0f, 4.0f);   // HDR light
    uniforms.sigma = 0.012;
    uniforms.roughness = 0.55;
    uniforms.tolerance = 1e-5;
    uniforms.texture_scale = 1.0;

    /* the quad lies on the plane z = 0, camera at +/-z looking at it */
    const Vec3 origin(-0.9f, -0.9f, 0.0f);
    const Vec3 du(1.8f, 0.0f, 0.0f);
    const Vec3 dv(0.0f, 1.8f, 0.0f);

    render_one(output + "/narrow.ppm", uniforms, 1.35f, 1.0f, origin, du, dv);
    render_one(output + "/wide.ppm", uniforms, 3.4f, 1.0f, origin, du, dv);

    /* report finite peak and mean of both images by reading them back */
    for(const std::string& name : { std::string("narrow.ppm"), std::string("wide.ppm") })
    {
        std::ifstream file(output + "/" + name, std::ios::binary);
        std::string magic;
        int w = 0, h = 0, m = 0;
        file >> magic >> w >> h >> m;
        file.get();
        std::vector<unsigned char> data(static_cast<std::size_t>(w * h * 3));
        file.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));

        double peak = 0.0, sum = 0.0;
        for(unsigned char value : data)
        {
            peak = std::max(peak, static_cast<double>(value));
            sum += value;
        }
        const double mean = sum / static_cast<double>(data.size());
        std::printf("%s finite_peak=%d mean=%.6f\n", name.c_str(),
                    static_cast<int>(peak), mean);
    }

    return 0;
}
