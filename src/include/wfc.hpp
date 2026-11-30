#ifndef FAST_WFC_WFC_HPP_
#define FAST_WFC_WFC_HPP_

#include <cstdint>
#include <optional>
#include <random>
#include <vector>

#include "utils/array2D.hpp"
#include "propagator.hpp"
#include "wave.hpp"

/**
 * Description of the pixel-level topology constraint projected from the
 * patterns. foreground is laid out as pattern*N*N + dy*N + dx with values
 * 0/1; required_pixels contains row-major physical pixel indices that must
 * end up foreground.
 */
struct TopologyProjection {
  unsigned out_width, out_height, pattern_size;
  bool periodic;
  std::vector<uint8_t> foreground;
  std::vector<unsigned> required_pixels;
};

struct TopologyOptions {
  uint64_t nodeLimit = 100000;
};

enum class TopologyStatus { success, impossible, limit };

struct TopologyStats {
  uint64_t decisions = 0, backtracks = 0, topologyPasses = 0,
           projectedPixels = 0;
  uint64_t forcedArticulations = 0, windingBans = 0, peakTrailEntries = 0;
};

struct TopologyResult {
  TopologyStatus status;
  std::optional<Array2D<unsigned>> patterns;
  std::vector<uint8_t> mask;
  TopologyStats stats;
};

template <class T> struct TopologyImageResult {
  TopologyStatus status;
  std::optional<Array2D<T>> image;
  std::vector<uint8_t> mask;
  TopologyStats stats;
};

/**
 * Class containing the generic WFC algorithm.
 */
class WFC {
  // The topology search reads (but never mutates) the WFC state.
  friend class TextureTopologySearch;
private:
  /**
   * The random number generator.
   */
  std::minstd_rand gen;

  /**
   * The distribution of the patterns as given in input.
   */
  const std::vector<double> patterns_frequencies;

  /**
   * The wave, indicating which patterns can be put in which cell.
   */
  Wave wave;

  /**
   * The number of distinct patterns.
   */
  const size_t nb_patterns;

  /**
   * The propagator, used to propagate the information in the wave.
   */
  Propagator propagator;

  /**
   * Transform the wave to a valid output (a 2d array of patterns that aren't in
   * contradiction). This function should be used only when all cell of the wave
   * are defined.
   */
  Array2D<unsigned> wave_to_output() const noexcept;

public:
  /**
   * Basic constructor initializing the algorithm.
   */
  WFC(bool periodic_output, int seed, std::vector<double> patterns_frequencies,
      Propagator::PropagatorState propagator, unsigned wave_height,
      unsigned wave_width)
    noexcept;

  /**
   * Run the algorithm, and return a result if it succeeded.
   */
  std::optional<Array2D<unsigned>> run() noexcept;

  /**
   * Return value of observe.
   */
  enum ObserveStatus {
    success,    // WFC has finished and has succeeded.
    failure,    // WFC has finished and failed.
    to_continue // WFC isn't finished.
  };

  /**
   * Define the value of the cell with lowest entropy.
   */
  ObserveStatus observe() noexcept;

  /**
   * Propagate the information of the wave.
   */
  void propagate() noexcept { propagator.propagate(wave); }

  /**
   * Remove pattern from cell (i,j).
   */
  void remove_wave_pattern(unsigned i, unsigned j, unsigned pattern) noexcept {
    if (wave.get(i, j, pattern)) {
      wave.set(i, j, pattern, false);
      propagator.add_to_propagator(i, j, pattern);
    }
  }

  /**
   * Run the undoable topology-constrained search described by the
   * projection. This is a read-only query: the wave (including bans that
   * are still queued in the propagator), the propagator and the random
   * generator of this object are left untouched. Throws
   * std::invalid_argument on an illegal projection descriptor.
   */
  TopologyResult run_topology(const TopologyProjection &projection,
                              const TopologyOptions &options, int seed) const;
};

#endif // FAST_WFC_WFC_HPP_
