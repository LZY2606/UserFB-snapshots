// Time the components inside one desk price with the new engine active.
#include <ql/methods/finitedifferences/meshers/fdmblackscholesmesher.hpp>
#include <ql/methods/finitedifferences/meshers/fdmmeshercomposite.hpp>
#include <ql/methods/finitedifferences/utilities/fdminnervaluecalculator.hpp>
#include <ql/methods/finitedifferences/stepconditions/fdmamericanstepcondition.hpp>
#include <ql/methods/finitedifferences/stepconditions/fdmstepconditioncomposite.hpp>
#include <ql/methods/finitedifferences/solvers/fdmblackscholessolver.hpp>
#include <ql/methods/finitedifferences/operators/fdmblackscholesop.hpp>
#include <ql/methods/finitedifferences/operators/fdmlinearoplayout.hpp>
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
static double now(){rusage u;getrusage(RUSAGE_SELF,&u);
    return u.ru_utime.tv_sec+1e-6*u.ru_utime.tv_usec+u.ru_stime.tv_sec+1e-6*u.ru_stime.tv_usec;}
int main(){
    Date today(2,January,2025);Settings::instance().evaluationDate()=today;
    DayCounter dc=Actual365Fixed();
    Handle<YieldTermStructure> r(ext::make_shared<FlatForward>(today,0.04,dc));
    Handle<YieldTermStructure> q(ext::make_shared<FlatForward>(today,0.0,dc));
    Handle<BlackVolTermStructure> v(ext::make_shared<BlackConstantVol>(today,NullCalendar(),0.30,dc));
    auto process=ext::make_shared<GeneralizedBlackScholesProcess>(
        Handle<Quote>(ext::make_shared<SimpleQuote>(100.0)),q,r,v);
    auto payoff=ext::make_shared<PlainVanillaPayoff>(Option::Put,100.0);
    const int reps=300;
    double tMesh=0,tIV=0,tOp=0,tWhole=0; Real sink=0;
    for(int k=0;k<reps;++k){
        double a=now();
        auto mesher=ext::make_shared<FdmMesherComposite>(
            ext::make_shared<FdmBlackScholesMesher>(200,process,1.0,100.0,
                Null<Real>(),Null<Real>(),0.0001,1.5,std::pair<Real,Real>(100.0,0.1)));
        double b=now();
        auto calc=ext::make_shared<FdmLogInnerValue>(payoff,mesher,0);
        for(const auto& it:*mesher->layout()) sink+=calc->avgInnerValue(it,1.0);
        double c=now();
        auto op=ext::make_shared<FdmBlackScholesOp>(mesher,process,100.0,false,
            -Null<Real>(),0,ext::shared_ptr<FdmQuantoHelper>());
        double d=now();
        FdmStepConditionComposite::Conditions conds;
        conds.push_back(ext::make_shared<FdmAmericanStepCondition>(mesher,calc));
        auto comp=ext::make_shared<FdmStepConditionComposite>(std::list<std::vector<Time>>(),conds);
        FdmSolverDesc desc={mesher,FdmBoundaryConditionSet(),comp,calc,1.0,50,0};
        FdmBlackScholesSolver solver(Handle<GeneralizedBlackScholesProcess>(process),
            100.0,desc,FdmSchemeDesc::Douglas());
        sink+=solver.valueAt(100.0);
        double e=now();
        tMesh+=b-a;tIV+=c-b;tOp+=d-c;tWhole+=e-a;
    }
    std::printf("per price us: mesh=%.1f innerVal=%.1f op=%.1f whole=%.1f (%.3f)\n",
        1e6*tMesh/reps,1e6*tIV/reps,1e6*tOp/reps,1e6*tWhole/reps,sink);
}
