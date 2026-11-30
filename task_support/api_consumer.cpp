// API/normal-path consumer only, not a medium implementation.
#include "src/markov_medium.h"
#include "src/markov_transport.h"
#include "src/scene.h"
#include <cmath>
#include <cstdio>
#include <memory>
static bool near(double x,double y){return std::isfinite(x)&&std::isfinite(y)&&std::abs(x-y)<1e-10;}
static bool mass(PhaseMass x,PhaseMass expected){return near(x[0],expected[0])&&near(x[1],expected[1]);}
static bool zero(const MarkovStats&s){return s.collisions[0]==0&&s.collisions[1]==0&&s.surfaceEvents==0&&s.shadowQueries==0&&s.posteriorUpdates==0;}
int main(){
 auto medium=std::make_shared<MarkovMedium>(MediumPhase{0,Vec(1,1,1),0},MediumPhase{0,Vec(1,1,1),0},.3,.7);
 PhaseMass pi=medium->stationary();if(!mass(pi,PhaseMass{{.7,.3}})){std::puts("API_REJECT stationary");return 91;}
 auto p=medium->propagate(0,PhaseMass{{.2,.8}});if(!mass(p,PhaseMass{{.2,.8}})){std::puts("API_REJECT propagate");return 92;}
 p=medium->propagate(2,pi);if(!mass(p,pi)){std::puts("API_REJECT propagate");return 92;}
 auto f=medium->sampleFlight(3,pi,.4,.6);
 if(f.collision||!near(f.distance,3)||f.phase!=2||!mass(f.posterior,pi)){std::puts("API_REJECT flight");return 93;}
 Scene s;s.reset_markov_stats();if(!zero(s.markov_stats())){std::puts("API_REJECT stats");return 94;}
 s.set_markov_medium(MarkovBox{Vec(-1,-1,-1),Vec(1,1,1)},medium,std::vector<MarkovPointLight>{},16);
 Sphere lamp(Vec(0,0,0),1,Material(EMIT,Vec(),Vec(1,2,3)));s.add(&lamp);unsigned short xi[3]={1,2,3};
 auto c=s.trace_ray(Ray(Vec(0,0,3),Vec(0,0,-1)),0,xi);
 if(!near(c.x,1)||!near(c.y,2)||!near(c.z,3)||xi[0]!=1||xi[1]!=2||xi[2]!=3){std::puts("API_REJECT vacuum transport");return 95;}
 s.clear_markov_medium();s.reset_markov_stats();if(!zero(s.markov_stats())||!zero(s.markov_stats())){std::puts("API_REJECT stats");return 94;}
 std::puts("API_CONSUMER_COMPLETE");return 0;
}
