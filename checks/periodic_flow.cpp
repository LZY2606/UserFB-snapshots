// Periodic flow verification for FastNoiseFlow.
//
// Registered through task_review/check.h: no main() here, the review driver
// supplies main() and the TASK_CHECK reporter. Every run() function exercises
// real assertions and is grouped into normal / boundary / compatibility.

#include "task_review/check.h"

#include "Cpp/FastNoiseFlow.h"
#include "Cpp/FastNoiseLite.h"

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace
{
    constexpr int kSeed = 20260714;
    constexpr int kPX = 4;
    constexpr int kPY = 3;
    constexpr float kTime = 0.5f;
    constexpr float kTol = 1e-6f;
    constexpr int kBudget = 4000;

    float WrapPeriod(float x, int period)
    {
        float m = std::fmod(x, static_cast<float>(period));
        return m < 0.0f ? m + static_cast<float>(period) : m;
    }

    // Independent fixed-step RK4 trajectory kernel over the same velocity
    // field. Kept separate from the adaptive integrator under test and used
    // for both time signs. Records lattice-line and tile-seam crossings.
    struct ReferenceTrack
    {
        float x, y;
        int xLineCrossings;
        int yLineCrossings;
        bool visitedNegativeCellX;
        bool visitedPeriodCellX;
        bool visitedNegativeCellY;
        bool visitedPeriodCellY;
    };

    void ReferenceRK4(const FastNoiseFlow& flow, float u, float v, float t,
                      int steps, ReferenceTrack& track)
    {
        float h = t / static_cast<float>(steps);
        float x = u, y = v;
        int prevCellX = static_cast<int>(std::floor(x));
        int prevCellY = static_cast<int>(std::floor(y));
        track.xLineCrossings = 0;
        track.yLineCrossings = 0;
        track.visitedNegativeCellX = prevCellX < 0;
        track.visitedPeriodCellX = prevCellX >= kPX;
        track.visitedNegativeCellY = prevCellY < 0;
        track.visitedPeriodCellY = prevCellY >= kPY;

        for (int s = 0; s < steps; ++s)
        {
            float k1x, k1y, k2x, k2y, k3x, k3y, k4x, k4y;
            flow.Velocity(x, y, kPX, kPY, k1x, k1y);
            flow.Velocity(x + 0.5f * h * k1x, y + 0.5f * h * k1y, kPX, kPY, k2x, k2y);
            flow.Velocity(x + 0.5f * h * k2x, y + 0.5f * h * k2y, kPX, kPY, k3x, k3y);
            flow.Velocity(x + h * k3x, y + h * k3y, kPX, kPY, k4x, k4y);
            x += h / 6.0f * (k1x + 2.0f * k2x + 2.0f * k3x + k4x);
            y += h / 6.0f * (k1y + 2.0f * k2y + 2.0f * k3y + k4y);

            int cellX = static_cast<int>(std::floor(x));
            int cellY = static_cast<int>(std::floor(y));
            if (cellX != prevCellX) ++track.xLineCrossings;
            if (cellY != prevCellY) ++track.yLineCrossings;
            prevCellX = cellX;
            prevCellY = cellY;
            track.visitedNegativeCellX = track.visitedNegativeCellX || cellX < 0;
            track.visitedPeriodCellX = track.visitedPeriodCellX || cellX >= kPX;
            track.visitedNegativeCellY = track.visitedNegativeCellY || cellY < 0;
            track.visitedPeriodCellY = track.visitedPeriodCellY || cellY >= kPY;
        }
        track.x = x;
        track.y = y;
    }

    // Periodic texture color: the periodic stream function evaluated at the
    // unwrapped flow endpoint. It is periodic by construction and never folds
    // the trajectory itself.
    float TextureColor(const FastNoiseFlow& flow, const FastNoiseFlowResult& r)
    {
        return flow.StreamFunction(r.x, r.y, kPX, kPY);
    }

    FastNoiseFlow MakeFlow(int octaves)
    {
        FastNoiseFlow flow(kSeed);
        flow.SetFractalOctaves(octaves);
        flow.SetFractalGain(0.5f);
        return flow;
    }
}

