// Time-extrapolation and TR-BDF2 experiments on top of harness.cpp
#include "harness.cpp"
#include <cstdio>

// TR-BDF2 rollback: gamma = 2-sqrt(2); first trapezoid substep over
// gamma*dt with projection, then BDF2 substep over (1-gamma)*dt.
static std::vector<Real> rollbackTRBDF2(const Market& m, const Grid& g, Size steps,
                                        bool american) {
    const Size n = g.n;
    const Real gamma = 2.0 - M_SQRT2;
    std::vector<Real> u = initialValues(m, g);
    std::vector<Real> pay(n);
    for (Size i=0;i<n;++i) pay[i]=payoffPoint(m.K,m.isPut,std::exp(g.x[i]));
    const Real dt = m.T/steps;
    auto applyL = [&](const TriOp& L, const std::vector<Real>& v, Size i){
        return L.lo[i]*(i?v[i-1]:0.0)+L.di[i]*v[i]+L.up[i]*(i+1<n?v[i+1]:0.0);
    };
    for (Size k=0; k<steps; ++k) {
        Real t2=m.T-k*dt, t1=m.T-(k+1)*dt;
        Real tm = t2-gamma*dt;
        TriOp L1 = makeOp(m.rConst,m.qConst,m.fwdVar(tm,t2), g);
        TriOp L2 = makeOp(m.rConst,m.qConst,m.fwdVar(t1,tm), g);
        // substep 1: trapezoid over [tm,t2]
        Real h1=gamma*dt;
        std::vector<Real> rhs(n);
        for (Size i=0;i<n;++i) rhs[i]=u[i]+0.5*h1*(applyL(L1,u,i));
        auto y = solveBS(L1, rhs, -0.5*h1, american?&pay:nullptr, m.isPut);
        if (american) for(Size i=0;i<n;++i) y[i]=std::max(y[i],pay[i]);
        // substep 2: BDF2 over non-uniform nodes (t2, tm=t2-gamma*dt, t1)
        // (I - a L2) z = b1*y_mid - b0*u
        Real a = dt*(1-gamma)/(2-gamma);
        Real b1 = 1.0/(gamma*(2-gamma));
        Real b0 = (1-gamma)*(1-gamma)/(gamma*(2-gamma));
        std::vector<Real> rhs2(n);
        for (Size i=0;i<n;++i) rhs2[i]=b1*y[i]-b0*u[i];
        auto z = solveBS(L2, rhs2, -a, american?&pay:nullptr, m.isPut);
        if (american) for(Size i=0;i<n;++i) z[i]=std::max(z[i],pay[i]);
        u.swap(z);
    }
    return u;
}

static Real priceAt(const Market& m, Size xg, Size tg,
                    Real theta, Size ran, ProjMode pm, bool am) {
    Grid g = makeGrid(m, xg);
    auto u = rollback(m, g, tg, theta, ran, pm, am);
    return spline(g.x, u, std::log(m.S));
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
        std::printf("\n=== %zux%zu: extrapolation experiments (american cases) ===\n",
                    cf.xg, cf.tg);
        std::printf("%-34s","method");
        for(Size c=0;c<mks.size();++c) if(c!=3) std::printf("   c%zu   ",c);
        std::printf("  max|err|\n");
        auto report = [&](const char* name, const std::vector<Real>& ps){
            std::printf("%-34s",name); Real mx=0; Size idx=0;
            for(Size c=0;c<mks.size();++c){ if(c==3)continue;
                Real e=ps[idx++]-ref[c]; mx=std::max(mx,std::fabs(e));
                std::printf(" %+.4f",e);
            }
            std::printf("  %.4f\n",mx);
        };
        // baseline CN
        { std::vector<Real> ps; for(Size c=0;c<mks.size();++c) if(c!=3)
            ps.push_back(priceAt(mks[c],cf.xg,cf.tg,0.5,0,PlainProjection,true));
          report("CN N (current)",ps); }
        // Richardson 2P_N - P_N/2
        for (Real damp : {1.0, 0.75, 0.5}) {
            std::vector<Real> ps;
            for(Size c=0;c<mks.size();++c) if(c!=3){
                Real pN =priceAt(mks[c],cf.xg,cf.tg,0.5,0,PlainProjection,true);
                Real pN2=priceAt(mks[c],cf.xg,cf.tg/2,0.5,0,PlainProjection,true);
                Real pe = pN + damp*(pN-pN2);
                pe = std::max(pe, payoffPoint(mks[c].K,mks[c].isPut,mks[c].S));
                ps.push_back(pe);
            }
            char buf[40]; std::snprintf(buf,40,"Richardson damp=%.2f",damp);
            report(buf,ps);
        }
        // Richardson on Rannacher-2 prices
        { std::vector<Real> ps;
          for(Size c=0;c<mks.size();++c) if(c!=3){
            Real pN =priceAt(mks[c],cf.xg,cf.tg,0.5,2,PlainProjection,true);
            Real pN2=priceAt(mks[c],cf.xg,cf.tg/2,0.5,2,PlainProjection,true);
            ps.push_back(std::max(pN+(pN-pN2),
                         payoffPoint(mks[c].K,mks[c].isPut,mks[c].S)));
          }
          report("Richardson on Ran2",ps); }
        // TR-BDF2
        { std::vector<Real> ps;
          for(Size c=0;c<mks.size();++c) if(c!=3){
            Grid g=makeGrid(mks[c],cf.xg);
            auto u=rollbackTRBDF2(mks[c],g,cf.tg,true);
            ps.push_back(spline(g.x,u,std::log(mks[c].S)));
          }
          report("TR-BDF2 + projection",ps); }
    }
    // detailed time convergence of Richardson for case 0 and case 8
    std::printf("\n=== case0 convergence: CN vs Richardson(damp 1, .75, .5) ===\n");
    for (Size N : {Size(20),Size(25),Size(50),Size(100),Size(200)}) {
        Real pN=priceAt(mks[0],200,N,0.5,0,PlainProjection,true);
        Real pH=priceAt(mks[0],200,N/2,0.5,0,PlainProjection,true);
        std::printf("N=%zu: CN=%+.4f  R1=%+.4f R.75=%+.4f R.5=%+.4f\n",N,
            pN-ref[0],
            2*pN-pH-ref[0],
            pN+0.75*(pN-pH)-ref[0],
            pN+0.5*(pN-pH)-ref[0]);
    }
}
