#include "FastNoiseFlow.h"

#include <cmath>
#include <cstdint>

namespace
{
    constexpr int MAX_OCTAVES = 4;

    bool Finite(float f) { return std::isfinite(f); }

    float ClampUnit(float f, float lo, float hi)
    {
        return f < lo ? lo : (f > hi ? hi : f);
    }
}

FastNoiseFlow::FastNoiseFlow(int seed)
    : mNoise(seed)
    , mVelocityScale(1.0f)
    , mOctaves(1)
    , mGain(0.5f)
{
    mNoise.SetNoiseType(FastNoiseLite::NoiseType_Perlin);
    mNoise.SetFractalType(FastNoiseLite::FractalType_None);
    mNoise.SetFrequency(1.0f); // the flow applies its own octave scaling
}

void FastNoiseFlow::SetVelocityScale(float scale) { mVelocityScale = scale; }

void FastNoiseFlow::SetFractalOctaves(int octaves)
{
    if (octaves >= 1 && octaves <= MAX_OCTAVES)
        mOctaves = octaves;
}

void FastNoiseFlow::SetFractalGain(float gain) { mGain = gain; }

bool FastNoiseFlow::ValidatePeriods(int periodX, int periodY) const
{
    if (periodX <= 0 || periodY <= 0)
        return false;
    // Every octave must keep an integer lattice period without overflow.
    const int maxLacunarity = 1 << (mOctaves - 1);
    if (periodX > INT32_MAX / maxLacunarity || periodY > INT32_MAX / maxLacunarity)
        return false;
    return true;
}

void FastNoiseFlow::EvaluateOctave(int octave, float x, float y,
                                   int periodX, int periodY,
                                   float& psi, float& dpsiX, float& dpsiY,
                                   float& d2XX, float& d2XY, float& d2YY) const
{
    const int lac = 1 << octave;
    const float freq = static_cast<float>(lac);
    const int px = periodX * lac;
    const int py = periodY * lac;

    const float sx = x * freq;
    const float sy = y * freq;

    float gx, gy, hxx, hxy, hyy;
    const float value = mNoise.SinglePerlinPeriodicDeriv2(
        mNoise.GetSeed() + octave, sx, sy, px, py,
        gx, gy, hxx, hxy, hyy);

    const float amp = std::pow(mGain, static_cast<float>(octave));
    psi += amp * value;
    // Chain rule: derivatives in lattice coordinates -> physical coordinates
    dpsiX += amp * gx * freq;
    dpsiY += amp * gy * freq;
    d2XX += amp * hxx * freq * freq;
    d2XY += amp * hxy * freq * freq;
    d2YY += amp * hyy * freq * freq;
}

float FastNoiseFlow::StreamFunction(float x, float y, int periodX, int periodY) const
{
    if (!ValidatePeriods(periodX, periodY) || !Finite(x) || !Finite(y))
        return 0.0f;

    float psi = 0.0f, dpsiX = 0.0f, dpsiY = 0.0f;
    float d2XX = 0.0f, d2XY = 0.0f, d2YY = 0.0f;
    for (int o = 0; o < mOctaves; ++o)
        EvaluateOctave(o, x, y, periodX, periodY, psi, dpsiX, dpsiY, d2XX, d2XY, d2YY);
    return psi;
}

void FastNoiseFlow::Velocity(float x, float y, int periodX, int periodY,
                             float& vx, float& vy) const
{
    float jxx, jxy, jyx, jyy;
    VelocityWithJacobian(x, y, periodX, periodY, vx, vy, jxx, jxy, jyx, jyy);
}

void FastNoiseFlow::VelocityWithJacobian(float x, float y, int periodX, int periodY,
                                         float& vx, float& vy,
                                         float& jxx, float& jxy,
                                         float& jyx, float& jyy) const
{
    vx = vy = jxx = jxy = jyx = jyy = 0.0f;
    if (!ValidatePeriods(periodX, periodY) || !Finite(x) || !Finite(y))
        return;

    float psi = 0.0f, dpsiX = 0.0f, dpsiY = 0.0f;
    float d2XX = 0.0f, d2XY = 0.0f, d2YY = 0.0f;
    for (int o = 0; o < mOctaves; ++o)
        EvaluateOctave(o, x, y, periodX, periodY, psi, dpsiX, dpsiY, d2XX, d2XY, d2YY);

    // v = (-dpsi/dy, dpsi/dx)
    vx = -mVelocityScale * dpsiY;
    vy = mVelocityScale * dpsiX;
    jxx = -mVelocityScale * d2XY; // dvx/dx
    jxy = -mVelocityScale * d2YY; // dvx/dy
    jyx = mVelocityScale * d2XX;  // dvy/dx
    jyy = mVelocityScale * d2XY;  // dvy/dy
}

