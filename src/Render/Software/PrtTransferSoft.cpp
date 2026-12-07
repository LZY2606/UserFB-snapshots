/*
 * SoftGLRender
 *
 * Editable 9-coefficient PRT implementation for the software backend.
 *
 * Baking drives the real RendererSoft (vertex transform, frustum clipping,
 * perspective-correct triangle interpolation, depth test/write) through five
 * 90-degree hemicube views per receiver. A private capture hook records the
 * original face id, original-triangle barycentric coordinates and view depth
 * of the actual final depth winner; face ids and barycentrics are independent
 * float/int records, never RGBA8 encodings, and no separate ray tracer is used.
 */

#include "Render/Software/PrtTransferSoft.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <mutex>
#include <unordered_set>

#include "Render/Software/RendererSoft.h"
#include "Render/Software/FramebufferSoft.h"
#include "Render/Software/ShaderProgramSoft.h"
#include "Render/Software/TextureSoft.h"
#include "Render/Software/UniformSoft.h"
#include "Viewer/Shader/Software/PrtSoft.h"

namespace SoftGL {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kSh0 = 0.28209479177387814;
constexpr double kSh1 = 0.4886025119029199;
constexpr double kSh2 = 1.0925484305920792;
constexpr double kSh20 = 0.31539156525252005;
constexpr double kSh22 = 0.5462742152960396;

bool finiteVec(const glm::dvec3 &v) {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool finiteMat4(const glm::mat4 &m) {
  for (int c = 0; c < 4; ++c) {
    for (int r = 0; r < 4; ++r) {
      if (!std::isfinite(m[c][r])) {
        return false;
      }
    }
  }
  return true;
}

// 3rd order, 9 term spherical harmonic basis (world space, signed).
std::array<double, 9> shBasis(const glm::dvec3 &d) {
  const double x = d.x, y = d.y, z = d.z;
  return {
      kSh0,
      kSh1 * y,
      kSh1 * z,
      kSh1 * x,
      kSh2 * x * y,
      kSh2 * y * z,
      kSh20 * (3.0 * z * z - 1.0),
      kSh2 * x * z,
      kSh22 * (x * x - y * y),
  };
}

// Full matrix inversion via Gauss-Jordan with partial pivoting.
bool invertMatrix(const std::vector<double> &src, std::vector<double> &inv, size_t n) {
  std::vector<double> a(n * 2 * n, 0.0);
  for (size_t i = 0; i < n; ++i) {
    for (size_t j = 0; j < n; ++j) {
      a[i * 2 * n + j] = src[i * n + j];
    }
    a[i * 2 * n + n + i] = 1.0;
  }
  for (size_t col = 0; col < n; ++col) {
    size_t best = col;
    double bestVal = std::abs(a[col * 2 * n + col]);
    for (size_t r = col + 1; r < n; ++r) {
      const double v = std::abs(a[r * 2 * n + col]);
      if (v > bestVal) {
        bestVal = v;
        best = r;
      }
    }
    if (bestVal < 1e-300) {
      return false;
    }
    if (best != col) {
      for (size_t k = 0; k < 2 * n; ++k) {
        std::swap(a[col * 2 * n + k], a[best * 2 * n + k]);
      }
    }
    const double pivot = a[col * 2 * n + col];
    for (size_t k = 0; k < 2 * n; ++k) {
      a[col * 2 * n + k] /= pivot;
    }
    for (size_t r = 0; r < n; ++r) {
      if (r == col) {
        continue;
      }
      const double f = a[r * 2 * n + col];
      if (f == 0.0) {
        continue;
      }
      for (size_t k = 0; k < 2 * n; ++k) {
        a[r * 2 * n + k] -= f * a[col * 2 * n + k];
      }
    }
  }
  inv.resize(n * n);
  for (size_t i = 0; i < n; ++i) {
    for (size_t j = 0; j < n; ++j) {
      inv[i * n + j] = a[i * 2 * n + n + j];
    }
  }
  return true;
}

// ---------------------------------------------------------------------------
// Baking capture: records the true depth winner of every hemicube pixel.
// ---------------------------------------------------------------------------

struct CaptureRecord {
  int faceId = -1;
  bool frontFacing = false;
  float bary0 = 0.f, bary1 = 0.f, bary2 = 0.f;
  float depth = 1.f;
};

class BakeCapture : public PrtCaptureHook {
 public:
  BakeCapture(size_t width, size_t height)
      : width_(width), height_(height), records_(width * height) {}

  bool record(int x, int y, int faceId, bool frontFacing,
              float bary0, float bary1, float bary2, float depth) override {
    if (x < 0 || y < 0 || static_cast<size_t>(x) >= width_ || static_cast<size_t>(y) >= height_) {
      return false;
    }
    const size_t idx = static_cast<size_t>(y) * width_ + static_cast<size_t>(x);
    std::lock_guard<std::mutex> lock(mutex_);
    CaptureRecord &slot = records_[idx];
    // Deterministic winner independent of multi-threaded fragment order:
    // nearest depth, ties broken by the smaller original face index.
    const bool take = slot.faceId < 0 || depth < slot.depth ||
                      (depth == slot.depth && faceId < slot.faceId);
    if (take) {
      slot.faceId = faceId;
      slot.frontFacing = frontFacing;
      slot.bary0 = bary0;
      slot.bary1 = bary1;
      slot.bary2 = bary2;
      slot.depth = depth;
    }
    return take;
  }

  const CaptureRecord &at(size_t x, size_t y) const {
    return records_[y * width_ + x];
  }

  void clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto &rec : records_) {
      rec = CaptureRecord{};
    }
  }

