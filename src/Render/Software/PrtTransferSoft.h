/*
 * SoftGLRender - Editable nine-coefficient Precomputed Radiance Transfer
 * for the software backend.
 *
 * Public, standalone-includable interface. The discrete model, semi-cube
 * sampling, SH ordering and linear algebra are specified in
 * task_support/prt_contract.md.
 */

#pragma once

#include <array>
#include <cstddef>
#include <memory>
#include <utility>
#include <vector>

#include "Base/GLMInc.h"

namespace SoftGL {

class RendererSoft;

// One PRT mesh vertex: world-space position, receiver normal (normalized by
// the baker) and linear RGB albedo in [0, 0.8].
struct PrtVertexSoft {
  glm::dvec3 position;
  glm::dvec3 normal;
  glm::dvec3 albedo;
};

struct PrtMeshSoft {
  std::vector<PrtVertexSoft> vertices;
  std::vector<std::array<size_t, 3>> faces;
};

struct PrtBakeSettings {
  unsigned resolution = 8;   // R: even in [4, 64], each semi-cube face is R x R
  double offset = 0.001;     // receiver origin offset along the normal (finite, > 0)
  double farDistance = 100.0;  // far capture distance (finite; > max vertex spacing + 2*offset)
};

// Work counters of the most recent operation performed on this resource.
// Bake reports the captured view count and the number of N-order full
// matrix factorizations (one per RGB channel). An edit reports only its own
// low-rank work: captured_views == 0 and full_factorizations == 0;
// update_rank is the number of vertices whose albedo really changed.
struct PrtStatsSoft {
  size_t captured_views = 0;
  size_t full_factorizations = 0;
  size_t update_rank = 0;
};

class PrtTransferSoft {
 public:
  // Bakes geometry coupling G and sky transfer B with the real RendererSoft
  // transform / clipping / fill / depth-winner path, then solves the nine
  // SH coefficients per vertex and RGB channel. Throws std::invalid_argument
  // for illegal inputs before any renderer state is touched.
  static std::shared_ptr<const PrtTransferSoft> bake(RendererSoft &renderer,
                                                     const PrtMeshSoft &mesh,
                                                     const PrtBakeSettings &settings);

  size_t vertexCount() const;

  // G[i][j]: non-negative geometry coupling from receiver i to vertex j.
  // B[i][k]: sky (background) SH transfer coefficient k for receiver i.
  // Illegal indices throw std::out_of_range.
  double coupling(size_t i, size_t j) const;
  std::array<double, 9> sky(size_t i) const;

  // T[i][k] holds the three RGB channel responses for SH band k. Signed SH
  // values are preserved; nothing is clamped here.
  std::array<glm::dvec3, 9> coefficients(size_t i) const;

  // Outgoing RGB at vertex i for a world-space radiance SH environment
  // (environment[k] carries the per-channel SH coefficient of band k;
  // no extra convolution). Equals sum_k T[i][k] * environment[k].
  glm::dvec3 evaluate(size_t i, const std::array<glm::dvec3, 9> &environment) const;

  // Sparse albedo edit (at most 4 distinct vertices per batch). Validates the
  // whole batch first and returns a new independent resource with the
  // rank-k low-rank update applied to the stored inverse action; the old
  // resource stays readable and drawable. Empty / no-op batches are legal.
  std::shared_ptr<const PrtTransferSoft> editAlbedos(
      const std::vector<std::pair<size_t, glm::dvec3>> &edits) const;

  PrtStatsSoft stats() const;

  // Draws the self-held PRT mesh into the renderer's current color/depth
  // attachments through the original software shader path: perspective
  // interpolation, negative RGB clamp, one byte quantization. Depth test,
  // write and occlusion use the production pipeline; caller bindings,
  // viewport and pipeline state are restored and attachments are not cleared.
  void draw(RendererSoft &renderer,
            const glm::mat4 &worldToClip,
            const std::array<glm::dvec3, 9> &environment) const;

 private:
  PrtTransferSoft() = default;

  // Full N-order per-channel factorization + nine-band solve (bake only).
  static void solveBakeCoefficients(PrtTransferSoft &res, size_t &fullFactorizations);

  size_t n_ = 0;
  std::vector<double> G_;                 // n*n row-major geometry coupling
  std::vector<double> B_;                  // n*9 sky transfer
  std::vector<glm::dvec3> albedo_;         // n current albedo per channel
  std::vector<glm::dvec3> positions_;     // n world positions for drawing
  std::vector<std::array<size_t, 3>> faces_;  // original face index triples
  std::array<std::vector<double>, 3> inv_;  // per-channel (I - diag(rho) G)^-1
  std::vector<std::array<glm::dvec3, 9>> coeff_;  // n * 9 RGB coefficients
  PrtStatsSoft stats_;
};

}  // namespace SoftGL
