/// @file writer.hpp
#pragma once
#include <algorithm>
#include <fstream>
#include <limits>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <stdint.h>
#include <string>
#include <type_traits>
#include <vector>
#include "chunks.hpp"
#include "metadata.hpp"
#include "utils.hpp"

namespace bw64 {

  const uint32_t MAX_NUMBER_OF_UIDS = 1024;

  /**
   * @brief BW64 Writer class
   *
   * Normally, you will create an instance of this class using
   * bw64::writeFile().
   *
   * This is a
   * [RAII](https://en.wikipedia.org/wiki/Resource_acquisition_is_initialization)
   * class, meaning that the file will be opened and initialized (required
   * headers etc.) on construction, and closed and finalized (writing chunk
   * sizes etc.) on destruction.
   */
  class Bw64Writer {
   public:
    /**
     * @brief Open a new BW64 file for writing
     *
     * Opens a new BW64 file for writing, initializes everything up to the
     * `data` chunk. Afterwards, you may write interleaved audio samples to this
     * file.
     *
     * @warning If the file already exists it will be overwritten.
     *
     * If you need any chunks to appear *before* the data chunk, include them in
     * the `additionalChunks`. They will be written directly after opening the
     * file.
     *
     * @note For convenience, you might consider using the `writeFile` helper
     * function.
     */
    Bw64Writer(const char* filename, uint16_t channels, uint32_t sampleRate,
               uint16_t bitDepth,
               std::vector<std::shared_ptr<Chunk>> additionalChunks) {
      fileStream_.open(filename, std::fstream::out | std::fstream::binary);
      if (!fileStream_.is_open()) {
        std::stringstream errorString;
        errorString << "Could not open file: " << filename;
        throw std::runtime_error(errorString.str());
      }
      writeRiffHeader();
      // 28 byte ds64 header + 12 byte entry for axml
      writeChunkPlaceholder(utils::fourCC("JUNK"), 40u);
      auto formatChunk =
          std::make_shared<FormatInfoChunk>(channels, sampleRate, bitDepth);
      writeChunk(formatChunk);

      for (auto chunk : additionalChunks) {
        writeChunk(chunk);
      }
      if (!chnaChunk()) {
        writeChunkPlaceholder(utils::fourCC("chna"),
                              MAX_NUMBER_OF_UIDS * 40 + 4);
      }
      auto dataChunk = std::make_shared<DataChunk>();
      writeChunk(dataChunk);
    }

    /// finalise and close the file
    ///
    /// Write all yet-to-be-written chunks to the file and finalize all
    /// required information, i.e. the final chunk sizes etc.
    ///
    /// It is recommended to call this before the destructor, to handle
    /// exceptions. If it does throw, this object may be in an invalid state,
    /// so do not try again without creating a new object.
    void close() {
      if (!fileStream_.is_open()) return;

      try {
        finalizeDataChunk();
        for (auto chunk : postDataChunks_) {
          writeChunk(chunk);
        }
        finalizeRiffChunk();
        fileStream_.close();
      } catch (...) {
        // ensure that if an exception is thrown the file is still closed, so
        // the destructor does not throw the same exception
        fileStream_.close();
        throw;
      }

      if (!fileStream_.good())
        throw std::runtime_error("file error detected when closing");
    }

    /// destructor; this will finalise and close the file if it has not
    /// already been done, but it is recommended to call close() first to
    /// handle exceptions
    ~Bw64Writer() { close(); }

    /// @brief Get format tag
    uint16_t formatTag() const { return formatChunk()->formatTag(); };
    /// @brief Get number of channels
    uint16_t channels() const { return formatChunk()->channelCount(); };
    /// @brief Get sample rate
    uint32_t sampleRate() const { return formatChunk()->sampleRate(); };
    /// @brief Get bit depth
    uint16_t bitDepth() const { return formatChunk()->bitsPerSample(); };
    /// @brief Get number of frames
    uint64_t framesWritten() const {
      return dataChunk()->size() / formatChunk()->blockAlignment();
    }

    template <typename ChunkType>
    std::vector<std::shared_ptr<ChunkType>> chunksWithId(
        const std::vector<Chunk>& chunks, uint32_t chunkId) const {
      std::vector<char> foundChunks;
      auto chunk =
          std::copy_if(chunks.begin(), chunks.end(), foundChunks.begin(),
                       [chunkId](const std::shared_ptr<Chunk> chunk) {
                         return chunk->id() == chunkId;
                       });
      return foundChunks;
    }

