#include "src/WaveStack.h"
#include "src/TriangleDrawer.h"
#include "src/ClipSpace.h"
#include "task_support/check.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <vector>

using namespace al::graphics;

namespace {

const double kPi = 3.14159265358979323846264338327950288;
typedef std::complex<double> Complex;

Complex tone(unsigned n, int kx, int ky, unsigned x, unsigned y)
{
  const double phase = 2.0 * kPi *
    (static_cast<double>(kx) * x + static_cast<double>(ky) * y) / n;
  return Complex(std::cos(phase), std::sin(phase));
}

// Small independent O(n^4) direct DFT reference for propagation. It follows
// the same periodic angular-spectrum definition but is not the radix-2 path
// under test.
std::vector<Complex> directPropagate(const std::vector<Complex>& in,
                                     unsigned n, double pitch,
                                     double wavelength, double distance)
{
  const double cell = static_cast<double>(n) * pitch;
  std::vector<Complex> spectrum(static_cast<std::size_t>(n) * n);
  for (unsigned ky = 0; ky < n; ++ky) {
    for (unsigned kx = 0; kx < n; ++kx) {
      Complex sum(0.0, 0.0);
      for (unsigned y = 0; y < n; ++y) {
        for (unsigned x = 0; x < n; ++x) {
          const double phase = -2.0 * kPi *
            (static_cast<double>(kx) * x + static_cast<double>(ky) * y) / n;
          sum += in[static_cast<std::size_t>(y) * n + x] *
                 Complex(std::cos(phase), std::sin(phase));
        }
      }
      const double fx = (kx < n / 2 ? static_cast<double>(kx)
                                    : static_cast<double>(kx) - n) / cell;
      const double fy = (ky < n / 2 ? static_cast<double>(ky)
                                    : static_cast<double>(ky) - n) / cell;
      const double q = 1.0 - wavelength * wavelength * (fx * fx + fy * fy);
      Complex transfer;
      if (q >= 0.0) {
        transfer = std::exp(Complex(0.0,
          2.0 * kPi * distance * std::sqrt(q) / wavelength));
      } else {
        // Evanescent: real exponential decay, not a complex rotation.
        transfer = std::exp(Complex(
          -2.0 * kPi * distance * std::sqrt(-q) / wavelength, 0.0));
      }
      spectrum[static_cast<std::size_t>(ky) * n + kx] = sum * transfer;
    }
  }

  std::vector<Complex> out(static_cast<std::size_t>(n) * n);
  const double scale = 1.0 / (static_cast<double>(n) * n);
  for (unsigned y = 0; y < n; ++y) {
    for (unsigned x = 0; x < n; ++x) {
      Complex sum(0.0, 0.0);
      for (unsigned ky = 0; ky < n; ++ky) {
        for (unsigned kx = 0; kx < n; ++kx) {
          const double phase = 2.0 * kPi *
            (static_cast<double>(kx) * x + static_cast<double>(ky) * y) / n;
          sum += spectrum[static_cast<std::size_t>(ky) * n + kx] *
                 Complex(std::cos(phase), std::sin(phase));
        }
      }
      out[static_cast<std::size_t>(y) * n + x] = sum * scale;
    }
  }
  return out;
}

bool near(Complex a, Complex b, double tol = 1e-9)
{
  return std::abs(a - b) <= tol;
}

// Matches the BARYCENTRIC rule: the edge functions are evaluated against a
// clockwise screen-space triangle so that all three are <= 0 inside, exactly
// like the renderer, instead of using winding-independent signs.
bool inside(const Triangle& t, double px, double py)
{
  const float ax = t[0].x(), ay = t[0].y();
  const float bx = t[1].x(), by = t[1].y();
  const float cx = t[2].x(), cy = t[2].y();
  const float area = G3D::crossProduct2D(Vector4f(ax, ay, 0),
                                         Vector4f(bx, by, 0),
                                         Vector4f(cx, cy, 0));
  const Vector4f p(px, py, 0);
  const float alp = G3D::crossProduct2D(Vector4f(bx, by, 0),
                                        Vector4f(cx, cy, 0), p);
  const float bet = G3D::crossProduct2D(Vector4f(cx, cy, 0),
                                        Vector4f(ax, ay, 0), p);
  const float gam = G3D::crossProduct2D(Vector4f(ax, ay, 0),
                                        Vector4f(bx, by, 0), p);
  if (area >= 0) {
    return false;
  }
  return alp <= 0 && bet <= 0 && gam <= 0;
}

bool fieldsNear(const std::vector<Complex>& a, const std::vector<Complex>& b,
                double tol = 1e-9)
{
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t k = 0; k < a.size(); ++k) {
    if (!near(a[k], b[k], tol)) {
      return false;
    }
  }
  return true;
}

bool fieldsDiffer(const std::vector<Complex>& a, const std::vector<Complex>& b,
                  double tol = 1e-6)
{
  if (a.size() != b.size()) {
    return true;
  }
  for (std::size_t k = 0; k < a.size(); ++k) {
    if (std::abs(a[k] - b[k]) > tol) {
      return true;
    }
  }
  return false;
}

