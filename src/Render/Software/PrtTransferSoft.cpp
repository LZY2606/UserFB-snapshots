#include "Render/Software/PrtTransferSoft.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstdio>
#include <mutex>
#include <stdexcept>

#include "Render/Software/FramebufferSoft.h"
#include "Viewer/Shader/Software/PrtSoft.h"
#include "Render/Software/ShaderProgramSoft.h"
#include "Render/Software/TextureSoft.h"
#include "Render/Software/VertexSoft.h"

namespace SoftGL {

namespace {

constexpr size_t kNoFace = static_cast<size_t>(-1);

inline void prtShBasis(const glm::dvec3 &d, double out[9]) {
  out[0] = 0.28209479177387814;
  out[1] = 0.4886025119029199 * d.y;
  out[2] = 0.4886025119029199 * d.z;
  out[3] = 0.4886025119029199 * d.x;
  out[4] = 1.0925484305920792 * d.x * d.y;
  out[5] = 1.0925484305920792 * d.y * d.z;
  out[6] = 0.31539156525252005 * (3.0 * d.z * d.z - 1.0);
  out[7] = 1.0925484305920792 * d.x * d.z;
  out[8] = 0.5462742152960396 * (d.x * d.x - d.y * d.y);
}

inline bool prtFinite3(const glm::dvec3 &v) {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

// Dense partial-pivot solve for one right-hand side. `a` (row-major n x n) is
// destroyed.
bool prtSolveInPlace(std::vector<double> &a, size_t n, double *b) {
  for (size_t col = 0; col < n; col++) {
    size_t piv = col;
    double best = std::abs(a[col * n + col]);
    for (size_t r = col + 1; r < n; r++) {
      double v = std::abs(a[r * n + col]);
      if (v > best) {
        best = v;
        piv = r;
      }
    }
    if (!(best > 1e-14)) return false;
    if (piv != col) {
      for (size_t c = col; c < n; c++) std::swap(a[col * n + c], a[piv * n + c]);
      std::swap(b[col], b[piv]);
    }
    const double inv = 1.0 / a[col * n + col];
    for (size_t r = col + 1; r < n; r++) {
      const double f = a[r * n + col] * inv;
      if (f == 0.0) continue;
      a[r * n + col] = 0.0;
      for (size_t c = col + 1; c < n; c++) a[r * n + c] -= f * a[col * n + c];
      b[r] -= f * b[col];
    }
  }
  for (size_t r = n; r-- > 0;) {
    double v = b[r];
    for (size_t c = r + 1; c < n; c++) v -= a[r * n + c] * b[c];
    b[r] = v / a[r * n + r];
  }
  return true;
}

// Gauss-Jordan inverse of a dense n x n matrix (row-major).
bool prtInvert(std::vector<double> &a, size_t n) {
  std::vector<double> inv(n * n, 0.0);
  for (size_t i = 0; i < n; i++) inv[i * n + i] = 1.0;
  for (size_t col = 0; col < n; col++) {
    size_t piv = col;
    double best = std::abs(a[col * n + col]);
    for (size_t r = col + 1; r < n; r++) {
      double v = std::abs(a[r * n + col]);
      if (v > best) {
        best = v;
        piv = r;
      }
    }
    if (!(best > 1e-13)) return false;
    if (piv != col) {
      for (size_t c = 0; c < n; c++) std::swap(a[col * n + c], a[piv * n + c]);
      for (size_t c = 0; c < n; c++) std::swap(inv[col * n + c], inv[piv * n + c]);
    }
    const double invPivot = 1.0 / a[col * n + col];
    for (size_t c = 0; c < n; c++) {
      a[col * n + c] *= invPivot;
      inv[col * n + c] *= invPivot;
    }
    for (size_t r = 0; r < n; r++) {
      if (r == col) continue;
      const double f = a[r * n + col];
      if (f == 0.0) continue;
      for (size_t c = 0; c < n; c++) {
        a[r * n + c] -= f * a[col * n + c];
        inv[r * n + c] -= f * inv[col * n + c];
      }
    }
  }
  a.swap(inv);
  return true;
}

void prtValidateMesh(const PrtMeshSoft &mesh, const PrtBakeSettings &settings) {
  const unsigned r = settings.resolution;
  if (r < 4 || r > 64 || (r % 2) != 0) throw std::invalid_argument("prt: resolution");
  if (!std::isfinite(settings.offset) || !(settings.offset > 0.0)) throw std::invalid_argument("prt: offset");
  if (!std::isfinite(settings.farDistance) || !(settings.farDistance > 0.0)) {
    throw std::invalid_argument("prt: farDistance");
  }

  const size_t n = mesh.vertices.size();
  if (n < 1 || n > 128) throw std::invalid_argument("prt: vertex count");

  for (size_t i = 0; i < n; i++) {
    const PrtVertexSoft &v = mesh.vertices[i];
    if (!prtFinite3(v.position) || !prtFinite3(v.normal) || !prtFinite3(v.albedo)) {
      throw std::invalid_argument("prt: non-finite vertex");
    }
    if (!(glm::length(v.normal) > 0.0)) throw std::invalid_argument("prt: zero normal");
    if (v.albedo.x < 0.0 || v.albedo.x > 0.8 || v.albedo.y < 0.0 || v.albedo.y > 0.8 ||
        v.albedo.z < 0.0 || v.albedo.z > 0.8) {
      throw std::invalid_argument("prt: albedo range");
    }
  }

  double maxDist = 0.0;
  for (size_t i = 0; i < n; i++) {
    for (size_t j = i + 1; j < n; j++) {
      maxDist = std::max(maxDist, glm::length(mesh.vertices[i].position - mesh.vertices[j].position));
    }
  }
  if (!(settings.farDistance > maxDist + 2.0 * settings.offset)) {
    throw std::invalid_argument("prt: farDistance too small");
  }

  for (const auto &face : mesh.faces) {
    if (face[0] >= n || face[1] >= n || face[2] >= n) throw std::invalid_argument("prt: face index");
    if (face[0] == face[1] || face[1] == face[2] || face[0] == face[2]) {
      throw std::invalid_argument("prt: duplicate corner");
    }
    glm::dvec3 e0 = mesh.vertices[face[1]].position - mesh.vertices[face[0]].position;
    glm::dvec3 e1 = mesh.vertices[face[2]].position - mesh.vertices[face[0]].position;
    double area = glm::length(glm::cross(e0, e1));
    if (!(area > 1e-14) || !std::isfinite(area)) throw std::invalid_argument("prt: degenerate face");
  }
}

}  // namespace

// ---------------------------------------------------------------------------
// Accessors
// ---------------------------------------------------------------------------
double PrtTransferSoft::coupling(size_t i, size_t j) const {
  if (!transport_ || i >= vertexCount_ || j >= vertexCount_) throw std::out_of_range("prt: coupling");
  return transport_->coupling[i * vertexCount_ + j];
}

std::array<double, 9> PrtTransferSoft::sky(size_t i) const {
  if (!transport_ || i >= vertexCount_) throw std::out_of_range("prt: sky");
  std::array<double, 9> out{};
  for (size_t k = 0; k < 9; k++) out[k] = transport_->sky[i * 9 + k];
  return out;
}

std::array<glm::dvec3, 9> PrtTransferSoft::coefficients(size_t i) const {
  if (i >= vertexCount_) throw std::out_of_range("prt: coefficients");
  std::array<glm::dvec3, 9> out{};
  for (size_t k = 0; k < 9; k++) out[k] = response_[k * vertexCount_ + i];
  return out;
}

glm::dvec3 PrtTransferSoft::evaluate(size_t i, const std::array<glm::dvec3, 9> &environment) const {
  if (i >= vertexCount_) throw std::out_of_range("prt: evaluate");
  glm::dvec3 sum(0.0);
  for (size_t k = 0; k < 9; k++) sum += response_[k * vertexCount_ + i] * environment[k];
  return sum;
}

// ---------------------------------------------------------------------------
// Dense solve: M = I - diag(rho_c) G for each channel, then
// T_k = M^{-1} (rho_c * B_k). The per-channel inverse is retained so albedo
// edits can use a rank-k update.
// ---------------------------------------------------------------------------
void PrtTransferSoft::factorize(const Transport &t, std::vector<glm::dvec3> albedos, size_t fullFactorizations) {
  const size_t n = t.vertexCount;
  std::array<std::vector<double>, 3> inverses;
  std::vector<glm::dvec3> response(9 * n, glm::dvec3(0.0));

  for (int ch = 0; ch < 3; ch++) {
    std::vector<double> m(n * n);
    for (size_t i = 0; i < n; i++) {
      for (size_t j = 0; j < n; j++) {
        m[i * n + j] = (i == j ? 1.0 : 0.0) - albedos[i][ch] * t.coupling[i * n + j];
      }
    }
    if (!prtInvert(m, n)) throw std::runtime_error("prt: singular transport");
    inverses[ch] = std::move(m);
  }

  for (int ch = 0; ch < 3; ch++) {
    const auto &inv = inverses[ch];
    std::vector<double> src(n);
    for (size_t k = 0; k < 9; k++) {
      for (size_t i = 0; i < n; i++) src[i] = albedos[i][ch] * t.sky[i * 9 + k];
      for (size_t i = 0; i < n; i++) {
        double v = 0.0;
        for (size_t j = 0; j < n; j++) v += inv[i * n + j] * src[j];
        response[k * n + i][ch] = v;
      }
    }
  }

  albedo_ = std::move(albedos);
  response_ = std::move(response);
  inverse_ = std::move(inverses);
  vertexCount_ = n;
  transport_ = std::make_shared<const Transport>(t);
  stats_ = PrtWorkStats{};
  stats_.full_factorizations = fullFactorizations;
}

// ---------------------------------------------------------------------------
// Bake
// ---------------------------------------------------------------------------
std::shared_ptr<const PrtTransferSoft> PrtTransferSoft::bake(RendererSoft &renderer,
                                                             const PrtMeshSoft &mesh,
                                                             const PrtBakeSettings &settings) {
  prtValidateMesh(mesh, settings);

  const size_t n = mesh.vertices.size();
  const size_t faceCount = mesh.faces.size();
  const unsigned r = settings.resolution;

  std::vector<glm::dvec3> normals(n);
  for (size_t i = 0; i < n; i++) normals[i] = glm::normalize(mesh.vertices[i].normal);

  const bool savedEarlyZ = renderer.earlyZEnabled();
  RendererSoft::SavedState saved = renderer.saveState();

  TextureDesc colorDesc;
  colorDesc.width = (int) r;
  colorDesc.height = (int) r;
  colorDesc.format = TextureFormat_RGBA8;
  colorDesc.usage = TextureUsage_AttachmentColor;
  auto colorTex = renderer.createTexture(colorDesc);
  colorTex->initImageData();

  TextureDesc depthDesc = colorDesc;
  depthDesc.format = TextureFormat_FLOAT32;
  depthDesc.usage = TextureUsage_AttachmentDepth;
  auto depthTex = renderer.createTexture(depthDesc);
  depthTex->initImageData();

  std::shared_ptr<FrameBuffer> fbo = renderer.createFrameBuffer(true);
  fbo->setColorAttachment(colorTex, 0);
  fbo->setDepthAttachment(depthTex);

  // One vertex per face corner; `face` is the source face index (read back by
  // the baker-private polygon assembly path). The record is the shader's own
  // attribute struct so aligned GLM layouts match the stride exactly.
  using GeoVertex = PrtGeometryShader::ShaderAttributes;
  std::vector<GeoVertex> verts;
  verts.reserve(faceCount * 3);
  std::vector<int32_t> indices;
  indices.reserve(faceCount * 3);
  for (size_t f = 0; f < faceCount; f++) {
    for (int c = 0; c < 3; c++) {
      const PrtVertexSoft &v = mesh.vertices[mesh.faces[f][c]];
      GeoVertex gv{};
      gv.face = (float) f;
      gv.position = glm::vec3((float) v.position.x, (float) v.position.y, (float) v.position.z);
      gv.normal = glm::vec3((float) normals[mesh.faces[f][c]].x, (float) normals[mesh.faces[f][c]].y,
                            (float) normals[mesh.faces[f][c]].z);
      verts.push_back(gv);
      indices.push_back((int32_t) indices.size());
    }
  }

  // Per-receiver index buffer: faces containing vertex i are dropped from the
  // geometry so the capture's depth pass sees through them (the contract
  // excludes those faces rather than occluding with them).
  std::vector<std::vector<int32_t>> indicesPerVertex(n);
  for (size_t i = 0; i < n; i++) {
    auto &idx = indicesPerVertex[i];
    idx.reserve(indices.size());
    for (size_t f = 0; f < faceCount; f++) {
      const auto &face = mesh.faces[f];
      if (face[0] == i || face[1] == i || face[2] == i) continue;
      for (int c = 0; c < 3; c++) idx.push_back((int32_t) (f * 3 + c));
    }
  }

  auto makeGeoVao = [&](size_t receiver) {
    VertexArray va;
    VertexAttributeDesc desc{};
    desc.size = sizeof(GeoVertex);
    desc.stride = sizeof(GeoVertex);
    desc.offset = 0;
    va.vertexesDesc = {desc};
    va.vertexesBuffer = reinterpret_cast<uint8_t *>(verts.data());
    va.vertexesBufferLength = verts.size() * sizeof(GeoVertex);
    va.indexBuffer = indicesPerVertex[receiver].data();
    va.indexBufferLength = indicesPerVertex[receiver].size() * sizeof(int32_t);
    auto vao = renderer.createVertexArrayObject(va);
    auto *soft = dynamic_cast<VertexArrayObjectSoft *>(vao.get());
    if (soft) soft->prtFaceAttribute = true;
    return vao;
  };

  auto programSoft = std::make_shared<ShaderProgramSoft>();
  programSoft->SetShaders(std::make_shared<PrtCaptureVS>(), std::make_shared<PrtCaptureFS>());
  std::shared_ptr<ShaderProgram> program = programSoft;

  RenderStates states;
  states.depthTest = true;
  states.depthMask = true;
  states.depthFunc = DepthFunc_LESS;
  states.cullFace = false;
  states.blend = false;
  states.primitiveType = Primitive_TRIANGLE;
  states.polygonMode = PolygonMode_FILL;
  auto pipeline = renderer.createPipelineStates(states);
  // Capture runs without early-z so every candidate reaches the hook; the
  // reducer below picks the same depth winner.
  renderer.setEnableEarlyZ(false);

  struct Hit {
    float depth = 0.f;
    size_t face = kNoFace;
    glm::dvec3 bary{0.0};
    bool valid = false;
  };

  const double nearD = settings.offset / 4.0;
  const double farD = settings.farDistance;

  auto projection = [&]() {
    // Depth range [0, 1] (the software renderer clamps to this), so the near
    // plane maps to 0 and the far plane to 1.
    glm::mat4 p(0.0f);
    p[0][0] = 1.f;  // 90 degree field of view
    p[1][1] = 1.f;
    p[2][2] = (float) (-farD / (farD - nearD));
    p[2][3] = -1.f;
    p[3][2] = (float) (-farD * nearD / (farD - nearD));
    return p;
  };

  // View looking along +F, with the given right/up axes. Depth grows with
  // distance: near -> 0, far -> 1.
  auto viewMatrix = [](const glm::dvec3 &eye, const glm::dvec3 &right, const glm::dvec3 &up,
                       const glm::dvec3 &F) {
    glm::dvec3 zAxis = -glm::normalize(F);
    glm::mat4 m(0.0);
    m[0][0] = (float) right.x;
    m[0][1] = (float) right.y;
    m[0][2] = (float) right.z;
    m[1][0] = (float) up.x;
    m[1][1] = (float) up.y;
    m[1][2] = (float) up.z;
    m[2][0] = (float) zAxis.x;
    m[2][1] = (float) zAxis.y;
    m[2][2] = (float) zAxis.z;
    m[3][0] = (float) -glm::dot(right, eye);
    m[3][1] = (float) -glm::dot(up, eye);
    m[3][2] = (float) -glm::dot(zAxis, eye);
    m[3][3] = 1.f;
    return m;
  };

  // Capture all fragments of one view; keeps every candidate so the reducer
  // can resolve ties by original face index independently of ordering.
  struct Record {
    int x, y;
    float depth;
    size_t face;
    glm::dvec3 bary;
  };

  auto captureView = [&](size_t receiver, const glm::dvec3 &origin, const glm::dvec3 &F,
                         const glm::dvec3 &right, const glm::dvec3 &up, std::vector<Hit> &out) {
    glm::mat4 mvp = projection() * viewMatrix(origin, right, up, F);
    glm::mat4 mvpF = mvp;
    programSoft->bindUniformBlockBuffer((void *) &mvpF, sizeof(mvpF), 0);

    ClearStates clear;
    clear.depthFlag = true;
    clear.clearDepth = 1.f;
    renderer.beginRenderPass(fbo, clear);
    renderer.setViewPort(0, 0, (int) r, (int) r);
    auto vao = makeGeoVao(receiver);
    renderer.setVertexArrayObject(vao);
    renderer.setShaderProgram(program);
    renderer.setPipelineStates(pipeline);

    std::vector<Record> records;
    std::mutex recordMutex;
    const char *dumpEnv = std::getenv("PRT_DUMP");
    static int dumpCount = 0;
    renderer.setPrtCapture([&](int x, int y, float depth, const PrtFragmentInfo &info) {
      if (x < 0 || y < 0 || x >= (int) r || y >= (int) r) return;
      std::lock_guard<std::mutex> lock(recordMutex);
      records.push_back(Record{x, y, depth, info.face, info.bary});
    });
    renderer.draw();
    renderer.clearPrtCapture();
    if (dumpEnv && dumpCount < 40) {
      dumpCount++;
      for (auto &rec : records) {
        std::fprintf(stderr, "DUMP rec x=%d y=%d depth=%.5f face=%zu bary=%.4f %.4f %.4f\n",
                     rec.x, rec.y, rec.depth, rec.face, rec.bary.x, rec.bary.y, rec.bary.z);
      }
    }

    out.assign((size_t) r * r, Hit{});
    for (const Record &rec : records) {
      Hit &hit = out[(size_t) rec.y * r + rec.x];
      // Nearer wins; equal depths resolve to the smaller original face, as
      // specified by the contract.
      if (!hit.valid || rec.depth < hit.depth ||
          (rec.depth == hit.depth && rec.face < hit.face)) {
        hit.valid = true;
        hit.depth = rec.depth;
        hit.face = rec.face;
        hit.bary = rec.bary;
      }
    }
  };

  std::vector<double> coupling(n * n, 0.0);
  std::vector<double> sky(n * 9, 0.0);
  size_t capturedViews = 0;

  for (size_t i = 0; i < n; i++) {
    const glm::dvec3 N = normals[i];
    const glm::dvec3 origin = mesh.vertices[i].position + settings.offset * N;

    const glm::dvec3 A = std::abs(N.y) < 0.9 ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0);
    const glm::dvec3 T = glm::normalize(glm::cross(A, N));
    const glm::dvec3 B = glm::cross(N, T);

    struct View {
      glm::dvec3 F, right, up;
      bool front;
    };
    // Front: F=N, right=T, up=B. Sides: right=N x F, up=N.
    const View views[5] = {
        {N, T, B, true},
        {T, glm::cross(N, T), N, false},
        {-T, glm::cross(N, -T), N, false},
        {B, glm::cross(N, B), N, false},
        {-B, glm::cross(N, -B), N, false},
    };

    std::array<std::vector<Hit>, 5> viewHits;
    std::array<std::vector<double>, 5> viewWeights;
    std::array<std::vector<glm::dvec3>, 5> viewDirs;

    for (int vi = 0; vi < 5; vi++) {
      const View &view = views[vi];
      captureView(i, origin, view.F, view.right, view.up, viewHits[vi]);
      capturedViews++;

      auto &wts = viewWeights[vi];
      auto &dirs = viewDirs[vi];
      wts.assign((size_t) r * r, 0.0);
      dirs.assign((size_t) r * r, glm::dvec3(0.0));
      for (unsigned y = 0; y < r; y++) {
        if (!view.front && y < r / 2) continue;
        for (unsigned x = 0; x < r; x++) {
          const double u = (2.0 * (double) x + 1.0) / (double) r - 1.0;
          const double v = (2.0 * (double) y + 1.0) / (double) r - 1.0;
          if (view.front) {
            dirs[(size_t) y * r + x] = glm::normalize(view.F + u * view.right + v * view.up);
            wts[(size_t) y * r + x] =
                4.0 / ((double) r * (double) r * M_PI * std::pow(1.0 + u * u + v * v, 2.0));
          } else {
            const double z = v;
            dirs[(size_t) y * r + x] = glm::normalize(view.F + u * view.right + z * N);
            double w = 4.0 * z / ((double) r * (double) r * M_PI * std::pow(1.0 + u * u + z * z, 2.0));
            wts[(size_t) y * r + x] = std::max(0.0, w);
          }
        }
      }
    }

    // The five views for this vertex are normalized together.
    double total = 0.0;
    for (auto &wts : viewWeights) {
      for (double w : wts) total += w;
    }
    if (!(total > 0.0)) total = 1.0;

    for (int vi = 0; vi < 5; vi++) {
      const auto &wts = viewWeights[vi];
      const auto &dirs = viewDirs[vi];
      const auto &hitsV = viewHits[vi];
      for (size_t p = 0; p < wts.size(); p++) {
        const double w = wts[p] / total;
        if (!(w > 0.0)) continue;
        const Hit &hit = hitsV[p];
        if (!hit.valid || hit.face == kNoFace) {
          double sh[9];
          prtShBasis(dirs[p], sh);
          for (size_t k = 0; k < 9; k++) sky[i * 9 + k] += w * sh[k];
          continue;
        }
        const auto &face = mesh.faces[hit.face];

        const glm::dvec3 p0 = mesh.vertices[face[0]].position;
        const glm::dvec3 p1 = mesh.vertices[face[1]].position;
        const glm::dvec3 p2 = mesh.vertices[face[2]].position;
        const glm::dvec3 faceNormal = glm::cross(p1 - p0, p2 - p0);
        // A front face is hit from outside: its winding normal opposes the ray.
        bool dbgfront = glm::dot(faceNormal, dirs[p]) < 0.0;
        if (!dbgfront) continue;  // back face absorbs

        for (int c = 0; c < 3; c++) {
          const double bw = hit.bary[c] * w;
          if (bw > 0.0) coupling[i * n + face[c]] += bw;
        }
        if (i == 6) { static int c6=0; if(c6<6){c6++; fprintf(stderr,"bake6 p=%zu face=%zu bary=%.3f %.3f %.3f dir=%.3f %.3f %.3f\n",p,hit.face,hit.bary.x,hit.bary.y,hit.bary.z,dirs[p].x,dirs[p].y,dirs[p].z);} }
      }
    }
  }

