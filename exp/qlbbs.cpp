// BBSR-style: seed the grid one step before maturity with analytic European
// values, then apply American projection and roll back with Rannacher/CN.
// QL primitives for mesher/term structures; analytic European via Black.
#include <ql/methods/finitedifferences/meshers/fdmblackscholesmesher.hpp>
#include <ql/methods/finitedifferences/meshers/fdmmeshercomposite.hpp>
#include <ql/methods/finitedifferences/utilities/fdminnervaluecalculator.hpp>
#include <ql/math/interpolations/cubicinterpolation.hpp>
#include <ql/math/distributions/normaldistribution.hpp>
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
// analytic European value at grid node S=exp(x), valued at time t0, expiry T
Real euroAt(const Case& c,Handle<YieldTermStructure>& rTS,
            Handle<BlackVolTermStructure>& vTS,Real Sval,Real t0){
    Real tau=c.T-t0;
    if(tau<=0) return c.isPut?std::max(c.K-Sval,0.0):std::max(Sval-c.K,0.0);
    Real var=vTS->blackVariance(c.T,c.K)-vTS->blackVariance(t0,c.K);
    if(var<0)var=0;
    Real sig=std::sqrt(var/tau);
    Real df=rTS->discount(c.T)/rTS->discount(t0);
    Real qf=1.0; // q handled via drift below; this subset has flat q only
    Real r=c.r, q=c.q;
    Real d1=(std::log(Sval/c.K)+(r-q+0.5*sig*sig)*tau)/(sig*std::sqrt(tau));
    Real d2=d1-sig*std::sqrt(tau);
    CumulativeNormalDistribution N;
    if(c.isPut) return c.K*std::exp(-r*tau)*N(-d2)-Sval*std::exp(-q*tau)*N(-d1);
    return Sval*std::exp(-q*tau)*N(d1)-c.K*std::exp(-r*tau)*N(d2);
}
// bbs: seed analytically at t=dt; otherwise normal terminal cell averages.
Array rollback(const Case& c,const ext::shared_ptr<GeneralizedBlackScholesProcess>& p,
               const ext::shared_ptr<FdmMesherComposite>& mesher,
               const ext::shared_ptr<FdmLogInnerValue>& calc,Size steps,Size ran,
               bool bbs){
    const auto& m=mesher->getFdm1dMeshers()[0];const Size n=m->size();
    const std::vector<Real>& x=m->locations();
    Handle<YieldTermStructure> rTS=p->riskFreeRate(),qTS=p->dividendYield();
    Handle<BlackVolTermStructure> vTS=p->blackVolatility();
    auto payoff=ext::make_shared<PlainVanillaPayoff>(c.isPut?Option::Put:Option::Call,c.K);
    std::vector<Real> u(n);
    const Real dt=c.T/steps;
    if(bbs){
        // seed one step before maturity: calendar time t0 = T-dt, tau = dt
        Real t0=c.T-dt;
        for(Size i=0;i<n;++i)
            u[i]=std::max(euroAt(c,rTS,vTS,std::exp(x[i]),t0),(*payoff)(std::exp(x[i])));
    } else {
        for(Size i=0;i<n;++i){FdmLinearOpIterator it(std::vector<Size>{1},std::vector<Size>{i},i);
            u[i]=calc->avgInnerValue(it,c.T);}
    }
    std::vector<Real> pay(n);for(Size i=0;i<n;++i)pay[i]=(*payoff)(std::exp(x[i]));
    std::vector<Real> lo(n),di(n),up(n),cp(n),dp(n),rhs(n),y(n);
    // BBS already applied exercise at t=dt, then N-1 further steps to 0.
    Size start = bbs?1:0;
    for(Size k=start;k<steps;++k){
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
        // for BBS the first PDE step (k=1) uses implicit to keep damping
        Real th=(k<ran+start)?1.0:0.5;
        for(Size i=0;i<n;++i)rhs[i]=u[i]+(1-th)*dt*(lo[i]*(i?u[i-1]:0.0)+di[i]*u[i]+up[i]*(i+1<n?u[i+1]:0.0));
        Real a=-th*dt;Real beta=1+a*di[0];cp[0]=a*up[0]/beta;dp[0]=rhs[0]/beta;
        for(Size i=1;i<n;++i){beta=(1+a*di[i])-a*lo[i]*cp[i-1];cp[i]=a*up[i]/beta;dp[i]=(rhs[i]-a*lo[i]*dp[i-1])/beta;}
        y[n-1]=dp[n-1];for(Size i=n-1;i-->0;)y[i]=dp[i]-cp[i]*y[i+1];
        for(Size i=0;i<n;++i)u[i]=std::max(y[i],pay[i]);
    }
    Array out(n);for(Size i=0;i<n;++i)out[i]=u[i];return out;
}
Real interp(const std::vector<Real>& x,const Array& u,Real z){
    MonotonicCubicNaturalSpline sp(x.begin(),x.end(),u.begin());return sp(z);}
}
int main(){
    std::vector<Case> cases={
        {"put ATM1y",100,100,1,0.04,0.0,true,false,0.30,{},{}},
        {"put ITM.5y",85,100,0.5,0.06,0.0,true,false,0.20,{},{}},
        {"call div1y",100,90,1,0.02,0.05,false,false,0.25,{},{}},
        {"put tvol1y",100,100,1,0.04,0.0,true,true,0.0,{1.0/3,2.0/3,1},{0.25,0.30,0.27}},
        {"call tvol",100,90,1,0.02,0.05,false,true,0.0,{1.0/3,2.0/3,1},{0.25,0.30,0.27}},
        {"put OTM.25",100,90,0.25,0.03,0.0,true,false,0.50,{},{}},
        {"call ITMdiv",100,110,0.75,0.01,0.07,false,false,0.40,{},{}},
        {"put ATM3y",100,100,3,0.05,0.02,true,false,0.25,{},{}},
    };
    Real refv[]={10.22840727,15.00000417,13.65904274,9.20341637,14.42856453,
                 5.04068264,8.30362469,13.04863772};
    for(auto cf:{std::pair<Size,Size>{120,20},{200,50}}){
        Size xg=cf.first,tg=cf.second;
        std::printf("\n=== %zux%zu BBS + Ran2 + Richardson ===\n",xg,tg);
        std::printf("%-12s %10s %10s %10s %10s\n","case","bbsSingle","bbsRich","stdRich","ref");
        Real mB=0,mR=0,mS=0;
        for(Size c=0;c<cases.size();++c){
            auto p=proc(cases[c]);
            auto payoff=ext::make_shared<PlainVanillaPayoff>(cases[c].isPut?Option::Put:Option::Call,cases[c].K);
            auto mesher=ext::make_shared<FdmMesherComposite>(
                ext::make_shared<FdmBlackScholesMesher>(xg,p,cases[c].T,cases[c].K,
                    Null<Real>(),Null<Real>(),0.0001,1.5,std::pair<Real,Real>(cases[c].K,0.1)));
            auto calc=ext::make_shared<FdmLogInnerValue>(payoff,mesher,0);
            const auto& x=mesher->getFdm1dMeshers()[0]->locations();
            Real z=std::log(cases[c].S),spot=(*payoff)(cases[c].S);
            Real bN=interp(x,rollback(cases[c],p,mesher,calc,tg,2,true),z);
            Real bH=interp(x,rollback(cases[c],p,mesher,calc,tg/2,2,true),z);
            Real sN=interp(x,rollback(cases[c],p,mesher,calc,tg,2,false),z);
            Real sH=interp(x,rollback(cases[c],p,mesher,calc,tg/2,2,false),z);
            Real bbsRich=std::max(2*bN-bH,spot);
            Real stdRich=std::max(2*sN-sH,spot);
            mB=std::max(mB,std::fabs(bN-refv[c]));
            mR=std::max(mR,std::fabs(bbsRich-refv[c]));
            mS=std::max(mS,std::fabs(stdRich-refv[c]));
            std::printf("%-12s %10.5f %10.5f %10.5f %10.5f\n",cases[c].nm,
                bN-refv[c],bbsRich-refv[c],stdRich-refv[c],refv[c]);
        }
        std::printf("max: bbsSingle=%.5f bbsRich=%.5f stdRich=%.5f\n",mB,mR,mS);
    }
}
