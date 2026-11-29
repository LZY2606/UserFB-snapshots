// Copyright (c) 2026 The WebM project authors. All Rights Reserved.
//
// Use of this source code is governed by a BSD-style license
// that can be found in the LICENSE file in the root of the source
// tree. An additional intellectual property rights grant can be found
// in the file PATENTS.  All contributing project authors may
// be found in the AUTHORS file in the root of the source tree.

// Multi-track Cue mode end-to-end tests. The cases build short WebM files with
// the real mkvmuxer pipeline, read them back through mkvparser, and additionally
// walk the raw EBML Cues/Cluster elements independently. Expected Cues are
// derived from the physical block layout by re-applying the registration rules
// (first written audio block; first key video block per cluster) in physical
// block order, so the checks prove both the on-disk layout and the rules.
// No GoogleTest and no external media are required.
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <map>
#include <memory>
#include <utility>
#include <vector>

#include "common/webmids.h"
#include "mkvmuxer/mkvmuxer.h"
#include "mkvmuxer/mkvwriter.h"
#include "mkvparser/mkvparser.h"
#include "mkvparser/mkvreader.h"
#include "task_support/check.h"

namespace {

const uint64_t kMs = 1000000ULL;
const uint64_t kTimecodeScale = 4000000ULL;  // non-default 4ms scale.
const uint64_t kVideoTrack = 1;
const uint64_t kAudioTrackA = 2;
const uint64_t kAudioTrackB = 3;
const uint64_t kUnselectedTrack = 4;

// Every frame is three bytes; the first byte is a label used to prove that a
// Cue points at the exact payload that was written.
void PutFrame(mkvmuxer::Segment& segment, uint64_t track, uint64_t time_ns,
              bool key, unsigned char label) {
  unsigned char bytes[3] = {label, 0x53, 0x7e};
  TASK_CHECK(segment.AddFrame(bytes, sizeof(bytes), track, time_ns, key));
}

// A writer that never seeks: exercises the seekable-writer rejection.
class NonSeekableWriter : public mkvmuxer::IMkvWriter {
 public:
  mkvmuxer::int32 Write(const void* buf, mkvmuxer::uint32 len) override {
    const unsigned char* p = static_cast<const unsigned char*>(buf);
    for (mkvmuxer::uint32 i = 0; i < len; ++i)
      data_.push_back(p[i]);
    return 0;
  }
  mkvmuxer::int64 Position() const override {
    return static_cast<mkvmuxer::int64>(data_.size());
  }
  mkvmuxer::int32 Position(mkvmuxer::int64) override { return -1; }
  bool Seekable() const override { return false; }
  void ElementStartNotify(mkvmuxer::uint64, mkvmuxer::int64) override {}

 private:
  std::vector<unsigned char> data_;
};

// A seekable, in-memory writer that can fail a block write on demand. Failure
// is armed from ElementStartNotify() when a SimpleBlock/BlockGroup element
// begins, so that block never reaches the output and no Cue may reference it.
class FailingBlockWriter : public mkvmuxer::IMkvWriter {
 public:
  mkvmuxer::int32 Write(const void* buf, mkvmuxer::uint32 len) override {
    if (fail_next_write_) {
      fail_next_write_ = false;
      return -1;
    }
    const unsigned char* p = static_cast<const unsigned char*>(buf);
    for (mkvmuxer::uint32 i = 0; i < len; ++i)
      data_.push_back(p[i]);
    return 0;
  }
  mkvmuxer::int64 Position() const override {
    return static_cast<mkvmuxer::int64>(data_.size());
  }
  mkvmuxer::int32 Position(mkvmuxer::int64 position) override {
    if (position < 0 || static_cast<size_t>(position) > data_.size())
      return -1;
    data_.resize(static_cast<size_t>(position));
    return 0;
  }
  bool Seekable() const override { return true; }
  void ElementStartNotify(mkvmuxer::uint64 element_id,
                          mkvmuxer::int64) override {
    if (!armed_)
      return;
    if (element_id == libwebm::kMkvSimpleBlock ||
        element_id == libwebm::kMkvBlockGroup) {
      ++block_element_count_;
      if (block_element_count_ >= fail_on_block_)
        fail_next_write_ = true;
    }
  }

  // The next physical block (1-based across the whole output) will fail.
  void ArmFailureOnBlock(long block) {
    armed_ = true;
    fail_on_block_ = block;
    block_element_count_ = 0;
  }

