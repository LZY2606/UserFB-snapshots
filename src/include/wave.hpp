#ifndef FAST_WFC_WAVE_HPP_
#define FAST_WFC_WAVE_HPP_

#include "utils/array2D.hpp"
#include <cstdint>
#include <random>
#include <vector>

/**
 * Struct containing the values needed to compute the entropy of all the cells.
 * This struct is updated every time the wave is changed.
 * p'(pattern) is equal to patterns_frequencies[pattern] if wave.get(cell,
 * pattern) is set to true, otherwise 0.
 */
struct EntropyMemoisation {
  std::vector<double> plogp_sum; // The sum of p'(pattern) * log(p'(pattern)).
  std::vector<double> sum;       // The sum of p'(pattern).
  std::vector<double> log_sum;   // The log of sum.
  std::vector<unsigned> nb_patterns; // The number of patterns present
  std::vector<double> entropy;       // The entropy of the cell.
};

/**
 * Contains the pattern possibilities in every cell.
 * Also contains information about cell entropy.
 */
class Wave {
private:
  /**
   * The patterns frequencies p given to wfc.
   */
  const std::vector<double> patterns_frequencies;

  /**
   * The precomputation of p * log(p).
   */
  const std::vector<double> plogp_patterns_frequencies;

  /**
   * The precomputation of min (p * log(p)) / 2.
   * This is used to define the maximum value of the noise.
   */
  const double min_abs_half_plogp;

  /**
   * The memoisation of important values for the computation of entropy.
   */
  EntropyMemoisation memoisation;

  /**
   * This value is set to true if there is a contradiction in the wave (all
   * elements set to false in a cell).
   */
  bool is_impossible;

  /**
   * The number of distinct patterns.
   */
  const size_t nb_patterns;

  /**
   * The actual wave. data.get(index, pattern) is equal to 0 if the pattern can
   * be placed in the cell index.
   */
  Array2D<uint8_t> data;

public:
  /**
   * The size of the wave.
   */
  const unsigned width;
  const unsigned height;
  const unsigned size;

  /**
   * Initialize the wave with every cell being able to have every pattern.
   */
  Wave(unsigned height, unsigned width,
       const std::vector<double> &patterns_frequencies) noexcept;

  /**
   * Return true if pattern can be placed in cell index.
   */
  bool get(unsigned index, unsigned pattern) const noexcept {
    return data.get(index, pattern);
  }

  /**
   * Return true if pattern can be placed in cell (i,j)
   */
  bool get(unsigned i, unsigned j, unsigned pattern) const noexcept {
    return get(i * width + j, pattern);
  }

  /**
   * Set the value of pattern in cell index.
   */
  void set(unsigned index, unsigned pattern, bool value) noexcept;

  /**
   * Set the value of pattern in cell (i,j).
   */
  void set(unsigned i, unsigned j, unsigned pattern, bool value) noexcept {
    set(i * width + j, pattern, value);
  }

  /**
   * Return the index of the cell with lowest entropy different of 0.
   * If there is a contradiction in the wave, return -2.
   * If every cell is decided, return -1.
   */
  int get_min_entropy(std::minstd_rand &gen) const noexcept;

  /**
   * Record of a single pattern value change, used by the undoable
   * topology search to restore the wave (candidates, entropy memoisation
   * and contradiction flag) exactly.
   */
  struct Change {
    unsigned index;
    unsigned pattern;
    uint8_t old_value;
    double plogp_sum;
    double sum;
    double log_sum;
    double entropy;
    unsigned nb_patterns;
    bool is_impossible;
  };

  /**
   * Undo trail of pattern value changes. Only appended to when
   * record_changes is set, so the plain WFC algorithm is unaffected.
   */
  std::vector<Change> changes;
  bool record_changes = false;

  /**
   * Current undo position.
   */
  std::size_t checkpoint() const noexcept { return changes.size(); }

  /**
   * Undo every change recorded after the given checkpoint.
   */
  void restore(std::size_t cp) noexcept;

  /**
   * True if a cell has no pattern left.
   */
  bool impossible() const noexcept { return is_impossible; }

  /**
   * Number of patterns still allowed in cell index.
   */
  unsigned nb_possible(unsigned index) const noexcept {
    return memoisation.nb_patterns[index];
  }
};

#endif // FAST_WFC_WAVE_HPP_
