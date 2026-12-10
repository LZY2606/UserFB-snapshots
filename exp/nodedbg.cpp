#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>
using namespace std;
int main(){
    double T=1.0; int steps=50;
    double snap=0.99*std::min(1.0/365.0,T/365.0);
    vector<double> nodes;
    for(int k=0;k<=steps;++k)nodes.push_back(T*k/steps);
    nodes.push_back(snap);
    sort(nodes.begin(),nodes.end());
    vector<double> uniq;
    for(double x:nodes) if(uniq.empty()||fabs(x-uniq.back())>1e-14)uniq.push_back(x);
    printf("snap=%.10f\n",snap);
    printf("first 5 nodes:");for(int i=0;i<5&&i<(int)uniq.size();++i)printf(" %.10f",uniq[i]);
    printf("\nlast 3 nodes:");for(int i=max(0,(int)uniq.size()-3);i<(int)uniq.size();++i)printf(" %.10f",uniq[i]);
    printf("\ncontains exact snap? ");
    bool found=false;for(double x:uniq)if(x==snap)found=true;
    printf("%d\n",found);
}
