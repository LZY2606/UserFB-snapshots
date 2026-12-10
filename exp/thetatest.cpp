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
using namespace QuantLib;
int main(){
    Date today(2,January,2025);Settings::instance().evaluationDate()=today;
    DayCounter dc=Actual365Fixed();
    Handle<YieldTermStructure> r(ext::make_shared<FlatForward>(today,0.04,dc));
    Handle<YieldTermStructure> q(ext::make_shared<FlatForward>(today,0.0,dc));
    Handle<BlackVolTermStructure> v(ext::make_shared<BlackConstantVol>(today,NullCalendar(),0.30,dc));
    auto p=ext::make_shared<GeneralizedBlackScholesProcess>(
        Handle<Quote>(ext::make_shared<SimpleQuote>(100.0)),q,r,v);
    auto payoff=ext::make_shared<PlainVanillaPayoff>(Option::Put,100.0);
    for(auto g:{std::pair<Size,Size>{120,20},{200,50}}){
        auto mesher=ext::make_shared<FdmMesherComposite>(
            ext::make_shared<FdmBlackScholesMesher>(g.first,p,1.0,100.0,
                Null<Real>(),Null<Real>(),0.0001,1.5,std::pair<Real,Real>(100.0,0.1)));
        auto calc=ext::make_shared<FdmLogInnerValue>(payoff,mesher,0);
        FdmStepConditionComposite::Conditions conds;
        conds.push_back(ext::make_shared<FdmAmericanStepCondition>(mesher,calc));
        auto comp=ext::make_shared<FdmStepConditionComposite>(std::list<std::vector<Time>>(),conds);
        FdmSolverDesc desc={mesher,FdmBoundaryConditionSet(),comp,calc,1.0,g.second,0};
        FdmBlackScholesSolver s(Handle<GeneralizedBlackScholesProcess>(p),100.0,desc,FdmSchemeDesc::Douglas());
        std::printf("%zux%zu value=%.6f delta=%.6f gamma=%.6f theta=%.6f\n",
            g.first,g.second,s.valueAt(100.0),s.deltaAt(100.0),s.gammaAt(100.0),s.thetaAt(100.0));
    }
}