namespace
{
    struct State
    {
        float x[2];
        float j[2][2]; // j[i][k] = d x_i / d q_k, q = (u, v)
    };

    struct FlowField
    {
        const FastNoiseFlow* flow;
        int px, py;

        void Eval(const float x[2], float v[2], float a[2][2]) const
        {
            float vx, vy, jxx, jxy, jyx, jyy;
            flow->VelocityWithJacobian(x[0], x[1], px, py, vx, vy, jxx, jxy, jyx, jyy);
            v[0] = vx;
            v[1] = vy;
            a[0][0] = jxx; a[0][1] = jxy;
            a[1][0] = jyx; a[1][1] = jyy;
        }
    };

    // Cash-Karp embedded RK4(5) stage on the coupled position/Jacobian ODE:
    //   dx/dt = V(x),  dJ/dt = A(x) J
    // Each tangent stage is the velocity Jacobian A(X_s) multiplied by that
    // stage's own Jacobian estimate J_s; it must never be A itself.
    void RKCKStep(const FlowField& field, const State& s, float h,
                  State& out5, State& errOut)
    {
        // Cash-Karp Butcher tableau (lower triangular stage coefficients)
        static const float A[6][6] = {
            {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f},
            {1.0f / 5.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f},
            {3.0f / 40.0f, 9.0f / 40.0f, 0.0f, 0.0f, 0.0f, 0.0f},
            {3.0f / 10.0f, -9.0f / 10.0f, 6.0f / 5.0f, 0.0f, 0.0f, 0.0f},
            {-11.0f / 54.0f, 5.0f / 2.0f, -70.0f / 27.0f, 35.0f / 27.0f, 0.0f, 0.0f},
            {1631.0f / 55296.0f, 175.0f / 512.0f, 575.0f / 13824.0f,
             44275.0f / 110592.0f, 253.0f / 4096.0f, 0.0f}
        };
        // Fifth-order weights (b2, b5 are zero)
        static const float B5[6] = {
            37.0f / 378.0f, 0.0f, 250.0f / 621.0f, 125.0f / 594.0f, 0.0f, 512.0f / 1771.0f
        };
        // Embedded fourth-order weights
        static const float B4[6] = {
            2825.0f / 27648.0f, 18575.0f / 48384.0f, 13525.0f / 55296.0f,
            277.0f / 14336.0f, 1.0f / 4.0f, 0.0f
        };

        float kx[6][2];   // velocity stages V(X_s)
        float kj[6][2][2]; // tangent stages A(X_s) J_s
        State stage;

        for (int stg = 0; stg < 6; ++stg)
        {
            for (int i = 0; i < 2; ++i)
            {
                stage.x[i] = s.x[i];
                for (int k = 0; k < 2; ++k)
                    stage.j[i][k] = s.j[i][k];
                for (int j = 0; j < stg; ++j)
                {
                    stage.x[i] += h * A[stg][j] * kx[j][i];
                    for (int k = 0; k < 2; ++k)
                        stage.j[i][k] += h * A[stg][j] * kj[j][i][k];
                }
            }

            float v[2], jac[2][2];
            field.Eval(stage.x, v, jac);
            for (int i = 0; i < 2; ++i)
            {
                kx[stg][i] = v[i];
                for (int k = 0; k < 2; ++k)
                {
                    float acc = 0.0f;
                    for (int m = 0; m < 2; ++m)
                        acc += jac[i][m] * stage.j[m][k]; // A * J_s
                    kj[stg][i][k] = acc;
                }
            }
        }

        for (int i = 0; i < 2; ++i)
        {
            float x5 = s.x[i], x4 = s.x[i];
            for (int j = 0; j < 6; ++j)
            {
                x5 += h * B5[j] * kx[j][i];
                x4 += h * B4[j] * kx[j][i];
            }
            out5.x[i] = x5;
            errOut.x[i] = x5 - x4;

            for (int k = 0; k < 2; ++k)
            {
                float j5 = s.j[i][k], j4 = s.j[i][k];
                for (int j = 0; j < 6; ++j)
                {
                    j5 += h * B5[j] * kj[j][i][k];
                    j4 += h * B4[j] * kj[j][i][k];
                }
                out5.j[i][k] = j5;
                errOut.j[i][k] = j5 - j4;
            }
        }
    }

    // Mixed absolute/relative error norm over position and Jacobian.
    float ErrorNorm(const State& err, const State& s, float posTol, float jacTol)
    {
        float norm = 0.0f;
        float posScale = posTol * (1.0f + std::fmax(std::fabs(s.x[0]), std::fabs(s.x[1])));
        for (int i = 0; i < 2; ++i)
            norm = std::fmax(norm, std::fabs(err.x[i]) / posScale);

        float jMag = 0.0f;
        for (int i = 0; i < 2; ++i)
            for (int k = 0; k < 2; ++k)
                jMag = std::fmax(jMag, std::fabs(s.j[i][k]));
        float jScale = jacTol * (1.0f + jMag);
        for (int i = 0; i < 2; ++i)
            for (int k = 0; k < 2; ++k)
                norm = std::fmax(norm, std::fabs(err.j[i][k]) / jScale);
        return norm;
    }
}

