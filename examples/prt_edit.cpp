// PRT sparse albedo edit example.
//
// Generates a concave octant corner scene in code (no window, no external
// assets), bakes the editable nine-coefficient PRT with the real software
// RendererSoft capture path, renders before/after P6 PPM images and a
// work.csv recording the real counters of bake and edit.
//
// Usage: examples/prt_edit <output-directory>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "Render/Software/PrtTransferSoft.h"
#include "Render/Software/FramebufferSoft.h"
#include "Render/Software/RendererSoft.h"
#include "Render/Software/TextureSoft.h"

using namespace SoftGL;

namespace {

constexpr int IMG_W = 240;
constexpr int IMG_H = 180;
constexpr unsigned BAKE_R = 12;

// Concave octant corner: floor (normal +Y), back wall z=0 (+Z),
// side wall x=0 (+X). Vertices are duplicated per quad except the shared
// corner; the G coupling graph still connects every face through captures.
PrtMeshSoft buildCornerMesh() {
  PrtMeshSoft m;
  auto add = [&](glm::dvec3 p, glm::dvec3 n, glm::dvec3 a) {
    PrtVertexSoft v;
    v.position = p;
    v.normal = n;
    v.albedo = a;
    m.vertices.push_back(v);
    return m.vertices.size() - 1;
  };

  size_t c = add({0, 0, 0}, glm::normalize(glm::dvec3(1, 1, 1)), {0.60, 0.60, 0.60});

  // Floor y=0, wound front normal +Y.
  size_t f1 = add({2, 0, 0}, {0, 1, 0}, {0.55, 0.55, 0.55});
  size_t f2 = add({2, 0, 2}, {0, 1, 0}, {0.55, 0.55, 0.55});
  size_t f3 = add({0, 0, 2}, {0, 1, 0}, {0.55, 0.55, 0.55});
  m.faces.push_back({c, f2, f1});
  m.faces.push_back({c, f3, f2});

  // Back wall z=0, normal +Z (warm).
  size_t wz1 = add({2, 0, 0}, {0, 0, 1}, {0.70, 0.50, 0.40});
  size_t wz2 = add({2, 2, 0}, {0, 0, 1}, {0.70, 0.50, 0.40});  // edited vertex
  size_t wz3 = add({0, 2, 0}, {0, 0, 1}, {0.70, 0.50, 0.40});
  m.faces.push_back({c, wz1, wz2});
  m.faces.push_back({c, wz2, wz3});

  // Side wall x=0, normal +X (cool).
  size_t wx1 = add({0, 0, 2}, {1, 0, 0}, {0.40, 0.50, 0.70});
  size_t wx2 = add({0, 2, 2}, {1, 0, 0}, {0.40, 0.50, 0.70});
  size_t wx3 = add({0, 2, 0}, {1, 0, 0}, {0.40, 0.50, 0.70});
  m.faces.push_back({c, wx2, wx1});
  m.faces.push_back({c, wx3, wx2});

  // The prominent top corner of the warm back wall.
  (void)wz2;
  return m;
}

// Camera matrix in the renderer's convention: screen x along R, y along U,
// camera forward F maps to clip.w with depth remapped to [0,1]. The View is
// built column-major with camera-basis rows (R, U, F).
glm::mat4 cameraMatrix(const glm::dvec3 &eye, const glm::dvec3 &target,
                       const glm::dvec3 &worldUp, double nearD, double farD) {
  glm::dvec3 f = glm::normalize(target - eye);
  glm::dvec3 u = glm::normalize(worldUp - f * glm::dot(worldUp, f));
  glm::dvec3 r = glm::cross(u, f);

  glm::mat4 view(
      static_cast<float>(r.x), static_cast<float>(u.x), static_cast<float>(f.x), 0.0f,
      static_cast<float>(r.y), static_cast<float>(u.y), static_cast<float>(f.y), 0.0f,
      static_cast<float>(r.z), static_cast<float>(u.z), static_cast<float>(f.z), 0.0f,
      static_cast<float>(-glm::dot(r, eye)),
      static_cast<float>(-glm::dot(u, eye)),
      static_cast<float>(-glm::dot(f, eye)), 1.0f);

  double alpha = farD / (farD - nearD);
  double beta = -nearD * farD / (farD - nearD);
  glm::mat4 proj(
      1, 0, 0, 0,
      0, 1, 0, 0,
      0, 0, (float)alpha, 1,
      0, 0, (float)beta, 0);
  return proj * view;
}

struct RenderTarget {
  RendererSoft renderer;
  std::shared_ptr<Texture> color;
  std::shared_ptr<Texture> depth;
  std::shared_ptr<FrameBuffer> fbo;

