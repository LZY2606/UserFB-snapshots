#include "src/TriangleDrawer.h"
#include "src/ClipSpace.h"
#include <limits>
#include <cstdio>
using namespace al::graphics;
int main(){
  for(int a=0;a<4;++a){
    ImageData image(16,16); image.clear(); ZBuffer depth(16,16);depth.fill(std::numeric_limits<double>::infinity());
    Triangle t(Vertex4f(Vector4f(2,2,0,2)),Vertex4f(Vector4f(12,3,0,2)),Vertex4f(Vector4f(3,12,0,2)));
    std::swap(t.vertices[1],t.vertices[2]);
    t.color=ImageData::makePixel(200,40,10,255);
    TriangleDrawer drawer(&depth); drawer.algo=static_cast<TriangleDrawer::Algo>(a); drawer.lightsStyle=TriangleDrawer::LIGHTS_STYLE_NONE;
    drawer.triangle(image,t);
    unsigned count=0; for(unsigned y=0;y<16;++y)for(unsigned x=0;x<16;++x)if(image.getPixel(x,y)==t.color){++count;if(!std::isfinite(depth.unsafeGet(x,y)) || std::abs(depth.unsafeGet(x,y)-2.0)>1e-5)return 3;}
    if(count<10||count>100)return 2;
    std::printf("BASELINE algo=%d covered=%u depth=2\n",a,count);
  }
  Triangle t(Vertex4f(Vector4f(-2,0,0,1)),Vertex4f(Vector4f(.5f,-.5f,0,1)),Vertex4f(Vector4f(.5f,.5f,0,1)));
  auto clipped=ClipSpace::clipByAllPlanes(std::vector<Triangle>{t});
  if(clipped.size()!=2)return 4;
  std::puts("BASELINE clip_fragments=2; RGBA8 point coverage; no complex field propagation");
}
