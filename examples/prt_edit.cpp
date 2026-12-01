/*
 * SoftGLRender
 *
 * PRT example: builds a concave-corner scene in code, bakes the editable
 * nine-coefficient transfer, renders it with an environment change, then
 * applies a local albedo edit and renders again. Images and real work counts
 * are written to the directory passed on the command line.
 *
 */

#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "Render/Software/PrtTransferSoft.h"
#include <glm/gtc/matrix_transform.hpp>
#include "Render/Software/ShaderProgramSoft.h"
#include "Render/Software/TextureSoft.h"

using namespace SoftGL;

namespace {

struct WindowShader {
  struct ShaderDefines {};
  struct ShaderAttributes {
    glm::vec4 p;
    glm::vec4 c;
  };
  struct ShaderUniforms {
    float unused;
  };
  struct ShaderVaryings {
    glm::vec4 c;
  };
  class Base : public ShaderSoft {
   public:
    CREATE_SHADER_OVERRIDE
    std::vector<std::string> &getDefines() override {
      static std::vector<std::string> x;
      return x;
    }
    std::vector<UniformDesc> &getUniformsDesc() override {
      static std::vector<UniformDesc> x;
      return x;
    }
  };
  class VS : public Base {
   public:
    CREATE_SHADER_CLONE(VS)
    void shaderMain() override {
      gl->Position = a->p;
      v->c = a->c;
    }
  };
  class FS : public Base {
   public:
    CREATE_SHADER_CLONE(FS)
    void shaderMain() override { gl->FragColor = v->c; }
  };
};

// Environment in world-space radiance SH: a warm key from above and a cool
// sky dome. The response coefficients are linearly combined by evaluate().
std::array<glm::dvec3, 9> makeEnvironment(bool warm) {
  std::array<glm::dvec3, 9> env{};
  env[0] = glm::dvec3(0.40, 0.42, 0.48);
  env[2] = glm::dvec3(0.18, 0.16, 0.12);
  env[6] = glm::dvec3(0.05, 0.04, 0.03);
  if (warm) {
    env[0] = glm::dvec3(0.55, 0.38, 0.22);
    env[3] = glm::dvec3(0.12, 0.06, 0.02);
  }
  return env;
}

// A concave corner: two perpendicular walls and a floor sharing corner
// vertices. Winding gives each panel an outward-facing normal.
PrtMeshSoft makeConcaveCorner() {
  PrtMeshSoft mesh;
  // 0..3 floor, 4..7 back wall (y up), 8..11 right wall (x).
  const glm::dvec3 pFloor[4] = {{-1, 0, -1}, {1, 0, -1}, {1, 0, 1}, {-1, 0, 1}};
  const glm::dvec3 pBack[4] = {{-1, 0, -1}, {1, 0, -1}, {1, 1, -1}, {-1, 1, -1}};
  const glm::dvec3 pRight[4] = {{1, 0, -1}, {1, 0, 1}, {1, 1, 1}, {1, 1, -1}};
  auto add = [&](const glm::dvec3 &p, const glm::dvec3 &n, const glm::dvec3 &albedo) {
    PrtVertexSoft v;
    v.position = p;
    v.normal = n;
    v.albedo = albedo;
    mesh.vertices.push_back(v);
  };
  for (auto &p : pFloor) add(p, {0, 1, 0}, {0.55, 0.50, 0.42});
  for (auto &p : pBack) add(p, {0, 0, 1}, {0.62, 0.58, 0.50});
  for (auto &p : pRight) add(p, {-1, 0, 0}, {0.50, 0.46, 0.40});

  // Floor: two triangles, counter-clockwise seen from +y.
  mesh.faces.push_back({0, 2, 1});
  mesh.faces.push_back({0, 3, 2});
  // Back wall (z = -1), outward normal +z.
  mesh.faces.push_back({4, 5, 6});
  mesh.faces.push_back({4, 6, 7});
  // Right wall (x = 1), outward normal -x.
  mesh.faces.push_back({8, 10, 9});
  mesh.faces.push_back({8, 11, 10});
  return mesh;
}

class Offscreen {
 public:
  explicit Offscreen(RendererSoft &renderer, int w, int h) : w_(w), h_(h) {
    TextureDesc desc;
    desc.width = w;
    desc.height = h;
    desc.format = TextureFormat_RGBA8;
    desc.usage = TextureUsage_AttachmentColor;
    color_ = renderer.createTexture(desc);
    color_->initImageData();
    desc.format = TextureFormat_FLOAT32;
    desc.usage = TextureUsage_AttachmentDepth;
    depth_ = renderer.createTexture(desc);
    depth_->initImageData();
    fbo_ = renderer.createFrameBuffer(true);
    fbo_->setColorAttachment(color_, 0);
    fbo_->setDepthAttachment(depth_);
  }

  void begin(RendererSoft &renderer) {
    ClearStates clear;
    clear.colorFlag = true;
    clear.depthFlag = true;
    clear.clearColor = {0.02f, 0.02f, 0.03f, 1.f};
    clear.clearDepth = 1.f;
    renderer.beginRenderPass(fbo_, clear);
    renderer.setViewPort(0, 0, w_, h_);
  }

