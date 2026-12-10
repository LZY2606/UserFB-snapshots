// Non-uniform (nested) time grids, vol-knot alignment, and extrapolation
// on those grids. Step count is unchanged; only step sizes are redistributed.
#include "harness.cpp"
#include <cstdio>

// Rollback on an explicit list of time nodes (ascending from 0 to T).
// nodes[0]=0, nodes.back()=T; backward rollback from T to 0. Ran = number of
// implicit steps taken at the start (closest to T).
static std::vector<Real> rollbackNodes(const Market& m, const Grid& g,
                                       const std::vector<Real>& nodes, Size ran,
                                       bool american) {
    const Size n = g.n, steps = nodes.size()-1;
    std::vector<Real> u = initialValues(m, g);
    std::vector<Real> pay(n);
    for (Size i=0;i<n;++i) pay[i]=payoffPoint(m.K,m.isPut,std::exp(g.x[i]));
    for (Size k=0; k<steps; ++k) {
        // backward: interval [nodes[steps-1-k], nodes[steps-k]]
        Real t1 = nodes[steps-1-k], t2 = nodes[steps-k];
        Real h = t2-t1, th = k < ran ? 1.0 : 0.5;
        TriOp L = makeOp(m.rConst,m.qConst,m.fwdVar(t1,t2), g);
        std::vector<Real> rhs(n);
        for (Size i=0;i<n;++i)
            rhs[i]=u[i]+(1-th)*h*(L.lo[i]*(i?u[i-1]:0.0)+L.di[i]*u[i]
                                  +L.up[i]*(i+1<n?u[i+1]:0.0));
        auto y=solveBS(L,rhs,-th*h,american?&pay:nullptr,m.isPut);
        if (american) for(Size i=0;i<n;++i) y[i]=std::max(y[i],pay[i]);
        u.swap(y);
    }
    return u;
}

// fine nodes: N intervals, power-p spacing of calendar time, with forced
// inclusion of variance knots (snapped to the grid). Coarse = every 2nd node.
static std::vector<Real> fineNodes(const Market& m, Size N, Real p,
                                   bool alignKnots) {
    std::vector<Real> t(N+1);
    for (Size k=0;k<=N;++k) t[k]=m.T*std::pow(Real(k)/N, p);
    t[0]=0; t[N]=m.T;
    if (alignKnots) {
        // snap each interior knot to the nearest fine node (keeps N nodes)
        std::vector<Real> out=t;
        for (Size j=1;j+1<m.tKnot.size();++j) {
            Real tk=m.tKnot[j];
            Size best=1; Real bd=1e18;
            for (Size k=1;k<N;++k){ Real d=std::fabs(t[k]-tk); if(d<bd){bd=d;best=k;} }
            out[best]=tk;
        }
        // enforce strict monotonicity after snapping
        for (Size k=1;k<=N;++k) if (!(out[k]>out[k-1]))
            out[k]=out[k-1]+(m.T-out[k-1])/(N-k+1);
        out[N]=m.T;
        return out;
    }
    return t;
}
static std::vector<Real> coarseNodes(const std::vector<Real>& fine) {
    std::vector<Real> c;
    for (Size k=0;k<fine.size();k+=2) c.push_back(fine[k]);
    if (c.back()!=fine.back()) c.push_back(fine.back());
    return c;
}

static Real priceOn(const Market& m, Size xg, const std::vector<Real>& nodes,
                    Size ran) {
    Grid g=makeGrid(m,xg);
    auto u=rollbackNodes(m,g,nodes,ran,true);
    return spline(g.x,u,std::log(m.S));
}

int main(){
    auto mks=cases();
    std::vector<Real> ref(mks.size());
    for (Size c=0;c<mks.size();++c){
        if (c<=3||c>=6) ref[c]=crrConstVol(mks[c],8000,c!=3);
        else { Grid g=makeGrid(mks[c],800);
               auto u=rollback(mks[c],g,2000,0.5,4,BrennanSchwartz,true);
               ref[c]=spline(g.x,u,std::log(mks[c].S)); }
    }
    struct Conf{Size xg,tg;};
    Conf confs[]={{120,20},{200,50}};
    for (auto cf:confs){
        std::printf("\n=== %zux%zu: non-uniform time grids + Ran2 Richardson ===\n",
                    cf.xg,cf.tg);
        std::printf("%-34s","grid");
        for(Size c=0;c<mks.size();++c)if(c!=3)std::printf("   c%zu   ",c);
        std::printf("  max|err|\n");
        auto report=[&](const char* name,auto fn){
            std::printf("%-34s",name);Real mx=0;
            for(Size c=0;c<mks.size();++c){if(c==3)continue;
                Real e=fn(c)-ref[c];mx=std::max(mx,std::fabs(e));
                std::printf(" %+.4f",e);}
            std::printf("  %.4f\n",mx);};
        for (Real p : {1.0, 1.25, 1.5, 2.0}) {
            for (bool align : {false, true}) {
                char buf[48]; std::snprintf(buf,48,"p=%.2f align=%d",p,(int)align);
                report(buf,[&](Size c){
                    auto f=fineNodes(mks[c],cf.tg,p,align);
                    auto h=coarseNodes(f);
                    Real p1=priceOn(mks[c],cf.xg,f,2);
                    Real p2=priceOn(mks[c],cf.xg,h,2);
                    return std::max(2*p1-p2,
                           payoffPoint(mks[c].K,mks[c].isPut,mks[c].S));
                });
            }
        }
        // single (no extrapolation) on p=1.5 aligned
        report("single p=1.5 align=1 Ran2",[&](Size c){
            auto f=fineNodes(mks[c],cf.tg,1.5,true);
            return priceOn(mks[c],cf.xg,f,2);
        });
    }
}
