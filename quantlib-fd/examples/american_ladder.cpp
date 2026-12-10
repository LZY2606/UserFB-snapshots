// Prices a few American and European options with the 1-D Black-Scholes
// finite-difference solver, refining the time grid, and reports the cost of
// one price at the desk setting (200 space points x 50 time steps, Douglas).
#include <ql/methods/finitedifferences/meshers/fdmblackscholesmesher.hpp>
#include <ql/methods/finitedifferences/meshers/fdmmeshercomposite.hpp>
#include <ql/methods/finitedifferences/utilities/fdminnervaluecalculator.hpp>
#include <ql/methods/finitedifferences/stepconditions/fdmamericanstepcondition.hpp>
#include <ql/methods/finitedifferences/stepconditions/fdmstepconditioncomposite.hpp>
#include <ql/methods/finitedifferences/solvers/fdmblackscholessolver.hpp>
#include <ql/instruments/payoffs.hpp>
#include <ql/processes/blackscholesprocess.hpp>
#include <ql/termstructures/yield/flatforward.hpp>
#include <ql/termstructures/volatility/equityfx/blackconstantvol.hpp>
#include <ql/quotes/simplequote.hpp>
#include <ql/time/daycounters/actual365fixed.hpp>
#include <ql/time/calendars/nullcalendar.hpp>
#include <ql/settings.hpp>
#include <sys/resource.h>
#include <cstdio>

using namespace QuantLib;

namespace {

    struct Quote1 {
        const char* name;
        Real S, K, T, vol, r, q;
        bool american;
        Option::Type type;
    };

    Real price(const Quote1& c, Size xGrid, Size tGrid) {
        Date today(2, January, 2025);
        Settings::instance().evaluationDate() = today;
        DayCounter dc = Actual365Fixed();
        Handle<YieldTermStructure> r(ext::make_shared<FlatForward>(today, c.r, dc));
        Handle<YieldTermStructure> q(ext::make_shared<FlatForward>(today, c.q, dc));
        Handle<BlackVolTermStructure> v(
            ext::make_shared<BlackConstantVol>(today, NullCalendar(), c.vol, dc));
        auto process = ext::make_shared<GeneralizedBlackScholesProcess>(
            Handle<Quote>(ext::make_shared<SimpleQuote>(c.S)), q, r, v);
        auto payoff = ext::make_shared<PlainVanillaPayoff>(c.type, c.K);

        auto mesher = ext::make_shared<FdmMesherComposite>(
            ext::make_shared<FdmBlackScholesMesher>(
                xGrid, process, c.T, c.K, Null<Real>(), Null<Real>(), 0.0001, 1.5,
                std::pair<Real, Real>(c.K, 0.1)));
        auto calculator = ext::make_shared<FdmLogInnerValue>(payoff, mesher, 0);

        FdmStepConditionComposite::Conditions conditions;
        if (c.american)
            conditions.push_back(
                ext::make_shared<FdmAmericanStepCondition>(mesher, calculator));
        auto composite = ext::make_shared<FdmStepConditionComposite>(
            std::list<std::vector<Time> >(), conditions);

        FdmSolverDesc desc = { mesher, FdmBoundaryConditionSet(), composite,
                               calculator, c.T, tGrid, 0 };
        FdmBlackScholesSolver solver(Handle<GeneralizedBlackScholesProcess>(process),
                                     c.K, desc, FdmSchemeDesc::Douglas());
        return solver.valueAt(c.S);
    }

    double cpuSeconds() {
        rusage u;
        getrusage(RUSAGE_SELF, &u);
        return u.ru_utime.tv_sec + 1e-6 * u.ru_utime.tv_usec
             + u.ru_stime.tv_sec + 1e-6 * u.ru_stime.tv_usec;
    }
}

int main() {
    const Quote1 book[] = {
        { "american put  S=100 K=100 T=1.0 vol=30% r=4%       ", 100, 100, 1.0, 0.30, 0.04, 0.00, true,  Option::Put  },
        { "american put  S=85  K=100 T=0.5 vol=20% r=6%       ",  85, 100, 0.5, 0.20, 0.06, 0.00, true,  Option::Put  },
        { "american call S=100 K=90  T=1.0 vol=25% r=2% q=5%  ", 100,  90, 1.0, 0.25, 0.02, 0.05, true,  Option::Call },
        { "european put  S=100 K=100 T=1.0 vol=30% r=4%       ", 100, 100, 1.0, 0.30, 0.04, 0.00, false, Option::Put  },
    };
    const Size tGrids[] = { 50, 100, 200, 400, 800 };

    std::printf("price vs. number of time steps (200 space points, Douglas)\n");
    std::printf("%-54s", "");
    for (Size t : tGrids) std::printf(" %10zu", t);
    std::printf("\n");
    for (const auto& c : book) {
        std::printf("%s", c.name);
        for (Size t : tGrids) std::printf(" %10.5f", price(c, 200, t));
        std::printf("\n");
    }

    const int reps = 200;
    const double t0 = cpuSeconds();
    Real sink = 0.0;
    for (int i = 0; i < reps; ++i)
        for (const auto& c : book) sink += price(c, 200, 50);
    const double t1 = cpuSeconds();
    std::printf("\ndesk setting 200x50: %.1f us CPU per price (%d prices, checksum %.6f)\n",
                1e6 * (t1 - t0) / (reps * 4), reps * 4, sink / reps);
    return 0;
}