// ----------------------------- normal group ---------------------------------

static int RunEndpointMatchesReference()
{
    FastNoiseFlow flow = MakeFlow(3);
    // A well-conditioned point (Jacobian entries of order 1) so the finite
    // difference check of the tangent stays inside float precision.
    const float u = -0.5f, v = 0.0f, t = 0.35f;

    FastNoiseFlowResult r;
    TASK_CHECK(flow.Flow(u, v, t, kPX, kPY, kBudget, kTol, r));
    TASK_CHECK(std::isfinite(r.x) && std::isfinite(r.y));

    // Independent small-step kernel, forward time.
    ReferenceTrack ref;
    ReferenceRK4(flow, u, v, t, 12000, ref);
    TASK_CHECK(std::fabs(ref.x - r.x) < 5e-5f);
    TASK_CHECK(std::fabs(ref.y - r.y) < 5e-5f);

    // Jacobian versus finite differences of UNWRAPPED endpoint coordinates.
    const float e = 1e-4f;
    ReferenceTrack refU, refV;
    ReferenceRK4(flow, u + e, v, t, 12000, refU);
    ReferenceRK4(flow, u, v + e, t, 12000, refV);
    const float fdDxdu = (refU.x - ref.x) / e;
    const float fdDydu = (refU.y - ref.y) / e;
    const float fdDxdv = (refV.x - ref.x) / e;
    const float fdDydv = (refV.y - ref.y) / e;
    TASK_CHECK(std::fabs(fdDxdu - r.dxdu) < 3e-2f);
    TASK_CHECK(std::fabs(fdDydu - r.dydu) < 3e-2f);
    TASK_CHECK(std::fabs(fdDxdv - r.dxdv) < 3e-2f);
    TASK_CHECK(std::fabs(fdDydv - r.dydv) < 3e-2f);
    return 0;
}

static int RunReverseTime()
{
    FastNoiseFlow flow = MakeFlow(3);
    const float u = -0.5f, v = 0.0f, t = 0.2f;

    FastNoiseFlowResult forward;
    TASK_CHECK(flow.Flow(u, v, t, kPX, kPY, kBudget, kTol, forward));

    // Negative time follows the same field backwards and returns home.
    FastNoiseFlowResult back;
    TASK_CHECK(flow.Flow(forward.x, forward.y, -t, kPX, kPY, kBudget, kTol, back));
    TASK_CHECK(std::fabs(back.x - u) < 5e-5f);
    TASK_CHECK(std::fabs(back.y - v) < 5e-5f);

    // Independent kernel integrating the reversed interval directly.
    ReferenceTrack reversed;
    ReferenceRK4(flow, forward.x, forward.y, -t, 12000, reversed);
    TASK_CHECK(std::fabs(reversed.x - u) < 5e-5f);
    TASK_CHECK(std::fabs(reversed.y - v) < 5e-5f);

    // Backward Jacobian is the inverse of the forward one (not the identity):
    // J_back * J_forward must compose to the identity.
    const float p00 = back.dxdu * forward.dxdu + back.dxdv * forward.dydu;
    const float p01 = back.dxdu * forward.dxdv + back.dxdv * forward.dydv;
    const float p10 = back.dydu * forward.dxdu + back.dydv * forward.dydu;
    const float p11 = back.dydu * forward.dxdv + back.dydv * forward.dydv;
    TASK_CHECK(std::fabs(p00 - 1.0f) < 1e-3f);
    TASK_CHECK(std::fabs(p11 - 1.0f) < 1e-3f);
    TASK_CHECK(std::fabs(p01) < 1e-3f);
    TASK_CHECK(std::fabs(p10) < 1e-3f);
    return 0;
}

