/// @file metadata.hpp
///
/// Support for a fixed-size, in-place editable metadata region ("arena")
/// directly in front of the data chunk. The arena holds an optional chna
/// chunk followed by an optional axml chunk, with the remaining space filled
/// by a single zero-padded JUNK chunk. The same serialisation code is used
/// by Bw64Writer (reserveMetadata/setMetadata) and by
/// bw64::updateMetadataInPlace().
#pragma once
#include <limits>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <stdint.h>
#include <string>
#include <vector>
#include "chunks.hpp"
#include "utils.hpp"

namespace bw64 {
  namespace utils {

    /// @brief Validate a ChnaChunk against the channel count of a file
    ///
    /// Every trackIndex must be between 1 and `channels`, and every
    /// audioTrackUID may only appear once. Multiple different UIDs may share
    /// the same trackIndex (channel).
    inline void validateChnaChunk(const ChnaChunk& chna, uint16_t channels) {
      std::set<std::string> uids;
      for (const auto& audioId : chna.audioIds()) {
        if (audioId.trackIndex() < 1 || audioId.trackIndex() > channels) {
          std::stringstream errorString;
          errorString << "chna trackIndex " << audioId.trackIndex()
                      << " is out of range 1.." << channels;
          throw std::runtime_error(errorString.str());
        }
        if (!uids.insert(audioId.uid()).second) {
          std::stringstream errorString;
          errorString << "chna audioTrackUID '" << audioId.uid()
                      << "' is used more than once";
          throw std::runtime_error(errorString.str());
        }
      }
    }

    /// @brief Serialisation plan for a metadata arena
    ///
    /// `prefix` holds the serialised chna and/or axml chunks (chunk headers
    /// included, chna first, axml second, RIFF padding bytes zeroed).
    /// `junkSize` is the total size of the trailing JUNK chunk filling the
    /// rest of the arena, or 0 if the chunks fill the arena exactly.
    struct MetadataArenaPlan {
      std::vector<char> prefix;
      uint64_t junkSize = 0;
    };

    /// @brief Plan the layout of a metadata arena of `arenaSize` bytes
    ///
    /// Both chunks missing results in a single JUNK chunk covering the whole
    /// arena. Throws std::runtime_error if the chunks do not fit, or if the
    /// remaining space can not hold a complete JUNK chunk (i.e. a short tail
    /// of 2, 4 or 6 bytes would be left behind).
    inline MetadataArenaPlan planMetadataArena(
        std::shared_ptr<ChnaChunk> chna, std::shared_ptr<AxmlChunk> axml,
        uint64_t arenaSize) {
      MetadataArenaPlan plan;
      std::ostringstream chunkData(std::ios::binary);
      if (chna) {
        utils::writeChunk(chunkData, chna,
                          utils::safeCast<uint32_t>(chna->size()));
      }
      if (axml) {
        utils::writeChunk(chunkData, axml,
                          utils::safeCast<uint32_t>(axml->size()));
      }
      std::string serialised = chunkData.str();
      plan.prefix.assign(serialised.begin(), serialised.end());
      if (plan.prefix.size() > arenaSize) {
        std::stringstream errorString;
        errorString << "chna/axml chunks need " << plan.prefix.size()
                    << " bytes, but the metadata region only holds "
                    << arenaSize << " bytes";
        throw std::runtime_error(errorString.str());
      }
      uint64_t remaining = arenaSize - plan.prefix.size();
      if (remaining != 0) {
        if (remaining < 8) {
          std::stringstream errorString;
          errorString << "chna/axml chunks leave a tail of " << remaining
                      << " bytes in the metadata region, which is too small "
                         "for a JUNK chunk";
          throw std::runtime_error(errorString.str());
        }
        if (remaining - 8 > (std::numeric_limits<uint32_t>::max)()) {
          std::stringstream errorString;
          errorString << "metadata region of " << arenaSize
                      << " bytes is too large for a single JUNK chunk";
          throw std::runtime_error(errorString.str());
        }
      }
      plan.junkSize = remaining;
      return plan;
    }

    /// @brief Write a planned metadata arena to a stream
    ///
    /// Exactly `plan.prefix.size() + plan.junkSize` bytes are written at the
    /// current stream position. The JUNK payload is all zero bytes.
    inline void writeMetadataArena(std::ostream& stream,
                                   const MetadataArenaPlan& plan) {
      if (!plan.prefix.empty()) {
        stream.write(plan.prefix.data(),
                     static_cast<std::streamsize>(plan.prefix.size()));
      }
      if (plan.junkSize != 0) {
        utils::writeValue(stream, utils::fourCC("JUNK"));
        utils::writeValue(stream,
                          utils::safeCast<uint32_t>(plan.junkSize - 8));
        std::vector<char> zeros(65536, '\0');
        uint64_t left = plan.junkSize - 8;
        while (left > 0) {
          size_t block =
              left < zeros.size() ? static_cast<size_t>(left) : zeros.size();
          stream.write(zeros.data(), static_cast<std::streamsize>(block));
          left -= block;
        }
      }
    }

