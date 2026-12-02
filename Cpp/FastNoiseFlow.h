#ifndef FASTNOISE_FLOW_H
#define FASTNOISE_FLOW_H

#include "FastNoiseLite.h"

// Endpoint of a periodic flow trajectory together with the 2x2 Jacobian of
// the endpoint with respect to the initial UV. All coordinates are unwrapped:
// crossing a tile seam keeps accumulating instead of folding back.
struct FastNoiseFlowResult
{
    float x;
    float y;
    float dxdu; // d(endpoint x) / d(initial u)
    float dydu; // d(endpoint y) / d(initial u)
    float dxdv; // d(endpoint x) / d(initial v)
    float dydv; // d(endpoint y) / d(initial v)
};

// Periodic 2D flow built from a Perlin stream function psi.
// Velocity is v = (-dpsi/dy, dpsi/dx), which is divergence free and tangent
// to the level sets of psi. The lattice wraps on explicit integer periods,
// so the velocity field repeats with the same physical period on every
// octave; positions and velocities are never hard-clamped to a tile.
class FastNoiseFlow
{
public:
    explicit FastNoiseFlow(int seed = 1337);

    // Overall multiplier applied to the velocity field.
    void SetVelocityScale(float scale);
    float GetVelocityScale() const { return mVelocityScale; }

    // Plain FBm: 1..4 octaves, fixed lacunarity 2. Each octave accumulates
    // amplitude by the gain (amp_octave = gain^octave), matching FastNoiseLite
    // semantics without its normalization bound.
    void SetFractalOctaves(int octaves);
    int GetFractalOctaves() const { return mOctaves; }
    void SetFractalGain(float gain);
    float GetFractalGain() const { return mGain; }

    int GetSeed() const { return mNoise.GetSeed(); }

    // Advance (u, v) along the velocity field for signed time t.
    // periodX/periodY are the positive integer lattice repeat counts of the
    // first octave (one physical tile spans that many lattice cells in each
    // direction); higher octaves use period * 2^octave cells so every octave
    // repeats with the same physical period. Points one whole period apart map
    // to points one whole period apart, with equal Jacobians. Integration uses
    // an embedded RK4(5) stepper with the given error tolerance and step
    // budget, integrating position and its tangent Jacobian together.
    // Negative time retraces the same field backwards.
    // Returns false (without modifying out) on invalid arguments, non-finite
    // values, or if the tolerance cannot be reached within maxSteps accepted
    // steps.
    bool Flow(float u, float v, float t,
              int periodX, int periodY,
              int maxSteps, float tolerance,
              FastNoiseFlowResult& out) const;

    // Periodic velocity at an unwrapped position.
    void Velocity(float x, float y, int periodX, int periodY,
                  float& vx, float& vy) const;

    // Periodic velocity and its Jacobian (dvx/dx, dvx/dy, dvy/dx, dvy/dy).
    void VelocityWithJacobian(float x, float y, int periodX, int periodY,
                              float& vx, float& vy,
                              float& jxx, float& jxy,
                              float& jyx, float& jyy) const;

    // Combined periodic stream function psi at an unwrapped position.
    float StreamFunction(float x, float y, int periodX, int periodY) const;

private:
    // One octave of the periodic stream function: value, gradient and Hessian
    // with respect to physical (unscaled) coordinates.
    void EvaluateOctave(int octave, float x, float y,
                        int periodX, int periodY,
                        float& psi, float& dpsiX, float& dpsiY,
                        float& d2XX, float& d2XY, float& d2YY) const;

    bool ValidatePeriods(int periodX, int periodY) const;

    FastNoiseLite mNoise;
    float mVelocityScale;
    int mOctaves;
    float mGain;
};

#endif // FASTNOISE_FLOW_H
