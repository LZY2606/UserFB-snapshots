#include "texture_topology.hpp"
#include "wfc.hpp"
#include "overlapping_wfc.hpp"
#include <cstdio>
static Propagator::PropagatorState all(unsigned n){Propagator::PropagatorState p(n);for(auto&a:p)for(auto&v:a)for(unsigned k=0;k<n;++k)v.push_back(k);return p;}
static bool stats(const TopologyStats&s){return s.topologyPasses>=1&&s.projectedPixels>=9;}
int main(){WFC w(true,5,{1,1},all(2),3,3);for(unsigned y=0;y<3;++y)for(unsigned x=0;x<3;++x)w.remove_wave_pattern(y,x,y==0?0:1);TopologyProjection p{3,3,1,true,{0,1},{0}};TopologyOptions o;auto r=w.run_topology(p,o,7);
 if(r.status!=TopologyStatus::success||!r.patterns||r.patterns->width!=3||r.patterns->height!=3||r.mask.size()!=9||!stats(r.stats))return 40;
 for(unsigned i=0;i<9;++i)if(r.mask[i]!=(i<3)||r.patterns->data[i]!=(i<3))return 41;
 auto r2=w.run_topology(p,o,7);if(r2.status!=r.status||!r2.patterns||r2.mask!=r.mask||r2.patterns->data!=r.patterns->data||r2.stats.decisions!=r.stats.decisions||r2.stats.backtracks!=r.stats.backtracks||r2.stats.topologyPasses!=r.stats.topologyPasses||r2.stats.projectedPixels!=r.stats.projectedPixels||r2.stats.forcedArticulations!=r.stats.forcedArticulations||r2.stats.windingBans!=r.stats.windingBans||r2.stats.peakTrailEntries!=r.stats.peakTrailEntries)return 42;
 WFC full(true,5,{1},all(1),3,3);TopologyProjection f{3,3,1,true,{1},{0}};auto bad=full.run_topology(f,o,7);if(bad.status!=TopologyStatus::impossible||bad.patterns||!bad.mask.empty())return 43;
 Array2D<uint8_t> image(3,3,0);for(unsigned x=0;x<3;++x)image.get(0,x)=1;OverlappingWFCOptions opt{true,true,3,3,1,false,2};OverlappingWFC<uint8_t> model(image,opt,17);auto t=model.run_topology(uint8_t(1),{{0,0}},o,7);if(t.status!=TopologyStatus::success||!t.image||t.image->width!=3||t.image->height!=3||t.mask.size()!=9||!stats(t.stats))return 44;for(unsigned i=0;i<9;++i)if(t.image->data[i]!=(i<3)||t.mask[i]!=(i<3))return 45;
 std::puts("FIXED_TOPOLOGY_API_OK");return 0;}
