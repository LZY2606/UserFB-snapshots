#include "WaveStack.h"
#include "TriangleDrawer.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace al { namespace graphics {

namespace {

const double kPi = 3.14159265358979323846264338327950288;

bool isPowerOfTwo(unsigned v)
{
  return v && !(v & (v - 1));
}

bool isFinite(const std::complex<double>& z)
{
  return std::isfinite(z.real()) && std::isfinite(z.imag());
}

// Iterative in-place radix-2 FFT. The forward transform uses
// exp(-i 2 pi k j / n), the inverse uses exp(+i 2 pi k j / n). Scaling is
// applied once after the two-dimensional inverse, not per one-dimensional
// pass.
void fft1d(std::complex<double>* data, std::size_t stride, unsigned n,
           bool inverse)
{
  for (unsigned i = 1, j = 0; i < n; ++i) {
    unsigned bit = n >> 1;
    for (; j & bit; bit >>= 1) {
      j ^= bit;
    }
    j ^= bit;
    if (i < j) {
      std::swap(data[i * stride], data[j * stride]);
    }
  }

  for (unsigned len = 2; len <= n; len <<= 1) {
    const double angle = (inverse ? 2.0 : -2.0) * kPi / len;
    const unsigned half = len >> 1;
    for (unsigned i = 0; i < n; i += len) {
      std::complex<double> w(1.0, 0.0);
      const std::complex<double> wStep(std::cos(angle), std::sin(angle));
      for (unsigned k = 0; k < half; ++k) {
        const std::complex<double> u = data[(i + k) * stride];
        const std::complex<double> v = data[(i + k + half) * stride] * w;
        data[(i + k) * stride] = u + v;
        data[(i + k + half) * stride] = u - v;
        w *= wStep;
      }
    }
  }
}

struct CaptureContext
{
  std::vector<unsigned char>* owner;
  std::vector<std::complex<double>>* layerField;
  std::complex<double> transmission;
  std::size_t* maskedPixels;
  std::size_t* fragmentVisits;
  unsigned n;
};

// Installed on TriangleDrawer as its optional fragment hook. Every candidate
// fragment submitted by the BARYCENTRIC path lands here, including repeats
// from overlapping facets. The first facet (lowest input index) owns a pixel;
// it is the only one whose transmission is applied.
void captureFragment(void* userData, int x, int y)
{
  CaptureContext* ctx = static_cast<CaptureContext*>(userData);
  ++(*ctx->fragmentVisits);
  if (x < 0 || y < 0 ||
      x >= static_cast<int>(ctx->n) || y >= static_cast<int>(ctx->n)) {
    return;
  }
  const std::size_t index =
    static_cast<std::size_t>(y) * ctx->n + static_cast<std::size_t>(x);
  if ((*ctx->owner)[index]) {
    return;
  }
  (*ctx->owner)[index] = 1;
  ++(*ctx->maskedPixels);
  (*ctx->layerField)[index] *= ctx->transmission;
}

void validateMask(const WaveMask& mask)
{
  if (!isFinite(mask.transmission)) {
    throw std::invalid_argument("WaveStack: transmission must be finite");
  }
  // Accept the unit circle despite rounding in std::polar / complex
  // arithmetic, but reject anything genuinely above one.
  if (std::abs(mask.transmission) > 1.0 + 1e-12) {
    throw std::invalid_argument("WaveStack: |transmission| must not exceed "
                                "one");
  }
  for (int v = 0; v < 3; ++v) {
    if (!std::isfinite(mask.triangle[v].x()) ||
        !std::isfinite(mask.triangle[v].y())) {
      throw std::invalid_argument("WaveStack: triangle coordinates must be "
                                  "finite");
    }
  }
}

} // namespace

WaveStack::WaveStack(unsigned n, double pitch, double wavelength,
                     const std::vector<std::complex<double>>& incident)
: n_(0)
, pitch_(0)
, wavelength_(0)
, field_()
, stats_()
{
  if (n < 2 || n > 512 || !isPowerOfTwo(n)) {
    throw std::invalid_argument("WaveStack: n must be a power of two in "
                                "[2, 512]");
  }
  if (!std::isfinite(pitch) || !std::isfinite(wavelength) ||
      pitch <= 0.0 || wavelength <= 0.0) {
    throw std::invalid_argument("WaveStack: pitch and wavelength must be "
                                "finite and positive");
  }
  const std::size_t samples = static_cast<std::size_t>(n) * n;
  if (incident.size() != samples) {
    throw std::invalid_argument("WaveStack: incident size must be n*n");
  }
  for (std::size_t k = 0; k < incident.size(); ++k) {
    if (!isFinite(incident[k])) {
      throw std::invalid_argument("WaveStack: incident must be finite");
    }
  }
  n_ = n;
  pitch_ = pitch;
  wavelength_ = wavelength;
  field_ = incident; // copied; the caller's vector is not aliased
}

std::vector<double> WaveStack::intensity() const
{
  std::vector<double> out(field_.size());
  for (std::size_t k = 0; k < field_.size(); ++k) {
    const double re = field_[k].real();
    const double im = field_[k].imag();
    out[k] = re * re + im * im;
  }
  return out;
}

void WaveStack::step(double distance, const std::vector<WaveMask>& masks)
{
  if (!std::isfinite(distance) || distance < 0.0) {
    throw std::invalid_argument("WaveStack: distance must be finite and "
                                "non-negative");
  }
  // Validate the layer before touching the field so a rejected step is
  // transactional.
  for (std::size_t i = 0; i < masks.size(); ++i) {
    validateMask(masks[i]);
  }

  if (distance > 0.0) {
    propagate(distance);
    stats_.fft_passes += 2;
  }

  if (!masks.empty()) {
    applyMasks(masks);
  }
}