 private:
  std::vector<unsigned char> data_;
  bool armed_ = false;
  bool fail_next_write_ = false;
  long fail_on_block_ = 0;
  long block_element_count_ = 0;
};

// Raw, independently parsed EBML element header.
struct EbmlElement {
  long long id;
  long long payload_pos;
  long long size;
};

bool ReadElement(mkvparser::IMkvReader* reader, long long pos,
                 EbmlElement* element) {
  long id_len = 0;
  const long long id = mkvparser::ReadID(reader, pos, id_len);
  if (id < 0)
    return false;
  long size_len = 0;
  const long long size = mkvparser::ReadUInt(reader, pos + id_len, size_len);
  if (size < 0)
    return false;
  element->id = id;
  element->payload_pos = pos + id_len + size_len;
  element->size = size;
  return true;
}

// One Cue entry as read directly from the EBML stream (no mkvparser Cue code).
struct RawCue {
  long long time;  // unscaled timecode units
  long long track;
  long long cluster_pos;  // relative to segment payload
  long long block;        // 1-based physical block number
};

// Independently walks the Cues element starting at the given absolute file
// position, reading CueTime/CueTrack/CueClusterPosition/CueBlockNumber.
bool ReadRawCues(mkvparser::IMkvReader* reader, long long cues_element_start,
                 std::vector<RawCue>* raw_cues) {
  EbmlElement cues;
  TASK_CHECK(ReadElement(reader, cues_element_start, &cues));
  TASK_CHECK(cues.id == libwebm::kMkvCues);

  long long pos = cues.payload_pos;
  const long long stop = pos + cues.size;
  while (pos < stop) {
    EbmlElement cue_point;
    TASK_CHECK(ReadElement(reader, pos, &cue_point));
    TASK_CHECK(cue_point.id == libwebm::kMkvCuePoint);

    RawCue raw = {-1, -1, -1, 1};  // CueBlockNumber defaults to 1.
    long long child_pos = cue_point.payload_pos;
    const long long child_stop = child_pos + cue_point.size;
    while (child_pos < child_stop) {
      EbmlElement child;
      TASK_CHECK(ReadElement(reader, child_pos, &child));
      if (child.id == libwebm::kMkvCueTime) {
        raw.time =
            mkvparser::UnserializeUInt(reader, child.payload_pos, child.size);
      } else if (child.id == libwebm::kMkvCueTrackPositions) {
        long long tp_pos = child.payload_pos;
        const long long tp_stop = tp_pos + child.size;
        while (tp_pos < tp_stop) {
          EbmlElement tp_child;
          TASK_CHECK(ReadElement(reader, tp_pos, &tp_child));
          const long long value = mkvparser::UnserializeUInt(
              reader, tp_child.payload_pos, tp_child.size);
          if (tp_child.id == libwebm::kMkvCueTrack)
            raw.track = value;
          else if (tp_child.id == libwebm::kMkvCueClusterPosition)
            raw.cluster_pos = value;
          else if (tp_child.id == libwebm::kMkvCueBlockNumber)
            raw.block = value;
          tp_pos = tp_child.payload_pos + tp_child.size;
        }
      }
      child_pos = child.payload_pos + child.size;
    }
    TASK_CHECK(raw.time >= 0 && raw.track > 0 && raw.cluster_pos >= 0);
    raw_cues->push_back(raw);
    pos = cue_point.payload_pos + cue_point.size;
  }
  return true;
}

// One physical block located by walking a Cluster element directly.
struct RawBlock {
  long block_number;        // 1-based physical index within the cluster
  long long track;
  long long rel_timecode;   // cluster-relative, unscaled
  bool key;                 // SimpleBlock key flag
  unsigned char label;      // first payload byte
};

// Reads the cluster timecode and physical blocks at |cluster_abs_pos| without
// using any mkvparser Cluster code. Lacing is rejected because the test only
// writes single-frame, non-laced SimpleBlocks.
bool ReadRawCluster(mkvparser::IMkvReader* reader, long long cluster_abs_pos,
                    long long* cluster_timecode,
                    std::vector<RawBlock>* blocks) {
  EbmlElement cluster;
  TASK_CHECK(ReadElement(reader, cluster_abs_pos, &cluster));
  TASK_CHECK(cluster.id == libwebm::kMkvCluster);

  *cluster_timecode = -1;
  long long pos = cluster.payload_pos;
  const long long stop = pos + cluster.size;
  long block_number = 0;
  while (pos < stop) {
    EbmlElement element;
    TASK_CHECK(ReadElement(reader, pos, &element));
    if (element.id == libwebm::kMkvTimecode) {
      *cluster_timecode = mkvparser::UnserializeUInt(reader,
                                                     element.payload_pos,
                                                     element.size);
      pos = element.payload_pos + element.size;
      continue;
    }
    if (element.id != libwebm::kMkvSimpleBlock) {
      // Skip any non-block cluster child (the scenario emits SimpleBlocks).
      pos = element.payload_pos + element.size;
      continue;
    }

    ++block_number;
    long vint_len = 0;
    const long long track =
        mkvparser::ReadUInt(reader, element.payload_pos, vint_len);
    TASK_CHECK(track > 0 && vint_len == 1);
    unsigned char time_bytes[2];
    TASK_CHECK(reader->Read(element.payload_pos + vint_len, 2, time_bytes) ==
               0);
    const long long rel_timecode =
        static_cast<long long>((time_bytes[0] << 8) | time_bytes[1]);
    unsigned char flags = 0;
    TASK_CHECK(reader->Read(element.payload_pos + vint_len + 2, 1, &flags) ==
               0);
    TASK_CHECK((flags & 0x06) == 0);  // no lacing
    unsigned char label = 0;
    const long long frame_pos = element.payload_pos + vint_len + 3;
    TASK_CHECK(reader->Read(frame_pos, 1, &label) == 0);
    TASK_CHECK(frame_pos < element.payload_pos + element.size);
    blocks->push_back({block_number, track, rel_timecode,
                       (flags & 0x80) != 0, label});

    pos = element.payload_pos + element.size;
  }
  TASK_CHECK(*cluster_timecode >= 0);
  return true;
}

// A cluster located through an independent top-level EBML walk.
struct RawCluster {
  long long cluster_pos;  // relative to segment payload
  long long timecode;
  std::vector<RawBlock> blocks;
};

// Walks the segment payload directly, collecting every Cluster element. Cues
// may sit before or after the clusters, so non-cluster elements are skipped
// rather than terminating the walk.
bool ReadRawClusters(mkvparser::IMkvReader* reader,
                     const mkvparser::Segment* segment,
                     std::vector<RawCluster>* clusters) {
  long long pos = segment->m_start;
  const long long stop =
      segment->m_size > 0 ? segment->m_start + segment->m_size : -1;
  while (stop < 0 || pos < stop) {
    EbmlElement element;
    if (!ReadElement(reader, pos, &element))
      break;
    if (element.id == libwebm::kMkvCluster) {
      RawCluster raw;
      raw.cluster_pos = pos - segment->m_start;
      TASK_CHECK(ReadRawCluster(reader, pos, &raw.timecode, &raw.blocks));
      clusters->push_back(raw);
    }
    pos = element.payload_pos + element.size;
  }
  return true;
}

// Re-applies the registration rules in physical block-write order (the same
// order the muxer observes them) and returns the Cue entries that must exist,
// in file emission order. |selected| lists the indexed tracks; every other
// track is ignored.
std::vector<RawCue> DeriveExpectedCues(
    const std::vector<RawCluster>& clusters,
    const std::vector<uint64_t>& selected) {
  std::vector<RawCue> expected;
  for (size_t c = 0; c < clusters.size(); ++c) {
    const RawCluster& cluster = clusters[c];
    bool registered[5] = {false, false, false, false, false};
    for (size_t b = 0; b < cluster.blocks.size(); ++b) {
      const RawBlock& block = cluster.blocks[b];
      if (block.track < 1 || block.track >= 5)
        continue;
      const uint64_t track = static_cast<uint64_t>(block.track);
      bool is_selected = false;
      for (size_t s = 0; s < selected.size(); ++s) {
        if (selected[s] == track)
          is_selected = true;
      }
      if (!is_selected || registered[track])
        continue;
      // Audio registers its first written block; video waits for the first
      // key frame, so leading non-key video blocks do not register.
      if (track == kVideoTrack && !block.key)
        continue;
      registered[track] = true;
      expected.push_back({cluster.timecode + block.rel_timecode,
                          static_cast<long long>(track),
                          cluster.cluster_pos, block.block_number});
    }
  }
  return expected;
}

// Loads a file with the real parser and fully loads its CuePoints.
mkvparser::Segment* LoadParsedSegment(const char* filename,
                                      mkvparser::MkvReader* reader) {
  TASK_CHECK(reader->Open(filename) == 0);
  long long pos = 0;
  mkvparser::EBMLHeader header;
  TASK_CHECK(header.Parse(reader, pos) == 0);
  mkvparser::Segment* segment = NULL;
  TASK_CHECK(mkvparser::Segment::CreateInstance(reader, pos, segment) == 0);
  TASK_CHECK(segment->Load() >= 0);
  return segment;
}

void LoadAllCues(const mkvparser::Segment* segment) {
  const mkvparser::Cues* const cues = segment->GetCues();
  TASK_CHECK(cues != NULL);
  while (!cues->DoneParsing())
    TASK_CHECK(cues->LoadCuePoint());
}

// Collects the parser-visible Cues in file order.
std::vector<RawCue> ReadParserCues(const mkvparser::Segment* segment) {
  const mkvparser::Cues* const cues = segment->GetCues();
  std::vector<RawCue> result;
  for (const mkvparser::CuePoint* cp = cues->GetFirst(); cp != NULL;
       cp = cues->GetNext(cp)) {
    for (unsigned t = 1; t <= 4; ++t) {
      const mkvparser::Track* const track =
          segment->GetTracks()->GetTrackByNumber(static_cast<long>(t));
      if (!track)
        continue;
      const mkvparser::CuePoint::TrackPosition* const tp = cp->Find(track);
      if (!tp)
        continue;
      result.push_back(
          {cp->GetTimeCode(), tp->m_track, tp->m_pos, tp->m_block});
    }
  }
  return result;
}

bool CuesEqual(const std::vector<RawCue>& a, const std::vector<RawCue>& b) {
  if (a.size() != b.size())
    return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (a[i].time != b[i].time || a[i].track != b[i].track ||
        a[i].cluster_pos != b[i].cluster_pos || a[i].block != b[i].block)
      return false;
  }
  return true;
}

