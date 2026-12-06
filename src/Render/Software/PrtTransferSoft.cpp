/*
 * SoftGLRender - nine-coefficient editable PRT for the software backend.
 *
 * The bake captures geometry coupling G and sky transfer B by driving the
 * real RendererSoft pipeline (world transform, frustum clipping, triangle
 * fill, perspective interpolation and the final depth winner). Per-pixel
 * original face id and float original-face barycentrics are recorded through
 * the bake-private raster listener; no byte-color encoding and no separate
 * ray tracer is used for the bake. The semi-cube grid, weights, SH order
 * and discrete transport equation follow task_support/prt_contract.md.
 */

#include "Render/Software/PrtTransferSoft.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <set>
#include <stdexcept>
#include <vector>

#include "Render/Software/RendererSoft.h"
#include "Render/Software/ShaderProgramSoft.h"
#include "Viewer/Shader/Software/PrtSoft.h"

namespace SoftGL {

namespace {

constexpr double PRT_PI = 3.141592653589793238462643383279502884;
constexpr int PRT_SH_COUNT = 9;
constexpr double PRT_ALBEDO_MAX = 0.8;

// ---------------------------------------------------------------------------
// Small dense double LU solver (partial pivoting), used for the three
// N-order bake factorizations and for the small k x k edit correction.
// ---------------------------------------------------------------------------

bool luFactor(std::vector<double> &a, std::vector<int> &piv, int n) {
  piv.assign(n, 0);
  for (int k = 0; k < n; ++k) {
    int p = k;
    double best = std::abs(a[static_cast<size_t>(k) * n + k]);
    for (int i = k + 1; i < n; ++i) {
      double v = std::abs(a[static_cast<size_t>(i) * n + k]);
      if (v > best) {
        best = v;
        p = i;
      }
    }
    if (best < 1e-300) {
      return false;
    }
    piv[k] = p;
    if (p != k) {
      for (int j = 0; j < n; ++j) {
        std::swap(a[static_cast<size_t>(k) * n + j], a[static_cast<size_t>(p) * n + j]);
      }
    }
    double diag = a[static_cast<size_t>(k) * n + k];
    for (int i = k + 1; i < n; ++i) {
      double &mik = a[static_cast<size_t>(i) * n + k];
      mik /= diag;
      for (int j = k + 1; j < n; ++j) {
        a[static_cast<size_t>(i) * n + j] -= mik * a[static_cast<size_t>(k) * n + j];
      }
    }
  }
  return true;
}

void luSolve(const std::vector<double> &lu, const std::vector<int> &piv,
             std::vector<double> &x, int n) {
  for (int k = 0; k < n; ++k) {
    if (piv[k] != k) {
      std::swap(x[k], x[piv[k]]);
    }
  }
  for (int i = 0; i < n; ++i) {
    double s = x[i];
    for (int k = 0; k < i; ++k) {
      s -= lu[static_cast<size_t>(i) * n + k] * x[k];
    }
    x[i] = s;
  }
  for (int i = n - 1; i >= 0; --i) {
    double s = x[i];
    for (int j = i + 1; j < n; ++j) {
      s -= lu[static_cast<size_t>(i) * n + j] * x[j];
    }
    x[i] = s / lu[static_cast<size_t>(i) * n + i];
  }
}

// Contract SH basis order (band index k).
void evalSh(const glm::dvec3 &d, double sh[PRT_SH_COUNT]) {
  const double x = d.x;
  const double y = d.y;
  const double z = d.z;
  sh[0] = 0.28209479177387814;
  sh[1] = 0.4886025119029199 * y;
  sh[2] = 0.4886025119029199 * z;
  sh[3] = 0.4886025119029199 * x;
  sh[4] = 1.0925484305920792 * x * y;
  sh[5] = 1.0925484305920792 * y * z;
  sh[6] = 0.31539156525252005 * (3.0 * z * z - 1.0);
  sh[7] = 1.0925484305920792 * x * z;
  sh[8] = 0.5462742152960396 * (x * x - y * y);
}

// One sampled pixel of one semi-cube view. du/dv are the grid coordinates
// along the view right/up axes (u,v for the front view; u,z for a side).
struct PixelSample {
  int x = 0;
  int y = 0;
  double du = 0.0;
  double dv = 0.0;
  double rawWeight = 0.0;
};

struct ViewGrid {
  std::vector<PixelSample> pixels;
};

// Builds the fixed 5-view R x R semi-cube sampling grid and the joint
// raw-weight sum used for the single global normalization.
std::array<ViewGrid, 5> buildViewGrids(unsigned R, double &rawWeightSum) {
  std::array<ViewGrid, 5> grids;
  const double Rd = static_cast<double>(R);

  // View 0: front face, full R x R.
  for (int y = 0; y < static_cast<int>(R); ++y) {
    for (int x = 0; x < static_cast<int>(R); ++x) {
      double u = (2.0 * x + 1.0) / Rd - 1.0;
      double v = (2.0 * y + 1.0) / Rd - 1.0;
      double w = 4.0 / (Rd * Rd * PRT_PI * std::pow(1.0 + u * u + v * v, 2.0));
      grids[0].pixels.push_back({x, y, u, v, w});
    }
  }

  // Views 1..4: four side faces, only the upper half rows y >= R/2
  // (z = (2y+1)/R - 1 > 0, i.e. the half facing the receiver normal).
  for (int v = 1; v < 5; ++v) {
    int yStart = static_cast<int>(R) / 2;
    for (int y = yStart; y < static_cast<int>(R); ++y) {
      double z = (2.0 * y + 1.0) / Rd - 1.0;
      for (int x = 0; x < static_cast<int>(R); ++x) {
        double u = (2.0 * x + 1.0) / Rd - 1.0;
        double w = 4.0 * z / (Rd * Rd * PRT_PI * std::pow(1.0 + u * u + z * z, 2.0));
        grids[v].pixels.push_back({x, y, u, z, w});
      }
    }
  }

  rawWeightSum = 0.0;
  for (const ViewGrid &g : grids) {
    for (const PixelSample &p : g.pixels) {
      rawWeightSum += p.rawWeight;
    }
  }
  return grids;
}

struct ViewAxes {
  glm::dvec3 f;   // view forward (camera +Z in the custom clip matrix)
  glm::dvec3 r;   // screen right
  glm::dvec3 u;   // screen up
};

std::array<ViewAxes, 5> buildViewAxes(const glm::dvec3 &n) {
  glm::dvec3 aux = (std::abs(n.y) < 0.9) ? glm::dvec3(0.0, 1.0, 0.0)
                                         : glm::dvec3(1.0, 0.0, 0.0);
  glm::dvec3 t = glm::normalize(glm::cross(aux, n));
  glm::dvec3 b = glm::cross(n, t);  // n x t

  std::array<ViewAxes, 5> axes;
  axes[0] = {n, t, b};  // front: F=N, right=T, up=B

  const glm::dvec3 sides[4] = {t, -t, b, -b};
  for (int v = 0; v < 4; ++v) {
    glm::dvec3 f = sides[v];
    glm::dvec3 right = glm::cross(n, f);  // N x F
    axes[v + 1] = {f, right, n};          // up = N
  }
  return axes;
}

// Pixel ray direction for a view/sample, exactly per contract formulas.
glm::dvec3 sampleDirection(const ViewAxes &ax, const PixelSample &p, int viewIndex) {
  glm::dvec3 d;
  if (viewIndex == 0) {
    d = ax.f + p.du * ax.r + p.dv * ax.u;  // N + u*T + v*B
  } else {
    d = ax.f + p.du * ax.r + p.dv * ax.u;  // F + u*right + z*N
  }
  return glm::normalize(d);
}

// Custom perspective matrix whose pixel-center rays match the semi-cube
// grid exactly: the world-to-camera view has rows (R, U, F) with camera
// coordinates q = (dot(P-O,R), dot(P-O,U), dot(P-O,F)); the projection keeps
// clip.xy = q.xy and clip.w = q.z, so ndc.xy = grid (du, dv). Depth is
// remapped so camera distance Z in [near, far] maps to renderer depth in
// [0, 1] with the production LESS depth test against the cleared far depth 1.
glm::mat4 makeCaptureViewClip(const glm::dvec3 &origin, const ViewAxes &ax,
                              double nearDistance, double farDistance) {
  // GLM matrices are column-major: the View columns are the transposed
  // camera basis rows, i.e. col0 = (R.x, U.x, F.x, 0), ...
  const glm::dvec3 &R = ax.r;
  const glm::dvec3 &U = ax.u;
  const glm::dvec3 &F = ax.f;
  glm::mat4 view(
      static_cast<float>(R.x), static_cast<float>(U.x), static_cast<float>(F.x), 0.0f,
      static_cast<float>(R.y), static_cast<float>(U.y), static_cast<float>(F.y), 0.0f,
      static_cast<float>(R.z), static_cast<float>(U.z), static_cast<float>(F.z), 0.0f,
      static_cast<float>(-glm::dot(R, origin)),
      static_cast<float>(-glm::dot(U, origin)),
      static_cast<float>(-glm::dot(F, origin)), 1.0f);

  const double alpha = farDistance / (farDistance - nearDistance);
  const double beta = -nearDistance * farDistance / (farDistance - nearDistance);
  // Column-major constructor: columns 0..3.
  glm::mat4 proj(
      1.0f, 0.0f, 0.0f, 0.0f,
      0.0f, 1.0f, 0.0f, 0.0f,
      0.0f, 0.0f, static_cast<float>(alpha), 1.0f,
      0.0f, 0.0f, static_cast<float>(beta), 0.0f);
  return proj * view;
}

// Restores every renderer binding touched by a PRT operation on scope exit.
struct BindingGuard {
  RendererSoft &renderer;
  SoftBindingSnapshot snapshot;
  explicit BindingGuard(RendererSoft &r) : renderer(r), snapshot(r.snapshotBindings()) {}
  ~BindingGuard() { renderer.restoreBindings(snapshot); }
  BindingGuard(const BindingGuard &) = delete;
  BindingGuard &operator=(const BindingGuard &) = delete;
};

// ---------------------------------------------------------------------------
// Bake-private capture shader: carries the original-face corner barycentric
// basis (1,0,0)/(0,1,0)/(0,0,1) as a perspective-interpolated varying, so
// the recorded varying at the depth winner is the float original-face
// barycentric even for clipped fan triangles.
// ---------------------------------------------------------------------------

namespace PrtCapture {

struct ShaderDefines {
};

struct ShaderAttributes {
  glm::vec3 a_position;
  glm::vec3 a_bc;
};

struct ShaderUniforms {
  glm::mat4 u_vp;
};

struct ShaderVaryings {
  glm::vec3 v_bc;
};

class CapShaderBase : public ShaderSoft {
 public:
  CREATE_SHADER_OVERRIDE

