// Spatial error/interpolation, spatial Richardson, TR-BDF2 extrapolation.
#include "harness.cpp"
#include <cstdio>

static Real priceAt(const Market& m, Size xg, Size tg,
                    Real theta, Size ran, ProjMode pm, bool am) {
    Grid g = makeGrid(m, xg);
    auto u = rollback(m, g, tg, theta, ran, pm, am);
    return spline(g.x, u, std::log(m.S));
}
static Real linInterp(const Grid& g, const std::vector<Real>& u, Real z) {
    Size i=0; while (i+1<g.n && g.x[i+1]<z) ++i;
    Real w=(z-g.x[i])/(g.x[i+1]-g.x[i]);
    return u[i]*(1-w)+u[i+1]*w;
}

// TR-BDF2 (from richardson.cpp)
static std::vector<Real> rollbackTRBDF2(const Market& m, const Grid& g, Size steps,
                                        bool american) {
    const Size n = g.n;
    const Real gamma = 2.0 - M_SQRT2;
    std::vector<Real> u = initialValues(m, g);
    std::vector<Real> pay(n);
    for (Size i=0;i<n;++i) pay[i]=payoffPoint(m.K,m.isPut,std::exp(g.x[i]));
    const Real dt = m.T/steps;
    auto applyL=[&](const TriOp& L,const std::vector<Real>& v,Size i){
        return L.lo[i]*(i?v[i-1]:0.0)+L.di[i]*v[i]+L.up[i]*(i+1<n?v[i+1]:0.0);};
    for (Size k=0;k<steps;++k){
        Real t2=m.T-k*dt, t1=m.T-(k+1)*dt, tm=t2-gamma*dt;
        TriOp L1=makeOp(m.rConst,m.qConst,m.fwdVar(tm,t2),g);
        TriOp L2=makeOp(m.rConst,m.qConst,m.fwdVar(t1,tm),g);
        Real h1=gamma*dt;
        std::vector<Real> rhs(n);
        for(Size i=0;i<n;++i)rhs[i]=u[i]+0.5*h1*applyL(L1,u,i);
        auto y=solveBS(L1,rhs,-0.5*h1,american?&pay:nullptr,m.isPut);
        if(american)for(Size i=0;i<n;++i)y[i]=std::max(y[i],pay[i]);
        Real a=dt*(1-gamma)/(2-gamma);
        Real b1=1.0/(gamma*(2-gamma)), b0=(1-gamma)*(1-gamma)/(gamma*(2-gamma));
        std::vector<Real> rhs2(n);
        for(Size i=0;i<n;++i)rhs2[i]=b1*y[i]-b0*u[i];
        auto z=solveBS(L2,rhs2,-a,american?&pay:nullptr,m.isPut);
        if(american)for(Size i=0;i<n;++i)z[i]=std::max(z[i],pay[i]);
        u.swap(z);
    }
    return u;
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
    // interpolation comparison at high time resolution
    std::printf("=== interp: spline vs linear (2000 steps, Ran4 BS-LCP) ===\n");
    for (Size xg : {Size(120),Size(200)}) {
        std::printf("x=%zu\n", xg);
        for (Size c=0;c<mks.size();++c){ if(c==3)continue;
            Grid g=makeGrid(mks[c],xg);
            auto u=rollback(mks[c],g,2000,0.5,4,BrennanSchwartz,true);
            Real z=std::log(mks[c].S);
            std::printf("  c%zu spline=%+.5f linear=%+.5f\n",c,
                spline(g.x,u,z)-ref[c], linInterp(g,u,z)-ref[c]);
        }
    }
    struct Conf{Size xg,tg;};
    Conf confs[]={{120,20},{200,50}};
    for (auto cf:confs){
        std::printf("\n=== %zux%zu ===\n",cf.xg,cf.tg);
        std::printf("%-34s","method");
        for(Size c=0;c<mks.size();++c)if(c!=3)std::printf("   c%zu   ",c);
        std::printf("  max|err|\n");
        auto report=[&](const char* name,auto fn){
            std::printf("%-34s",name);Real mx=0;
            for(Size c=0;c<mks.size();++c){if(c==3)continue;
                Real e=fn(c)-ref[c];mx=std::max(mx,std::fabs(e));
                std::printf(" %+.4f",e);}
            std::printf("  %.4f\n",mx);};
        // TR-BDF2 Richardson
        report("TR-BDF2 Richardson", [&](Size c){
            Grid g1=makeGrid(mks[c],cf.xg);
            auto u1=rollbackTRBDF2(mks[c],g1,cf.tg,true);
            Real p1=spline(g1.x,u1,std::log(mks[c].S));
            Grid g2=makeGrid(mks[c],cf.xg);
            auto u2=rollbackTRBDF2(mks[c],g2,cf.tg/2,true);
            Real p2=spline(g2.x,u2,std::log(mks[c].S));
            return std::max(2*p1-p2,payoffPoint(mks[c].K,mks[c].isPut,mks[c].S));
        });
        // Ran2 Richardson with LINEAR interpolation at spot
        report("Ran2 Rich + linear interp", [&](Size c){
            auto pr=[&](Size tg){
                Grid g=makeGrid(mks[c],cf.xg);
                auto u=rollback(mks[c],g,tg,0.5,2,PlainProjection,true);
                return linInterp(g,u,std::log(mks[c].S));
            };
            return std::max(2*pr(cf.tg)-pr(cf.tg/2),
                   payoffPoint(mks[c].K,mks[c].isPut,mks[c].S));
        });
        // full spatial+temporal Richardson: 4 solves (x=X,X/2) x (t=N,N/2), Ran2
        report("space+time Richardson Ran2", [&](Size c){
            auto pr=[&](Size xg,Size tg){
                Grid g=makeGrid(mks[c],xg);
                auto u=rollback(mks[c],g,tg,0.5,2,PlainProjection,true);
                return spline(g.x,u,std::log(mks[c].S));
            };
            Real pNN=pr(cf.xg,cf.tg), pNH=pr(cf.xg,cf.tg/2);
            Real pHN=pr(cf.xg/2,cf.tg), pHH=pr(cf.xg/2,cf.tg/2);
            Real tFine=2*pNN-pNH, tCoarse=2*pHN-pHH;
            return std::max(2*tFine-tCoarse,
                   payoffPoint(mks[c].K,mks[c].isPut,mks[c].S));
        });
        // temporal Richardson Ran2 then spot max(price, payoff) already applied
    }
}
