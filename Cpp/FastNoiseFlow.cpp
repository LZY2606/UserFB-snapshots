#include "FastNoiseFlow.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace
{
    bool IsFinite(float v) { return std::isfinite(v); }

    // Cash-Karp RK45 coefficients
    constexpr double CK_A21 = 1.0 / 5.0;
    constexpr double CK_A31 = 3.0 / 40.0;
    constexpr double CK_A32 = 9.0 / 40.0;
    constexpr double CK_A41 = 3.0 / 10.0;
    constexpr double CK_A42 = -9.0 / 10.0;
    constexpr double CK_A43 = 6.0 / 5.0;
    constexpr double CK_A51 = -11.0 / 54.0;
    constexpr double CK_A52 = 5.0 / 2.0;
    constexpr double CK_A53 = -70.0 / 27.0;
    constexpr double CK_A54 = 35.0 / 27.0;
    constexpr double CK_A61 = 1631.0 / 55296.0;
    constexpr double CK_A62 = 175.0 / 512.0;
    constexpr double CK_A63 = 575.0 / 13824.0;
    constexpr double CK_A64 = 44275.0 / 110592.0;
    constexpr double CK_A65 = 253.0 / 4096.0;

    // 5th order weights
    constexpr double CK_B1 = 37.0 / 378.0;
    constexpr double CK_B3 = 250.0 / 621.0;
    constexpr double CK_B4 = 125.0 / 594.0;
    constexpr double CK_B6 = 512.0 / 1771.0;

    // 4th order weights (embedded estimate)
    constexpr double CK_BS1 = 2825.0 / 27648.0;
    constexpr double CK_BS2 = 18575.0 / 48384.0;
    constexpr double CK_BS3 = 13525.0 / 55296.0;
    constexpr double CK_BS4 = 277.0 / 14336.0;
    constexpr double CK_BS5 = 1.0 / 4.0;
    constexpr double CK_BS6 = 1.0 / 5.0;

    struct State
    {
        double x, y;
        double j00, j01, j10, j11;
    };

    struct Deriv
    {
        double dx, dy;
        double dj00, dj01, dj10, dj11;
    };
}

FastNoiseFlow::FastNoiseFlow(const Settings& settings)
    : mSettings(settings)
{
    ConfigureNoise();
}

void FastNoiseFlow::SetSettings(const Settings& settings)
{
    mSettings = settings;
    ConfigureNoise();
}

bool FastNoiseFlow::ValidateSettings(const Settings& s)
{
    if (!IsFinite(s.frequency) || s.frequency <= 0.0f) return false;
    if (!IsFinite(s.amplitude)) return false;
    if (!IsFinite(s.gain) || s.gain < 0.0f) return false;
    if (!IsFinite(s.tolerance) || s.tolerance <= 0.0f) return false;
    if (s.octaves < 1 || s.octaves > MaxOctaves) return false;
    if (s.maxSteps < 1) return false;
    if (s.periodX < 1 || s.periodY < 1) return false;

    // Every octave doubles the integer lattice period while keeping the same
    // physical period; make sure the shifted periods stay representable.
    const int shift = s.octaves - 1;
    if (s.periodX > (std::numeric_limits<int>::max() >> shift)) return false;
    if (s.periodY > (std::numeric_limits<int>::max() >> shift)) return false;
    return true;
}

void FastNoiseFlow::ConfigureNoise()
{
    mNoise.SetSeed(mSettings.seed);
    mNoise.SetNoiseType(FastNoiseLite::NoiseType_Perlin);
    mNoise.SetFractalType(FastNoiseLite::FractalType_None);
    mNoise.SetFrequency(1.0f);

    // Same accumulation rule as FastNoiseLite::CalculateFractalBounding.
    float gain = std::fabs(mSettings.gain);
    float amp = gain;
    float ampFractal = 1.0f;
    for (int i = 1; i < mSettings.octaves; ++i)
    {
        ampFractal += amp;
        amp *= gain;
    }
    mFractalBounding = 1.0f / ampFractal;
}