// Full verification of a multi-track file: raw Cues, parser Cues and the
// rule-derived expectations must all agree, and each Cue must resolve to the
// exact physical block and payload through the independent cluster walk.
void VerifyMultiTrackFile(const char* filename,
                          const std::vector<uint64_t>& selected) {
  mkvparser::MkvReader reader;
  std::unique_ptr<mkvparser::Segment> segment(
      LoadParsedSegment(filename, &reader));
  LoadAllCues(segment.get());

  TASK_CHECK(static_cast<uint64_t>(
                 segment->GetInfo()->GetTimeCodeScale()) == kTimecodeScale);

  std::vector<RawCluster> clusters;
  TASK_CHECK(ReadRawClusters(&reader, segment.get(), &clusters));
  TASK_CHECK(!clusters.empty());

  const std::vector<RawCue> expected = DeriveExpectedCues(clusters, selected);
  TASK_CHECK(!expected.empty());

  const std::vector<RawCue> parser_cues = ReadParserCues(segment.get());
  TASK_CHECK(CuesEqual(parser_cues, expected));

  const mkvparser::Cues* const cues = segment->GetCues();
  TASK_CHECK(cues->m_element_start > 0);
  std::vector<RawCue> raw_cues;
  TASK_CHECK(ReadRawCues(&reader, cues->m_element_start, &raw_cues));
  TASK_CHECK(CuesEqual(raw_cues, expected));

  // Build a (cluster position, block number) -> payload label map from the
  // independent raw walk.
  std::map<std::pair<long long, long long>, unsigned char> label_by_block;
  for (size_t c = 0; c < clusters.size(); ++c) {
    const RawCluster& cluster = clusters[c];
    for (size_t b = 0; b < cluster.blocks.size(); ++b) {
      label_by_block[std::make_pair(cluster.cluster_pos,
                                    cluster.blocks[b].block_number)] =
          cluster.blocks[b].label;
    }
  }

  // Every Cue resolves through the raw walk to the claimed block and payload,
  // and through the parser to the same block (checked per concrete CuePoint,
  // not via Find, which deliberately returns the earliest tie).
  for (size_t i = 0; i < raw_cues.size(); ++i) {
    const RawCue& cue = raw_cues[i];
    const RawCluster* target_cluster = NULL;
    for (size_t c = 0; c < clusters.size(); ++c) {
      if (clusters[c].cluster_pos == cue.cluster_pos) {
        target_cluster = &clusters[c];
        break;
      }
    }
    TASK_CHECK(target_cluster != NULL);
    TASK_CHECK(cue.block >= 1 &&
               cue.block <=
                   static_cast<long long>(target_cluster->blocks.size()));
    const RawBlock& block =
        target_cluster->blocks[static_cast<size_t>(cue.block - 1)];
    TASK_CHECK(block.block_number == cue.block);
    TASK_CHECK(block.track == cue.track);
    TASK_CHECK(target_cluster->timecode + block.rel_timecode == cue.time);

    const std::map<std::pair<long long, long long>,
                   unsigned char>::const_iterator label_it =
        label_by_block.find(std::make_pair(cue.cluster_pos, cue.block));
    TASK_CHECK(label_it != label_by_block.end());
    const unsigned char expected_label = label_it->second;
    TASK_CHECK(expected_label == block.label);
  }

  // Every parser-visible CuePoint resolves through GetBlock to the same payload
  // the independent walk recorded for its position and block number.
  for (const mkvparser::CuePoint* cp = cues->GetFirst(); cp != NULL;
       cp = cues->GetNext(cp)) {
    for (unsigned t = 1; t <= 4; ++t) {
      const mkvparser::Track* const track =
          segment->GetTracks()->GetTrackByNumber(static_cast<long>(t));
      if (!track)
        continue;
      const mkvparser::CuePoint::TrackPosition* const tp = cp->Find(track);
      if (!tp)
        continue;
      const mkvparser::BlockEntry* const entry = cues->GetBlock(cp, tp);
      TASK_CHECK(entry != NULL && !entry->EOS());
      TASK_CHECK(entry->GetBlock()->GetTrackNumber() ==
                 static_cast<long long>(t));
      unsigned char payload[3] = {0};
      TASK_CHECK(entry->GetBlock()->GetFrameCount() == 1);
      TASK_CHECK(entry->GetBlock()->GetFrame(0).Read(&reader, payload) == 0);
      const std::map<std::pair<long long, long long>,
                     unsigned char>::const_iterator label_it =
          label_by_block.find(std::make_pair(tp->m_pos, tp->m_block));
      TASK_CHECK(label_it != label_by_block.end());
      TASK_CHECK(payload[0] == label_it->second);
    }
  }

  // The unselected track must never appear in any Cue.
  for (size_t i = 0; i < raw_cues.size(); ++i)
    TASK_CHECK(raw_cues[i].track !=
               static_cast<long long>(kUnselectedTrack));
}