static int RunIncompressible()
{
    FastNoiseFlow flow = MakeFlow(3);

    // A stream-function flow is divergence free; the analytic velocity
    // Jacobian trace is structurally zero everywhere.
    float traceMax = 0.0f;
    for (int i = 0; i < 25; ++i)
    {
        float x = -4.0f + 0.33f * i, y = -2.0f + 0.29f * i;
        float vx, vy, jxx, jxy, jyx, jyy;
        flow.VelocityWithJacobian(x, y, kPX, kPY, vx, vy, jxx, jxy, jyx, jyy);
        traceMax = std::fmax(traceMax, std::fabs(jxx + jyy));
    }
    TASK_CHECK(traceMax == 0.0f);

    // The integrated flow map therefore preserves area: det(J) == 1.
    FastNoiseFlowResult r;
    TASK_CHECK(flow.Flow(-1.1f, 0.7f, 1.2f, kPX, kPY, kBudget, kTol, r));
    const float det = r.dxdu * r.dydv - r.dxdv * r.dydu;
    TASK_CHECK(std::fabs(det - 1.0f) < 5e-3f);
    return 0;
}

// ---------------------------- boundary group --------------------------------

static int RunSeamCrossingPeriodicity()
{
    FastNoiseFlow flow = MakeFlow(3);

    // Start near a corner. The independent kernel confirms the base track
    // crosses several integer lattice lines and leaves the [0, period) cell
    // range through the negative side.
    const float u = 0.3f, v = 0.4f;
    ReferenceTrack track;
    ReferenceRK4(flow, u, v, 1.2f, 12000, track);
    TASK_CHECK(track.xLineCrossings >= 2);
    TASK_CHECK(track.visitedNegativeCellX);

    // Its whole-period translate runs through congruent cells beyond the tile
    // boundary, so the pair covers the seams on both sides of a tile.
    ReferenceTrack trackShifted;
    ReferenceRK4(flow, u + kPX, v, 1.2f, 12000, trackShifted);
    TASK_CHECK(trackShifted.xLineCrossings >= 2);
    TASK_CHECK(trackShifted.visitedPeriodCellX);
    // Translated endpoints differ by exactly the physical period.
    TASK_CHECK(std::fabs((trackShifted.x - track.x) - kPX) < 1e-3f);
    TASK_CHECK(std::fabs(trackShifted.y - track.y) < 1e-3f);

    // Same coverage for the y direction with a different starting corner.
    ReferenceTrack trackY, trackYShifted;
    ReferenceRK4(flow, 0.3f, 0.3f, 1.2f, 12000, trackY);
    ReferenceRK4(flow, 0.3f, 0.3f + kPY, 1.2f, 12000, trackYShifted);
    TASK_CHECK(trackY.yLineCrossings >= 2 && trackY.visitedNegativeCellY);
    TASK_CHECK(trackYShifted.yLineCrossings >= 2 && trackYShifted.visitedPeriodCellY);

    // Flow API: points a whole number of periods apart, including negative
    // offsets and multiple seams, return endpoints differing by that period.
    FastNoiseFlowResult r0, rPlus, rMinus;
    TASK_CHECK(flow.Flow(u, v, kTime, kPX, kPY, kBudget, kTol, r0));
    TASK_CHECK(flow.Flow(u + 2 * kPX, v - kPY, kTime, kPX, kPY, kBudget, kTol, rPlus));
    TASK_CHECK(flow.Flow(u - kPX, v + 3 * kPY, -kTime, kPX, kPY, kBudget, kTol, rMinus));
    FastNoiseFlowResult rMinusBase;
    TASK_CHECK(flow.Flow(u, v, -kTime, kPX, kPY, kBudget, kTol, rMinusBase));

    TASK_CHECK(std::fabs((rPlus.x - r0.x) - 2 * kPX) < 2e-4f);
    TASK_CHECK(std::fabs((rPlus.y - r0.y) + kPY) < 2e-4f);
    TASK_CHECK(std::fabs((rMinus.x - rMinusBase.x) + kPX) < 2e-4f);
    TASK_CHECK(std::fabs((rMinus.y - rMinusBase.y) - 3 * kPY) < 2e-4f);

    // Jacobians tile (same field derivative at congruent points).
    TASK_CHECK(std::fabs(rPlus.dxdu - r0.dxdu) < 1e-2f);
    TASK_CHECK(std::fabs(rPlus.dydv - r0.dydv) < 1e-2f);
    TASK_CHECK(std::fabs(rPlus.dxdv - r0.dxdv) < 1e-2f);
    TASK_CHECK(std::fabs(rPlus.dydu - r0.dydu) < 1e-2f);

    // Velocity itself is periodic across seams at negative coordinates.
    float vx0, vy0, vx1, vy1;
    flow.Velocity(-0.7f, 1.2f, kPX, kPY, vx0, vy0);
    flow.Velocity(-0.7f + 3 * kPX, 1.2f - 2 * kPY, kPX, kPY, vx1, vy1);
    TASK_CHECK(std::fabs(vx0 - vx1) < 1e-5f);
    TASK_CHECK(std::fabs(vy0 - vy1) < 1e-5f);
    return 0;
}

