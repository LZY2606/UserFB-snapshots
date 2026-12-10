// Adaptive (order-estimating) Richardson using three time levels.
#include "harness.cpp"
#include <cstdio>

static Real priceAt(const Market& m, Size xg, Size tg, Size ran) {
    Grid g = makeGrid(m, xg);
    auto u = rollback(m, g, tg, 0.5, ran, PlainProjection, true);
    return spline(g.x, u, std::log(m.S));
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
        std::printf("\n=== %zux%zu: adaptive Richardson (Ran2) ===\n",cf.xg,cf.tg);
        std::printf("%-34s","method");
        for(Size c=0;c<mks.size();++c)if(c!=3)std::printf("   c%zu   ",c);
        std::printf("  max|err|\n");
        auto report=[&](const char* name,auto fn){
            std::printf("%-34s",name);Real mx=0;
            for(Size c=0;c<mks.size();++c){if(c==3)continue;
                Real e=fn(c)-ref[c];mx=std::max(mx,std::fabs(e));
                std::printf(" %+.4f",e);}
            std::printf("  %.4f\n",mx);};
        // generalized Richardson: factor f=1/(2^p-1), p from ratio of corrections
        report("adaptive order Richardson",[&](Size c){
            Real p1=priceAt(mks[c],cf.xg,cf.tg,2);
            Real p2=priceAt(mks[c],cf.xg,cf.tg/2,2);
            Real p3=priceAt(mks[c],cf.xg,cf.tg/4,2);
            Real e1=p1-p2, e2=p2-p3;
            Real R = std::fabs(e2)>1e-12 ? e1/e2 : 0.5;
            R = std::min(std::max(R,0.0625),0.95); // clamp p in [~0.07,4]
            Real p = std::log(R)/std::log(0.5);
            Real f = 1.0/(std::pow(2.0,p)-1.0);
            return std::max(p1+f*e1,
                   payoffPoint(mks[c].K,mks[c].isPut,mks[c].S));
        });
        // Aitken delta-squared style: assume geometric error sequence
        report("Aitken-like",[&](Size c){
            Real p1=priceAt(mks[c],cf.xg,cf.tg,2);
            Real p2=priceAt(mks[c],cf.xg,cf.tg/2,2);
            Real p3=priceAt(mks[c],cf.xg,cf.tg/4,2);
            Real denom=(p1-2*p2+p3);
            Real pe = std::fabs(denom)>1e-12 ? p1-(p1-p2)*(p1-p2)/denom : 2*p1-p2;
            return std::max(pe,
                   payoffPoint(mks[c].K,mks[c].isPut,mks[c].S));
        });
        // blended: average of adaptive and full Richardson
        report("blend adaptive/full",[&](Size c){
            Real p1=priceAt(mks[c],cf.xg,cf.tg,2);
            Real p2=priceAt(mks[c],cf.xg,cf.tg/2,2);
            Real p3=priceAt(mks[c],cf.xg,cf.tg/4,2);
            Real e1=p1-p2, e2=p2-p3;
            Real R = std::fabs(e2)>1e-12 ? e1/e2 : 0.5;
            R = std::min(std::max(R,0.0625),0.95);
            Real p = std::log(R)/std::log(0.5);
            Real fa = 1.0/(std::pow(2.0,p)-1.0);
            Real pe = p1 + 0.5*(fa+1.0)*e1;
            return std::max(pe,
                   payoffPoint(mks[c].K,mks[c].isPut,mks[c].S));
        });
        // full Richardson for reference
        report("full Richardson",[&](Size c){
            Real p1=priceAt(mks[c],cf.xg,cf.tg,2);
            Real p2=priceAt(mks[c],cf.xg,cf.tg/2,2);
            return std::max(2*p1-p2,
                   payoffPoint(mks[c].K,mks[c].isPut,mks[c].S));
        });
    }
}