    template <typename ChunkType>
    std::shared_ptr<ChunkType> chunk(
        const std::vector<std::shared_ptr<Chunk>>& chunks,
        uint32_t chunkId) const {
      auto chunk = std::find_if(chunks.begin(), chunks.end(),
                                [chunkId](const std::shared_ptr<Chunk> chunk) {
                                  return chunk->id() == chunkId;
                                });
      if (chunk != chunks.end()) {
        return std::static_pointer_cast<ChunkType>(*chunk);
      } else {
        return nullptr;
      }
    }

    std::shared_ptr<DataSize64Chunk> ds64Chunk() const {
      return chunk<DataSize64Chunk>(chunks_, utils::fourCC("ds64"));
    }
    std::shared_ptr<FormatInfoChunk> formatChunk() const {
      return chunk<FormatInfoChunk>(chunks_, utils::fourCC("fmt "));
    }
    std::shared_ptr<DataChunk> dataChunk() const {
      return chunk<DataChunk>(chunks_, utils::fourCC("data"));
    }
    std::shared_ptr<ChnaChunk> chnaChunk() const {
      return chunk<ChnaChunk>(chunks_, utils::fourCC("chna"));
    }
    std::shared_ptr<AxmlChunk> axmlChunk() const {
      return chunk<AxmlChunk>(chunks_, utils::fourCC("axml"));
    }

    /// @brief Check if file is bigger than 4GB and therefore a BW64 file
    bool isBw64File() {
      if (riffChunkSize() > UINT32_MAX) {
        return true;
      }

      for (auto& header : chunkHeaders_)
        if (header.size > UINT32_MAX) return true;

      return false;
    }

    /// @brief Use RF64 ID for outer chunk (when >4GB) rather than BW64
    void useRf64Id(bool state) { useRf64Id_ = state; }

    void setChnaChunk(std::shared_ptr<ChnaChunk> chunk) {
      if (metadataReserved_) {
        setMetadata(chunk, metadataAxml_);
        return;
      }
      if (chunk->numUids() > 1024) {
        // TODO: make pre data chunk chna chunk a JUNK chunk and add chnaChunk
        // to postDataChunks_?
        throw std::runtime_error("number of trackUids is > 1024");
      }
      auto last_position = fileStream_.tellp();
      overwriteChunk(utils::fourCC("chna"), chunk);
      fileStream_.seekp(last_position);
    }

    void setAxmlChunk(std::shared_ptr<Chunk> chunk) {
      if (metadataReserved_) {
        std::shared_ptr<AxmlChunk> axml;
        if (chunk) {
          axml = std::dynamic_pointer_cast<AxmlChunk>(chunk);
          if (!axml) {
            throw std::invalid_argument(
                "setAxmlChunk: only AxmlChunk (or nullptr) is supported once "
                "a metadata region has been reserved");
          }
        }
        setMetadata(metadataChna_, axml);
        return;
      }
      postDataChunks_.push_back(chunk);
    }

