// Hard-constraint regression: European prices must be bit-for-bit identical
// to the legacy Crank-Nicolson path, and American accuracy on both grids.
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
#include <cstdio>
#include <iomanip>
#include <iostream>
using namespace QuantLib;
static Real px(Real S,Real K,Real T,Real r,Real q,Real vol,bool put,bool am,Size xg,Size tg){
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
    if(am)conds.push_back(ext::make_shared<FdmAmericanStepCondition>(mesher,calc));
    auto comp=ext::make_shared<FdmStepConditionComposite>(std::list<std::vector<Time>>(),conds);
    FdmSolverDesc desc={mesher,FdmBoundaryConditionSet(),comp,calc,T,tg,0};
    FdmBlackScholesSolver s(Handle<GeneralizedBlackScholesProcess>(p),K,desc,FdmSchemeDesc::Douglas());
    return s.valueAt(S);
}
int main(){
    std::cout << std::setprecision(12);
    std::printf("European regression (full precision, both grids)\n");
    std::printf("%-10s %22s %22s\n","grid","eu put","eu call");
    for(auto g:{std::pair<Size,Size>{120,20},{200,50},{200,100},{100,50}}){
        Real put=px(100,100,1,0.04,0,0.30,true,false,g.first,g.second);
        Real call=px(100,90,1,0.02,0.05,0.25,false,false,g.first,g.second);
        std::printf("%4zux%-4zu %22.12f %22.12f\n",g.first,g.second,put,call);
    }
    std::printf("\nAmerican prices\n");
    for(auto g:{std::pair<Size,Size>{120,20},{200,50}}){
        Real a=px(100,100,1,0.04,0,0.30,true,true,g.first,g.second);
        Real b=px(100,90,1,0.02,0.05,0.25,false,true,g.first,g.second);
        std::printf("%4zux%-4zu put=%.10f call=%.10f\n",g.first,g.second,a,b);
    }
}