WaveMask makeMask(double x0, double y0, double x1, double y1,
                  double x2, double y2, Complex transmission)
{
  WaveMask mask;
  mask.triangle = Triangle(
    Vertex4f(Vector4f(static_cast<float>(x0), static_cast<float>(y0), 0, 1)),
    Vertex4f(Vector4f(static_cast<float>(x1), static_cast<float>(y1), 0, 1)),
    Vertex4f(Vector4f(static_cast<float>(x2), static_cast<float>(y2), 0, 1)));
  mask.transmission = transmission;
  return mask;
}

// Rectangle as the two correctly wound triangles used by the tests.
void addRectangle(std::vector<WaveMask>& masks,
                  double x0, double y0, double x1, double y1,
                  Complex transmission)
{
  masks.push_back(makeMask(x0, y0, x0, y1, x1, y1, transmission));
  masks.push_back(makeMask(x0, y0, x1, y1, x1, y0, transmission));
}

void addFullCoverage(std::vector<WaveMask>& masks, Complex transmission)
{
  addRectangle(masks, 0, 0, 16, 16, transmission);
}

std::size_t countCoverage(const std::vector<WaveMask>& masks, unsigned n)
{
  std::vector<unsigned char> owned(static_cast<std::size_t>(n) * n, 0);
  for (std::size_t i = 0; i < masks.size(); ++i) {
    for (unsigned y = 0; y < n; ++y) {
      for (unsigned x = 0; x < n; ++x) {
        if (inside(masks[i].triangle, x + 0.5, y + 0.5)) {
          owned[static_cast<std::size_t>(y) * n + x] = 1;
        }
      }
    }
  }
  std::size_t count = 0;
  for (std::size_t k = 0; k < owned.size(); ++k) {
    count += owned[k];
  }
  return count;
}

std::size_t candidateCount(const std::vector<WaveMask>& masks, unsigned n)
{
  std::size_t count = 0;
  for (std::size_t i = 0; i < masks.size(); ++i) {
    for (unsigned y = 0; y < n; ++y) {
      for (unsigned x = 0; x < n; ++x) {
        if (inside(masks[i].triangle, x + 0.5, y + 0.5)) {
          ++count;
        }
      }
    }
  }
  return count;
}

bool statsEqual(const WaveStackStats& a, const WaveStackStats& b)
{
  return a.fft_passes == b.fft_passes &&
         a.masked_pixels == b.masked_pixels &&
         a.fragment_visits == b.fragment_visits;
}

bool throwsInvalid(const std::function<void()>& fn)
{
  try {
    fn();
  } catch (const std::invalid_argument&) {
    return true;
  } catch (...) {
    return false;
  }
  return false;
}

} // namespace

static int propagationCase()
{
  const unsigned n = 8;
  const double pitch = 1.0;
  const double wavelength = 3.0;
  const double distance = 5.0;

  std::vector<Complex> incident(static_cast<std::size_t>(n) * n);
  for (unsigned y = 0; y < n; ++y) {
    for (unsigned x = 0; x < n; ++x) {
      incident[static_cast<std::size_t>(y) * n + x] = tone(n, 3, 5, x, y);
    }
  }

  WaveStack stack(n, pitch, wavelength, incident);
  std::vector<Complex> copy = incident;
  stack.step(distance, std::vector<WaveMask>());

  const std::vector<Complex> expected =
    directPropagate(incident, n, pitch, wavelength, distance);
  TASK_CHECK(fieldsNear(stack.field(), expected));
  TASK_CHECK(stack.stats().fft_passes == 2);

  // A zero distance is an exact skip; a second positive step costs two more.
  std::vector<Complex> before = stack.field();
  stack.step(0.0, std::vector<WaveMask>());
  TASK_CHECK(fieldsNear(stack.field(), before));
  TASK_CHECK(stack.stats().fft_passes == 2);

  // Copy semantics: the stack owns a snapshot of the raw incident field.
  TASK_CHECK(fieldsNear(stack.field(), expected));
  TASK_CHECK(copy.size() == incident.size());

  // Semigroup: d then d equals 2d. Compare with the independent DFT.
  WaveStack split(n, pitch, wavelength, incident);
  split.step(2.5, std::vector<WaveMask>());
  split.step(2.5, std::vector<WaveMask>());
  WaveStack whole(n, pitch, wavelength, incident);
  whole.step(distance, std::vector<WaveMask>());
  TASK_CHECK(fieldsNear(split.field(), whole.field(), 1e-9));
  TASK_CHECK(fieldsNear(split.field(),
    directPropagate(incident, n, pitch, wavelength, distance)));
  TASK_CHECK(split.stats().fft_passes == 4);
  return 0;
}