    /**
     * @brief Reserve a fixed-size, in-place editable metadata region
     *
     * Reserves `bytes` bytes directly in front of the data chunk to hold the
     * chna and axml metadata. After reserving, the region never moves again,
     * so the metadata can later be rewritten with setMetadata() (or with
     * bw64::updateMetadataInPlace() once the file is closed) without
     * rewriting the audio payload.
     *
     * `bytes` is the physical length of the whole reserved region, including
     * chunk headers, padding and the trailing JUNK chunk; it must be even
     * and between 8 and 16MiB.
     *
     * This may only be called once, after opening the file and before the
     * first non-zero-frame write(). Any chna/axml chunks already present are
     * moved into the reserved region; their previous storage is overwritten
     * so that no stale copies remain. Invalid calls leave the file and the
     * writer state unchanged and may be retried with valid arguments.
     *
     * @warning If the reserved region would leave a gap of less than 8 bytes
     * before the data chunk header (because `bytes` is slightly smaller than
     * the previously written metadata), the call is rejected.
     */
    void reserveMetadata(uint32_t bytes) {
      if (!fileStream_.is_open()) {
        throw std::logic_error("reserveMetadata: file is already closed");
      }
      if (metadataReserved_) {
        throw std::logic_error(
            "reserveMetadata: a metadata region has already been reserved");
      }
      if (dataChunk()->size() != 0) {
        throw std::logic_error(
            "reserveMetadata: must be called before writing audio frames");
      }
      if (bytes % 2 != 0 || bytes < 8u || bytes > 16u * 1024u * 1024u) {
        std::stringstream errorString;
        errorString << "reserveMetadata: bytes must be even and between 8 "
                       "and 16MiB, got "
                    << bytes;
        throw std::invalid_argument(errorString.str());
      }

      // the pre-data metadata region starts right after the fmt chunk and
      // ends at the data chunk header
      const uint64_t metaStart = chunkHeader(utils::fourCC("fmt ")).position +
                                 8u + formatChunk()->size() +
                                 (formatChunk()->size() % 2u);
      const uint64_t dataHeaderPos =
          chunkHeader(utils::fourCC("data")).position;
      const uint64_t oldRegionSize = dataHeaderPos - metaStart;

      uint64_t gapSize = 0;
      if (bytes < oldRegionSize) {
        gapSize = oldRegionSize - bytes;
        if (gapSize < 8u) {
          std::stringstream errorString;
          errorString << "reserveMetadata: reserving " << bytes
                      << " bytes would leave a gap of " << gapSize
                      << " bytes before the data chunk, which is too small "
                         "for a JUNK chunk";
          throw std::invalid_argument(errorString.str());
        }
      }

      // collect the initial metadata: chunks given at construction time,
      // plus any axml chunk queued for post-data writing
      auto chna = chnaChunk();
      auto axml = axmlChunk();
      for (auto it = postDataChunks_.begin(); it != postDataChunks_.end();) {
        auto queuedAxml = std::dynamic_pointer_cast<AxmlChunk>(*it);
        if (queuedAxml) {
          axml = queuedAxml;
          it = postDataChunks_.erase(it);
        } else {
          ++it;
        }
      }

      // take value snapshots, so that later changes made by the caller to
      // the original objects do not leak into the file
      auto chnaSnapshot =
          chna ? std::make_shared<ChnaChunk>(*chna) : nullptr;
      auto axmlSnapshot =
          axml ? std::make_shared<AxmlChunk>(*axml) : nullptr;

      if (chnaSnapshot) {
        utils::validateChnaChunk(*chnaSnapshot, channels());
      }

      // plan (and thereby serialise) everything before touching the file,
      // so that invalid calls leave the file and the state unchanged
      auto plan = utils::planMetadataArena(chnaSnapshot, axmlSnapshot, bytes);

      const uint64_t newDataPos = metaStart + bytes + gapSize;

      fileStream_.clear();
      fileStream_.seekp(static_cast<std::streamoff>(metaStart));
      utils::writeMetadataArena(fileStream_, plan);
      if (gapSize != 0) {
        // the reserved region is smaller than the previously written
        // metadata: cover the rest with a JUNK chunk, so that no stale
        // copies of the old chunks remain
        utils::writeValue(fileStream_, utils::fourCC("JUNK"));
        utils::writeValue(fileStream_, static_cast<uint32_t>(gapSize - 8u));
        std::vector<char> zeros(static_cast<size_t>(gapSize - 8u), '\0');
        fileStream_.write(zeros.data(),
                          static_cast<std::streamsize>(zeros.size()));
      }
      fileStream_.seekp(static_cast<std::streamoff>(newDataPos));
      utils::writeValue(fileStream_, utils::fourCC("data"));
      utils::writeValue(fileStream_, uint32_t{0});
      fileStream_.seekp(static_cast<std::streamoff>(newDataPos + 8u));
      fileStream_.flush();
      if (!fileStream_.good()) {
        throw std::runtime_error(
            "reserveMetadata: failed to write the metadata region");
      }

      // drop the bookkeeping of the absorbed chunks and re-register the
      // data chunk header at its new position
      chunkHeaders_.erase(
          std::remove_if(chunkHeaders_.begin(), chunkHeaders_.end(),
                         [metaStart](const ChunkHeader& header) {
                           return header.position >= metaStart;
                         }),
          chunkHeaders_.end());
      chunkHeaders_.push_back(
          ChunkHeader(utils::fourCC("data"), 0u, newDataPos));

      metadataReserved_ = true;
      metadataArenaPosition_ = metaStart;
      metadataArenaSize_ = bytes;
      storeMetadataSnapshots(chnaSnapshot, axmlSnapshot);
    }

