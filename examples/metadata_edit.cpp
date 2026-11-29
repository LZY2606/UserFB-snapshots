/// @file metadata_edit.cpp
///
/// Renders a small BW64 file, reserves an in-place editable metadata region
/// and then updates the ADM metadata (chna/axml) twice after the file has
/// been closed -- without rewriting the audio. After every update the file
/// is re-opened with bw64::readFile() and the channel allocation and the
/// audio are verified.
#include <bw64/bw64.hpp>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using namespace bw64;

namespace {
  const uint16_t CHANNELS = 2;
  const uint32_t SAMPLE_RATE = 48000;
  const uint16_t BIT_DEPTH = 24;
  const uint64_t FRAMES = 480;  // 10ms
  // a constant but distinct level per channel, so the channels can be told
  // apart in the rendered PCM
  const float CHANNEL_LEVELS[CHANNELS] = {0.25f, -0.5f};

  std::shared_ptr<ChnaChunk> makeChna(uint32_t serialBase) {
    auto chna = std::make_shared<ChnaChunk>();
    for (uint16_t i = 0; i < CHANNELS; ++i) {
      char uid[13];
      std::snprintf(uid, sizeof(uid), "ATU_%08u",
                    static_cast<unsigned>(serialBase + i));
      char trackRef[15];
      std::snprintf(trackRef, sizeof(trackRef), "AT_0001%04u_01",
                    static_cast<unsigned>(serialBase + i));
      chna->addAudioId(
          AudioId(i + 1, uid, trackRef, "AP_00010001"));
    }
    return chna;
  }

  bool checkFile(const std::string& path, const ChnaChunk& expectedChna,
                 const std::string* expectedAxml) {
    auto reader = readFile(path);
    if (reader->channels() != CHANNELS ||
        reader->numberOfFrames() != FRAMES) {
      std::cerr << "unexpected format in " << path << std::endl;
      return false;
    }
    auto chna = reader->chnaChunk();
    if (!chna || chna->audioIds() != expectedChna.audioIds()) {
      std::cerr << "unexpected chna chunk in " << path << std::endl;
      return false;
    }
    auto axml = reader->axmlChunk();
    if (expectedAxml) {
      if (!axml || axml->data() != *expectedAxml) {
        std::cerr << "unexpected axml chunk in " << path << std::endl;
        return false;
      }
    } else if (axml) {
      std::cerr << "unexpected axml chunk in " << path << std::endl;
      return false;
    }
    std::vector<float> frames(FRAMES * CHANNELS, 0.f);
    if (reader->read(frames.data(), FRAMES) != FRAMES) {
      std::cerr << "could not read audio from " << path << std::endl;
      return false;
    }
    for (uint64_t frame = 0; frame < FRAMES; ++frame) {
      for (uint16_t channel = 0; channel < CHANNELS; ++channel) {
        if (std::fabs(frames[frame * CHANNELS + channel] -
                      CHANNEL_LEVELS[channel]) > 1e-6f) {
          std::cerr << "audio mismatch in " << path << std::endl;
          return false;
        }
      }
    }
    reader->close();
    return true;
  }
}  // namespace

int main(int argc, char const* argv[]) {
  if (argc != 2) {
    std::cout << "usage: " << argv[0] << " [BW64_OUTPUT_FILE]" << std::endl;
    return 1;
  }

  try {
    const std::string path = argv[1];

    // render the audio, reserving space for later in-place metadata edits
    auto chna = makeChna(1);
    const std::string axml = "<adm>initial render</adm>";
    {
      auto writer = writeFile(path, CHANNELS, SAMPLE_RATE, BIT_DEPTH, chna,
                              std::make_shared<AxmlChunk>(axml));
      writer->reserveMetadata(4096);
      std::vector<float> buffer(FRAMES * CHANNELS);
      for (uint64_t frame = 0; frame < FRAMES; ++frame)
        for (uint16_t channel = 0; channel < CHANNELS; ++channel)
          buffer[frame * CHANNELS + channel] = CHANNEL_LEVELS[channel];
      writer->write(buffer.data(), FRAMES);
      writer->close();
    }
    if (!checkFile(path, *chna, &axml)) return 1;
    std::cout << "rendered " << path << " with reserved metadata region"
              << std::endl;

    // first update: replace both the channel allocation and the ADM xml
    auto chnaUpdate = makeChna(101);
    const std::string axmlUpdate = "<adm>reassigned after render</adm>";
    updateMetadataInPlace(path, chnaUpdate,
                          std::make_shared<AxmlChunk>(axmlUpdate));
    if (!checkFile(path, *chnaUpdate, &axmlUpdate)) return 1;
    std::cout << "updated chna and axml in place" << std::endl;

    // second update: new channel allocation, ADM xml removed
    auto chnaFinal = makeChna(201);
    updateMetadataInPlace(path, chnaFinal, nullptr);
    if (!checkFile(path, *chnaFinal, nullptr)) return 1;
    std::cout << "updated chna and removed axml in place" << std::endl;

    std::cout << "metadata edit example: ok" << std::endl;
  } catch (const std::exception& error) {
    std::cerr << "error: " << error.what() << std::endl;
    return 1;
  }
  return 0;
}
