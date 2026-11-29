#include "rasterizer/glint.h"
#include "rasterizer/glint_material.h"
#include "rasterizer/renderer.h"
#include <cmath>
#include <cstdio>
struct V {Vec4 position;};
struct I {Vec4 position;Vec2 uv;VARYING(position,uv);};
struct U {};
static bool close(double x,double y){return std::isfinite(x)&&std::abs(x-y)<=1e-10;}
int main(){
 std::vector<glint::Facet> a={{{0,0},{0,0},1}};
 glint::Distribution d(a);a[0].slope={99,99};
 const double pi=std::acos(-1.0);
 auto q=d.query({0,0},{1,0,1},{0,0},1,1e-12);
 if(!std::isfinite(q.density)||!std::isfinite(q.error)){std::puts("API_REJECT density_error_nonfinite");return 11;}
 if(!close(q.density,1/(2*pi))||q.error<0||q.error>1e-12||q.node_visits<1||q.facet_tests>1)return 12;
 glint::Distribution empty(std::vector<glint::Facet>{});auto z=empty.query({0,0},{1,0,1},{0,0},1,1e-12);
 if(!close(z.density,0)||!close(z.error,0)||z.node_visits!=0||z.facet_tests!=0)return 13;
 glint::Sample s{{0,0},{0,0},{0,0},{0,0,1},{0,0,1},{.04,.04,.04},{1,1,1},1,1,1e-12};
 auto c=glint::shade(d,s);
 for(double v:c){if(!std::isfinite(v)){std::puts("API_REJECT shade_nonfinite");return 14;}if(!close(v,.04/(8*pi)))return 15;}
 Renderer r(8,8);r.options().culling=false;Program<V,I,U> p;unsigned dc=0,old=0;bool ok=true;
 p.onVertex([](const U&,const V& v,I& o){o.position=v.position;o.uv={0,0};});
 p.onFragment([&](const U&,const I&,Vec4& o){++old;o={0,0,0,1};});
 p.onFragmentDifferential([&](const U&,const I&,const I& dx,const I& dy,Vec4& o){
  ++dc;for(double x:{double(dx.uv.x),double(dx.uv.y),double(dy.uv.x),double(dy.uv.y)})if(!close(x,0))ok=false;o={1,0,0,1};});
 Buffer<V> b;b.vertices={{{-.8f,-.8f,0,1}},{{.8f,-.8f,0,1}},{{0,.8f,0,1}}};r.draw(p,b);
 if(!ok){std::puts("API_REJECT derivative_nonfinite_or_nonzero");return 16;}
 if(dc==0||old!=0||r.framebuffer().color()(4,4).x!=255)return 17;
 std::puts("API_CONSUMER_COMPLETE density error counts shade differential_draw");
}