 private:
  size_t width_, height_;
  std::vector<CaptureRecord> records_;
  std::mutex mutex_;
};

// Saves every renderer binding/pipeline state. Defined as the renderer's
// nested friend class below, where the private member layout is accessible.
// The framebuffer attachments themselves are never cleared by PRT work.
struct RendererSavedState {
  FrameBufferSoft *fbo = nullptr;
  std::shared_ptr<ImageBufferSoft<RGBA>> fboColor;
  std::shared_ptr<ImageBufferSoft<float>> fboDepth;
  const RenderStates *renderState = nullptr;
  VertexArrayObjectSoft *vao = nullptr;
  ShaderProgramSoft *shaderProgram = nullptr;
  Viewport viewport{};
  PrimitiveType primitiveType = Primitive_TRIANGLE;
  float pointSize = 1.f;
  int rasterSamples = 1;
  bool earlyZ = true;
  PrtCaptureHook *hook = nullptr;
};

}  // namespace

// Nested guard declared in the renderer header; friendship gives it access to
// the private pipeline bindings so they can be saved and restored.
class RendererSoft::PrtPipelineGuard {
 public:
  explicit PrtPipelineGuard(RendererSoft &r) : r_(r) {
    saved_.fbo = r.fbo_;
    saved_.fboColor = r.fboColor_;
    saved_.fboDepth = r.fboDepth_;
    saved_.renderState = r.renderState_;
    saved_.vao = r.vao_;
    saved_.shaderProgram = r.shaderProgram_;
    saved_.viewport = r.viewport_;
    saved_.primitiveType = r.primitiveType_;
    saved_.pointSize = r.pointSize_;
    saved_.rasterSamples = r.rasterSamples_;
    saved_.earlyZ = r.earlyZ_;
    saved_.hook = r.getPrtCaptureHook();
    // Baking needs every depth-surviving triangle at the hook, including
    // equal-depth ties, so the renderer's early-Z rejection must be off.
    r.earlyZ_ = false;
  }

  ~PrtPipelineGuard() {
    r_.fbo_ = saved_.fbo;
    r_.fboColor_ = saved_.fboColor;
    r_.fboDepth_ = saved_.fboDepth;
    r_.renderState_ = saved_.renderState;
    r_.vao_ = saved_.vao;
    r_.shaderProgram_ = saved_.shaderProgram;
    r_.viewport_ = saved_.viewport;
    r_.primitiveType_ = saved_.primitiveType;
    r_.pointSize_ = saved_.pointSize;
    r_.rasterSamples_ = saved_.rasterSamples;
    r_.earlyZ_ = saved_.earlyZ;
    r_.setPrtCaptureHook(saved_.hook);
  }

 private:
  RendererSoft &r_;
  RendererSavedState saved_;
};

// ===========================================================================
// Validation
// ===========================================================================

