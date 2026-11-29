// ==================================================================================
// FeedbackConvolver tests
//
// Reference values are produced by an independent double-precision time-domain
// recurrence with its own small linear solver; no production code is used to
// compute expected samples.
// ==================================================================================

#include "../FeedbackConvolver.h"
#include "../ConvolverCore.h"
#include "../task_support/check.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <vector>


// ----------------------------------------------------------------------------------
// Global allocation accounting.  The counters are only armed around the three
// real-time entry points, so test bookkeeping allocations are not counted.
// ----------------------------------------------------------------------------------

static long long g_allocations = 0;
static long long g_deallocations = 0;
static bool g_trackAllocations = false;

void* operator new(std::size_t size)
{
  if (g_trackAllocations)
  {
    ++g_allocations;
  }
  void* ptr = std::malloc(size ? size : 1);
  if (!ptr)
  {
    throw std::bad_alloc();
  }
  return ptr;
}

void* operator new[](std::size_t size)
{
  if (g_trackAllocations)
  {
    ++g_allocations;
  }
  void* ptr = std::malloc(size ? size : 1);
  if (!ptr)
  {
    throw std::bad_alloc();
  }
  return ptr;
}

void operator delete(void* ptr) noexcept
{
  if (g_trackAllocations)
  {
    ++g_deallocations;
  }
  std::free(ptr);
}

void operator delete[](void* ptr) noexcept
{
  if (g_trackAllocations)
  {
    ++g_deallocations;
  }
  std::free(ptr);
}

void operator delete(void* ptr, std::size_t) noexcept
{
  if (g_trackAllocations)
  {
    ++g_deallocations;
  }
  std::free(ptr);
}

void operator delete[](void* ptr, std::size_t) noexcept
{
  if (g_trackAllocations)
  {
    ++g_deallocations;
  }
  std::free(ptr);
}


namespace
{

const double kAbsTolerance = 3e-5;
const double kRelTolerance = 3e-4;


// ----------------------------------------------------------------------------------
// Reference model: independent double recurrence with its own Gaussian solver.
// ----------------------------------------------------------------------------------

class ReferenceModel
{
public:
  ReferenceModel() : _channels(0), _irLen(1), _h(), _f(), _ring(), _pos(0) {}

  void init(size_t channels, size_t irLen, const std::vector<float>& ir, const std::vector<float>& feedback)
  {
    _channels = channels;
    _irLen = irLen;
    _h.assign(channels * irLen, 0.0);
    for (size_t i=0; i<_h.size(); ++i)
    {
      _h[i] = static_cast<double>(ir[i]);
    }
    _f.assign(channels * channels, 0.0);
    setFeedback(feedback);
    _ring.assign(channels * irLen, 0.0);
    _pos = 0;
  }

  void setFeedback(const std::vector<float>& feedback)
  {
    for (size_t i=0; i<_f.size(); ++i)
    {
      _f[i] = static_cast<double>(feedback[i]);
    }
  }

  void process(const std::vector<std::vector<float> >& input,
               size_t start,
               size_t frames,
               std::vector<std::vector<double> >& output)
  {
    const size_t c = _channels;
    const size_t L = _irLen;
    std::vector<double> a(c * c, 0.0);
    std::vector<double> b(c, 0.0);
    std::vector<double> past(c, 0.0);
    std::vector<double> u(c, 0.0);

    for (size_t n=0; n<frames; ++n)
    {
      // All past contributions are completed before the simultaneous solve.
      for (size_t i=0; i<c; ++i)
      {
        double p = 0.0;
        for (size_t k=1; k<L; ++k)
        {
          const size_t index = (_pos + L - k) % L;
          p += _h[i*L + k] * _ring[i*L + index];
        }
        past[i] = p;
      }

      for (size_t i=0; i<c; ++i)
      {
        double bi = static_cast<double>(input[i][start+n]);
        for (size_t j=0; j<c; ++j)
        {
          bi += _f[i*c + j] * past[j];
        }
        b[i] = bi;

        for (size_t j=0; j<c; ++j)
        {
          a[i*c + j] = (i == j ? 1.0 : 0.0) - _f[i*c + j] * _h[j*L];
        }
      }

      Solve(a, b, c);

      for (size_t i=0; i<c; ++i)
      {
        u[i] = b[i];
        output[i][start+n] = _h[i*L] * u[i] + past[i];
      }
      for (size_t i=0; i<c; ++i)
      {
        _ring[i*L + _pos] = u[i];
      }
      _pos = (_pos + 1) % L;
    }
  }

private:
  static void Solve(std::vector<double>& a, std::vector<double>& b, size_t n)
  {
    for (size_t col=0; col<n; ++col)
    {
      size_t best = col;
      double bestAbs = std::fabs(a[col*n + col]);
      for (size_t row=col+1; row<n; ++row)
      {
        const double value = std::fabs(a[row*n + col]);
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
          std::swap(a[col*n + k], a[best*n + k]);
        }
        std::swap(b[col], b[best]);
      }
      const double diag = a[col*n + col];
      for (size_t row=col+1; row<n; ++row)
      {
        const double factor = a[row*n + col] / diag;
        if (factor == 0.0)
        {
          continue;
        }
        for (size_t k=col; k<n; ++k)
        {
          a[row*n + k] -= factor * a[col*n + k];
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
        acc -= a[row*n + k] * b[k];
      }
      b[row] = acc / a[row*n + row];
    }
  }

