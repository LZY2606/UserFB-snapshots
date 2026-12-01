/*
 * SoftGLRender
 *
 * Editable nine-coefficient precomputed radiance transfer for the software
 * renderer. See task_support/prt_contract.md for the discrete model.
 *
 */

#pragma once

#include <array>
#include <cstddef>
#include <memory>
#include <utility>
#include <vector>

#include "Base/GLMInc.h"
#include "Render/Software/RendererSoft.h"

namespace SoftGL {

struct PrtVertexSoft {
  glm::dvec3 position{0.0};
  glm::dvec3 normal{0.0, 1.0, 0.0};
  glm::dvec3 albedo{0.0};
};

struct PrtMeshSoft {
  std::vector<PrtVertexSoft> vertices;
  std::vector<std::array<size_t, 3>> faces;
};

struct PrtBakeSettings {
  unsigned resolution = 8;
  double offset = 0.001;
  double farDistance = 100.0;
};

struct PrtWorkStats {
  size_t captured_views = 0;
  size_t full_factorizations = 0;
  size_t update_rank = 0;
};

class PrtTransferSoft {
 public:
  static std::shared_ptr<const PrtTransferSoft> bake(RendererSoft &renderer,
                                                     const PrtMeshSoft &mesh,
                                                     const PrtBakeSettings &settings);

  size_t vertexCount() const { return vertexCount_; }
  double coupling(size_t i, size_t j) const;
  std::array<double, 9> sky(size_t i) const;

  std::array<glm::dvec3, 9> coefficients(size_t i) const;
  glm::dvec3 evaluate(size_t i, const std::array<glm::dvec3, 9> &environment) const;

  std::shared_ptr<const PrtTransferSoft> editAlbedos(
      const std::vector<std::pair<size_t, glm::dvec3>> &edits) const;

  PrtWorkStats stats() const { return stats_; }

  void draw(RendererSoft &renderer, const glm::mat4 &worldToClip,
            const std::array<glm::dvec3, 9> &environment) const;

 private:
  PrtTransferSoft() = default;

  // Geometry-only transport; shared verbatim by a resource and all edits.
  struct Transport {
    size_t vertexCount = 0;
    std::vector<double> coupling;  // row-major N x N (G)
    std::vector<double> sky;       // row-major N x 9 (B)
    std::vector<glm::dvec3> positions;
    std::vector<glm::dvec3> normals;
    std::vector<std::array<size_t, 3>> faces;
  };

  // Dense factorization; `fullFactorizations` is the work actually performed.
  void factorize(const Transport &transport, std::vector<glm::dvec3> albedos, size_t fullFactorizations);

  std::shared_ptr<const Transport> transport_;
  size_t vertexCount_ = 0;

  std::vector<glm::dvec3> albedo_;
  // Exiting response per SH coefficient, each an N-vector of RGB values:
  // response_[k * N + i].
  std::vector<glm::dvec3> response_;
  // Per-channel inverse of M = I - diag(rho_c) G, row-major N x N. Edits use
  // it for a rank-k Woodbury update.
  std::array<std::vector<double>, 3> inverse_;

  PrtWorkStats stats_{};

  // Draw mesh (owned by this resource).
  std::vector<std::array<size_t, 3>> faces_;
};

}
