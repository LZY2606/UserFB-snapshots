#include <StftPitchShift/TimeWarp.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <span>
#include <vector>

using namespace stftpitchshift;

// Generates a short track on the fly, warps it along a kinked anchor
// curve (the first half of the source is squeezed into half the time,
// the rest is stretched again) and writes the raw float64 mono PCM to
// the file given on the command line.
//
// usage: timewarp <output.pcm>

int main(int argc, char** argv)
{
  if (argc != 2)
  {
    std::cerr << "usage: " << argv[0] << " <output.pcm>" << std::endl;
    return 2;
  }

  const double samplerate = 48000;
  const double pi = 2.0 * std::acos(-1.0);

  // one second of a little three tone motif with a gentle fade in/out
  const size_t frames = 48000;
  std::vector<double> input(frames);

  for (size_t i = 0; i < frames; ++i)
  {
    const double t = static_cast<double>(i) / samplerate;
    const double envelope = 0.5 - 0.5 * std::cos(2.0 * pi * i / frames);

    input[i] = envelope * (
      0.30 * std::sin(2.0 * pi * 440.0 * t) +
      0.15 * std::sin(2.0 * pi * 659.26 * t) +
      0.05 * std::sin(2.0 * pi * 1320.0 * t));
  }

  // kinked warping curve:
  // - source [0, 24576]   -> output [0, 12288]     (slope 0.5, faster)
  // - source [24576, end] -> output [12288, 48000] (slower again)
  const std::vector<TimeAnchor> anchors =
  {
    { 0, 0 },
    { 24576, 12288 },
    { frames, frames }
  };

  TimeWarp warp(1024, 128, samplerate, anchors);

  std::vector<double> output(anchors.back().output, 0.0);

  // stream the track through the warper in odd sized chunks,
  // the final input chunk is marked with end=true
  const size_t inchunk = 997;
  const size_t outchunk = 613;

  size_t sent = 0;
  size_t received = 0;
  bool done = false;

  for (long guard = 0; !done && guard < 1000000; ++guard)
  {
    const size_t ic = (std::min)(inchunk, frames - sent);
    const size_t oc = (std::min)(outchunk, output.size() - received);
    const bool end = (sent + ic == frames);

    const auto result = warp.process(
      std::span<const double>(input).subspan(sent, ic),
      std::span<double>(output).subspan(received, oc),
      end);

    sent += result.consumed;
    received += result.produced;
    done = result.done;
  }

  if (!done || sent != frames || received != output.size())
  {
    std::cerr << "timewarp: streaming did not complete" << std::endl;
    return 3;
  }

  std::ofstream file(argv[1], std::ios::binary);

  if (!file)
  {
    std::cerr << "timewarp: cannot open " << argv[1] << std::endl;
    return 4;
  }

  file.write(
    reinterpret_cast<const char*>(output.data()),
    static_cast<std::streamsize>(output.size() * sizeof(double)));

  if (!file)
  {
    std::cerr << "timewarp: cannot write " << argv[1] << std::endl;
    return 5;
  }

  std::cout << "TIMEWARP_EXAMPLE_OK"
            << " input=" << warp.inputFrames()
            << " output=" << warp.outputFrames()
            << std::endl;

  return 0;
}