std::vector<uint64_t> SelectedTracks() {
  const uint64_t selected[] = {kVideoTrack, kAudioTrackA, kAudioTrackB};
  return std::vector<uint64_t>(selected, selected + 3);
}

void ConfigureTracks(mkvmuxer::Segment* segment) {
  TASK_CHECK(segment->AddVideoTrack(16, 16, static_cast<int32_t>(kVideoTrack)) ==
             kVideoTrack);
  TASK_CHECK(segment->AddAudioTrack(48000, 1,
                                    static_cast<int32_t>(kAudioTrackA)) ==
             kAudioTrackA);
  TASK_CHECK(segment->AddAudioTrack(48000, 1,
                                    static_cast<int32_t>(kAudioTrackB)) ==
             kAudioTrackB);
  TASK_CHECK(segment->AddAudioTrack(24000, 1,
                                    static_cast<int32_t>(kUnselectedTrack)) ==
             kUnselectedTrack);
  segment->GetSegmentInfo()->set_timecode_scale(kTimecodeScale);
  const std::vector<uint64_t> selected = SelectedTracks();
  TASK_CHECK(segment->SetCuesTracks(selected.data(), selected.size()));
}

// Emits the shared scenario. With the 4ms scale it deterministically covers:
//  - cluster 0: non-key video blocks only for track 1 (no video Cue there);
//  - staged audio flushed into the old cluster when a video key forces a split;
//  - same-tick registration of different tracks in one CuePoint set;
//  - a track-2 Cue at the same scaled time in two different clusters (tie);
//  - a sparse track (3) missing from a middle cluster;
//  - a tail audio packet held in the staging queue until Finalize.
void EmitScenario(mkvmuxer::Segment* segment) {
  // Cluster 0: two non-key video frames and three staged audio blocks. The
  // video key at 8ms forces cluster 1 and flushes the staged audio here.
  PutFrame(*segment, kVideoTrack, 0 * kMs, false, 10);
  PutFrame(*segment, kAudioTrackA, 0 * kMs, true, 20);   // queued
  PutFrame(*segment, kAudioTrackB, 0 * kMs, true, 30);   // queued
  PutFrame(*segment, kUnselectedTrack, 0 * kMs, true, 40);  // queued
  PutFrame(*segment, kVideoTrack, 4 * kMs, false, 11);
  PutFrame(*segment, kVideoTrack, 8 * kMs, true, 12);    // key -> cluster 1

  // Cluster 1: key frame first, then a staged audio block flushed by a non-key
  // video frame (no new cluster), so track 2 registers here at scaled time 2.
  PutFrame(*segment, kAudioTrackA, 8 * kMs, true, 21);   // queued
  PutFrame(*segment, kVideoTrack, 8 * kMs, false, 13);   // flushes audio

  // Force cluster 2 while keeping the same 8ms cluster timecode. The next
  // audio block (9ms, scaled time 2) lands in cluster 2, creating a same-time
  // cross-cluster tie for track 2 against its cluster-1 point.
  segment->ForceNewClusterOnNextFrame();
  PutFrame(*segment, kVideoTrack, 8 * kMs, true, 14);    // key -> cluster 2
  PutFrame(*segment, kAudioTrackA, 9 * kMs, true, 22);   // queued
  PutFrame(*segment, kVideoTrack, 10 * kMs, false, 15);  // flushes audio

  // Track 3 is sparse: it is absent from cluster 1. This queued block is
  // flushed into the old cluster 2 when the next key forces cluster 3.
  PutFrame(*segment, kAudioTrackB, 10 * kMs, true, 31);  // queued
  PutFrame(*segment, kVideoTrack, 12 * kMs, true, 16);   // key -> cluster 3

  // Tail audio, held in the staging queue until Finalize drains it into the
  // final cluster.
  PutFrame(*segment, kAudioTrackB, 14 * kMs, true, 32);  // queued tail
}

