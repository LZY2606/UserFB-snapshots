// Micro-benchmark: setTime vs apply vs solve_splitting cost per step.
#include <ql/methods/finitedifferences/meshers/fdmblackscholesmesher.hpp>
#include <ql/methods/finitedifferences/meshers/fdmmeshercomposite.hpp>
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
#include <algorithm>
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
    auto mesher=ext::make_shared<FdmMesherComposite>(
        ext::make_shared<FdmBlackScholesMesher>(200,process,1.0,100.0,
            Null<Real>(),Null<Real>(),0.0001,1.5,std::pair<Real,Real>(100.0,0.1)));
    auto op=ext::make_shared<FdmBlackScholesOp>(mesher,process,100.0,false,
        -Null<Real>(),0,ext::shared_ptr<FdmQuantoHelper>());
    Size n=mesher->layout()->size();
    Array a(n), b(n);
    for(Size i=0;i<n;++i)a[i]=1.0/(1+i);
    const int reps=20000;
    double t0=now();
    for(int k=0;k<reps;++k){double t=std::max(0.02,1.0-k*0.00004);op->setTime(t-0.02,t);}
    double t1=now();
    for(int k=0;k<reps;++k)b=op->apply(a);
    double t2=now();
    for(int k=0;k<reps;++k)b=op->solve_splitting(0,a,-0.01);
    double t3=now();
    std::printf("per call us: setTime=%.3f apply=%.3f solve=%.3f n=%zu (%.3f)\n",
        1e6*(t1-t0)/reps,1e6*(t2-t1)/reps,1e6*(t3-t2)/reps,n,b[0]);
}
