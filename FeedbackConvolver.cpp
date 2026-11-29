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

#include "FeedbackConvolver.h"

#include "ConvolverCore.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>
#include <vector>


namespace fftconvolver
{

namespace
{

const size_t kMaxChannels = 8;
const size_t kMinBlockSize = 8;
const size_t kMaxBlockSize = 256;
const size_t kMaxIrLen = 65536;
const double kMaxLoopGain = 0.95;

const size_t kMaxChannelsM = 8;

bool IsValidBlockSize(size_t blockSize)
{
  return blockSize >= kMinBlockSize &&
         blockSize <= kMaxBlockSize &&
         (blockSize & (blockSize - 1)) == 0;
}


bool AllFinite(const Sample* values, size_t count)
{
  for (size_t i=0; i<count; ++i)
  {
    if (!std::isfinite(static_cast<double>(values[i])))
    {
      return false;
    }
  }
  return true;
}


/**
* @brief Checks the per-row loop-gain condition sum_k |h_i[k]| * sum_j |F_ij| <= 0.95
*/
bool IsStable(const double* irL1, const Sample* feedback, size_t channels)
{
  for (size_t i=0; i<channels; ++i)
  {
    double feedbackL1 = 0.0;
    for (size_t j=0; j<channels; ++j)
    {
      feedbackL1 += std::fabs(static_cast<double>(feedback[i*channels+j]));
    }
    if (!(irL1[i] * feedbackL1 <= kMaxLoopGain))
    {
      return false;
    }
  }
  return true;
}


/**
* @brief Solves the tiny dense system A*x = b with partial pivoting
*
* A is row-major channels x channels, b is modified into the solution.
* No allocation takes place; all buffers are provided by the caller.
*/
void SolveLinearSystem(double* a, double* b, size_t n)
{
  for (size_t col=0; col<n; ++col)
  {
    size_t best = col;
    double bestAbs = std::fabs(a[col*n+col]);
    for (size_t row=col+1; row<n; ++row)
    {
      const double value = std::fabs(a[row*n+col]);
      if (value > bestAbs)
      {
        bestAbs = value;
        best = row;
      }
    }
    if (best != col)
    {
      for (size_t k=col; k<n; ++k)
      {
        std::swap(a[col*n+k], a[best*n+k]);
      }
      std::swap(b[col], b[best]);
    }

    // With the enforced loop-gain bound the matrix is strictly diagonally
    // dominant, so a vanishing pivot cannot occur for valid configurations.
    const double diag = a[col*n+col];
    for (size_t row=col+1; row<n; ++row)
    {
      const double factor = a[row*n+col] / diag;
      if (factor == 0.0)
      {
        continue;
      }
      for (size_t k=col; k<n; ++k)
      {
        a[row*n+k] -= factor * a[col*n+k];
      }
      b[row] -= factor * b[col];
    }
  }

  for (size_t ii=n; ii>0; --ii)
  {
    const size_t row = ii - 1;
    double acc = b[row];
    for (size_t k=row+1; k<n; ++k)
    {
      acc -= a[row*n+k] * b[k];
    }
    b[row] = acc / a[row*n+row];
  }
}

} // End of anonymous namespace


struct FeedbackConvolver::State
{
  State() :
    channels(0),
    blockSize(0),
    irLen(0),
    directTaps(0),
    ringLen(0),
    tailEnabled(false),
    ir(),
    feedback(),
    irL1(),
    history(),
    historyPos(0),
    core(),
    staging(),
    stagingFill(0),
    tailPending(),
    lhs(),
    rhs(),
    stats()
  {
  }

  size_t channels;
  size_t blockSize;
  size_t irLen;
  size_t directTaps;   // min(B, irLen)
  size_t ringLen;      // directTaps
  bool tailEnabled;    // irLen > B

  std::vector<Sample> ir;        // channels * irLen, channel-first
  std::vector<Sample> feedback;  // channels * channels, row-major
  std::vector<double> irL1;      // channels

  // Ring of the most recent committed u values (channels * ringLen)
  std::vector<Sample> history;
  size_t historyPos;

  // Long-tail partition kernel, one per channel
  std::unique_ptr<ConvolverCore[]> core;

  // Current block of solved u values waiting to be committed (channels * B)
  std::vector<Sample> staging;
  size_t stagingFill;