  renderer.setEnableEarlyZ(savedEarlyZ);
  renderer.restoreState(saved);

  Transport transport;
  transport.vertexCount = n;
  transport.coupling = std::move(coupling);
  transport.sky = std::move(sky);
  transport.positions.resize(n);
  transport.normals = normals;
  for (size_t i = 0; i < n; i++) transport.positions[i] = mesh.vertices[i].position;
  transport.faces = mesh.faces;

  std::vector<glm::dvec3> albedos(n);
  for (size_t i = 0; i < n; i++) albedos[i] = mesh.vertices[i].albedo;

  auto out = std::shared_ptr<PrtTransferSoft>(new PrtTransferSoft());
  out->factorize(transport, albedos, 3);
  out->stats_.captured_views = capturedViews;
  out->faces_ = mesh.faces;
  return out;
}

// ---------------------------------------------------------------------------
// Edits: exact rank-k update of the response and of the retained inverse via
// the Woodbury identity, restricted to rows whose albedo really changed.
// ---------------------------------------------------------------------------
std::shared_ptr<const PrtTransferSoft> PrtTransferSoft::editAlbedos(
    const std::vector<std::pair<size_t, glm::dvec3>> &edits) const {
  if (edits.size() > 4) throw std::invalid_argument("prt: edit batch size");
  for (size_t a = 0; a < edits.size(); a++) {
    const size_t i = edits[a].first;
    const glm::dvec3 &rho = edits[a].second;
    if (i >= vertexCount_) throw std::invalid_argument("prt: edit row");
    if (!prtFinite3(rho)) throw std::invalid_argument("prt: edit albedo");
    if (rho.x < 0.0 || rho.x > 0.8 || rho.y < 0.0 || rho.y > 0.8 || rho.z < 0.0 || rho.z > 0.8) {
      throw std::invalid_argument("prt: edit albedo range");
    }
    for (size_t b = 0; b < a; b++) {
      if (edits[b].first == i) throw std::invalid_argument("prt: duplicate edit row");
    }
  }

  std::vector<size_t> rows;
  std::vector<glm::dvec3> newAlbedo = albedo_;
  for (const auto &e : edits) {
    const glm::dvec3 delta = e.second - albedo_[e.first];
    if (delta.x == 0.0 && delta.y == 0.0 && delta.z == 0.0) continue;
    rows.push_back(e.first);
    newAlbedo[e.first] = e.second;
  }

  auto out = std::shared_ptr<PrtTransferSoft>(new PrtTransferSoft());
  out->transport_ = transport_;
  out->vertexCount_ = vertexCount_;
  out->faces_ = faces_;
  out->albedo_ = newAlbedo;
  out->response_ = response_;
  out->inverse_ = inverse_;
  out->stats_ = PrtWorkStats{};
  out->stats_.update_rank = rows.size();

  if (rows.empty()) return out;

  const Transport &t = *transport_;
  const size_t n = vertexCount_;

  for (int ch = 0; ch < 3; ch++) {
    // Rows with a real change in this channel.
    std::vector<size_t> active;
    std::vector<double> delta;
    for (size_t i : rows) {
      double d = newAlbedo[i][ch] - albedo_[i][ch];
      if (d != 0.0) {
        active.push_back(i);
        delta.push_back(d);
      }
    }
    const size_t k = active.size();
    if (k == 0) continue;

    const std::vector<double> &ainv = inverse_[ch];

    // P = A^{-1}[:, S]  (N x k)
    std::vector<double> P(n * k);
    for (size_t a = 0; a < k; a++) {
      for (size_t i = 0; i < n; i++) P[i * k + a] = ainv[i * n + active[a]];
    }
    // Q = V A^{-1} with V = G rows on S  (k x N)
    std::vector<double> Q(k * n);
    for (size_t a = 0; a < k; a++) {
      for (size_t j = 0; j < n; j++) {
        double v = 0.0;
        for (size_t i = 0; i < n; i++) v += t.coupling[active[a] * n + i] * ainv[i * n + j];
        Q[a * n + j] = v;
      }
    }
    // R = V P = G_{S,S} A^{-1} restricted  (k x k)
    std::vector<double> inner(k * k);
    for (size_t a = 0; a < k; a++) {
      for (size_t b = 0; b < k; b++) {
        double v = 0.0;
        for (size_t i = 0; i < n; i++) v += t.coupling[active[a] * n + i] * P[i * k + b];
        inner[a * k + b] = (a == b ? 1.0 / delta[a] : 0.0) - v;
      }
    }
    if (!prtInvert(inner, k)) throw std::runtime_error("prt: singular edit system");

    // Z = Inner^{-1} Q  (k x N); correction = P Z  (N x N)
    std::vector<double> Z(k * n, 0.0);
    for (size_t a = 0; a < k; a++) {
      for (size_t j = 0; j < n; j++) {
        double v = 0.0;
        for (size_t b = 0; b < k; b++) v += inner[a * k + b] * Q[b * n + j];
        Z[a * n + j] = v;
      }
    }
    for (size_t i = 0; i < n; i++) {
      for (size_t j = 0; j < n; j++) {
        double v = 0.0;
        for (size_t a = 0; a < k; a++) v += P[i * k + a] * Z[a * n + j];
        out->inverse_[ch][i * n + j] = ainv[i * n + j] + v;
      }
    }
  }

  // Response from the updated inverse: T_k = M^{-1} (rho * B_k).
  for (int ch = 0; ch < 3; ch++) {
    const auto &inv = out->inverse_[ch];
    std::vector<double> src(n);
    for (size_t k = 0; k < 9; k++) {
      for (size_t i = 0; i < n; i++) src[i] = out->albedo_[i][ch] * t.sky[i * 9 + k];
      for (size_t i = 0; i < n; i++) {
        double v = 0.0;
        for (size_t j = 0; j < n; j++) v += inv[i * n + j] * src[j];
        out->response_[k * n + i][ch] = v;
      }
    }
  }

  return out;
}

// ---------------------------------------------------------------------------
// Draw
// ---------------------------------------------------------------------------
void PrtTransferSoft::draw(RendererSoft &renderer, const glm::mat4 &worldToClip,
                           const std::array<glm::dvec3, 9> &environment) const {
  for (int row = 0; row < 4; row++) {
    for (int col = 0; col < 4; col++) {
      if (!std::isfinite(worldToClip[col][row])) throw std::invalid_argument("prt: worldToClip");
    }
  }

  RendererSoft::SavedState saved = renderer.saveState();
  const bool savedEarlyZ = renderer.earlyZEnabled();

  std::vector<glm::dvec3> colors(vertexCount_);
  for (size_t i = 0; i < vertexCount_; i++) colors[i] = evaluate(i, environment);

  using DrawVertex = PrtDrawShader::ShaderAttributes;
  std::vector<DrawVertex> verts;
  verts.reserve(faces_.size() * 3);
  std::vector<int32_t> indices;
  indices.reserve(faces_.size() * 3);
  for (size_t f = 0; f < faces_.size(); f++) {
    for (int c = 0; c < 3; c++) {
      const size_t i = faces_[f][c];
      DrawVertex dv{};
      dv.position = glm::vec3((float) transport_->positions[i].x, (float) transport_->positions[i].y,
                              (float) transport_->positions[i].z);
      dv.normal = glm::vec3((float) transport_->normals[i].x, (float) transport_->normals[i].y,
                            (float) transport_->normals[i].z);
      dv.radiance = glm::vec3((float) colors[i].x, (float) colors[i].y, (float) colors[i].z);
      verts.push_back(dv);
      indices.push_back((int32_t) indices.size());
    }
  }

  VertexArray va;
  VertexAttributeDesc desc{};
  desc.size = sizeof(DrawVertex);
  desc.stride = sizeof(DrawVertex);
  desc.offset = 0;
  va.vertexesDesc = {desc};
  va.vertexesBuffer = reinterpret_cast<uint8_t *>(verts.data());
  va.vertexesBufferLength = verts.size() * sizeof(DrawVertex);
  va.indexBuffer = indices.data();
  va.indexBufferLength = indices.size() * sizeof(int32_t);
  auto vao = renderer.createVertexArrayObject(va);

  auto programSoft = std::make_shared<ShaderProgramSoft>();
  programSoft->SetShaders(std::make_shared<PrtDrawVS>(), std::make_shared<PrtDrawFS>());
  std::shared_ptr<ShaderProgram> program = programSoft;
  glm::mat4 mvp = worldToClip;
  programSoft->bindUniformBlockBuffer((void *) &mvp, sizeof(mvp), 0);

  RenderStates states;
  states.depthTest = true;
  states.depthMask = true;
  states.depthFunc = DepthFunc_LESS;
  states.cullFace = false;
  states.blend = false;
  states.primitiveType = Primitive_TRIANGLE;
  states.polygonMode = PolygonMode_FILL;
  auto pipeline = renderer.createPipelineStates(states);

  renderer.setViewPort((int) saved.viewport.x, (int) saved.viewport.y, (int) saved.viewport.width,
                       (int) saved.viewport.height);
  renderer.setVertexArrayObject(vao);
  renderer.setShaderProgram(program);
  renderer.setPipelineStates(pipeline);
  renderer.draw();

  renderer.setEnableEarlyZ(savedEarlyZ);
  renderer.restoreState(saved);
}

}  // namespace SoftGL