    /**
     * @brief Replace the chna and axml metadata inside the reserved region
     *
     * May only be used after reserveMetadata(); throws std::logic_error
     * otherwise. `nullptr` removes the respective chunk. The metadata is
     * written to the file immediately and may be changed (grown, shrunk,
     * removed, re-added) any number of times before close().
     *
     * On success, value snapshots of the given chunks are stored, so later
     * modifications of the original objects by the caller have no effect.
     * If validation, serialisation or the capacity check fails, the stored
     * metadata and the file are left unchanged and writing audio, updating
     * the metadata and close() can still be performed.
     */
    void setMetadata(std::shared_ptr<ChnaChunk> chna,
                     std::shared_ptr<AxmlChunk> axml) {
      if (!metadataReserved_) {
        throw std::logic_error(
            "setMetadata: requires a metadata region reserved with "
            "reserveMetadata()");
      }
      if (!fileStream_.is_open()) {
        throw std::logic_error("setMetadata: file is already closed");
      }
      if (chna) {
        utils::validateChnaChunk(*chna, channels());
      }
      auto chnaSnapshot =
          chna ? std::make_shared<ChnaChunk>(*chna) : nullptr;
      auto axmlSnapshot =
          axml ? std::make_shared<AxmlChunk>(*axml) : nullptr;
      // plan (and thereby serialise) before touching the file, so that
      // validation, serialisation and capacity failures leave the stored
      // metadata and the file unchanged
      auto plan = utils::planMetadataArena(chnaSnapshot, axmlSnapshot,
                                           metadataArenaSize_);

      auto lastPosition = fileStream_.tellp();
      fileStream_.clear();
      fileStream_.seekp(static_cast<std::streamoff>(metadataArenaPosition_));
      utils::writeMetadataArena(fileStream_, plan);
      fileStream_.flush();
      if (!fileStream_.good()) {
        throw std::runtime_error(
            "setMetadata: failed to write the metadata region");
      }
      fileStream_.clear();
      fileStream_.seekp(lastPosition);

      storeMetadataSnapshots(chnaSnapshot, axmlSnapshot);
    }


    /// @brief Get the chunk size for header
    uint32_t chunkSizeForHeader(uint32_t id) {
      if (chunkHeader(id).size >= UINT32_MAX) {
        return UINT32_MAX;
      } else {
        return static_cast<uint32_t>(chunkHeader(id).size);
      }
    }

    /// @brief Calculate riff chunk size
    uint64_t riffChunkSize() {
      auto last_position = fileStream_.tellp();
      fileStream_.seekp(0, std::ios::end);
      uint64_t endPos = fileStream_.tellp();
      fileStream_.seekp(last_position);
      return endPos - 8u;
    }

    /// @brief Write RIFF header
    void writeRiffHeader() {
      uint32_t RiffId = utils::fourCC("RIFF");
      uint32_t fileSize = UINT32_MAX;
      uint32_t WaveId = utils::fourCC("WAVE");
      utils::writeValue(fileStream_, RiffId);
      utils::writeValue(fileStream_, fileSize);
      utils::writeValue(fileStream_, WaveId);
    }

    /// @brief Update RIFF header
    void finalizeRiffChunk() {
      auto last_position = fileStream_.tellp();
      fileStream_.seekp(0);
      if (isBw64File()) {
        utils::writeValue(fileStream_,
                          utils::fourCC(useRf64Id_ ? "RF64" : "BW64"));
        utils::writeValue(fileStream_, (std::numeric_limits<uint32_t>::max)());
        overwriteJunkWithDs64Chunk();
      } else {
        utils::writeValue(fileStream_, utils::fourCC("RIFF"));
        uint32_t fileSize = static_cast<uint32_t>(riffChunkSize());
        utils::writeValue(fileStream_, fileSize);
      }
      fileStream_.seekp(last_position);
    }

    void overwriteJunkWithDs64Chunk() {
      auto ds64Chunk = std::make_shared<DataSize64Chunk>();
      ds64Chunk->bw64Size(riffChunkSize());
      // write data size even if it's not too big
      ds64Chunk->dataSize(dataChunk()->size());

      for (auto& header : chunkHeaders_)
        if (header.size > UINT32_MAX)
          ds64Chunk->setChunkSize(header.id, header.size);

      overwriteChunk(utils::fourCC("JUNK"), ds64Chunk);
    }

    void finalizeDataChunk() {
      if (dataChunk()->size() % 2 == 1) {
        utils::writeValue(fileStream_, '\0');
      }
      auto last_position = fileStream_.tellp();
      seekChunk(utils::fourCC("data"));
      utils::writeValue(fileStream_, utils::fourCC("data"));
      utils::writeValue(fileStream_, chunkSizeForHeader(utils::fourCC("data")));
      fileStream_.seekp(last_position);
    }

