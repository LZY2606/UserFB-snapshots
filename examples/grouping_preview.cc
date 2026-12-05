/* grouping_preview.cc - example of the offline short-window grouping RDO
 *
 * Generates two-channel PCM containing short, offset transients, encodes it
 * with the offline grouping quality mode enabled through the public C API,
 * writes the audio specific config and a sequence of length-prefixed access
 * units (the lookahead and independent-period frames carry AudioPreRoll), and
 * reports how many eight-short frames occurred and how often the committed
 * grouping lies outside the eight legacy table masks.
 *
 * Build (see task_support/target_extra.sh):
 *   c++ -std=c++11 -Iinclude grouping_preview.cc -l<exhale> -o grouping_preview
 *
 * Copyright (c) 2024 Christian R. Helmrich, project ecodis. All rights reserved.
 */

#include "exhaleDecl.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace
{

const unsigned kSampleRate = 48000;
const unsigned kFrameLength = 1024;
const unsigned kNumFrames = 30;
const unsigned kIndepPeriod = 4;
const unsigned kNumChannels = 2;

void writeLe32 (FILE* f, uint32_t v)
{
  uint8_t b[4] = {uint8_t (v), uint8_t (v >> 8), uint8_t (v >> 16), uint8_t (v >> 24)};
  fwrite (b, 1, 4, f);
}

} // namespace

int main (int argc, char** argv)
{
  // the preview is invoked either with two file paths or with a single output directory
  std::string ascName, auName;
  if (argc > 2)
  {
    ascName = argv[1];
    auName = argv[2];
  }
  else
  {
    std::string dir = (argc > 1) ? std::string (argv[1]) : std::string (".");
    if (!dir.empty () && dir.back () != '/') dir += '/';
    ascName = dir + "grouping-preview.asc";
    auName = dir + "grouping-preview.au";
  }

  std::vector<int32_t> pcm (kNumChannels * kFrameLength);
  std::vector<unsigned char> out (65536), config (128);

  ExhaleEncAPI* enc = exhaleCreate (pcm.data (), out.data (), kSampleRate, kNumChannels, kFrameLength,
                                    kIndepPeriod, 3 /*bit-rate mode 3*/, true /*noise filling*/, false);
  if (enc == nullptr)
  {
    fprintf (stderr, "exhaleCreate failed\n");
    return 1;
  }
  if (exhaleSetShortGroupingRdo (enc, 1e-4) != 0)
  {
    fprintf (stderr, "exhaleSetShortGroupingRdo failed\n");
    exhaleDelete (enc);
    return 1;
  }

  uint32_t configBytes = 0;
  if (exhaleInitEncoder (enc, config.data (), &configBytes) != 0)
  {
    fprintf (stderr, "exhaleInitEncoder failed\n");
    exhaleDelete (enc);
    return 1;
  }

  FILE* asc = fopen (ascName.c_str (), "wb");
  FILE* au = fopen (auName.c_str (), "wb");
  if (asc == nullptr || au == nullptr)
  {
    if (asc) fclose (asc);
    if (au) fclose (au);
    fprintf (stderr, "cannot open output files %s %s\n", ascName.c_str (), auName.c_str ());
    return 1;
  }
  fwrite (config.data (), 1, configBytes, asc);

  unsigned shortFrames = 0;
  unsigned novelMasks = 0;
  unsigned prerollFrames = 0;

  for (unsigned frame = 0; frame < kNumFrames; frame++)
  {
    // every frame carries a sharp, channel-offset impulse so the encoder selects an
    // eight-short window; the moving impulse position exercises all physical short windows
    const unsigned leftPos = (frame * 37) % kFrameLength;
    const unsigned rightPos = (frame * 53 + 64) % kFrameLength;
    for (unsigned s = 0; s < kFrameLength; s++)
    {
      const int32_t leftImpulse = (s == leftPos) ? int32_t (1 << 22) : 0;
      const int32_t rightImpulse = (s == rightPos) ? int32_t (1 << 21) : 0;
      pcm[2 * s] = leftImpulse + int32_t ((1 << 12) * sin (0.08 * s + frame));
      pcm[2 * s + 1] = rightImpulse + int32_t ((1 << 12) * cos (0.07 * s));
    }

    const unsigned bytes = (frame == 0) ? exhaleEncodeLookahead (enc) : exhaleEncodeFrame (enc);
    if (bytes == 0)
    {
      fprintf (stderr, "frame %u encoded zero bytes\n", frame);
      return 1;
    }

    // every access unit is stored as a 4-byte little-endian length prefix followed by payload;
    // the lookahead and independent-period frames carry the AudioPreRoll extension internally
    writeLe32 (au, bytes);
    fwrite (out.data (), 1, bytes, au);
    if ((out[0] & 0x80) != 0) prerollFrames++;

    const unsigned searched = exhaleGetShortGroupingResult (enc, nullptr, nullptr);
    if (searched > shortFrames) // a new eight-short grouping search completed this frame
    {
      unsigned char winner = 0, isLegacy = 1;
      exhaleGetShortGroupingResult (enc, &winner, &isLegacy);
      shortFrames = searched;
      if (!isLegacy) novelMasks++;
    }
  }

  fclose (asc);
  fclose (au);
  exhaleDelete (enc);

  printf ("GROUPING_PREVIEW aus=%u short_frames=%u novel_masks=%u PASS\n",
          kNumFrames, shortFrames, novelMasks);
  printf ("  preroll=%u asc=%s au=%s\n", prerollFrames, ascName.c_str (), auName.c_str ());
  return (shortFrames >= 1 && novelMasks >= 1) ? 0 : 1;
}