void FastNoiseFlow::SampleVelocity(double x, double y,
                                   double& vx, double& vy,
                                   double& dvxdx, double& dvxdy,
                                   double& dvydx, double& dvydy) const
{
    double psiY = 0.0;
    double psiX = 0.0;
    double psiXX = 0.0;
    double psiXY = 0.0;
    double psiYY = 0.0;

    const int octaves = mSettings.octaves;
    double freq = mSettings.frequency;
    double amp = mFractalBounding;
    int periodX = mSettings.periodX;
    int periodY = mSettings.periodY;
    int seed = mSettings.seed;

    for (int i = 0; i < octaves; ++i)
    {
        float value, gx, gy, hxx, hxy, hyy;
        mNoise.SinglePerlinGradHessianPeriodic(seed, x * freq, y * freq,
                                               periodX, periodY,
                                               value, gx, gy, hxx, hxy, hyy);

        const double a = amp * mSettings.amplitude;
        // Chain rule for the frequency scaling of this octave.
        psiX += a * gx * freq;
        psiY += a * gy * freq;
        psiXX += a * hxx * freq * freq;
        psiXY += a * hxy * freq * freq;
        psiYY += a * hyy * freq * freq;

        ++seed;
        amp *= mSettings.gain;
        freq *= 2.0;
        periodX <<= 1;   // lacunarity 2: same physical period
        periodY <<= 1;
    }

    // v = (-dpsi/dy, dpsi/dx)
    vx = -psiY;
    vy = psiX;
    dvxdx = -psiXY;
    dvxdy = -psiYY;
    dvydx = psiXX;
    dvydy = psiXY;
}

