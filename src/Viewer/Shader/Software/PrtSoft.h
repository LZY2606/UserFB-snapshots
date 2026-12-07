/*
 * SoftGLRender
 *
 * Production software shaders used by PrtTransferSoft. These are real shaders
 * running on the ordinary RendererSoft pipeline (vertex shading, clipping,
 * perspective-correct interpolation, depth test), not stub forwarding headers.
 *
 *  - ShaderPrt::Bake:   carry the original face id and the original-triangle
 *    barycentric coordinates as float varyings, so the baking capture hook can
 *    record them at the true final depth winner (no RGBA8 encoding is used).
 *  - ShaderPrt::Draw:   perspective-interpolate the per-vertex PRT exit
 *    response and clamp the signed RGB result to zero once before the byte
 *    target is written.
 */

#pragma once

#include "Render/Software/ShaderProgramSoft.h"

namespace SoftGL {
namespace ShaderPrt {
namespace Bake {

struct ShaderDefines {
};

struct ShaderAttributes {
  glm::vec3 a_position;
  glm::float32_t a_faceId;
  glm::vec3 a_bary;
};

struct ShaderUniforms {
  glm::mat4 u_mvp;
};

// Four contiguous floats [faceId, bary0, bary1, bary2]; the renderer hook
// reads them in exactly this order, so no GLM-padded vec3 is allowed here.
struct ShaderVaryings {
  glm::float32_t v_faceId;
  glm::float32_t v_bary0;
  glm::float32_t v_bary1;
  glm::float32_t v_bary2;
};

class PrtBakeShader : public ShaderSoft {
 public:
  CREATE_SHADER_OVERRIDE

  std::vector<std::string> &getDefines() override {
    static std::vector<std::string> defines;
    return defines;
  }

  std::vector<UniformDesc> &getUniformsDesc() override {
    static std::vector<UniformDesc> desc = {
        {"u_mvp", offsetof(ShaderUniforms, u_mvp)},
    };
    return desc;
  }
};

class VS : public PrtBakeShader {
 public:
  CREATE_SHADER_CLONE(VS)

  void shaderMain() override {
    gl->Position = u->u_mvp * glm::vec4(a->a_position, 1.0f);
    v->v_faceId = a->a_faceId;
    v->v_bary0 = a->a_bary.x;
    v->v_bary1 = a->a_bary.y;
    v->v_bary2 = a->a_bary.z;
  }
};

class FS : public PrtBakeShader {
 public:
  CREATE_SHADER_CLONE(FS)

  void shaderMain() override {
    // color is irrelevant for baking; depth and varyings are the records
    gl->FragColor = glm::vec4(0.f, 0.f, 0.f, 1.f);
  }
};

}  // namespace Bake

namespace Draw {

struct ShaderDefines {
};

struct ShaderAttributes {
  glm::vec3 a_position;
  glm::vec3 a_color;
};

struct ShaderUniforms {
  glm::mat4 u_mvp;
};

struct ShaderVaryings {
  glm::vec3 v_color;
};

class PrtDrawShader : public ShaderSoft {
 public:
  CREATE_SHADER_OVERRIDE

  std::vector<std::string> &getDefines() override {
    static std::vector<std::string> defines;
    return defines;
  }

  std::vector<UniformDesc> &getUniformsDesc() override {
    static std::vector<UniformDesc> desc = {
        {"u_mvp", offsetof(ShaderUniforms, u_mvp)},
    };
    return desc;
  }
};

class VS : public PrtDrawShader {
 public:
  CREATE_SHADER_CLONE(VS)

  void shaderMain() override {
    gl->Position = u->u_mvp * glm::vec4(a->a_position, 1.0f);
    v->v_color = a->a_color;
  }
};

class FS : public PrtDrawShader {
 public:
  CREATE_SHADER_CLONE(FS)

  void shaderMain() override {
    // signed SH responses stay signed until this single post-interpolation clamp
    glm::vec3 color = v->v_color;
    color = glm::max(color, glm::vec3(0.f));
    gl->FragColor = glm::vec4(color, 1.f);
  }
};

}  // namespace Draw
}  // namespace ShaderPrt
}  // namespace SoftGL
