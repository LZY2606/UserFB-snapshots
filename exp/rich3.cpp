// Three-level extrapolation, TR-BDF2 extrapolation, half-step Rannacher,
// and convergence order tables for the hard cases.
#include "harness.cpp"
#include <cstdio>

static Real priceAt(const Market& m, Size xg, Size tg,
                    Real theta, Size ran, ProjMode pm, bool am) {
    Grid g = makeGrid(m, xg);
    auto u = rollback(m, g, tg, theta, ran, pm, am);
    return spline(g.x, u, std::log(m.S));
}

// Rannacher with quarter-size implicit start-up steps: 4 implicit steps of
// dt/2 (total 2dt of model time absorbed at the beginning), then CN.
static std::vector<Real> rollbackRanHalf(const Market& m, const Grid& g, Size steps,
                                         Size nImplicit, bool american) {
    const Size n = g.n;
    std::vector<Real> u = initialValues(m, g);
    std::vector<Real> pay(n);
    for (Size i=0;i<n;++i) pay[i]=payoffPoint(m.K,m.isPut,std::exp(g.x[i]));
    const Real dt = m.T/steps;
    // number of half-size implicit steps (each dt/2), then remaining CN steps
    Size done = 0;
    Real t = m.T;
    auto stepOnce = [&](Real h, Real theta){
        Real t2=t, t1=t-h;
        TriOp L = makeOp(m.rConst,m.qConst,m.fwdVar(t1,t2), g);
        std::vector<Real> rhs(n);
        for (Size i=0;i<n;++i)
            rhs[i]=u[i]+(1-theta)*h*(L.lo[i]*(i?u[i-1]:0.0)+L.di[i]*u[i]
                                     +L.up[i]*(i+1<n?u[i+1]:0.0));
        auto y = solveBS(L, rhs, -theta*h, american?&pay:nullptr, m.isPut);
        if (american) for(Size i=0;i<n;++i) y[i]=std::max(y[i],pay[i]);
        u.swap(y); t=t1;
    };
    for (Size k=0; k<nImplicit; ++k) { stepOnce(dt/2, 1.0); ++done; }
    // 'done' half steps cover done*dt/2 of time; remaining time in full CN steps.
    // Build a uniform CN grid over the remaining interval to t=0.
    Size cnSteps = steps - done/2;
    Real rem = t;
    Real hcn = rem/cnSteps;
    for (Size k=0; k<cnSteps; ++k) {
        Real t2=t, t1=t-hcn;
        TriOp L = makeOp(m.rConst,m.qConst,m.fwdVar(t1,t2), g);
        std::vector<Real> rhs(n);
        for (Size i=0;i<n;++i)
            rhs[i]=u[i]+0.5*hcn*(L.lo[i]*(i?u[i-1]:0.0)+L.di[i]*u[i]
                                 +L.up[i]*(i+1<n?u[i+1]:0.0));
        auto y = solveBS(L, rhs, -0.5*hcn, american?&pay:nullptr, m.isPut);
        if (american) for(Size i=0;i<n;++i) y[i]=std::max(y[i],pay[i]);
        u.swap(y); t-=hcn;
    }
    (void)done;
    return u;
}
static Real priceRanHalf(const Market& m, Size xg, Size tg, Size nImp, bool am) {
    Grid g=makeGrid(m,xg);
    auto u=rollbackRanHalf(m,g,tg,nImp,am);
    return spline(g.x,u,std::log(m.S));
}

int main(){
    auto mks = cases();
    std::vector<Real> ref(mks.size());
    for (Size c=0;c<mks.size();++c){
        if (c<=3||c>=6) ref[c]=crrConstVol(mks[c],8000,c!=3);
        else { Grid g=makeGrid(mks[c],800);
               auto u=rollback(mks[c],g,2000,0.5,4,BrennanSchwartz,true);
               ref[c]=spline(g.x,u,std::log(mks[c].S)); }
    }
    struct Conf { Size xg, tg; };
    Conf confs[] = {{120,20},{200,50}};
    for (auto cf : confs) {
        std::printf("\n=== %zux%zu ===\n", cf.xg, cf.tg);
        std::printf("%-34s","method");
        for(Size c=0;c<mks.size();++c) if(c!=3) std::printf("   c%zu   ",c);
        std::printf("  max|err|\n");
        auto report=[&](const char* name, auto fn){
            std::printf("%-34s",name); Real mx=0;
            for(Size c=0;c<mks.size();++c){ if(c==3)continue;
                Real e=fn(c)-ref[c]; mx=std::max(mx,std::fabs(e));
                std::printf(" %+.4f",e);
            }
            std::printf("  %.4f\n",mx);
        };
        // three-level Richardson on Ran2: P* = (4Q_N-Q_N2)/3, Q=2P-P/2
        report("3-level Richardson Ran2", [&](Size c){
            Real p1=priceAt(mks[c],cf.xg,cf.tg,0.5,2,PlainProjection,true);
            Size n2=cf.tg/2, n4=cf.tg/4;
            Real p2=priceAt(mks[c],cf.xg,n2,0.5,2,PlainProjection,true);
            Real p3=priceAt(mks[c],cf.xg,n4,0.5,2,PlainProjection,true);
            Real q1=2*p1-p2, q2=2*p2-p3;
            return std::max((4*q1-q2)/3,
                   payoffPoint(mks[c].K,mks[c].isPut,mks[c].S));
        });
        // half-step rannacher, 2 implicit half steps
        report("RanHalf2 single", [&](Size c){
            return priceRanHalf(mks[c],cf.xg,cf.tg,2,true);
        });
        report("RanHalf2 Richardson", [&](Size c){
            Real p1=priceRanHalf(mks[c],cf.xg,cf.tg,2,true);
            Real p2=priceRanHalf(mks[c],cf.xg,cf.tg/2,2,true);
            return std::max(2*p1-p2,
                   payoffPoint(mks[c].K,mks[c].isPut,mks[c].S));
        });
        report("RanHalf4 Richardson", [&](Size c){
            Real p1=priceRanHalf(mks[c],cf.xg,cf.tg,4,true);
            Real p2=priceRanHalf(mks[c],cf.xg,cf.tg/2,4,true);
            return std::max(2*p1-p2,
                   payoffPoint(mks[c].K,mks[c].isPut,mks[c].S));
        });
        // single Ran2 price (no extrapolation) for reference
        report("Ran2 single", [&](Size c){
            return priceAt(mks[c],cf.xg,cf.tg,0.5,2,PlainProjection,true);
        });
    }
    // convergence order table, hard cases c7 and c8 at 120 and 200 space
    std::printf("\n=== convergence of Ran2 Richardson (case 7,8) ===\n");
    for (Size c : {Size(7), Size(8)})
      for (Size xg : {Size(120), Size(200)}) {
        std::printf("case %zu x=%zu:\n", c, xg);
        for (Size N : {Size(10),Size(20),Size(40),Size(80),Size(160)}) {
            Real pN=priceAt(mks[c],xg,N,0.5,2,PlainProjection,true);
            Real pH=priceAt(mks[c],xg,N/2,0.5,2,PlainProjection,true);
            Real pe=2*pN-pH;
            std::printf("  N=%3zu single=%+.5f rich=%+.5f\n",N,
                        pN-ref[c], pe-ref[c]);
        }
      }
}