    /// @brief Write chunk template
    template <typename ChunkType>
    void writeChunk(std::shared_ptr<ChunkType> chunk) {
      if (chunk) {
        uint64_t position = fileStream_.tellp();
        chunkHeaders_.push_back(
            ChunkHeader(chunk->id(), chunk->size(), position));
        utils::writeChunk<ChunkType>(fileStream_, chunk,
                                     chunkSizeForHeader(chunk->id()));
        chunks_.push_back(chunk);
      }
    }

    void writeChunkPlaceholder(uint32_t id, uint32_t size) {
      uint64_t position = fileStream_.tellp();
      chunkHeaders_.push_back(ChunkHeader(id, size, position));
      utils::writeChunkPlaceholder(fileStream_, id, size);
    }

    /// @brief Overwrite chunk template
    template <typename ChunkType>
    void overwriteChunk(uint32_t id, std::shared_ptr<ChunkType> chunk) {
      if (chunk->size() > chunkHeader(id).size) {
        std::stringstream errorMsg;
        errorMsg << utils::fourCCToStr(chunk->id()) << " chunk is too large ("
                 << chunk->size() << " bytes) to overwrite "
                 << utils::fourCCToStr(id) << " chunk (" << chunkHeader(id).size
                 << " bytes)";
        throw std::runtime_error(errorMsg.str());
      }

      auto last_position = fileStream_.tellp();
      seekChunk(id);
      utils::writeChunk<ChunkType>(fileStream_, chunk, chunkSizeForHeader(id));
      fileStream_.seekp(last_position);
    }

    void seekChunk(uint32_t id) {
      auto header = chunkHeader(id);
      fileStream_.clear();
      fileStream_.seekp(header.position);
    }

    ChunkHeader& chunkHeader(uint32_t id) {
      auto foundHeader = std::find_if(
          chunkHeaders_.begin(), chunkHeaders_.end(),
          [id](const ChunkHeader header) { return header.id == id; });
      if (foundHeader != chunkHeaders_.end()) {
        return *foundHeader;
      }
      std::stringstream errorMsg;
      errorMsg << "no chunk with id '" << utils::fourCCToStr(id) << "' found";
      throw std::runtime_error(errorMsg.str());
    }

    /**
     * @brief Write frames to dataChunk
     *
     * @param[out] inBuffer Buffer to read samples from
     * @param[in]  frames   Number of frames to write
     *
     * @returns number of frames written
     */
    template <typename T, typename std::enable_if<
                              std::is_floating_point<T>::value, int>::type = 0>
    uint64_t write(T* inBuffer, uint64_t frames) {
      uint64_t bytesWritten = frames * formatChunk()->blockAlignment();
      rawDataBuffer_.resize(bytesWritten);
      utils::encodePcmSamples(inBuffer, &rawDataBuffer_[0],
                              frames * formatChunk()->channelCount(),
                              formatChunk()->bitsPerSample());
      fileStream_.write(&rawDataBuffer_[0], bytesWritten);
      dataChunk()->setSize(dataChunk()->size() + bytesWritten);
      chunkHeader(utils::fourCC("data")).size = dataChunk()->size();
      return frames;
    }

   private:
    /// store new metadata snapshots and make them visible through the
    /// chnaChunk()/axmlChunk() accessors
    void storeMetadataSnapshots(std::shared_ptr<ChnaChunk> chna,
                                std::shared_ptr<AxmlChunk> axml) {
      metadataChna_ = chna;
      metadataAxml_ = axml;
      chunks_.erase(
          std::remove_if(chunks_.begin(), chunks_.end(),
                         [](const std::shared_ptr<Chunk>& chunk) {
                           return chunk->id() == utils::fourCC("chna") ||
                                  chunk->id() == utils::fourCC("axml");
                         }),
          chunks_.end());
      if (chna) chunks_.push_back(chna);
      if (axml) chunks_.push_back(axml);
    }

    std::ofstream fileStream_;
    std::vector<char> rawDataBuffer_;
    std::vector<std::shared_ptr<Chunk>> chunks_;
    std::vector<ChunkHeader> chunkHeaders_;
    std::vector<std::shared_ptr<Chunk>> postDataChunks_;
    bool useRf64Id_{false};
    bool metadataReserved_{false};
    uint64_t metadataArenaPosition_{0};
    uint64_t metadataArenaSize_{0};
    std::shared_ptr<ChnaChunk> metadataChna_;
    std::shared_ptr<AxmlChunk> metadataAxml_;
  };

}  // namespace bw64