  // Tail contribution for the current block (channels * B)
  std::vector<Sample> tailPending;

  // Per-frame solver scratch
  std::vector<double> lhs;
  std::vector<double> rhs;

  FeedbackStats stats;
};


FeedbackConvolver::FeedbackConvolver() :
  _state(),
  _zeroChannels(0)
{
}


FeedbackConvolver::~FeedbackConvolver()
{
}


bool FeedbackConvolver::init(size_t channels, size_t B, size_t irLen, const Sample* ir, const Sample* feedback)
{
  // Remember how many channels a future pre-configuration process() call may
  // zero; this is not part of the retained configuration.
  if (channels >= 1 && channels <= kMaxChannels)
  {
    _zeroChannels = channels;
  }

  if (channels < 1 || channels > kMaxChannels ||
      !IsValidBlockSize(B) ||
      irLen < 1 || irLen > kMaxIrLen ||
      ir == NULL || feedback == NULL)
  {
    return false;
  }

  if (!AllFinite(ir, channels * irLen) ||
      !AllFinite(feedback, channels * channels))
  {
    return false;
  }

  // Build the complete new state first so that any failure leaves the
  // previous configuration, history and counters untouched.
  std::unique_ptr<State> next(new (std::nothrow) State());
  if (!next)
  {
    return false;
  }

  try
  {
    next->channels = channels;
    next->blockSize = B;
    next->irLen = irLen;
    next->directTaps = std::min(B, irLen);
    next->ringLen = next->directTaps;
    next->tailEnabled = (irLen > B);

    next->ir.assign(ir, ir + channels * irLen);
    next->feedback.assign(feedback, feedback + channels * channels);
    next->irL1.assign(channels, 0.0);

    for (size_t i=0; i<channels; ++i)
    {
      double l1 = 0.0;
      for (size_t k=0; k<irLen; ++k)
      {
        l1 += std::fabs(static_cast<double>(ir[i*irLen+k]));
      }
      next->irL1[i] = l1;
    }

    if (!IsStable(next->irL1.data(), next->feedback.data(), channels))
    {
      return false;
    }

    next->history.assign(channels * next->ringLen, Sample(0));
    next->historyPos = 0;

    if (next->tailEnabled)
    {
      next->core.reset(new ConvolverCore[channels]);
      next->staging.assign(channels * B, Sample(0));
      next->stagingFill = 0;
      next->tailPending.assign(channels * B, Sample(0));
      for (size_t i=0; i<channels; ++i)
      {
        const size_t tailLen = irLen - next->directTaps;
        const bool ok = next->core[i].init(B, ir + i*irLen + next->directTaps, tailLen, false);
        if (!ok)
        {
          return false;
        }
      }
    }

    next->lhs.assign(channels * channels, 0.0);
    next->rhs.assign(channels, 0.0);
    next->stats = FeedbackStats{};
  }
  catch (const std::bad_alloc&)
  {
    return false;
  }
  catch (...)
  {
    return false;
  }

  _state = std::move(next);
  return true;
}


bool FeedbackConvolver::setFeedback(const Sample* feedback)
{
  if (!_state || _state->channels == 0 || feedback == NULL)
  {
    return false;
  }

  State& state = *_state;
  const size_t channels = state.channels;
  if (!AllFinite(feedback, channels * channels) ||
      !IsStable(state.irL1.data(), feedback, channels))
  {
    return false;
  }

  std::copy(feedback, feedback + channels * channels, state.feedback.begin());
  return true;
}


void FeedbackConvolver::process(const Sample* const* input, Sample* const* output, size_t frames)
{
  if (frames == 0)
  {
    return;
  }

  if (!_state || _state->channels == 0)
  {
    // No configuration: the provided outputs are silent and nothing advances.
    for (size_t i=0; i<_zeroChannels; ++i)
    {
      if (output && output[i])
      {
        ::memset(output[i], 0, frames * sizeof(Sample));
      }
    }
    return;
  }

  State& state = *_state;
  const size_t channels = state.channels;
  const size_t B = state.blockSize;
  const size_t irLen = state.irLen;
  const size_t directTaps = state.directTaps;
  const size_t ringLen = state.ringLen;
  const bool tailEnabled = state.tailEnabled;

  double* lhs = state.lhs.data();
  double* rhs = state.rhs.data();
  double past[kMaxChannelsM];
  double h0[kMaxChannelsM];
  double solved[kMaxChannelsM];
  double feedback[kMaxChannelsM * kMaxChannelsM];

  for (size_t i=0; i<channels; ++i)
  {
    h0[i] = static_cast<double>(state.ir[i*irLen]);
    for (size_t j=0; j<channels; ++j)
    {
      feedback[i*channels+j] = static_cast<double>(state.feedback[i*channels+j]);
    }
  }

  size_t frameInBlock = state.stagingFill;
  for (size_t n=0; n<frames; ++n)
  {
    // --- Read the complete input frame before touching any output, so that
    // --- cross-channel aliasing such as output[0] == input[1] is safe.
    for (size_t i=0; i<channels; ++i)
    {
      const double x = (input && input[i]) ? static_cast<double>(input[i][n]) : 0.0;
      rhs[i] = x;
    }

    // --- Past contribution of already committed u values (taps >= 1).
    for (size_t i=0; i<channels; ++i)
    {
      const Sample* irRow = state.ir.data() + i*irLen;
      const Sample* histRow = state.history.data() + i*ringLen;
      double pastValue = tailEnabled ? static_cast<double>(state.tailPending[i*B + frameInBlock]) : 0.0;

      size_t pos = state.historyPos;
      for (size_t k=1; k<directTaps; ++k)
      {
        pos = (pos == 0) ? (ringLen - 1) : (pos - 1);
        pastValue += static_cast<double>(irRow[k]) * static_cast<double>(histRow[pos]);
      }
      past[i] = pastValue;
    }

    // --- Simultaneous solve of u for this whole frame:
    //     (I - F * diag(h0)) u = x + F * past
    for (size_t i=0; i<channels; ++i)
    {
      double bi = rhs[i];
      for (size_t j=0; j<channels; ++j)
      {
        bi += feedback[i*channels+j] * past[j];
      }
      state.rhs[i] = bi;

      for (size_t j=0; j<channels; ++j)
      {
        lhs[i*channels+j] = (i == j ? 1.0 : 0.0) - feedback[i*channels+j] * h0[j];
      }
    }

    SolveLinearSystem(lhs, state.rhs.data(), channels);

    for (size_t i=0; i<channels; ++i)
    {
      solved[i] = state.rhs[i];
    }

    // --- y = h0*u + past ; output and commit the solved u afterwards.
    for (size_t i=0; i<channels; ++i)
    {
      const double y = h0[i] * solved[i] + past[i];
      if (output && output[i])
      {
        output[i][n] = static_cast<Sample>(y);
      }
    }

    for (size_t i=0; i<channels; ++i)
    {
      state.history[i*ringLen + state.historyPos] = static_cast<Sample>(solved[i]);
      if (tailEnabled)
      {
        state.staging[i*B + frameInBlock] = static_cast<Sample>(solved[i]);
      }
    }

    state.historyPos = (state.historyPos + 1 == ringLen) ? 0 : (state.historyPos + 1);
    ++frameInBlock;

    if (tailEnabled && frameInBlock == B)
    {
      // Exactly B solved u frames per channel: commit one long-tail block per
      // channel.  The kernel output belongs to the following block and is
      // precalculated here, keeping the zero-latency guarantee.
      frameInBlock = 0;
      for (size_t i=0; i<channels; ++i)
      {
        state.core[i].process(state.staging.data() + i*B,
                              state.tailPending.data() + i*B,
                              B);
      }
      state.stats.tailBlocks += channels;
    }
  }

  state.stagingFill = tailEnabled ? frameInBlock : 0;
  state.stats.frames += frames;
}


void FeedbackConvolver::reset()
{
  if (!_state || _state->channels == 0)
  {
    return;
  }

  State& state = *_state;
  std::fill(state.history.begin(), state.history.end(), Sample(0));
  state.historyPos = 0;
  if (state.tailEnabled)
  {
    for (size_t i=0; i<state.channels; ++i)
    {
      state.core[i].clearHistory();
    }
    std::fill(state.staging.begin(), state.staging.end(), Sample(0));
    std::fill(state.tailPending.begin(), state.tailPending.end(), Sample(0));
  }
  state.stagingFill = 0;
  state.stats = FeedbackStats{};
}


FeedbackStats FeedbackConvolver::stats() const
{
  return _state ? _state->stats : FeedbackStats{};
}

} // End of namespace fftconvolver
