// Rigorous A/B timing: many reps, report median and min, desk book only.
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
#include <algorithm>
#include <cstdio>
#include <vector>
#include <sys/resource.h>
using namespace QuantLib;
static double now(){rusage u;getrusage(RUSAGE_SELF,&u);
    return u.ru_utime.tv_sec+1e-6*u.ru_utime.tv_usec+u.ru_stime.tv_sec+1e-6*u.ru_stime.tv_usec;}
static Real price(Real S,Real K,Real T,Real r,Real q,Real vol,bool put,Size xg,Size tg){
    Date today(2,January,2025);Settings::instance().evaluationDate()=today;
    DayCounter dc=Actual365Fixed();
    Handle<YieldTermStructure> rr(ext::make_shared<FlatForward>(today,r,dc));
    Handle<YieldTermStructure> qq(ext::make_shared<FlatForward>(today,q,dc));
    Handle<BlackVolTermStructure> vv(ext::make_shared<BlackConstantVol>(today,NullCalendar(),vol,dc));
    auto p=ext::make_shared<GeneralizedBlackScholesProcess>(
        Handle<Quote>(ext::make_shared<SimpleQuote>(S)),qq,rr,vv);
    auto payoff=ext::make_shared<PlainVanillaPayoff>(put?Option::Put:Option::Call,K);
    auto mesher=ext::make_shared<FdmMesherComposite>(
        ext::make_shared<FdmBlackScholesMesher>(xg,p,T,K,Null<Real>(),Null<Real>(),
            0.0001,1.5,std::pair<Real,Real>(K,0.1)));
    auto calc=ext::make_shared<FdmLogInnerValue>(payoff,mesher,0);
    FdmStepConditionComposite::Conditions conds;
    conds.push_back(ext::make_shared<FdmAmericanStepCondition>(mesher,calc));
    auto comp=ext::make_shared<FdmStepConditionComposite>(std::list<std::vector<Time>>(),conds);
    FdmSolverDesc desc={mesher,FdmBoundaryConditionSet(),comp,calc,T,tg,0};
    FdmBlackScholesSolver s(Handle<GeneralizedBlackScholesProcess>(p),K,desc,FdmSchemeDesc::Douglas());
    return s.valueAt(S);
}
int main(){
    struct C{const char* nm;Real S,K,T,r,q,vol;bool put;};
    std::vector<C> book={
        {"am put ATM1y",100,100,1,0.04,0,0.30,true},
        {"am call div1y",100,90,1,0.02,0.05,0.25,false},
        {"am put 3y",100,100,3,0.05,0.02,0.25,true},
    };
    const int reps=400;
    for(auto cf:{std::pair<Size,Size>{200,50},{120,20}}){
        std::printf("\n=== %zux%zu ===\n",cf.first,cf.second);
        for(const auto& c:book){
            std::vector<double> ts; Real sink=0;
            for(int w=0;w<5;++w){ // warmup
                sink+=price(c.S,c.K,c.T,c.r,c.q,c.vol,c.put,cf.first,cf.second);
            }
            for(int k=0;k<reps;++k){
                double a=now();
                sink+=price(c.S,c.K,c.T,c.r,c.q,c.vol,c.put,cf.first,cf.second);
                ts.push_back(1e6*(now()-a));
            }
            std::sort(ts.begin(),ts.end());
            std::printf("%-14s median=%6.1f us  min=%6.1f  p90=%6.1f (%.4f)\n",
                c.nm,ts[reps/2],ts.front(),ts[Size(0.9*reps)],sink);
        }
    }
}
