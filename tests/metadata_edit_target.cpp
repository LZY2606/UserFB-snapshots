/// @file metadata_edit_target.cpp
///
/// Regression tests for Bw64Writer::reserveMetadata()/setMetadata() and
/// bw64::updateMetadataInPlace(). Byte-level layout checks are done with
/// independent little-endian readers/builders, not with the library itself.
#include "task_support/check.h"

#include <bw64/bw64.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

  // ------------------------------------------------------------------
  // generic helpers
  // ------------------------------------------------------------------

  template <typename Exception, typename Fn>
  bool throwsAs(Fn fn) {
    try {
      fn();
    } catch (const Exception&) {
      return true;
    } catch (...) {
      return false;
    }
    return false;
  }

  std::shared_ptr<bw64::ChnaChunk> makeChna(const std::vector<uint16_t>& tracks,
                                            uint32_t serialBase) {
    auto chna = std::make_shared<bw64::ChnaChunk>();
    for (size_t i = 0; i < tracks.size(); ++i) {
      char uid[13];
      std::snprintf(uid, sizeof(uid), "ATU_%08u",
                    static_cast<unsigned>(serialBase + i));
      chna->addAudioId(
          bw64::AudioId(tracks[i], uid, "AT_00010001_01", "AP_00010001"));
    }
    return chna;
  }

  std::string uidString(uint32_t serial) {
    char uid[13];
    std::snprintf(uid, sizeof(uid), "ATU_%08u", static_cast<unsigned>(serial));
    return std::string(uid);
  }

  // ------------------------------------------------------------------
  // independent byte-level file access (no libbw64 parsing involved)
  // ------------------------------------------------------------------

  std::vector<char> readAllBytes(const std::string& path) {
    std::ifstream in(path.c_str(), std::ios::binary);
    if (!in) throw std::runtime_error("cannot open " + path);
    in.seekg(0, std::ios::end);
    std::streamoff size = in.tellg();
    in.seekg(0, std::ios::beg);
    std::vector<char> bytes(static_cast<size_t>(size));
    if (size > 0) in.read(bytes.data(), size);
    if (!in) throw std::runtime_error("cannot read " + path);
    return bytes;
  }

  std::vector<char> readRange(const std::string& path, uint64_t offset,
                              size_t count) {
    std::ifstream in(path.c_str(), std::ios::binary);
    if (!in) throw std::runtime_error("cannot open " + path);
    in.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    std::vector<char> bytes(count);
    in.read(bytes.data(), static_cast<std::streamsize>(count));
    if (!in) throw std::runtime_error("cannot read " + path);
    return bytes;
  }

  uint64_t physicalFileLength(const std::string& path) {
    std::ifstream in(path.c_str(), std::ios::binary | std::ios::ate);
    if (!in) throw std::runtime_error("cannot open " + path);
    return static_cast<uint64_t>(in.tellg());
  }

  void writeBytes(const std::string& path, const std::vector<char>& bytes) {
    std::ofstream out(path.c_str(), std::ios::binary | std::ios::trunc);
    if (!out) throw std::runtime_error("cannot write " + path);
    if (!bytes.empty())
      out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.flush();
    if (!out) throw std::runtime_error("cannot write " + path);
  }

  uint16_t le16(const std::vector<char>& bytes, size_t offset) {
    return static_cast<uint16_t>(
        static_cast<uint8_t>(bytes[offset]) |
        (static_cast<uint16_t>(static_cast<uint8_t>(bytes[offset + 1])) << 8));
  }

  uint32_t le32(const std::vector<char>& bytes, size_t offset) {
    return static_cast<uint32_t>(le16(bytes, offset)) |
           (static_cast<uint32_t>(le16(bytes, offset + 2)) << 16);
  }

  bool tagIs(const std::vector<char>& bytes, size_t offset, const char* tag) {
    return offset + 4 <= bytes.size() &&
           std::memcmp(bytes.data() + offset, tag, 4) == 0;
  }

  bool allZero(const std::vector<char>& bytes, size_t from, size_t to) {
    for (size_t i = from; i < to; ++i)
      if (bytes[i] != 0) return false;
    return to <= bytes.size();
  }

  struct ByteChunk {
    size_t headerPos;
    uint32_t size;
  };

  std::vector<ByteChunk> scanChunkHeaders(const std::vector<char>& bytes) {
    std::vector<ByteChunk> chunks;
    size_t pos = 12;
    while (pos + 8 <= bytes.size()) {
      uint32_t size = le32(bytes, pos + 4);
      chunks.push_back({pos, size});
      pos += 8 + size + (size % 2);
    }
    return chunks;
  }

  // expected 24-bit PCM encoding, computed independently
  std::vector<char> pcm24(std::initializer_list<float> samples) {
    std::vector<char> out;
    for (float sample : samples) {
      int32_t value =
          static_cast<int32_t>(std::llrint(static_cast<double>(sample) *
                                           8388608.0));
      out.push_back(static_cast<char>(value & 0xff));
      out.push_back(static_cast<char>((value >> 8) & 0xff));
      out.push_back(static_cast<char>((value >> 16) & 0xff));
    }
    return out;
  }

  // ------------------------------------------------------------------
  // independent byte-level file construction
  // ------------------------------------------------------------------

  struct ByteBuilder {
    std::vector<char> b;
    void tag(const char* t) { b.insert(b.end(), t, t + 4); }
    void u8(uint8_t v) { b.push_back(static_cast<char>(v)); }
    void u16(uint16_t v) {
      u8(static_cast<uint8_t>(v & 0xff));
      u8(static_cast<uint8_t>((v >> 8) & 0xff));
    }
    void u32(uint32_t v) {
      u16(static_cast<uint16_t>(v & 0xffff));
      u16(static_cast<uint16_t>((v >> 16) & 0xffff));
    }
    void u64(uint64_t v) {
      u32(static_cast<uint32_t>(v & 0xffffffffu));
      u32(static_cast<uint32_t>((v >> 32) & 0xffffffffu));
    }
    void raw(const std::string& s) { b.insert(b.end(), s.begin(), s.end()); }
    void zeros(size_t n) { b.insert(b.end(), n, '\0'); }
    void pad() {
      if (b.size() % 2) u8(0);
    }
    void patchU32(size_t offset, uint32_t v) {
      for (int i = 0; i < 4; ++i)
        b[offset + i] = static_cast<char>((v >> (8 * i)) & 0xff);
    }
  };

  std::string fmtPayload(uint16_t formatTag, uint16_t channels) {
    ByteBuilder b;
    b.u16(formatTag);
    b.u16(channels);
    b.u32(48000);
    b.u32(48000u * channels * 2u);
    b.u16(static_cast<uint16_t>(channels * 2u));
    b.u16(16);
    return std::string(b.b.begin(), b.b.end());
  }

  std::string chnaPayload(const std::vector<std::string>& uids) {
    ByteBuilder b;
    b.u16(static_cast<uint16_t>(uids.size()));  // numTracks
    b.u16(static_cast<uint16_t>(uids.size()));  // numUids
    for (size_t i = 0; i < uids.size(); ++i) {
      b.u16(static_cast<uint16_t>(i + 1));  // trackIndex
      std::string uidField = uids[i];
      uidField.resize(12, ' ');
      b.raw(uidField.substr(0, 12));
      b.raw(std::string("AT_00010001_01", 14));
      b.raw(std::string("AP_00010001", 11));
      b.u8(' ');
    }
    return std::string(b.b.begin(), b.b.end());
  }

  void writeRiffFile(
      const std::string& path,
      const std::vector<std::pair<std::string, std::string>>& chunks) {
    ByteBuilder b;
    b.tag("RIFF");
    size_t sizePos = b.b.size();
    b.u32(0);
    b.tag("WAVE");
    for (const auto& chunk : chunks) {
      b.tag(chunk.first.c_str());
      b.u32(static_cast<uint32_t>(chunk.second.size()));
      b.raw(chunk.second);
      b.pad();
    }
    b.patchU32(sizePos, static_cast<uint32_t>(b.b.size() - 8));
    writeBytes(path, b.b);
  }

  // ------------------------------------------------------------------
  // reserve_lifecycle
  // ------------------------------------------------------------------

  int case_invalid_reserve_calls_are_retriable() {
    const std::string path = "metadata_edit_target_lifecycle.wav";
    std::remove(path.c_str());
    {
      auto writer = bw64::writeFile(path, 2, 48000, 24);
      // setMetadata requires a reserved region
      TASK_CHECK(throwsAs<std::logic_error>(
          [&] { writer->setMetadata(nullptr, nullptr); }));
      // invalid sizes are rejected without changing the state
      TASK_CHECK(
          throwsAs<std::invalid_argument>([&] { writer->reserveMetadata(0); }));
      TASK_CHECK(
          throwsAs<std::invalid_argument>([&] { writer->reserveMetadata(6); }));
      TASK_CHECK(throwsAs<std::invalid_argument>(
          [&] { writer->reserveMetadata(4097); }));  // odd
      TASK_CHECK(throwsAs<std::invalid_argument>(
          [&] { writer->reserveMetadata(16u * 1024u * 1024u + 2u); }));
      // a zero-frame write is not a real write: reserving still works
      float silence[2] = {0.f, 0.f};
      TASK_CHECK(writer->write(silence, 0) == 0);
      writer->reserveMetadata(4096);
      // reserving is only allowed once
      TASK_CHECK(throwsAs<std::logic_error>(
          [&] { writer->reserveMetadata(4096); }));
      // metadata can be changed after audio has been written
      float frames[8] = {0.5f,  -0.5f, 0.25f, -0.25f,
                         0.125f, 0.5f,  -0.5f, 0.75f};
      TASK_CHECK(writer->write(frames, 4) == 4);
      writer->setMetadata(makeChna({1, 2}, 1),
                          std::make_shared<bw64::AxmlChunk>("<adm/>"));
      writer->close();
      // after close both calls are rejected
      TASK_CHECK(throwsAs<std::logic_error>(
          [&] { writer->reserveMetadata(4096); }));
      TASK_CHECK(throwsAs<std::logic_error>(
          [&] { writer->setMetadata(nullptr, nullptr); }));
    }
    {
      auto reader = bw64::readFile(path);
      TASK_CHECK(reader->channels() == 2);
      TASK_CHECK(reader->numberOfFrames() == 4);
      TASK_CHECK(reader->chnaChunk() && reader->chnaChunk()->numUids() == 2);
      TASK_CHECK(reader->axmlChunk() && reader->axmlChunk()->data() == "<adm/>");
      reader->close();
    }
    // reserving after a real write is rejected
    {
      auto writer = bw64::writeFile(path, 1, 48000, 24);
      float frame = 0.5f;
      TASK_CHECK(writer->write(&frame, 1) == 1);
      TASK_CHECK(throwsAs<std::logic_error>(
          [&] { writer->reserveMetadata(4096); }));
      writer->close();
    }
    std::remove(path.c_str());
    return 0;
  }

  int case_plain_writer_control() {
    // control: without reserveMetadata the classic behaviour is kept,
    // including setAxmlChunk placing the axml chunk after the audio
    const std::string path = "metadata_edit_target_plain.wav";
    std::remove(path.c_str());
    {
      auto writer = bw64::writeFile(path, 1, 48000, 24, makeChna({1}, 1));
      writer->setAxmlChunk(std::make_shared<bw64::AxmlChunk>("abcde"));
      float frames[3] = {0.5f, -0.5f, 0.25f};
      TASK_CHECK(writer->write(frames, 3) == 3);
      writer->close();
    }
    // independent byte-level scan: chna before data, axml AFTER data
    auto bytes = readAllBytes(path);
    TASK_CHECK(tagIs(bytes, 0, "RIFF"));
    TASK_CHECK(le32(bytes, 4) == bytes.size() - 8);
    TASK_CHECK(tagIs(bytes, 8, "WAVE"));
    auto chunks = scanChunkHeaders(bytes);
    TASK_CHECK(chunks.size() == 5);
    if (chunks.size() == 5) {
      TASK_CHECK(tagIs(bytes, chunks[0].headerPos, "JUNK"));
      TASK_CHECK(tagIs(bytes, chunks[1].headerPos, "fmt "));
      TASK_CHECK(tagIs(bytes, chunks[2].headerPos, "chna"));
      TASK_CHECK(tagIs(bytes, chunks[3].headerPos, "data"));
      TASK_CHECK(tagIs(bytes, chunks[4].headerPos, "axml"));
      TASK_CHECK(chunks[3].size == 9);  // 3 frames * 3 bytes, odd
      TASK_CHECK(chunks[4].size == 5);
      TASK_CHECK(std::string(&bytes[chunks[4].headerPos + 8], 5) == "abcde");
      TASK_CHECK(bytes[chunks[4].headerPos + 13] == 0);  // padding byte
    }
    // library read-back agrees
    {
      auto reader = bw64::readFile(path);
      TASK_CHECK(reader->numberOfFrames() == 3);
      TASK_CHECK(reader->chnaChunk() && reader->chnaChunk()->numUids() == 1);
      TASK_CHECK(reader->axmlChunk() && reader->axmlChunk()->data() == "abcde");
      float got[3] = {};
      TASK_CHECK(reader->read(got, 3) == 3);
      TASK_CHECK(std::fabs(got[0] - 0.5f) < 1e-6);
      TASK_CHECK(std::fabs(got[1] + 0.5f) < 1e-6);
      TASK_CHECK(std::fabs(got[2] - 0.25f) < 1e-6);
      reader->close();
    }
    std::remove(path.c_str());
    return 0;
  }

  int case_snapshot_and_short_tail_lifecycle() {
    const std::string path = "metadata_edit_target_snapshot.wav";
    std::remove(path.c_str());
    const uint32_t arena = 8192;
    const size_t arenaPos = 84;  // after JUNK(48) + fmt(24)
    auto chna = makeChna({1}, 10);
    {
      auto writer = bw64::writeFile(path, 1, 48000, 24);
      writer->reserveMetadata(arena);
      float frames[3] = {0.5f, -0.5f, 0.25f};
      TASK_CHECK(writer->write(frames, 3) == 3);

      writer->setMetadata(chna, std::make_shared<bw64::AxmlChunk>("v1"));
      // mutating the caller's object afterwards must not leak into the file
      chna->addAudioId(
          bw64::AudioId(1, "ATU_99999999", "AT_00010001_01", "AP_00010001"));
      {
        auto mid = readAllBytes(path);
        TASK_CHECK(tagIs(mid, arenaPos, "chna"));
        TASK_CHECK(le32(mid, arenaPos + 4) == 44);  // one UID only
        TASK_CHECK(le16(mid, arenaPos + 10) == 1);  // numUids
        TASK_CHECK(std::string(&mid[arenaPos + 14], 12) == "ATU_00000010");
      }
      // same snapshot behaviour through the setChnaChunk compatibility path
      auto chna2 = makeChna({1}, 20);
      writer->setChnaChunk(chna2);
      chna2->addAudioId(
          bw64::AudioId(1, "ATU_88888888", "AT_00010001_01", "AP_00010001"));
      {
        auto mid = readAllBytes(path);
        TASK_CHECK(le16(mid, arenaPos + 10) == 1);  // numUids
        TASK_CHECK(std::string(&mid[arenaPos + 14], 12) == "ATU_00000020");
      }
      // grow and shrink repeatedly before close
      writer->setMetadata(
          makeChna({1}, 30),
          std::make_shared<bw64::AxmlChunk>(std::string(6000, 'x')));
      writer->setMetadata(makeChna({1}, 40),
                          std::make_shared<bw64::AxmlChunk>("small"));
      // short tail: chna (1 UID) needs 52 bytes; an axml of 8127 bytes
      // would leave 8192 - 52 - (8 + 8127 + 1) = 4 bytes, which cannot
      // hold a JUNK chunk and must be rejected
      TASK_CHECK(throwsAs<std::runtime_error>([&] {
        writer->setMetadata(
            makeChna({1}, 50),
            std::make_shared<bw64::AxmlChunk>(std::string(8127, 'y')));
      }));
      // the failed call changed nothing: audio can still be written and a
      // valid retry (leaving exactly 8 bytes for an empty JUNK) succeeds
      TASK_CHECK(writer->write(frames, 3) == 3);
      writer->setMetadata(
          makeChna({1}, 50),
          std::make_shared<bw64::AxmlChunk>(std::string(8124, 'z')));
      // delete both, then re-add
      writer->setMetadata(nullptr, nullptr);
      {
        auto mid = readAllBytes(path);
        TASK_CHECK(tagIs(mid, arenaPos, "JUNK"));
        TASK_CHECK(le32(mid, arenaPos + 4) == arena - 8);
        TASK_CHECK(allZero(mid, arenaPos + 8, arenaPos + arena));
      }
      writer->setMetadata(makeChna({1}, 60),
                          std::make_shared<bw64::AxmlChunk>("final"));
      writer->close();
    }
    {
      auto reader = bw64::readFile(path);
      TASK_CHECK(reader->numberOfFrames() == 6);
      TASK_CHECK(reader->chnaChunk() && reader->chnaChunk()->numUids() == 1);
      TASK_CHECK(reader->chnaChunk()->audioIds()[0].uid() == uidString(60));
      TASK_CHECK(reader->axmlChunk() && reader->axmlChunk()->data() == "final");
      reader->close();
    }
    std::remove(path.c_str());
    return 0;
  }

  // ------------------------------------------------------------------
  // arena_layout
  // ------------------------------------------------------------------

  int case_arena_byte_layout() {
    const std::string path = "metadata_edit_target_layout.wav";
    std::remove(path.c_str());
    const uint32_t arena = 2048;
    {
      auto writer = bw64::writeFile(path, 1, 48000, 24, makeChna({1}, 1),
                                    std::make_shared<bw64::AxmlChunk>("AXML!"));
      // an unknown chunk queued before reserving keeps its place after the
      // audio (setAxmlChunk keeps accepting arbitrary chunks)
      std::istringstream payload(std::string("PAYLOAD!", 8));
      writer->setAxmlChunk(std::make_shared<bw64::UnknownChunk>(
          payload, bw64::utils::fourCC("free"), 8));
      writer->reserveMetadata(arena);
      float frames[3] = {0.5f, -0.5f, 0.25f};
      TASK_CHECK(writer->write(frames, 3) == 3);
      writer->close();
    }
    // expected layout (all offsets computed independently):
    //   0:    RIFF header (12 bytes)
    //   12:   JUNK (ds64 placeholder, 40 payload)
    //   60:   fmt (16 payload)
    //   84:   arena (2048): chna @84 (44 payload), axml @136 (5 payload),
    //         JUNK @150 (1974 payload)
    //   2132: data (9 payload) + pad
    //   2150: free (8 payload)
    //   2166: EOF
    auto bytes = readAllBytes(path);
    TASK_CHECK(bytes.size() == 2166);
    TASK_CHECK(tagIs(bytes, 0, "RIFF"));
    TASK_CHECK(le32(bytes, 4) == 2158);
    TASK_CHECK(tagIs(bytes, 8, "WAVE"));
    TASK_CHECK(tagIs(bytes, 12, "JUNK") && le32(bytes, 16) == 40);
    TASK_CHECK(tagIs(bytes, 60, "fmt ") && le32(bytes, 64) == 16);
    // fmt payload: PCM, 1 channel, 48000 Hz, 24 bit
    TASK_CHECK(le16(bytes, 68) == 1);
    TASK_CHECK(le16(bytes, 70) == 1);
    TASK_CHECK(le32(bytes, 72) == 48000);
    TASK_CHECK(le16(bytes, 80) == 3);
    TASK_CHECK(le16(bytes, 82) == 24);
    // the initial chna was moved into the arena
    TASK_CHECK(tagIs(bytes, 84, "chna") && le32(bytes, 88) == 44);
    TASK_CHECK(le16(bytes, 92) == 1);  // numTracks
    TASK_CHECK(le16(bytes, 94) == 1);  // numUids
    TASK_CHECK(le16(bytes, 96) == 1);  // trackIndex
    TASK_CHECK(std::string(&bytes[98], 12) == "ATU_00000001");
    // the odd-sized axml directly follows, with a zero padding byte
    TASK_CHECK(tagIs(bytes, 136, "axml") && le32(bytes, 140) == 5);
    TASK_CHECK(std::string(&bytes[144], 5) == "AXML!");
    TASK_CHECK(bytes[149] == 0);
    // the rest of the arena is a single zero-filled JUNK chunk
    TASK_CHECK(tagIs(bytes, 150, "JUNK") && le32(bytes, 154) == 1974);
    TASK_CHECK(allZero(bytes, 158, 2132));
    // the data chunk starts right after the arena; odd payload plus pad
    TASK_CHECK(tagIs(bytes, 2132, "data") && le32(bytes, 2136) == 9);
    auto expectedPcm = pcm24({0.5f, -0.5f, 0.25f});
    TASK_CHECK(std::equal(expectedPcm.begin(), expectedPcm.end(),
                          bytes.begin() + 2140));
    TASK_CHECK(bytes[2149] == 0);
    // the unknown chunk after the audio is intact
    TASK_CHECK(tagIs(bytes, 2150, "free") && le32(bytes, 2154) == 8);
    TASK_CHECK(std::string(&bytes[2158], 8) == "PAYLOAD!");
    // library read-back agrees
    {
      auto reader = bw64::readFile(path);
      TASK_CHECK(reader->numberOfFrames() == 3);
      TASK_CHECK(reader->chnaChunk() && reader->chnaChunk()->numUids() == 1);
      TASK_CHECK(reader->axmlChunk() && reader->axmlChunk()->data() == "AXML!");
      TASK_CHECK(reader->hasChunk(bw64::utils::fourCC("free")));
      reader->close();
    }
    std::remove(path.c_str());
    return 0;
  }

  int case_failed_update_preserves_bytes() {
    const std::string path = "metadata_edit_target_failed.wav";
    std::remove(path.c_str());
    const uint32_t arena = 4096;
    const size_t arenaPos = 84;
    {
      auto writer =
          bw64::writeFile(path, 2, 48000, 24, makeChna({1, 2}, 1),
                          std::make_shared<bw64::AxmlChunk>("initial"));
      writer->reserveMetadata(arena);
      float frames[16] = {0.5f,  -0.5f, 0.25f, -0.25f, 0.125f, 0.5f,
                          -0.5f, 0.75f, 0.5f,  -0.5f,  0.25f,  -0.25f,
                          0.125f, 0.5f, -0.5f, 0.75f};
      TASK_CHECK(writer->write(frames, 8) == 8);
      writer->close();
    }
    const auto before = readAllBytes(path);
    // short tail: chna with 2 UIDs needs 92 bytes; an axml of 3993 bytes
    // would leave 4096 - 92 - (8 + 3993 + 1) = 2 bytes
    TASK_CHECK(throwsAs<std::runtime_error>([&] {
      bw64::updateMetadataInPlace(
          path, makeChna({1, 2}, 2),
          std::make_shared<bw64::AxmlChunk>(std::string(3993, 'x')));
    }));
    TASK_CHECK(readAllBytes(path) == before);
    // capacity: metadata larger than the region
    TASK_CHECK(throwsAs<std::runtime_error>([&] {
      bw64::updateMetadataInPlace(
          path, makeChna({1, 2}, 2),
          std::make_shared<bw64::AxmlChunk>(std::string(4096, 'x')));
    }));
    TASK_CHECK(readAllBytes(path) == before);
    // validation: trackIndex out of range (the file has 2 channels)
    TASK_CHECK(throwsAs<std::runtime_error>([&] {
      bw64::updateMetadataInPlace(path, makeChna({3}, 2), nullptr);
    }));
    TASK_CHECK(readAllBytes(path) == before);
    // validation: trackIndex 0
    auto zeroTrack = std::make_shared<bw64::ChnaChunk>();
    zeroTrack->addAudioId(
        bw64::AudioId(0, "ATU_00000009", "AT_00010001_01", "AP_00010001"));
    TASK_CHECK(throwsAs<std::runtime_error>([&] {
      bw64::updateMetadataInPlace(path, zeroTrack, nullptr);
    }));
    TASK_CHECK(readAllBytes(path) == before);
    // validation: duplicate UID (same UID on two different tracks)
    auto dup = std::make_shared<bw64::ChnaChunk>();
    dup->addAudioId(
        bw64::AudioId(1, "ATU_00000001", "AT_00010001_01", "AP_00010001"));
    dup->addAudioId(
        bw64::AudioId(2, "ATU_00000001", "AT_00010001_01", "AP_00010001"));
    TASK_CHECK(throwsAs<std::runtime_error>(
        [&] { bw64::updateMetadataInPlace(path, dup, nullptr); }));
    TASK_CHECK(readAllBytes(path) == before);
    // two different UIDs may share one channel: accepted, and only the
    // arena bytes change
    auto shared = std::make_shared<bw64::ChnaChunk>();
    shared->addAudioId(
        bw64::AudioId(1, "ATU_00000001", "AT_00010001_01", "AP_00010001"));
    shared->addAudioId(
        bw64::AudioId(1, "ATU_00000002", "AT_00010001_01", "AP_00010001"));
    bw64::updateMetadataInPlace(path, shared,
                                std::make_shared<bw64::AxmlChunk>("ok"));
    const auto after = readAllBytes(path);
    TASK_CHECK(after.size() == before.size());
    TASK_CHECK(
        std::equal(before.begin(), before.begin() + arenaPos, after.begin()));
    TASK_CHECK(std::equal(before.begin() + arenaPos + arena, before.end(),
                          after.begin() + arenaPos + arena));
    {
      auto reader = bw64::readFile(path);
      TASK_CHECK(reader->chnaChunk() && reader->chnaChunk()->numUids() == 2);
      TASK_CHECK(reader->chnaChunk()->numTracks() == 1);
      TASK_CHECK(reader->axmlChunk() && reader->axmlChunk()->data() == "ok");
      TASK_CHECK(reader->numberOfFrames() == 8);
      reader->close();
    }
    std::remove(path.c_str());
    return 0;
  }

  int case_reject_foreign_layouts() {
    const std::string path = "metadata_edit_target_reject.wav";
    auto chna = makeChna({1}, 1);
    auto axml = std::make_shared<bw64::AxmlChunk>("x");
    const std::string pcm(4, '\x01');

    // axml chunk after the audio (outside the region before data)
    std::remove(path.c_str());
    {
      auto writer = bw64::writeFile(path, 1, 48000, 16);
      writer->setAxmlChunk(std::make_shared<bw64::AxmlChunk>("late"));
      float frame = 0.5f;
      TASK_CHECK(writer->write(&frame, 1) == 1);
      writer->close();
    }
    {
      const auto before = readAllBytes(path);
      TASK_CHECK(throwsAs<std::runtime_error>(
          [&] { bw64::updateMetadataInPlace(path, chna, axml); }));
      TASK_CHECK(readAllBytes(path) == before);
    }
    // two chna chunks before data
    std::remove(path.c_str());
    writeRiffFile(path,
                  {{"fmt ", fmtPayload(1, 1)},
                   {"chna", chnaPayload({"ATU_00000001"})},
                   {"chna", chnaPayload({"ATU_00000002"})},
                   {"data", pcm}});
    {
      const auto before = readAllBytes(path);
      TASK_CHECK(throwsAs<std::runtime_error>(
          [&] { bw64::updateMetadataInPlace(path, chna, axml); }));
      TASK_CHECK(readAllBytes(path) == before);
    }
    // chna chunk after the data chunk
    std::remove(path.c_str());
    writeRiffFile(path,
                  {{"fmt ", fmtPayload(1, 1)},
                   {"data", pcm},
                   {"chna", chnaPayload({"ATU_00000001"})}});
    {
      const auto before = readAllBytes(path);
      TASK_CHECK(throwsAs<std::runtime_error>(
          [&] { bw64::updateMetadataInPlace(path, chna, axml); }));
      TASK_CHECK(readAllBytes(path) == before);
    }
    // truncated file: the data chunk claims more bytes than the file holds
    std::remove(path.c_str());
    {
      ByteBuilder b;
      b.tag("RIFF");
      b.u32(0);
      b.tag("WAVE");
      b.tag("fmt ");
      b.u32(16);
      b.raw(fmtPayload(1, 1));
      b.tag("data");
      b.u32(100);
      b.raw(pcm);  // only 4 bytes present
      writeBytes(path, b.b);
      const auto before = readAllBytes(path);
      TASK_CHECK(throwsAs<std::runtime_error>(
          [&] { bw64::updateMetadataInPlace(path, chna, axml); }));
      TASK_CHECK(readAllBytes(path) == before);
    }
    // non-PCM format tag
    std::remove(path.c_str());
    writeRiffFile(path,
                  {{"fmt ", fmtPayload(3, 1)},
                   {"JUNK", std::string(64, '\0')},
                   {"data", pcm}});
    {
      const auto before = readAllBytes(path);
      TASK_CHECK(throwsAs<std::runtime_error>(
          [&] { bw64::updateMetadataInPlace(path, chna, axml); }));
      TASK_CHECK(readAllBytes(path) == before);
    }
    // extended (64-bit) chunk size on a non-data chunk is not supported
    std::remove(path.c_str());
    {
      ByteBuilder b;
      b.tag("RIFF");
      b.u32(0);
      b.tag("WAVE");
      b.tag("fmt ");
      b.u32(16);
      b.raw(fmtPayload(1, 1));
      b.tag("axml");
      b.u32(0xffffffffu);
      b.raw(std::string(8, 'x'));
      b.tag("data");
      b.u32(4);
      b.raw(pcm);
      writeBytes(path, b.b);
      const auto before = readAllBytes(path);
      TASK_CHECK(throwsAs<std::runtime_error>(
          [&] { bw64::updateMetadataInPlace(path, chna, axml); }));
      TASK_CHECK(readAllBytes(path) == before);
    }
    // BW64 without a ds64 chunk directly after the WAVE id
    std::remove(path.c_str());
    {
      ByteBuilder b;
      b.tag("BW64");
      b.u32(0xffffffffu);
      b.tag("WAVE");
      b.tag("fmt ");
      b.u32(16);
      b.raw(fmtPayload(1, 1));
      b.tag("data");
      b.u32(4);
      b.raw(pcm);
      writeBytes(path, b.b);
      const auto before = readAllBytes(path);
      TASK_CHECK(throwsAs<std::runtime_error>(
          [&] { bw64::updateMetadataInPlace(path, chna, axml); }));
      TASK_CHECK(readAllBytes(path) == before);
    }
    // BW64 with a non-empty ds64 table is not supported
    std::remove(path.c_str());
    {
      ByteBuilder b;
      b.tag("BW64");
      b.u32(0xffffffffu);
      b.tag("WAVE");
      b.tag("ds64");
      b.u32(40);
      b.u64(0);   // bw64Size
      b.u64(4);   // dataSize
      b.u64(0);   // dummySize
      b.u32(1);   // tableLength
      b.tag("zzzz");
      b.u64(8);  // one table entry
      b.tag("fmt ");
      b.u32(16);
      b.raw(fmtPayload(1, 1));
      b.tag("data");
      b.u32(4);
      b.raw(pcm);
      writeBytes(path, b.b);
      const auto before = readAllBytes(path);
      TASK_CHECK(throwsAs<std::runtime_error>(
          [&] { bw64::updateMetadataInPlace(path, chna, axml); }));
      TASK_CHECK(readAllBytes(path) == before);
    }
    // no region at all: adding metadata fails, deleting is a no-op
    std::remove(path.c_str());
    writeRiffFile(path, {{"fmt ", fmtPayload(1, 1)}, {"data", pcm}});
    {
      const auto before = readAllBytes(path);
      TASK_CHECK(throwsAs<std::runtime_error>(
          [&] { bw64::updateMetadataInPlace(path, chna, axml); }));
      TASK_CHECK(readAllBytes(path) == before);
      bw64::updateMetadataInPlace(path, nullptr, nullptr);
      TASK_CHECK(readAllBytes(path) == before);
    }
    std::remove(path.c_str());
    return 0;
  }

  // ------------------------------------------------------------------
  // reopen_preserve
  // ------------------------------------------------------------------

  int case_update_cycles_preserve_audio() {
    const std::string path = "metadata_edit_target_cycles.wav";
    std::remove(path.c_str());
    const uint32_t arena = 4096;
    const size_t arenaPos = 84;
    const size_t dataHeaderPos = arenaPos + arena;
    const uint64_t frames = 100;
    {
      auto writer =
          bw64::writeFile(path, 2, 48000, 24, makeChna({1, 2}, 1),
                          std::make_shared<bw64::AxmlChunk>("<adm>v1</adm>"));
      writer->reserveMetadata(arena);
      std::vector<float> buffer(frames * 2);
      for (size_t f = 0; f < frames; ++f) {
        buffer[f * 2] = 0.5f;
        buffer[f * 2 + 1] = -0.25f;
      }
      TASK_CHECK(writer->write(buffer.data(), frames) == frames);
      writer->close();
    }
    const auto original = readAllBytes(path);
    TASK_CHECK(tagIs(original, dataHeaderPos, "data"));

    auto checkPreserved = [&](const std::vector<char>& current) {
      bool ok = current.size() == original.size();
      ok = ok && std::equal(original.begin(), original.begin() + arenaPos,
                            current.begin());
      ok = ok && std::equal(original.begin() + dataHeaderPos, original.end(),
                            current.begin() + dataHeaderPos);
      return ok;
    };
    auto checkAudio = [&]() {
      auto reader = bw64::readFile(path);
      bool ok = reader->numberOfFrames() == frames;
      std::vector<float> got(frames * 2, 0.f);
      ok = ok && reader->read(got.data(), frames) == frames;
      for (size_t f = 0; f < frames && ok; ++f)
        ok = std::fabs(got[f * 2] - 0.5f) < 1e-6 &&
             std::fabs(got[f * 2 + 1] + 0.25f) < 1e-6;
      reader->close();
      return ok;
    };

    // 1: grow both chunks (odd axml size)
    const std::string bigAxml(999, 'a');
    bw64::updateMetadataInPlace(path, makeChna({1, 2}, 11),
                                std::make_shared<bw64::AxmlChunk>(bigAxml));
    TASK_CHECK(checkPreserved(readAllBytes(path)));
    {
      auto reader = bw64::readFile(path);
      TASK_CHECK(reader->chnaChunk() && reader->chnaChunk()->numUids() == 2);
      TASK_CHECK(reader->chnaChunk()->audioIds()[0].uid() == uidString(11));
      TASK_CHECK(reader->axmlChunk() && reader->axmlChunk()->data() == bigAxml);
      reader->close();
    }
    TASK_CHECK(checkAudio());

    // 2: shrink, removing the chna
    bw64::updateMetadataInPlace(path, nullptr,
                                std::make_shared<bw64::AxmlChunk>("tiny"));
    TASK_CHECK(checkPreserved(readAllBytes(path)));
    {
      auto reader = bw64::readFile(path);
      TASK_CHECK(reader->chnaChunk() == nullptr);
      TASK_CHECK(reader->axmlChunk() && reader->axmlChunk()->data() == "tiny");
      reader->close();
    }
    TASK_CHECK(checkAudio());

    // 3: delete both: the whole region becomes one zero-filled JUNK
    bw64::updateMetadataInPlace(path, nullptr, nullptr);
    {
      auto current = readAllBytes(path);
      TASK_CHECK(checkPreserved(current));
      TASK_CHECK(tagIs(current, arenaPos, "JUNK"));
      TASK_CHECK(le32(current, arenaPos + 4) == arena - 8);
      TASK_CHECK(allZero(current, arenaPos + 8, dataHeaderPos));
    }
    {
      auto reader = bw64::readFile(path);
      TASK_CHECK(reader->chnaChunk() == nullptr);
      TASK_CHECK(reader->axmlChunk() == nullptr);
      reader->close();
    }
    TASK_CHECK(checkAudio());

    // 4: re-add both
    bw64::updateMetadataInPlace(path, makeChna({1, 2}, 44),
                                std::make_shared<bw64::AxmlChunk>("back"));
    TASK_CHECK(checkPreserved(readAllBytes(path)));
    {
      auto reader = bw64::readFile(path);
      TASK_CHECK(reader->chnaChunk() && reader->chnaChunk()->numUids() == 2);
      TASK_CHECK(reader->chnaChunk()->audioIds()[0].uid() == uidString(44));
      TASK_CHECK(reader->axmlChunk() && reader->axmlChunk()->data() == "back");
      reader->close();
    }
    TASK_CHECK(checkAudio());
    std::remove(path.c_str());
    return 0;
  }

  int case_placeholder_region_upgrade() {
    // a plain (non-reserved) writer file carries a zeroed chna placeholder
    // before the data chunk, which updateMetadataInPlace can use as the
    // metadata region
    const std::string path = "metadata_edit_target_placeholder.wav";
    std::remove(path.c_str());
    {
      auto writer = bw64::writeFile(path, 2, 48000, 24);
      std::vector<float> buffer(20, 0.5f);
      TASK_CHECK(writer->write(buffer.data(), 10) == 10);
      writer->close();
    }
    bw64::updateMetadataInPlace(path, makeChna({1, 2}, 5),
                                std::make_shared<bw64::AxmlChunk>("added"));
    {
      auto reader = bw64::readFile(path);
      TASK_CHECK(reader->chnaChunk() && reader->chnaChunk()->numUids() == 2);
      TASK_CHECK(reader->chnaChunk()->audioIds()[0].uid() == uidString(5));
      TASK_CHECK(reader->axmlChunk() && reader->axmlChunk()->data() == "added");
      TASK_CHECK(reader->numberOfFrames() == 10);
      reader->close();
    }
    // independent scan: exactly one chna and one axml, all before data
    auto bytes = readAllBytes(path);
    auto chunks = scanChunkHeaders(bytes);
    size_t chnaCount = 0, axmlCount = 0, dataPos = 0;
    for (const auto& chunk : chunks) {
      if (tagIs(bytes, chunk.headerPos, "chna")) ++chnaCount;
      if (tagIs(bytes, chunk.headerPos, "axml")) ++axmlCount;
      if (tagIs(bytes, chunk.headerPos, "data")) dataPos = chunk.headerPos;
    }
    TASK_CHECK(chnaCount == 1);
    TASK_CHECK(axmlCount == 1);
    TASK_CHECK(dataPos != 0);
    for (const auto& chunk : chunks) {
      if (tagIs(bytes, chunk.headerPos, "chna") ||
          tagIs(bytes, chunk.headerPos, "axml"))
        TASK_CHECK(chunk.headerPos < dataPos);
    }
    std::remove(path.c_str());
    return 0;
  }

  int case_sparse_bw64_beyond_4gib() {
    const std::string path = "metadata_edit_target_sparse.wav";
    std::remove(path.c_str());
    const uint64_t dataSize = (1ull << 32) + 8192;  // > 4GiB of PCM
    const uint64_t dataPayloadPos = 208;
    const uint64_t fileLength = dataPayloadPos + dataSize + 14;  // + zzzz
    const int16_t firstSamples[4] = {1000, -2000, 3000, -4000};
    const int16_t lastSamples[4] = {5000, -6000, 7000, -8000};

    auto writeSamples16 = [](std::ostream& out, const int16_t* samples) {
      for (int i = 0; i < 4; ++i) {
        uint16_t v = static_cast<uint16_t>(samples[i]);
        out.put(static_cast<char>(v & 0xff));
        out.put(static_cast<char>((v >> 8) & 0xff));
      }
    };

    // build a sparse BW64 file with an independent byte-level writer
    {
      std::ofstream out(path.c_str(), std::ios::binary | std::ios::trunc);
      ByteBuilder b;
      b.tag("BW64");
      b.u32(0xffffffffu);
      b.tag("WAVE");
      b.tag("ds64");
      b.u32(28);
      b.u64(fileLength - 8);  // bw64Size
      b.u64(dataSize);        // dataSize
      b.u64(0);               // dummySize
      b.u32(0);               // tableLength
      b.tag("fmt ");
      b.u32(16);
      b.raw(fmtPayload(1, 1));
      b.tag("JUNK");
      b.u32(120);
      b.zeros(120);  // the metadata region: [72, 200)
      b.tag("data");
      b.u32(0xffffffffu);
      TASK_CHECK(b.b.size() == dataPayloadPos);
      out.write(b.b.data(), static_cast<std::streamsize>(b.b.size()));
      // PCM markers at the very start and end of the sparse data chunk
      writeSamples16(out, firstSamples);
      out.seekp(static_cast<std::streamoff>(dataPayloadPos + dataSize - 8));
      writeSamples16(out, lastSamples);
      // an unknown chunk after the audio, beyond the 4GiB mark
      out.seekp(static_cast<std::streamoff>(dataPayloadPos + dataSize));
      ByteBuilder tail;
      tail.tag("zzzz");
      tail.u32(6);
      tail.raw("MARKER");
      out.write(tail.b.data(), static_cast<std::streamsize>(tail.b.size()));
      out.flush();
      TASK_CHECK(out.good());
      out.close();
    }
    TASK_CHECK(physicalFileLength(path) == fileLength);

    const auto headBefore = readRange(path, 0, 72);  // up to the region
    const auto firstPcmBefore = readRange(path, dataPayloadPos, 8);
    const auto lastPcmBefore =
        readRange(path, dataPayloadPos + dataSize - 8, 8);
    const auto tailBefore = readRange(path, dataPayloadPos + dataSize, 14);

    bw64::updateMetadataInPlace(path, makeChna({1}, 9),
                                std::make_shared<bw64::AxmlChunk>("sparse-ok"));

    // file length and everything outside the region is untouched; the
    // markers sit beyond 4GiB, so this exercises real 64-bit positioning
    TASK_CHECK(physicalFileLength(path) == fileLength);
    TASK_CHECK(readRange(path, 0, 72) == headBefore);
    TASK_CHECK(readRange(path, dataPayloadPos, 8) == firstPcmBefore);
    TASK_CHECK(readRange(path, dataPayloadPos + dataSize - 8, 8) ==
               lastPcmBefore);
    TASK_CHECK(readRange(path, dataPayloadPos + dataSize, 14) == tailBefore);

    // the region now holds chna + axml + JUNK, verified byte by byte
    const auto region = readRange(path, 72, 128);
    TASK_CHECK(tagIs(region, 0, "chna") && le32(region, 4) == 44);
    TASK_CHECK(le16(region, 8) == 1);   // numTracks
    TASK_CHECK(le16(region, 10) == 1);  // numUids
    TASK_CHECK(le16(region, 12) == 1);  // trackIndex
    TASK_CHECK(std::string(&region[14], 12) == "ATU_00000009");
    TASK_CHECK(tagIs(region, 52, "axml") && le32(region, 56) == 9);
    TASK_CHECK(std::string(&region[60], 9) == "sparse-ok");
    TASK_CHECK(region[69] == 0);  // padding byte
    TASK_CHECK(tagIs(region, 70, "JUNK") && le32(region, 74) == 50);
    TASK_CHECK(allZero(region, 78, 128));

    // the library reader agrees, including 64-bit seeking in the PCM
    {
      auto reader = bw64::readFile(path);
      TASK_CHECK(reader->fileFormat() == bw64::utils::fourCC("BW64"));
      TASK_CHECK(reader->channels() == 1);
      TASK_CHECK(reader->numberOfFrames() == dataSize / 2);
      TASK_CHECK(reader->chnaChunk() && reader->chnaChunk()->numUids() == 1);
      TASK_CHECK(reader->chnaChunk()->audioIds()[0].uid() == uidString(9));
      TASK_CHECK(reader->axmlChunk() &&
                 reader->axmlChunk()->data() == "sparse-ok");
      float got[4] = {};
      TASK_CHECK(reader->read(got, 4) == 4);
      for (int i = 0; i < 4; ++i)
        TASK_CHECK(std::fabs(got[i] -
                             static_cast<float>(firstSamples[i]) / 32768.f) <
                   1e-6);
      reader->seek(-4, std::ios::end);
      TASK_CHECK(reader->read(got, 4) == 4);
      for (int i = 0; i < 4; ++i)
        TASK_CHECK(std::fabs(got[i] -
                             static_cast<float>(lastSamples[i]) / 32768.f) <
                   1e-6);
      reader->close();
    }
    std::remove(path.c_str());
    return 0;
  }

}  // namespace

const struct task_case task_cases[] = {
    {"reserve_lifecycle", "invalid_reserve_calls_are_retriable",
     case_invalid_reserve_calls_are_retriable},
    {"reserve_lifecycle", "plain_writer_control", case_plain_writer_control},
    {"reserve_lifecycle", "snapshot_and_short_tail_lifecycle",
     case_snapshot_and_short_tail_lifecycle},
    {"arena_layout", "arena_byte_layout", case_arena_byte_layout},
    {"arena_layout", "failed_update_preserves_bytes",
     case_failed_update_preserves_bytes},
    {"arena_layout", "reject_foreign_layouts", case_reject_foreign_layouts},
    {"reopen_preserve", "update_cycles_preserve_audio",
     case_update_cycles_preserve_audio},
    {"reopen_preserve", "placeholder_region_upgrade",
     case_placeholder_region_upgrade},
    {"reopen_preserve", "sparse_bw64_beyond_4gib",
     case_sparse_bw64_beyond_4gib},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
