#include <StftPitchShift/TimeWarp.h>

#include <StftPitchShift/RFFT.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>

using namespace stftpitchshift;

namespace
{
  std::vector<TimeAnchor> checkedAnchors(
    const size_t fftSize,
    const size_t analysisHop,
    const double sampleRate,
    const std::vector<TimeAnchor>& anchors)
  {
    if (fftSize != 512 && fftSize != 1024)
    {
      throw std::invalid_argument("TimeWarp: fftSize must be 512 or 1024!");
    }

    if (analysisHop != fftSize / 8 && analysisHop != fftSize / 4)
    {
      throw std::invalid_argument("TimeWarp: analysisHop must be fftSize/8 or fftSize/4!");
    }

    if (sampleRate != 44100.0 && sampleRate != 48000.0)
    {
      throw std::invalid_argument("TimeWarp: sampleRate must be 44100 or 48000!");
    }

    if (anchors.size() < 2)
    {
      throw std::invalid_argument("TimeWarp: at least two anchors are required!");
    }

    if (anchors.front().source != 0 || anchors.front().output != 0)
    {
      throw std::invalid_argument("TimeWarp: anchors must start at (0, 0)!");
    }

    for (size_t i = 1; i < anchors.size(); ++i)
    {
      if (anchors[i].source <= anchors[i - 1].source ||
          anchors[i].output <= anchors[i - 1].output)
      {
        throw std::invalid_argument("TimeWarp: anchors must be strictly increasing on both axes!");
      }

      const double slope =
        static_cast<double>(anchors[i].output - anchors[i - 1].output) /
        static_cast<double>(anchors[i].source - anchors[i - 1].source);

      if (!(slope >= 0.5 && slope <= 2.0))
      {
        throw std::invalid_argument("TimeWarp: anchor segment slope must be within [0.5, 2]!");
      }
    }

    for (size_t i = 0; i + 1 < anchors.size(); ++i)
    {
      if (anchors[i].source % analysisHop != 0)
      {
        throw std::invalid_argument("TimeWarp: corner source coordinates must be multiples of analysisHop!");
      }
    }

    return anchors;
  }
}

TimeWarp::TimeWarp(
  const size_t fftSize,
  const size_t analysisHop,
  const double sampleRate,
  const std::vector<TimeAnchor>& anchors) :
  fftSize(fftSize),
  hop(analysisHop),
  sampleRate(sampleRate),
  anchors(checkedAnchors(fftSize, analysisHop, sampleRate, anchors)),
  totalIn(this->anchors.back().source),
  totalOut(this->anchors.back().output),
  halfSize(fftSize / 2),
  fft(std::make_shared<RFFT>()),
  stft(fft, std::make_tuple(fftSize, fftSize), analysisHop),
  vocoder(fftSize, analysisHop, sampleRate),
  window(STFT<double>::symmetric_window(fftSize)),
  ring(fftSize, 0.0),
  acc(fftSize + 2 * analysisHop + 1, 0.0),
  norm(fftSize + 2 * analysisHop + 1, 0.0),
  frameIn(fftSize, 0.0),
  frameOut(fftSize, 0.0),
  dft(fftSize / 2 + 1)
{
  reset();
}

size_t TimeWarp::inputFrames() const
{
  return received;
}

size_t TimeWarp::outputFrames() const
{
  return delivered;
}

void TimeWarp::reset()
{
  received = 0;
  delivered = 0;
  nextFrame = 0;
  prevOut = 0;
  endLatched = false;
  framesComplete = false;

  std::fill(ring.begin(), ring.end(), 0.0);
  std::fill(acc.begin(), acc.end(), 0.0);
  std::fill(norm.begin(), norm.end(), 0.0);
  std::fill(frameIn.begin(), frameIn.end(), 0.0);
  std::fill(frameOut.begin(), frameOut.end(), 0.0);
  std::fill(dft.begin(), dft.end(), std::complex<double>(0.0, 0.0));

  vocoder.reset();
}

double TimeWarp::mapOutput(const double source) const
{
  size_t segment = anchors.size() - 2;

  if (source <= static_cast<double>(anchors.front().source))
  {
    segment = 0; // head preroll: extrapolate the first segment
  }
  else if (source < static_cast<double>(anchors.back().source))
  {
    size_t lo = 0;
    size_t hi = anchors.size() - 1;

    while (hi - lo > 1)
    {
      const size_t mid = lo + (hi - lo) / 2;

      if (static_cast<double>(anchors[mid].source) <= source)
      {
        lo = mid;
      }
      else
      {
        hi = mid;
      }
    }

    segment = lo;
  }
  // else: tail preroll, extrapolate the last segment

  const TimeAnchor& a = anchors[segment];
  const TimeAnchor& b = anchors[segment + 1];

  const double slope =
    static_cast<double>(b.output - a.output) /
    static_cast<double>(b.source - a.source);

  return static_cast<double>(a.output) +
    (source - static_cast<double>(a.source)) * slope;
}

long TimeWarp::outputCenter(const size_t frame) const
{
  return std::llround(mapOutput(static_cast<double>(frame * hop)));
}