static int singleToneCase()
{
  const unsigned n = 16;
  const double pitch = 0.5;
  const double wavelength = 1.0;
  const double distance = 2.0;
  const int kx = 3;
  const int ky = 5;

  std::vector<Complex> incident(static_cast<std::size_t>(n) * n);
  for (unsigned y = 0; y < n; ++y) {
    for (unsigned x = 0; x < n; ++x) {
      incident[static_cast<std::size_t>(y) * n + x] = tone(n, kx, ky, x, y);
    }
  }

  WaveStack stack(n, pitch, wavelength, incident);
  stack.step(distance, std::vector<WaveMask>());

  const double fx = kx / (static_cast<double>(n) * pitch);
  const double fy = ky / (static_cast<double>(n) * pitch);
  const double q = 1.0 - wavelength * wavelength * (fx * fx + fy * fy);
  const double phase = 2.0 * kPi * distance * std::sqrt(q) / wavelength;
  const Complex factor = std::exp(Complex(0.0, phase));

  TASK_CHECK(q > 0.0);
  for (unsigned y = 0; y < n; ++y) {
    for (unsigned x = 0; x < n; ++x) {
      const std::size_t k = static_cast<std::size_t>(y) * n + x;
      TASK_CHECK(near(stack.field()[k], incident[k] * factor));
    }
  }

  // Ambient intensity stays one, and it is not squared into the field.
  const std::vector<double> intensity = stack.intensity();
  for (std::size_t k = 0; k < intensity.size(); ++k) {
    TASK_CHECK(std::abs(intensity[k] - 1.0) < 1e-9);
  }
  return 0;
}

static int evanescentCase()
{
  const unsigned n = 16;
  const double pitch = 1.0;
  const double wavelength = 4.0;
  const double distance = 1.5;
  const int kx = 6;

  std::vector<Complex> incident(static_cast<std::size_t>(n) * n);
  for (unsigned y = 0; y < n; ++y) {
    for (unsigned x = 0; x < n; ++x) {
      incident[static_cast<std::size_t>(y) * n + x] = tone(n, kx, 0, x, y);
    }
  }

  const double fx = kx / (static_cast<double>(n) * pitch);
  const double q = 1.0 - wavelength * wavelength * fx * fx;
  TASK_CHECK(q < 0.0);

  WaveStack stack(n, pitch, wavelength, incident);
  stack.step(distance, std::vector<WaveMask>());

  const double decay = -2.0 * kPi * distance * std::sqrt(-q) / wavelength;
  const Complex factor = std::exp(Complex(decay, 0.0));
  for (unsigned y = 0; y < n; ++y) {
    for (unsigned x = 0; x < n; ++x) {
      const std::size_t k = static_cast<std::size_t>(y) * n + x;
      TASK_CHECK(near(stack.field()[k], incident[k] * factor, 1e-10));
    }
  }

  // Compare against the independent DFT as well.
  const std::vector<Complex> expected =
    directPropagate(incident, n, pitch, wavelength, distance);
  TASK_CHECK(fieldsNear(stack.field(), expected, 1e-9));

  const std::vector<double> intensity = stack.intensity();
  for (std::size_t k = 0; k < intensity.size(); ++k) {
    TASK_CHECK(std::abs(intensity[k] - factor.real() * factor.real()) < 1e-9);
  }
  return 0;
}

static int fftOrderCase()
{
  // Index n-2 means frequency -2, not +6. If the negative half of the
  // spectrum were misread as positive, q would go negative here and the tone
  // would decay instead of keeping unit magnitude.
  const unsigned n = 8;
  const double pitch = 1.0;
  const double wavelength = 2.0;
  const double distance = 3.0;

  std::vector<Complex> negative(static_cast<std::size_t>(n) * n);
  for (unsigned y = 0; y < n; ++y) {
    for (unsigned x = 0; x < n; ++x) {
      negative[static_cast<std::size_t>(y) * n + x] =
        tone(n, static_cast<int>(n) - 2, 0, x, y);
    }
  }

  WaveStack stack(n, pitch, wavelength, negative);
  stack.step(distance, std::vector<WaveMask>());

  const double fx = -2.0 / (static_cast<double>(n) * pitch);
  const double q = 1.0 - wavelength * wavelength * fx * fx;
  TASK_CHECK(q > 0.0);
  const Complex factor = std::exp(Complex(
    0.0, 2.0 * kPi * distance * std::sqrt(q) / wavelength));

  for (unsigned y = 0; y < n; ++y) {
    for (unsigned x = 0; x < n; ++x) {
      const std::size_t k = static_cast<std::size_t>(y) * n + x;
      TASK_CHECK(near(stack.field()[k], negative[k] * factor, 1e-9));
    }
  }
  TASK_CHECK(fieldsNear(stack.field(), directPropagate(negative, n, pitch,
                                                       wavelength, distance)));
  // A misread +6 frequency would have |q| = 1.25 and decay by ~e^-40.
  const std::vector<double> intensity = stack.intensity();
  for (std::size_t k = 0; k < intensity.size(); ++k) {
    TASK_CHECK(std::abs(intensity[k] - 1.0) < 1e-9);
  }
  TASK_CHECK(stack.stats().fft_passes == 2);
  return 0;
}

