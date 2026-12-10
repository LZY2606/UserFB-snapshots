// More extrapolation variants + spatial error decomposition
#include "harness.cpp"
#include <cstdio>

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
        std::printf("\n=== %zux%zu ===\n", cf.xg, cf.tg);
        std::printf("%-32s","method");
        for(Size c=0;c<mks.size();++c) if(c!=3) std::printf("   c%zu   ",c);
        std::printf("  max|err|\n");
        auto report=[&](const char* name, auto fn){
            std::printf("%-32s",name); Real mx=0;
            for(Size c=0;c<mks.size();++c){ if(c==3)continue;
                Real e=fn(c)-ref[c]; mx=std::max(mx,std::fabs(e));
                std::printf(" %+.4f",e);
            }
            std::printf("  %.4f\n",mx);
        };
        auto rich=[&](Size ran){
            return [&,ran](Size c){
                Real pN =priceAt(mks[c],cf.xg,cf.tg,0.5,ran,PlainProjection,true);
                Real pH =priceAt(mks[c],cf.xg,cf.tg/2,0.5,ran,PlainProjection,true);
                return std::max(2*pN-pH,
                       payoffPoint(mks[c].K,mks[c].isPut,mks[c].S));
            };
        };
        report("Richardson Ran2", rich(2));
        report("Richardson Ran4", rich(4));
        report("Richardson Ran6", rich(6));
        // damped Richardson on Ran2
        for (Real d : {0.75,0.5}) report(
            (std::string("damped ")+std::to_string(d)+" Ran2").c_str(),
            [&,d](Size c){
                Real pN=priceAt(mks[c],cf.xg,cf.tg,0.5,2,PlainProjection,true);
                Real pH=priceAt(mks[c],cf.xg,cf.tg/2,0.5,2,PlainProjection,true);
                return std::max(pN+d*(pN-pH),
                       payoffPoint(mks[c].K,mks[c].isPut,mks[c].S));
            });
        // extrapolation using N and N*2/3 (14 vs 20, 33 vs 50 style ratios)
        report("Richardson 3:2 Ran2", [&](Size c){
            Size n2 = cf.tg*2/3;
            Real pN=priceAt(mks[c],cf.xg,cf.tg,0.5,2,PlainProjection,true);
            Real pH=priceAt(mks[c],cf.xg,n2,0.5,2,PlainProjection,true);
            Real f=Real(n2)/Real(cf.tg-n2); // M/(N-M)
            return std::max(pN+f*(pN-pH),
                   payoffPoint(mks[c].K,mks[c].isPut,mks[c].S));
        });
    }
    // spatial error: high time resolution (2000 steps) at 120 and 200 space
    std::printf("\n=== spatial error at 2000 time steps (Ran4 BS-LCP) ===\n");
    for (Size xg : {Size(120), Size(200)}) {
        std::printf("x=%zu: ", xg);
        for (Size c=0;c<mks.size();++c){ if(c==3)continue;
            Grid g=makeGrid(mks[c],xg);
            auto u=rollback(mks[c],g,2000,0.5,4,BrennanSchwartz,true);
            Real p=spline(g.x,u,std::log(mks[c].S));
            std::printf("c%zu=%+.5f ",c,p-ref[c]);
        }
        std::printf("\n");
    }
}
