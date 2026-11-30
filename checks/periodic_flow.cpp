#include "task_review/check.h"

#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

#include "Cpp/FastNoiseFlow.h"
#include "Cpp/FastNoiseLite.h"

namespace
{
    // Independent small-step reference integrator. It only reuses the
    // velocity field (not FastNoiseFlow's adaptive integrator) and keeps the
    // coordinates unwrapped, so finite differences of its outputs validate
    // the returned 2x2 derivative directly.
    void ReferenceRK4(const FastNoiseFlow& flow, double x, double y,
                      double signedTime, double step,
                      double& outX, double& outY)
    {
        const int steps = (int)std::lround(std::fabs(signedTime / step));
        const double h = signedTime / steps;

        auto velocity = [&](double px, double py, double& vx, double& vy) {
            double a, b, c, d;
            flow.SampleVelocity(px, py, vx, vy, a, b, c, d);
        };

        for (int i = 0; i < steps; ++i)
        {
            double k1x, k1y, k2x, k2y, k3x, k3y, k4x, k4y;
            velocity(x, y, k1x, k1y);
            velocity(x + 0.5 * h * k1x, y + 0.5 * h * k1y, k2x, k2y);
            velocity(x + 0.5 * h * k2x, y + 0.5 * h * k2y, k3x, k3y);
            velocity(x + h * k3x, y + h * k3y, k4x, k4y);
            x += h / 6.0 * (k1x + 2.0 * k2x + 2.0 * k3x + k4x);
            y += h / 6.0 * (k1y + 2.0 * k2y + 2.0 * k3y + k4y);
        }
        outX = x;
        outY = y;
    }

    // Count integer lattice lines and physical tile seams crossed by the
    // independently integrated trajectory.
    void CountCrossings(const FastNoiseFlow& flow, const FastNoiseFlow::Settings& s,
                        double x, double y, double signedTime, double step,
                        int& latticeCrossings, int& seamCrossings)
    {
        const double physicalX = s.periodX / s.frequency;
        const int steps = (int)std::lround(std::fabs(signedTime / step));
        const double h = signedTime / steps;
        int prevLattice = (int)std::floor(x * s.frequency);
        int prevSeam = (int)std::floor(x / physicalX);
        latticeCrossings = 0;
        seamCrossings = 0;

        for (int i = 0; i < steps; ++i)
        {
            double vx, vy, a, b, c, d;
            flow.SampleVelocity(x, y, vx, vy, a, b, c, d);
            x += h * vx;
            y += h * vy;
            int lattice = (int)std::floor(x * s.frequency);
            int seam = (int)std::floor(x / physicalX);
            if (lattice != prevLattice) { ++latticeCrossings; prevLattice = lattice; }
            if (seam != prevSeam) { ++seamCrossings; prevSeam = seam; }
        }
    }

    FastNoiseFlow::Settings BaseSettings()
    {
        FastNoiseFlow::Settings s;
        s.seed = 20260930;
        s.frequency = 0.25f;
        s.amplitude = 1.0f;
        s.periodX = 8;
        s.periodY = 8;
        s.octaves = 1;
        s.gain = 0.5f;
        s.maxSteps = 256;
        s.tolerance = 1e-3f;
        return s;
    }

    constexpr float kStartX = 31.7f;   // 0.3 before the x=32 physical seam
    constexpr float kStartY = -0.6f;
    constexpr float kTime = 1.5f;
    constexpr double kRefStep = 0.002;
    constexpr double kFDEpsilon = 1e-4;

    // --- normal group -------------------------------------------------------

    int NormalFlowMatchesIndependentKernel()
    {
        FastNoiseFlow flow(BaseSettings());
        FastNoiseFlow::Result r;
        TASK_CHECK(flow.Flow(kStartX, kStartY, kTime, r));

        double refX, refY;
        ReferenceRK4(flow, kStartX, kStartY, kTime, kRefStep, refX, refY);
        TASK_CHECK(std::isfinite(r.outX) && std::isfinite(r.outY));
        TASK_CHECK(std::hypot(r.outX - refX, r.outY - refY) < 2e-5);

        // Jacobian from finite differences of unwrapped reference arrivals.
        double px, py, mx, my;
        ReferenceRK4(flow, kStartX + kFDEpsilon, kStartY, kTime, kRefStep, px, py);
        ReferenceRK4(flow, kStartX - kFDEpsilon, kStartY, kTime, kRefStep, mx, my);
        double jxx = (px - mx) / (2 * kFDEpsilon);
        double jyx = (py - my) / (2 * kFDEpsilon);
        ReferenceRK4(flow, kStartX, kStartY + kFDEpsilon, kTime, kRefStep, px, py);
        ReferenceRK4(flow, kStartX, kStartY - kFDEpsilon, kTime, kRefStep, mx, my);
        double jxy = (px - mx) / (2 * kFDEpsilon);
        double jyy = (py - my) / (2 * kFDEpsilon);

        TASK_CHECK(std::fabs(jxx - r.dOutXdInX) < 5e-4);
        TASK_CHECK(std::fabs(jxy - r.dOutXdInY) < 5e-4);
        TASK_CHECK(std::fabs(jyx - r.dOutYdInX) < 5e-4);
        TASK_CHECK(std::fabs(jyy - r.dOutYdInY) < 5e-4);
        TASK_CHECK(std::isfinite(r.dOutXdInX) && std::isfinite(r.dOutXdInY) &&
                   std::isfinite(r.dOutYdInX) && std::isfinite(r.dOutYdInY));
        return 0;
    }