static void validateMesh(const PrtMeshSoft &mesh, const PrtBakeSettings &settings) {
  const size_t n = mesh.vertices.size();
  if (n < 1 || n > 128) {
    throw std::invalid_argument("PrtTransferSoft: vertex count must be in [1,128]");
  }
  if (settings.resolution < 4 || settings.resolution > 64 ||
      (settings.resolution & 1u) != 0) {
    throw std::invalid_argument("PrtTransferSoft: resolution must be an even value in [4,64]");
  }
  if (!std::isfinite(settings.offset) || settings.offset <= 0.0) {
    throw std::invalid_argument("PrtTransferSoft: offset must be finite and positive");
  }

  double maxDist = 0.0;
  for (const auto &v : mesh.vertices) {
    if (!finiteVec(v.position) || !finiteVec(v.normal) || !finiteVec(v.albedo)) {
      throw std::invalid_argument("PrtTransferSoft: non-finite vertex data");
    }
    if (glm::dot(v.normal, v.normal) <= 0.0) {
      throw std::invalid_argument("PrtTransferSoft: zero-length normal");
    }
    for (int c = 0; c < 3; ++c) {
      const double a = v.albedo[c];
      if (a < 0.0 || a > 0.8) {
        throw std::invalid_argument("PrtTransferSoft: albedo must be in [0,0.8]");
      }
    }
  }
  for (size_t i = 0; i < n; ++i) {
    for (size_t j = i + 1; j < n; ++j) {
      maxDist = std::max(maxDist, static_cast<double>(
          glm::length(mesh.vertices[i].position - mesh.vertices[j].position)));
    }
  }
  if (!std::isfinite(settings.farDistance) ||
      !(settings.farDistance > maxDist + 2.0 * settings.offset)) {
    throw std::invalid_argument("PrtTransferSoft: farDistance too small or non-finite");
  }
  if (mesh.faces.empty()) {
    throw std::invalid_argument("PrtTransferSoft: mesh has no faces");
  }
  for (const auto &f : mesh.faces) {
    for (size_t k = 0; k < 3; ++k) {
      if (f[k] >= n) {
        throw std::invalid_argument("PrtTransferSoft: face index out of range");
      }
    }
    if (f[0] == f[1] || f[1] == f[2] || f[2] == f[0]) {
      throw std::invalid_argument("PrtTransferSoft: repeated corner in face");
    }
    const glm::dvec3 &p0 = mesh.vertices[f[0]].position;
    const glm::dvec3 &p1 = mesh.vertices[f[1]].position;
    const glm::dvec3 &p2 = mesh.vertices[f[2]].position;
    if (glm::length(glm::cross(p1 - p0, p2 - p0)) <= 0.0) {
      throw std::invalid_argument("PrtTransferSoft: degenerate face");
    }
  }
}

// ===========================================================================
// Hemicube directions and weights
// ===========================================================================

namespace {

struct HemicubeRay {
  glm::dvec3 direction;
  double weight;
  int x, y;
};

// Five 90-degree hemicube views; weights are normalized over the whole
// hemicube together, never per face.
std::vector<HemicubeRay> buildHemicube(const glm::dvec3 &normalIn, unsigned R) {
  glm::dvec3 N = glm::normalize(normalIn);
  glm::dvec3 A = (std::abs(N.y) < 0.9) ? glm::dvec3(0.0, 1.0, 0.0)
                                       : glm::dvec3(1.0, 0.0, 0.0);
  glm::dvec3 T = glm::normalize(glm::cross(A, N));
  glm::dvec3 B = glm::cross(N, T);

  struct ViewDesc {
    glm::dvec3 F, right, up;
    bool side;
  };
  std::array<ViewDesc, 5> views = {{
      {N, T, B, false},
      {T, glm::cross(N, T), N, true},
      {-T, glm::cross(N, -T), N, true},
      {B, glm::cross(N, B), N, true},
      {-B, glm::cross(N, -B), N, true},
  }};

  std::vector<HemicubeRay> rays;
  rays.reserve(static_cast<size_t>(R) * R + 4 * (R / 2) * R);
  double weightSum = 0.0;
  for (const auto &view : views) {
    for (int y = 0; y < static_cast<int>(R); ++y) {
      if (view.side && y < static_cast<int>(R) / 2) {
        continue;  // side views only read y >= R/2
      }
      for (int x = 0; x < static_cast<int>(R); ++x) {
        const double u = (2.0 * x + 1.0) / static_cast<double>(R) - 1.0;
        const double v = (2.0 * y + 1.0) / static_cast<double>(R) - 1.0;
        glm::dvec3 dir;
        double w;
        if (!view.side) {
          dir = glm::normalize(N + u * T + v * B);
          w = 4.0 / (static_cast<double>(R) * R * kPi *
                     (1.0 + u * u + v * v) * (1.0 + u * u + v * v));
        } else {
          const double z = v;
          dir = glm::normalize(view.F + u * view.right + z * N);
          w = 4.0 * z / (static_cast<double>(R) * R * kPi *
                         (1.0 + u * u + z * z) * (1.0 + u * u + z * z));
        }
        weightSum += w;
        rays.push_back({dir, w, x, y});
      }
    }
  }
  for (auto &ray : rays) {
    ray.weight /= weightSum;
  }
  return rays;
}

}  // namespace

// ===========================================================================
// Baking
// ===========================================================================

