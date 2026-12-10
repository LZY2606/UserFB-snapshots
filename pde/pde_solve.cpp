// Solve one diffusion problem with amgcl (CG + smoothed aggregation AMG)
// and report convergence, accuracy and hierarchy statistics.
#include <iostream>
#include <iomanip>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <algorithm>
#include <sstream>
#include <sys/resource.h>

#include <amgcl/backend/builtin.hpp>
#include <amgcl/adapter/crs_tuple.hpp>
#include <amgcl/make_solver.hpp>
#include <amgcl/amg.hpp>
#include <amgcl/coarsening/smoothed_aggregation.hpp>
#include <amgcl/relaxation/spai0.hpp>
#include <amgcl/solver/cg.hpp>

#include "fv2d.hpp"

static double cpu_seconds() {
    rusage ru; getrusage(RUSAGE_SELF, &ru);
    return ru.ru_utime.tv_sec + 1e-6 * ru.ru_utime.tv_usec + ru.ru_stime.tv_sec + 1e-6 * ru.ru_stime.tv_usec;
}

int main(int argc, char *argv[]) {
    pde::problem p;
    double tol = 1e-10;
    int maxiter = 1000;
    bool verbose = false;
    for (int a = 1; a < argc; ++a) {
        std::string s = argv[a];
        auto eq = s.find('=');
        std::string k = s.substr(0, eq), v = eq == std::string::npos ? "" : s.substr(eq + 1);
        if      (k == "field")    p.field = v;
        else if (k == "n")        p.nx = p.ny = std::atoi(v.c_str());
        else if (k == "nx")       p.nx = std::atoi(v.c_str());
        else if (k == "ny")       p.ny = std::atoi(v.c_str());
        else if (k == "kx")       p.kx = std::atof(v.c_str());
        else if (k == "ky")       p.ky = std::atof(v.c_str());
        else if (k == "contrast") p.contrast = std::atof(v.c_str());
        else if (k == "seed")     p.seed = std::atoi(v.c_str());
        else if (k == "tol")      tol = std::atof(v.c_str());
        else if (k == "maxiter")  maxiter = std::atoi(v.c_str());
        else if (k == "-v")       verbose = true;
        else { std::cerr << "unknown option " << s << "\n"; return 2; }
    }

    pde::system A = pde::assemble(p);
    std::vector<double> u = pde::manufactured(p);
    std::vector<double> f = pde::spmv(A, u);

    typedef amgcl::backend::builtin<double> Backend;
    typedef amgcl::make_solver<
        amgcl::amg<Backend, amgcl::coarsening::smoothed_aggregation, amgcl::relaxation::spai0>,
        amgcl::solver::cg<Backend>
        > Solver;

    Solver::params prm;
    prm.solver.tol = tol;
    prm.solver.maxiter = maxiter;

    double c0 = cpu_seconds();
    Solver solve(std::tie(A.n, A.ptr, A.col, A.val), prm);
    double c1 = cpu_seconds();

    std::vector<double> x(A.n, 0.0);
    size_t iters; double resid;
    std::tie(iters, resid) = solve(f, x);
    double c2 = cpu_seconds();

    std::vector<double> Ax = pde::spmv(A, x);
    double rn = 0, fn = 0, en = 0, un = 0;
    for (ptrdiff_t i = 0; i < A.n; ++i) {
        rn += (f[i] - Ax[i]) * (f[i] - Ax[i]); fn += f[i] * f[i];
        en = std::max(en, std::abs(x[i] - u[i])); un = std::max(un, std::abs(u[i]));
    }

    const auto &amg = solve.precond();
    std::ostringstream hs; hs << amg;
    std::string h = hs.str();
    auto grab = [&](const char *key) {
        auto pos = h.find(key); if (pos == std::string::npos) return std::string("?");
        pos += std::strlen(key);
        auto e = h.find('\n', pos);
        std::string r = h.substr(pos, e - pos);
        r.erase(0, r.find_first_not_of(' '));
        return r;
    };

    std::cout << std::setprecision(4)
              << "field=" << p.field << " nx=" << p.nx << " ny=" << p.ny
              << " kx=" << p.kx << " ky=" << p.ky << " contrast=" << p.contrast << "\n"
              << "iterations=" << iters << "\n"
              << "true_residual=" << std::sqrt(rn / fn) << "\n"
              << "error_inf=" << en / un << "\n"
              << "levels=" << grab("Number of levels:") << "\n"
              << "operator_complexity=" << grab("Operator complexity:") << "\n"
              << "setup_cpu=" << c1 - c0 << "\n"
              << "solve_cpu=" << c2 - c1 << "\n";
    if (verbose) std::cout << amg << std::endl;
    return 0;
}