void TestPrimaryFile() {
  mkvmuxer::MkvWriter writer;
  TASK_CHECK(writer.Open("primary.webm"));
  mkvmuxer::Segment segment;
  TASK_CHECK(segment.Init(&writer));
  ConfigureTracks(&segment);
  EmitScenario(&segment);
  TASK_CHECK(segment.Finalize());
  writer.Close();

  const std::vector<uint64_t> selected = SelectedTracks();
  VerifyMultiTrackFile("primary.webm", selected);

  // Targeted structural assertions about the intended scenario.
  mkvparser::MkvReader reader;
  std::unique_ptr<mkvparser::Segment> parsed(
      LoadParsedSegment("primary.webm", &reader));
  LoadAllCues(parsed.get());
  std::vector<RawCluster> clusters;
  TASK_CHECK(ReadRawClusters(&reader, parsed.get(), &clusters));
  const std::vector<RawCue> cues = DeriveExpectedCues(clusters, selected);
  TASK_CHECK(clusters.size() == 4);

  // Cluster 0 contains video blocks but no key frame: it must have no
  // track-1 Cue.
  bool cluster0_has_video = false;
  for (size_t b = 0; b < clusters[0].blocks.size(); ++b) {
    if (clusters[0].blocks[b].track ==
        static_cast<long long>(kVideoTrack))
      cluster0_has_video = true;
  }
  TASK_CHECK(cluster0_has_video);
  for (size_t i = 0; i < cues.size(); ++i) {
    TASK_CHECK(!(cues[i].cluster_pos == clusters[0].cluster_pos &&
                 cues[i].track == static_cast<long long>(kVideoTrack)));
  }

  // The sparse track 3 has no Cue in cluster 1.
  for (size_t i = 0; i < cues.size(); ++i) {
    TASK_CHECK(!(cues[i].cluster_pos == clusters[1].cluster_pos &&
                 cues[i].track == static_cast<long long>(kAudioTrackB)));
  }

  // Track 2 has two CuePoints with the same CueTime in different clusters:
  // the cross-cluster tie exercised by Cues::Find.
  int tie_count = 0;
  for (size_t i = 0; i < cues.size(); ++i) {
    if (cues[i].track != static_cast<long long>(kAudioTrackA))
      continue;
    for (size_t j = i + 1; j < cues.size(); ++j) {
      if (cues[j].track == cues[i].track && cues[j].time == cues[i].time &&
          cues[j].cluster_pos != cues[i].cluster_pos)
        ++tie_count;
    }
  }
  TASK_CHECK(tie_count == 1);

  // Different tracks register at the same tick (cluster 2).
  bool same_tick_multi_track = false;
  for (size_t i = 0; i < cues.size(); ++i) {
    for (size_t j = i + 1; j < cues.size(); ++j) {
      if (cues[i].time == cues[j].time &&
          cues[i].cluster_pos == cues[j].cluster_pos &&
          cues[i].track != cues[j].track)
        same_tick_multi_track = true;
    }
  }
  TASK_CHECK(same_tick_multi_track);
}

void TestCuesBeforeClusters() {
  // Drive CopyAndMoveCuesBeforeClusters through the real seek path with the
  // still-live muxing segment, then verify the relocated Cues still resolve to
  // the original packets.
  mkvmuxer::MkvWriter writer;
  TASK_CHECK(writer.Open("move_src.webm"));
  mkvmuxer::Segment segment;
  TASK_CHECK(segment.Init(&writer));
  ConfigureTracks(&segment);
  EmitScenario(&segment);
  TASK_CHECK(segment.Finalize());
  writer.Close();

  mkvparser::MkvReader reader;
  TASK_CHECK(reader.Open("move_src.webm") == 0);
  mkvmuxer::MkvWriter moved_writer;
  TASK_CHECK(moved_writer.Open("move_dst.webm"));
  TASK_CHECK(segment.CopyAndMoveCuesBeforeClusters(&reader, &moved_writer));
  reader.Close();
  moved_writer.Close();

  const std::vector<uint64_t> selected = SelectedTracks();
  VerifyMultiTrackFile("move_dst.webm", selected);
}

