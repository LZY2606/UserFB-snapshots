// Experiment harness: runtime-configurable AMG for the same FV problems.
#include <iostream>
#include <iomanip>
#include <cstdlib>
#include <string>
#include <sstream>
#include <sys/resource.h>

#include <boost/property_tree/ptree.hpp>

#include <amgcl/backend/builtin.hpp>
#include <amgcl/adapter/crs_tuple.hpp>
#include <amgcl/make_solver.hpp>
#include <amgcl/amg.hpp>
#include <amgcl/coarsening/runtime.hpp>
#include <amgcl/relaxation/runtime.hpp>
#include <amgcl/preconditioner/runtime.hpp>
#include <amgcl/solver/cg.hpp>

#include "fv2d.hpp"

static double cpu_seconds() {
    rusage ru; getrusage(RUSAGE_SELF, &ru);
    return ru.ru_utime.tv_sec + 1e-6 * ru.ru_utime.tv_usec + ru.ru_stime.tv_sec + 1e-6 * ru.ru_stime.tv_usec;
}

int main(int argc, char *argv[]) {
    pde::problem p;
    double tol = 1e-10;
    boost::property_tree::ptree prm;
    prm.put("precond.class", "amg");
    prm.put("precond.coarsening.type", "smoothed_aggregation");
    prm.put("precond.relax.type", "spai0");
    int nrhs = 1;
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
        else if (k == "nrhs")     nrhs = std::atoi(v.c_str());
        else if (k == "coarsening") prm.put("precond.coarsening.type", v);
        else if (k == "smoother")   prm.put("precond.relax.type", v);
        else if (k == "eps_strong") prm.put("precond.coarsening.eps_strong", std::atof(v.c_str()));
        else if (k == "aggr_eps")   prm.put("precond.coarsening.aggr.eps_strong", std::atof(v.c_str()));
        else if (k == "rel_strength") prm.put("precond.coarsening.aggr.relative_strength", std::atoi(v.c_str()));
        else if (k == "eps_relative") prm.put("precond.coarsening.aggr.eps_relative", std::atof(v.c_str()));
        else if (k == "adaptive") prm.put("precond.coarsening.adaptive_strength", std::atoi(v.c_str()));
        else if (k == "diag_limit") prm.put("precond.coarsening.aggr.diag_contrast_limit", std::atof(v.c_str()));
        else if (k == "relax")      prm.put("precond.coarsening.relax", std::atof(v.c_str()));
        else if (k == "npre")       prm.put("precond.npre", std::atoi(v.c_str()));
        else if (k == "npost")      prm.put("precond.npost", std::atoi(v.c_str()));
        else if (k == "do_trunc")   prm.put("precond.coarsening.do_trunc", std::atoi(v.c_str()));
        else if (k == "eps_trunc")  prm.put("precond.coarsening.eps_trunc", std::atof(v.c_str()));
        else if (k == "estimate_rho") prm.put("precond.coarsening.estimate_spectral_radius", std::atoi(v.c_str()));
        else if (k == "dj_damping") prm.put("precond.relax.damping", std::atof(v.c_str()));
        else if (k == "serial_gs")  prm.put("precond.relax.serial", std::atoi(v.c_str()));
        else if (k == "-v") verbose = true;
        else { std::cerr << "unknown option " << s << "\n"; return 2; }
    }
    prm.put("solver.tol", tol);
    prm.put("solver.maxiter", 1000);

    pde::system A = pde::assemble(p);
    std::vector<double> u = pde::manufactured(p);
    std::vector<double> f = pde::spmv(A, u);

    typedef amgcl::backend::builtin<double> Backend;
    typedef amgcl::make_solver<amgcl::runtime::preconditioner<Backend>, amgcl::solver::cg<Backend>> Solver;

    double c0 = cpu_seconds();
    Solver solve(std::tie(A.n, A.ptr, A.col, A.val), prm);
    double c1 = cpu_seconds();

    size_t iters = 0;
    double resid = 0;
    for (int r = 0; r < nrhs; ++r) {
        std::vector<double> x(A.n, 0.0);
        size_t it; double rs;
        std::tie(it, rs) = solve(f, x);
        iters += it; resid = rs;
        if (r == 0) {
            std::vector<double> Ax = pde::spmv(A, x);
            double rn = 0, fn = 0, en = 0, un = 0;
            for (ptrdiff_t i = 0; i < A.n; ++i) {
                rn += (f[i] - Ax[i]) * (f[i] - Ax[i]); fn += f[i] * f[i];
                en = std::max(en, std::abs(x[i] - u[i])); un = std::max(un, std::abs(u[i]));
            }
            std::cout << "true_residual=" << std::sqrt(rn / fn) << " error_inf=" << en / un << "\n";
        }
    }
    double c2 = cpu_seconds();

    std::ostringstream hs; hs << solve;
    std::string h = hs.str();
    long total_nnz = 0;
    std::istringstream iss(h);
    std::string line;
    while (std::getline(iss, line)) {
        std::istringstream ls(line);
        long lvl, rows, nnz; std::string mem;
        if (ls >> lvl >> rows >> nnz >> mem) total_nnz += nnz;
    }
    auto grab = [&](const char *key) {
        auto pos = h.find(key); if (pos == std::string::npos) return std::string("?");
        pos += std::strlen(key);
        auto e = h.find('\n', pos);
        std::string r = h.substr(pos, e - pos);
        r.erase(0, r.find_first_not_of(' '));
        return r;
    };

    std::cout << "field=" << p.field << " n=" << p.nx << " kx=" << p.kx << " ky=" << p.ky
              << " contrast=" << p.contrast << "\n"
              << "iterations=" << iters << " (per-rhs avg " << double(iters)/nrhs << ")\n"
              << "levels=" << grab("Number of levels:")
              << "op_complexity=" << grab("Operator complexity:")
              << "total_nnz=" << total_nnz << " work=" << double(iters) * total_nnz << "\n"
              << "setup_cpu=" << c1 - c0 << " solve_cpu=" << c2 - c1
              << " total_cpu=" << c2 - c0 << "\n";
    if (verbose) std::cout << h << "\n";
    return 0;
}
