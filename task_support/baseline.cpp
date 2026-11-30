#include "src/scene.h"
#include <cmath>
#include <cstdio>
int main(){Scene s;Sphere lamp(Vec(0,0,0),1,Material(EMIT,Vec(),Vec(1,2,3)));s.add(&lamp);unsigned short xi[3]={1,2,3};
 Vec c=s.trace_ray(Ray(Vec(0,0,3),Vec(0,0,-1)),0,xi);
 if(!std::isfinite(c.x)||!std::isfinite(c.y)||!std::isfinite(c.z)||std::abs(c.x-1)>1e-12||std::abs(c.y-2)>1e-12||std::abs(c.z-3)>1e-12)return 2;
 ObjectIntersection h=s.intersect(Ray(Vec(0,0,3),Vec(0,0,-1)));
 if(!h.hit||!std::isfinite(h.u)||std::abs(h.u-2)>1e-12||h.m.get_type()!=EMIT)return 3;
 if(xi[0]!=1||xi[1]!=2||xi[2]!=3)return 4;
 std::printf("BASELINE trace=(%.12g,%.12g,%.12g) hit_t=%.12g rng=1,2,3\n",c.x,c.y,c.z,h.u);return 0;}
