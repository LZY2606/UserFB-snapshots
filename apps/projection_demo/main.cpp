// Pressure projection demo for a 2-D liquid tank with a submerged obstacle.
//
// Builds a divergent velocity field on a face-centered grid, runs one
// fractional single-phase pressure projection (cut-cell solid + free surface),
// and reports how divergent the projected field still is.
//
// Usage: projection_demo [nx ny height_over_width] [--solver default|iccg|mgpcg]

#include <jet/constant_vector_field2.h>
#include <jet/custom_scalar_field2.h>
#include <jet/face_centered_grid2.h>
#include <jet/fdm_iccg_solver2.h>
#include <jet/fdm_mgpcg_solver2.h>
#include <jet/grid_fractional_single_phase_pressure_solver2.h>
#include <jet/logging.h>
#include <jet/timer.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace jet;

namespace {

struct Scene {
    size_t nx, ny;
    double height;  // domain height (width is 1)
};

double maxCellDivergence(const FaceCenteredGrid2& vel,
                         const CustomScalarField2& solid,
                         const CustomScalarField2& fluid) {
    const Size2 n = vel.resolution();
    const Vector2D h = vel.gridSpacing();
    const auto u = vel.uConstAccessor();
    const auto v = vel.vConstAccessor();
    const auto cell = vel.cellCenterPosition();
    const double margin = 1.5 * std::max(h.x, h.y);
    double result = 0.0;
    for (size_t j = 0; j < n.y; ++j) {
        for (size_t i = 0; i < n.x; ++i) {
            const Vector2D p = cell(i, j);
            if (fluid.sample(p) >= 0.0 || solid.sample(p) < margin) {
                continue;
            }
            const double div = (u(i + 1, j) - u(i, j)) / h.x +
                               (v(i, j + 1) - v(i, j)) / h.y;
            result = std::max(result, std::fabs(div));
        }
    }
    return result;
}

void runScene(const Scene& s, const std::string& solverName) {
    const double kPi = 3.14159265358979323846;
    const Vector2D h(1.0 / s.nx, s.height / s.ny);
    const double H = s.height;

    FaceCenteredGrid2 input(s.nx, s.ny, h.x, h.y, 0.0, 0.0);
    input.fill([&](const Vector2D& p) {
        return Vector2D(
            std::sin(2.0 * kPi * p.x) * std::cos(3.0 * kPi * p.y / H) +
                0.3 * p.y,
            std::cos(5.0 * kPi * p.x) * std::sin(2.0 * kPi * p.y / H) -
                0.2 * p.x);
    });
    FaceCenteredGrid2 output(input);

    // Submerged obstacle (negative inside the solid).
    CustomScalarField2 solid([&](const Vector2D& p) {
        return std::hypot(p.x - 0.37, (p.y - 0.45 * H) / H) - 0.13;
    });
    // Wavy free surface (negative inside the liquid).
    CustomScalarField2 fluid([&](const Vector2D& p) {
        return p.y - (0.8 + 0.03 * std::sin(6.0 * kPi * p.x)) * H;
    });
    ConstantVectorField2 still(Vector2D(0.0, 0.0));

    GridFractionalSinglePhasePressureSolver2 pressureSolver;
    if (solverName == "iccg") {
        pressureSolver.setLinearSystemSolver(
            std::make_shared<FdmIccgSolver2>(100, 1e-6));
    } else if (solverName == "mgpcg") {
        pressureSolver.setLinearSystemSolver(
            std::make_shared<FdmMgpcgSolver2>(200, 10));
    }

    const double before = maxCellDivergence(input, solid, fluid);
    Timer timer;
    pressureSolver.solve(input, 1.0 / 60.0, &output, solid, still, fluid);
    const double seconds = timer.durationInSeconds();
    const double after = maxCellDivergence(output, solid, fluid);

    unsigned int iterations = 0;
    double residual = 0.0;
    const auto& linear = pressureSolver.linearSystemSolver();
    if (auto iccg = std::dynamic_pointer_cast<FdmIccgSolver2>(linear)) {
        iterations = iccg->lastNumberOfIterations();
        residual = iccg->lastResidual();
    } else if (auto mg = std::dynamic_pointer_cast<FdmMgpcgSolver2>(linear)) {
        iterations = mg->lastNumberOfIterations();
        residual = mg->lastResidual();
    }

    std::printf(
        "%4zux%-4zu cell aspect %.2f | iterations %5u | residual %.3e | "
        "max |div| before %.3e after %.3e (ratio %.2e) | %.3f s\n",
        s.nx, s.ny, h.y / h.x, iterations, residual, before, after,
        after / before, seconds);
}

}  // namespace

int main(int argc, char** argv) {
    Logging::mute();

    std::string solverName = "default";
    std::vector<double> numbers;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--solver") == 0 && i + 1 < argc) {
            solverName = argv[++i];
        } else {
            numbers.push_back(std::atof(argv[i]));
        }
    }

    std::vector<Scene> scenes;
    if (numbers.size() >= 3) {
        scenes.push_back({static_cast<size_t>(numbers[0]),
                          static_cast<size_t>(numbers[1]), numbers[2]});
    } else {
        scenes = {{96, 96, 1.0}, {160, 160, 1.0}, {160, 40, 1.0}};
    }

    std::printf("pressure solver: %s\n", solverName.c_str());
    for (const auto& s : scenes) {
        runScene(s, solverName);
    }
    return 0;
}
