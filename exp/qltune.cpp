// Final tuning of c in d(N)=1-c/N, desk book (5 cases incl. term-vol),
// monotonic cubic spline, Rannacher-2.
#include <ql/methods/finitedifferences/meshers/fdmblackscholesmesher.hpp>
#include <ql/methods/finitedifferences/meshers/fdmmeshercomposite.hpp>
#include <ql/methods/finitedifferences/utilities/fdminnervaluecalculator.hpp>
#include <ql/math/interpolations/cubicinterpolation.hpp>
#include <ql/instruments/payoffs.hpp>
#include <ql/processes/blackscholesprocess.hpp>
#include <ql/termstructures/yield/flatforward.hpp>
#include <ql/termstructures/volatility/equityfx/blackconstantvol.hpp>
#include <ql/termstructures/volatility/equityfx/blackvariancecurve.hpp>
#include <ql/quotes/simplequote.hpp>
#include <ql/time/daycounters/actual365fixed.hpp>
#include <ql/time/calendars/nullcalendar.hpp>
#include <ql/settings.hpp>
#include <algorithm>
#include <cmath>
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
Array rollback(const Case& c,const ext::shared_ptr<GeneralizedBlackScholesProcess>& p,
               const ext::shared_ptr<FdmMesherComposite>& mesher,
               const ext::shared_ptr<FdmLogInnerValue>& calc,Size steps,Size ran){
    const auto& m=mesher->getFdm1dMeshers()[0];const Size n=m->size();
    const std::vector<Real>& x=m->locations();
    Handle<YieldTermStructure> rTS=p->riskFreeRate(),qTS=p->dividendYield();
    Handle<BlackVolTermStructure> vTS=p->blackVolatility();
    auto payoff=ext::make_shared<PlainVanillaPayoff>(c.isPut?Option::Put:Option::Call,c.K);
    Array u(n);
    for(Size i=0;i<n;++i){FdmLinearOpIterator it(std::vector<Size>{1},std::vector<Size>{i},i);
        u[i]=calc->avgInnerValue(it,c.T);}
    std::vector<Real> pay(n);for(Size i=0;i<n;++i)pay[i]=(*payoff)(std::exp(x[i]));
    std::vector<Real> lo(n),di(n),up(n),cp(n),dp(n),rhs(n),y(n);
    const Real dt=c.T/steps;
    for(Size k=0;k<steps;++k){
        Real t2=c.T-k*dt,t1=std::max(0.0,c.T-(k+1)*dt);
        Real r=rTS->forwardRate(t1,t2,Continuous).rate();
        Real q=qTS->forwardRate(t1,t2,Continuous).rate();
        Real v=vTS->blackForwardVariance(t1,t2,c.K)/(t2-t1);
        Real mu=r-q-0.5*v;
        for(Size i=0;i<n;++i){
            Real hm=m->dminus(i),hp=m->dplus(i);
            if(i==0){lo[i]=0;di[i]=-mu/hp-r;up[i]=mu/hp;}
            else if(i==n-1){lo[i]=-mu/hm;di[i]=mu/hm-r;up[i]=0;}
            else{Real dxLo=-hp/(hm*(hm+hp)),dxDi=(hp-hm)/(hm*hp),dxUp=hm/(hp*(hm+hp));
                Real dxxLo=2/(hm*(hm+hp)),dxxDi=-2/(hm*hp),dxxUp=2/(hp*(hm+hp));
                lo[i]=mu*dxLo+0.5*v*dxxLo;di[i]=mu*dxDi+0.5*v*dxxDi-r;up[i]=mu*dxUp+0.5*v*dxxUp;}
        }
        Real th=k<ran?1.0:0.5;
        for(Size i=0;i<n;++i)rhs[i]=u[i]+(1-th)*dt*(lo[i]*(i?u[i-1]:0.0)+di[i]*u[i]+up[i]*(i+1<n?u[i+1]:0.0));
        Real a=-th*dt;Real beta=1+a*di[0];cp[0]=a*up[0]/beta;dp[0]=rhs[0]/beta;
        for(Size i=1;i<n;++i){beta=(1+a*di[i])-a*lo[i]*cp[i-1];cp[i]=a*up[i]/beta;dp[i]=(rhs[i]-a*lo[i]*dp[i-1])/beta;}
        y[n-1]=dp[n-1];for(Size i=n-1;i-->0;)y[i]=dp[i]-cp[i]*y[i+1];
        for(Size i=0;i<n;++i)u[i]=std::max(y[i],pay[i]);
    }
    return u;
}
Real splAt(const std::vector<Real>& x,const Array& u,Real z){
    MonotonicCubicNaturalSpline sp(x.begin(),x.end(),u.begin());return sp(z);}
}
int main(){
    std::vector<Case> cases={
        {"put ATM1y",100,100,1,0.04,0.0,true,false,0.30,{},{}},
        {"call div1y",100,90,1,0.02,0.05,false,false,0.25,{},{}},
        {"put tvol1y",100,100,1,0.04,0.0,true,true,0.0,{1.0/3,2.0/3,1},{0.25,0.30,0.27}},
        {"call tvol1y",100,90,1,0.02,0.05,false,true,0.0,{1.0/3,2.0/3,1},{0.25,0.30,0.27}},
        {"put ITM.5y",85,100,0.5,0.06,0.0,true,false,0.20,{},{}},
    };
    Real accRef[]={10.2285574,13.6592030,9.2035524,14.4287164,15.0000130};
    Real bestC=0,bestW=1e9;
    for(Real cc=2.0;cc<=7.0;cc+=0.25){
        Real worst=0;
        for(auto gk:{std::pair<Size,Size>{120,20},{200,50}}){
            Real d=1-cc/Real(gk.second);
            for(Size c=0;c<cases.size();++c){
                auto p=proc(cases[c]);
                auto payoff=ext::make_shared<PlainVanillaPayoff>(cases[c].isPut?Option::Put:Option::Call,cases[c].K);
                auto mesher=ext::make_shared<FdmMesherComposite>(
                    ext::make_shared<FdmBlackScholesMesher>(gk.first,p,cases[c].T,cases[c].K,
                        Null<Real>(),Null<Real>(),0.0001,1.5,std::pair<Real,Real>(cases[c].K,0.1)));
                auto calc=ext::make_shared<FdmLogInnerValue>(payoff,mesher,0);
                const auto& x=mesher->getFdm1dMeshers()[0]->locations();
                Real z=std::log(cases[c].S),spot=(*payoff)(cases[c].S);
                Real pN=splAt(x,rollback(cases[c],p,mesher,calc,gk.second,2),z);
                Real pH=splAt(x,rollback(cases[c],p,mesher,calc,gk.second/2,2),z);
                worst=std::max(worst,std::fabs(std::max(pN+d*(pN-pH),spot)-accRef[c]));
            }
        }
        if(worst<bestW){bestW=worst;bestC=cc;}
    }
    std::printf("best c=%.2f worst=%.5f\n",bestC,bestW);
    // per-case detail at best c
    for(auto gk:{std::pair<Size,Size>{120,20},{200,50}}){
        Real d=1-bestC/Real(gk.second);
        std::printf("\n%zux%zu d=%.4f:\n",gk.first,gk.second,d);
        Real mx=0;
        for(Size c=0;c<cases.size();++c){
            auto p=proc(cases[c]);
            auto payoff=ext::make_shared<PlainVanillaPayoff>(cases[c].isPut?Option::Put:Option::Call,cases[c].K);
            auto mesher=ext::make_shared<FdmMesherComposite>(
                ext::make_shared<FdmBlackScholesMesher>(gk.first,p,cases[c].T,cases[c].K,
                    Null<Real>(),Null<Real>(),0.0001,1.5,std::pair<Real,Real>(cases[c].K,0.1)));
            auto calc=ext::make_shared<FdmLogInnerValue>(payoff,mesher,0);
            const auto& x=mesher->getFdm1dMeshers()[0]->locations();
            Real z=std::log(cases[c].S),spot=(*payoff)(cases[c].S);
            Real pN=splAt(x,rollback(cases[c],p,mesher,calc,gk.second,2),z);
            Real pH=splAt(x,rollback(cases[c],p,mesher,calc,gk.second/2,2),z);
            Real e=std::max(pN+d*(pN-pH),spot)-accRef[c];
            mx=std::max(mx,std::fabs(e));
            std::printf("  %-12s %+.5f\n",cases[c].nm,e);
        }
        std::printf("  max=%.5f %s\n",mx,mx<=0.004?"PASS":"");
    }
}