void TestFindSemantics() {
  mkvparser::MkvReader reader;
  std::unique_ptr<mkvparser::Segment> segment(
      LoadParsedSegment("primary.webm", &reader));
  LoadAllCues(segment.get());
  const mkvparser::Cues* const cues = segment->GetCues();
  const mkvparser::Tracks* const parser_tracks = segment->GetTracks();
  const mkvparser::Track* const t1 =
      parser_tracks->GetTrackByNumber(static_cast<long>(kVideoTrack));
  const mkvparser::Track* const t2 =
      parser_tracks->GetTrackByNumber(static_cast<long>(kAudioTrackA));
  const mkvparser::Track* const t3 =
      parser_tracks->GetTrackByNumber(static_cast<long>(kAudioTrackB));
  const mkvparser::Track* const t4 = parser_tracks->GetTrackByNumber(
      static_cast<long>(kUnselectedTrack));
  TASK_CHECK(t1 && t2 && t3 && t4);

  const mkvparser::CuePoint* cp = NULL;
  const mkvparser::CuePoint::TrackPosition* tp = NULL;

  // Negative time and a NULL track keep the historical rejection.
  TASK_CHECK(!cues->Find(-1, t1, cp, tp));
  TASK_CHECK(!cues->Find(0, NULL, cp, tp));

  // A request before the track's first point returns that first point. Track 1
  // has no Cue in cluster 0 (only non-key video) and first appears at 8ms, so
  // a t=0 query still resolves to its 8ms point.
  TASK_CHECK(cues->Find(0, t1, cp, tp));
  TASK_CHECK(cp->GetTime(segment.get()) == 8 * kMs);
  TASK_CHECK(tp->m_track == static_cast<long long>(kVideoTrack));

  // Track 3 is sparse: it has exactly two points, at 0ms and 8ms, even though
  // its final cluster contains two blocks (only the first registers).
  int track3_point_count = 0;
  for (const mkvparser::CuePoint* point = cues->GetFirst(); point != NULL;
       point = cues->GetNext(point)) {
    if (point->Find(t3) != NULL)
      ++track3_point_count;
  }
  TASK_CHECK(track3_point_count == 2);
  TASK_CHECK(cues->Find(0, t3, cp, tp));
  TASK_CHECK(cp->GetTime(segment.get()) == 0 * kMs);

  // The core predecessor fix. At 12ms the globally nearest Cue is a video
  // point (track 1 at 12ms). Track 3's own nearest predecessor is its 8ms
  // point; Find must return that instead of missing because the global point
  // belongs to another track.
  TASK_CHECK(cues->Find(12 * kMs, t3, cp, tp));
  TASK_CHECK(tp->m_track == static_cast<long long>(kAudioTrackB));
  TASK_CHECK(cp->GetTime(segment.get()) == 8 * kMs);
  // Track 3 has no point past 8ms, so a much later query still clamps to it.
  TASK_CHECK(cues->Find(20 * kMs, t3, cp, tp));
  TASK_CHECK(cp->GetTime(segment.get()) == 8 * kMs);

  // Equal scaled-time tie for track 2 (one CuePoint in cluster 1 and another in
  // cluster 2, both at 8ms): the earlier CuePoint in the file must win.
  TASK_CHECK(cues->Find(8 * kMs, t2, cp, tp));
  const mkvparser::CuePoint* tie_cp = cp;
  const mkvparser::CuePoint::TrackPosition* tie_tp = tp;
  TASK_CHECK(tie_tp->m_track == static_cast<long long>(kAudioTrackA));
  TASK_CHECK(tie_cp->GetTime(segment.get()) == 8 * kMs);
  bool found_later_tie = false;
  for (const mkvparser::CuePoint* point = cues->GetFirst(); point != NULL;
       point = cues->GetNext(point)) {
    const mkvparser::CuePoint::TrackPosition* const other = point->Find(t2);
    if (other && point != tie_cp &&
        point->GetTime(segment.get()) == tie_cp->GetTime(segment.get())) {
      found_later_tie = true;
      TASK_CHECK(tie_tp->m_pos < other->m_pos);
    }
  }
  TASK_CHECK(found_later_tie);

  // A track with no point at all fails; a selected track still succeeds.
  TASK_CHECK(!cues->Find(0, t4, cp, tp));
  TASK_CHECK(cues->Find(0, t1, cp, tp));
}