void WaveStack::fft2d(bool inverse)
{
  const unsigned n = n_;
  for (unsigned y = 0; y < n; ++y) {
    fft1d(field_.data() + static_cast<std::size_t>(y) * n, 1, n, inverse);
  }
  for (unsigned x = 0; x < n; ++x) {
    fft1d(field_.data() + x, n, n, inverse);
  }
  if (inverse) {
    const double scale = 1.0 / (static_cast<double>(n) * n);
    for (std::size_t k = 0; k < field_.size(); ++k) {
      field_[k] *= scale;
    }
  }
}

void WaveStack::propagate(double distance)
{
  fft2d(false);

  const unsigned n = n_;
  const double cell = static_cast<double>(n) * pitch_;
  const double wavelengthSquared = wavelength_ * wavelength_;
  for (unsigned ky = 0; ky < n; ++ky) {
    // FFT ordering maps unsigned frequency indices onto [-n/2, n/2).
    const double fy = (ky < n / 2 ? static_cast<double>(ky)
                                  : static_cast<double>(ky) - n) / cell;
    for (unsigned kx = 0; kx < n; ++kx) {
      const double fx = (kx < n / 2 ? static_cast<double>(kx)
                                    : static_cast<double>(kx) - n) / cell;
      const double q = 1.0 - wavelengthSquared * (fx * fx + fy * fy);
      std::complex<double>& sample =
        field_[static_cast<std::size_t>(ky) * n + kx];
      if (q >= 0.0) {
        const double phase =
          2.0 * kPi * distance * std::sqrt(q) / wavelength_;
        sample *= std::exp(std::complex<double>(0.0, phase));
      } else {
        // Evanescent wave: a real exponential decay with no phase ramp.
        const double decay =
          -2.0 * kPi * distance * std::sqrt(-q) / wavelength_;
        sample *= std::exp(decay);
      }
    }
  }

  fft2d(true);
}

void WaveStack::applyMasks(const std::vector<WaveMask>& masks)
{
  // TriangleDrawer's BARYCENTRIC path is run once per facet on a scratch
  // image, using its production fragment hook. The coverage rule, pixel
  // centres, and clipping are therefore exactly the renderer's. The complex
  // transmission never goes through an 8-bit pixel; it is kept out of band.
  const unsigned n = n_;
  ImageData scratch(n, n);
  TriangleDrawer drawer;
  drawer.algo = TriangleDrawer::BARYCENTRIC;
  drawer.drawMode = TriangleDrawer::DRAW_SOLID;
  drawer.lightsStyle = TriangleDrawer::LIGHTS_STYLE_NONE;
  drawer.depthBuffer = 0;
  drawer.textureImageData = 0;

  std::vector<unsigned char> owner(static_cast<std::size_t>(n) * n, 0);
  std::vector<std::complex<double>> layerField(field_);
  std::size_t maskedPixels = 0;
  std::size_t fragmentVisits = 0;

  for (std::size_t i = 0; i < masks.size(); ++i) {
    const Triangle& source = masks[i].triangle;

    // Degenerate (zero-area) facets have no coverage.
    const double ax = source[0].x();
    const double ay = source[0].y();
    const double bx = source[1].x();
    const double by = source[1].y();
    const double cx = source[2].x();
    const double cy = source[2].y();
    const double area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
    if (area == 0.0) {
      continue;
    }

    Triangle t(source);
    for (int v = 0; v < 3; ++v) {
      t[v].pos = Vector4f(t[v].x(), t[v].y(), 0.0f, 1.0f);
    }
    t.color = ImageData::makePixel(255, 255, 255, 255);

    CaptureContext ctx;
    ctx.owner = &owner;
    ctx.layerField = &layerField;
    ctx.transmission = masks[i].transmission;
    ctx.maskedPixels = &maskedPixels;
    ctx.fragmentVisits = &fragmentVisits;
    ctx.n = n;

    TriangleDrawer::FragmentCapture capture;
    capture.emit = &captureFragment;
    capture.userData = &ctx;
    drawer.fragmentCapture = &capture;

    drawer.triangle(scratch, t);

    drawer.fragmentCapture = 0;
  }

  field_ = layerField;
  stats_.masked_pixels += maskedPixels;
  stats_.fragment_visits += fragmentVisits;
}

void WaveStack::modulate(ImageData& image) const
{
  const unsigned w = image.width();
  const unsigned h = image.height();
  if (w != n_ || h != n_) {
    throw std::invalid_argument("WaveStack: image dimensions must match n");
  }
  const std::vector<double> values = intensity();
  unsigned char* bytes = image.data();
  for (unsigned y = 0; y < h; ++y) {
    for (unsigned x = 0; x < w; ++x) {
      const std::size_t index = static_cast<std::size_t>(y) * w + x;
      const double level = values[index];
      for (int c = 0; c < 3; ++c) {
        const std::size_t offset = index * ImageData::BYTES_PER_PIXEL + c;
        double scaled = bytes[offset] * level;
        // Saturate before rounding: intensity is unbounded and lround on an
        // out-of-range value would be undefined.
        if (!(scaled > 0.0)) {
          scaled = 0.0; // also maps NaN to zero
        } else if (scaled > 255.0) {
          scaled = 255.0;
        }
        bytes[offset] = static_cast<unsigned char>(std::lround(scaled));
      }
    }
  }
}

} // namespace al
} // namespace graphics
