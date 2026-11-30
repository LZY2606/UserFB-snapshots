#pragma once

#include <algorithm>
#include <cassert>
#include <cmath>
#include <complex>
#include <span>
#include <tuple>
#include <vector>

#include <StftPitchShift/Arctangent.h>

namespace stftpitchshift
{
  template<class T>
  class Vocoder
  {

  public:

    Vocoder(const size_t framesize, const size_t hopsize, const double samplerate) :
      Vocoder(std::make_tuple(framesize, framesize), hopsize, samplerate)
    {
    }

    Vocoder(const std::tuple<size_t, size_t> framesize, const size_t hopsize, const double samplerate) :
      framesize(std::get<0>(framesize)),
      hopsize(hopsize)
    {
      const double pi = 2.0 * std::acos(-1.0);

      const size_t dftsize = std::get<0>(framesize) / 2 + 1;

      stft_freq_inc = samplerate / std::get<0>(framesize);

      encode_phase_buffer.resize(dftsize);
      decode_phase_buffer.resize(dftsize);
      decode_phase_offset.resize(dftsize);

      if (std::get<1>(framesize) != std::get<0>(framesize))
      {
        for (size_t i = 0; i < dftsize; ++i)
        {
          // compensate asymmetric synthesis window by virtual time shifting #38
          decode_phase_offset[i] = pi * i * std::get<1>(framesize) / dftsize;
        }
      }
    }

    void encode(const std::span<std::complex<T>> dft)
    {
      encode(dft, static_cast<double>(hopsize));
    }

    // Same as encode(dft) but with an explicit analysis frame distance,
    // as required by the TimeWarp module. The fixed hop variant above
    // delegates to this one, so both share the very same phase math.

    void encode(const std::span<std::complex<T>> dft, const double hop)
    {
      assert(dft.size() == encode_phase_buffer.size());

      const double pi = 2.0 * std::acos(-1.0);
      const double stft_phase_inc = pi * hop / framesize;

      double frequency,
             phase,
             delta,
             j;

      for (size_t i = 0; i < dft.size(); ++i)
      {
        phase = angle(dft[i]);

        delta = phase - encode_phase_buffer[i];
        encode_phase_buffer[i] = phase;

        j = wrap(delta - i * stft_phase_inc) / stft_phase_inc;

        frequency = (i + j) * stft_freq_inc;

        dft[i] = std::complex<T>(
          std::abs(dft[i]),
          static_cast<T>(frequency));
      }
    }

    void decode(const std::span<std::complex<T>> dft)
    {
      decode(dft, static_cast<double>(hopsize));
    }

    // Same as decode(dft) but with an explicit synthesis frame distance,
    // as required by the TimeWarp module. The fixed hop variant above
    // delegates to this one, so both share the very same phase math.

    void decode(const std::span<std::complex<T>> dft, const double hop)
    {
      assert(dft.size() == decode_phase_buffer.size());

      const double pi = 2.0 * std::acos(-1.0);
      const double stft_phase_inc = pi * hop / framesize;

      double frequency,
             phase,
             delta,
             j;

      for (size_t i = 0; i < dft.size(); ++i)
      {
        frequency = dft[i].imag();

        j = (frequency - i * stft_freq_inc) / stft_freq_inc;

        delta = (i + j) * stft_phase_inc;

        decode_phase_buffer[i] += delta;
        phase = decode_phase_buffer[i];

        phase -= decode_phase_offset[i]; // #38

        dft[i] = std::polar<T>(
          dft[i].real(),
          static_cast<T>(phase));
      }
    }

    void reset()
    {
      std::fill(encode_phase_buffer.begin(), encode_phase_buffer.end(), 0.0);
      std::fill(decode_phase_buffer.begin(), decode_phase_buffer.end(), 0.0);
    }

  private:

    const size_t framesize;
    const size_t hopsize;

    double stft_freq_inc;

    std::vector<double> encode_phase_buffer;
    std::vector<double> decode_phase_buffer;
    std::vector<double> decode_phase_offset;

    inline static double angle(const std::complex<double>& z)
    {
      #if defined(ENABLE_ARCTANGENT_APPROXIMATION)
        return Arctangent::atan2(z);
      #else
        return std::arg(z);
      #endif
    }

    inline static double wrap(const double phase)
    {
      const double pi = 2.0 * 3.14159265358979323846;

      return phase - pi * std::floor(phase / pi + 0.5);
    }

  };
}