bool FastNoiseFlow::Flow(float u, float v, float t,
                         int periodX, int periodY,
                         int maxSteps, float tolerance,
                         FastNoiseFlowResult& out) const
{
    if (!Finite(u) || !Finite(v) || !Finite(t))
        return false;
    if (!Finite(mVelocityScale))
        return false;
    if (!Finite(mGain) || mOctaves < 1 || mOctaves > MAX_OCTAVES)
        return false;
    if (!ValidatePeriods(periodX, periodY))
        return false;
    if (maxSteps <= 0 || !Finite(tolerance) || tolerance <= 0.0f)
        return false;

    // Reject coordinates whose highest-octave lattice cell cannot be indexed
    // as an integer without losing precision.
    const float topLac = static_cast<float>(1 << (mOctaves - 1));
    if (std::fmax(std::fabs(u), std::fabs(v)) * topLac > 1.0e9f)
        return false;

    State state;
    state.x[0] = u;
    state.x[1] = v;
    for (int i = 0; i < 2; ++i)
        for (int k = 0; k < 2; ++k)
            state.j[i][k] = (i == k) ? 1.0f : 0.0f;

    if (t == 0.0f)
    {
        out.x = u;
        out.y = v;
        out.dxdu = state.j[0][0];
        out.dxdv = state.j[0][1];
        out.dydu = state.j[1][0];
        out.dydv = state.j[1][1];
        return true;
    }

    const FlowField field{ this, periodX, periodY };
    const float sign = t < 0.0f ? -1.0f : 1.0f;
    float remaining = std::fabs(t);
    float h = std::fmin(remaining, 1.0f);
    const float hMin = 1.0e-9f;
    // Tangent (Jacobian) tolerance: the variational equation integrates the
    // field Jacobian, whose high-frequency octaves scale with the lacunarity,
    // so its embedded error cannot meet the trajectory-level tolerance at the
    // same step size. The tangent is accurate to roughly the square root of
    // the position tolerance, which is also the level checkable against
    // finite differences of unwrapped trajectories.
    const float posTol = tolerance;
    const float jacTol = std::sqrt(tolerance);

    int accepted = 0;
    int attempts = 0;
    const int attemptBudget = maxSteps * 16 + 64;
    int shrinkAtMin = 0;

    while (remaining > 0.0f)
    {
        if (accepted >= maxSteps || attempts >= attemptBudget)
            return false;
        ++attempts;

        if (h > remaining)
            h = remaining;

        State next, error;
        RKCKStep(field, state, sign * h, next, error);

        bool finite = true;
        for (int i = 0; i < 2; ++i)
        {
            if (!Finite(next.x[i]))
                finite = false;
            for (int k = 0; k < 2; ++k)
                if (!Finite(next.j[i][k]))
                    finite = false;
        }
        if (!finite)
            return false;

        float err = ErrorNorm(error, state, posTol, jacTol);
        if (err <= 1.0f)
        {
            state = next;
            ++accepted;
            shrinkAtMin = 0;
            remaining -= h;

            float factor = 5.0f;
            if (err > 0.0f)
                factor = ClampUnit(0.9f * std::pow(err, -0.2f), 0.2f, 5.0f);
            h = std::fmin(h * factor, remaining > 0.0f ? remaining : h);
        }
        else
        {
            float factor = std::fmax(0.1f, 0.9f * std::pow(err, -0.2f));
            float hNext = h * factor;
            if (hNext < hMin)
            {
                // Refinement cannot shrink further; accept the step only if the
                // position itself still meets the requested tolerance, otherwise
                // the budget is genuinely insufficient.
                float posErr = 0.0f;
                float posScale = posTol * (1.0f + std::fmax(std::fabs(state.x[0]), std::fabs(state.x[1])));
                for (int i = 0; i < 2; ++i)
                    posErr = std::fmax(posErr, std::fabs(error.x[i]) / posScale);
                if (posErr > 1.0f || ++shrinkAtMin > 4)
                    return false;
                state = next;
                ++accepted;
                remaining -= h;
                hNext = hMin;
            }
            h = hNext;
        }
    }

    out.x = state.x[0];
    out.y = state.x[1];
    out.dxdu = state.j[0][0];
    out.dxdv = state.j[0][1];
    out.dydu = state.j[1][0];
    out.dydv = state.j[1][1];
    return true;
}