std::shared_ptr<const PrtTransferSoft>
PrtTransferSoft::bake(RendererSoft &renderer, const PrtMeshSoft &mesh,
                      const PrtBakeSettings &settings) {
  validateMesh(mesh, settings);

  const size_t n = mesh.vertices.size();
  const unsigned R = settings.resolution;

  auto out = std::shared_ptr<PrtTransferSoft>(new PrtTransferSoft());
  out->geom_ = std::make_shared<GeometryBlock>();
  out->geom_->mesh = mesh;
  out->geom_->settings = settings;
  out->geom_->G.assign(n * n, 0.0);
  out->geom_->B.resize(n);
  for (auto &b : out->geom_->B) {
    b.fill(0.0);
  }
  out->albedo_.resize(n);
  for (size_t i = 0; i < n; ++i) {
    out->albedo_[i] = mesh.vertices[i].albedo;
  }

  // Per-vertex list of original faces containing the vertex (excluded from its
  // own capture so the receiver never intersects its own surface).
  std::vector<std::unordered_set<int>> ownFaces(n);
  for (int f = 0; f < static_cast<int>(mesh.faces.size()); ++f) {
    for (size_t k = 0; k < 3; ++k) {
      ownFaces[mesh.faces[f][k]].insert(f);
    }
  }

  RendererSoft::PrtPipelineGuard guard(renderer);

  // Private offscreen color/depth targets: RGBA8 color plus float depth,
  // single sample (no MSAA), never the caller's attachments. The targets are
  // R+2 and the viewport is inset by one pixel because the renderer's pixel
  // quad fill never emits framebuffer row/column 0; the inset guarantees every
  // hemicube sample lands on a rasterized pixel.
  const unsigned tile = R + 2;
  TextureDesc colorDesc{};
  colorDesc.width = static_cast<int>(tile);
  colorDesc.height = static_cast<int>(tile);
  colorDesc.format = TextureFormat_RGBA8;
  colorDesc.usage = TextureUsage_AttachmentColor;
  auto colorTex = renderer.createTexture(colorDesc);
  colorTex->initImageData();

  TextureDesc depthDesc{};
  depthDesc.width = static_cast<int>(tile);
  depthDesc.height = static_cast<int>(tile);
  depthDesc.format = TextureFormat_FLOAT32;
  depthDesc.usage = TextureUsage_AttachmentDepth;
  auto depthTex = renderer.createTexture(depthDesc);
  depthTex->initImageData();

  auto fbo = renderer.createFrameBuffer(true);
  fbo->setColorAttachment(colorTex, 0);
  fbo->setDepthAttachment(depthTex);

  auto program = std::make_shared<ShaderProgramSoft>();
  program->SetShaders(std::make_shared<ShaderPrt::Bake::VS>(),
                      std::make_shared<ShaderPrt::Bake::FS>());

  RenderStates states{};
  states.blend = false;
  states.depthTest = true;
  states.depthMask = true;
  states.depthFunc = DepthFunc_LESS;
  states.cullFace = false;  // double-sided occlusion, back faces absorb
  states.primitiveType = Primitive_TRIANGLE;
  states.polygonMode = PolygonMode_FILL;
  auto pipeline = renderer.createPipelineStates(states);

  // Baking vertex buffer must match the bake shader's attribute layout
  // exactly: the renderer casts each vertex pointer to ShaderAttributes, and
  // GLM vec3 is 16-byte aligned, so this cannot be a packed float struct.
  using BakeVertex = ShaderPrt::Bake::ShaderAttributes;

  auto capture = std::make_shared<BakeCapture>(tile, tile);
  ClearStates clear{};
  clear.colorFlag = true;
  clear.depthFlag = true;
  clear.clearColor = glm::vec4(0.f);
  clear.clearDepth = 1.f;

  // The renderer setters take non-const lvalue references to base shared_ptrs.
  std::shared_ptr<ShaderProgram> programBind = program;
  std::shared_ptr<PipelineStates> pipelineBind = pipeline;
  std::shared_ptr<FrameBuffer> fboBind = fbo;

  size_t capturedViews = 0;
  double *G = out->geom_->G.data();

  for (size_t receiver = 0; receiver < n; ++receiver) {
    const glm::dvec3 P = mesh.vertices[receiver].position;
    const glm::dvec3 N = glm::normalize(mesh.vertices[receiver].normal);
    const glm::dvec3 origin = P + settings.offset * N;

    // Build this receiver's own draw list, excluding every original face that
    // contains the receiver vertex, so its own surface can never be captured.
    std::vector<BakeVertex> verts;
    std::vector<int32_t> indices;
    verts.reserve(mesh.faces.size() * 3);
    indices.reserve(mesh.faces.size() * 3);
    for (int f = 0; f < static_cast<int>(mesh.faces.size()); ++f) {
      if (ownFaces[receiver].count(f)) {
        continue;
      }
      const auto &face = mesh.faces[f];
      const float bary[3][3] = {{1.f, 0.f, 0.f}, {0.f, 1.f, 0.f}, {0.f, 0.f, 1.f}};
      for (size_t k = 0; k < 3; ++k) {
        const auto &p = mesh.vertices[face[k]].position;
        BakeVertex bv;
        bv.a_position = glm::vec3(static_cast<float>(p.x),
                                  static_cast<float>(p.y),
                                  static_cast<float>(p.z));
        bv.a_faceId = static_cast<float>(f);
        bv.a_bary = glm::vec3(bary[k][0], bary[k][1], bary[k][2]);
        verts.push_back(bv);
        indices.push_back(static_cast<int32_t>(verts.size() - 1));
      }
    }
    VertexArray va{};
    va.vertexesDesc = {{sizeof(BakeVertex) / sizeof(float), sizeof(BakeVertex), 0}};
    va.vertexesBuffer = reinterpret_cast<uint8_t *>(verts.data());
    va.vertexesBufferLength = verts.size() * sizeof(BakeVertex);
    va.indexBuffer = indices.data();
    va.indexBufferLength = indices.size() * sizeof(int32_t);
    auto vao = renderer.createVertexArrayObject(va);
    std::shared_ptr<VertexArrayObject> vaoBind = vao;

    const auto rays = buildHemicube(N, R);
    glm::dvec3 A = (std::abs(N.y) < 0.9) ? glm::dvec3(0.0, 1.0, 0.0)
                                         : glm::dvec3(1.0, 0.0, 0.0);
    glm::dvec3 T = glm::normalize(glm::cross(A, N));
    glm::dvec3 Bv = glm::cross(N, T);

    struct ViewInfo {
      glm::dvec3 F, right, up;
      bool side;
    };
    std::array<ViewInfo, 5> viewInfos = {{
        {N, T, Bv, false},
        {T, glm::cross(N, T), N, true},
        {-T, glm::cross(N, -T), N, true},
        {Bv, glm::cross(N, Bv), N, true},
        {-Bv, glm::cross(N, -Bv), N, true},
    }};

    size_t rayCursor = 0;
    for (int viewIdx = 0; viewIdx < 5; ++viewIdx) {
      const auto &vi = viewInfos[viewIdx];
      // lookAt camera looking along F (its -Z axis). The right-handed frame is
      // camRight = -viewRight, camUp = viewUp, camZ = -F: only screen x is
      // mirrored, so triangle winding and front/back facing stay correct.
      const glm::dvec3 camRight = -vi.right;
      const glm::dvec3 camUp = vi.up;
      const glm::dvec3 camForward = -vi.F;
      // View matrix rows are the orthonormal camera basis vectors, with a
      // translation moving the receiver origin to the camera origin.
      glm::dmat4 worldToView(1.0);
      worldToView[0][0] = camRight.x;
      worldToView[1][0] = camRight.y;
      worldToView[2][0] = camRight.z;
      worldToView[3][0] = -glm::dot(camRight, origin);
      worldToView[0][1] = camUp.x;
      worldToView[1][1] = camUp.y;
      worldToView[2][1] = camUp.z;
      worldToView[3][1] = -glm::dot(camUp, origin);
      worldToView[0][2] = camForward.x;
      worldToView[1][2] = camForward.y;
      worldToView[2][2] = camForward.z;
      worldToView[3][2] = -glm::dot(camForward, origin);
      const double nearPlane = settings.offset / 4.0;
      const double farPlane = settings.farDistance;
      // 90 degree perspective: 1/tan(fov/2) = 1.
      glm::dmat4 projection(0.0);
      projection[0][0] = 1.0;
      projection[1][1] = 1.0;
      projection[2][2] = -(farPlane + nearPlane) / (farPlane - nearPlane);
      projection[2][3] = -1.0;
      projection[3][2] = -2.0 * farPlane * nearPlane / (farPlane - nearPlane);
      const glm::mat4 mvp = glm::mat4(projection * worldToView);

      renderer.setShaderProgram(programBind);
      renderer.setVertexArrayObject(vaoBind);
      renderer.setPipelineStates(pipelineBind);
      renderer.beginRenderPass(fboBind, clear);
      renderer.setViewPort(1, 1, static_cast<int>(R), static_cast<int>(R));

      // Bind the MVP into the program's uniform storage; the per-thread shader
      // clones made during rasterization copy this buffer.
      auto loc = program->getUniformLocation("u_mvp");
      program->bindUniformBlockBuffer(const_cast<float *>(&mvp[0][0]),
                                      sizeof(glm::mat4), loc);

      capture->clear();
      renderer.setPrtCaptureHook(capture.get());
      renderer.draw();
      renderer.setPrtCaptureHook(nullptr);
      ++capturedViews;

      const size_t rayCount = (vi.side) ? static_cast<size_t>(R) * (R / 2)
                                        : static_cast<size_t>(R) * R;
      for (size_t rIt = 0; rIt < rayCount; ++rIt, ++rayCursor) {
        const HemicubeRay &ray = rays[rayCursor];
        // Parameter u maps to NDC -u (mirror); viewport is inset by (1,1), so
        // hemicube column x lands at framebuffer column R-x and row y at y+1.
        const int fbX = static_cast<int>(R) - ray.x;
        const int fbY = ray.y + 1;
        const CaptureRecord &rec = capture->at(static_cast<size_t>(fbX),
                                               static_cast<size_t>(fbY));
        if (rec.faceId < 0) {
          // background: sky transfer only
          const auto sh = shBasis(ray.direction);
          for (int k = 0; k < 9; ++k) {
            out->geom_->B[receiver][k] += ray.weight * sh[k];
          }
          continue;
        }
        if (!rec.frontFacing) {
          continue;  // first back-face hit absorbs; weight is not redistributed
        }
        const auto &face = mesh.faces[rec.faceId];
        const double bc[3] = {rec.bary0, rec.bary1, rec.bary2};
        for (size_t k = 0; k < 3; ++k) {
          const double w = ray.weight * std::max(0.0, bc[k]);
          G[receiver * n + face[k]] += w;
        }
      }
    }
  }

  // Numerical hygiene: clip tiny negative artifacts so G stays non-negative.
  // Back-face absorption and background weight are intentionally not
  // redistributed, so the G row sum plus background mass stays <= 1.
  for (size_t i = 0; i < n; ++i) {
    for (size_t j = 0; j < n; ++j) {
      double &g = G[i * n + j];
      if (!(g > 0.0)) {
        g = 0.0;
      }
    }
  }

  // -------------------------------------------------------------------------
  // Solve T per channel: T = rho * (B + G T), i.e. (I - rho G) T = rho B.
  // One full N-order factorization per channel (three total), reused for all
  // 9 SH columns; the inverse actions are stored for low-rank edits.
  // -------------------------------------------------------------------------
  out->T_.resize(n);
  size_t fullFactorizations = 0;
  for (int c = 0; c < 3; ++c) {
    std::vector<double> A(n * n, 0.0);
    for (size_t i = 0; i < n; ++i) {
      for (size_t j = 0; j < n; ++j) {
        A[i * n + j] = (i == j ? 1.0 : 0.0) - out->albedo_[i][c] * G[i * n + j];
      }
    }
    std::vector<double> inv;
    if (!invertMatrix(A, inv, n)) {
      throw std::invalid_argument("PrtTransferSoft: transfer system is singular");
    }
    ++fullFactorizations;
    out->minvStorage_[c] = inv;
    for (int k = 0; k < 9; ++k) {
      std::vector<double> rhs(n);
      for (size_t i = 0; i < n; ++i) {
        rhs[i] = out->albedo_[i][c] * out->geom_->B[i][k];
      }
      std::vector<double> sol;
      // multiply inv * rhs
      sol.assign(n, 0.0);
      for (size_t i = 0; i < n; ++i) {
        double s = 0.0;
        for (size_t j = 0; j < n; ++j) {
          s += inv[i * n + j] * rhs[j];
        }
        sol[i] = s;
      }
      for (size_t i = 0; i < n; ++i) {
        out->T_[i][k][c] = sol[i];
      }
    }
  }

  out->stats_ = {capturedViews, fullFactorizations, 0};
  return std::shared_ptr<const PrtTransferSoft>(std::move(out));
}

