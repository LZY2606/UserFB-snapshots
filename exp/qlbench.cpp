// QL-native validation bench: exact desk call path, term-structure vol cases,
// high-resolution reference prices and per-stage CPU timing.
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
#include <ql/termstructures/volatility/equityfx/blackvariancecurve.hpp>
#include <ql/quotes/simplequote.hpp>
#include <ql/time/daycounters/actual365fixed.hpp>
#include <ql/time/calendars/nullcalendar.hpp>
#include <ql/settings.hpp>
#include <sys/resource.h>
#include <cstdio>
#include <vector>

using namespace QuantLib;

namespace {
    struct Case {
        const char* name;
        Real S, K, T, r, q;
        bool american, isPut;
        bool termVol;                       // piecewise vol curve vs constant
        Real vol;                           // constant vol
        std::vector<Real> volTimes, vols;   // term-structure vols
    };

    double cpuSeconds() {
        rusage u; getrusage(RUSAGE_SELF, &u);
        return u.ru_utime.tv_sec + 1e-6*u.ru_utime.tv_usec
             + u.ru_stime.tv_sec + 1e-6*u.ru_stime.tv_usec;
    }

    ext::shared_ptr<GeneralizedBlackScholesProcess> makeProcess(const Case& c) {
        Date today(2, January, 2025);
        Settings::instance().evaluationDate() = today;
        DayCounter dc = Actual365Fixed();
        Handle<YieldTermStructure> r(ext::make_shared<FlatForward>(today, c.r, dc));
        Handle<YieldTermStructure> q(ext::make_shared<FlatForward>(today, c.q, dc));
        Handle<BlackVolTermStructure> v;
        if (c.termVol) {
            std::vector<Date> dates;
            for (Real t : c.volTimes)
                dates.push_back(today + Period(static_cast<Integer>(t*365+0.5), Days));
            v = Handle<BlackVolTermStructure>(
                ext::make_shared<BlackVarianceCurve>(today, dates, c.vols, dc));
        } else {
            v = Handle<BlackVolTermStructure>(
                ext::make_shared<BlackConstantVol>(today, NullCalendar(), c.vol, dc));
        }
        return ext::make_shared<GeneralizedBlackScholesProcess>(
            Handle<Quote>(ext::make_shared<SimpleQuote>(c.S)), q, r, v);
    }

    // Exact desk construction (as in examples/american_ladder.cpp)
    Real deskPrice(const Case& c, Size xGrid, Size tGrid) {
        auto process = makeProcess(c);
        auto payoff = ext::make_shared<PlainVanillaPayoff>(
            c.isPut ? Option::Put : Option::Call, c.K);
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

    const std::vector<Case> book() {
        return {
            {"am put  ATM 1y vol30 r4",        100,100,1.0, 0.04,0.0, true, true,  false, 0.30, {}, {}},
            {"am put  ITM 0.5y vol20 r6",       85,100,0.5, 0.06,0.0, true, true,  false, 0.20, {}, {}},
            {"am call div 1y vol25 r2 q5",     100, 90,1.0, 0.02,0.05,true, false, false, 0.25, {}, {}},
            {"eu put  ATM 1y vol30 r4",        100,100,1.0, 0.04,0.0, false,true,  false, 0.30, {}, {}},
            {"am put  termvol 1y r4",          100,100,1.0, 0.04,0.0, true, true,  true,  0.0,
                {1.0/3, 2.0/3, 1.0}, {0.25, 0.30, 0.27}},
            {"am call termvol div 1y r2 q5",   100, 90,1.0, 0.02,0.05,true, false, true,  0.0,
                {1.0/3, 2.0/3, 1.0}, {0.25, 0.30, 0.27}},
            {"am put  OTM 0.25y vol50 r3",     100, 90,0.25,0.03,0.0, true, true,  false, 0.50, {}, {}},
            {"am call ITM div 0.75y vol40",    100,110,0.75,0.01,0.07,true, false, false, 0.40, {}, {}},
            {"am put  ATM 3y vol25 r5 q2",     100,100,3.0, 0.05,0.02,true, true,  false, 0.25, {}, {}},
        };
    }
}

int main(int argc, char** argv) {
    auto cases = book();
    const bool refsOnly = argc > 1 && std::string(argv[1]) == "refs";

    if (refsOnly) {
        std::printf("high-resolution references (2000 space x 4000 steps)\n");
        for (const auto& c : cases)
            std::printf("%-32s %.8f\n", c.name, deskPrice(c, 2000, 4000));
        return 0;
    }

    std::vector<Real> ref(cases.size());
    for (Size i=0; i<cases.size(); ++i) ref[i] = deskPrice(cases[i], 2000, 4000);

    struct Conf { Size x, t; };
    for (Conf cf : {Conf{120,20}, Conf{200,50}}) {
        std::printf("\n=== %zu x %zu ===\n", cf.x, cf.t);
        std::printf("%-32s %12s %12s\n", "case", "price", "err vs ref");
        Real mx = 0;
        for (Size i=0; i<cases.size(); ++i) {
            Real p = deskPrice(cases[i], cf.x, cf.t);
            Real e = p - ref[i];
            if (cases[i].american) mx = std::max(mx, std::fabs(e));
            std::printf("%-32s %12.6f %+12.6f\n", cases[i].name, p, e);
        }
        std::printf("max american |err| = %.6f\n", mx);
    }

    // timing at 200x50, whole price() like the desk
    std::printf("\ntiming (us per whole price, 100 reps)\n");
    for (const auto& c : cases) {
        const int reps = 100;
        double t0 = cpuSeconds();
        Real sink = 0;
        for (int k=0; k<reps; ++k) sink += deskPrice(c, 200, 50);
        double t1 = cpuSeconds();
        std::printf("%-32s %8.1f us  (%.3f)\n", c.name,
                    1e6*(t1-t0)/reps, sink/reps);
    }
    return 0;
}