static int screenOrderCase()
{
  const unsigned n = 16;
  const double pitch = 1.0;
  const double wavelength = 2.0;
  const double distance = 3.0;

  // A slit and a phase step on opposite halves. Propagation sits between the
  // two screens, so applying them in the other order is not equivalent.
  std::vector<Complex> incident(static_cast<std::size_t>(n) * n, Complex(1, 0));
  std::vector<WaveMask> slit;
  addRectangle(slit, 4, 0, 11, n, Complex(1, 0));
  std::vector<WaveMask> plate;
  addRectangle(plate, 0, 0, n, 9, std::polar(1.0, 0.9));

  WaveStack ab(n, pitch, wavelength, incident);
  ab.step(distance, slit);
  ab.step(distance, plate);

  WaveStack ba(n, pitch, wavelength, incident);
  ba.step(distance, plate);
  ba.step(distance, slit);

  TASK_CHECK(fieldsDiffer(ab.field(), ba.field(), 1e-4));
  TASK_CHECK(ab.stats().fft_passes == 4 && ba.stats().fft_passes == 4);
  TASK_CHECK(ab.stats().masked_pixels == countCoverage(slit, n) +
                                          countCoverage(plate, n));
  TASK_CHECK(ba.stats().masked_pixels == countCoverage(slit, n) +
                                          countCoverage(plate, n));
  return 0;
}

static int screenCaptureCase()
{
  const unsigned n = 16;
  std::vector<Complex> incident(static_cast<std::size_t>(n) * n, Complex(2, 0));
  WaveStack stack(n, 1.0, 2.0, incident);

  std::vector<WaveMask> masks;
  addFullCoverage(masks, Complex(0.5, 0.0));
  const std::size_t expected = countCoverage(masks, n);
  const std::size_t candidates = candidateCount(masks, n);
  TASK_CHECK(expected == static_cast<std::size_t>(n) * n);

  stack.step(0.0, masks);
  TASK_CHECK(stack.stats().masked_pixels == expected);
  TASK_CHECK(stack.stats().fragment_visits == candidates);
  TASK_CHECK(stack.stats().fft_passes == 0);
  for (std::size_t k = 0; k < stack.field().size(); ++k) {
    TASK_CHECK(near(stack.field()[k], Complex(1.0, 0.0), 1e-12));
  }

  // No masks never changes either counter.
  stack.step(0.0, std::vector<WaveMask>());
  TASK_CHECK(stack.stats().masked_pixels == expected);
  TASK_CHECK(stack.stats().fragment_visits == candidates);
  return 0;
}

static int overlapCase()
{
  const unsigned n = 8;
  std::vector<Complex> incident(static_cast<std::size_t>(n) * n, Complex(1, 0));
  WaveStack stack(n, 1.0, 2.0, incident);

  // Two full-coverage layers in a single screen: the first index owns every
  // pixel, so only its transmission survives the overlap.
  std::vector<WaveMask> masks;
  addFullCoverage(masks, Complex(0.25, 0.0));
  addFullCoverage(masks, Complex(0.75, 0.0));

  const std::size_t candidates = candidateCount(masks, n);
  stack.step(0.0, masks);
  TASK_CHECK(stack.stats().masked_pixels == static_cast<std::size_t>(n) * n);
  TASK_CHECK(stack.stats().fragment_visits == candidates);
  TASK_CHECK(stack.stats().fragment_visits >= 2 * n * n);
  for (std::size_t k = 0; k < stack.field().size(); ++k) {
    TASK_CHECK(near(stack.field()[k], Complex(0.25, 0.0), 1e-12));
  }

  // A repeated exact facet still visits every candidate twice, but the owner
  // count stays the union.
  std::vector<WaveMask> repeat;
  repeat.push_back(makeMask(2, 2, 2, 13, 13, 13, Complex(0.5, 0.0)));
  repeat.push_back(repeat[0]);
  repeat[1].transmission = Complex(0.9, 0.0);
  WaveStack repeated(n, 1.0, 2.0, incident);
  const std::size_t repeatCount = countCoverage(repeat, n);
  const std::size_t repeatCandidates = candidateCount(repeat, n);
  TASK_CHECK(repeatCount > 0);
  TASK_CHECK(repeatCandidates == 2 * repeatCount);
  repeated.step(0.0, repeat);
  TASK_CHECK(repeated.stats().masked_pixels == repeatCount);
  TASK_CHECK(repeated.stats().fragment_visits == repeatCandidates);

  // Partial overlap: a smaller first facet and a larger second facet. Each
  // pixel keeps the transmission of the lowest-index facet that covers it.
  std::vector<WaveMask> partial;
  addRectangle(partial, 1, 1, 5, 5, Complex(0.25, 0.0));
  addRectangle(partial, 3, 3, 7, 7, Complex(0.75, 0.0));
  WaveStack partialStack(n, 1.0, 2.0, incident);
  const std::size_t partialCount = countCoverage(partial, n);
  partialStack.step(0.0, partial);
  TASK_CHECK(partialStack.stats().masked_pixels == partialCount);
  TASK_CHECK(partialStack.stats().fragment_visits ==
             candidateCount(partial, n));
  for (unsigned y = 0; y < n; ++y) {
    for (unsigned x = 0; x < n; ++x) {
      double expectedLevel = 1.0;
      for (std::size_t i = 0; i < partial.size(); ++i) {
        if (inside(partial[i].triangle, x + 0.5, y + 0.5)) {
          expectedLevel = partial[i].transmission.real();
          break;
        }
      }
      const std::size_t k = static_cast<std::size_t>(y) * n + x;
      TASK_CHECK(near(partialStack.field()[k], Complex(expectedLevel, 0.0),
                      1e-12));
    }
  }
  return 0;
}

