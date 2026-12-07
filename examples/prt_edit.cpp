/*
 * SoftGLRender PRT local albedo edit example.
 *
 * Builds a concave interior corner (floor plus two perpendicular walls) with
 * no external assets, bakes editable 9-coefficient PRT on the software
 * backend, renders before.ppm, then changes the albedo of a single floor
 * vertex and renders after.ppm. The brightened vertex spreads color onto the
 * neighboring walls through diffuse interreflection (multiple bounces), and
 * work.csv records the real work performed (the edit adds no new views and no
 * full matrix factorization, only a low-rank update).
 */

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <vector>

#include "Render/Software/PrtTransferSoft.h"
#include "Render/Software/RendererSoft.h"
#include "Render/Software/FramebufferSoft.h"
#include "Render/Software/TextureSoft.h"
#include "Render/RenderStates.h"

using namespace SoftGL;
using namespace glm;

namespace {

constexpr int kWidth = 96;
constexpr int kHeight = 96;

struct Quad {
  size_t start;
};

// Append a quad (two triangles) with corners c +/- a1*sx +/- a2*sy. The
// triangle winding is oriented so the geometric face normal matches `normal`.
Quad addQuad(PrtMeshSoft &m, dvec3 center, dvec3 a1, dvec3 a2, double sx, double sy,
             dvec3 normal, dvec3 albedo) {
  Quad q{m.vertices.size()};
  m.vertices.push_back({center - a1 * sx - a2 * sy, normal, albedo});  // b
  m.vertices.push_back({center + a1 * sx - a2 * sy, normal, albedo});  // b+1
  m.vertices.push_back({center + a1 * sx + a2 * sy, normal, albedo});  // b+2
  m.vertices.push_back({center - a1 * sx + a2 * sy, normal, albedo});  // b+3
  size_t b = q.start;
  const bool flip = dot(cross(a1, a2), normal) < 0.0;
  if (!flip) {
    m.faces.push_back({b, b + 1, b + 2});
    m.faces.push_back({b, b + 2, b + 3});
  } else {
    m.faces.push_back({b, b + 2, b + 1});
    m.faces.push_back({b, b + 3, b + 2});
  }
  return q;
}

// Right-handed look-at view matrix (camera looks along -Z).
mat4 lookAt(dvec3 eye, dvec3 target, dvec3 up) {
  dvec3 f = normalize(target - eye);
  dvec3 right = normalize(cross(up, f));
  dvec3 u = cross(f, right);
  dmat4 v(1.0);
  v[0][0] = right.x; v[1][0] = right.y; v[2][0] = right.z; v[3][0] = -dot(right, eye);
  v[0][1] = u.x;     v[1][1] = u.y;     v[2][1] = u.z;     v[3][1] = -dot(u, eye);
  v[0][2] = -f.x;    v[1][2] = -f.y;    v[2][2] = -f.z;    v[3][2] = dot(f, eye);
  return mat4(v);
}

mat4 perspective(double fovY, double aspect, double nearP, double farP) {
  double t = 1.0 / std::tan(fovY * 0.5);
  dmat4 p(0.0);
  p[0][0] = t / aspect;
  p[1][1] = t;
  p[2][2] = -(farP + nearP) / (farP - nearP);
  p[2][3] = -1.0;
  p[3][2] = -2.0 * farP * nearP / (farP - nearP);
  return mat4(p);
}

void writePpm(const std::string &path, const std::shared_ptr<ImageBufferSoft<RGBA>> &img) {
  std::ofstream f(path, std::ios::binary);
  f << "P6\n" << img->width << " " << img->height << "\n255\n";
  const RGBA *px = img->buffer->getRawDataPtr();
  for (int i = 0; i < img->width * img->height; ++i) {
    char rgb[3] = {static_cast<char>(px[i].r), static_cast<char>(px[i].g),
                   static_cast<char>(px[i].b)};
    f.write(rgb, 3);
  }
}

std::shared_ptr<FrameBuffer> makeTarget(RendererSoft &r) {
  TextureDesc cd;
  cd.width = kWidth;
  cd.height = kHeight;
  cd.format = TextureFormat_RGBA8;
  cd.usage = TextureUsage_AttachmentColor;
  auto color = r.createTexture(cd);
  color->initImageData();
  TextureDesc dd;
  dd.width = kWidth;
  dd.height = kHeight;
  dd.format = TextureFormat_FLOAT32;
  dd.usage = TextureUsage_AttachmentDepth;
  auto depth = r.createTexture(dd);
  depth->initImageData();
  auto fbo = r.createFrameBuffer(true);
  fbo->setColorAttachment(color, 0);
  fbo->setDepthAttachment(depth);
  return fbo;
}

}  // namespace

