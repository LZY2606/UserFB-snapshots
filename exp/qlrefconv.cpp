// Reference convergence: verify 2000x4000 references against finer grids
// and Richardson-extrapolated references, using the exact desk solver.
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
#include <cstdio>
#include <vector>
using namespace QuantLib;
namespace {
struct Case{const char* nm;Real S,K,T,r,q;bool isPut,termVol;Real vol;std::vector<Real>vt,vv;};
ext::shared_ptr<GeneralizedBlackScholesProcess> proc(const Case& c){
    Date today(2,January,2025);Settings::instance().evaluationDate()=today;
    DayCounter dc=Actual365Fixed();
    Handle<YieldTermStructure> r(ext::make_shared<FlatForward>(today,c.r,dc));
    Handle<YieldTermStructure> q(ext::make_shared<FlatForward>(today,c.q,dc));
    Handle<BlackVolTermStructure> v;
    if(c.termVol){std::vector<Date> d;for(Real t:c.vt)d.push_back(today+Period(Integer(t*365+0.5),Days));
        v=Handle<BlackVolTermStructure>(ext::make_shared<BlackVarianceCurve>(today,d,c.vv,dc));}
    else v=Handle<BlackVolTermStructure>(ext::make_shared<BlackConstantVol>(today,NullCalendar(),c.vol,dc));
    return ext::make_shared<GeneralizedBlackScholesProcess>(
        Handle<Quote>(ext::make_shared<SimpleQuote>(c.S)),q,r,v);
}
Real desk(const Case& c,Size xg,Size tg){
    auto p=proc(c);
    auto payoff=ext::make_shared<PlainVanillaPayoff>(c.isPut?Option::Put:Option::Call,c.K);
    auto mesher=ext::make_shared<FdmMesherComposite>(
        ext::make_shared<FdmBlackScholesMesher>(xg,p,c.T,c.K,Null<Real>(),Null<Real>(),
            0.0001,1.5,std::pair<Real,Real>(c.K,0.1)));
    auto calc=ext::make_shared<FdmLogInnerValue>(payoff,mesher,0);
    FdmStepConditionComposite::Conditions conds;
    conds.push_back(ext::make_shared<FdmAmericanStepCondition>(mesher,calc));
    auto comp=ext::make_shared<FdmStepConditionComposite>(std::list<std::vector<Time>>(),conds);
    FdmSolverDesc desc={mesher,FdmBoundaryConditionSet(),comp,calc,c.T,tg,0};
    FdmBlackScholesSolver s(Handle<GeneralizedBlackScholesProcess>(p),c.K,desc,FdmSchemeDesc::Douglas());
    return s.valueAt(c.S);
}
}
int main(){
    std::vector<Case> cases={
        {"put tvol1y",100,100,1,0.04,0.0,true,true,0.0,{1.0/3,2.0/3,1},{0.25,0.30,0.27}},
        {"put ATM3y",100,100,3,0.05,0.02,true,false,0.25,{},{}},
        {"put ATM1y",100,100,1,0.04,0.0,true,false,0.30,{},{}},
    };
    // spatial convergence at huge time count
    std::printf("=== spatial convergence (t=8000) ===\n");
    for(const auto& c:cases){
        Real p1=desk(c,1000,8000), p2=desk(c,2000,8000), p3=desk(c,4000,8000);
        std::printf("%-12s x1000=%.7f x2000=%.7f x4000=%.7f  extrapX=%.7f\n",
            c.nm,p1,p2,p3, p2+(p2-p1)/3.0);
    }
    // temporal convergence at fixed fine space
    std::printf("=== temporal convergence (x=2000) ===\n");
    for(const auto& c:cases){
        Real p1=desk(c,2000,2000),p2=desk(c,2000,4000),p3=desk(c,2000,8000);
        std::printf("%-12s t2000=%.7f t4000=%.7f t8000=%.7f\n",c.nm,p1,p2,p3);
    }
}