    /// @brief Location of the metadata arena in an existing file
    struct MetadataRegionInfo {
      uint64_t position = 0;  ///< absolute offset of the arena in the file
      uint64_t size = 0;      ///< physical size of the arena in bytes
      uint16_t channels = 0;  ///< channel count taken from the fmt chunk
    };

    /// @brief Scan a RIFF/BW64/RF64 file for the metadata arena before data
    ///
    /// The arena is the maximal run of chna/axml/JUNK chunks immediately in
    /// front of the data chunk. Only chunk headers and the fmt/ds64 payloads
    /// are read; PCM data and unknown chunk payloads are only seeked past.
    ///
    /// Accepts integer PCM WAVE files with exactly one fmt and one data
    /// chunk. For BW64/RF64 the ds64 chunk must directly follow the WAVE id
    /// and must have an empty table; only the data chunk may use the
    /// 0xffffffff extended size. All chunk boundaries are validated against
    /// the physical file length.
    ///
    /// Throws std::runtime_error naming the offending chunk or offset if the
    /// file is truncated, uses an unsupported layout, or carries chna/axml
    /// chunks outside of the arena (or more than one of a kind).
    inline MetadataRegionInfo scanMetadataRegion(std::istream& stream,
                                                 const std::string& name) {
      const uint32_t RiffId = utils::fourCC("RIFF");
      const uint32_t Bw64Id = utils::fourCC("BW64");
      const uint32_t Rf64Id = utils::fourCC("RF64");
      const uint32_t WaveId = utils::fourCC("WAVE");
      const uint32_t Ds64Id = utils::fourCC("ds64");
      const uint32_t FmtId = utils::fourCC("fmt ");
      const uint32_t DataId = utils::fourCC("data");
      const uint32_t ChnaId = utils::fourCC("chna");
      const uint32_t AxmlId = utils::fourCC("axml");
      const uint32_t JunkId = utils::fourCC("JUNK");

      stream.clear();
      stream.seekg(0, std::ios::end);
      if (!stream.good())
        throw std::runtime_error(name + ": could not determine file length");
      const uint64_t fileLength = static_cast<uint64_t>(stream.tellg());
      stream.seekg(0, std::ios::beg);

      uint32_t riffId, riffSize, waveId;
      utils::readValue(stream, riffId);
      utils::readValue(stream, riffSize);
      utils::readValue(stream, waveId);
      if (riffId != RiffId && riffId != Bw64Id && riffId != Rf64Id) {
        throw std::runtime_error(name + ": not a RIFF, BW64 or RF64 file");
      }
      if (waveId != WaveId) {
        throw std::runtime_error(name + ": not a WAVE file");
      }
      const bool is64Bit = (riffId == Bw64Id || riffId == Rf64Id);

      uint64_t position = 12;
      uint64_t dataSize64 = 0;
      if (is64Bit) {
        if (position + 8 > fileLength)
          throw std::runtime_error(name + ": truncated ds64 chunk at offset " +
                                   std::to_string(position));
        uint32_t id, size;
        utils::readValue(stream, id);
        utils::readValue(stream, size);
        if (id != Ds64Id) {
          std::stringstream errorString;
          errorString << name << ": chunk '" << utils::fourCCToStr(id)
                      << "' at offset " << position
                      << " found where the ds64 chunk must immediately "
                         "follow the WAVE id";
          throw std::runtime_error(errorString.str());
        }
        if (size < 28 || position + 8 + size + (size % 2) > fileLength) {
          std::stringstream errorString;
          errorString << name << ": truncated ds64 chunk at offset "
                      << position;
          throw std::runtime_error(errorString.str());
        }
        uint64_t bw64Size, dataSize, dummySize;
        uint32_t tableLength;
        utils::readValue(stream, bw64Size);
        utils::readValue(stream, dataSize);
        utils::readValue(stream, dummySize);
        utils::readValue(stream, tableLength);
        if (tableLength != 0) {
          throw std::runtime_error(
              name + ": ds64 chunk with a non-empty table is not supported");
        }
        dataSize64 = dataSize;
        position += 8 + size + (size % 2);
      }

      struct Header {
        uint32_t id;
        uint64_t size;
        uint64_t position;
      };
      std::vector<Header> headers;
      while (position + 8 <= fileLength) {
        stream.clear();
        stream.seekg(static_cast<std::streamoff>(position));
        if (!stream.good()) {
          std::stringstream errorString;
          errorString << name << ": could not seek to chunk header at offset "
                      << position;
          throw std::runtime_error(errorString.str());
        }
        uint32_t id, size32;
        utils::readValue(stream, id);
        utils::readValue(stream, size32);
        uint64_t size = size32;
        if (size32 == 0xffffffffu) {
          if (id == DataId && is64Bit) {
            size = dataSize64;
          } else {
            std::stringstream errorString;
            errorString << name << ": chunk '" << utils::fourCCToStr(id)
                        << "' at offset " << position
                        << " uses an extended (64-bit) size, which is not "
                           "supported";
            throw std::runtime_error(errorString.str());
          }
        }
        const uint64_t available = fileLength - position - 8;
        if (size > available || (size % 2 == 1 && size + 1 > available)) {
          std::stringstream errorString;
          errorString << name << ": chunk '" << utils::fourCCToStr(id)
                      << "' at offset " << position
                      << " extends beyond the end of the file";
          throw std::runtime_error(errorString.str());
        }
        headers.push_back(Header{id, size, position});
        position += 8 + size + (size % 2);
      }
      if (position != fileLength) {
        std::stringstream errorString;
        errorString << name << ": " << fileLength - position
                    << " dangling byte(s) at offset " << position
                    << " after the last chunk";
        throw std::runtime_error(errorString.str());
      }

      size_t fmtIndex = 0, dataIndex = 0;
      size_t fmtCount = 0, dataCount = 0;
      for (size_t i = 0; i < headers.size(); ++i) {
        if (headers[i].id == FmtId) {
          ++fmtCount;
          fmtIndex = i;
        }
        if (headers[i].id == DataId) {
          ++dataCount;
          dataIndex = i;
        }
      }
      if (fmtCount != 1) {
        std::stringstream errorString;
        errorString << name << ": expected exactly one fmt chunk, found "
                    << fmtCount;
        throw std::runtime_error(errorString.str());
      }
      if (dataCount != 1) {
        std::stringstream errorString;
        errorString << name << ": expected exactly one data chunk, found "
                    << dataCount;
        throw std::runtime_error(errorString.str());
      }

      // read the fmt payload to determine the format and channel count
      const Header& fmtHeader = headers[fmtIndex];
      if (fmtHeader.size < 16) {
        std::stringstream errorString;
        errorString << name << ": fmt chunk at offset " << fmtHeader.position
                    << " is too small";
        throw std::runtime_error(errorString.str());
      }
      stream.clear();
      stream.seekg(static_cast<std::streamoff>(fmtHeader.position + 8));
      uint16_t formatTag, channels;
      uint32_t sampleRate, bytesPerSecond;
      uint16_t blockAlignment, bitsPerSample;
      utils::readValue(stream, formatTag);
      utils::readValue(stream, channels);
      utils::readValue(stream, sampleRate);
      utils::readValue(stream, bytesPerSecond);
      utils::readValue(stream, blockAlignment);
      utils::readValue(stream, bitsPerSample);
      if (formatTag != 1) {
        std::stringstream errorString;
        errorString << name << ": fmt chunk at offset " << fmtHeader.position
                    << " is not integer PCM (formatTag " << formatTag << ")";
        throw std::runtime_error(errorString.str());
      }

      // the arena is the maximal run of chna/axml/JUNK chunks immediately in
      // front of the data chunk; fmt, unknown chunks and data are boundaries
      const Header& dataHeader = headers[dataIndex];
      size_t arenaBegin = dataIndex;
      while (arenaBegin > 0) {
        uint32_t id = headers[arenaBegin - 1].id;
        if (id == ChnaId || id == AxmlId || id == JunkId) {
          --arenaBegin;
        } else {
          break;
        }
      }

      size_t chnaCount = 0, axmlCount = 0;
      for (size_t i = 0; i < headers.size(); ++i) {
        const bool inArena = i >= arenaBegin && i < dataIndex;
        if (headers[i].id == ChnaId) {
          ++chnaCount;
          if (!inArena) {
            std::stringstream errorString;
            errorString << name << ": chna chunk at offset "
                        << headers[i].position
                        << " lies outside the metadata region before data";
            throw std::runtime_error(errorString.str());
          }
        }
        if (headers[i].id == AxmlId) {
          ++axmlCount;
          if (!inArena) {
            std::stringstream errorString;
            errorString << name << ": axml chunk at offset "
                        << headers[i].position
                        << " lies outside the metadata region before data";
            throw std::runtime_error(errorString.str());
          }
        }
      }
      if (chnaCount > 1) {
        throw std::runtime_error(name + ": more than one chna chunk found");
      }
      if (axmlCount > 1) {
        throw std::runtime_error(name + ": more than one axml chunk found");
      }

      MetadataRegionInfo info;
      info.channels = channels;
      if (arenaBegin < dataIndex) {
        info.position = headers[arenaBegin].position;
        info.size = dataHeader.position - info.position;
      } else {
        info.position = dataHeader.position;
        info.size = 0;
      }
      return info;
    }

  }  // namespace utils
}  // namespace bw64
