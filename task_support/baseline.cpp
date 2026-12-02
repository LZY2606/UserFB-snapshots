#include <cstdint>
#include <limits>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include "renderer.h"
struct Vertex { Vec4 p; };
struct Varying { Vec4 position; VARYING(position); };
struct Uniforms { Vec4 color; };
static void check(bool v) { if(!v) throw std::runtime_error("baseline assertion"); }
int main(){
 Renderer r(8,8); r.options().culling=false;
 Program<Vertex,Varying,Uniforms> p;
 p.onVertex([](const auto&,const auto& a,auto& b){b.position=a.p;});
 p.onFragment([](const auto& u,const auto&,auto& o){o=u.color;});
 Buffer<Vertex> b; b.vertices={{{-.9f,-.9f,0,1}},{{.9f,-.9f,0,1}},{{-.9f,.9f,0,1}}};
 p.uniforms().color={1,0,0,1};r.draw(p,b);
 auto c=r.framebuffer().color()(2,2); check(c.x==255&&c.y==0&&c.z==0);
 check(std::abs(r.framebuffer().depth()(2,2)-.5f)<1e-6);
 BufferIndexed<Vertex,int> ib;ib.vertices=b.vertices;ib.indices={0,1,2};
 for(auto& v:ib.vertices)v.p.z=.5f;
 p.uniforms().color={0,1,0,1};r.draw(p,ib);
 check(r.framebuffer().color()(2,2).x==255);
 for(auto& v:ib.vertices)v.p.z=-.5f;
 r.draw(p,ib);check(r.framebuffer().color()(2,2).y==255);
 check(std::abs(r.framebuffer().depth()(2,2)-.25f)<1e-6);
 r.framebuffer().clear();check(r.framebuffer().color()(2,2).y==0);
 std::cout<<"BASELINE_OK indexed=1 nonindexed=1 near_depth=0.25\n";
}