  RenderTarget() {
    TextureDesc cd;
    cd.width = IMG_W; cd.height = IMG_H;
    cd.format = TextureFormat_RGBA8;
    cd.usage = TextureUsage_AttachmentColor;
    color = renderer.createTexture(cd);
    color->initImageData();

    TextureDesc dd;
    dd.width = IMG_W; dd.height = IMG_H;
    dd.format = TextureFormat_FLOAT32;
    dd.usage = TextureUsage_AttachmentDepth;
    depth = renderer.createTexture(dd);
    depth->initImageData();

    fbo = renderer.createFrameBuffer(true);
    fbo->setColorAttachment(color, 0);
    fbo->setDepthAttachment(depth);

    ClearStates clear;
    clear.colorFlag = true;
    clear.depthFlag = true;
    clear.clearColor = {0.05f, 0.06f, 0.09f, 1.0f};
    clear.clearDepth = 1.0f;
    auto fboRef = fbo;
    renderer.beginRenderPass(fboRef, clear);
    renderer.setViewPort(0, 0, IMG_W, IMG_H);
  }

  void clear() {
    ClearStates clear;
    clear.colorFlag = true;
    clear.depthFlag = true;
    clear.clearColor = {0.05f, 0.06f, 0.09f, 1.0f};
    clear.clearDepth = 1.0f;
    auto fboRef = fbo;
    renderer.beginRenderPass(fboRef, clear);
    renderer.setViewPort(0, 0, IMG_W, IMG_H);
  }

  // Writes a P6 PPM with conventional top-to-bottom row order.
  bool writePpm(const std::string &path) const {
    auto *softFbo = static_cast<FrameBufferSoft *>(fbo.get());
    auto buf = softFbo->getColorBuffer()->buffer;
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    out << "P6\n" << IMG_W << ' ' << IMG_H << "\n255\n";
    std::vector<uint8_t> row(IMG_W * 3);
    for (int y = IMG_H - 1; y >= 0; --y) {
      for (int x = 0; x < IMG_W; ++x) {
        RGBA px = *buf->get(x, y);
        row[x * 3 + 0] = px.r;
        row[x * 3 + 1] = px.g;
        row[x * 3 + 2] = px.b;
      }
      out.write(reinterpret_cast<const char *>(row.data()), row.size());
    }
    return static_cast<bool>(out);
  }
};

void writeCsv(const std::string &path, const PrtStatsSoft & bakeStats,
               const PrtStatsSoft & editStats) {
  std::ofstream csv(path);
  csv << "phase,captured_views,full_factorizations,update_rank\n";
  csv << "bake," << bakeStats.captured_views << ','
      << bakeStats.full_factorizations << ',' << bakeStats.update_rank << '\n';
  csv << "edit," << editStats.captured_views << ','
      << editStats.full_factorizations << ',' << editStats.update_rank << '\n';
}

}  // namespace

int main(int argc, char **argv) {
  if (argc != 2) {
    std::cerr << "usage: " << argv[0] << " <output-directory>\n";
    return 1;
  }
  std::string outDir = argv[1];
  std::error_code ec;
  std::filesystem::create_directories(outDir, ec);
  if (ec) {
    std::cerr << "failed to create output directory " << outDir << ": " << ec.message() << '\n';
    return 2;
  }

  PrtMeshSoft mesh = buildCornerMesh();
  PrtBakeSettings settings;
  settings.resolution = BAKE_R;
  settings.offset = 0.001;
  settings.farDistance = 30.0;

  RenderTarget target;

  std::cout << "baking PRT for " << mesh.vertices.size() << " vertices / "
            << mesh.faces.size() << " faces at R=" << BAKE_R << "...\n";
  auto before = PrtTransferSoft::bake(target.renderer, mesh, settings);
  if (!before) {
    std::cerr << "bake failed\n";
    return 3;
  }
  PrtStatsSoft bakeStats = before->stats();
  std::cout << "bake work: views=" << bakeStats.captured_views
            << " full_factorizations=" << bakeStats.full_factorizations << '\n';

  // Uniform white world radiance SH (coefficient 1/SH0 gives radiance ~1).
  std::array<glm::dvec3, 9> env{};
  env[0] = glm::dvec3(3.544907701811032);

  glm::mat4 cam = cameraMatrix({3.7, 2.9, 3.9}, {0.55, 0.75, 0.55},
                               {0, 1, 0}, 0.1, 30.0);

  before->draw(target.renderer, cam, env);
  std::string beforePath = outDir + "/before.ppm";
  if (!target.writePpm(beforePath)) {
    std::cerr << "failed writing " << beforePath << '\n';
    return 4;
  }

  // Sparse local albedo edit: repaint the warm back-wall top corner vivid red.
  const size_t editedVertex = 5;  // wz2 in buildCornerMesh
  auto after = before->editAlbedos({{editedVertex, glm::dvec3(0.80, 0.12, 0.10)}});
  if (!after) {
    std::cerr << "edit failed\n";
    return 5;
  }
  PrtStatsSoft editStats = after->stats();
  std::cout << "edit work: views=" << editStats.captured_views
            << " full_factorizations=" << editStats.full_factorizations
            << " update_rank=" << editStats.update_rank << '\n';

  target.clear();
  after->draw(target.renderer, cam, env);
  std::string afterPath = outDir + "/after.ppm";
  if (!target.writePpm(afterPath)) {
    std::cerr << "failed writing " << afterPath << '\n';
    return 6;
  }

  writeCsv(outDir + "/work.csv", bakeStats, editStats);

  std::cout << "wrote " << beforePath << '\n';
  std::cout << "wrote " << afterPath << '\n';
  std::cout << "wrote " << outDir << "/work.csv\n";
  return 0;
}