static int RunInvalidArgumentsPreserveOutput()
{
    FastNoiseFlow flow = MakeFlow(2);
    FastNoiseFlowResult sentinel;
    sentinel.x = sentinel.y = 98765.0f;
    sentinel.dxdu = sentinel.dxdv = sentinel.dydu = sentinel.dydv = -3.5f;

    FastNoiseFlowResult bad = sentinel;
    TASK_CHECK(!flow.Flow(0.1f, 0.2f, kTime, 0, kPY, kBudget, kTol, bad));
    TASK_CHECK(bad.x == sentinel.x && bad.dydv == sentinel.dydv);

    bad = sentinel;
    TASK_CHECK(!flow.Flow(0.1f, 0.2f, kTime, kPX, -2, kBudget, kTol, bad));
    TASK_CHECK(bad.y == sentinel.y && bad.dxdu == sentinel.dxdu);

    bad = sentinel;
    TASK_CHECK(!flow.Flow(0.1f, 0.2f, kTime, kPX, kPY, 0, kTol, bad));
    TASK_CHECK(bad.x == sentinel.x);

    bad = sentinel;
    TASK_CHECK(!flow.Flow(0.1f, 0.2f, kTime, kPX, kPY, kBudget, 0.0f, bad));
    TASK_CHECK(bad.x == sentinel.x);

    bad = sentinel;
    TASK_CHECK(!flow.Flow(0.1f, 0.2f, kTime, kPX, kPY, kBudget, -1.0f, bad));
    TASK_CHECK(bad.y == sentinel.y);

    // Budget too small for an extreme tolerance must fail, not truncate.
    bad = sentinel;
    TASK_CHECK(!flow.Flow(0.1f, 0.2f, kTime, kPX, kPY, 1, 1e-12f, bad));
    TASK_CHECK(bad.x == sentinel.x && bad.dxdv == sentinel.dxdv);

    // Non-finite input.
    bad = sentinel;
    const float nanv = std::nanf("");
    TASK_CHECK(!flow.Flow(nanv, 0.2f, kTime, kPX, kPY, kBudget, kTol, bad));
    TASK_CHECK(bad.x == sentinel.x);

    // Overflowing octave lattice period.
    bad = sentinel;
    TASK_CHECK(!flow.Flow(0.1f, 0.2f, kTime, INT32_MAX, kPY, kBudget, kTol, bad));
    TASK_CHECK(bad.y == sentinel.y);

    // Octave configuration rejects out-of-range values, keeps prior state.
    FastNoiseFlow cfg(kSeed);
    cfg.SetFractalOctaves(3);
    cfg.SetFractalOctaves(0);
    cfg.SetFractalOctaves(99);
    TASK_CHECK(cfg.GetFractalOctaves() == 3);
    return 0;
}

