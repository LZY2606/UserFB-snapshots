// ==================================================================================
// Copyright (c) 2017 HiFi-LoFi
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is furnished
// to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS
// FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
// COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
// IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION
// WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
// ==================================================================================

#ifndef _FFTCONVOLVER_FEEDBACKCONVOLVER_H
#define _FFTCONVOLVER_FEEDBACKCONVOLVER_H

#include "AudioFFT.h"
#include "Utilities.h"

#include <cstddef>
#include <memory>
#include <vector>


namespace fftconvolver
{

/**
* @struct FeedbackStats
* @brief Runtime counters of a FeedbackConvolver
*/
struct FeedbackStats
{
  /** Number of frames written to the output since init()/reset(). */
  size_t frames = 0;

  /** Number of complete per-channel long-tail blocks committed to the
      partitioned FFT kernel.  Always channels * floor(frames / B) for IRs
      longer than B, zero otherwise. */
  size_t tailBlocks = 0;
};


/**
* @class FeedbackConvolver
* @brief Multi-channel convolution reverb with a sample-accurate feedback matrix
*
* The processor implements the simultaneous recurrence
*
*   u_i[n] = x_i[n] + sum_j F_ij * y_j[n]
*   y_i[n] = sum_k h_i[k] * u_i[n-k]        (u_i[n] = 0 for n < 0)
*
* with the impulse responses h_i stored channel-first (channels * irLen taps)
* and the feedback matrix F stored row-major (channels x channels).  The
* feedback of a frame uses the complete output of the same frame - no hidden
* sample or block delay is introduced.
*
* The first min(B, irLen) taps are evaluated directly, including the coupled
* instantaneous term h_i[0].  The remaining taps are processed by the
* partitioned AudioFFT kernel once every B solved input frames have been
* committed, i.e. exactly one long-tail block per channel and per B frames.
*
* Everything the processing entry points need is allocated by init();
* process(), setFeedback() and reset() do not allocate or free memory and do
* not lock.
*/
class FeedbackConvolver
{
public:
  FeedbackConvolver();
  ~FeedbackConvolver();

  /**
  * @brief Initializes the processor
  * @param channels Number of channels (1..8)
  * @param B Partition size, power of two (8..256)
  * @param irLen Number of IR taps per channel (1..65536)
  * @param ir Channel-first impulse responses (channels * irLen samples)
  * @param feedback Row-major feedback matrix (channels * channels samples)
  * @return true on success; on failure the previous configuration, PCM state
  *         and counters are left untouched
  */
  bool init(size_t channels, size_t B, size_t irLen, const Sample* ir, const Sample* feedback);

  /**
  * @brief Replaces the feedback matrix between two process() calls
  *
  * The new matrix is used starting with the next frame's u; already committed
  * u values and the reverb tail are preserved.  On failure nothing changes.
  */
  bool setFeedback(const Sample* feedback);

  /**
  * @brief Processes planar input into planar output
  *
  * Input and output may alias across channels (e.g. output[0] == input[1]);
  * partial overlap is not supported.
  */
  void process(const Sample* const* input, Sample* const* output, size_t frames);

  /**
  * @brief Clears all PCM history and counters, keeping the last valid IR/F
  */
  void reset();

  /**
  * @brief Returns the runtime counters
  */
  FeedbackStats stats() const;

private:
  struct State;

  std::unique_ptr<State> _state;

  // Number of channels of the most recent init() attempt, used only to know
  // how many outputs to zero when no configuration exists yet.
  size_t _zeroChannels;

  // Prevent uncontrolled usage
  FeedbackConvolver(const FeedbackConvolver&);
  FeedbackConvolver& operator=(const FeedbackConvolver&);
};

} // End of namespace fftconvolver

#endif // Header guard
