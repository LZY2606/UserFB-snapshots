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

#ifndef _FFTCONVOLVER_CONVOLVERCORE_H
#define _FFTCONVOLVER_CONVOLVERCORE_H

#include "AudioFFT.h"
#include "Utilities.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>
#include <vector>


namespace fftconvolver
{

namespace detail
{

/**
* @brief Counters for the actual AudioFFT transforms performed by the
* partitioned production kernel.
*
* They are used by the test-suite to verify that long tails advance in whole
* blocks instead of being recomputed for every host callback or sample.
*/
struct AudioFFTTransformCounts
{
  unsigned long long forward;
  unsigned long long inverse;

  AudioFFTTransformCounts() : forward(0), inverse(0) {}
};


inline AudioFFTTransformCounts& audioFFTTransformCounts()
{
  static AudioFFTTransformCounts counts;
  return counts;
}


inline void resetAudioFFTTransformCounts()
{
  AudioFFTTransformCounts& counts = audioFFTTransformCounts();
  counts.forward = 0;
  counts.inverse = 0;
}

} // End of namespace detail


/**
* @class ConvolverCore
* @brief Production partitioned-convolution kernel shared by FFTConvolver and
*        FeedbackConvolver.
*
* The kernel owns the impulse-response partition spectra, the circular list of
* input block spectra and the overlap buffer.  FFTConvolver drives it with
* arbitrarily sized streaming calls (keeping the historical behaviour of that
* class).  FeedbackConvolver drives it with exactly one full block at every
* long-tail commit, so one forward and one inverse AudioFFT transform happen
* per committed block and channel.
*
* Processing never allocates.  reset() discards the configuration, while
* clearHistory() keeps the partition spectra (and the FFT plan) and only clears
* the PCM state - the latter is used by FeedbackConvolver::reset().
*/
class ConvolverCore
{
public:
  ConvolverCore() :
    _blockSize(0),
    _segSize(0),
    _segCount(0),
    _fftComplexSize(0),
    _segments(),
    _segmentsIR(),
    _fftBuffer(),
    _fft(),
    _preMultiplied(),
    _conv(),
    _overlap(),
    _current(0),
    _inputBuffer(),
    _inputBufferFill(0)
  {
  }

  ~ConvolverCore()
  {
    reset();
  }

  /**
  * @brief Initializes the kernel (allocates all runtime buffers)
  */
  bool init(size_t blockSize, const Sample* ir, size_t irLen, bool trimTrailingZeros = true)
  {
    reset();

    if (blockSize == 0)
    {
      return false;
    }

    if (trimTrailingZeros)
    {
      // Ignore zeros at the end of the impulse response because they only waste computation time
      while (irLen > 0 && ::fabs(ir[irLen-1]) < 0.000001f)
      {
        --irLen;
      }
    }

    if (irLen == 0)
    {
      return true;
    }

    _blockSize = NextPowerOf2(blockSize);
    _segSize = 2 * _blockSize;
    _segCount = static_cast<size_t>(::ceil(static_cast<float>(irLen) / static_cast<float>(_blockSize)));
    _fftComplexSize = audiofft::AudioFFT::ComplexSize(_segSize);
    _segments.reserve(_segCount);
    _segmentsIR.reserve(_segCount);

    // FFT
    _fft.init(_segSize);
    _fftBuffer.resize(_segSize);

    // Prepare segments
    for (size_t i=0; i<_segCount; ++i)
    {
      _segments.push_back(new SplitComplex(_fftComplexSize));
    }

    // Keep _segCount in sync so that a partial configuration can be released by reset()
    _segCount = _segments.size();

    // Prepare IR
    for (size_t i=0; i<_segCount; ++i)
    {
      SplitComplex* segment = new SplitComplex(_fftComplexSize);
      const size_t remaining = irLen - (i * _blockSize);
      const size_t sizeCopy = (remaining >= _blockSize) ? _blockSize : remaining;
      CopyAndPad(_fftBuffer, &ir[i*_blockSize], sizeCopy);
      detail::AudioFFTTransformCounts& counts = detail::audioFFTTransformCounts();
      ++counts.forward;
      _fft.fft(_fftBuffer.data(), segment->re(), segment->im());
      _segmentsIR.push_back(segment);
    }

    // Prepare convolution buffers
    _preMultiplied.resize(_fftComplexSize);
    _conv.resize(_fftComplexSize);
    _overlap.resize(_blockSize);

    // Prepare input buffer
    _inputBuffer.resize(_blockSize);
    _inputBufferFill = 0;

    // Reset current position
    _current = 0;

    return true;
  }

