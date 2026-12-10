// Fine damping sweep for Ran2 Richardson.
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
        std::printf("\n=== %zux%zu: damping sweep (price = P_N + d*(P_N-P_N/2)) ===\n",
                    cf.xg,cf.tg);
        // precompute
        std::vector<Real> pN(mks.size()), pH(mks.size()), spot(mks.size());
        for (Size c=0;c<mks.size();++c){ if(c==3)continue;
            pN[c]=priceAt(mks[c],cf.xg,cf.tg,2);
            pH[c]=priceAt(mks[c],cf.xg,cf.tg/2,2);
            spot[c]=payoffPoint(mks[c].K,mks[c].isPut,mks[c].S);
        }
        std::printf("  d     ");
        for(Size c=0;c<mks.size();++c)if(c!=3)std::printf("   c%zu   ",c);
        std::printf("  max|err|\n");
        Real bestD=0, bestE=1e9;
        for (int di=0; di<=20; ++di){
            Real d=0.60+di*0.025; // 0.60 .. 1.10
            std::printf("%5.3f  ",d); Real mx=0;
            for(Size c=0;c<mks.size();++c){if(c==3)continue;
                Real e=std::max(pN[c]+d*(pN[c]-pH[c]),spot[c])-ref[c];
                mx=std::max(mx,std::fabs(e));
                std::printf(" %+.4f",e);}
            std::printf("  %.4f\n",mx);
            if (mx<bestE){bestE=mx;bestD=d;}
        }
        std::printf("best d=%.3f maxErr=%.4f\n",bestD,bestE);
    }
}