bool TimeWarp::tryProcessFrame()
{
  if (framesComplete)
  {
    return false;
  }

  const long oc = outputCenter(nextFrame);

  if (oc - static_cast<long>(halfSize) >= static_cast<long>(totalOut))
  {
    // this and all further windows start beyond the final output frame
    framesComplete = true;
    return true;
  }

  const size_t center = nextFrame * hop;

  // input samples below min(center + halfSize, totalIn) must be present,
  // everything beyond the final anchor source is zero by definition
  const size_t need = center + halfSize;
  const size_t required = need < totalIn ? need : totalIn;

  if (received < required)
  {
    return false;
  }

  if (static_cast<size_t>(oc + static_cast<long>(halfSize) - static_cast<long>(delivered)) > acc.size())
  {
    return false; // output backpressure
  }

  const long base = static_cast<long>(center) - static_cast<long>(halfSize);

  for (size_t i = 0; i < fftSize; ++i)
  {
    const long index = base + static_cast<long>(i);

    frameIn[i] = (index >= 0 && static_cast<size_t>(index) < received)
      ? ring[static_cast<size_t>(index) % fftSize]
      : 0.0;
  }

  // shared production analysis: windowing + transform
  stft.reject(frameIn, frameOut, window);

  // the RFFT computes the bins 0..N/2-1, complete the nyquist bin
  // of the very same windowed frame right here
  double alternating = 0;

  for (size_t i = 0; i < fftSize; ++i)
  {
    alternating += (i & 1) ? -frameOut[i] : frameOut[i];
  }

  stft.transform(frameOut, dft);

  dft[fftSize / 2] = (2.0 / fftSize) * alternating;

  // shared production phase vocoder: unwrap with the true source
  // center distance, advance with the actual output center distance;
  // the very first frame is anchored to its analysis phase, which is
  // what the fixed analysis hop decode yields, all further frames
  // advance by the actual output center distances
  vocoder.encode(dft);
  vocoder.decode(dft, nextFrame == 0
    ? static_cast<double>(hop)
    : static_cast<double>(oc - prevOut));

  prevOut = oc;

  // the RFFT inverse transform covers the bins 1..N/2-1, the dc and
  // nyquist contributions of the very same spectrum are added below
  const double dc = 0.5 * dft[0].real();
  const double nq = 0.5 * dft[fftSize / 2].real();

  // shared production synthesis: transform + overlap-add
  stft.transform(dft, frameOut);

  for (size_t i = 0; i < fftSize; ++i)
  {
    frameOut[i] += (i & 1) ? (dc - nq) : (dc + nq);
  }

  // inject only the window part at or beyond the delivered position,
  // the head preroll part before output frame zero is dropped
  const long winStart = oc - static_cast<long>(halfSize);
  const long injLo = (std::max)(winStart, static_cast<long>(delivered));
  const long injHi = oc + static_cast<long>(halfSize);
  const size_t length = static_cast<size_t>(injHi - injLo);
  const size_t offset = static_cast<size_t>(injLo - static_cast<long>(delivered));
  const size_t shift = static_cast<size_t>(injLo - winStart);

  stft.inject(
    std::span<double>(acc).subspan(offset, length),
    std::span<const double>(frameOut).subspan(shift, length),
    std::span<double>(window).subspan(shift, length));

  // normalize the variable distance overlap by the true window product
  // sums instead of a fixed hop gain
  stft.inject(
    std::span<double>(norm).subspan(offset, length),
    std::span<const double>(window).subspan(shift, length),
    std::span<double>(window).subspan(shift, length));

  ++nextFrame;

  return true;
}

TimeWarp::Result TimeWarp::process(
  const std::span<const double> input,
  const std::span<double> output,
  const bool end)
{
  // rejections, before any state is modified

  if (received + input.size() > totalIn)
  {
    throw std::invalid_argument("TimeWarp: input exceeds the final anchor source!");
  }

  if (end && !endLatched && received + input.size() != totalIn)
  {
    throw std::invalid_argument("TimeWarp: end signaled but total input does not match the final anchor source!");
  }

  for (const double value : input)
  {
    if (!std::isfinite(value))
    {
      throw std::invalid_argument("TimeWarp: non-finite input sample!");
    }
  }

  Result result { 0, 0, delivered == totalOut };

  if (output.empty())
  {
    return result; // no progress at all
  }

  bool progress = true;

  while (progress)
  {
    progress = false;

    while (tryProcessFrame())
    {
      progress = true;
    }

    // deliver finalized output frames
    const long horizon = framesComplete
      ? static_cast<long>(totalOut)
      : outputCenter(nextFrame) - static_cast<long>(halfSize);

    size_t finalizable = 0;

    if (horizon > static_cast<long>(delivered))
    {
      finalizable = static_cast<size_t>(horizon - static_cast<long>(delivered));
    }

    if (finalizable > totalOut - delivered)
    {
      finalizable = totalOut - delivered;
    }

    const size_t count = (std::min)(finalizable, output.size() - result.produced);

    for (size_t i = 0; i < count; ++i)
    {
      output[result.produced++] = acc[i] / norm[i];
    }

    if (count)
    {
      std::move(acc.begin() + count, acc.end(), acc.begin());
      std::fill(acc.end() - count, acc.end(), 0.0);

      std::move(norm.begin() + count, norm.end(), norm.begin());
      std::fill(norm.end() - count, norm.end(), 0.0);

      delivered += count;
      progress = true;
    }

    // consume as much input as the window history allows
    const size_t center = nextFrame * hop;
    const size_t lo = center > halfSize ? center - halfSize : 0;

    while (result.consumed < input.size() &&
           received < totalIn &&
           received - lo < fftSize)
    {
      ring[received % fftSize] = input[result.consumed++];
      ++received;
      progress = true;
    }
  }

  if (end && result.consumed == input.size())
  {
    endLatched = true;
  }

  result.done = (delivered == totalOut);

  return result;
}
