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
    const int reps=200000; double s=0;
    double t0=now();
    for(int k=0;k<reps;++k){double t=1.0-k*0.000004;
        s+=r->forwardRate(t-0.02,t,Continuous).rate();
        s+=q->forwardRate(t-0.02,t,Continuous).rate();
        s+=v->blackForwardVariance(t-0.02,t,100.0);}
    double t1=now();
    std::printf("3 TS queries per call: %.4f us (%.3f)\n",1e6*(t1-t0)/reps,s);
}