  /**
  * @brief Resets the kernel and discards the configuration (old FFTConvolver behaviour)
  */
  void reset()
  {
    // Iterate over the vectors rather than _segCount so that a partially
    // constructed configuration (e.g. after a failed allocation) is cleaned
    // up safely as well.
    for (size_t i=0; i<_segments.size(); ++i)
    {
      delete _segments[i];
    }
    for (size_t i=0; i<_segmentsIR.size(); ++i)
    {
      delete _segmentsIR[i];
    }

    _blockSize = 0;
    _segSize = 0;
    _segCount = 0;
    _fftComplexSize = 0;
    _segments.clear();
    _segmentsIR.clear();
    _fftBuffer.clear();
    _fft.init(0);
    _preMultiplied.clear();
    _conv.clear();
    _overlap.clear();
    _current = 0;
    _inputBuffer.clear();
    _inputBufferFill = 0;
  }

  /**
  * @brief Clears all PCM state while retaining the impulse response
  *
  * Performs no allocation or deallocation.
  */
  void clearHistory()
  {
    for (size_t i=0; i<_segCount; ++i)
    {
      _segments[i]->setZero();
    }
    _preMultiplied.setZero();
    _conv.setZero();
    _overlap.setZero();
    _inputBuffer.setZero();
    _inputBufferFill = 0;
    _current = 0;
  }

  /**
  * @brief Convolves arbitrary amounts of input (streaming, historical behaviour)
  */
  void process(const Sample* input, Sample* output, size_t len)
  {
    if (_segCount == 0)
    {
      ::memset(output, 0, len * sizeof(Sample));
      return;
    }

    size_t processed = 0;
    while (processed < len)
    {
      const bool inputBufferWasEmpty = (_inputBufferFill == 0);
      const size_t processing = std::min(len-processed, _blockSize-_inputBufferFill);
      const size_t inputBufferPos = _inputBufferFill;
      ::memcpy(_inputBuffer.data()+inputBufferPos, input+processed, processing * sizeof(Sample));

      // Forward FFT
      CopyAndPad(_fftBuffer, &_inputBuffer[0], _blockSize);
      {
        detail::AudioFFTTransformCounts& counts = detail::audioFFTTransformCounts();
        ++counts.forward;
      }
      _fft.fft(_fftBuffer.data(), _segments[_current]->re(), _segments[_current]->im());

      // Complex multiplication
      if (inputBufferWasEmpty)
      {
        _preMultiplied.setZero();
        for (size_t i=1; i<_segCount; ++i)
        {
          const size_t indexIr = i;
          const size_t indexAudio = (_current + i) % _segCount;
          ComplexMultiplyAccumulate(_preMultiplied, *_segmentsIR[indexIr], *_segments[indexAudio]);
        }
      }
      _conv.copyFrom(_preMultiplied);
      ComplexMultiplyAccumulate(_conv, *_segments[_current], *_segmentsIR[0]);

      // Backward FFT
      {
        detail::AudioFFTTransformCounts& counts = detail::audioFFTTransformCounts();
        ++counts.inverse;
      }
      _fft.ifft(_fftBuffer.data(), _conv.re(), _conv.im());

      // Add overlap
      Sum(output+processed, _fftBuffer.data()+inputBufferPos, _overlap.data()+inputBufferPos, processing);

      // Input buffer full => Next block
      _inputBufferFill += processing;
      if (_inputBufferFill == _blockSize)
      {
        // Input buffer is empty again now
        _inputBuffer.setZero();
        _inputBufferFill = 0;

        // Save the overlap
        ::memcpy(_overlap.data(), _fftBuffer.data()+_blockSize, _blockSize * sizeof(Sample));

        // Update current segment
        _current = (_current > 0) ? (_current - 1) : (_segCount - 1);
      }

      processed += processing;
    }
  }

private:
  size_t _blockSize;
  size_t _segSize;
  size_t _segCount;
  size_t _fftComplexSize;
  std::vector<SplitComplex*> _segments;
  std::vector<SplitComplex*> _segmentsIR;
  SampleBuffer _fftBuffer;
  audiofft::AudioFFT _fft;
  SplitComplex _preMultiplied;
  SplitComplex _conv;
  SampleBuffer _overlap;
  size_t _current;
  SampleBuffer _inputBuffer;
  size_t _inputBufferFill;

  // Prevent uncontrolled usage
  ConvolverCore(const ConvolverCore&);
  ConvolverCore& operator=(const ConvolverCore&);
};

} // End of namespace fftconvolver

#endif // Header guard