bool FastNoiseFlow::Flow(float inX, float inY, float time, Result& result) const
{
    if (!ValidateSettings(mSettings)) return false;
    if (!IsFinite(inX) || !IsFinite(inY) || !IsFinite(time)) return false;

    if (time == 0.0f)
    {
        result.outX = inX;
        result.outY = inY;
        result.dOutXdInX = 1.0f;
        result.dOutXdInY = 0.0f;
        result.dOutYdInX = 0.0f;
        result.dOutYdInY = 1.0f;
        return true;
    }

    auto derive = [this](const State& s, Deriv& d)
    {
        double vx, vy, a00, a01, a10, a11;
        SampleVelocity(s.x, s.y, vx, vy, a00, a01, a10, a11);
        d.dx = vx;
        d.dy = vy;
        d.dj00 = a00 * s.j00 + a01 * s.j10;
        d.dj01 = a00 * s.j01 + a01 * s.j11;
        d.dj10 = a10 * s.j00 + a11 * s.j10;
        d.dj11 = a10 * s.j01 + a11 * s.j11;
    };

    State state{ inX, inY, 1.0, 0.0, 0.0, 1.0 };
    const double direction = time > 0.0 ? 1.0 : -1.0;
    const double totalTime = std::fabs((double)time);
    double travelled = 0.0;
    const double tol = mSettings.tolerance;
    int attempts = 0;

    Deriv k1, k2, k3, k4, k5, k6;
    derive(state, k1);

    // Hairer-style initial step size heuristic so adaptivity does not burn
    // the step budget shrinking an over-large first guess.
    auto normDeriv = [](const Deriv& d) {
        return std::sqrt(d.dx * d.dx + d.dy * d.dy +
                         d.dj00 * d.dj00 + d.dj01 * d.dj01 +
                         d.dj10 * d.dj10 + d.dj11 * d.dj11);
    };
    auto normState = [](const State& s) {
        return std::sqrt(s.x * s.x + s.y * s.y +
                         s.j00 * s.j00 + s.j01 * s.j01 +
                         s.j10 * s.j10 + s.j11 * s.j11);
    };
    double d0 = normState(state);
    double d1 = normDeriv(k1);
    double h = (d0 < 1e-5 || d1 < 1e-5) ? 1e-6 : 0.01 * d0 / d1;
    h = std::min(h, totalTime);
    State euler{ state.x + direction * h * k1.dx,
                 state.y + direction * h * k1.dy,
                 state.j00 + direction * h * k1.dj00,
                 state.j01 + direction * h * k1.dj01,
                 state.j10 + direction * h * k1.dj10,
                 state.j11 + direction * h * k1.dj11 };
    Deriv kEuler;
    derive(euler, kEuler);
    double d2 = std::sqrt(
        ((kEuler.dx - k1.dx) * (kEuler.dx - k1.dx) +
         (kEuler.dy - k1.dy) * (kEuler.dy - k1.dy) +
         (kEuler.dj00 - k1.dj00) * (kEuler.dj00 - k1.dj00) +
         (kEuler.dj01 - k1.dj01) * (kEuler.dj01 - k1.dj01) +
         (kEuler.dj10 - k1.dj10) * (kEuler.dj10 - k1.dj10) +
         (kEuler.dj11 - k1.dj11) * (kEuler.dj11 - k1.dj11))) / h;
    double h1;
    if (std::fmax(d1, d2) <= 1e-15)
        h1 = std::fmax(1e-6, h * 1e-3);
    else
        h1 = std::pow(0.01 / std::fmax(d1, d2), 0.2);
    h = std::min(std::min(100.0 * h, h1), totalTime);

    while (travelled < totalTime)
    {
        if (++attempts > mSettings.maxSteps) return false;

        double step = std::min(h, totalTime - travelled);
        double hs = step * direction;

        State s2{ state.x + hs * CK_A21 * k1.dx,
                  state.y + hs * CK_A21 * k1.dy,
                  state.j00 + hs * CK_A21 * k1.dj00,
                  state.j01 + hs * CK_A21 * k1.dj01,
                  state.j10 + hs * CK_A21 * k1.dj10,
                  state.j11 + hs * CK_A21 * k1.dj11 };
        derive(s2, k2);

        State s3{ state.x + hs * (CK_A31 * k1.dx + CK_A32 * k2.dx),
                  state.y + hs * (CK_A31 * k1.dy + CK_A32 * k2.dy),
                  state.j00 + hs * (CK_A31 * k1.dj00 + CK_A32 * k2.dj00),
                  state.j01 + hs * (CK_A31 * k1.dj01 + CK_A32 * k2.dj01),
                  state.j10 + hs * (CK_A31 * k1.dj10 + CK_A32 * k2.dj10),
                  state.j11 + hs * (CK_A31 * k1.dj11 + CK_A32 * k2.dj11) };
        derive(s3, k3);

        State s4{ state.x + hs * (CK_A41 * k1.dx + CK_A42 * k2.dx + CK_A43 * k3.dx),
                  state.y + hs * (CK_A41 * k1.dy + CK_A42 * k2.dy + CK_A43 * k3.dy),
                  state.j00 + hs * (CK_A41 * k1.dj00 + CK_A42 * k2.dj00 + CK_A43 * k3.dj00),
                  state.j01 + hs * (CK_A41 * k1.dj01 + CK_A42 * k2.dj01 + CK_A43 * k3.dj01),
                  state.j10 + hs * (CK_A41 * k1.dj10 + CK_A42 * k2.dj10 + CK_A43 * k3.dj10),
                  state.j11 + hs * (CK_A41 * k1.dj11 + CK_A42 * k2.dj11 + CK_A43 * k3.dj11) };
        derive(s4, k4);

        State s5{ state.x + hs * (CK_A51 * k1.dx + CK_A52 * k2.dx + CK_A53 * k3.dx + CK_A54 * k4.dx),
                  state.y + hs * (CK_A51 * k1.dy + CK_A52 * k2.dy + CK_A53 * k3.dy + CK_A54 * k4.dy),
                  state.j00 + hs * (CK_A51 * k1.dj00 + CK_A52 * k2.dj00 + CK_A53 * k3.dj00 + CK_A54 * k4.dj00),
                  state.j01 + hs * (CK_A51 * k1.dj01 + CK_A52 * k2.dj01 + CK_A53 * k3.dj01 + CK_A54 * k4.dj01),
                  state.j10 + hs * (CK_A51 * k1.dj10 + CK_A52 * k2.dj10 + CK_A53 * k3.dj10 + CK_A54 * k4.dj10),
                  state.j11 + hs * (CK_A51 * k1.dj11 + CK_A52 * k2.dj11 + CK_A53 * k3.dj11 + CK_A54 * k4.dj11) };
        derive(s5, k5);

        State s6{ state.x + hs * (CK_A61 * k1.dx + CK_A62 * k2.dx + CK_A63 * k3.dx + CK_A64 * k4.dx + CK_A65 * k5.dx),
                  state.y + hs * (CK_A61 * k1.dy + CK_A62 * k2.dy + CK_A63 * k3.dy + CK_A64 * k4.dy + CK_A65 * k5.dy),
                  state.j00 + hs * (CK_A61 * k1.dj00 + CK_A62 * k2.dj00 + CK_A63 * k3.dj00 + CK_A64 * k4.dj00 + CK_A65 * k5.dj00),
                  state.j01 + hs * (CK_A61 * k1.dj01 + CK_A62 * k2.dj01 + CK_A63 * k3.dj01 + CK_A64 * k4.dj01 + CK_A65 * k5.dj01),
                  state.j10 + hs * (CK_A61 * k1.dj10 + CK_A62 * k2.dj10 + CK_A63 * k3.dj10 + CK_A64 * k4.dj10 + CK_A65 * k5.dj10),
                  state.j11 + hs * (CK_A61 * k1.dj11 + CK_A62 * k2.dj11 + CK_A63 * k3.dj11 + CK_A64 * k4.dj11 + CK_A65 * k5.dj11) };
        derive(s6, k6);

        State y5{ state.x + hs * (CK_B1 * k1.dx + CK_B3 * k3.dx + CK_B4 * k4.dx + CK_B6 * k6.dx),
                  state.y + hs * (CK_B1 * k1.dy + CK_B3 * k3.dy + CK_B4 * k4.dy + CK_B6 * k6.dy),
                  state.j00 + hs * (CK_B1 * k1.dj00 + CK_B3 * k3.dj00 + CK_B4 * k4.dj00 + CK_B6 * k6.dj00),
                  state.j01 + hs * (CK_B1 * k1.dj01 + CK_B3 * k3.dj01 + CK_B4 * k4.dj01 + CK_B6 * k6.dj01),
                  state.j10 + hs * (CK_B1 * k1.dj10 + CK_B3 * k3.dj10 + CK_B4 * k4.dj10 + CK_B6 * k6.dj10),
                  state.j11 + hs * (CK_B1 * k1.dj11 + CK_B3 * k3.dj11 + CK_B4 * k4.dj11 + CK_B6 * k6.dj11) };

        State y4{ state.x + hs * (CK_BS1 * k1.dx + CK_BS2 * k2.dx + CK_BS3 * k3.dx + CK_BS4 * k4.dx + CK_BS5 * k5.dx + CK_BS6 * k6.dx),
                  state.y + hs * (CK_BS1 * k1.dy + CK_BS2 * k2.dy + CK_BS3 * k3.dy + CK_BS4 * k4.dy + CK_BS5 * k5.dy + CK_BS6 * k6.dy),
                  state.j00 + hs * (CK_BS1 * k1.dj00 + CK_BS2 * k2.dj00 + CK_BS3 * k3.dj00 + CK_BS4 * k4.dj00 + CK_BS5 * k5.dj00 + CK_BS6 * k6.dj00),
                  state.j01 + hs * (CK_BS1 * k1.dj01 + CK_BS2 * k2.dj01 + CK_BS3 * k3.dj01 + CK_BS4 * k4.dj01 + CK_BS5 * k5.dj01 + CK_BS6 * k6.dj01),
                  state.j10 + hs * (CK_BS1 * k1.dj10 + CK_BS2 * k2.dj10 + CK_BS3 * k3.dj10 + CK_BS4 * k4.dj10 + CK_BS5 * k5.dj10 + CK_BS6 * k6.dj10),
                  state.j11 + hs * (CK_BS1 * k1.dj11 + CK_BS2 * k2.dj11 + CK_BS3 * k3.dj11 + CK_BS4 * k4.dj11 + CK_BS5 * k5.dj11 + CK_BS6 * k6.dj11) };

        const double errs[6] = {
            y5.x - y4.x, y5.y - y4.y,
            y5.j00 - y4.j00, y5.j01 - y4.j01,
            y5.j10 - y4.j10, y5.j11 - y4.j11
        };
        const double vals[6] = {
            std::fmax(std::fabs(state.x), std::fabs(y5.x)),
            std::fmax(std::fabs(state.y), std::fabs(y5.y)),
            std::fmax(std::fabs(state.j00), std::fabs(y5.j00)),
            std::fmax(std::fabs(state.j01), std::fabs(y5.j01)),
            std::fmax(std::fabs(state.j10), std::fabs(y5.j10)),
            std::fmax(std::fabs(state.j11), std::fabs(y5.j11))
        };

        double errNorm = 0.0;
        for (int i = 0; i < 6; ++i)
        {
            double scale = tol * (1.0 + vals[i]);
            errNorm += errs[i] * errs[i] / (scale * scale);
        }
        errNorm = std::sqrt(errNorm / 6.0);

        if (!std::isfinite(errNorm) ||
            !std::isfinite(y5.x) || !std::isfinite(y5.y) ||
            !std::isfinite(y5.j00) || !std::isfinite(y5.j01) ||
            !std::isfinite(y5.j10) || !std::isfinite(y5.j11))
        {
            return false;
        }

        if (errNorm <= 1.0)
        {
            state = y5;
            travelled += step;
            // Cash-Karp is not FSAL: re-evaluate the derivative at the new state.
            derive(state, k1);

            if (errNorm == 0.0)
            {
                h = std::min(h * 5.0, totalTime - travelled);
            }
            else
            {
                double factor = 0.9 * std::pow(errNorm, -0.2);
                factor = std::min(5.0, std::max(0.2, factor));
                h = std::min(h * factor, totalTime - travelled);
            }
            if (h <= 0.0) h = totalTime - travelled;
        }
        else
        {
            double factor = 0.9 * std::pow(errNorm, -0.25);
            factor = std::min(1.0, std::max(0.1, factor));
            h = std::max(step * factor, 1e-12);
        }
    }

    result.outX = (float)state.x;
    result.outY = (float)state.y;
    result.dOutXdInX = (float)state.j00;
    result.dOutXdInY = (float)state.j01;
    result.dOutYdInX = (float)state.j10;
    result.dOutYdInY = (float)state.j11;
    return true;
}