  std::vector<std::string> &getDefines() override {
    static std::vector<std::string> defines;
    return defines;
  }

  std::vector<UniformDesc> &getUniformsDesc() override {
    static std::vector<UniformDesc> desc = {
        {"u_vp", offsetof(ShaderUniforms, u_vp)},
    };
    return desc;
  }
};

class CapVS : public CapShaderBase {
 public:
  CREATE_SHADER_CLONE(CapVS)

  void shaderMain() override {
    gl->Position = u->u_vp * glm::vec4(a->a_position, 1.0f);
    gl->PointSize = 1.0f;
    v->v_bc = a->a_bc;
  }
};

class CapFS : public CapShaderBase {
 public:
  CREATE_SHADER_CLONE(CapFS)

  void shaderMain() override {
    gl->FragColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
  }
};

}  // namespace PrtCapture

struct CapRecord {
  bool has = false;
  int face = -1;
  float bc[3] = {0.0f, 0.0f, 0.0f};
  float depth = 0.0f;
  bool front = false;
};

// Collects the production depth-winner hits of one R x R view. Worker
// threads may call concurrently; slots are disjoint in the common case and
// the mutex plus deterministic (depth, face) resolution makes edge overlap
// follow the contract tie-break.
class CapCollector : public SoftRasterListener {
 public:
  void begin(int resolution) {
    std::lock_guard<std::mutex> lock(mutex_);
    R_ = resolution;
    grid_.assign(static_cast<size_t>(R_) * R_, CapRecord{});
  }