static int outOfBoundsCase()
{
  const unsigned n = 16;
  std::vector<Complex> incident(static_cast<std::size_t>(n) * n, Complex(1, 0));
  WaveStack stack(n, 1.0, 2.0, incident);

  // Triangle extends past every edge. Only its in-image coverage counts.
  std::vector<WaveMask> masks;
  masks.push_back(makeMask(-5, -2, -2, 14, 25, -2, Complex(0.0, 0.0)));
  const std::size_t expected = countCoverage(masks, n);
  TASK_CHECK(expected > 0 && expected < static_cast<std::size_t>(n) * n);
  stack.step(0.0, masks);
  TASK_CHECK(stack.stats().masked_pixels == expected);
  TASK_CHECK(stack.stats().fragment_visits == candidateCount(masks, n));

  const std::vector<Complex> field = stack.field();
  std::size_t zeroed = 0;
  for (std::size_t k = 0; k < field.size(); ++k) {
    if (std::abs(field[k]) < 1e-12) {
      ++zeroed;
    } else {
      TASK_CHECK(near(field[k], Complex(1, 0), 1e-12));
    }
  }
  TASK_CHECK(zeroed == expected);

  // The same triangle drawn entirely outside the image covers nothing.
  std::vector<WaveMask> outside;
  outside.push_back(makeMask(-30, -30, -10, -30, -30, -10, Complex(0.0, 0.0)));
  const WaveStackStats before = stack.stats();
  const std::vector<Complex> saved = stack.field();
  stack.step(0.0, outside);
  TASK_CHECK(statsEqual(before, stack.stats()));
  TASK_CHECK(fieldsNear(saved, stack.field()));
  return 0;
}

static int degenerateCase()
{
  const unsigned n = 8;
  std::vector<Complex> incident(static_cast<std::size_t>(n) * n, Complex(1, 0));
  WaveStack stack(n, 1.0, 2.0, incident);

  std::vector<WaveMask> masks;
  masks.push_back(makeMask(1, 1, 2, 2, 3, 3, Complex(0, 0)));
  masks.push_back(makeMask(4, 4, 4, 4, 4, 4, Complex(0, 0)));
  stack.step(0.0, masks);
  TASK_CHECK(stack.stats().masked_pixels == 0);
  TASK_CHECK(stack.stats().fragment_visits == 0);
  for (std::size_t k = 0; k < stack.field().size(); ++k) {
    TASK_CHECK(near(stack.field()[k], Complex(1, 0), 1e-12));
  }
  return 0;
}

static int transparentCase()
{
  const unsigned n = 8;
  std::vector<Complex> incident(static_cast<std::size_t>(n) * n, Complex(1, 0));
  WaveStack stack(n, 1.0, 2.0, incident);

  std::vector<WaveMask> masks;
  addFullCoverage(masks, Complex(0.0, 0.0));
  stack.step(0.0, masks);
  TASK_CHECK(stack.stats().masked_pixels == static_cast<std::size_t>(n) * n);
  // Fully transparent facets still own their coverage and still report each
  // candidate fragment (the diagonal is shared by both half-triangles).
  TASK_CHECK(stack.stats().masked_pixels > 0);
  TASK_CHECK(stack.stats().fragment_visits == candidateCount(masks, n));
  for (std::size_t k = 0; k < stack.field().size(); ++k) {
    TASK_CHECK(stack.field()[k] == Complex(0.0, 0.0));
  }
  return 0;
}

