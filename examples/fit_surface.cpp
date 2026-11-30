#include <libnurbs/libnurbs.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

// Example: fit a curved, unequally weighted bicubic NURBS patch from noisy
// samples whose parameter correspondence is only approximately known.
//
// The example generates a target surface, a perturbed initial control net and
// samples carrying off-grid initial UVs, then calls FitSurfaceSamples once.
// The fitter jointly updates control points, positive weights and per-sample
// UVs in a single coupled Gauss-Newton iteration, so the initial UV error is
// not baked into the result.

namespace
{
    using namespace libnurbs;

    Surface MakeCurvedTarget()
    {
        Surface s;
        s.DegreeU = 3;
        s.DegreeV = 3;
        std::vector<double> ku{0, 0, 0, 0, 1, 1, 1, 1};
        s.KnotsU = KnotVector(ku);
        s.KnotsV = KnotVector(ku);
        s.ControlPoints = ControlPointGrid(4, 4);
        for (int j = 0; j < 4; ++j)
        {
            for (int i = 0; i < 4; ++i)
            {
                const double x = i / 3.0;
                const double y = j / 3.0;
                const double z = 0.35 * std::sin(2.1 * x) * std::cos(1.7 * y) +
                    0.12 * x * y;
                // Deliberately unequal weights.
                const double w = 0.55 + 0.35 * (1.0 + std::sin(1.3 * i + 2.1 * j)) +
                    0.05 * i;
                s.ControlPoints.Get(i, j) = Vec4(x, y, z, std::clamp(w, 0.1, 10.0));
            }
        }
        return s;
    }

    Surface PerturbControlNet(const Surface& s)
    {
        Surface r = s;
        for (size_t g = 0; g < r.ControlPoints.Values.size(); ++g)
        {
            Vec4& cp = r.ControlPoints.Values[g];
            const double t = static_cast<double>(g);
            cp.x() += 0.035 * std::sin(1.3 * t + 0.2);
            cp.y() -= 0.030 * std::cos(0.9 * t + 1.0);
            cp.z() += 0.025 * std::sin(0.6 * t + 2.0);
        }
        return r;
    }

    double PositionalEnergy(const Surface& s, const std::vector<SurfaceFitSample>& samples,
                            const std::vector<std::array<double, 2>>& uv)
    {
        double e = 0.0;
        for (size_t j = 0; j < samples.size(); ++j)
        {
            const Vec3 d = s.Evaluate(uv[j][0], uv[j][1]) - samples[j].target;
            e += 0.5 * samples[j].weight * d.squaredNorm();
        }
        return e;
    }
}

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        std::cerr << "usage: fit-example <output-directory>\n";
        return 2;
    }
    const std::string out_dir = argv[1];

    const Surface target = MakeCurvedTarget();

    // Samples carry approximate UVs (the observed correspondence), as would
    // come from a scan pipeline.
    std::vector<SurfaceFitSample> samples;
    for (int i = 0; i < 16; ++i)
    {
        for (int j = 0; j < 16; ++j)
        {
            const double u = (i + 0.5) / 16.0;
            const double v = (j + 0.5) / 16.0;
            SurfaceFitSample s;
            s.target = target.Evaluate(u, v);
            const double du = 0.018 * std::cos(2.3 * i + 0.9 * j);
            const double dv = 0.018 * std::sin(1.1 * i + 1.9 * j);
            s.uv = {std::clamp(u + du, 0.0, 1.0), std::clamp(v + dv, 0.0, 1.0)};
            s.weight = ((i + j) % 4 == 0) ? 3.0 : 1.0;
            samples.push_back(s);
        }
    }

    const Surface initial = PerturbControlNet(target);

    // Energy at the initial state, using the initial (approximate) parameters.
    std::vector<std::array<double, 2>> initial_uv(samples.size());
    for (size_t j = 0; j < samples.size(); ++j) initial_uv[j] = samples[j].uv;
    const double initial_energy = PositionalEnergy(initial, samples, initial_uv);

    SurfaceFitOptions options;
    options.lambda_positions = 1e-6;
    options.lambda_weights = 1e-6;
    options.lambda_parameters = 1e-7;
    options.gradient_tolerance = 1e-8;
    options.initial_damping = 1e-3;
    options.max_iterations = 100;

    SurfaceFitResult result = FitSurfaceSamples(initial, samples, options);
    if (result.status == FitStatus::NoProgress)
    {
        std::cerr << "fit made no progress\n";
        return 1;
    }

    // Report the positional energy at the initial parameters on the initial
    // surface and at the fitted parameters on the fitted surface.
    const double final_energy = PositionalEnergy(result.surface, samples, result.parameters);

    // Save through the original format, then read back and verify.
    result.surface.SaveToFile(out_dir + "/fitted.surface", false);
    Surface reloaded;
    reloaded.LoadFromFile(out_dir + "/fitted.surface");

    double max_diff = 0.0;
    for (double u : {0.0, 0.25, 0.5, 0.75, 1.0})
    {
        for (double v : {0.0, 0.25, 0.5, 0.75, 1.0})
        {
            max_diff = std::max(max_diff,
                                (reloaded.Evaluate(u, v) - result.surface.Evaluate(u, v)).norm());
        }
    }
    if (max_diff > 1e-9)
    {
        std::cerr << "read-back mismatch: " << max_diff << "\n";
        return 1;
    }

    {
        std::ofstream f(out_dir + "/fit.txt");
        if (!f)
        {
            std::cerr << "cannot write fit.txt\n";
            return 1;
        }
        f << std::setprecision(17);
        f << "initial_energy " << initial_energy << "\n";
        f << "final_energy " << final_energy << "\n";
        f << "samples " << samples.size() << "\n";
    }

    std::cout << std::setprecision(12)
        << "fit status=" << (result.status == FitStatus::Converged ? "Converged" : "IterationLimit")
        << " iterations=" << (result.history.size() - 1)
        << " initial_energy=" << initial_energy
        << " final_energy=" << final_energy
        << " samples=" << samples.size()
        << " readback_error=" << max_diff << "\n";
    return 0;
}