  bool savePpm(const std::string &path) {
    auto buffer = static_cast<FrameBufferSoft *>(fbo_.get())->getColorBuffer();
    if (!buffer || !buffer->buffer) return false;
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    out << "P6\n" << w_ << " " << h_ << "\n255\n";
    for (int y = 0; y < h_; y++) {
      for (int x = 0; x < w_; x++) {
        RGBA *px = buffer->buffer->get(x, y);
        unsigned char rgb[3] = {px->r, px->g, px->b};
        out.write(reinterpret_cast<char *>(rgb), 3);
      }
    }
    return static_cast<bool>(out);
  }

 private:
  int w_, h_;
  std::shared_ptr<Texture> color_, depth_;
  std::shared_ptr<FrameBuffer> fbo_;
};

// Caller's own pipeline baseline, drawn before/after the PRT resources to
// demonstrate state restoration and that the existing path is unaffected.
void drawBackdrop(RendererSoft &renderer, int w, int h) {
  struct Vert {
    glm::vec4 p;
    glm::vec4 c;
  };
  Vert verts[] = {
      {{-1.f, -1.f, 0.9f, 1.f}, {0.06f, 0.07f, 0.12f, 1.f}},
      {{1.f, -1.f, 0.9f, 1.f}, {0.06f, 0.07f, 0.12f, 1.f}},
      {{0.f, 1.f, 0.9f, 1.f}, {0.10f, 0.11f, 0.16f, 1.f}},
  };
  int32_t ids[] = {0, 1, 2};
  VertexArray va;
  VertexAttributeDesc desc{};
  desc.size = sizeof(Vert);
  desc.stride = sizeof(Vert);
  desc.offset = 0;
  va.vertexesDesc = {desc};
  va.vertexesBuffer = reinterpret_cast<uint8_t *>(verts);
  va.vertexesBufferLength = sizeof(verts);
  va.indexBuffer = ids;
  va.indexBufferLength = sizeof(ids);
  auto vao = renderer.createVertexArrayObject(va);

  auto programSoft = std::make_shared<ShaderProgramSoft>();
  programSoft->SetShaders(std::make_shared<WindowShader::VS>(), std::make_shared<WindowShader::FS>());
  std::shared_ptr<ShaderProgram> program = programSoft;

  // The backdrop never occludes the PRT mesh, which is drawn afterwards.
  RenderStates states;
  states.depthTest = false;
  states.depthMask = false;
  states.depthFunc = DepthFunc_LESS;
  auto pipeline = renderer.createPipelineStates(states);

  renderer.setViewPort(0, 0, w, h);
  renderer.setVertexArrayObject(vao);
  renderer.setShaderProgram(program);
  renderer.setPipelineStates(pipeline);
  renderer.draw();
}

}  // namespace

int main(int argc, char **argv) {
  if (argc != 2) {
    std::fprintf(stderr, "usage: prt_edit <output-dir>\n");
    return 1;
  }
  std::string outDir = argv[1];
  const int width = 192;
  const int height = 144;

  RendererSoft renderer;
  Offscreen target(renderer, width, height);

  // Caller state: a pipeline, VAO, viewport and pre-existing color/depth.
  target.begin(renderer);
  drawBackdrop(renderer, width, height);

  PrtMeshSoft mesh = makeConcaveCorner();
  PrtBakeSettings settings;
  settings.resolution = 16;
  settings.offset = 0.002;
  settings.farDistance = 20.0;

  auto baked = PrtTransferSoft::bake(renderer, mesh, settings);

  const glm::mat4 view = glm::lookAt(glm::vec3(2.6f, 2.2f, 3.0f), glm::vec3(0.f, 0.35f, -0.1f),
                                     glm::vec3(0, 1, 0));
  // With the legacy GLM 0.9.9 + double precision build (GLM_FORCE_ALIGNED) the
  // camera helpers can misbehave; build the matrices explicitly instead.
  const float aspect = (float) width / (float) height;
  const float f = 1.0f / std::tan(0.5f * 0.9f);
  glm::mat4 proj(0.f);
  proj[0][0] = f / aspect;
  proj[1][1] = f;
  proj[2][2] = -(50.f + 0.05f) / (50.f - 0.05f);
  proj[2][3] = -1.f;
  proj[3][2] = -2.f * 50.f * 0.05f / (50.f - 0.05f);
  const glm::mat4 viewProj = proj * view;

  // The two images use the same environment so the visible difference is
  // purely the local albedo edit (environment changes are a linear
  // combination of the stored coefficients and need no new bake).
  const auto environment = makeEnvironment(false);

  baked->draw(renderer, viewProj, environment);
  target.savePpm(outDir + "/before.ppm");

  // Local albedo edit: recolour one floor/wall corner vertex only. The change
  // propagates to neighbouring vertices and to the directly lit wall corner.
  auto edited = baked->editAlbedos({{0, glm::dvec3(0.78, 0.32, 0.18)}});
  target.begin(renderer);
  drawBackdrop(renderer, width, height);
  edited->draw(renderer, viewProj, environment);
  target.savePpm(outDir + "/after.ppm");

  const PrtWorkStats bakeStats = baked->stats();
  const PrtWorkStats editStats = edited->stats();
  std::ofstream csv(outDir + "/work.csv");
  if (!csv) return 2;
  csv << "phase,captured_views,full_factorizations,update_rank\n";
  csv << "bake," << bakeStats.captured_views << "," << bakeStats.full_factorizations << ","
      << bakeStats.update_rank << "\n";
  csv << "edit," << editStats.captured_views << "," << editStats.full_factorizations << ","
      << editStats.update_rank << "\n";

  std::printf("PRT example wrote before.ppm, after.ppm, work.csv to %s\n", outDir.c_str());
  return 0;
}