static int RunZeroTimeIdentity()
{
    FastNoiseFlow flow = MakeFlow(3);
    FastNoiseFlowResult r;
    TASK_CHECK(flow.Flow(-5.2f, 7.9f, 0.0f, kPX, kPY, 1, kTol, r));
    TASK_CHECK(r.x == -5.2f && r.y == 7.9f);
    TASK_CHECK(r.dxdu == 1.0f && r.dydv == 1.0f);
    TASK_CHECK(r.dxdv == 0.0f && r.dydu == 0.0f);

    // Negative tile coordinates at zero time are untouched.
    FastNoiseFlowResult r2;
    TASK_CHECK(flow.Flow(-3 * kPX - 0.4f, -2 * kPY - 0.6f, 0.0f, kPX, kPY, 1, kTol, r2));
    TASK_CHECK(r2.x == -3 * kPX - 0.4f && r2.y == -2 * kPY - 0.6f);
    return 0;
}

// -------------------------- compatibility group -----------------------------

static int RunTextureTilingGrid()
{
    FastNoiseFlow flow = MakeFlow(2);

    // Small grid of texture lookups. Colors use the periodic stream function
    // at the unwrapped flow endpoint.
    constexpr int N = 5;
    float colorBase[N][N];
    float colorTiled[N][N];
    float colorNegative[N][N];
    for (int i = 0; i < N; ++i)
    {
        for (int j = 0; j < N; ++j)
        {
            const float u = -1.7f + 0.9f * i;
            const float v = -1.2f + 0.7f * j;

            FastNoiseFlowResult r;
            TASK_CHECK(flow.Flow(u, v, kTime, kPX, kPY, kBudget, kTol, r));
            colorBase[i][j] = TextureColor(flow, r);
            TASK_CHECK(std::isfinite(colorBase[i][j]));

            // Repeated tiling: start shifted by whole periods.
            FastNoiseFlowResult rt;
            TASK_CHECK(flow.Flow(u + 2 * kPX, v - kPY, kTime, kPX, kPY, kBudget, kTol, rt));
            colorTiled[i][j] = TextureColor(flow, rt);

            // Negative-coordinate tile shift.
            FastNoiseFlowResult rn;
            TASK_CHECK(flow.Flow(u - kPX, v + 2 * kPY, kTime, kPX, kPY, kBudget, kTol, rn));
            colorNegative[i][j] = TextureColor(flow, rn);
        }
    }

    for (int i = 0; i < N; ++i)
    {
        for (int j = 0; j < N; ++j)
        {
            TASK_CHECK(std::fabs(colorTiled[i][j] - colorBase[i][j]) < 1e-4f);
            TASK_CHECK(std::fabs(colorNegative[i][j] - colorBase[i][j]) < 1e-4f);
        }
    }

    // Step-budget convergence: a coarse budget approaches the fine result.
    float coarseColor = 0.0f, fineColor = 0.0f;
    {
        FastNoiseFlowResult rc, rf;
        TASK_CHECK(flow.Flow(0.6f, -0.8f, kTime, kPX, kPY, 200, 1e-4f, rc));
        TASK_CHECK(flow.Flow(0.6f, -0.8f, kTime, kPX, kPY, kBudget, kTol, rf));
        coarseColor = TextureColor(flow, rc);
        fineColor = TextureColor(flow, rf);
        TASK_CHECK(std::fabs(coarseColor - fineColor) < 1e-3f);
    }

    // Seam continuity of the periodic texture versus the legacy rectangular
    // (non-tiling) Perlin block, which does not connect across the seam.
    FastNoiseFlow single = MakeFlow(1);
    const float eps = 1e-3f;
    const float periodicLeft = single.StreamFunction(kPX - eps, 0.55f, kPX, kPY);
    const float periodicRight = single.StreamFunction(-eps, 0.55f, kPX, kPY);
    TASK_CHECK(std::fabs(periodicLeft - periodicRight) < 1e-5f);

    FastNoiseLite legacy(kSeed);
    legacy.SetNoiseType(FastNoiseLite::NoiseType_Perlin);
    legacy.SetFractalType(FastNoiseLite::FractalType_None);
    legacy.SetFrequency(1.0f);
    const float legacyLeft = legacy.GetNoise(static_cast<float>(kPX) - eps, 0.55f);
    const float legacyRight = legacy.GetNoise(-eps, 0.55f);
    TASK_CHECK(std::isfinite(legacyLeft) && std::isfinite(legacyRight));
    TASK_CHECK(std::fabs(legacyLeft - legacyRight) > 0.05f);

    // Wrapped endpoint coordinates land inside the expected tile.
    FastNoiseFlowResult r;
    TASK_CHECK(flow.Flow(3.4f, 2.4f, kTime, kPX, kPY, kBudget, kTol, r));
    const float wx = WrapPeriod(r.x, kPX);
    const float wy = WrapPeriod(r.y, kPY);
    TASK_CHECK(wx >= 0.0f && wx < static_cast<float>(kPX));
    TASK_CHECK(wy >= 0.0f && wy < static_cast<float>(kPY));
    return 0;
}