static int transactionCase()
{
  const unsigned n = 8;
  std::vector<Complex> incident(static_cast<std::size_t>(n) * n);
  for (unsigned y = 0; y < n; ++y) {
    for (unsigned x = 0; x < n; ++x) {
      incident[static_cast<std::size_t>(y) * n + x] = tone(n, 1, 2, x, y);
    }
  }
  WaveStack stack(n, 1.0, 2.0, incident);
  stack.step(2.0, std::vector<WaveMask>());
  const std::vector<Complex> saved = stack.field();
  const WaveStackStats stats = stack.stats();

  std::vector<WaveMask> badTransmission;
  addFullCoverage(badTransmission, Complex(1.01, 0.0));
  std::vector<WaveMask> badImag;
  addFullCoverage(badImag, Complex(0.0, 1.5));
  std::vector<WaveMask> nanTransmission;
  addFullCoverage(nanTransmission,
                  Complex(std::numeric_limits<double>::quiet_NaN(), 0.0));
  std::vector<WaveMask> badCoordinate;
  badCoordinate.push_back(makeMask(
    std::numeric_limits<double>::infinity(), 0, 1, 1, 2, 2, Complex(0, 0)));

  TASK_CHECK(throwsInvalid([&] {
    stack.step(-1.0, std::vector<WaveMask>());
  }));
  TASK_CHECK(throwsInvalid([&] {
    stack.step(std::numeric_limits<double>::quiet_NaN(),
               std::vector<WaveMask>());
  }));
  TASK_CHECK(throwsInvalid([&] {
    stack.step(std::numeric_limits<double>::infinity(),
               std::vector<WaveMask>());
  }));
  TASK_CHECK(throwsInvalid([&] { stack.step(1.0, badTransmission); }));
  TASK_CHECK(throwsInvalid([&] { stack.step(1.0, badImag); }));
  TASK_CHECK(throwsInvalid([&] { stack.step(1.0, nanTransmission); }));
  TASK_CHECK(throwsInvalid([&] { stack.step(1.0, badCoordinate); }));

  TASK_CHECK(fieldsNear(saved, stack.field()));
  TASK_CHECK(statsEqual(stats, stack.stats()));

  // Boundary transmission magnitude one is legal.
  std::vector<WaveMask> edge;
  addFullCoverage(edge, std::polar(1.0, 0.4));
  stack.step(0.0, edge);
  TASK_CHECK(stack.stats().masked_pixels == static_cast<std::size_t>(n) * n);
  return 0;
}

static int noClampCase()
{
  const unsigned n = 8;
  std::vector<Complex> incident(static_cast<std::size_t>(n) * n, Complex(2, 0));
  WaveStack stack(n, 1.0, 2.0, incident);

  const std::vector<double> before = stack.intensity();
  for (std::size_t k = 0; k < before.size(); ++k) {
    TASK_CHECK(before[k] == 4.0);
  }

  ImageData image(n, n);
  const u32 pixel = ImageData::makePixel(80, 30, 10, 77);
  image.fill(pixel);
  stack.modulate(image);
  for (unsigned y = 0; y < n; ++y) {
    for (unsigned x = 0; x < n; ++x) {
      TASK_CHECK(image.getPixel(x, y) == ImageData::makePixel(255, 120, 40, 77));
    }
  }
  const std::vector<double> after = stack.intensity();
  TASK_CHECK(before == after);
  TASK_CHECK(stack.field()[0] == Complex(2, 0));

  // A stale intensity copy is unaffected by later steps.
  std::vector<double> stale = stack.intensity();
  stack.step(1.0, std::vector<WaveMask>());
  TASK_CHECK(stale == before);
  return 0;
}

static int modulationCase()
{
  const unsigned n = 4;
  std::vector<Complex> incident(static_cast<std::size_t>(n) * n);
  for (std::size_t k = 0; k < incident.size(); ++k) {
    incident[k] = Complex(k % 3 == 0 ? 0.0 : 1.0, 0.0);
  }
  WaveStack stack(n, 1.0, 2.0, incident);
  ImageData image(n, n);
  for (unsigned y = 0; y < n; ++y) {
    for (unsigned x = 0; x < n; ++x) {
      image.setPixel(x, y, ImageData::makePixel(100, 200, 50, 9));
    }
  }
  stack.modulate(image);
  const std::vector<double> intensity = stack.intensity();
  for (unsigned y = 0; y < n; ++y) {
    for (unsigned x = 0; x < n; ++x) {
      const std::size_t k = static_cast<std::size_t>(y) * n + x;
      const u32 out = image.getPixel(x, y);
      unsigned char bytes[4];
      std::memcpy(bytes, &out, 4);
      TASK_CHECK(bytes[3] == 9);
      const std::complex<double> f = stack.field()[k];
      const double level = f.real() * f.real() + f.imag() * f.imag();
      const unsigned want = static_cast<unsigned>(
        std::min(255.0, std::round(100.0 * level)));
      TASK_CHECK(bytes[0] == want);
      TASK_CHECK(bytes[1] == static_cast<unsigned>(
        std::min(255.0, std::round(200.0 * level))));
      TASK_CHECK(bytes[2] == static_cast<unsigned>(
        std::min(255.0, std::round(50.0 * level))));
      TASK_CHECK(intensity[k] == level);
      // The complex field is untouched by display quantisation.
      TASK_CHECK(stack.field()[k] == f);
    }
  }

  // Mismatched image dimensions are rejected.
  ImageData wrong(3, 3);
  TASK_CHECK(throwsInvalid([&] { stack.modulate(wrong); }));
  return 0;
}