  size_t _channels;
  size_t _irLen;
  std::vector<double> _h;
  std::vector<double> _f;
  std::vector<double> _ring;
  size_t _pos;
};


// ----------------------------------------------------------------------------------
// Helpers
// ----------------------------------------------------------------------------------

std::vector<std::vector<float> > MakeInput(size_t channels, size_t frames, unsigned seed)
{
  std::vector<std::vector<float> > input(channels, std::vector<float>(frames, 0.0f));
  for (size_t c=0; c<channels; ++c)
  {
    for (size_t n=0; n<frames; ++n)
    {
      const double t = static_cast<double>(n);
      const double value = 0.31 * std::sin(0.19 * t * (static_cast<double>(c) + 1.0) + 0.7 * static_cast<double>(seed))
                         + 0.17 * std::cos(0.071 * t + 0.3 * static_cast<double>(c + seed))
                         + ((n % 17 == 0) ? 0.4 : 0.0);
      input[c][n] = static_cast<float>(value);
    }
  }
  return input;
}

std::vector<float> MakeDecayIr(size_t channels, size_t irLen, double base, double scale, unsigned seed)
{
  std::vector<float> ir(channels * irLen, 0.0f);
  for (size_t c=0; c<channels; ++c)
  {
    for (size_t k=0; k<irLen; ++k)
    {
      const double alternation = ((k + c + seed) % 3 == 0) ? -1.0 : 1.0;
      double value = scale * std::pow(base, static_cast<double>(k)) * alternation;
      if (k == 0)
      {
        value = scale;
      }
      ir[c*irLen + k] = static_cast<float>(value);
    }
  }
  return ir;
}

double IrL1(const std::vector<float>& ir, size_t irLen, size_t channel)
{
  double sum = 0.0;
  for (size_t k=0; k<irLen; ++k)
  {
    sum += std::fabs(static_cast<double>(ir[channel*irLen + k]));
  }
  return sum;
}

double FeedbackRowSum(const std::vector<float>& feedback, size_t channels, size_t row)
{
  double sum = 0.0;
  for (size_t j=0; j<channels; ++j)
  {
    sum += std::fabs(static_cast<double>(feedback[row*channels + j]));
  }
  return sum;
}

bool IsStableConfig(const std::vector<float>& ir, size_t channels, size_t irLen,
                    const std::vector<float>& feedback)
{
  for (size_t i=0; i<channels; ++i)
  {
    if (!(IrL1(ir, irLen, i) * FeedbackRowSum(feedback, channels, i) <= 0.95))
    {
      return false;
    }
  }
  return true;
}

void ProcessChunked(fftconvolver::FeedbackConvolver& conv,
                    const std::vector<std::vector<float> >& input,
                    std::vector<std::vector<float> >& output,
                    size_t start,
                    size_t frames,
                    const size_t* pattern,
                    size_t patternLength)
{
  const size_t channels = input.size();
  std::vector<const float*> inPtrs(channels, static_cast<const float*>(0));
  std::vector<float*> outPtrs(channels, static_cast<float*>(0));
  size_t processed = 0;
  size_t patternIndex = 0;
  while (processed < frames)
  {
    const size_t chunk = std::min(pattern[patternIndex % patternLength], frames - processed);
    for (size_t c=0; c<channels; ++c)
    {
      inPtrs[c] = input[c].data() + start + processed;
      outPtrs[c] = output[c].data() + start + processed;
    }
    conv.process(inPtrs.data(), outPtrs.data(), chunk);
    processed += chunk;
    ++patternIndex;
  }
}

int CountNonFinite(const std::vector<std::vector<float> >& values)
{
  int nonFinite = 0;
  for (size_t c=0; c<values.size(); ++c)
  {
    for (size_t n=0; n<values[c].size(); ++n)
    {
      if (!std::isfinite(static_cast<double>(values[c][n])))
      {
        ++nonFinite;
      }
    }
  }
  return nonFinite;
}

int CompareOutputs(const std::vector<std::vector<float> >& actual,
                   const std::vector<std::vector<double> >& expected,
                   size_t frames)
{
  for (size_t c=0; c<actual.size(); ++c)
  {
    for (size_t n=0; n<frames; ++n)
    {
      const double value = static_cast<double>(actual[c][n]);
      TASK_CHECK(std::isfinite(value));
      const double tolerance = kAbsTolerance + kRelTolerance * std::fabs(expected[c][n]);
      TASK_CHECK(std::fabs(value - expected[c][n]) <= tolerance);
    }
  }
  return 0;
}

std::vector<std::vector<float> > MakeOutputs(size_t channels, size_t frames)
{
  return std::vector<std::vector<float> >(channels, std::vector<float>(frames, -12345.0f));
}

std::vector<std::vector<double> > MakeReference(size_t channels, size_t frames)
{
  return std::vector<std::vector<double> >(channels, std::vector<double>(frames, 0.0));
}

unsigned long long ExpectedTransforms(size_t channels, size_t frames, size_t B)
{
  return static_cast<unsigned long long>(channels) * static_cast<unsigned long long>(frames / B);
}


// ----------------------------------------------------------------------------------
// Algebra group
// ----------------------------------------------------------------------------------

int CaseAlgebraInstantTwoWay()
{
  const size_t channels = 2;
  const size_t B = 8;
  const size_t irLen = 5;
  const size_t frames = 24;

  std::vector<float> ir(2 * irLen, 0.0f);
  ir[0*irLen+0] = 1.0f; ir[0*irLen+1] = 0.5f; ir[0*irLen+2] = -0.25f; ir[0*irLen+3] = 0.125f;
  ir[1*irLen+0] = 1.0f; ir[1*irLen+1] = -0.4f; ir[1*irLen+2] = 0.2f; ir[1*irLen+3] = 0.1f; ir[1*irLen+4] = 0.05f;

  std::vector<float> feedback(4, 0.0f);
  feedback[0*2+1] = 0.2f;
  feedback[1*2+0] = 0.1f;

  TASK_CHECK(IsStableConfig(ir, channels, irLen, feedback));

  std::vector<std::vector<float> > input = MakeInput(channels, frames, 3);
  input[0][0] = 1.0f;
  input[1][0] = 0.0f;

  ReferenceModel reference;
  reference.init(channels, irLen, ir, feedback);
  std::vector<std::vector<double> > expected = MakeReference(channels, frames);
  reference.process(input, 0, frames, expected);

  fftconvolver::FeedbackConvolver conv;
  TASK_CHECK(conv.init(channels, B, irLen, ir.data(), feedback.data()));

  const size_t pattern[] = {1, 7, 31};
  std::vector<std::vector<float> > actual = MakeOutputs(channels, frames);
  ProcessChunked(conv, input, actual, 0, frames, pattern, 3);

  // The first frame is the closed-form instantaneous coupling example.
  TASK_CHECK(std::isfinite(static_cast<double>(actual[0][0])));
  TASK_CHECK(std::isfinite(static_cast<double>(actual[1][0])));
  TASK_CHECK(std::fabs(static_cast<double>(actual[0][0]) - 1.0/0.98) < 1e-5);
  TASK_CHECK(std::fabs(static_cast<double>(actual[1][0]) - 0.1/0.98) < 1e-5);

  TASK_CHECK(CompareOutputs(actual, expected, frames) == 0);

  const fftconvolver::FeedbackStats stats = conv.stats();
  TASK_CHECK(stats.frames == frames);
  TASK_CHECK(stats.tailBlocks == 0);
  return 0;
}


int CaseAlgebraZeroInstantTap()
{
  const size_t channels = 2;
  const size_t B = 8;
  const size_t irLen = 6;
  const size_t frames = 24;

  std::vector<float> ir(channels * irLen, 0.0f);
  ir[0*irLen+0] = 1.0f; ir[0*irLen+1] = 0.3f; ir[0*irLen+2] = -0.2f;
  ir[0*irLen+3] = 0.1f; ir[0*irLen+4] = 0.0f; ir[0*irLen+5] = 0.05f;
  ir[1*irLen+0] = 0.0f; ir[1*irLen+1] = 0.4f; ir[1*irLen+2] = 0.2f;
  ir[1*irLen+3] = -0.1f; ir[1*irLen+4] = 0.05f; ir[1*irLen+5] = 0.0f;

  std::vector<float> feedback(4, 0.0f);
  feedback[0*2+1] = 0.2f;
  feedback[1*2+0] = 0.1f;
  TASK_CHECK(IsStableConfig(ir, channels, irLen, feedback));

  std::vector<std::vector<float> > input(channels, std::vector<float>(frames, 0.0f));
  input[0][0] = 1.0f;
  for (size_t n=6; n<frames; n+=5)
  {
    input[1][n] = -0.5f;
  }

  ReferenceModel reference;
  reference.init(channels, irLen, ir, feedback);
  std::vector<std::vector<double> > expected = MakeReference(channels, frames);
  reference.process(input, 0, frames, expected);

  fftconvolver::FeedbackConvolver conv;
  TASK_CHECK(conv.init(channels, B, irLen, ir.data(), feedback.data()));
  const size_t pattern[] = {7, 1, 31};
  std::vector<std::vector<float> > actual = MakeOutputs(channels, frames);
  ProcessChunked(conv, input, actual, 0, frames, pattern, 3);

  // With h1[0] == 0 channel 1 has no instantaneous term, so A is triangular:
  // y0[0] = 1 and y1[0] = 0, while u1[0] = 0.1 still feeds later frames.
  TASK_CHECK(std::isfinite(static_cast<double>(actual[0][0])));
  TASK_CHECK(std::isfinite(static_cast<double>(actual[1][0])));
  TASK_CHECK(std::fabs(static_cast<double>(actual[0][0]) - 1.0) < 1e-6);
  TASK_CHECK(std::fabs(static_cast<double>(actual[1][0]) - 0.0) < 1e-6);

  TASK_CHECK(CompareOutputs(actual, expected, frames) == 0);
  TASK_CHECK(conv.stats().frames == frames);
  TASK_CHECK(conv.stats().tailBlocks == 0);
  return 0;
}


int CaseAlgebraParameterValidation()
{
  const size_t irLen = 4;
  std::vector<float> ir(2 * irLen, 0.0f);
  ir[0] = 0.5f; ir[irLen] = 0.5f;
  for (size_t k=1; k<irLen; ++k)
  {
    ir[k] = 0.1f;
    ir[irLen+k] = 0.1f;
  }
  std::vector<float> feedback(4, 0.0f);
  feedback[1] = 0.2f;
  feedback[2] = 0.2f;
  TASK_CHECK(IsStableConfig(ir, 2, irLen, feedback));

  fftconvolver::FeedbackConvolver conv;
  TASK_CHECK(!conv.init(0, 8, irLen, ir.data(), feedback.data()));
  TASK_CHECK(!conv.init(9, 8, irLen, ir.data(), feedback.data()));
  TASK_CHECK(!conv.init(2, 0, irLen, ir.data(), feedback.data()));
  TASK_CHECK(!conv.init(2, 4, irLen, ir.data(), feedback.data()));
  TASK_CHECK(!conv.init(2, 12, irLen, ir.data(), feedback.data()));
  TASK_CHECK(!conv.init(2, 512, irLen, ir.data(), feedback.data()));
  TASK_CHECK(!conv.init(2, 8, 0, ir.data(), feedback.data()));
  TASK_CHECK(!conv.init(2, 8, 65537, ir.data(), feedback.data()));
  TASK_CHECK(!conv.init(2, 8, irLen, static_cast<const float*>(0), feedback.data()));
  TASK_CHECK(!conv.init(2, 8, irLen, ir.data(), static_cast<const float*>(0)));

  // A finite but unstable row is rejected.
  std::vector<float> tooLoud(4, 0.0f);
  tooLoud[0] = 10.0f;
  TASK_CHECK(!conv.init(2, 8, irLen, ir.data(), tooLoud.data()));

  // Still unconfigured after all failures.
  std::vector<std::vector<float> > input(2, std::vector<float>(6, 0.25f));
  std::vector<std::vector<float> > output = MakeOutputs(2, 6);
  const float* inPtrs[2] = {input[0].data(), input[1].data()};
  float* outPtrs[2] = {output[0].data(), output[1].data()};
  conv.process(inPtrs, outPtrs, 6);
  TASK_CHECK(CountNonFinite(output) == 0);
  TASK_CHECK(std::isfinite(static_cast<double>(output[0][0])));
  TASK_CHECK(output[0][0] == 0.0f);
  TASK_CHECK(conv.stats().frames == 0);

  // Boundary values that are legal.
  TASK_CHECK(conv.init(1, 8, 1, ir.data(), feedback.data()));
  std::vector<float> bigIr(8 * 65536, 0.0f);
  bigIr[0] = 0.5f;
  std::vector<float> zeroFeedback(64, 0.0f);
  TASK_CHECK(conv.init(8, 256, 65536, bigIr.data(), zeroFeedback.data()));
  TASK_CHECK(conv.stats().frames == 0);
  return 0;
}


int CaseAlgebraThreeWaySigned()
{
  const size_t channels = 3;
  const size_t B = 16;
  const size_t irLen = 7;
  const size_t frames = 33;

  std::vector<float> ir(channels * irLen, 0.0f);
  const float h0[] = {1.0f, 0.8f, 0.5f};
  const float h1[] = {-0.6f, 0.4f, -0.3f};
  const float h2[] = {0.3f, -0.2f, 0.2f};
  const float h3[] = {-0.15f, 0.1f, -0.1f};
  const float h4[] = {0.1f, -0.05f, 0.05f};
  const float h5[] = {-0.05f, 0.02f, -0.02f};
  const float h6[] = {0.02f, -0.01f, 0.01f};
  const float* taps[] = {h0, h1, h2, h3, h4, h5, h6};
  for (size_t k=0; k<irLen; ++k)
  {
    for (size_t c=0; c<channels; ++c)
    {
      ir[c*irLen + k] = taps[k][c];
    }
  }

  std::vector<float> feedback(channels * channels, 0.0f);
  feedback[0*3+1] = -0.15f; feedback[0*3+2] = 0.10f;
  feedback[1*3+0] = -0.10f; feedback[1*3+2] = 0.20f;
  feedback[2*3+0] = 0.05f;  feedback[2*3+1] = -0.10f;

  TASK_CHECK(IsStableConfig(ir, channels, irLen, feedback));

  const std::vector<std::vector<float> > input = MakeInput(channels, frames, 11);

  ReferenceModel reference;
  reference.init(channels, irLen, ir, feedback);
  std::vector<std::vector<double> > expected = MakeReference(channels, frames);
  reference.process(input, 0, frames, expected);

  fftconvolver::FeedbackConvolver conv;
  TASK_CHECK(conv.init(channels, B, irLen, ir.data(), feedback.data()));
  const size_t pattern[] = {1, 7, 31};
  std::vector<std::vector<float> > actual = MakeOutputs(channels, frames);
  ProcessChunked(conv, input, actual, 0, frames, pattern, 3);

  TASK_CHECK(CompareOutputs(actual, expected, frames) == 0);
  TASK_CHECK(conv.stats().tailBlocks == 0);
  return 0;
}


int CaseAlgebraCrossAliasing()
{
  const size_t channels = 2;
  const size_t B = 8;
  const size_t irLen = 4;
  const size_t frames = 20;

  std::vector<float> ir(channels * irLen, 0.0f);
  ir[0*irLen+0] = 0.9f; ir[0*irLen+1] = 0.4f; ir[0*irLen+2] = -0.2f; ir[0*irLen+3] = 0.1f;
  ir[1*irLen+0] = 0.7f; ir[1*irLen+1] = -0.3f; ir[1*irLen+2] = 0.15f; ir[1*irLen+3] = -0.05f;

  std::vector<float> feedback(4, 0.0f);
  feedback[0*2+1] = 0.25f;
  feedback[1*2+0] = -0.2f;
  TASK_CHECK(IsStableConfig(ir, channels, irLen, feedback));

  const std::vector<std::vector<float> > original = MakeInput(channels, frames, 5);
  std::vector<float> channel0(original[0]);   // plain input channel 0
  std::vector<float> shared(original[1]);     // input channel 1 == output channel 0

  ReferenceModel reference;
  reference.init(channels, irLen, ir, feedback);
  std::vector<std::vector<double> > expected = MakeReference(channels, frames);
  reference.process(original, 0, frames, expected);

  fftconvolver::FeedbackConvolver conv;
  TASK_CHECK(conv.init(channels, B, irLen, ir.data(), feedback.data()));

  std::vector<float> other(frames, -777.0f);
  const size_t pattern[] = {3, 5};
  size_t processed = 0;
  size_t pi = 0;
  while (processed < frames)
  {
    const size_t chunk = std::min(pattern[pi % 2], frames - processed);
    const float* inPtrs[2] = {channel0.data() + processed, shared.data() + processed};
    float* outPtrs[2] = {shared.data() + processed, other.data() + processed};
    conv.process(inPtrs, outPtrs, chunk);
    processed += chunk;
    ++pi;
  }

  std::vector<std::vector<float> > actual(2);
  actual[0] = shared;   // channel 0 output landed on the former input 1 buffer
  actual[1] = other;
  TASK_CHECK(CompareOutputs(actual, expected, frames) == 0);
  TASK_CHECK(conv.stats().frames == frames);
  return 0;
}


int CaseAlgebraSilenceZeroLengthAndUninitialized()
{
  const size_t channels = 2;
  const size_t B = 8;
  const size_t irLen = 4;
  const size_t frames = 20;

  std::vector<float> ir(channels * irLen, 0.0f);
  ir[0*irLen+0] = 0.8f; ir[0*irLen+1] = 0.2f;
  ir[1*irLen+0] = 0.6f; ir[1*irLen+1] = -0.1f;
  std::vector<float> feedback(4, 0.0f);
  feedback[0*2+1] = 0.2f;
  feedback[1*2+0] = 0.15f;
  TASK_CHECK(IsStableConfig(ir, channels, irLen, feedback));

  // Silence in => silence out, with the frame counter still advancing.
  {
    std::vector<std::vector<float> > input(channels, std::vector<float>(frames, 0.0f));
    std::vector<std::vector<float> > output = MakeOutputs(channels, frames);
    fftconvolver::FeedbackConvolver conv;
    TASK_CHECK(conv.init(channels, B, irLen, ir.data(), feedback.data()));
    const size_t pattern[] = {7};
    ProcessChunked(conv, input, output, 0, frames, pattern, 1);
    for (size_t c=0; c<channels; ++c)
    {
      for (size_t n=0; n<frames; ++n)
      {
        const double value = static_cast<double>(output[c][n]);
        TASK_CHECK(std::isfinite(value));
        TASK_CHECK(value == 0.0);
      }
    }
    TASK_CHECK(conv.stats().frames == frames);
    TASK_CHECK(conv.stats().tailBlocks == 0);

    // frames == 0 may be called with null pointers and must not advance.
    conv.process(0, 0, 0);
    TASK_CHECK(conv.stats().frames == frames);
  }

  // Before a successful init the provided outputs are zeroed and nothing advances.
  {
    fftconvolver::FeedbackConvolver conv;
    std::vector<float> invalidFeedback(4, 0.0f);
    TASK_CHECK(!conv.init(channels, 7, irLen, ir.data(), invalidFeedback.data())); // B not a power of two

    std::vector<std::vector<float> > input(channels, std::vector<float>(frames, 0.5f));
    std::vector<std::vector<float> > output = MakeOutputs(channels, frames);
    const float* inPtrs[2] = {input[0].data(), input[1].data()};
    float* outPtrs[2] = {output[0].data(), output[1].data()};
    conv.process(inPtrs, outPtrs, frames);
    for (size_t c=0; c<channels; ++c)
    {
      for (size_t n=0; n<frames; ++n)
      {
        const double value = static_cast<double>(output[c][n]);
        TASK_CHECK(std::isfinite(value));
        TASK_CHECK(value == 0.0);
      }
    }
    const fftconvolver::FeedbackStats stats = conv.stats();
    TASK_CHECK(stats.frames == 0);
    TASK_CHECK(stats.tailBlocks == 0);

    // A later valid init starts from a clean state.
    TASK_CHECK(conv.init(channels, B, irLen, ir.data(), feedback.data()));
    TASK_CHECK(conv.stats().frames == 0);
  }

  return 0;
}


// ----------------------------------------------------------------------------------
// Tail group
// ----------------------------------------------------------------------------------

int CaseTailMultiplePartitions()
{
  const size_t channels = 2;
  const size_t B = 8;
  const size_t irLen = 37;
  const size_t frames = 64;

  const std::vector<float> ir = MakeDecayIr(channels, irLen, 0.85, 0.05, 2);
  std::vector<float> feedback(4, 0.0f);
  feedback[0*2+1] = 0.3f;
  feedback[1*2+0] = 0.25f;
  TASK_CHECK(IsStableConfig(ir, channels, irLen, feedback));

  // Impulse drive, then silence so the long tail is audible across partitions.
  std::vector<std::vector<float> > input(channels, std::vector<float>(frames, 0.0f));
  input[0][0] = 1.0f;
  input[1][0] = 0.5f;

  ReferenceModel reference;
  reference.init(channels, irLen, ir, feedback);
  std::vector<std::vector<double> > expected = MakeReference(channels, frames);
  reference.process(input, 0, frames, expected);

  fftconvolver::FeedbackConvolver conv;
  TASK_CHECK(conv.init(channels, B, irLen, ir.data(), feedback.data()));
  fftconvolver::detail::resetAudioFFTTransformCounts();

  const size_t pattern[] = {1, 7, 31, 5};
  std::vector<std::vector<float> > actual = MakeOutputs(channels, frames);
  ProcessChunked(conv, input, actual, 0, frames, pattern, 4);

  TASK_CHECK(CompareOutputs(actual, expected, frames) == 0);

  const fftconvolver::FeedbackStats stats = conv.stats();
  TASK_CHECK(stats.frames == frames);
  TASK_CHECK(stats.tailBlocks == channels * (frames / B));

  const fftconvolver::detail::AudioFFTTransformCounts& counts = fftconvolver::detail::audioFFTTransformCounts();
  TASK_CHECK(counts.forward == ExpectedTransforms(channels, frames, B));
  TASK_CHECK(counts.inverse == ExpectedTransforms(channels, frames, B));

  // Still ringing well after the input stopped.
  TASK_CHECK(std::fabs(static_cast<double>(actual[0][40])) > 1e-6);
  TASK_CHECK(std::fabs(static_cast<double>(actual[1][40])) > 1e-6);
  return 0;
}


int CaseTailDecay()
{
  const size_t channels = 2;
  const size_t B = 8;
  const size_t irLen = 24;
  const size_t frames = 40;

  const std::vector<float> ir = MakeDecayIr(channels, irLen, 0.9, 0.08, 7);
  std::vector<float> feedback(4, 0.0f);
  feedback[0*2+1] = 0.1f;
  feedback[1*2+0] = -0.1f;
  TASK_CHECK(IsStableConfig(ir, channels, irLen, feedback));

  std::vector<std::vector<float> > input(channels, std::vector<float>(frames, 0.0f));
  input[0][0] = 1.0f;

  ReferenceModel reference;
  reference.init(channels, irLen, ir, feedback);
  std::vector<std::vector<double> > expected = MakeReference(channels, frames);
  reference.process(input, 0, frames, expected);

  fftconvolver::FeedbackConvolver conv;
  TASK_CHECK(conv.init(channels, B, irLen, ir.data(), feedback.data()));
  const size_t pattern[] = {5};
  std::vector<std::vector<float> > actual = MakeOutputs(channels, frames);
  ProcessChunked(conv, input, actual, 0, frames, pattern, 1);

  TASK_CHECK(CompareOutputs(actual, expected, frames) == 0);
  TASK_CHECK(conv.stats().tailBlocks == channels * (frames / B));

  // The tail is non-zero, finite and decaying.
  TASK_CHECK(std::isfinite(static_cast<double>(actual[0][frames-1])));
  TASK_CHECK(std::isfinite(static_cast<double>(actual[0][irLen/2])));
  const double late = std::fabs(static_cast<double>(actual[0][frames-1]));
  const double earlyTail = std::fabs(static_cast<double>(actual[0][irLen/2]));
  TASK_CHECK(late > 0.0);
  TASK_CHECK(late < earlyTail);
  return 0;
}


int CaseTailBlockCommitCounting()
{
  const size_t channels = 3;
  const size_t B = 16;
  const size_t irLen = 41;
  const size_t frames = 96; // exactly 6 blocks

  const std::vector<float> ir = MakeDecayIr(channels, irLen, 0.87, 0.04, 13);
  std::vector<float> feedback(channels * channels, 0.0f);
  feedback[0*3+1] = 0.12f;
  feedback[1*3+2] = 0.15f;
  feedback[2*3+0] = -0.10f;
  TASK_CHECK(IsStableConfig(ir, channels, irLen, feedback));

  const std::vector<std::vector<float> > input = MakeInput(channels, frames, 17);

  ReferenceModel reference;
  reference.init(channels, irLen, ir, feedback);
  std::vector<std::vector<double> > expected = MakeReference(channels, frames);
  reference.process(input, 0, frames, expected);

  fftconvolver::FeedbackConvolver conv;
  TASK_CHECK(conv.init(channels, B, irLen, ir.data(), feedback.data()));
  fftconvolver::detail::resetAudioFFTTransformCounts();

  // Drive one host frame per call: the long tail must still advance only on
  // complete B-frame commits, not per sample or per callback.
  std::vector<std::vector<float> > actual = MakeOutputs(channels, frames);
  const size_t pattern[] = {1};
  ProcessChunked(conv, input, actual, 0, frames, pattern, 1);

  TASK_CHECK(CompareOutputs(actual, expected, frames) == 0);

  const fftconvolver::FeedbackStats stats = conv.stats();
  TASK_CHECK(stats.frames == frames);
  TASK_CHECK(stats.tailBlocks == channels * 6);

  const fftconvolver::detail::AudioFFTTransformCounts& counts = fftconvolver::detail::audioFFTTransformCounts();
  TASK_CHECK(counts.forward == static_cast<unsigned long long>(channels) * 6ull);
  TASK_CHECK(counts.inverse == static_cast<unsigned long long>(channels) * 6ull);
  TASK_CHECK(counts.inverse < static_cast<unsigned long long>(frames));
  return 0;
}


int CaseTailShortIr()
{
  const size_t channels = 2;
  const size_t B = 8;
  const size_t irLen = 8; // equals B: everything is direct
  const size_t frames = 40;

  const std::vector<float> ir = MakeDecayIr(channels, irLen, 0.8, 0.1, 19);
  std::vector<float> feedback(4, 0.0f);
  feedback[0*2+1] = 0.2f;
  feedback[1*2+0] = -0.2f;
  TASK_CHECK(IsStableConfig(ir, channels, irLen, feedback));

  const std::vector<std::vector<float> > input = MakeInput(channels, frames, 23);

  ReferenceModel reference;
  reference.init(channels, irLen, ir, feedback);
  std::vector<std::vector<double> > expected = MakeReference(channels, frames);
  reference.process(input, 0, frames, expected);

  fftconvolver::FeedbackConvolver conv;
  TASK_CHECK(conv.init(channels, B, irLen, ir.data(), feedback.data()));
  fftconvolver::detail::resetAudioFFTTransformCounts();

  const size_t pattern[] = {7};
  std::vector<std::vector<float> > actual = MakeOutputs(channels, frames);
  ProcessChunked(conv, input, actual, 0, frames, pattern, 1);

  TASK_CHECK(CompareOutputs(actual, expected, frames) == 0);
  TASK_CHECK(conv.stats().frames == frames);
  TASK_CHECK(conv.stats().tailBlocks == 0);

  const fftconvolver::detail::AudioFFTTransformCounts& counts = fftconvolver::detail::audioFFTTransformCounts();
  TASK_CHECK(counts.forward == 0);
  TASK_CHECK(counts.inverse == 0);
  return 0;
}


// ----------------------------------------------------------------------------------
// Updates group
// ----------------------------------------------------------------------------------

int CaseUpdatesHalfBlock()
{
  const size_t channels = 2;
  const size_t B = 8;
  const size_t irLen = 20;
  const size_t frames = 40;
  const size_t switchFrame = 5; // inside the first block

  const std::vector<float> ir = MakeDecayIr(channels, irLen, 0.82, 0.06, 29);
  std::vector<float> first(4, 0.0f);
  first[0*2+1] = 0.25f;
  first[1*2+0] = 0.10f;
  std::vector<float> second(4, 0.0f);
  second[0*2+1] = -0.15f;
  second[1*2+0] = 0.30f;
  TASK_CHECK(IsStableConfig(ir, channels, irLen, first));
  TASK_CHECK(IsStableConfig(ir, channels, irLen, second));

  const std::vector<std::vector<float> > input = MakeInput(channels, frames, 31);

  ReferenceModel reference;
  reference.init(channels, irLen, ir, first);
  std::vector<std::vector<double> > expected = MakeReference(channels, frames);
  reference.process(input, 0, switchFrame, expected);
  reference.setFeedback(second);
  reference.process(input, switchFrame, frames - switchFrame, expected);

  fftconvolver::FeedbackConvolver conv;
  TASK_CHECK(conv.init(channels, B, irLen, ir.data(), first.data()));

  const size_t patternA[] = {2, 3};
  std::vector<std::vector<float> > actual = MakeOutputs(channels, frames);
  ProcessChunked(conv, input, actual, 0, switchFrame, patternA, 2);
  TASK_CHECK(conv.setFeedback(second.data()));
  const size_t patternB[] = {7, 31};
  ProcessChunked(conv, input, actual, switchFrame, frames - switchFrame, patternB, 2);

  TASK_CHECK(CompareOutputs(actual, expected, frames) == 0);

  const fftconvolver::FeedbackStats stats = conv.stats();
  TASK_CHECK(stats.frames == frames);
  TASK_CHECK(stats.tailBlocks == channels * (frames / B));
  return 0;
}


int CaseUpdatesInvalidRetained()
{
  const size_t channels = 2;
  const size_t B = 8;
  const size_t irLen = 16;
  const size_t frames = 36;

  const std::vector<float> ir = MakeDecayIr(channels, irLen, 0.84, 0.07, 37);
  std::vector<float> feedback(4, 0.0f);
  feedback[0*2+1] = 0.2f;
  feedback[1*2+0] = 0.15f;
  TASK_CHECK(IsStableConfig(ir, channels, irLen, feedback));

  const std::vector<std::vector<float> > input = MakeInput(channels, frames, 41);

  ReferenceModel reference;
  reference.init(channels, irLen, ir, feedback);
  std::vector<std::vector<double> > expected = MakeReference(channels, frames);
  reference.process(input, 0, frames, expected);

  fftconvolver::FeedbackConvolver conv;
  TASK_CHECK(conv.init(channels, B, irLen, ir.data(), feedback.data()));

  std::vector<std::vector<float> > actual = MakeOutputs(channels, frames);
  const size_t pattern[] = {5, 7};
  ProcessChunked(conv, input, actual, 0, 17, pattern, 2);

  // Unstable, non-finite, and null updates are rejected without changing state.
  std::vector<float> unstable(4, 0.0f);
  unstable[0] = 100.0f;
  unstable[1] = 100.0f;
  TASK_CHECK(!conv.setFeedback(unstable.data()));
  std::vector<float> nonFinite(4, 0.0f);
  nonFinite[0] = std::numeric_limits<float>::quiet_NaN();
  TASK_CHECK(!conv.setFeedback(nonFinite.data()));
  TASK_CHECK(!conv.setFeedback(static_cast<const float*>(0)));

  // Rejected re-initialization must also leave the running configuration intact.
  std::vector<float> nonFiniteIr(ir);
  nonFiniteIr[3] = std::numeric_limits<float>::infinity();
  TASK_CHECK(!conv.init(channels, B, irLen, nonFiniteIr.data(), feedback.data()));
  TASK_CHECK(!conv.init(channels, B, irLen, ir.data(), unstable.data()));

  ProcessChunked(conv, input, actual, 17, frames - 17, pattern, 2);

  TASK_CHECK(CompareOutputs(actual, expected, frames) == 0);
  const fftconvolver::FeedbackStats stats = conv.stats();
  TASK_CHECK(stats.frames == frames);
  TASK_CHECK(stats.tailBlocks == channels * (frames / B));
  return 0;
}


int CaseUpdatesReset()
{
  const size_t channels = 2;
  const size_t B = 8;
  const size_t irLen = 20;
  const size_t frames = 32;
  const size_t firstRun = 13;

  const std::vector<float> ir = MakeDecayIr(channels, irLen, 0.86, 0.06, 43);
  std::vector<float> feedback(4, 0.0f);
  feedback[0*2+1] = 0.22f;
  feedback[1*2+0] = -0.18f;
  TASK_CHECK(IsStableConfig(ir, channels, irLen, feedback));

  const std::vector<std::vector<float> > input = MakeInput(channels, frames, 47);

  ReferenceModel reference;
  reference.init(channels, irLen, ir, feedback);
  std::vector<std::vector<double> > expected = MakeReference(channels, frames);
  reference.process(input, 0, frames, expected);

  fftconvolver::FeedbackConvolver conv;
  TASK_CHECK(conv.init(channels, B, irLen, ir.data(), feedback.data()));
  const size_t pattern[] = {7};

  std::vector<std::vector<float> > firstOutput = MakeOutputs(channels, frames);
  ProcessChunked(conv, input, firstOutput, 0, firstRun, pattern, 1);
  TASK_CHECK(conv.stats().frames == firstRun);

  conv.reset();
  const fftconvolver::FeedbackStats afterReset = conv.stats();
  TASK_CHECK(afterReset.frames == 0);
  TASK_CHECK(afterReset.tailBlocks == 0);

  // The retained IR/F still produce the same result from a clean history.
  std::vector<std::vector<float> > secondOutput = MakeOutputs(channels, frames);
  ProcessChunked(conv, input, secondOutput, 0, frames, pattern, 1);
  TASK_CHECK(CompareOutputs(secondOutput, expected, frames) == 0);
  TASK_CHECK(conv.stats().frames == frames);
  TASK_CHECK(conv.stats().tailBlocks == channels * (frames / B));

  // The second run must not be contaminated by the first run.
  fftconvolver::FeedbackConvolver fresh;
  TASK_CHECK(fresh.init(channels, B, irLen, ir.data(), feedback.data()));
  std::vector<std::vector<float> > freshOutput = MakeOutputs(channels, frames);
  ProcessChunked(fresh, input, freshOutput, 0, frames, pattern, 1);
  for (size_t c=0; c<channels; ++c)
  {
    for (size_t n=0; n<frames; ++n)
    {
      TASK_CHECK(std::isfinite(static_cast<double>(secondOutput[c][n])));
      TASK_CHECK(std::isfinite(static_cast<double>(freshOutput[c][n])));
      TASK_CHECK(secondOutput[c][n] == freshOutput[c][n]);
    }
  }
  return 0;
}


int CaseUpdatesChunking()
{
  const size_t channels = 2;
  const size_t B = 8;
  const size_t irLen = 32;
  const size_t frames = 50;

  const std::vector<float> ir = MakeDecayIr(channels, irLen, 0.88, 0.05, 53);
  std::vector<float> feedback(4, 0.0f);
  feedback[0*2+1] = 0.12f;
  feedback[1*2+0] = 0.09f;
  TASK_CHECK(IsStableConfig(ir, channels, irLen, feedback));

  const std::vector<std::vector<float> > input = MakeInput(channels, frames, 59);

  ReferenceModel reference;
  reference.init(channels, irLen, ir, feedback);
  std::vector<std::vector<double> > expected = MakeReference(channels, frames);
  reference.process(input, 0, frames, expected);

  const size_t patterns[3][1] = {{1}, {7}, {31}};
  for (size_t variant=0; variant<3; ++variant)
  {
    fftconvolver::FeedbackConvolver conv;
    TASK_CHECK(conv.init(channels, B, irLen, ir.data(), feedback.data()));
    std::vector<std::vector<float> > actual = MakeOutputs(channels, frames);
    ProcessChunked(conv, input, actual, 0, frames, patterns[variant], 1);
    TASK_CHECK(CompareOutputs(actual, expected, frames) == 0);
    TASK_CHECK(conv.stats().frames == frames);
    TASK_CHECK(conv.stats().tailBlocks == channels * (frames / B));
  }
  return 0;
}


int CaseUpdatesRealtimeAllocations()
{
  const size_t channels = 2;
  const size_t B = 8;
  const size_t irLen = 20;
  const size_t frames = 9;

  const std::vector<float> ir = MakeDecayIr(channels, irLen, 0.83, 0.06, 61);
  std::vector<float> feedback(4, 0.0f);
  feedback[0*2+1] = 0.2f;
  feedback[1*2+0] = 0.1f;
  TASK_CHECK(IsStableConfig(ir, channels, irLen, feedback));

  fftconvolver::FeedbackConvolver conv;
  TASK_CHECK(conv.init(channels, B, irLen, ir.data(), feedback.data()));

  std::vector<std::vector<float> > input = MakeInput(channels, frames, 67);
  std::vector<std::vector<float> > output = MakeOutputs(channels, frames);
  const float* inPtrs[2] = {input[0].data(), input[1].data()};
  float* outPtrs[2] = {output[0].data(), output[1].data()};
  std::vector<float> replacement(4, 0.0f);
  replacement[0*2+1] = 0.05f;
  replacement[1*2+0] = 0.05f;

  // Warm up (init allocation already happened), then arm the counters.
  conv.process(inPtrs, outPtrs, 3);

  g_allocations = 0;
  g_deallocations = 0;
  g_trackAllocations = true;
  conv.process(inPtrs, outPtrs, frames);
  TASK_CHECK(conv.setFeedback(replacement.data()));
  conv.process(inPtrs, outPtrs, frames);
  conv.reset();
  g_trackAllocations = false;

  TASK_CHECK(g_allocations == 0);
  TASK_CHECK(g_deallocations == 0);

  // Output after reset is still valid (fresh start, retained IR/F).
  const fftconvolver::FeedbackStats stats = conv.stats();
  TASK_CHECK(stats.frames == 0);
  TASK_CHECK(stats.tailBlocks == 0);
  TASK_CHECK(conv.setFeedback(feedback.data()));

  g_allocations = 0;
  g_deallocations = 0;
  g_trackAllocations = true;
  conv.process(inPtrs, outPtrs, frames);
  g_trackAllocations = false;
  TASK_CHECK(g_allocations == 0);
  TASK_CHECK(g_deallocations == 0);
  TASK_CHECK(conv.stats().frames == frames);
  return 0;
}


} // End of anonymous namespace


