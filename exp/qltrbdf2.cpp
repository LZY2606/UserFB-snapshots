// TR-BDF2 (L-stable, 2nd order) with American projection, single and
// Richardson, on QL primitives.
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
struct Case{Real S,K,T,r,q;bool isPut,termVol;Real vol;std::vector<Real>vt,vv;};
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
struct Coeff{std::vector<Real> lo,di,up;};
Coeff makeCoeff(const Case& c,const ext::shared_ptr<Fdm1dMesher>& m,
                Handle<YieldTermStructure>& rTS,Handle<YieldTermStructure>& qTS,
                Handle<BlackVolTermStructure>& vTS,Real t1,Real t2){
    Size n=m->size();Coeff L;L.lo.resize(n);L.di.resize(n);L.up.resize(n);
    Real r=rTS->forwardRate(t1,t2,Continuous).rate();
    Real q=qTS->forwardRate(t1,t2,Continuous).rate();
    Real v=vTS->blackForwardVariance(t1,t2,c.K)/(t2-t1);
    Real mu=r-q-0.5*v;
    for(Size i=0;i<n;++i){
        Real hm=m->dminus(i),hp=m->dplus(i);
        if(i==0){L.lo[i]=0;L.di[i]=-mu/hp-r;L.up[i]=mu/hp;}
        else if(i==n-1){L.lo[i]=-mu/hm;L.di[i]=mu/hm-r;L.up[i]=0;}
        else{Real dxLo=-hp/(hm*(hm+hp)),dxDi=(hp-hm)/(hm*hp),dxUp=hm/(hp*(hm+hp));
            Real dxxLo=2/(hm*(hm+hp)),dxxDi=-2/(hm*hp),dxxUp=2/(hp*(hm+hp));
            L.lo[i]=mu*dxLo+0.5*v*dxxLo;L.di[i]=mu*dxDi+0.5*v*dxxDi-r;L.up[i]=mu*dxUp+0.5*v*dxxUp;}
    }
    return L;
}
void thomas(const Coeff& L,const std::vector<Real>& rhs,Real a,
            const std::vector<Real>& pay,bool am,std::vector<Real>& y){
    Size n=L.di.size();std::vector<Real> cp(n),dp(n);
    Real beta=1+a*L.di[0];cp[0]=a*L.up[0]/beta;dp[0]=rhs[0]/beta;
    for(Size i=1;i<n;++i){beta=(1+a*L.di[i])-a*L.lo[i]*cp[i-1];
        cp[i]=a*L.up[i]/beta;dp[i]=(rhs[i]-a*L.lo[i]*dp[i-1])/beta;}
    y[n-1]=dp[n-1];for(Size i=n-1;i-->0;)y[i]=dp[i]-cp[i]*y[i+1];
    if(am)for(Size i=0;i<n;++i)y[i]=std::max(y[i],pay[i]);
}
Array trbdf2(const Case& c,const ext::shared_ptr<GeneralizedBlackScholesProcess>& p,
             const ext::shared_ptr<FdmMesherComposite>& mesher,
             const ext::shared_ptr<FdmLogInnerValue>& calc,Size steps,bool am){
    const auto& m=mesher->getFdm1dMeshers()[0];const Size n=m->size();
    const std::vector<Real>& x=m->locations();
    Handle<YieldTermStructure> rTS=p->riskFreeRate(),qTS=p->dividendYield();
    Handle<BlackVolTermStructure> vTS=p->blackVolatility();
    auto payoff=ext::make_shared<PlainVanillaPayoff>(c.isPut?Option::Put:Option::Call,c.K);
    std::vector<Real> u(n);
    for(Size i=0;i<n;++i){FdmLinearOpIterator it(std::vector<Size>{1},std::vector<Size>{i},i);
        u[i]=calc->avgInnerValue(it,c.T);}
    std::vector<Real> pay(n);for(Size i=0;i<n;++i)pay[i]=(*payoff)(std::exp(x[i]));
    const Real dt=c.T/steps, gam=2.0-M_SQRT2;
    std::vector<Real> rhs(n),y(n),z(n);
    for(Size k=0;k<steps;++k){
        Real t2=c.T-k*dt, tm=t2-gam*dt, t1=std::max(0.0,t2-dt);
        Coeff L1=makeCoeff(c,m,rTS,qTS,vTS,tm,t2);
        Coeff L2=makeCoeff(c,m,rTS,qTS,vTS,t1,tm);
        Real h1=gam*dt;
        for(Size i=0;i<n;++i)rhs[i]=u[i]+0.5*h1*(L1.lo[i]*(i?u[i-1]:0.0)+L1.di[i]*u[i]+L1.up[i]*(i+1<n?u[i+1]:0.0));
        thomas(L1,rhs,-0.5*h1,pay,am,y);
        Real a=dt*(1-gam)/(2-gam);
        Real b1=1.0/(gam*(2-gam)), b0=(1-gam)*(1-gam)/(gam*(2-gam));
        for(Size i=0;i<n;++i)rhs[i]=b1*y[i]-b0*u[i];
        thomas(L2,rhs,-a,pay,am,z);
        u.swap(z);
    }
    Array out(n);for(Size i=0;i<n;++i)out[i]=u[i];return out;
}
Real interp(const std::vector<Real>& x,const Array& u,Real z){
    MonotonicCubicNaturalSpline sp(x.begin(),x.end(),u.begin());return sp(z);}
}
int main(){
    std::vector<Case> cases={
        {100,100,1,0.04,0.0,true,false,0.30,{},{}},
        {85,100,0.5,0.06,0.0,true,false,0.20,{},{}},
        {100,90,1,0.02,0.05,false,false,0.25,{},{}},
        {100,100,1,0.04,0.0,true,true,0.0,{1.0/3,2.0/3,1},{0.25,0.30,0.27}},
        {100,90,1,0.02,0.05,false,true,0.0,{1.0/3,2.0/3,1},{0.25,0.30,0.27}},
        {100,90,0.25,0.03,0.0,true,false,0.50,{},{}},
        {100,110,0.75,0.01,0.07,false,false,0.40,{},{}},
        {100,100,3,0.05,0.02,true,false,0.25,{},{}},
    };
    Real refv[]={10.22840727,15.00000417,13.65904274,9.20341637,14.42856453,
                 5.04068264,8.30362469,13.04863772};
    for(auto cf:{std::pair<Size,Size>{120,20},{200,50}}){
        Size xg=cf.first,tg=cf.second;
        std::printf("\n=== %zux%zu TR-BDF2 ===\n",xg,tg);
        std::printf("%-4s %12s %12s %12s\n","case","single","richardson","ref");
        Real mS=0,mR=0;
        for(Size c=0;c<cases.size();++c){
            auto p=proc(cases[c]);
            auto payoff=ext::make_shared<PlainVanillaPayoff>(cases[c].isPut?Option::Put:Option::Call,cases[c].K);
            auto mesher=ext::make_shared<FdmMesherComposite>(
                ext::make_shared<FdmBlackScholesMesher>(xg,p,cases[c].T,cases[c].K,
                    Null<Real>(),Null<Real>(),0.0001,1.5,std::pair<Real,Real>(cases[c].K,0.1)));
            auto calc=ext::make_shared<FdmLogInnerValue>(payoff,mesher,0);
            const auto& x=mesher->getFdm1dMeshers()[0]->locations();
            Real z=std::log(cases[c].S),spot=(*payoff)(cases[c].S);
            Real pN=interp(x,trbdf2(cases[c],p,mesher,calc,tg,true),z);
            Real pH=interp(x,trbdf2(cases[c],p,mesher,calc,tg/2,true),z);
            Real rich=std::max(2*pN-pH,spot);
            mS=std::max(mS,std::fabs(pN-refv[c]));mR=std::max(mR,std::fabs(rich-refv[c]));
            std::printf("%-4zu %12.5f %12.5f %12.5f\n",c,pN-refv[c],rich-refv[c],refv[c]);
        }
        std::printf("max|err| single=%.5f rich=%.5f\n",mS,mR);
    }
}