static int invalidConstructorCase()
{
  std::vector<Complex> good(16, Complex(1, 0));
  TASK_CHECK(throwsInvalid([&] { WaveStack(0, 1.0, 1.0, good); }));
  TASK_CHECK(throwsInvalid([&] { WaveStack(1, 1.0, 1.0, std::vector<Complex>(1)); }));
  TASK_CHECK(throwsInvalid([&] { WaveStack(3, 1.0, 1.0, std::vector<Complex>(9)); }));
  TASK_CHECK(throwsInvalid([&] { WaveStack(1024, 1.0, 1.0,
    std::vector<Complex>(1024u * 1024u)); }));
  TASK_CHECK(throwsInvalid([&] { WaveStack(4, 0.0, 1.0, good); }));
  TASK_CHECK(throwsInvalid([&] { WaveStack(4, -1.0, 1.0, good); }));
  TASK_CHECK(throwsInvalid([&] {
    WaveStack(4, std::numeric_limits<double>::infinity(), 1.0, good);
  }));
  TASK_CHECK(throwsInvalid([&] { WaveStack(4, 1.0, 0.0, good); }));
  TASK_CHECK(throwsInvalid([&] { WaveStack(4, 1.0, -1.0, good); }));
  TASK_CHECK(throwsInvalid([&] { WaveStack(4, 1.0, 1.0, std::vector<Complex>(15)); }));
  std::vector<Complex> nan = good;
  nan[3] = Complex(std::numeric_limits<double>::quiet_NaN(), 0.0);
  TASK_CHECK(throwsInvalid([&] { WaveStack(4, 1.0, 1.0, nan); }));

  // Valid boundary sizes construct.
  WaveStack small(2, 1.0, 1.0, std::vector<Complex>(4, Complex(1, 0)));
  TASK_CHECK(small.field().size() == 4);
  WaveStack large(512, 1.0, 1.0,
                  std::vector<Complex>(512u * 512u, Complex(1, 0)));
  TASK_CHECK(large.field().size() == 512u * 512u);
  return 0;
}

static int interpolationCase()
{
  // Different stacks interleaved must not share any state.
  const unsigned n = 8;
  std::vector<Complex> a(static_cast<std::size_t>(n) * n, Complex(1, 0));
  std::vector<Complex> b(static_cast<std::size_t>(n) * n, Complex(0.5, 0.5));
  WaveStack sa(n, 1.0, 2.0, a);
  WaveStack sb(n, 1.0, 2.0, b);

  std::vector<WaveMask> ma;
  std::vector<WaveMask> mb;
  addFullCoverage(ma, Complex(0.0, 0.0));
  addFullCoverage(mb, Complex(0.5, 0.0));

  sa.step(1.0, ma);
  sb.step(1.0, mb);
  sa.step(1.0, ma);

  TASK_CHECK(sa.stats().fft_passes == 4);
  TASK_CHECK(sb.stats().fft_passes == 2);
  TASK_CHECK(sa.stats().masked_pixels == 2 * n * n);
  TASK_CHECK(sb.stats().masked_pixels == n * n);
  for (std::size_t k = 0; k < sa.field().size(); ++k) {
    TASK_CHECK(sa.field()[k] == Complex(0, 0));
    TASK_CHECK(sb.field()[k] != Complex(0, 0));
  }
  return 0;
}

static int renderBaselineCase()
{
  for (int a = 0; a < 4; ++a) {
    ImageData image(16, 16);
    image.clear();
    ZBuffer depth(16, 16);
    depth.fill(std::numeric_limits<double>::infinity());
    Triangle t(Vertex4f(Vector4f(2, 2, 0, 2)),
               Vertex4f(Vector4f(12, 3, 0, 2)),
               Vertex4f(Vector4f(3, 12, 0, 2)));
    std::swap(t.vertices[1], t.vertices[2]);
    t.color = ImageData::makePixel(200, 40, 10, 255);
    TriangleDrawer drawer(&depth);
    drawer.algo = static_cast<TriangleDrawer::Algo>(a);
    drawer.lightsStyle = TriangleDrawer::LIGHTS_STYLE_NONE;
    drawer.triangle(image, t);

    unsigned count = 0;
    for (unsigned y = 0; y < 16; ++y) {
      for (unsigned x = 0; x < 16; ++x) {
        if (image.getPixel(x, y) == t.color) {
          ++count;
          TASK_CHECK(std::isfinite(depth.unsafeGet(x, y)));
          TASK_CHECK(std::abs(depth.unsafeGet(x, y) - 2.0) < 1e-5);
        }
      }
    }
    TASK_CHECK(count > 0);
  }

  Triangle t(Vertex4f(Vector4f(-2, 0, 0, 1)),
             Vertex4f(Vector4f(.5f, -.5f, 0, 1)),
             Vertex4f(Vector4f(.5f, .5f, 0, 1)));
  const auto clipped = ClipSpace::clipByAllPlanes(std::vector<Triangle>{t});
  TASK_CHECK(clipped.size() == 2);
  return 0;
}

namespace {

struct HookCounter
{
  unsigned count = 0;
};

void countHook(void* userData, int, int)
{
  ++static_cast<HookCounter*>(userData)->count;
}

} // namespace