    int NormalSeamPeriodicityPositionAndJacobian()
    {
        const FastNoiseFlow::Settings s = BaseSettings();
        FastNoiseFlow flow(s);
        const float physicalX = s.periodX / s.frequency;
        const float physicalY = s.periodY / s.frequency;

        int latticeCrossings = 0;
        int seamCrossings = 0;
        CountCrossings(flow, s, kStartX, kStartY, kTime, kRefStep,
                       latticeCrossings, seamCrossings);
        // The fixed input is chosen to cross both a lattice line and a tile seam.
        TASK_CHECK(latticeCrossings > 0 && seamCrossings > 0);

        FastNoiseFlow::Result base;
        TASK_CHECK(flow.Flow(kStartX, kStartY, kTime, base));

        struct Shift { float dx; float dy; };
        const Shift shifts[] = {
            { physicalX, 0.0f },
            { 0.0f, physicalY },
            { -2.0f * physicalX, 3.0f * physicalY },
        };
        for (const Shift& shift : shifts)
        {
            FastNoiseFlow::Result shifted;
            TASK_CHECK(flow.Flow(kStartX + shift.dx, kStartY + shift.dy, kTime, shifted));
            TASK_CHECK(std::fabs(shifted.outX - (base.outX + shift.dx)) < 1e-6);
            TASK_CHECK(std::fabs(shifted.outY - (base.outY + shift.dy)) < 1e-6);
            TASK_CHECK(std::fabs(shifted.dOutXdInX - base.dOutXdInX) < 1e-6);
            TASK_CHECK(std::fabs(shifted.dOutXdInY - base.dOutXdInY) < 1e-6);
            TASK_CHECK(std::fabs(shifted.dOutYdInX - base.dOutYdInX) < 1e-6);
            TASK_CHECK(std::fabs(shifted.dOutYdInY - base.dOutYdInY) < 1e-6);
        }
        return 0;
    }

    int NormalNegativeTimeBacktracksSameField()
    {
        FastNoiseFlow flow(BaseSettings());
        FastNoiseFlow::Result forward;
        TASK_CHECK(flow.Flow(kStartX, kStartY, kTime, forward));

        FastNoiseFlow::Result back;
        TASK_CHECK(flow.Flow(forward.outX, forward.outY, -kTime, back));
        TASK_CHECK(std::fabs(back.outX - kStartX) < 1e-5);
        TASK_CHECK(std::fabs(back.outY - kStartY) < 1e-5);

        // Independent kernel: integrating with negative time from the start
        // must trace the same field backwards and match the reversed forward
        // reference trajectory.
        double fwdX, fwdY, backX, backY;
        ReferenceRK4(flow, kStartX, kStartY, kTime, kRefStep, fwdX, fwdY);
        ReferenceRK4(flow, fwdX, fwdY, -kTime, kRefStep, backX, backY);
        TASK_CHECK(std::fabs(backX - kStartX) < 1e-5);
        TASK_CHECK(std::fabs(backY - kStartY) < 1e-5);

        double directBackX, directBackY;
        ReferenceRK4(flow, kStartX, kStartY, -kTime, kRefStep, directBackX, directBackY);
        TASK_CHECK(std::isfinite(directBackX) && std::isfinite(directBackY));

        // Library negative-time integration from the same start follows the
        // same velocity field backwards and agrees with the reference kernel.
        FastNoiseFlow::Result directLibraryBack;
        TASK_CHECK(flow.Flow(kStartX, kStartY, -kTime, directLibraryBack));
        TASK_CHECK(std::hypot(directLibraryBack.outX - directBackX,
                              directLibraryBack.outY - directBackY) < 2e-5);
        return 0;
    }