// ===========================================================================
// Read-only accessors
// ===========================================================================

size_t PrtTransferSoft::vertexCount() const {
  return geom_->mesh.vertices.size();
}

double PrtTransferSoft::coupling(size_t i, size_t j) const {
  const size_t n = vertexCount();
  if (i >= n || j >= n) {
    throw std::out_of_range("PrtTransferSoft::coupling index out of range");
  }
  return geom_->G[i * n + j];
}

std::array<double, 9> PrtTransferSoft::sky(size_t i) const {
  if (i >= vertexCount()) {
    throw std::out_of_range("PrtTransferSoft::sky index out of range");
  }
  return geom_->B[i];
}

std::array<glm::dvec3, 9> PrtTransferSoft::coefficients(size_t i) const {
  if (i >= vertexCount()) {
    throw std::out_of_range("PrtTransferSoft::coefficients index out of range");
  }
  return T_[i];
}

glm::dvec3 PrtTransferSoft::evaluate(size_t i,
                                     const std::array<glm::dvec3, 9> &environment) const {
  if (i >= vertexCount()) {
    throw std::out_of_range("PrtTransferSoft::evaluate index out of range");
  }
  glm::dvec3 color(0.0);
  for (int k = 0; k < 9; ++k) {
    color += T_[i][k] * environment[k];
  }
  return color;
}