static int renderHookCase()
{
  const unsigned n = 16;
  // Clockwise screen-space winding, as BARYCENTRIC expects.
  Triangle t(Vertex4f(Vector4f(2, 2, 0, 1)),
             Vertex4f(Vector4f(3, 14, 0, 1)),
             Vertex4f(Vector4f(14, 3, 0, 1)));
  t.color = ImageData::makePixel(10, 20, 30, 255);

  ImageData plain(n, n);
  plain.clear();
  TriangleDrawer plainDrawer;
  plainDrawer.algo = TriangleDrawer::BARYCENTRIC;
  plainDrawer.drawMode = TriangleDrawer::DRAW_SOLID;
  plainDrawer.lightsStyle = TriangleDrawer::LIGHTS_STYLE_NONE;
  plainDrawer.triangle(plain, t);

  ImageData hooked(n, n);
  hooked.clear();
  TriangleDrawer hookedDrawer;
  hookedDrawer.algo = TriangleDrawer::BARYCENTRIC;
  hookedDrawer.drawMode = TriangleDrawer::DRAW_SOLID;
  hookedDrawer.lightsStyle = TriangleDrawer::LIGHTS_STYLE_NONE;
  HookCounter counter;
  TriangleDrawer::FragmentCapture capture;
  capture.emit = &countHook;
  capture.userData = &counter;
  hookedDrawer.fragmentCapture = &capture;
  hookedDrawer.triangle(hooked, t);

  unsigned covered = 0;
  for (unsigned y = 0; y < n; ++y) {
    for (unsigned x = 0; x < n; ++x) {
      TASK_CHECK(plain.getPixel(x, y) == hooked.getPixel(x, y));
      if (plain.getPixel(x, y) != 0) {
        ++covered;
      }
    }
  }
  TASK_CHECK(covered > 0);
  TASK_CHECK(counter.count == covered);

  // The hook belongs to the barycentric production path; the other
  // algorithms keep their old behaviour and do not report fragments.
  for (int a = 0; a < 4; ++a) {
    if (a == TriangleDrawer::BARYCENTRIC) {
      continue;
    }
    ImageData image(n, n);
    image.clear();
    TriangleDrawer drawer;
    drawer.algo = static_cast<TriangleDrawer::Algo>(a);
    drawer.lightsStyle = TriangleDrawer::LIGHTS_STYLE_NONE;
    HookCounter other;
    TriangleDrawer::FragmentCapture otherCapture;
    otherCapture.emit = &countHook;
    otherCapture.userData = &other;
    drawer.fragmentCapture = &otherCapture;
    drawer.triangle(image, t);
    TASK_CHECK(other.count == 0);
  }
  return 0;
}

static int renderCaptureMatchesWaveStackCase()
{
  const unsigned n = 16;
  std::vector<Complex> incident(static_cast<std::size_t>(n) * n, Complex(1, 0));
  WaveStack stack(n, 1.0, 2.0, incident);
  std::vector<WaveMask> masks;
  addRectangle(masks, 2, 2, 14, 14, Complex(0.5, 0.0));

  const std::size_t expected = countCoverage(masks, n);
  stack.step(0.0, masks);
  TASK_CHECK(stack.stats().masked_pixels == expected);
  TASK_CHECK(stack.stats().fragment_visits == candidateCount(masks, n));

  // A real rasterizer pass over the same facets sees the same pixel centres.
  ImageData image(n, n);
  image.clear();
  TriangleDrawer drawer;
  drawer.algo = TriangleDrawer::BARYCENTRIC;
  drawer.lightsStyle = TriangleDrawer::LIGHTS_STYLE_NONE;
  HookCounter counter;
  TriangleDrawer::FragmentCapture capture;
  capture.emit = &countHook;
  capture.userData = &counter;
  drawer.fragmentCapture = &capture;
  for (std::size_t i = 0; i < masks.size(); ++i) {
    Triangle t = masks[i].triangle;
    for (int v = 0; v < 3; ++v) {
      t[v].pos = Vector4f(t[v].x(), t[v].y(), 0.0f, 1.0f);
    }
    t.color = ImageData::makePixel(255, 255, 255, 255);
    drawer.triangle(image, t);
  }
  TASK_CHECK(counter.count == stack.stats().fragment_visits);
  return 0;
}

extern const struct task_case task_cases[] = {
  {"propagation", "single_tone", propagationCase},
  {"propagation", "tone_phase", singleToneCase},
  {"propagation", "evanescent", evanescentCase},
  {"propagation", "fft_order", fftOrderCase},
  {"propagation", "screen_order", screenOrderCase},
  {"propagation", "fft_counts", screenCaptureCase},
  {"propagation", "invalid_inputs", invalidConstructorCase},
  {"propagation", "transaction", transactionCase},
  {"propagation", "interleaved", interpolationCase},
  {"screens", "counts", screenCaptureCase},
  {"screens", "overlap", overlapCase},
  {"screens", "out_of_bounds", outOfBoundsCase},
  {"screens", "degenerate", degenerateCase},
  {"screens", "transparent", transparentCase},
  {"screens", "no_clamp", noClampCase},
  {"screens", "modulate", modulationCase},
  {"render", "four_paths", renderBaselineCase},
  {"render", "hook", renderHookCase},
  {"render", "capture_matches", renderCaptureMatchesWaveStackCase},
};

extern const size_t task_case_count =
  sizeof(task_cases) / sizeof(task_cases[0]);