    int NormalFourOctaveFBmPeriodic()
    {
        FastNoiseFlow::Settings s = BaseSettings();
        s.octaves = 4;
        FastNoiseFlow flow(s);
        const double physicalX = s.periodX / s.frequency;
        const double physicalY = s.periodY / s.frequency;

        // Every octave generates the same physical period, so the summed
        // velocity field must repeat exactly.
        double vx, vy, a, b, c, d;
        flow.SampleVelocity(1.3, -2.7, vx, vy, a, b, c, d);
        double vx2, vy2;
        flow.SampleVelocity(1.3 + 2.0 * physicalX, -2.7 - 3.0 * physicalY,
                            vx2, vy2, a, b, c, d);
        TASK_CHECK(vx == vx2 && vy == vy2);

        FastNoiseFlow::Result r, shifted;
        TASK_CHECK(flow.Flow(2.5f, -9.1f, 0.7f, r));
        TASK_CHECK(flow.Flow(2.5f + (float)physicalX, -9.1f + (float)physicalY, 0.7f, shifted));
        TASK_CHECK(std::fabs(shifted.outX - (r.outX + (float)physicalX)) < 1e-6);
        TASK_CHECK(std::fabs(shifted.outY - (r.outY + (float)physicalY)) < 1e-6);
        TASK_CHECK(std::fabs(shifted.dOutXdInX - r.dOutXdInX) < 1e-6);
        TASK_CHECK(std::fabs(shifted.dOutYdInY - r.dOutYdInY) < 1e-6);
        return 0;
    }

    // --- boundary group -----------------------------------------------------

    int BoundaryZeroTimeIsIdentity()
    {
        FastNoiseFlow flow(BaseSettings());
        FastNoiseFlow::Result r;
        TASK_CHECK(flow.Flow(3.3f, -1.2f, 0.0f, r));
        TASK_CHECK(r.outX == 3.3f && r.outY == -1.2f);
        TASK_CHECK(r.dOutXdInX == 1.0f && r.dOutYdInY == 1.0f);
        TASK_CHECK(r.dOutXdInY == 0.0f && r.dOutYdInX == 0.0f);
        return 0;
    }

    int BoundaryInvalidSettingsKeepCallerResult()
    {
        const FastNoiseFlow::Result sentinel{ -7.0f, -7.0f, -7.0f, -7.0f, -7.0f, -7.0f };

        auto rejected = [&](FastNoiseFlow::Settings broken) {
            FastNoiseFlow flow(broken);
            FastNoiseFlow::Result r = sentinel;
            if (flow.Flow(1.0f, 1.0f, 1.0f, r)) return false;
            return r.outX == sentinel.outX && r.outY == sentinel.outY &&
                   r.dOutXdInX == sentinel.dOutXdInX && r.dOutYdInY == sentinel.dOutYdInY;
        };

        FastNoiseFlow::Settings s = BaseSettings();
        s.periodX = 0;                 TASK_CHECK(rejected(s));
        s = BaseSettings(); s.periodY = -4; TASK_CHECK(rejected(s));
        s = BaseSettings(); s.octaves = 0;  TASK_CHECK(rejected(s));
        s = BaseSettings(); s.octaves = 5;  TASK_CHECK(rejected(s));
        s = BaseSettings(); s.tolerance = 0.0f; TASK_CHECK(rejected(s));
        s = BaseSettings(); s.frequency = -0.25f; TASK_CHECK(rejected(s));
        s = BaseSettings(); s.maxSteps = 0; TASK_CHECK(rejected(s));
        s = BaseSettings(); s.gain = -0.5f; TASK_CHECK(rejected(s));

        FastNoiseFlow flow(BaseSettings());
        FastNoiseFlow::Result r = sentinel;
        const float nan = std::numeric_limits<float>::quiet_NaN();
        TASK_CHECK(!flow.Flow(nan, 1.0f, 1.0f, r));
        TASK_CHECK(r.outX == sentinel.outX);
        TASK_CHECK(!flow.Flow(1.0f, 1.0f, nan, r));
        TASK_CHECK(r.outY == sentinel.outY);
        return 0;
    }