PrtStats PrtTransferSoft::stats() const {
  return stats_;
}

// ===========================================================================
// Sparse albedo edit: Sherman-Morrison-Woodbury k-row low-rank correction
// ===========================================================================

std::shared_ptr<const PrtTransferSoft>
PrtTransferSoft::editAlbedos(const std::vector<std::pair<size_t, glm::dvec3>> &batch) const {
  const size_t n = vertexCount();

  // Validate the whole batch before touching anything; a rejected edit leaves
  // both resources and the caller state untouched.
  std::vector<size_t> edited;
  std::vector<glm::dvec3> newAlbedo;
  edited.reserve(batch.size());
  for (const auto &e : batch) {
    if (e.first >= n) {
      throw std::invalid_argument("PrtTransferSoft::editAlbedos: vertex index out of range");
    }
    if (!finiteVec(e.second)) {
      throw std::invalid_argument("PrtTransferSoft::editAlbedos: non-finite albedo");
    }
    for (int c = 0; c < 3; ++c) {
      if (e.second[c] < 0.0 || e.second[c] > 0.8) {
        throw std::invalid_argument("PrtTransferSoft::editAlbedos: albedo out of [0,0.8]");
      }
    }
    if (std::find(edited.begin(), edited.end(), e.first) == edited.end()) {
      edited.push_back(e.first);
      newAlbedo.push_back(e.second);
    } else {
      throw std::invalid_argument("PrtTransferSoft::editAlbedos: repeated vertex index");
    }
  }
  if (edited.size() > 4) {
    throw std::invalid_argument("PrtTransferSoft::editAlbedos: at most 4 distinct vertices");
  }

  auto out = std::shared_ptr<PrtTransferSoft>(new PrtTransferSoft());
  out->geom_ = geom_;  // immutable geometry/sky coupling is shared
  out->albedo_ = albedo_;
  for (int c = 0; c < 3; ++c) {
    out->minvStorage_[c] = minvStorage_[c];
  }
  out->T_ = T_;

  // Drop entries whose albedo did not actually change: they carry no rank.
  std::vector<size_t> rows;
  std::vector<glm::dvec3> rowsNew;
  for (size_t q = 0; q < edited.size(); ++q) {
    const size_t idx = edited[q];
    if (newAlbedo[q] != albedo_[idx]) {
      rows.push_back(idx);
      rowsNew.push_back(newAlbedo[q]);
    }
  }
  const size_t k = rows.size();

  // Empty or fully-redundant batches are legal and do no work.
  if (k == 0) {
    out->stats_ = {0, 0, 0};
    return std::shared_ptr<const PrtTransferSoft>(std::move(out));
  }

  const double *G = geom_->G.data();

  // Per channel: M(rho) = I - diag(rho) G. The edit changes rows in S by
  // delta, M' = M + U V^T with U = E (selector columns), V rows = -delta G.
  // Inverse action updated with one k-order Woodbury solve; all N vertices
  // pick up multiple-bounce changes because the inverse action is applied to
  // every row when rebuilding the 9 SH columns.
  // A k-row change is a rank-k correction of the transfer matrix. The rank is
  // the number of distinct vertices whose albedo actually changed; each active
  // channel only factorizes the small k-order Woodbury system below.
  const size_t updateRank = k;
  for (int c = 0; c < 3; ++c) {
    std::vector<double> delta(k, 0.0);
    bool channelActive = false;
    for (size_t q = 0; q < k; ++q) {
      const double oldRho = albedo_[rows[q]][c];
      const double newRho = rowsNew[q][c];
      delta[q] = newRho - oldRho;
      if (delta[q] != 0.0) {
        channelActive = true;
      }
    }
    if (!channelActive) {
      continue;
    }

    const std::vector<double> &minv = minvStorage_[c];

    // V^T (k x N): V[q][j] = -delta[q] * G[row_q][j]
    std::vector<double> Vt(k * n, 0.0);
    for (size_t q = 0; q < k; ++q) {
      for (size_t j = 0; j < n; ++j) {
        Vt[q * n + j] = -delta[q] * G[rows[q] * n + j];
      }
    }
    // Woodbury core: C = I_k + V^T Minv U, with U selecting the edited rows.
    std::vector<double> core(k * k, 0.0);
    for (size_t q = 0; q < k; ++q) {
      for (size_t p = 0; p < k; ++p) {
        double s = (q == p ? 1.0 : 0.0);
        for (size_t j = 0; j < n; ++j) {
          s += Vt[q * n + j] * minv[j * n + rows[p]];
        }
        core[q * k + p] = s;
      }
    }
    std::vector<double> coreInv;
    if (!invertMatrix(core, coreInv, k)) {
      throw std::invalid_argument("PrtTransferSoft::editAlbedos: rank update singular");
    }

    // New inverse action Minv' = Minv - Minv U C^-1 V^T Minv.
    std::vector<double> newInv = minv;
    // temp = Minv U (N x k)
    std::vector<double> mu(n * k, 0.0);
    for (size_t i = 0; i < n; ++i) {
      for (size_t p = 0; p < k; ++p) {
        mu[i * k + p] = minv[i * n + rows[p]];
      }
    }
    // left = Minv U C^-1 (N x k)
    std::vector<double> left(n * k, 0.0);
    for (size_t i = 0; i < n; ++i) {
      for (size_t q = 0; q < k; ++q) {
        double s = 0.0;
        for (size_t p = 0; p < k; ++p) {
          s += mu[i * k + p] * coreInv[p * k + q];
        }
        left[i * k + q] = s;
      }
    }
    // right = V^T Minv (k x N)
    std::vector<double> right(k * n, 0.0);
    for (size_t q = 0; q < k; ++q) {
      for (size_t j = 0; j < n; ++j) {
        double s = 0.0;
        for (size_t t = 0; t < n; ++t) {
          s += Vt[q * n + t] * minv[t * n + j];
        }
        right[q * n + j] = s;
      }
    }
    for (size_t i = 0; i < n; ++i) {
      for (size_t j = 0; j < n; ++j) {
        double correction = 0.0;
        for (size_t q = 0; q < k; ++q) {
          correction += left[i * k + q] * right[q * n + j];
        }
        newInv[i * n + j] -= correction;
      }
    }
    out->minvStorage_[c] = std::move(newInv);

    for (size_t q = 0; q < k; ++q) {
      out->albedo_[rows[q]][c] = rowsNew[q][c];
    }
  }

  // Rebuild all 9 SH columns with the updated inverse actions: every vertex
  // (not only the edited ones) reflects the multiple-bounce response change.
  for (int c = 0; c < 3; ++c) {
    const std::vector<double> &inv = out->minvStorage_[c];
    for (int kk = 0; kk < 9; ++kk) {
      std::vector<double> rhs(n);
      for (size_t i = 0; i < n; ++i) {
        rhs[i] = out->albedo_[i][c] * geom_->B[i][kk];
      }
      for (size_t i = 0; i < n; ++i) {
        double s = 0.0;
        for (size_t j = 0; j < n; ++j) {
          s += inv[i * n + j] * rhs[j];
        }
        out->T_[i][kk][c] = s;
      }
    }
  }

  out->stats_ = {0, 0, updateRank};
  return std::shared_ptr<const PrtTransferSoft>(std::move(out));
}

