#define CANVAS_ITY_IMPLEMENTATION
#include "src/canvas_ity.hpp"
#include "src/alpha_tape.hpp"
#include <cmath>
#include <cstdio>
#include <sstream>
#define NEED(x) do{if(!(x)){std::fprintf(stderr,"API_PROBE_FAIL line=%d\n",__LINE__);return 71;}}while(0)
static bool same(const std::vector<double>&a,const std::vector<double>&b){if(a.size()!=b.size())return false;for(size_t i=0;i<a.size();++i)if(!std::isfinite(a[i])||!std::isfinite(b[i])||std::fabs(a[i]-b[i])>1e-6)return false;return true;}
int main(){using namespace canvas_ity;AlphaTape t;
 {canvas c(1,1);NEED(c.begin_alpha_capture({.25,.5}));
 NEED(c.set_alpha_parameter(0));c.set_color(fill_style,1,0,0,1);c.fill_rectangle(0,0,1,1);
 NEED(c.set_alpha_parameter(1));c.set_color(fill_style,0,0,1,1);c.fill_rectangle(0,0,1,1);NEED(c.end_alpha_capture(t));}
 NEED(t.width()==1&&t.height()==1&&same(t.parameters(),{.25,.5}));auto s=t.stats();NEED(s.writes==2&&s.shadow_writes==0&&s.barrier_writes==0);
 auto a=t.evaluate(t.parameters(),{1,0,2,3});
 NEED(same(a.image,{.125,0,.5,.625}));
 NEED(same(a.gradient,{2,4}));
 auto b=t.evaluate({.5,.25},{1,0,2,3});NEED(same(b.image,{.375,0,.25,.625})&&same(b.gradient,{3,3}));
 auto z=t.evaluate(t.parameters(),{0,0,0,0});NEED(same(z.gradient,{0,0}));
 auto again=t.evaluate(t.parameters(),{1,0,2,3});NEED(same(again.image,a.image)&&same(again.gradient,a.gradient));
 std::stringstream f(std::ios::in|std::ios::out|std::ios::binary);t.save(f);f.seekg(0);AlphaTape loaded=AlphaTape::load(f);auto r=loaded.evaluate(loaded.parameters(),{1,0,2,3});
 NEED(same(r.image,a.image)&&same(r.gradient,a.gradient));auto after=t.stats();NEED(after.writes==2&&after.shadow_writes==0&&after.barrier_writes==0);
 std::puts("API_PROBE_OK image=0.125,0,0.5,0.625 gradient=2,4 revalue=3,3 stable=1");return 0;}
