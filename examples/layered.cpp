// Rendering example for the finite-angle layered BSDF.
//
// A small closed scene is rendered with the real Camera / PathTracer
// pipeline. Two coated spheres use the same two participating layers in
// opposite order, which makes the effect of swapping the layer stack
// directly visible. The example writes:
//   - layers.ppm : binary PPM (P6), sRGB encoded 8-bit pixels
//   - layers.csv : linear radiance pixels, one "r,g,b" row per pixel
//
// Usage: layered <output-directory>

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

#include <nlohmann/json.hpp>
#include <glm/glm.hpp>

#include "source/camera/camera.hpp"
#include "source/common/option.hpp"
#include "source/sampling/sampler.hpp"
#include "source/color/srgb.hpp"

namespace
{
    uint8_t toByte(double linear)
    {
        double encoded = sRGB::gammaCompress(glm::dvec3(glm::clamp(linear, 0.0, 1.0), 0.0, 0.0)).x;
        return static_cast<uint8_t>(std::round(encoded * 255.0));
    }

    void writePPM(const std::string& path, Image& image)
    {
        std::ofstream out(path, std::ios::binary);
        if (!out) throw std::runtime_error("Could not open " + path);
        out << "P6\n" << image.width << ' ' << image.height << "\n255\n";
        for (size_t y = 0; y < image.height; ++y)
        {
            for (size_t x = 0; x < image.width; ++x)
            {
                const glm::dvec3& p = image(x, y);
                uint8_t rgb[3] = { toByte(p.x), toByte(p.y), toByte(p.z) };
                out.write(reinterpret_cast<char*>(rgb), 3);
            }
        }
    }

    void writeCSV(const std::string& path, Image& image)
    {
        std::ofstream out(path);
        if (!out) throw std::runtime_error("Could not open " + path);
        out << "r,g,b\n";
        out << std::scientific;
        for (size_t y = 0; y < image.height; ++y)
        {
            for (size_t x = 0; x < image.width; ++x)
            {
                const glm::dvec3& p = image(x, y);
                out << p.x << ',' << p.y << ',' << p.z << '\n';
            }
        }
    }

    nlohmann::json layeredMaterial(double tau,
                                   const glm::dvec3& outer, const glm::dvec3& inner,
                                   const glm::dvec3& substrate)
    {
        return {
            { "layered", {
                { "ordinates", 12 },
                { "substrate", { substrate.x, substrate.y, substrate.z } },
                { "layers", nlohmann::json::array({
                    { { "tau", tau }, { "albedo", { outer.x, outer.y, outer.z } } },
                    { { "tau", tau }, { "albedo", { inner.x, inner.y, inner.z } } }
                }) }
            } }
        };
    }
}

int main(int argc, char* argv[])
{
    if (argc != 2)
    {
        std::fputs("Usage: layered <output-directory>\n", stderr);
        return 1;
    }
    std::filesystem::path output_dir = argv[1];
    std::filesystem::create_directories(output_dir);

    // Same two layers, opposite stack order.
    nlohmann::json red_outside = layeredMaterial(
        1.4, glm::dvec3(0.95, 0.25, 0.15), glm::dvec3(0.15, 0.25, 0.95), glm::dvec3(0.6));
    nlohmann::json blue_outside = layeredMaterial(
        1.4, glm::dvec3(0.15, 0.25, 0.95), glm::dvec3(0.95, 0.25, 0.15), glm::dvec3(0.6));

    nlohmann::json scene = {
        { "num_render_threads", 1 },
        { "materials", {
            { "lamp", {
                { "reflectance", { 0, 0, 0 } },
                { "specular_reflectance", { 0, 0, 0 } },
                { "emittance", { 18.0, 18.0, 18.0 } }
            } },
            { "coat_red_outside", red_outside },
            { "coat_blue_outside", blue_outside },
            { "floor", { { "reflectance", { 0.25, 0.25, 0.25 } } } }
        } },
        { "surfaces", nlohmann::json::array({
            // Area light, normal facing down.
            { { "type", "triangle" }, { "material", "lamp" },
              { "vertices", nlohmann::json::array({
                  { -1.5, 2.6, -0.5 }, { 1.5, 2.6, -0.5 }, { 0.0, 2.6, -2.5 }
              }) } },
            { { "type", "sphere" }, { "material", "coat_red_outside" },
              { "position", { -1.1, -0.2, 0.0 } }, { "radius", 0.8 } },
            { { "type", "sphere" }, { "material", "coat_blue_outside" },
              { "position", { 1.1, -0.2, 0.0 } }, { "radius", 0.8 } },
            // Large floor triangle, normal facing up.
            { { "type", "triangle" }, { "material", "floor" },
              { "vertices", nlohmann::json::array({
                  { -8.0, -1.0, 4.0 }, { 8.0, -1.0, 4.0 }, { 0.0, -1.0, -8.0 }
              }) } }
        }) },
        { "cameras", nlohmann::json::array({
            {
                { "eye", { 0.0, 0.4, 3.4 } },
                { "look_at", { 0.0, -0.1, 0.0 } },
                { "focal_length", 35 },
                { "sensor_width", 35 },
                { "sqrtspp", 6 },
                { "savename", "layers" },
                { "image", { { "width", 72 }, { "height", 72 }, { "plain", true } } }
            }
        }) }
    };

    Option option(std::filesystem::path(), "layered", 0, false);
    Camera camera(scene, option);
    camera.sampleImage();

    Image& image = camera.image;

    // Average linear radiance over the left and right image halves to
    // quantify the layer-order swap.
    glm::dvec3 left_sum(0.0), right_sum(0.0);
    size_t half = image.width / 2;
    size_t left_count = 0, right_count = 0;
    for (size_t y = 0; y < image.height; ++y)
    {
        for (size_t x = 0; x < image.width; ++x)
        {
            if (x < half) { left_sum += image(x, y); ++left_count; }
            else          { right_sum += image(x, y); ++right_count; }
        }
    }
    glm::dvec3 left_mean = left_sum / static_cast<double>(left_count);
    glm::dvec3 right_mean = right_sum / static_cast<double>(right_count);

    writePPM((output_dir / "layers.ppm").string(), image);
    writeCSV((output_dir / "layers.csv").string(), image);

    std::printf("layered example: %zux%zu pixels, %zu samples/pixel\n",
                image.width, image.height,
                static_cast<size_t>(camera.sqrtspp) * static_cast<size_t>(camera.sqrtspp));
    std::printf("mean linear radiance, red-outside  : %.6f %.6f %.6f\n",
                left_mean.x, left_mean.y, left_mean.z);
    std::printf("mean linear radiance, blue-outside : %.6f %.6f %.6f\n",
                right_mean.x, right_mean.y, right_mean.z);
    std::printf("layer-order swap delta             : %.6f %.6f %.6f\n",
                right_mean.x - left_mean.x, right_mean.y - left_mean.y, right_mean.z - left_mean.z);
    std::puts("LAYERED_EXAMPLE_COMPLETE");
    return 0;
}
