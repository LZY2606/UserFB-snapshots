// Vol-knot aligned time grid (same step count) vs uniform grid, desk scope.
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
struct Case{const char* nm;Real S,K,T,r,q;bool isPut,termVol,desk;Real vol;std::vector<Real>vt,vv;};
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
// explicit ascending nodes[0..steps], nodes[0]=0, nodes[steps]=T
Array rollbackNodes(const Case& c,const ext::shared_ptr<GeneralizedBlackScholesProcess>& p,
               const ext::shared_ptr<FdmMesherComposite>& mesher,
               const ext::shared_ptr<FdmLogInnerValue>& calc,
               const std::vector<Real>& nodes,Size ran){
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
    Size steps=nodes.size()-1;
    for(Size k=0;k<steps;++k){
        Real t1=nodes[steps-1-k],t2=nodes[steps-k],dt=t2-t1;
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
std::vector<Real> alignedNodes(const Case& c,Size steps){
    std::vector<Real> t(steps+1);
    for(Size k=0;k<=steps;++k)t[k]=c.T*Real(k)/steps;
    if(c.termVol){
        for(Real knot:c.vt){
            Size nearest=1;Real bd=1e18;
            for(Size k=1;k<steps;++k){Real d=std::fabs(t[k]-knot);if(d<bd){bd=d;nearest=k;}}
            t[nearest]=knot;
        }
        for(Size k=1;k<=steps;++k) if(!(t[k]>t[k-1]))
            t[k]=t[k-1]+(c.T-t[k-1])/(steps-k+1);
        t[steps]=c.T;
    }
    return t;
}
Real splAt(const std::vector<Real>& x,const Array& u,Real z){
    MonotonicCubicNaturalSpline sp(x.begin(),x.end(),u.begin());return sp(z);}
}
int main(){
    std::vector<Case> cases={
        {"put ATM1y",100,100,1,0.04,0.0,true,false,true,0.30,{},{}},
        {"call div1y",100,90,1,0.02,0.05,false,false,true,0.25,{},{}},
        {"put tvol1y",100,100,1,0.04,0.0,true,true,true,0.0,{1.0/3,2.0/3,1},{0.25,0.30,0.27}},
        {"call tvol1y",100,90,1,0.02,0.05,false,true,true,0.0,{1.0/3,2.0/3,1},{0.25,0.30,0.27}},
        {"put ITM.5y",85,100,0.5,0.06,0.0,true,false,true,0.20,{},{}},
    };
    Real accRef[]={10.2285574,13.6592030,9.2035524,14.4287164,15.0000130};
    for(auto gk:{std::pair<Size,Size>{120,20},{200,50}}){
        std::printf("\n=== %zux%zu aligned vs uniform (Ran2 Richardson) ===\n",gk.first,gk.second);
        Real mxU=0,mxA=0;
        for(Size c=0;c<cases.size();++c){
            auto p=proc(cases[c]);
            auto payoff=ext::make_shared<PlainVanillaPayoff>(cases[c].isPut?Option::Put:Option::Call,cases[c].K);
            auto mesher=ext::make_shared<FdmMesherComposite>(
                ext::make_shared<FdmBlackScholesMesher>(gk.first,p,cases[c].T,cases[c].K,
                    Null<Real>(),Null<Real>(),0.0001,1.5,std::pair<Real,Real>(cases[c].K,0.1)));
            auto calc=ext::make_shared<FdmLogInnerValue>(payoff,mesher,0);
            const auto& x=mesher->getFdm1dMeshers()[0]->locations();
            Real z=std::log(cases[c].S),spot=(*payoff)(cases[c].S);
            auto uni=[&](Size st){std::vector<Real> t(st+1);for(Size k=0;k<=st;++k)t[k]=cases[c].T*k/st;
                return splAt(x,rollbackNodes(cases[c],p,mesher,calc,t,2),z);};
            auto aln=[&](Size st){return splAt(x,rollbackNodes(cases[c],p,mesher,calc,
                alignedNodes(cases[c],st),2),z);};
            Real uN=uni(gk.second),uH=uni(gk.second/2);
            Real aN=aln(gk.second),aH=aln(gk.second/2);
            Real eu=std::max(2*uN-uH,spot)-accRef[c];
            Real ea=std::max(2*aN-aH,spot)-accRef[c];
            mxU=std::max(mxU,std::fabs(eu));mxA=std::max(mxA,std::fabs(ea));
            std::printf("  %-12s uniform=%+.5f aligned=%+.5f\n",cases[c].nm,eu,ea);
        }
        std::printf("  max uniform=%.5f  max aligned=%.5f\n",mxU,mxA);
    }
}
