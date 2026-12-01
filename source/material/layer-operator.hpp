#pragma once

#include <cstddef>
#include <vector>

#include <glm/vec3.hpp>

// A single participating layer of the finite-angle layered BSDF model.
// tau is the optical thickness (along the depth axis) and albedo is the
// single-scattering albedo, one entry per RGB channel.
struct OpticalLayer
{
    OpticalLayer() : tau(0.0), albedo(0.0) { }
    OpticalLayer(double tau, glm::dvec3 albedo) : tau(tau), albedo(albedo) { }

    double tau;
    glm::dvec3 albedo;
};

namespace LayerOp
{
    // Quadrature of the discrete ordinate model:
    // N rings per hemisphere, mu_j = (j + 0.5) / N,
    // ring solid angle dOmega = 2*pi/N and projected weight Q_j = 2*pi*mu_j/N.
    struct Quadrature
    {
        explicit Quadrature(size_t N);

        size_t N;
        std::vector<double> mu;  // cosine of each ring
        std::vector<double> Q;   // projected solid angle weight of each ring
    };

    // Two-terminal scattering operator of a slab (or the closed substrate).
    // Row index i is the outgoing ring, column index j the incident ring.
    // L_up[i]    = sum_j R[i,j] L_down[j] at the top terminal,
    // L_down[i]  = sum_j T[i,j] L_up[j]   at the bottom terminal.
    // Matrices are stored row-major with one RGB value per entry.
    struct Operator
    {
        Operator() : N(0) { }
        explicit Operator(size_t N);

        glm::dvec3& R(size_t i, size_t j) { return R_[i * N + j]; }
        glm::dvec3& T(size_t i, size_t j) { return T_[i * N + j]; }
        const glm::dvec3& R(size_t i, size_t j) const { return R_[i * N + j]; }
        const glm::dvec3& T(size_t i, size_t j) const { return T_[i * N + j]; }

        size_t size() const { return N; }

    private:
        size_t N;
        std::vector<glm::dvec3> R_, T_;
    };

    // Closed Lambertian substrate: upwelling radiance is substrate/pi times
    // the projected integral of the downward radiance. It has no transmission.
    Operator substrateOperator(const glm::dvec3& substrate, const Quadrature& quad);

    // Exact all-orders solution of the finite-dimensional radiative transfer
    // boundary value problem for one homogeneous isotropically scattering slab.
    Operator slabOperator(const OpticalLayer& layer, const Quadrature& quad);

    // Combines two adjacent operators, resolving the infinite series of
    // inter-layer round trips exactly. top is on the eye side of bottom.
    Operator combine(const Operator& top, const Operator& bottom);

    // Solves a full stack of layers over a closed Lambert substrate.
    // layers are ordered from the outside (eye side) to the inside.
    Operator solveStack(const std::vector<OpticalLayer>& layers,
                        const glm::dvec3& substrate, const Quadrature& quad);
}
