#pragma once

#include <cstddef>
#include <vector>

#include <glm/glm.hpp>

#include "layer-operator.hpp"

// Sampleable layered BSDF built from the finite-angle discrete ordinate
// model. The local frame has its z axis (normal) pointing towards the eye;
// only reflection into the upper hemisphere is produced.
class LayeredBSDF
{
public:
    LayeredBSDF(const std::vector<OpticalLayer>& layers, glm::dvec3 substrate, size_t N);

    // Evaluates the ring-constant BRDF. wo is the view direction and wi the
    // incident direction, both in the local frame with z towards the eye.
    // Returns the solid-angle PDF used by sample() for the same direction.
    glm::dvec3 evaluate(const glm::dvec3& wo, const glm::dvec3& wi, double& pdf) const;

    // Samples an incident direction for the given view direction wo.
    // u performs the ring selection and the conditional within-ring
    // remapping, v samples the azimuth. Returns a local unit direction;
    // a fully black response row returns a zero vector and a zero PDF.
    glm::dvec3 sample(const glm::dvec3& wo, double u, double v, double& pdf) const;

    // Directional hemispherical reflectance for outgoing ring outgoingRing,
    // i.e. sum_j R[ring, j].
    glm::dvec3 directionalAlbedo(size_t outgoingRing) const;

    size_t rings() const { return N; }

    // Ring index of a direction with cosine mu: min(N-1, floor(N * mu)).
    size_t ringIndex(double mu) const;

private:
    struct RingSample
    {
        std::vector<double> cdf;      // cumulative ring probability mass
        std::vector<double> weights;  // per-ring luminance * Q weight
        double total = 0.0;
    };

    void buildSamplingTables();

    size_t N;
    LayerOp::Quadrature quadrature;
    LayerOp::Operator reflection;

    std::vector<RingSample> sampling;       // one table per outgoing ring
    std::vector<glm::dvec3> albedo;         // directional albedo per outgoing ring
    std::vector<double> ring_low, ring_high;
};