    int BoundaryExhaustedBudgetKeepsResult()
    {
        FastNoiseFlow::Settings s = BaseSettings();
        s.maxSteps = 1;
        FastNoiseFlow starved(s);
        const FastNoiseFlow::Result sentinel{ -9.0f, -9.0f, -9.0f, -9.0f, -9.0f, -9.0f };
        FastNoiseFlow::Result r = sentinel;
        TASK_CHECK(!starved.Flow(kStartX, kStartY, 50.0f, r));
        TASK_CHECK(r.outX == sentinel.outX && r.outY == sentinel.outY);
        TASK_CHECK(r.dOutXdInX == sentinel.dOutXdInX);

        // The same trajectory succeeds once the budget covers the integration.
        FastNoiseFlow funded(BaseSettings());
        FastNoiseFlow::Result good;
        TASK_CHECK(funded.Flow(kStartX, kStartY, kTime, good));
        double refX, refY;
        ReferenceRK4(funded, kStartX, kStartY, kTime, kRefStep, refX, refY);
        TASK_CHECK(std::hypot(good.outX - refX, good.outY - refY) < 2e-5);
        return 0;
    }

    int BoundaryNegativeCoordsAndMultipleSeams()
    {
        const FastNoiseFlow::Settings s = BaseSettings();
        FastNoiseFlow flow(s);
        const float physicalX = s.periodX / s.frequency;
        const float physicalY = s.periodY / s.frequency;

        FastNoiseFlow::Result negative;
        TASK_CHECK(flow.Flow(-37.3f, -45.2f, kTime, negative));
        TASK_CHECK(std::isfinite(negative.outX) && std::isfinite(negative.outY));

        FastNoiseFlow::Result equivalent;
        TASK_CHECK(flow.Flow(-37.3f + 2.0f * physicalX, -45.2f + 2.0f * physicalY,
                             kTime, equivalent));
        // Magnitudes near 40 have a float ULP around 4e-6, so compare against
        // floating-point precision rather than the near-seam 1e-6 tolerance.
        TASK_CHECK(std::fabs(equivalent.outX - (negative.outX + 2.0f * physicalX)) < 2e-5);
        TASK_CHECK(std::fabs(equivalent.outY - (negative.outY + 2.0f * physicalY)) < 2e-5);
        TASK_CHECK(std::fabs(equivalent.dOutXdInY - negative.dOutXdInY) < 2e-5);
        TASK_CHECK(std::fabs(equivalent.dOutYdInX - negative.dOutYdInX) < 2e-5);

        // A point far across several negative seams maps back onto the same
        // physical tile as its unwrapped counterpart.
        auto wrap = [](double u, double p) {
            double r = std::fmod(u, p);
            return r < 0 ? r + p : r;
        };
        TASK_CHECK(std::fabs(wrap(equivalent.outX, physicalX) -
                             wrap(negative.outX, physicalX)) < 1e-5);
        return 0;
    }

    // --- compatibility group ------------------------------------------------

    int CompatibilityNonPeriodicKernelMatchesGetNoise()
    {
        FastNoiseLite noise(777);
        noise.SetNoiseType(FastNoiseLite::NoiseType_Perlin);
        noise.SetFrequency(1.0f);

        // Non-positive periods select the ordinary lattice; the periodic
        // derivative kernel must then reproduce the existing Perlin value.
        double maxDiff = 0.0;
        for (double x = -3.2; x < 3.0; x += 0.37)
        {
            for (double y = -2.1; y < 2.7; y += 0.41)
            {
                float value, gx, gy;
                noise.SinglePerlinGradPeriodic(777, x, y, 0, 0, value, gx, gy);
                maxDiff = std::fmax(maxDiff, std::fabs(value - noise.GetNoise((float)x, (float)y)));
            }
        }
        TASK_CHECK(maxDiff < 2e-6);

        // Baseline behavior of the untouched non-periodic sampler, mirroring
        // checks/source_probe.cpp with its fixed seed.
        FastNoiseLite baseline(17);
        baseline.SetFrequency(1.0f);
        baseline.SetNoiseType(FastNoiseLite::NoiseType_Perlin);
        const float unwrapped = baseline.GetNoise(-0.25, 0.375);
        const float atCandidatePeriod = baseline.GetNoise(-0.25 + 8.0, 0.375);
        TASK_CHECK(std::isfinite(unwrapped) && std::isfinite(atCandidatePeriod));
        TASK_CHECK(std::fabs(unwrapped - atCandidatePeriod) > 1e-3f);
        baseline.SetFractalType(FastNoiseLite::FractalType_FBm);
        baseline.SetFractalOctaves(3);
        baseline.SetFractalLacunarity(2.0f);
        const float multi = baseline.GetNoise(-0.25, 0.375);
        TASK_CHECK(std::isfinite(multi) && std::fabs(multi - unwrapped) > 1e-3f);
        return 0;
    }

