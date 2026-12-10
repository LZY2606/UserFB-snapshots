#include <ql/math/distributions/normaldistribution.hpp>
#include <cmath>
#include <cstdio>
using namespace QuantLib;
int main(){
    CumulativeNormalDistribution N;
    double S=100,K=100,r=0.04,q=0.0,sig=0.3,tau=0.95;
    double d1=(std::log(S/K)+(r-q+0.5*sig*sig)*tau)/(sig*std::sqrt(tau));
    double d2=d1-sig*std::sqrt(tau);
    double put=K*std::exp(-r*tau)*N(-d2)-S*std::exp(-q*tau)*N(-d1);
    std::printf("euro put at t=0.05 (tau=.95): %.6f  (at t=0 should be ~9.83)\n",put);
}
