#include "wfc.hpp"
#include "overlapping_wfc.hpp"
#include <cstdio>
static Propagator::PropagatorState alternating(){Propagator::PropagatorState p(2);for(unsigned k=0;k<2;++k)for(auto&v:p[k])v.push_back(1-k);return p;}
int main(){WFC even(true,42,{1,1},alternating(),4,6);auto a=even.run();if(!a||a->data.size()!=24)return 10;for(unsigned y=0;y<4;++y)for(unsigned x=0;x<6;++x){if(a->get(y,x)==a->get(y,(x+1)%6)||a->get(y,x)==a->get((y+1)%4,x))return 11;}
 WFC odd(true,42,{1,1},alternating(),3,3);if(odd.run())return 12;
 Array2D<uint8_t> image(3,3,0);for(unsigned x=0;x<3;++x)image.get(0,x)=1;
 OverlappingWFCOptions o{true,true,3,3,1,false,2};OverlappingWFC<uint8_t> model(image,o,17);auto b=model.run();if(!b||b->data.size()!=9)return 13;for(unsigned y=0;y<3;++y)for(unsigned x=0;x<3;++x){if(b->get(y,x)>1||b->get(y,x)!=b->get(y,(x+1)%3)||(b->get(y,x)&&b->get((y+1)%3,x)))return 14;}
 std::puts("PRODUCTION_WFC_OK even=24 odd=contradiction overlapping=9");return 0;}