void TestConfigurationRejections() {
  // Null / empty / unknown / duplicate arguments leave configuration intact.
  {
    mkvmuxer::MkvWriter writer;
    TASK_CHECK(writer.Open("cfg_invalid.webm"));
    mkvmuxer::Segment segment;
    TASK_CHECK(segment.Init(&writer));
    TASK_CHECK(segment.AddVideoTrack(16, 16, 1) == 1);
    TASK_CHECK(segment.AddAudioTrack(48000, 1, 2) == 2);

    TASK_CHECK(!segment.SetCuesTracks(NULL, 2));
    const uint64_t empty[] = {1};
    TASK_CHECK(!segment.SetCuesTracks(empty, 0));
    const uint64_t unknown[] = {1, 7};
    TASK_CHECK(!segment.SetCuesTracks(unknown, 2));
    const uint64_t duplicate[] = {1, 1};
    TASK_CHECK(!segment.SetCuesTracks(duplicate, 2));

    // Failed calls did not enable a mode: a later valid call still works.
    const uint64_t valid[] = {1, 2};
    TASK_CHECK(segment.SetCuesTracks(valid, 2));
    writer.Close();
  }

  // Configuration after the header has been written is rejected.
  {
    mkvmuxer::MkvWriter writer;
    TASK_CHECK(writer.Open("cfg_late.webm"));
    mkvmuxer::Segment segment;
    TASK_CHECK(segment.Init(&writer));
    TASK_CHECK(segment.AddVideoTrack(16, 16, 1) == 1);
    unsigned char bytes[3] = {1, 0, 0};
    TASK_CHECK(segment.AddFrame(bytes, sizeof(bytes), 1, 0, true));
    const uint64_t tracks[] = {1};
    TASK_CHECK(!segment.SetCuesTracks(tracks, 1));
    TASK_CHECK(segment.Finalize());
    writer.Close();
  }

  // Non-seekable writer, kLive mode, chunking and accurate durations are all
  // rejected before header time.
  {
    NonSeekableWriter non_seekable;
    mkvmuxer::Segment segment;
    TASK_CHECK(segment.Init(&non_seekable));
    TASK_CHECK(segment.AddVideoTrack(16, 16, 1) == 1);
    const uint64_t tracks[] = {1};
    TASK_CHECK(!segment.SetCuesTracks(tracks, 1));
  }
  {
    mkvmuxer::MkvWriter writer;
    TASK_CHECK(writer.Open("cfg_live.webm"));
    mkvmuxer::Segment segment;
    TASK_CHECK(segment.Init(&writer));
    segment.set_mode(mkvmuxer::Segment::kLive);
    TASK_CHECK(segment.AddVideoTrack(16, 16, 1) == 1);
    const uint64_t tracks[] = {1};
    TASK_CHECK(!segment.SetCuesTracks(tracks, 1));
    writer.Close();
  }
  {
    mkvmuxer::MkvWriter writer;
    TASK_CHECK(writer.Open("cfg_chunk.webm"));
    mkvmuxer::Segment segment;
    TASK_CHECK(segment.Init(&writer));
    TASK_CHECK(segment.AddVideoTrack(16, 16, 1) == 1);
    TASK_CHECK(segment.SetChunking(true, "cfg_chunk_base"));
    const uint64_t tracks[] = {1};
    TASK_CHECK(!segment.SetCuesTracks(tracks, 1));
    writer.Close();
  }
  {
    mkvmuxer::MkvWriter writer;
    TASK_CHECK(writer.Open("cfg_accurate.webm"));
    mkvmuxer::Segment segment;
    TASK_CHECK(segment.Init(&writer));
    TASK_CHECK(segment.AddVideoTrack(16, 16, 1) == 1);
    segment.AccurateClusterDuration(true);
    const uint64_t tracks[] = {1};
    TASK_CHECK(!segment.SetCuesTracks(tracks, 1));
    writer.Close();
  }

  // Reverse ordering: an incompatible option enabled after SetCuesTracks is
  // refused, and the header write itself rejects the surviving combination.
  {
    mkvmuxer::MkvWriter writer;
    TASK_CHECK(writer.Open("cfg_reverse.webm"));
    mkvmuxer::Segment segment;
    TASK_CHECK(segment.Init(&writer));
    TASK_CHECK(segment.AddVideoTrack(16, 16, 1) == 1);
    TASK_CHECK(segment.AddAudioTrack(48000, 1, 2) == 2);
    const uint64_t tracks[] = {1, 2};
    TASK_CHECK(segment.SetCuesTracks(tracks, 2));
    TASK_CHECK(!segment.SetChunking(true, "cfg_reverse_base"));
    segment.AccurateClusterDuration(true);
    unsigned char bytes[3] = {1, 0, 0};
    TASK_CHECK(!segment.AddFrame(bytes, sizeof(bytes), 1, 0, true));
    writer.Close();
  }

  // CuesTrack() switches back to the default single-track mode.
  {
    mkvmuxer::MkvWriter writer;
    TASK_CHECK(writer.Open("cfg_single.webm"));
    mkvmuxer::Segment segment;
    TASK_CHECK(segment.Init(&writer));
    TASK_CHECK(segment.AddVideoTrack(16, 16, 1) == 1);
    TASK_CHECK(segment.AddAudioTrack(48000, 1, 2) == 2);
    const uint64_t tracks[] = {1, 2};
    TASK_CHECK(segment.SetCuesTracks(tracks, 2));
    TASK_CHECK(segment.CuesTrack(2));

    unsigned char v[] = {1, 0, 0};
    unsigned char a[] = {2, 0, 0};
    TASK_CHECK(segment.AddFrame(v, sizeof(v), 1, 0, true));
    TASK_CHECK(segment.AddFrame(a, sizeof(a), 2, 1 * kMs, true));
    TASK_CHECK(segment.Finalize());
    writer.Close();

    mkvparser::MkvReader reader;
    std::unique_ptr<mkvparser::Segment> parsed(
        LoadParsedSegment("cfg_single.webm", &reader));
    LoadAllCues(parsed.get());
    const mkvparser::Cues* const cues = parsed->GetCues();
    for (const mkvparser::CuePoint* cp = cues->GetFirst(); cp != NULL;
         cp = cues->GetNext(cp)) {
      TASK_CHECK(cp->Find(parsed->GetTracks()->GetTrackByNumber(1)) == NULL);
      TASK_CHECK(cp->Find(parsed->GetTracks()->GetTrackByNumber(2)) != NULL);
    }
  }

  // OutputCues(false) keeps automatic indexing off even in multi-track mode.
  {
    mkvmuxer::MkvWriter writer;
    TASK_CHECK(writer.Open("cfg_nocues.webm"));
    mkvmuxer::Segment segment;
    TASK_CHECK(segment.Init(&writer));
    TASK_CHECK(segment.AddVideoTrack(16, 16, 1) == 1);
    TASK_CHECK(segment.AddAudioTrack(48000, 1, 2) == 2);
    const uint64_t tracks[] = {1, 2};
    TASK_CHECK(segment.SetCuesTracks(tracks, 2));
    segment.OutputCues(false);
    unsigned char v[] = {1, 0, 0};
    TASK_CHECK(segment.AddFrame(v, sizeof(v), 1, 0, true));
    TASK_CHECK(segment.Finalize());
    writer.Close();

    mkvparser::MkvReader reader;
    std::unique_ptr<mkvparser::Segment> parsed(
        LoadParsedSegment("cfg_nocues.webm", &reader));
    TASK_CHECK(parsed->GetCues() == NULL);
  }

  // AccurateClusterDuration keeps its existing contract in single-track mode.
  {
    mkvmuxer::MkvWriter writer;
    TASK_CHECK(writer.Open("cfg_accurate_single.webm"));
    mkvmuxer::Segment segment;
    TASK_CHECK(segment.Init(&writer));
    segment.AccurateClusterDuration(true);
    TASK_CHECK(segment.AddVideoTrack(16, 16, 1) == 1);
    TASK_CHECK(segment.AddAudioTrack(48000, 1, 2) == 2);
    unsigned char v[] = {1, 0, 0};
    TASK_CHECK(segment.AddFrame(v, sizeof(v), 1, 0, true));
    TASK_CHECK(segment.AddFrame(v, sizeof(v), 1, 10 * kMs, true));
    TASK_CHECK(segment.Finalize());
    writer.Close();

    mkvparser::MkvReader reader;
    std::unique_ptr<mkvparser::Segment> parsed(
        LoadParsedSegment("cfg_accurate_single.webm", &reader));
    TASK_CHECK(parsed->GetFirst() != NULL);
  }
}