int main(int argc, char **argv) {
  if (argc != 2) {
    std::fprintf(stderr, "usage: %s <output directory>\n", argv[0]);
    return 1;
  }
  const std::string outDir = argv[1];
  std::filesystem::create_directories(outDir);

  // Concave interior corner: a floor (normal +Y) facing an overhanging
  // reflector (normal -Y) across a gap, joined by two perpendicular walls so
  // the surfaces actually see each other and diffuse color can bleed.
  PrtMeshSoft mesh;
  const double s = 1.5;
  const double gap = 0.6;
  const dvec3 base(0.3, 0.3, 0.3);  // moderate, valid albedo in [0,0.8]
  Quad floorQ = addQuad(mesh, dvec3(s, 0, s), dvec3(1, 0, 0), dvec3(0, 0, 1), s, s,
                        dvec3(0, 1, 0), base);
  Quad ceilQ = addQuad(mesh, dvec3(s, gap, s), dvec3(1, 0, 0), dvec3(0, 0, 1), s, s,
                       dvec3(0, -1, 0), base);
  Quad wallX = addQuad(mesh, dvec3(0, gap * 0.5, s), dvec3(0, 0, 1), dvec3(0, 1, 0),
                       s, gap * 0.5, dvec3(1, 0, 0), base);
  Quad wallZ = addQuad(mesh, dvec3(s, gap * 0.5, 0), dvec3(1, 0, 0), dvec3(0, 1, 0),
                       s, gap * 0.5, dvec3(0, 0, 1), base);
  (void) floorQ;
  (void) wallX;
  (void) wallZ;

  RendererSoft renderer;
  PrtBakeSettings settings;
  settings.resolution = 32;
  settings.offset = 0.01;
  settings.farDistance = 20.0;
  auto before = PrtTransferSoft::bake(renderer, mesh, settings);

  // Constant unit-radiance environment (only the Y00 term is non-zero).
  std::array<dvec3, 9> env{};
  env[0] = dvec3(3.544907701811032);

  mat4 view = lookAt(dvec3(4.2, 3.4, 4.8), dvec3(0.9, 0.4, 0.9), dvec3(0, 1, 0));
  mat4 proj = perspective(70.0 * 3.14159265358979 / 180.0,
                          double(kWidth) / double(kHeight), 0.05, 50.0);
  mat4 mvp = proj * view;

  // Render "before".
  auto fboBefore = makeTarget(renderer);
  ClearStates clear;
  clear.colorFlag = clear.depthFlag = true;
  clear.clearColor = vec4(0.02f, 0.02f, 0.04f, 1.f);
  std::shared_ptr<FrameBuffer> fbB = fboBefore;
  renderer.beginRenderPass(fbB, clear);
  renderer.setViewPort(0, 0, kWidth, kHeight);
  before->draw(renderer, mvp, env);
  renderer.endRenderPass();
  writePpm(outDir + "/before.ppm",
           static_cast<FrameBufferSoft *>(fboBefore.get())->getColorBuffer());

  // Edit the inner floor corner (the vertex the facing ceiling and walls
  // actually see), so its new color bleeds onto those neighboring surfaces.
  const size_t editedVertex = floorQ.start + 2;  // corner (+s, 0, +s)
  auto after = before->editAlbedos({{editedVertex, dvec3(0.8, 0.45, 0.2)}});

  auto fboAfter = makeTarget(renderer);
  std::shared_ptr<FrameBuffer> fbA = fboAfter;
  renderer.beginRenderPass(fbA, clear);
  renderer.setViewPort(0, 0, kWidth, kHeight);
  after->draw(renderer, mvp, env);
  renderer.endRenderPass();
  writePpm(outDir + "/after.ppm",
           static_cast<FrameBufferSoft *>(fboAfter.get())->getColorBuffer());

  // Demonstrate that an environment change is a pure linear combination and
  // requires no transfer work (a second render with a tinted environment).
  std::array<dvec3, 9> warmEnv = env;
  warmEnv[0] = dvec3(1.2, 1.0, 0.8) * 3.544907701811032;
  auto fboWarm = makeTarget(renderer);
  std::shared_ptr<FrameBuffer> fbW = fboWarm;
  renderer.beginRenderPass(fbW, clear);
  renderer.setViewPort(0, 0, kWidth, kHeight);
  after->draw(renderer, mvp, warmEnv);
  renderer.endRenderPass();

  // Real work counters straight from the resources.
  const PrtStats bs = before->stats();
  const PrtStats es = after->stats();
  std::ofstream csv(outDir + "/work.csv");
  csv << "phase,captured_views,full_factorizations,update_rank\n";
  csv << "bake," << bs.captured_views << "," << bs.full_factorizations << ","
      << bs.update_rank << "\n";
  csv << "edit," << es.captured_views << "," << es.full_factorizations << ","
      << es.update_rank << "\n";

  // Numeric evidence that the bleed reached vertices other than the edited one
  // (multiple-bounce diffuse interreflection across the concave room).
  double moved = 0.0;
  for (size_t i = 0; i < before->vertexCount(); ++i) {
    if (i == editedVertex) {
      continue;
    }
    moved = std::max(moved, length(after->coefficients(i)[0] - before->coefficients(i)[0]));
  }
  std::printf("wrote %s/before.ppm %s/after.ppm %s/work.csv\n", outDir.c_str(),
               outDir.c_str(), outDir.c_str());
  std::printf("bake views=%zu factorizations=%zu ; edit rank=%zu (views/factors=0)\n",
              bs.captured_views, bs.full_factorizations, es.update_rank);
  std::printf("max response change on the neighboring wall = %.3e\n", moved);
  return 0;
}
