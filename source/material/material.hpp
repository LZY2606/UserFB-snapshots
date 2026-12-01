#pragma once

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <nlohmann/json.hpp>

#include "layered.hpp"

struct ComplexIOR;

class Material
{
public:
    Material()
    {
        roughness = 0.0;
        specular_roughness = 0.0;
        ior = -1.0;
        complex_ior = nullptr;
        transparency = 0.0;
        perfect_mirror = false;
        reflectance = glm::dvec3(1.0);
        specular_reflectance = glm::dvec3(1.0);
        emittance = glm::dvec3(0.0);
        transmittance = glm::dvec3(1.0);
        layered = nullptr;

        computeProperties();
    }

    glm::dvec3 diffuseReflection(const glm::dvec3& i, const glm::dvec3& o, double& PDF) const;
    glm::dvec3 specularReflection(const glm::dvec3& wi, const glm::dvec3& wo, double& PDF) const;
    glm::dvec3 specularTransmission(const glm::dvec3& wi, const glm::dvec3& wo, double n1,
                                    double n2, double& PDF, bool inside, bool flux) const;

    // Layered coating BSDF entry points, in the local shading frame where
    // +z points towards the eye. Evaluation returns the BRDF value and the
    // solid angle PDF of sample(), while sampling returns a local unit
    // incident direction and writes the matching PDF.
    glm::dvec3 layeredReflection(const glm::dvec3& wi, const glm::dvec3& wo, double& PDF) const;
    glm::dvec3 sampleLayered(const glm::dvec3& wo, double u, double v, double& PDF) const;

    glm::dvec3 visibleMicrofacet(double u, double v, const glm::dvec3& o) const;

    void computeProperties();

    glm::dvec3 reflectance, specular_reflectance, transmittance, emittance;
    double roughness, specular_roughness, ior, transparency;
    std::shared_ptr<ComplexIOR> complex_ior;

    // When set, the finite-angle layered BSDF replaces every other scattering
    // term of the material (diffuse, specular and transmission). Emittance is
    // independent and remains active. The object is shared read-only together
    // with the material that owns it.
    std::shared_ptr<LayeredBSDF> layered;

    bool rough, rough_specular, opaque, emissive, dirac_delta;

    // Represents ior = infinity -> fresnel factor = 1.0 -> all rays specularly reflected
    bool perfect_mirror;

private:
    glm::dvec3 lambertian() const;
    glm::dvec3 OrenNayar(const glm::dvec3& wi, const glm::dvec3& wo) const;

    // Pre-computed Oren-Nayar variables.
    double A, B;

    // Specular roughness
    glm::dvec2 a;
};

void from_json(const nlohmann::json &j, Material &m);

namespace std
{
    void from_json(const nlohmann::json &j, shared_ptr<Material> &m);
}