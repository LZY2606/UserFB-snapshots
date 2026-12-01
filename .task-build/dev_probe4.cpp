#include "Render/Software/PrtTransferSoft.h"
#include <cmath>
#include <cstdio>
#include <fstream>
#include "Render/Software/FramebufferSoft.h"
#include "Render/Software/TextureSoft.h"

using namespace SoftGL;

int main() {
  RendererSoft r;
  int w = 64, h = 48;
  TextureDesc cd; cd.width=w; cd.height=h; cd.format=TextureFormat_RGBA8; cd.usage=TextureUsage_AttachmentColor;
  auto c=r.createTexture(cd); c->initImageData();
  TextureDesc dd=cd; dd.format=TextureFormat_FLOAT32; dd.usage=TextureUsage_AttachmentDepth;
  auto d=r.createTexture(dd); d->initImageData();
  auto fbo=r.createFrameBuffer(true); fbo->setColorAttachment(c,0); fbo->setDepthAttachment(d);
  ClearStates cl; cl.colorFlag=cl.depthFlag=true; cl.clearColor={0,0,0,1};
  r.beginRenderPass(fbo,cl); r.setViewPort(0,0,w,h);

  PrtMeshSoft m;
  m.vertices={{{-.5,-.5,.5},{0,0,1},{.5,.5,.5}},{{.5,-.5,.5},{0,0,1},{.5,.5,.5}},{{0,.5,.5},{0,0,1},{.5,.5,.5}}};
  m.faces={{{0,1,2}}};
  PrtBakeSettings s; s.resolution=4; s.farDistance=10;
  auto p=PrtTransferSoft::bake(r,m,s);
  std::array<glm::dvec3,9> env{}; env[0]=glm::dvec3(3.544907701811032);
  p->draw(r,glm::mat4(1),env);
  auto buf=static_cast<FrameBufferSoft*>(fbo.get())->getColorBuffer();
  int lit=0;
  for(int y=0;y<h;y++) for(int x=0;x<w;x++){auto*px=buf->buffer->get(x,y); if(px->r>0)lit++;}
  printf("lit=%d\n",lit);
}
