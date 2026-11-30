#ifndef FASTNOISEFLOW_H
#define FASTNOISEFLOW_H

#include "FastNoiseLite.h"

// Periodic 2D flow built from the rotated gradient of a periodic Perlin
// stream function psi: velocity v = (-dpsi/dy, dpsi/dx). The field is
// divergence free and repeats on the integer lattice periods.
class FastNoiseFlow
{
public:
    static constexpr int MaxOctaves = 4;

    struct Settings
    {
        int seed = 1337;
        float frequency = 0.05f;      // base (first octave) frequency
        float amplitude = 1.0f;       // velocity strength scale
        int periodX = 16;             // integer lattice period, X direction
        int periodY = 16;             // integer lattice period, Y direction
        int octaves = 1;              // 1..4
        float gain = 0.5f;            // per-octave amplitude accumulation
        int maxSteps = 1024;          // integration step budget
        float tolerance = 1e-4f;      // adaptive step error tolerance
    };

    struct Result
    {
        float outX = 0.0f;
        float outY = 0.0f;
        float dOutXdInX = 1.0f;
        float dOutXdInY = 0.0f;
        float dOutYdInX = 0.0f;
        float dOutYdInY = 1.0f;
    };

    FastNoiseFlow() = default;
    explicit FastNoiseFlow(const Settings& settings);

    const Settings& GetSettings() const { return mSettings; }
    void SetSettings(const Settings& settings);

    // Validate the configuration. Invalid periods, octave counts, budgets or
    // non-finite parameters are rejected.
    static bool ValidateSettings(const Settings& settings);

    // Flow (initial UV, signed time) -> unwrapped arrival UV and the 2x2
    // derivative of the arrival point with respect to the initial UV.
    // Negative time integrates backwards along the same velocity field.
    // On failure nothing is written and the caller's result is left untouched.
    bool Flow(float inX, float inY, float time, Result& result) const;

    // Velocity and its spatial Jacobian at an unwrapped position.
    void SampleVelocity(double x, double y,
                        double& vx, double& vy,
                        double& dvxdx, double& dvxdy,
                        double& dvydx, double& dvydy) const;

private:
    Settings mSettings;
    FastNoiseLite mNoise;
    float mFractalBounding = 1.0f;

    void ConfigureNoise();
};

#endif // FASTNOISEFLOW_H
