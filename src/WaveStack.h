#ifndef ANDREW_LIM_GRAPHICS_WAVESTACK_H
#define ANDREW_LIM_GRAPHICS_WAVESTACK_H
#include "Triangle.h"
#include "ImageData.h"
#include <complex>
#include <cstddef>
#include <vector>

namespace al { namespace graphics {

// One layer of phase-screen facets. The triangle is given in the same
// screen-space coordinates as TriangleDrawer::BARYCENTRIC (pixel centres).
// All vertices are treated as w=1, z=0. The complex transmission is applied
// to every pixel covered by the triangle that has no earlier owner in the
// same layer. |transmission| must not exceed one.
struct WaveMask
{
  Triangle triangle;
  std::complex<double> transmission = std::complex<double>(1.0, 0.0);
};

struct WaveStackStats
{
  std::size_t fft_passes = 0;
  std::size_t masked_pixels = 0;
  std::size_t fragment_visits = 0;
};

// Off-axis (angular spectrum) propagation of a sampled complex field.
//
// The field is n*n samples ordered y*n+x. Pitch and wavelength share one
// length unit. Propagation is periodic in both axes: the discrete angular
// spectrum wraps at the grid edges, so energy leaving one side re-enters the
// opposite side. A positive distance costs exactly two 2D radix-2 FFT passes;
// distance zero is an exact skip.
class WaveStack
{
public:
  WaveStack(unsigned n, double pitch, double wavelength,
            const std::vector<std::complex<double>>& incident);

  // Propagate by distance, then apply the transmission of this layer.
  // Masks are owned by the earliest index when several cover one pixel.
  void step(double distance, const std::vector<WaveMask>& masks);

  const std::vector<std::complex<double>>& field() const { return field_; }
  std::vector<double> intensity() const;
  WaveStackStats stats() const { return stats_; }

  // Final display quantisation only: multiplies each RGB byte of a same-sized
  // image by the current intensity, rounds and saturates at 255. Alpha is
  // left untouched and the complex field is never modified.
  void modulate(ImageData& image) const;

private:
  void fft2d(bool inverse);
  void propagate(double distance);
  void applyMasks(const std::vector<WaveMask>& masks);

  unsigned n_;
  double pitch_;
  double wavelength_;
  std::vector<std::complex<double>> field_;
  WaveStackStats stats_;
}; // class WaveStack

} // namespace al
} // namespace graphics

#endif
