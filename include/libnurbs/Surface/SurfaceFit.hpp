#pragma once

#include <array>
#include <cstddef>
#include <vector>
#include <libnurbs/Core/Typedefs.hpp>
#include <libnurbs/Surface/Surface.hpp>

namespace libnurbs
{
    /**
     * @brief One spatial sample used by FitSurfaceSamples.
     *
     * `uv` is the initial parameter correspondence (an approximation, in
     * general). The fitter may move it unless `fixed_uv` is true, in which
     * case the given parameter pair is used exactly and never optimized.
     * `weight` is the residual weight of this sample.
     */
    struct SurfaceFitSample
    {
        Vec3 target{};
        std::array<double, 2> uv{};
        double weight{1.0};
        bool fixed_uv{false};
    };

    /**
     * @brief Options for FitSurfaceSamples.
     *
     * All three regularization weights must be strictly positive. The
     * regularization reference is the initial surface / initial UV and is not
     * reset between iterations.
     */
    struct SurfaceFitOptions
    {
        double lambda_positions{1e-4};
        double lambda_weights{1e-4};
        double lambda_parameters{1e-6};
        double gradient_tolerance{1e-7};
        double initial_damping{1e-3};
        size_t max_iterations{80};
    };

    enum class FitStatus
    {
        Converged,
        IterationLimit,
        NoProgress
    };

    /**
     * @brief One entry of the optimization history.
     *
     * `global_dimension` is the number of optimization variables excluding the
     * sample-local UV components (i.e. 3N + (N-1)); `free_uv` is the number of
     * sample UV components that are actually linearized in this state.
     */
    struct SurfaceFitIteration
    {
        double energy{0.0};
        double projected_gradient{0.0};
        double damping{0.0};
        size_t global_dimension{0};
        size_t free_uv{0};
    };

    struct SurfaceFitResult
    {
        Surface surface{};
        std::vector<std::array<double, 2>> parameters{};
        FitStatus status{FitStatus::NoProgress};
        std::vector<SurfaceFitIteration> history{};
    };

    /**
     * @brief Jointly fit the control points, positive weights and per-sample
     *        parameters of a clamped rational Bezier surface.
     *
     * The parameters, control points and (log-)weights are updated in the same
     * coupled Gauss-Newton iteration; the sample UVs are not projected onto
     * the old surface and frozen. See README for the energy definition.
     *
     * Only degree-2 or degree-3 clamped rational Bezier surfaces on the unit
     * domain are supported. Invalid samples or options throw
     * std::invalid_argument.
     */
    [[nodiscard]] SurfaceFitResult FitSurfaceSamples(const Surface& initial,
                                                     const std::vector<SurfaceFitSample>& samples,
                                                     const SurfaceFitOptions& options);
}
