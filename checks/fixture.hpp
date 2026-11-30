#pragma once
#include <cassert>
#include <cstdint>
#include <iostream>
#include "Render/Software/RendererSoft.h"
#include "Render/Software/TextureSoft.h"
#include "Render/Software/ShaderProgramSoft.h"
namespace fixture {
using namespace SoftGL;
struct ShaderDefines {};
struct ShaderAttributes {glm::vec4 p, c;};
struct ShaderUniforms {float unused;};
struct ShaderVaryings {glm::vec4 c;};
class Shader : public ShaderSoft {
public:
 CREATE_SHADER_OVERRIDE
 std::vector<std::string>& getDefines() override {static std::vector<std::string> x;return x;}
 std::vector<UniformDesc>& getUniformsDesc() override {static std::vector<UniformDesc> x;return x;}
};
class VS : public Shader {public: CREATE_SHADER_CLONE(VS)
 void shaderMain() override {gl->Position=a->p;v->c=a->c;}
};
class FS : public Shader {public: CREATE_SHADER_CLONE(FS)
 void shaderMain() override {gl->FragColor=v->c;}
};
struct Target {
 RendererSoft r;
 std::shared_ptr<Texture> color,depth;
 std::shared_ptr<FrameBuffer> fbo;
 std::shared_ptr<PipelineStates> state;
 std::shared_ptr<ShaderProgram> program;
 Target(int w=17,int h=13,bool ms=false) {
  TextureDesc desc;desc.width=w;desc.height=h;desc.multiSample=ms;
  desc.format=TextureFormat_RGBA8;desc.usage=TextureUsage_AttachmentColor;
  color=r.createTexture(desc);color->initImageData();
  desc.format=TextureFormat_FLOAT32;desc.usage=TextureUsage_AttachmentDepth;
  depth=r.createTexture(desc);depth->initImageData();
  fbo=r.createFrameBuffer(true);fbo->setColorAttachment(color,0);fbo->setDepthAttachment(depth);
  auto sp=std::make_shared<ShaderProgramSoft>();sp->SetShaders(std::make_shared<VS>(),std::make_shared<FS>());program=sp;
  r.setShaderProgram(program);RenderStates states;states.depthTest=true;
  state=r.createPipelineStates(states);r.setPipelineStates(state);
  ClearStates clear;clear.colorFlag=clear.depthFlag=true;clear.clearColor={0,0,1,1};
  r.beginRenderPass(fbo,clear);r.setViewPort(0,0,w,h);
 }
 void triangle(float z,glm::vec4 color={1,0,0,1}) {
  ShaderAttributes verts[]={{{-.8f,-.8f,z,1},color},{{.8f,-.8f,z,1},color},{{0,.8f,z,1},color}};
  int32_t ids[]={0,1,2};VertexArray va;va.vertexesDesc={{8,sizeof(ShaderAttributes),0}};
  va.vertexesBuffer=reinterpret_cast<uint8_t*>(verts);va.vertexesBufferLength=sizeof(verts);
  va.indexBuffer=ids;va.indexBufferLength=sizeof(ids);
  auto vao=r.createVertexArrayObject(va);r.setVertexArrayObject(vao);r.draw();
 }
 RGBA pixel(int x,int y) {return *static_cast<FrameBufferSoft*>(fbo.get())->getColorBuffer()->buffer->get(x,y);}
 float z(int x,int y) {return *static_cast<FrameBufferSoft*>(fbo.get())->getDepthBuffer()->buffer->get(x,y);}
};
}
