//
// Sample two box-constrained targets with known moments and compare.
//
// see bounded_moments.sh for the build line
//

#define MCMC_ENABLE_EIGEN_WRAPPERS
#include "mcmc.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

static long n_kernel_calls = 0;

struct shape_t
{
    bool unit_interval; // false: Gamma(a, rate b) on (0, inf); true: Beta(a, b) on (0, 1)
    double a;
    double b;
};

double log_target(const Eigen::VectorXd& vals_inp, Eigen::VectorXd* grad_out, void* data)
{
    const shape_t* s = static_cast<const shape_t*>(data);
    ++n_kernel_calls;

    const double x = vals_inp(0);
    double lp, g;

    if (s->unit_interval) {
        lp = (s->a - 1) * std::log(x) + (s->b - 1) * std::log(1 - x);
        g = (s->a - 1) / x - (s->b - 1) / (1 - x);
    } else {
        lp = (s->a - 1) * std::log(x) - s->b * x;
        g = (s->a - 1) / x - s->b;
    }

    if (grad_out) {
        grad_out->resize(1);
        (*grad_out)(0) = g;
    }

    return lp;
}

// effective sample size, initial monotone sequence
double ess(const Eigen::VectorXd& x)
{
    const size_t n = x.size();
    const double m = x.mean();
    const double c0 = (x.array() - m).square().sum() / n;

    if (!(c0 > 0)) {
        return 1.0;
    }

    double sum = 0, prev = 1e300;

    for (size_t k = 0; 2 * k + 1 < n && k < 1500; ++k) {
        double pair = 0;
        for (size_t lag = 2 * k; lag <= 2 * k + 1; ++lag) {
            double s = 0;
            for (size_t i = 0; i + lag < n; ++i) {
                s += (x(i) - m) * (x(i + lag) - m);
            }
            pair += s / n / c0;
        }
        if (pair <= 0) {
            break;
        }
        pair = std::min(pair, prev);
        sum += pair;
        prev = pair;
    }

    const double tau = std::max(1e-3, 2 * sum - 1);
    return n / tau;
}

void report(const char* algo, const char* name, const Eigen::MatrixXd& draws, double mu, double sd, size_t n_accept, size_t n_iter)
{
    const Eigen::VectorXd x = draws.col(0);
    const double m = x.mean();
    const double s = std::sqrt((x.array() - m).square().sum() / (x.size() - 1));
    const double e = ess(x);

    std::printf("%-5s %-6s mean %8.4f (exact %7.4f)  sd %7.4f (exact %7.4f)  accept %5.3f  calls/draw %5.2f  calls/ESS %9.2f\n",
                algo, name, m, mu, s, sd, double(n_accept) / x.size(), double(n_kernel_calls) / n_iter, double(n_kernel_calls) / e);
}

int main(int argc, char** argv)
{
    const unsigned long seed = (argc > 1) ? std::strtoul(argv[1], nullptr, 10) : 1;

    const size_t n_burn = 2000, n_keep = 30000;

    shape_t rate  = {false, 2.5, 1.5};
    shape_t share = {true, 3.0, 2.0};

    struct { const char* name; shape_t* s; double lb, ub, x0, mu, sd; } cases[] = {
        {"rate",  &rate,  0.0, INFINITY, 1.5, 2.5 / 1.5, std::sqrt(2.5) / 1.5},
        {"share", &share, 0.0, 1.0,      0.5, 0.6,       0.2},
    };

    for (auto& c : cases) {
        mcmc::algo_settings_t settings;

        settings.vals_bound = true;
        settings.lower_bounds = Eigen::VectorXd::Constant(1, c.lb);
        settings.upper_bounds = Eigen::VectorXd::Constant(1, c.ub);
        settings.rng_seed_value = seed;

        Eigen::VectorXd x0 = Eigen::VectorXd::Constant(1, c.x0);
        Eigen::MatrixXd draws;

        settings.mala_settings.n_burnin_draws = n_burn;
        settings.mala_settings.n_keep_draws = n_keep;
        settings.mala_settings.step_size = 0.8;

        n_kernel_calls = 0;
        mcmc::mala(x0, log_target, draws, c.s, settings);
        report("mala", c.name, draws, c.mu, c.sd, settings.mala_settings.n_accept_draws, n_burn + n_keep);

        settings.hmc_settings.n_burnin_draws = n_burn;
        settings.hmc_settings.n_keep_draws = n_keep;
        settings.hmc_settings.step_size = 0.3;
        settings.hmc_settings.n_leap_steps = 5;

        n_kernel_calls = 0;
        mcmc::hmc(x0, log_target, draws, c.s, settings);
        report("hmc", c.name, draws, c.mu, c.sd, settings.hmc_settings.n_accept_draws, n_burn + n_keep);
    }

    return 0;
}
