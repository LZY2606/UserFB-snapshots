/*
 * SoftGLRender
 *
 * Software shaders used by the PRT bake capture pass and by
 * PrtTransferSoft::draw. They are production shaders (real vertex/fragment
 * simulations), not forwarding stubs.
 *
 */

#pragma once

#include "Render/Software/ShaderProgramSoft.h"

namespace SoftGL {

namespace PrtGeometryShader {

struct ShaderDefines {};
struct ShaderAttributes {
  float face;
  glm::vec3 position;
  glm::vec3 normal;
};
struct ShaderUniforms {
  glm::mat4 u_mvp;
};
struct ShaderVaryings {};

class ShaderPrtGeometry : public ShaderSoft {
 public:
  CREATE_SHADER_OVERRIDE

  std::vector<std::string> &getDefines() override {
    static std::vector<std::string> defines;
    return defines;
  }

  std::vector<UniformDesc> &getUniformsDesc() override {
    static std::vector<UniformDesc> desc = {
        {"UniformsPrt", offsetof(ShaderUniforms, u_mvp)},
    };
    return desc;
  }
};

class CaptureVS : public ShaderPrtGeometry {
 public:
  CREATE_SHADER_CLONE(CaptureVS)

  void shaderMain() override {
    gl->Position = u->u_mvp * glm::vec4(a->position, 1.0f);
  }
};

class CaptureFS : public ShaderPrtGeometry {
 public:
  CREATE_SHADER_CLONE(CaptureFS)

  void shaderMain() override {
    // Identity fragment; the capture hook reads the rasterizer's face and
    // barycentric tags, never the encoded color.
    gl->FragColor = glm::vec4(1.0f);
  }
};

}  // namespace PrtGeometryShader

namespace PrtDrawShader {

struct ShaderDefines {};
struct ShaderAttributes {
  glm::vec3 position;
  glm::vec3 normal;
  glm::vec3 radiance;
};
struct ShaderUniforms {
  glm::mat4 u_mvp;
};
struct ShaderVaryings {
  glm::vec3 radiance;
};

class ShaderPrtDraw : public ShaderSoft {
 public:
  CREATE_SHADER_OVERRIDE

  std::vector<std::string> &getDefines() override {
    static std::vector<std::string> defines;
    return defines;
  }

  std::vector<UniformDesc> &getUniformsDesc() override {
    static std::vector<UniformDesc> desc = {
        {"UniformsPrt", offsetof(ShaderUniforms, u_mvp)},
    };
    return desc;
  }
};

class DrawVS : public ShaderPrtDraw {
 public:
  CREATE_SHADER_CLONE(DrawVS)

  void shaderMain() override {
    gl->Position = u->u_mvp * glm::vec4(a->position, 1.0f);
    v->radiance = a->radiance;
  }
};

class DrawFS : public ShaderPrtDraw {
 public:
  CREATE_SHADER_CLONE(DrawFS)

  void shaderMain() override {
    // Perspective interpolation happens in the rasterizer; here the result is
    // clamped once and quantized to the byte target by the renderer.
    glm::vec3 rgb = glm::max(v->radiance, glm::vec3(0.0f));
    gl->FragColor = glm::vec4(rgb, 1.0f);
  }
};

}  // namespace PrtDrawShader

using PrtCaptureVS = PrtGeometryShader::CaptureVS;
using PrtCaptureFS = PrtGeometryShader::CaptureFS;
using PrtDrawVS = PrtDrawShader::DrawVS;
using PrtDrawFS = PrtDrawShader::DrawFS;

}
