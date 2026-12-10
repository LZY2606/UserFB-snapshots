#include <cstdio>
int main(){
    double T=1.0;
    double snap=0.99*std::min(1.0/365.0,T/365.0);
    for(int steps:{20,50}){
        double dt=T/steps;
        std::printf("steps=%d dt=%.8f snap=%.8f snap/dt=%.4f lastT1=0\n",steps,dt,snap,snap/dt);
    }
}
