// ==================================================================================
// FeedbackConvolver rendering example
//
// Renders a short coupled feedback-reverb tail into an interleaved stereo
// 32-bit float PCM file, then reads the file back and verifies it.
//
// Usage: feedback_render <output.f32>
// ==================================================================================

#include "FeedbackConvolver.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>


namespace
{

const size_t kChannels = 2;
const size_t kBlockSize = 64;
const size_t kIrLen = 3000;
const size_t kFrames = 6000;

std::vector<float> MakeImpulseResponse()
{
  const float scale[kChannels] = {0.020f, 0.024f};
  const float decay = 0.998f;
  std::vector<float> ir(kChannels * kIrLen, 0.0f);
  for (size_t c=0; c<kChannels; ++c)
  {
    float amplitude = scale[c];
    for (size_t k=0; k<kIrLen; ++k)
    {
      const float sign = (k % 2 == 0) ? 1.0f : -0.65f;
      ir[c*kIrLen + k] = amplitude * sign;
      amplitude *= decay;
    }
  }
  return ir;
}

std::vector<float> MakeFeedbackMatrix()
{
  // Row-major [[0, 0.08], [0.07, 0]].
  std::vector<float> feedback(4, 0.0f);
  feedback[0*2 + 1] = 0.08f;
  feedback[1*2 + 0] = 0.07f;
  return feedback;
}

} // End of anonymous namespace


int main(int argc, char** argv)
{
  if (argc != 2)
  {
    std::fprintf(stderr, "usage: %s <output.f32>\n", argv[0]);
    return 1;
  }

  const std::vector<float> ir = MakeImpulseResponse();
  const std::vector<float> feedback = MakeFeedbackMatrix();

  fftconvolver::FeedbackConvolver convolver;
  if (!convolver.init(kChannels, kBlockSize, kIrLen, ir.data(), feedback.data()))
  {
    std::fprintf(stderr, "init failed\n");
    return 2;
  }

  // A dry impulse plus a few clicks excite both coupled channels.
  std::vector<std::vector<float> > input(kChannels, std::vector<float>(kFrames, 0.0f));
  input[0][0] = 1.0f;
  input[1][3] = 0.6f;
  input[0][900] = -0.4f;
  input[1][1900] = 0.35f;

  std::vector<std::vector<float> > output(kChannels, std::vector<float>(kFrames, 0.0f));

  // Feed arbitrary host block sizes (including partial final blocks).
  const size_t pattern[] = {1, 7, 31, 100, 3, 256};
  size_t processed = 0;
  size_t patternIndex = 0;
  while (processed < kFrames)
  {
    const size_t chunk = std::min(pattern[patternIndex % (sizeof(pattern)/sizeof(pattern[0]))],
                                  kFrames - processed);
    const float* inPtrs[kChannels] = {input[0].data() + processed, input[1].data() + processed};
    float* outPtrs[kChannels] = {output[0].data() + processed, output[1].data() + processed};
    convolver.process(inPtrs, outPtrs, chunk);
    processed += chunk;
    ++patternIndex;
  }

  const fftconvolver::FeedbackStats stats = convolver.stats();
  if (stats.frames != kFrames || stats.tailBlocks != kChannels * (kFrames / kBlockSize))
  {
    std::fprintf(stderr, "unexpected stats: frames=%lu tailBlocks=%lu\n",
                 static_cast<unsigned long>(stats.frames),
                 static_cast<unsigned long>(stats.tailBlocks));
    return 3;
  }

  // Interleave and write.
  std::vector<float> interleaved(kFrames * kChannels, 0.0f);
  size_t nonZero = 0;
  for (size_t n=0; n<kFrames; ++n)
  {
    for (size_t c=0; c<kChannels; ++c)
    {
      const float value = output[c][n];
      if (!std::isfinite(value))
      {
        std::fprintf(stderr, "non-finite output at frame %lu channel %lu\n",
                     static_cast<unsigned long>(n), static_cast<unsigned long>(c));
        return 4;
      }
      if (value != 0.0f)
      {
        ++nonZero;
      }
      interleaved[n*kChannels + c] = value;
    }
  }
  if (nonZero == 0)
  {
    std::fprintf(stderr, "rendered output is silent\n");
    return 5;
  }

  std::FILE* file = std::fopen(argv[1], "wb");
  if (!file)
  {
    std::fprintf(stderr, "cannot open %s\n", argv[1]);
    return 6;
  }
  const size_t written = std::fwrite(interleaved.data(), sizeof(float), interleaved.size(), file);
  const bool writeOk = (written == interleaved.size()) && (std::fclose(file) == 0);
  if (!writeOk)
  {
    std::fprintf(stderr, "write failed\n");
    return 7;
  }

  // Read back and verify.
  file = std::fopen(argv[1], "rb");
  if (!file)
  {
    std::fprintf(stderr, "cannot reopen %s\n", argv[1]);
    return 8;
  }
  std::vector<float> readBack(interleaved.size(), 0.0f);
  const size_t read = std::fread(readBack.data(), sizeof(float), readBack.size(), file);
  const bool readOk = (read == readBack.size()) && (std::fclose(file) == 0);
  if (!readOk)
  {
    std::fprintf(stderr, "read back failed\n");
    return 9;
  }
  for (size_t i=0; i<readBack.size(); ++i)
  {
    if (!std::isfinite(readBack[i]) || readBack[i] != interleaved[i])
    {
      std::fprintf(stderr, "read back mismatch at sample %lu\n", static_cast<unsigned long>(i));
      return 10;
    }
  }

  std::printf("FEEDBACK_RENDER_OK frames=%lu channels=%lu tailBlocks=%lu nonzero=%lu\n",
              static_cast<unsigned long>(kFrames),
              static_cast<unsigned long>(kChannels),
              static_cast<unsigned long>(stats.tailBlocks),
              static_cast<unsigned long>(nonZero));
  return 0;
}