void TestWriteFailures() {
  // Failure on the first block: AddFrame fails and no Cue is registered.
  {
    FailingBlockWriter writer;
    mkvmuxer::Segment segment;
    TASK_CHECK(segment.Init(&writer));
    TASK_CHECK(segment.AddVideoTrack(16, 16, 1) == 1);
    TASK_CHECK(segment.AddAudioTrack(48000, 1, 2) == 2);
    const uint64_t tracks[] = {1, 2};
    TASK_CHECK(segment.SetCuesTracks(tracks, 2));
    writer.ArmFailureOnBlock(1);
    unsigned char bytes[3] = {1, 0, 0};
    TASK_CHECK(!segment.AddFrame(bytes, sizeof(bytes), 1, 0, true));
    TASK_CHECK(segment.GetCues()->cue_entries_size() == 0);
  }

  // Blocks succeed first, then a write fails while Finalize drains queued
  // audio. Finalize must fail and every surviving Cue must reference a block
  // that was actually written (never the failed one).
  {
    FailingBlockWriter writer;
    mkvmuxer::Segment segment;
    TASK_CHECK(segment.Init(&writer));
    TASK_CHECK(segment.AddVideoTrack(16, 16, 1) == 1);
    TASK_CHECK(segment.AddAudioTrack(48000, 1, 2) == 2);
    const uint64_t tracks[] = {1, 2};
    TASK_CHECK(segment.SetCuesTracks(tracks, 2));

    unsigned char v[] = {1, 0, 0};
    TASK_CHECK(segment.AddFrame(v, sizeof(v), 1, 0, true));  // block 1.
    // Audio is held back; arm a failure on the first block drained after this
    // point, which is the queued audio block.
    writer.ArmFailureOnBlock(1);
    unsigned char a[] = {2, 0, 0};
    TASK_CHECK(segment.AddFrame(a, sizeof(a), 2, 1 * kMs, true));
    TASK_CHECK(!segment.Finalize());

    const mkvmuxer::Cues* const cues = segment.GetCues();
    // The successfully written video block registered exactly one Cue; the
    // failed audio block produced none.
    TASK_CHECK(cues->cue_entries_size() == 1);
    for (int32_t i = 0; i < cues->cue_entries_size(); ++i) {
      const mkvmuxer::CuePoint* const cue = cues->GetCueByIndex(i);
      TASK_CHECK(cue != NULL);
      TASK_CHECK(cue->block_number() == 1);
    }
  }
}

void TestDefaultSingleTrackMode() {
  mkvmuxer::MkvWriter writer;
  TASK_CHECK(writer.Open("default_single.webm"));
  mkvmuxer::Segment segment;
  TASK_CHECK(segment.Init(&writer));
  TASK_CHECK(segment.AddVideoTrack(16, 16, 1) == 1);
  TASK_CHECK(segment.AddAudioTrack(48000, 1, 2) == 2);

  unsigned char v[] = {1, 0, 0};
  unsigned char a[] = {2, 0, 0};
  TASK_CHECK(segment.AddFrame(v, sizeof(v), 1, 0, true));
  TASK_CHECK(segment.AddFrame(a, sizeof(a), 2, 1 * kMs, true));
  segment.ForceNewClusterOnNextFrame();
  TASK_CHECK(segment.AddFrame(a, sizeof(a), 2, 2 * kMs, true));
  TASK_CHECK(segment.AddFrame(v, sizeof(v), 1, 3 * kMs, true));
  TASK_CHECK(segment.Finalize());
  writer.Close();

  mkvparser::MkvReader reader;
  std::unique_ptr<mkvparser::Segment> parsed(
      LoadParsedSegment("default_single.webm", &reader));
  LoadAllCues(parsed.get());
  const mkvparser::Cues* const cues = parsed->GetCues();
  TASK_CHECK(cues != NULL);
  // Default indexing follows the video track only.
  for (const mkvparser::CuePoint* cp = cues->GetFirst(); cp != NULL;
       cp = cues->GetNext(cp)) {
    TASK_CHECK(cp->Find(parsed->GetTracks()->GetTrackByNumber(1)) != NULL);
    TASK_CHECK(cp->Find(parsed->GetTracks()->GetTrackByNumber(2)) == NULL);
  }

  // The improved per-track Find works on single-track files too.
  const mkvparser::CuePoint* cp = NULL;
  const mkvparser::CuePoint::TrackPosition* tp = NULL;
  TASK_CHECK(cues->Find(0, parsed->GetTracks()->GetTrackByNumber(1), cp, tp));
  TASK_CHECK(tp->m_track == 1);
}

}  // namespace

void task_cases(void) {
  TestPrimaryFile();
  TestCuesBeforeClusters();
  TestFindSemantics();
  TestConfigurationRejections();
  TestWriteFailures();
  TestDefaultSingleTrackMode();
}
