/*
 * SoftGLRender
 *
 * Editable 9-coefficient precomputed radiance transfer (PRT) for the software
 * backend. Geometry coupling G and sky transfer B are baked once with the real
 * RendererSoft pipeline (transform, clipping, triangle fill, depth winner);
 * environment changes are pure linear combinations of the 3rd-order (9 term)
 * spherical-harmonic exit response, and sparse albedo edits are applied as
 * low-rank row updates without re-rasterization or full re-factorization.
 */

#pragma once

#include <array>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

#include "Base/GLMInc.h"

namespace SoftGL {

class RendererSoft;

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
  unsigned resolution = 8;   // hemicube edge R, even value in [4, 64]
  double offset = 0.001;     // ray origin offset along the normal
  double farDistance = 100;  // ray far plane
};

struct PrtStats {
  size_t captured_views = 0;
  size_t full_factorizations = 0;
  size_t update_rank = 0;
};

class PrtTransferSoft {
 public:
  // Bake geometry/sky transfer with the real software renderer. Throws
  // std::invalid_argument on invalid geometry or settings and leaves the
  // renderer and the caller mesh untouched.
  static std::shared_ptr<const PrtTransferSoft> bake(RendererSoft &renderer,
                                                     const PrtMeshSoft &mesh,
                                                     const PrtBakeSettings &settings);

  virtual ~PrtTransferSoft() = default;

  size_t vertexCount() const;

  // G[i][j]: normalized geometry coupling weight from receiver i to vertex j.
  double coupling(size_t i, size_t j) const;
  // B[i]: 9 signed spherical-harmonic sky transfer coefficients of receiver i.
  std::array<double, 9> sky(size_t i) const;

  // T[i]: per-vertex, per-channel 9-term exit response coefficients.
  std::array<glm::dvec3, 9> coefficients(size_t i) const;
  // Linear combination with world-space radiance SH; signed, never clamped.
  glm::dvec3 evaluate(size_t i, const std::array<glm::dvec3, 9> &environment) const;

  // Sparse albedo edit (at most 4 distinct vertices). Returns a new immutable
  // resource; the old one stays readable and drawable. Invalid batches throw
  // std::invalid_argument before any result is produced.
  std::shared_ptr<const PrtTransferSoft>
  editAlbedos(const std::vector<std::pair<size_t, glm::dvec3>> &batch) const;

  PrtStats stats() const;

  // Draw the self-owned mesh through the renderer's current render pass.
  // Signed interpolated RGB is clamped to zero once, then quantized by the
  // ordinary byte-color path. Depth/occlusion use the production pipeline.
  // The caller's program, resources, VAO, viewport and pipeline state are
  // restored and the existing color/depth attachments are never cleared.
  void draw(RendererSoft &renderer, const glm::mat4 &worldToClip,
            const std::array<glm::dvec3, 9> &environment) const;

 private:
  PrtTransferSoft() = default;

  // Material-independent immutable block, shared across edited resources.
  struct GeometryBlock {
    PrtMeshSoft mesh;
    PrtBakeSettings settings{};
    std::vector<double> G;  // N*N row major
    std::vector<std::array<double, 9>> B;
  };

  std::shared_ptr<GeometryBlock> geom_;
  std::vector<glm::dvec3> albedo_;
  std::vector<double> minvStorage_[3];  // N*N inverse action per channel
  std::vector<std::array<glm::dvec3, 9>> T_;
  PrtStats stats_{};
};

}  // namespace SoftGL
