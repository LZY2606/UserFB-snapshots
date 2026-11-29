/**
 * @file bw64.hpp
 *
 * libbw64 main header file. This should be the only file you need to include
 * into your user code.
 */
#pragma once
#include "reader.hpp"
#include "writer.hpp"

namespace bw64 {

  /**
   * @brief Open a BW64 file for reading
   *
   * @param filename path of the file to read
   *
   * Convenience function to open a BW64 file for reading.
   *
   * @returns `unique_ptr` to a Bw64Reader instance that is ready to read
   * samples.
   */
  inline std::unique_ptr<Bw64Reader> readFile(const std::string& filename) {
    return std::unique_ptr<Bw64Reader>(new Bw64Reader(filename.c_str()));
  }

  /**
   * @brief Open a BW64 file for writing
   *
   * Convenience function to open a new BW64 file for writing, adding `axml` and
   * `chna` chunks.
   *
   * If passed to this function, the `axml` and `chna` chunks will be added to
   * the BW64 file *before* the actual data chunk, which is the recommended
   * practice if all components are already known before writing a file.
   *
   * @param filename path of the file to write
   * @param channels the channel count of the new file
   * @param sampleRate the samplerate of the new file
   * @param bitDepth target bitdepth of the new file
   * @param chnaChunk Channel allocation chunk to include, if any
   * @param axmlChunk AXML chunk to include, if any
   *
   * @returns `unique_ptr` to a Bw64Writer instance that is ready to write
   * samples.
   *
   */
  inline std::unique_ptr<Bw64Writer> writeFile(
      const std::string& filename, uint16_t channels = 1u,
      uint32_t sampleRate = 48000u, uint16_t bitDepth = 24u,
      std::shared_ptr<ChnaChunk> chnaChunk = nullptr,
      std::shared_ptr<AxmlChunk> axmlChunk = nullptr) {
    std::vector<std::shared_ptr<Chunk>> additionalChunks;
    if (chnaChunk) {
      additionalChunks.push_back(chnaChunk);
    }
    if (axmlChunk) {
      additionalChunks.push_back(axmlChunk);
    }
    return std::unique_ptr<Bw64Writer>(new Bw64Writer(
        filename.c_str(), channels, sampleRate, bitDepth, additionalChunks));
  }

  /**
   * @brief Rewrite the chna/axml metadata of a closed file in place
   *
   * Rewrites the metadata region directly in front of the data chunk of an
   * existing (closed) file, without touching anything else: the file length,
   * the data chunk header and payload, the fmt chunk, unknown chunks and all
   * container length information stay byte-identical.
   *
   * The metadata region is the maximal run of chna/axml/JUNK chunks
   * immediately before the data chunk, as written by
   * Bw64Writer::reserveMetadata() (a plain Bw64Writer file also carries a
   * zeroed chna placeholder there, which forms a usable region). Inside the
   * region the chna chunk comes first, the axml chunk second and any
   * remaining space is filled with a zero-padded JUNK chunk. Passing
   * `nullptr` removes the respective chunk; passing both removes all
   * metadata and turns the whole region into a single JUNK chunk.
   *
   * The file must be an integer PCM RIFF, BW64 or RF64 file with exactly one
   * fmt and one data chunk. chna/axml chunks outside of the region, or more
   * than one chunk of a kind, are rejected. All boundaries, the physical
   * file length, padding and the region capacity are validated before
   * anything is written; on failure an exception is thrown and the file is
   * left byte-identical.
   *
   * @param filename path of the file to update
   * @param chnaChunk new channel allocation chunk, or nullptr to remove it
   * @param axmlChunk new AXML chunk (stored as an exact byte string), or
   * nullptr to remove it
   */
  inline void updateMetadataInPlace(const std::string& filename,
                                    std::shared_ptr<ChnaChunk> chnaChunk,
                                    std::shared_ptr<AxmlChunk> axmlChunk) {
    std::fstream stream(filename.c_str(),
                        std::ios::in | std::ios::out | std::ios::binary);
    if (!stream.is_open()) {
      throw std::runtime_error("could not open file: " + filename);
    }
    auto region = utils::scanMetadataRegion(stream, filename);
    if (chnaChunk) {
      utils::validateChnaChunk(*chnaChunk, region.channels);
    }
    // plan (and thereby serialise) before touching the file, so that
    // validation, serialisation and capacity failures leave the file
    // byte-identical
    auto plan = utils::planMetadataArena(chnaChunk, axmlChunk, region.size);

    stream.clear();
    stream.seekp(static_cast<std::streamoff>(region.position));
    if (!stream.good()) {
      std::stringstream errorString;
      errorString << filename << ": could not seek to the metadata region "
                  << "at offset " << region.position;
      throw std::runtime_error(errorString.str());
    }
    utils::writeMetadataArena(stream, plan);
    stream.flush();
    if (!stream.good()) {
      std::stringstream errorString;
      errorString << filename << ": failed to write the metadata region at "
                  << "offset " << region.position;
      throw std::runtime_error(errorString.str());
    }
  }

}  // namespace bw64