    int CompatibilityTiledTextureGridConverges()
    {
        const FastNoiseFlow::Settings s = BaseSettings();
        FastNoiseFlow flow(s);
        const double physicalX = s.periodX / s.frequency;
        const double physicalY = s.periodY / s.frequency;

        FastNoiseLite texture(424242);
        texture.SetNoiseType(FastNoiseLite::NoiseType_Perlin);
        texture.SetFrequency(2.0f);

        auto wrap = [](double u, double p) {
            double r = std::fmod(u, p);
            return r < 0 ? r + p : r;
        };
        auto sampleColor = [&](double u, double v) {
            return (double)texture.GetNoise((float)wrap(u, physicalX),
                                            (float)wrap(v, physicalY));
        };

        const int n = 12;
        std::vector<double> reference(n * n);
        double periodicSeamError = 0.0;
        double negativeTileError = 0.0;
        double legacyBlockSeamMin = std::numeric_limits<double>::infinity();

        for (int i = 0; i < n; ++i)
        {
            for (int j = 0; j < n; ++j)
            {
                double u = (i + 0.3) / n * physicalX;
                double v = (j + 0.7) / n * physicalY;

                FastNoiseFlow::Result r;
                TASK_CHECK(flow.Flow((float)u, (float)v, 1.1f, r));
                double color = sampleColor(r.outX, r.outY);
                reference[i * n + j] = color;

                FastNoiseFlow::Result tiled;
                TASK_CHECK(flow.Flow((float)(u + physicalX), (float)(v - physicalY), 1.1f, tiled));
                periodicSeamError = std::fmax(periodicSeamError,
                                              std::fabs(color - sampleColor(tiled.outX, tiled.outY)));

                FastNoiseFlow::Result negative;
                TASK_CHECK(flow.Flow((float)(u - 3.0 * physicalX), (float)(v + 2.0 * physicalY),
                                     1.1f, negative));
                negativeTileError = std::fmax(negativeTileError,
                                               std::fabs(color - sampleColor(negative.outX, negative.outY)));

                // The old rectangular noise block does not honor the period.
                double block = texture.GetNoise((float)u, (float)v);
                double blockShifted = texture.GetNoise((float)(u + physicalX), (float)v);
                legacyBlockSeamMin = std::fmin(legacyBlockSeamMin, std::fabs(block - blockShifted));
            }
        }

        TASK_CHECK(periodicSeamError < 1e-4);
        TASK_CHECK(negativeTileError < 1e-4);
        TASK_CHECK(std::isfinite(legacyBlockSeamMin));
        TASK_CHECK(legacyBlockSeamMin > 5e-5);
        TASK_CHECK(legacyBlockSeamMin > 5.0 * periodicSeamError);

        // Raising the step budget must not change any converged grid color.
        const int budgets[] = { 128, 192, 512 };
        for (int budget : budgets)
        {
            FastNoiseFlow::Settings bigger = s;
            bigger.maxSteps = budget;
            FastNoiseFlow converged(bigger);
            double gridError = 0.0;
            for (int i = 0; i < n; ++i)
            {
                for (int j = 0; j < n; ++j)
                {
                    double u = (i + 0.3) / n * physicalX;
                    double v = (j + 0.7) / n * physicalY;
                    FastNoiseFlow::Result r;
                    TASK_CHECK(converged.Flow((float)u, (float)v, 1.1f, r));
                    gridError = std::fmax(gridError,
                                          std::fabs(reference[i * n + j] - sampleColor(r.outX, r.outY)));
                }
            }
            TASK_CHECK(gridError < 1e-9);
        }
        return 0;
    }
}

extern "C" const struct task_case task_cases[] = {
    { "normal", "flow_matches_independent_kernel", NormalFlowMatchesIndependentKernel },
    { "normal", "seam_periodicity_position_jacobian", NormalSeamPeriodicityPositionAndJacobian },
    { "normal", "negative_time_backtracks_same_field", NormalNegativeTimeBacktracksSameField },
    { "normal", "four_octave_fbm_periodic", NormalFourOctaveFBmPeriodic },
    { "boundary", "zero_time_is_identity", BoundaryZeroTimeIsIdentity },
    { "boundary", "invalid_settings_keep_caller_result", BoundaryInvalidSettingsKeepCallerResult },
    { "boundary", "exhausted_budget_keeps_result", BoundaryExhaustedBudgetKeepsResult },
    { "boundary", "negative_coords_multiple_seams", BoundaryNegativeCoordsAndMultipleSeams },
    { "compatibility", "nonperiodic_kernel_matches_getnoise", CompatibilityNonPeriodicKernelMatchesGetNoise },
    { "compatibility", "tiled_texture_grid_converges", CompatibilityTiledTextureGridConverges },
};

extern "C" const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
