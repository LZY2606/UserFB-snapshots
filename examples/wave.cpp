// Builds two 64x64 P6 images showing a slit aperture and its periodic
// angular-spectrum propagation, using the real TriangleDrawer fragment
// capture. Usage: wave <output-directory>
#include "src/WaveStack.h"
#include "src/TriangleDrawer.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace al::graphics;

namespace {

const unsigned kSize = 64;
const double kPitch = 1.0;
const double kWavelength = 4.0;

WaveMask facet(double x0, double y0, double x1, double y1,
               double x2, double y2, std::complex<double> transmission)
{
  WaveMask mask;
  mask.triangle = Triangle(
    Vertex4f(Vector4f(static_cast<float>(x0), static_cast<float>(y0), 0, 1)),
    Vertex4f(Vector4f(static_cast<float>(x1), static_cast<float>(y1), 0, 1)),
    Vertex4f(Vector4f(static_cast<float>(x2), static_cast<float>(y2), 0, 1)));
  mask.transmission = transmission;
  return mask;
}

// The slit: an opaque plate across the middle with a narrow opening. The
// opening is transparent (transmission 1) and the plate blocks (0). The two
// triangles per rectangle follow the BARYCENTRIC winding used elsewhere.
void addRectangle(std::vector<WaveMask>& masks,
                  double x0, double y0, double x1, double y1,
                  std::complex<double> transmission)
{
  masks.push_back(facet(x0, y0, x0, y1, x1, y1, transmission));
  masks.push_back(facet(x0, y0, x1, y1, x1, y0, transmission));
}

double power(const std::vector<std::complex<double>>& field)
{
  double total = 0.0;
  for (std::size_t k = 0; k < field.size(); ++k) {
    total += std::norm(field[k]);
  }
  return total;
}

bool writePpm(const std::string& path, ImageData& image)
{
  FILE* file = std::fopen(path.c_str(), "wb");
  if (!file) {
    return false;
  }
  std::fprintf(file, "P6\n%u %u\n255\n", image.width(), image.height());
  const unsigned char* bytes = image.data();
  const std::size_t pixels =
    static_cast<std::size_t>(image.width()) * image.height();
  std::vector<unsigned char> rgb(pixels * 3);
  for (std::size_t k = 0; k < pixels; ++k) {
    rgb[k * 3 + 0] = bytes[k * 4 + 0];
    rgb[k * 3 + 1] = bytes[k * 4 + 1];
    rgb[k * 3 + 2] = bytes[k * 4 + 2];
  }
  const bool ok =
    std::fwrite(rgb.data(), 1, rgb.size(), file) == rgb.size();
  std::fclose(file);
  return ok;
}

} // namespace

int main(int argc, char** argv)
{
  if (argc < 2) {
    std::fprintf(stderr, "usage: wave <output-directory>\n");
    return 1;
  }
  const std::string directory = argv[1];

  // Plane wave incident on the aperture plate.
  std::vector<std::complex<double>> incident(
    static_cast<std::size_t>(kSize) * kSize, std::complex<double>(1.0, 0.0));
  WaveStack stack(kSize, kPitch, kWavelength, incident);

  // Opaque plate across the image with a slit from x=28 to x=36.
  std::vector<WaveMask> aperture;
  addRectangle(aperture, 0, 24, 28, 40, std::complex<double>(0.0, 0.0));
  addRectangle(aperture, 36, 24, 64, 40, std::complex<double>(0.0, 0.0));

  // A thin phase step placed after the slit changes the interference.
  std::vector<WaveMask> phasePlate;
  addRectangle(phasePlate, 0, 0, kSize, 32, std::polar(1.0, 0.9));

  const double before = power(stack.field());

  // Aperture captured at the plate, then propagated. This is the same
  // capture path used for the wave stack's own screen layers.
  stack.step(0.0, aperture);
  const double afterAperture = power(stack.field());
  stack.step(12.0, std::vector<WaveMask>());
  const double afterPropagation = power(stack.field());
  // The phase step is applied at the second screen, then a further
  // propagation turns that phase change into a visible shift of fringes.
  stack.step(6.0, phasePlate);
  const double afterPlate = power(stack.field());
  stack.step(12.0, std::vector<WaveMask>());
  const double afterFinal = power(stack.field());

  // Aperture image: the captured mask itself, quantised to bytes. A white
  // base plane wave makes blocked pixels black and the slit white.
  ImageData apertureImage(kSize, kSize);
  apertureImage.fill(ImageData::makePixel(255, 255, 255, 255));
  {
    // Re-run the same capture on a fresh plane wave so the aperture has its
    // own field snapshot; the display stack never aliases `stack`.
    std::vector<std::complex<double>> ones(
      static_cast<std::size_t>(kSize) * kSize, std::complex<double>(1.0, 0.0));
    WaveStack captured(kSize, kPitch, kWavelength, ones);
    captured.step(0.0, aperture);
    captured.modulate(apertureImage);
  }

  ImageData propagatedImage(kSize, kSize);
  {
    // Peak-normalise the final intensity so both the dark gaps and the
    // fringe maxima are visible in the 8-bit image.
    const std::vector<double> intensity = stack.intensity();
    double peak = 0.0;
    for (std::size_t k = 0; k < intensity.size(); ++k) {
      if (intensity[k] > peak) {
        peak = intensity[k];
      }
    }
    const double scale = peak > 0.0 ? 1.0 / peak : 0.0;
    for (unsigned y = 0; y < kSize; ++y) {
      for (unsigned x = 0; x < kSize; ++x) {
        const std::size_t k = static_cast<std::size_t>(y) * kSize + x;
        const double level = intensity[k] * scale;
        const unsigned char v = static_cast<unsigned char>(
          std::min(255.0, std::round(level * 255.0)));
        propagatedImage.setPixel(x, y, ImageData::makePixel(v, v, v, 255));
      }
    }
  }

  const std::string aperturePath = directory + "/aperture.ppm";
  const std::string propagatedPath = directory + "/propagated.ppm";
  if (!writePpm(aperturePath, apertureImage) ||
      !writePpm(propagatedPath, propagatedImage)) {
    std::fprintf(stderr, "wave: could not write images to %s\n",
                 directory.c_str());
    return 2;
  }

  std::printf("WAVE_POWER before=%.6f after_aperture=%.6f "
              "after_propagation=%.6f after_phase_plate=%.6f "
              "after_final=%.6f\n",
              before, afterAperture, afterPropagation, afterPlate, afterFinal);
  std::printf("WAVE_STATS fft_passes=%zu masked_pixels=%zu "
              "fragment_visits=%zu\n",
              stack.stats().fft_passes, stack.stats().masked_pixels,
              stack.stats().fragment_visits);
  std::printf("WAVE_IMAGES %s %s\n", aperturePath.c_str(),
              propagatedPath.c_str());
  return 0;
}