// ===========================================================================
// Drawing through the production software pipeline
// ===========================================================================

void PrtTransferSoft::draw(RendererSoft &renderer, const glm::mat4 &worldToClip,
                           const std::array<glm::dvec3, 9> &environment) const {
  if (!finiteMat4(worldToClip)) {
    throw std::invalid_argument("PrtTransferSoft::draw: non-finite worldToClip");
  }
  const size_t n = vertexCount();
  const auto &mesh = geom_->mesh;

  RendererSoft::PrtPipelineGuard guard(renderer);

  // Match the draw shader's padded GLM attribute layout exactly.
  using DrawVertex = ShaderPrt::Draw::ShaderAttributes;
  std::vector<DrawVertex> verts;
  verts.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    const glm::dvec3 colorD = evaluate(i, environment);  // signed, not clamped
    const glm::dvec3 &p = mesh.vertices[i].position;
    DrawVertex dv;
    dv.a_position = glm::vec3(static_cast<float>(p.x),
                              static_cast<float>(p.y),
                              static_cast<float>(p.z));
    dv.a_color = glm::vec3(static_cast<float>(colorD.r),
                           static_cast<float>(colorD.g),
                           static_cast<float>(colorD.b));
    verts.push_back(dv);
  }
  std::vector<int32_t> indices;
  indices.reserve(mesh.faces.size() * 3);
  for (const auto &f : mesh.faces) {
    for (size_t k = 0; k < 3; ++k) {
      indices.push_back(static_cast<int32_t>(f[k]));
    }
  }

  auto program = std::make_shared<ShaderProgramSoft>();
  program->SetShaders(std::make_shared<ShaderPrt::Draw::VS>(),
                      std::make_shared<ShaderPrt::Draw::FS>());
  std::shared_ptr<ShaderProgram> programBind = program;
  renderer.setShaderProgram(programBind);

  VertexArray va{};
  va.vertexesDesc = {{sizeof(DrawVertex) / sizeof(float), sizeof(DrawVertex), 0}};
  va.vertexesBuffer = reinterpret_cast<uint8_t *>(verts.data());
  va.vertexesBufferLength = verts.size() * sizeof(DrawVertex);
  va.indexBuffer = indices.data();
  va.indexBufferLength = indices.size() * sizeof(int32_t);
  auto vao = renderer.createVertexArrayObject(va);
  std::shared_ptr<VertexArrayObject> vaoBind = vao;
  renderer.setVertexArrayObject(vaoBind);

  RenderStates states{};
  states.blend = false;
  states.depthTest = true;
  states.depthMask = true;
  states.depthFunc = DepthFunc_LESS;
  states.cullFace = false;
  states.primitiveType = Primitive_TRIANGLE;
  states.polygonMode = PolygonMode_FILL;
  auto pipeline = renderer.createPipelineStates(states);
  std::shared_ptr<PipelineStates> pipelineBind = pipeline;
  renderer.setPipelineStates(pipelineBind);

  // Bind the MVP into the program's uniform storage; rasterization clones
  // inherit it. The current framebuffer/pass is left untouched (no clear).
  auto loc = program->getUniformLocation("u_mvp");
  program->bindUniformBlockBuffer(const_cast<float *>(&worldToClip[0][0]),
                                  sizeof(glm::mat4), loc);

  // Draw into the renderer's CURRENT render pass/attachments without clearing.
  renderer.draw();
}

}  // namespace SoftGL