static int RunLegacyPerlinUnchanged()
{
    // Inside a tile, away from seam-adjacent cells, the periodic lattice uses
    // the identical seed hash, gradient table and quintic interpolation as the
    // legacy non-periodic Perlin sampler.
    FastNoiseFlow single = MakeFlow(1);
    FastNoiseLite legacy(kSeed);
    legacy.SetNoiseType(FastNoiseLite::NoiseType_Perlin);
    legacy.SetFractalType(FastNoiseLite::FractalType_None);
    legacy.SetFrequency(1.0f);

    float maxDiff = 0.0f;
    for (float x = 0.4f; x < kPX - 1.0f; x += 0.37f)
    {
        for (float y = 0.4f; y < kPY - 1.0f; y += 0.31f)
        {
            const float periodic = single.StreamFunction(x, y, kPX, kPY);
            const float ordinary = legacy.GetNoise(x, y);
            maxDiff = std::fmax(maxDiff, std::fabs(periodic - ordinary));
        }
    }
    TASK_CHECK(maxDiff < 2e-6f);

    // Existing non-periodic configuration still samples and is aperiodic at
    // the candidate period, matching the baseline probe's expectations.
    FastNoiseLite baseline(kSeed);
    baseline.SetFrequency(1.0f);
    baseline.SetNoiseType(FastNoiseLite::NoiseType_Perlin);
    const float unwrapped = baseline.GetNoise(-0.25, 0.375);
    const float shifted = baseline.GetNoise(-0.25 + 8.0, 0.375);
    TASK_CHECK(std::isfinite(unwrapped) && std::isfinite(shifted));
    TASK_CHECK(std::fabs(unwrapped - shifted) > 1e-3f);
    return 0;
}

extern "C" const task_case task_cases[] = {
    {"normal", "endpoint_matches_reference", RunEndpointMatchesReference},
    {"normal", "reverse_time", RunReverseTime},
    {"normal", "incompressible", RunIncompressible},

    {"boundary", "seam_crossing_periodicity", RunSeamCrossingPeriodicity},
    {"boundary", "invalid_arguments_preserve_output", RunInvalidArgumentsPreserveOutput},
    {"boundary", "zero_time_identity", RunZeroTimeIdentity},

    {"compatibility", "texture_tiling_grid", RunTextureTilingGrid},
    {"compatibility", "legacy_perlin_unchanged", RunLegacyPerlinUnchanged},
};

extern "C" const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