// ----------------------------------------------------------------------------------
// Case registration
// ----------------------------------------------------------------------------------

const struct task_case task_cases[] =
{
  {"algebra", "instant_two_way", CaseAlgebraInstantTwoWay},
  {"algebra", "zero_instant_tap", CaseAlgebraZeroInstantTap},
  {"algebra", "parameter_validation", CaseAlgebraParameterValidation},
  {"algebra", "three_way_signed", CaseAlgebraThreeWaySigned},
  {"algebra", "cross_aliasing", CaseAlgebraCrossAliasing},
  {"algebra", "silence_zero_length_uninitialized", CaseAlgebraSilenceZeroLengthAndUninitialized},
  {"tail", "multiple_partitions", CaseTailMultiplePartitions},
  {"tail", "decay", CaseTailDecay},
  {"tail", "block_commit_counting", CaseTailBlockCommitCounting},
  {"tail", "short_ir", CaseTailShortIr},
  {"updates", "half_block", CaseUpdatesHalfBlock},
  {"updates", "invalid_retained", CaseUpdatesInvalidRetained},
  {"updates", "reset", CaseUpdatesReset},
  {"updates", "chunking", CaseUpdatesChunking},
  {"updates", "realtime_allocations", CaseUpdatesRealtimeAllocations},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