  void onRasterHit(const SoftRasterHit &hit) override {
    if (hit.x < 0 || hit.y < 0 || hit.x >= R_ || hit.y >= R_ ||
        hit.varyings == nullptr || hit.varyingFloatCount < 3) {
      return;
    }
    CapRecord rec;
    rec.has = true;
    rec.face = hit.tag;
    rec.front = hit.frontFacing;
    rec.depth = hit.depth;
    rec.bc[0] = hit.varyings[0];
    rec.bc[1] = hit.varyings[1];
    rec.bc[2] = hit.varyings[2];

    std::lock_guard<std::mutex> lock(mutex_);
    CapRecord &dst = grid_[static_cast<size_t>(hit.y) * R_ + hit.x];
    if (!dst.has || rec.depth < dst.depth - 1e-9f ||
        (std::abs(rec.depth - dst.depth) <= 1e-9f && rec.face < dst.face)) {
      dst = rec;
    }
  }

  const std::vector<CapRecord> &grid() const { return grid_; }

 private:
  std::mutex mutex_;
  int R_ = 0;
  std::vector<CapRecord> grid_;
};

bool finiteDVec3(const glm::dvec3 &v) {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

void validateBakeInput(const PrtMeshSoft &mesh, const PrtBakeSettings &settings) {
  const unsigned R = settings.resolution;
  if (R < 4 || R > 64 || (R & 1u) != 0) {
    throw std::invalid_argument("PrtBakeSettings.resolution must be an even integer in [4, 64]");
  }
  if (!std::isfinite(settings.offset) || settings.offset <= 0.0) {
    throw std::invalid_argument("PrtBakeSettings.offset must be finite and positive");
  }
  if (!std::isfinite(settings.farDistance)) {
    throw std::invalid_argument("PrtBakeSettings.farDistance must be finite");
  }

  const size_t n = mesh.vertices.size();
  if (n < 1 || n > 128) {
    throw std::invalid_argument("PrtMeshSoft.vertices size must be in [1, 128]");
  }

  double maxSpacing = 0.0;
  for (size_t i = 0; i < n; ++i) {
    const PrtVertexSoft &vi = mesh.vertices[i];
    if (!finiteDVec3(vi.position) || !finiteDVec3(vi.normal) || !finiteDVec3(vi.albedo)) {
      throw std::invalid_argument("PrtMeshSoft contains non-finite vertex data");
    }
    if (glm::length(vi.normal) <= 1e-12) {
      throw std::invalid_argument("PrtMeshSoft normals must be non-zero");
    }
    for (int c = 0; c < 3; ++c) {
      double a = c == 0 ? vi.albedo.x : (c == 1 ? vi.albedo.y : vi.albedo.z);
      if (a < 0.0 || a > PRT_ALBEDO_MAX) {
        throw std::invalid_argument("PrtMeshSoft albedo channels must be in [0, 0.8]");
      }
    }
    for (size_t j = i + 1; j < n; ++j) {
      maxSpacing = std::max(maxSpacing, glm::length(vi.position - mesh.vertices[j].position));
    }
  }

  if (!(settings.farDistance > maxSpacing + 2.0 * settings.offset)) {
    throw std::invalid_argument("PrtBakeSettings.farDistance must exceed max vertex spacing + 2*offset");
  }

  for (const std::array<size_t, 3> &f : mesh.faces) {
    if (f[0] >= n || f[1] >= n || f[2] >= n) {
      throw std::invalid_argument("PrtMeshSoft face index out of range");
    }
    if (f[0] == f[1] || f[0] == f[2] || f[1] == f[2]) {
      throw std::invalid_argument("PrtMeshSoft face has repeated corners");
    }
    const glm::dvec3 &p0 = mesh.vertices[f[0]].position;
    const glm::dvec3 &p1 = mesh.vertices[f[1]].position;
    const glm::dvec3 &p2 = mesh.vertices[f[2]].position;
    double area2 = glm::length(glm::cross(p1 - p0, p2 - p0));
    if (area2 <= 1e-12) {
      throw std::invalid_argument("PrtMeshSoft contains a degenerate face");
    }
  }
}

bool faceContainsVertex(const std::array<size_t, 3> &face, size_t vertex) {
  return face[0] == vertex || face[1] == vertex || face[2] == vertex;
}

// Winding normal of an original mesh face (right-hand rule over its stored
// corner order), i.e. the side the face defines as its front.
glm::dvec3 faceWindingNormal(const PrtMeshSoft &mesh, size_t faceIndex) {
  const std::array<size_t, 3> &f = mesh.faces[faceIndex];
  const glm::dvec3 &p0 = mesh.vertices[f[0]].position;
  const glm::dvec3 &p1 = mesh.vertices[f[1]].position;
  const glm::dvec3 &p2 = mesh.vertices[f[2]].position;
  return glm::normalize(glm::cross(p1 - p0, p2 - p0));
}

}  // namespace

// Solves A_c T[:,k,c] = rho_c * B[:,k] for all k and all RGB channels using
// one full N-order factorization per channel. Also stores the dense inverse
// A_c^-1 used by later rank-k edits.
void PrtTransferSoft::solveBakeCoefficients(PrtTransferSoft &res,
                                            size_t &fullFactorizations) {
  const int n = static_cast<int>(res.n_);
  res.coeff_.assign(res.n_, {});
  for (int c = 0; c < 3; ++c) {
    std::vector<double> A(static_cast<size_t>(n) * n, 0.0);
    for (int i = 0; i < n; ++i) {
      A[static_cast<size_t>(i) * n + i] = 1.0;
      double rho = c == 0 ? res.albedo_[i].x : (c == 1 ? res.albedo_[i].y : res.albedo_[i].z);
      for (int j = 0; j < n; ++j) {
        A[static_cast<size_t>(i) * n + j] -= rho * res.G_[static_cast<size_t>(i) * n + j];
      }
    }

    std::vector<int> piv;
    if (!luFactor(A, piv, n)) {
      throw std::runtime_error("PRT transport matrix factorization failed");
    }
    ++fullFactorizations;

    // Dense inverse per channel.
    std::vector<double> inv(static_cast<size_t>(n) * n, 0.0);
    for (int col = 0; col < n; ++col) {
      std::vector<double> rhs(n, 0.0);
      rhs[col] = 1.0;
      luSolve(A, piv, rhs, n);
      for (int i = 0; i < n; ++i) {
        inv[static_cast<size_t>(i) * n + col] = rhs[i];
      }
    }
    res.inv_[c] = std::move(inv);

    for (int k = 0; k < PRT_SH_COUNT; ++k) {
      std::vector<double> rhs(n, 0.0);
      for (int i = 0; i < n; ++i) {
        double rho = c == 0 ? res.albedo_[i].x : (c == 1 ? res.albedo_[i].y : res.albedo_[i].z);
        rhs[i] = rho * res.B_[static_cast<size_t>(i) * PRT_SH_COUNT + k];
      }
      std::vector<double> x = rhs;
      luSolve(A, piv, x, n);
      for (int i = 0; i < n; ++i) {
        res.coeff_[i][k][c] = x[i];
      }
    }
  }
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

std::shared_ptr<const PrtTransferSoft> PrtTransferSoft::bake(
    RendererSoft &renderer, const PrtMeshSoft &mesh, const PrtBakeSettings &settings) {
  validateBakeInput(mesh, settings);

  const size_t n = mesh.vertices.size();
  const unsigned R = settings.resolution;
  const double nearDistance = settings.offset * 0.25;
  const double farDistance = settings.farDistance;

  auto result = std::shared_ptr<PrtTransferSoft>(new PrtTransferSoft());
  result->n_ = n;
  result->G_.assign(n * n, 0.0);
  result->B_.assign(n * PRT_SH_COUNT, 0.0);
  result->albedo_.resize(n);
  result->positions_.resize(n);
  result->faces_ = mesh.faces;
  for (size_t i = 0; i < n; ++i) {
    result->albedo_[i] = mesh.vertices[i].albedo;
    result->positions_[i] = mesh.vertices[i].position;
  }

  double rawWeightSum = 0.0;
  std::array<ViewGrid, 5> grids = buildViewGrids(R, rawWeightSum);
  if (!(rawWeightSum > 0.0) || !std::isfinite(rawWeightSum)) {
    throw std::runtime_error("PRT semi-cube weight normalization failed");
  }
  const double weightScale = 1.0 / rawWeightSum;

  // Every renderer mutation below is rolled back to the caller's bindings.
  BindingGuard guard(renderer);

  // Private capture targets: RGBA8 color (required by the software color
  // path) + FLOAT32 depth, no MSAA. These never touch the caller's attach.
  TextureDesc colorDesc;
  colorDesc.width = static_cast<int>(R);
  colorDesc.height = static_cast<int>(R);
  colorDesc.format = TextureFormat_RGBA8;
  colorDesc.usage = TextureUsage_AttachmentColor;
  auto colorTex = renderer.createTexture(colorDesc);
  colorTex->initImageData();

  TextureDesc depthDesc;
  depthDesc.width = static_cast<int>(R);
  depthDesc.height = static_cast<int>(R);
  depthDesc.format = TextureFormat_FLOAT32;
  depthDesc.usage = TextureUsage_AttachmentDepth;
  auto depthTex = renderer.createTexture(depthDesc);
  depthTex->initImageData();

  auto captureFbo = renderer.createFrameBuffer(true);
  captureFbo->setColorAttachment(colorTex, 0);
  captureFbo->setDepthAttachment(depthTex);

  // One capture VAO per original face: three expanded corners carrying the
  // original-face barycentric basis. Geometry is shared across all receivers.
  std::vector<std::shared_ptr<VertexArrayObject>> faceVaos;
  faceVaos.reserve(mesh.faces.size());
  std::vector<std::vector<PrtCapture::ShaderAttributes>> faceVertices;
  faceVertices.reserve(mesh.faces.size());
  std::vector<std::vector<int32_t>> faceIndices;
  faceIndices.reserve(mesh.faces.size());
  for (const std::array<size_t, 3> &f : mesh.faces) {
    std::vector<PrtCapture::ShaderAttributes> verts(3);
    for (int k = 0; k < 3; ++k) {
      const glm::dvec3 &p = mesh.vertices[f[k]].position;
      verts[k].a_position = glm::vec3(static_cast<float>(p.x),
                                      static_cast<float>(p.y),
                                      static_cast<float>(p.z));
      verts[k].a_bc = glm::vec3(0.0f);
      verts[k].a_bc[k] = 1.0f;
    }
    std::vector<int32_t> indices = {0, 1, 2};

    VertexArray va;
    va.vertexesDesc.push_back({6, sizeof(PrtCapture::ShaderAttributes), 0});
    va.vertexesBuffer = reinterpret_cast<uint8_t *>(verts.data());
    va.vertexesBufferLength = verts.size() * sizeof(PrtCapture::ShaderAttributes);
    va.indexBuffer = indices.data();
    va.indexBufferLength = indices.size() * sizeof(int32_t);
    faceVaos.push_back(renderer.createVertexArrayObject(va));

    faceVertices.push_back(std::move(verts));
    faceIndices.push_back(std::move(indices));
  }

  auto capProgramSoft = std::make_shared<ShaderProgramSoft>();
  capProgramSoft->SetShaders(std::make_shared<PrtCapture::CapVS>(),
                             std::make_shared<PrtCapture::CapFS>());
  std::shared_ptr<ShaderProgram> capProgram = capProgramSoft;

  RenderStates capStatesRender;
  capStatesRender.depthTest = true;
  capStatesRender.depthMask = true;
  capStatesRender.depthFunc = DepthFunc_LESS;
  capStatesRender.cullFace = false;       // double-sided occlusion
  capStatesRender.blend = false;
  capStatesRender.primitiveType = Primitive_TRIANGLE;
  capStatesRender.polygonMode = PolygonMode_FILL;
  auto capStates = renderer.createPipelineStates(capStatesRender);

  auto collector = std::make_shared<CapCollector>();

  renderer.setShaderProgram(capProgram);
  renderer.setPipelineStates(capStates);
  renderer.setRasterListener(collector);

  size_t capturedViews = 0;

  for (size_t i = 0; i < n; ++i) {
    const glm::dvec3 normal = glm::normalize(mesh.vertices[i].normal);
    const glm::dvec3 origin = mesh.vertices[i].position + settings.offset * normal;
    const std::array<ViewAxes, 5> axes = buildViewAxes(normal);

    for (int v = 0; v < 5; ++v) {
      ++capturedViews;  // one R x R semi-cube capture submission per view

      const glm::mat4 vp = makeCaptureViewClip(origin, axes[v], nearDistance, farDistance);
      PrtCapture::ShaderUniforms uni;
      uni.u_vp = vp;
      capProgramSoft->bindUniformBlockBuffer(&uni, sizeof(uni), 0);

      collector->begin(static_cast<int>(R));

      ClearStates clear;
      clear.colorFlag = true;
      clear.depthFlag = true;
      clear.clearColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
      clear.clearDepth = 1.0f;
      auto fboRef = captureFbo;
      renderer.beginRenderPass(fboRef, clear);
      renderer.setViewPort(0, 0, static_cast<int>(R), static_cast<int>(R));

      for (size_t f = 0; f < mesh.faces.size(); ++f) {
        // All original faces containing the receiver vertex are excluded.
        if (faceContainsVertex(mesh.faces[f], i)) {
          continue;
        }
        renderer.setCaptureTag(static_cast<int>(f));
        auto vaoRef = faceVaos[f];
        renderer.setVertexArrayObject(vaoRef);
        renderer.draw();
      }

      // Accumulate this view's normalized quadrature weights into G / B.
      const std::vector<CapRecord> &records = collector->grid();
      for (const PixelSample &ps : grids[v].pixels) {
        const double w = ps.rawWeight * weightScale;
        const glm::dvec3 dir = sampleDirection(axes[v], ps, v);
        double sh[PRT_SH_COUNT];
        evalSh(dir, sh);

        const CapRecord &rec = records[static_cast<size_t>(ps.y) * R + ps.x];
        // Front/back follows the stored winding and the exact contract ray
        // direction: a ray hits the wound front side when it travels against
        // the face normal. The RendererSoft submission already resolved the
        // real depth winner and the float original-face barycentrics.
        bool frontHit = false;
        if (rec.has && rec.face >= 0 &&
            static_cast<size_t>(rec.face) < mesh.faces.size()) {
          const glm::dvec3 faceNormal = faceWindingNormal(mesh, static_cast<size_t>(rec.face));
          frontHit = glm::dot(dir, faceNormal) < 0.0;
        }
        if (frontHit) {
          const std::array<size_t, 3> &face = mesh.faces[rec.face];
          double b0 = static_cast<double>(rec.bc[0]);
          double b1 = static_cast<double>(rec.bc[1]);
          double b2 = static_cast<double>(rec.bc[2]);
          if (b0 < 0.0) b0 = 0.0;
          if (b1 < 0.0) b1 = 0.0;
          if (b2 < 0.0) b2 = 0.0;
          result->G_[i * n + face[0]] += w * b0;
          result->G_[i * n + face[1]] += w * b1;
          result->G_[i * n + face[2]] += w * b2;
        } else if (!rec.has) {
          // Background / sky miss: accumulate signed SH sky transfer.
          for (int k = 0; k < PRT_SH_COUNT; ++k) {
            result->B_[i * PRT_SH_COUNT + k] += w * sh[k];
          }
        }
        // A nearest hit on a back face is absorbed: its weight is dropped
        // (never redistributed) and it blocks every face behind it.
      }
    }
  }

  size_t fullFactorizations = 0;
  solveBakeCoefficients(*result, fullFactorizations);

  result->stats_.captured_views = capturedViews;
  result->stats_.full_factorizations = fullFactorizations;
  result->stats_.update_rank = 0;

  // BindingGuard restores the caller's program/resources/VAO/viewport/
  // pipeline/FBO and removes the capture listener on return.
  return result;
}

size_t PrtTransferSoft::vertexCount() const {
  return n_;
}

double PrtTransferSoft::coupling(size_t i, size_t j) const {
  if (i >= n_ || j >= n_) {
    throw std::out_of_range("PrtTransferSoft::coupling index out of range");
  }
  return G_[i * n_ + j];
}

std::array<double, 9> PrtTransferSoft::sky(size_t i) const {
  if (i >= n_) {
    throw std::out_of_range("PrtTransferSoft::sky index out of range");
  }
  std::array<double, 9> out{};
  for (int k = 0; k < PRT_SH_COUNT; ++k) {
    out[k] = B_[i * PRT_SH_COUNT + k];
  }
  return out;
}

std::array<glm::dvec3, 9> PrtTransferSoft::coefficients(size_t i) const {
  if (i >= n_) {
    throw std::out_of_range("PrtTransferSoft::coefficients index out of range");
  }
  return coeff_[i];
}

glm::dvec3 PrtTransferSoft::evaluate(size_t i,
                                     const std::array<glm::dvec3, 9> &environment) const {
  if (i >= n_) {
    throw std::out_of_range("PrtTransferSoft::evaluate index out of range");
  }
  glm::dvec3 out(0.0, 0.0, 0.0);
  for (int k = 0; k < PRT_SH_COUNT; ++k) {
    out += coeff_[i][k] * environment[k];
  }
  return out;
}

std::shared_ptr<const PrtTransferSoft> PrtTransferSoft::editAlbedos(
    const std::vector<std::pair<size_t, glm::dvec3>> &edits) const {
  // ---- Validate the whole batch before publishing anything ---------------
  if (edits.size() > 4) {
    throw std::invalid_argument("PrtTransferSoft::editAlbedos accepts at most 4 distinct vertices");
  }
  std::set<size_t> seen;
  std::vector<size_t> editIndex;
  std::vector<glm::dvec3> editValue;
  editIndex.reserve(edits.size());
  editValue.reserve(edits.size());
  for (const auto &entry : edits) {
    const size_t idx = entry.first;
    const glm::dvec3 &rho = entry.second;
    if (idx >= n_) {
      throw std::invalid_argument("PrtTransferSoft::editAlbedos vertex index out of range");
    }
    if (!seen.insert(idx).second) {
      throw std::invalid_argument("PrtTransferSoft::editAlbedos contains duplicate vertex indices");
    }
    if (!finiteDVec3(rho) || rho.x < 0.0 || rho.x > PRT_ALBEDO_MAX ||
        rho.y < 0.0 || rho.y > PRT_ALBEDO_MAX ||
        rho.z < 0.0 || rho.z > PRT_ALBEDO_MAX) {
      throw std::invalid_argument("PrtTransferSoft::editAlbedos albedo must be finite and in [0, 0.8]");
    }
    editIndex.push_back(idx);
    editValue.push_back(rho);
  }

  // Effective rank: rows whose albedo really changes relative to this resource.
  std::vector<int> changedPositions;
  for (size_t q = 0; q < editIndex.size(); ++q) {
    if (editValue[q] != albedo_[editIndex[q]]) {
      changedPositions.push_back(static_cast<int>(q));
    }
  }
  const int k = static_cast<int>(changedPositions.size());

  // New independent resource; the old one is never mutated.
  auto next = std::shared_ptr<PrtTransferSoft>(new PrtTransferSoft(*this));
  next->stats_ = PrtStatsSoft{};
  next->stats_.captured_views = 0;
  next->stats_.full_factorizations = 0;
  next->stats_.update_rank = static_cast<size_t>(k);
  for (size_t q = 0; q < editIndex.size(); ++q) {
    next->albedo_[editIndex[q]] = editValue[q];
  }

  if (k == 0) {
    // Empty or all-no-op batch: coefficients and inverse stay identical;
    // the returned resource is still an independent copy.
    return next;
  }

  const int n = static_cast<int>(n_);
  std::vector<size_t> S(k);
  for (int q = 0; q < k; ++q) {
    S[q] = editIndex[static_cast<size_t>(changedPositions[q])];
  }

  // Rank-k Woodbury update anchored at this resource's stored inverse H of
  // A = I - diag(rho) G. For channel c:
  //   A' = A + U V^T,  U[:,q] = -delta_rho_q * e_{S_q},  V^T[q,:] = G[S_q,:]
  //   H' = H - H U (I + V^T H U)^-1 V^T H
  // then T'[:,l,c] = H' (rho'_c * B[:,l]); the dense inverse action updates
  // every vertex, so all multi-bounce changes propagate to all rows.
  for (int c = 0; c < 3; ++c) {
    const std::vector<double> &H = inv_[c];
    std::vector<double> delta(k, 0.0);
    for (int q = 0; q < k; ++q) {
      double oldRho = c == 0 ? albedo_[S[q]].x : (c == 1 ? albedo_[S[q]].y : albedo_[S[q]].z);
      double newRho = c == 0 ? next->albedo_[S[q]].x
                             : (c == 1 ? next->albedo_[S[q]].y : next->albedo_[S[q]].z);
      delta[q] = newRho - oldRho;
    }

    // X = H U  (n x k)
    std::vector<double> X(static_cast<size_t>(n) * k, 0.0);
    for (int q = 0; q < k; ++q) {
      for (int i = 0; i < n; ++i) {
        X[static_cast<size_t>(i) * k + q] =
            H[static_cast<size_t>(i) * n + S[q]] * (-delta[q]);
      }
    }

    // Y = V^T H = G[S,:] H  (k x n)
    std::vector<double> Y(static_cast<size_t>(k) * n, 0.0);
    for (int q = 0; q < k; ++q) {
      for (int j = 0; j < n; ++j) {
        double s = 0.0;
        for (int l = 0; l < n; ++l) {
          s += G_[static_cast<size_t>(S[q]) * n + l] * H[static_cast<size_t>(l) * n + j];
        }
        Y[static_cast<size_t>(q) * n + j] = s;
      }
    }

    // M = I + V^T H U = I + V^T X  (k x k) -- the only factorization
    // performed on edit. Note X already is H U, so the contraction uses
    // V^T = G[S,:] against X (not Y = V^T H, which would add one H).
    std::vector<double> M(static_cast<size_t>(k) * k, 0.0);
    for (int q = 0; q < k; ++q) {
      for (int r = 0; r < k; ++r) {
        double s = (q == r ? 1.0 : 0.0);
        for (int j = 0; j < n; ++j) {
          s += G_[static_cast<size_t>(S[q]) * n + j] * X[static_cast<size_t>(j) * k + r];
        }
        M[static_cast<size_t>(q) * k + r] = s;
      }
    }
    std::vector<int> mPiv;
    if (!luFactor(M, mPiv, k)) {
      throw std::runtime_error("PRT low-rank edit correction system is singular");
    }

    // W = M^-1 Y  (k x n), solving one RHS column at a time.
    std::vector<double> W(static_cast<size_t>(k) * n, 0.0);
    for (int j = 0; j < n; ++j) {
      std::vector<double> rhs(k);
      for (int q = 0; q < k; ++q) {
        rhs[q] = Y[static_cast<size_t>(q) * n + j];
      }
      luSolve(M, mPiv, rhs, k);
      for (int q = 0; q < k; ++q) {
        W[static_cast<size_t>(q) * n + j] = rhs[q];
      }
    }

    // H' = H - X W
    std::vector<double> Hp(static_cast<size_t>(n) * n, 0.0);
    for (int i = 0; i < n; ++i) {
      for (int j = 0; j < n; ++j) {
        double s = H[static_cast<size_t>(i) * n + j];
        for (int q = 0; q < k; ++q) {
          s -= X[static_cast<size_t>(i) * k + q] * W[static_cast<size_t>(q) * n + j];
        }
        Hp[static_cast<size_t>(i) * n + j] = s;
      }
    }
    next->inv_[c] = std::move(Hp);

    // Re-solve all nine SH bands with the updated inverse and new RHS.
    for (int band = 0; band < PRT_SH_COUNT; ++band) {
      std::vector<double> r(n, 0.0);
      for (int i = 0; i < n; ++i) {
        double rho = c == 0 ? next->albedo_[i].x
                            : (c == 1 ? next->albedo_[i].y : next->albedo_[i].z);
        r[i] = rho * next->B_[static_cast<size_t>(i) * PRT_SH_COUNT + band];
      }
      for (int i = 0; i < n; ++i) {
        double s = 0.0;
        for (int j = 0; j < n; ++j) {
          s += next->inv_[c][static_cast<size_t>(i) * n + j] * r[j];
        }
        next->coeff_[i][band][c] = s;
      }
    }
  }

  return next;
}

PrtStatsSoft PrtTransferSoft::stats() const {
  return stats_;
}

void PrtTransferSoft::draw(RendererSoft &renderer, const glm::mat4 &worldToClip,
                           const std::array<glm::dvec3, 9> &environment) const {
  for (int c = 0; c < 4; ++c) {
    for (int r = 0; r < 4; ++r) {
      if (!std::isfinite(worldToClip[c][r])) {
        throw std::invalid_argument("PrtTransferSoft::draw worldToClip must be finite");
      }
    }
  }

  // Temporarily bind the PRT production shader / VAO / pipeline and restore
  // the caller's complete binding set when the scope exits.
  BindingGuard guard(renderer);

  std::vector<ShaderPrt::ShaderAttributes> vertices(n_);
  for (size_t i = 0; i < n_; ++i) {
    const glm::dvec3 color = evaluate(i, environment);
    vertices[i].a_position = glm::vec3(static_cast<float>(positions_[i].x),
                                      static_cast<float>(positions_[i].y),
                                      static_cast<float>(positions_[i].z));
    vertices[i].a_color = glm::vec3(static_cast<float>(color.x),
                                     static_cast<float>(color.y),
                                     static_cast<float>(color.z));
  }

  std::vector<int32_t> indices;
  indices.reserve(faces_.size() * 3);
  for (const std::array<size_t, 3> &f : faces_) {
    indices.push_back(static_cast<int32_t>(f[0]));
    indices.push_back(static_cast<int32_t>(f[1]));
    indices.push_back(static_cast<int32_t>(f[2]));
  }

  VertexArray va;
  va.vertexesDesc.push_back({6, sizeof(ShaderPrt::ShaderAttributes), 0});
  va.vertexesBuffer = reinterpret_cast<uint8_t *>(vertices.data());
  va.vertexesBufferLength = vertices.size() * sizeof(ShaderPrt::ShaderAttributes);
  va.indexBuffer = indices.data();
  va.indexBufferLength = indices.size() * sizeof(int32_t);
  std::shared_ptr<VertexArrayObject> vao = renderer.createVertexArrayObject(va);

  auto programSoft = std::make_shared<ShaderProgramSoft>();
  programSoft->SetShaders(std::make_shared<ShaderPrt::PrtDrawVS>(),
                          std::make_shared<ShaderPrt::PrtDrawFS>());
  ShaderPrt::ShaderUniforms uniforms;
  uniforms.u_worldToClip = worldToClip;
  programSoft->bindUniformBlockBuffer(&uniforms, sizeof(uniforms), 0);
  std::shared_ptr<ShaderProgram> program = programSoft;

  RenderStates states;
  states.depthTest = true;
  states.depthMask = true;
  states.depthFunc = DepthFunc_LESS;
  states.cullFace = false;
  states.blend = false;
  states.primitiveType = Primitive_TRIANGLE;
  states.polygonMode = PolygonMode_FILL;
  std::shared_ptr<PipelineStates> pipeline = renderer.createPipelineStates(states);

  renderer.setRasterListener(nullptr);
  renderer.setCaptureTag(-1);
  renderer.setShaderProgram(program);
  renderer.setPipelineStates(pipeline);
  renderer.setVertexArrayObject(vao);
  renderer.draw();
}

}  // namespace SoftGL
