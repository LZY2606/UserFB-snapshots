/*
 * SoftGLRender - Precomputed Radiance Transfer (PRT) software shader
 *
 * Production shader used by SoftGL::PrtTransferSoft::draw.
 * The vertex shader receives world-space positions and the per-vertex
 * outgoing RGB response (the linear combination of the nine PRT SH
 * coefficients with the current environment). The software renderer performs
 * perspective-correct interpolation; the fragment shader only removes
 * negative RGB (signed SH coefficients are preserved everywhere else) and
 * emits the color. Depth test/write, occlusion and the final RGBA8 byte
 * quantization stay on the original RendererSoft production path.
 */

#pragma once

#include <algorithm>
#include "Render/Software/ShaderProgramSoft.h"

namespace SoftGL {
namespace ShaderPrt {

struct ShaderDefines {
};

struct ShaderAttributes {
  glm::vec3 a_position;  // world-space position
  glm::vec3 a_color;     // per-vertex outgoing linear RGB
};

struct ShaderUniforms {
  glm::mat4 u_worldToClip;
};

struct ShaderVaryings {
  glm::vec3 v_color;      // perspective-interpolated outgoing RGB
};

class PrtShaderBase : public ShaderSoft {
 public:
  CREATE_SHADER_OVERRIDE

  std::vector<std::string> &getDefines() override {
    static std::vector<std::string> defines;
    return defines;
  }

  std::vector<UniformDesc> &getUniformsDesc() override {
    static std::vector<UniformDesc> desc = {
        {"u_worldToClip", offsetof(ShaderUniforms, u_worldToClip)},
    };
    return desc;
  }
};

class PrtDrawVS : public PrtShaderBase {
 public:
  CREATE_SHADER_CLONE(PrtDrawVS)

  void shaderMain() override {
    gl->Position = u->u_worldToClip * glm::vec4(a->a_position, 1.0f);
    gl->PointSize = 1.0f;
    v->v_color = a->a_color;
  }
};

class PrtDrawFS : public PrtShaderBase {
 public:
  CREATE_SHADER_CLONE(PrtDrawFS)

  void shaderMain() override {
    // One-time negative clamp after perspective interpolation. The renderer
    // still performs the canonical [0,1] clamp and RGBA8 quantization.
    glm::vec3 rgb = glm::max(v->v_color, glm::vec3(0.0f));
    gl->FragColor = glm::vec4(rgb, 1.0f);
  }
};

}  // namespace ShaderPrt
}  // namespace SoftGL
