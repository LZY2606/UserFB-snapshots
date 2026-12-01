// Copyright (c) 2026 The WebM project authors. All Rights Reserved.
//
// Use of this source code is governed by a BSD-style license
// that can be found in the LICENSE file in the root of the source
// tree. An additional intellectual property rights grant can be found
// in the file PATENTS.  All contributing project authors may
// be found in the AUTHORS file in the root of the source tree.

// Tests for mkvmuxer::Segment::InitAppend(): reopening a finalized WebM file
// and appending frames to the same Segment without remuxing the old payloads.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "mkvmuxer/mkvmuxer.h"
#include "mkvparser/mkvparser.h"
#include "task_support/check.h"

// TASK_CHECK() returns 1, which only matches the int case functions. Helpers
// that return a vector use VCHECK for an empty-vector failure sentinel.
#define VCHECK(x)                  \
  do {                             \
    if (!(x))                      \
      return std::vector<byte>();  \
  } while (0)

namespace {

typedef unsigned char byte;

// --------------------------------------------------------------------------
// In-memory writer/reader.
// --------------------------------------------------------------------------

class MemoryWriter : public mkvmuxer::IMkvWriter {
 public:
  MemoryWriter() {}
  explicit MemoryWriter(const std::vector<byte>& initial)
      : bytes_(initial), pos_(static_cast<int64_t>(initial.size())) {}

  mkvmuxer::int32 Write(const void* data, mkvmuxer::uint32 size) override {
    if (fail_writes_)
      return -1;
    if (writes_before_fail_ >= 0) {
      if (writes_before_fail_ == 0)
        return -1;
      --writes_before_fail_;
    }
    if (pos_ < 0)
      return -1;
    const size_t need = static_cast<size_t>(pos_) + size;
    if (need > bytes_.size())
      bytes_.resize(need);
    std::memcpy(bytes_.data() + pos_, data, size);
    pos_ += size;
    return 0;
  }
  mkvmuxer::int64 Position() const override {
    return position_fails_ ? -1 : pos_;
  }
  mkvmuxer::int32 Position(mkvmuxer::int64 pos) override {
    if (pos < 0)
      return -1;
    pos_ = pos;
    if (static_cast<size_t>(pos) > bytes_.size())
      bytes_.resize(static_cast<size_t>(pos));
    return 0;
  }
  bool Seekable() const override { return seekable_; }
  void ElementStartNotify(mkvmuxer::uint64, mkvmuxer::int64) override {}

  std::vector<byte> bytes_;
  bool seekable_ = true;
  bool fail_writes_ = false;
  bool position_fails_ = false;
  int writes_before_fail_ = -1;

 private:
  mkvmuxer::int64 pos_ = 0;
};

class MemoryReader : public mkvparser::IMkvReader {
 public:
  explicit MemoryReader(const std::vector<byte>& bytes) : bytes_(bytes) {}
  int Read(long long pos, long len, unsigned char* out) override {
    if (pos < 0 || len < 0 ||
        static_cast<unsigned long long>(pos) > bytes_.size() ||
        static_cast<unsigned long long>(len) > bytes_.size() - pos) {
      return -1;
    }
    if (out != NULL && len > 0)
      std::memcpy(out, bytes_.data() + pos, len);
    return 0;
  }
  int Length(long long* total, long long* available) override {
    *total = *available = static_cast<long long>(bytes_.size());
    return 0;
  }

 protected:
  const std::vector<byte>& bytes_;
};

// Reader that fails every call: used to exercise read failures during
// InitAppend().
class FailingReader : public mkvparser::IMkvReader {
 public:
  int Read(long long, long, unsigned char*) override { return -1; }
  int Length(long long* total, long long* available) override {
    *total = *available = -1;
    return -1;
  }
};

// unique_ptr deleter for IMkvReader, whose destructor is protected. All
// owned readers are MemoryReader instances in these tests.
struct ReaderDeleter {
  void operator()(mkvparser::IMkvReader* r) const {
    delete static_cast<MemoryReader*>(r);
  }
};

// Reader that forbids reads intersecting known frame payload ranges. Any
// attempted payload read is recorded so the test can prove InitAppend() never
// touches compressed frame data.
class NoPayloadReader : public mkvparser::IMkvReader {
 public:
  NoPayloadReader(const std::vector<byte>& bytes,
                  const std::set<std::pair<long long, long long> >& payloads)
      : bytes_(bytes), payloads_(payloads) {}

  int Read(long long pos, long len, unsigned char* out) override {
    const long long begin = pos;
    const long long end = pos + len;
    for (std::set<std::pair<long long, long long> >::const_iterator it =
             payloads_.begin();
         it != payloads_.end(); ++it) {
      if (begin < it->second && end > it->first) {
        violation_ = true;
        return -1;
      }
    }
    if (pos < 0 || len < 0 ||
        static_cast<unsigned long long>(end) > bytes_.size()) {
      return -1;
    }
    if (out != NULL && len > 0)
      std::memcpy(out, bytes_.data() + pos, len);
    return 0;
  }
  int Length(long long* total, long long* available) override {
    *total = *available = static_cast<long long>(bytes_.size());
    return 0;
  }
  bool violation() const { return violation_; }

 private:
  const std::vector<byte>& bytes_;
  const std::set<std::pair<long long, long long> >& payloads_;
  bool violation_ = false;
};

// --------------------------------------------------------------------------
// Minimal independent EBML delimiter parser (does not use mkvparser), used to
// verify on-disk layout and to locate frame payload ranges.
// --------------------------------------------------------------------------

struct EbmlElement {
  long long id;
  long long start;    // absolute position of the ID
  long long size;     // payload size, -1 for unknown size
  long long payload;  // absolute position of the payload
  long long TotalSize() const { return payload - start + (size < 0 ? 0 : size); }
};

bool VarIntLength(const std::vector<byte>& b, long long pos, int* len,
                  bool is_size) {
  if (pos < 0 || pos >= static_cast<long long>(b.size()))
    return false;
  const unsigned char first = b[static_cast<size_t>(pos)];
  if (first == 0)
    return false;
  int n = 1;
  unsigned char mask = 0x80;
  while (!(first & mask)) {
    mask = static_cast<unsigned char>(mask >> 1);
    ++n;
    if (n > (is_size ? 8 : 4))
      return false;
  }
  if (pos + n > static_cast<long long>(b.size()))
    return false;
  *len = n;
  return true;
}

bool ReadElement(const std::vector<byte>& b, long long pos, long long limit,
                 EbmlElement* el) {
  int id_len = 0;
  if (!VarIntLength(b, pos, &id_len, false) || id_len > 4)
    return false;
  long long id = 0;
  for (int i = 0; i < id_len; ++i)
    id = (id << 8) | b[static_cast<size_t>(pos + i)];

  const long long size_pos = pos + id_len;
  int size_len = 0;
  if (!VarIntLength(b, size_pos, &size_len, true))
    return false;
  long long raw = 0;
  for (int i = 0; i < size_len; ++i)
    raw = (raw << 8) | b[static_cast<size_t>(size_pos + i)];
  const long long unknown = (1LL << (7 * size_len)) - 1;
  // The leading marker bit must be cleared to obtain the numeric value.
  long long size = raw & unknown;
  if (raw == unknown)
    size = -1;

  const long long payload = size_pos + size_len;
  if (size >= 0 && payload + size > limit)
    return false;
  el->id = id;
  el->start = pos;
  el->size = size;
  el->payload = payload;
  return true;
}

uint64_t ReadUIntBytes(const std::vector<byte>& b, long long pos, int len) {
  uint64_t v = 0;
  for (int i = 0; i < len; ++i)
    v = (v << 8) | b[static_cast<size_t>(pos + i)];
  return v;
}

struct SegmentLayout {
  EbmlElement segment;
  long long payload_start;
  long long payload_stop;
  std::vector<EbmlElement> level1;
};

bool ParseLayout(const std::vector<byte>& b, SegmentLayout* layout) {
  long long pos = 0;
  EbmlElement ebml;
  if (!ReadElement(b, pos, static_cast<long long>(b.size()), &ebml) ||
      ebml.id != 0x1A45DFA3) {
    return false;
  }
  pos = ebml.payload + ebml.size;
  if (!ReadElement(b, pos, static_cast<long long>(b.size()),
                   &layout->segment) ||
      layout->segment.id != 0x18538067 || layout->segment.size < 0) {
    return false;
  }
  layout->payload_start = layout->segment.payload;
  layout->payload_stop = layout->segment.payload + layout->segment.size;
  long long scan = layout->payload_start;
  while (scan < layout->payload_stop) {
    EbmlElement el;
    if (!ReadElement(b, scan, layout->payload_stop, &el) || el.size < 0)
      return false;
    layout->level1.push_back(el);
    scan = el.payload + el.size;
  }
  return scan == static_cast<long long>(b.size());
}

const EbmlElement* FindLevel1(const SegmentLayout& layout, long long id) {
  for (size_t i = 0; i < layout.level1.size(); ++i) {
    if (layout.level1[i].id == id)
      return &layout.level1[i];
  }
  return NULL;
}

// Collects absolute [start, end) byte ranges of every frame payload by
// walking cluster/block headers (no lacing allowed).
bool CollectFramePayloadRanges(
    const std::vector<byte>& b, const SegmentLayout& layout,
    std::set<std::pair<long long, long long> >* ranges) {
  for (size_t i = 0; i < layout.level1.size(); ++i) {
    const EbmlElement& cluster = layout.level1[i];
    if (cluster.id != 0x1F43B675)
      continue;
    long long pos = cluster.payload;
    const long long stop = cluster.payload + cluster.size;
    while (pos < stop) {
      EbmlElement el;
      if (!ReadElement(b, pos, stop, &el))
        return false;
      if (el.id == 0xA3) {  // SimpleBlock
        int track_len = 0;
        if (!VarIntLength(b, el.payload, &track_len, true))
          return false;
        const long long flags_pos = el.payload + track_len + 2;
        const byte flags = b[static_cast<size_t>(flags_pos)];
        if (flags & 0x06)
          return false;  // lacing not supported in these fixtures
        const long long data_start = flags_pos + 1;
        ranges->insert(std::make_pair(data_start, el.payload + el.size));
      } else if (el.id == 0xA0) {  // BlockGroup
        long long gp = el.payload;
        const long long gstop = el.payload + el.size;
        while (gp < gstop) {
          EbmlElement child;
          if (!ReadElement(b, gp, gstop, &child))
            return false;
          if (child.id == 0xA1) {  // Block
            int track_len = 0;
            if (!VarIntLength(b, child.payload, &track_len, true))
              return false;
            const long long flags_pos = child.payload + track_len + 2;
            const byte flags = b[static_cast<size_t>(flags_pos)];
            if (flags & 0x06)
              return false;
            const long long data_start = flags_pos + 1;
            ranges->insert(
                std::make_pair(data_start, child.payload + child.size));
          }
          gp = child.payload + child.size;
        }
      }
      pos = el.payload + el.size;
    }
  }
  return !ranges->empty();
}

// --------------------------------------------------------------------------
// mkvparser helpers.
// --------------------------------------------------------------------------

struct CueRecord {
  long long timecode;
  long long track;
  long long cluster_pos;
  long long block_number;
};

bool ParseWithMkvparser(const std::vector<byte>& bytes,
                        std::unique_ptr<mkvparser::Segment>* out) {
  std::unique_ptr<MemoryReader> reader(new MemoryReader(bytes));
  mkvparser::EBMLHeader header;
  long long pos = 0;
  if (header.Parse(reader.get(), pos) != 0)
    return false;
  mkvparser::Segment* raw = NULL;
  if (mkvparser::Segment::CreateInstance(reader.get(), pos, raw) != 0)
    return false;
  out->reset(raw);
  if ((*out)->Load() != 0)
    return false;
  // Keep the reader alive by leaking it into the segment lifetime: the parser
  // only accesses it through a pointer, so retain ownership here.
  reader.release();
  return true;
}

bool CollectCues(const mkvparser::Segment* segment,
                 mkvparser::IMkvReader* reader, long long track,
                 std::vector<CueRecord>* records) {
  const mkvparser::Cues* cues = segment->GetCues();
  if (cues == NULL)
    return false;
  long long cues_off = 0;
  const mkvparser::SeekHead* head = segment->GetSeekHead();
  if (head == NULL)
    return false;
  for (int i = 0; i < head->GetCount(); ++i) {
    const mkvparser::SeekHead::Entry* e = head->GetEntry(i);
    if (e->id == 0x1C53BB6B)
      cues_off = e->pos;
  }
  long long parse_pos = 0;
  long parse_len = 0;
  if (const_cast<mkvparser::Segment*>(segment)->ParseCues(
          cues_off, parse_pos, parse_len) != 0) {
    return false;
  }
  const mkvparser::Track* t = segment->GetTracks()->GetTrackByNumber(
      static_cast<long>(track));
  if (t == NULL)
    return false;
  // ParseCues only pre-creates the Cues object; cue points are loaded lazily.
  while (cues->LoadCuePoint()) {
  }
  // Walk cue points in order.
  const mkvparser::CuePoint* point = cues->GetFirst();
  while (point != NULL) {
    const mkvparser::CuePoint::TrackPosition* tp = point->Find(t);
    if (tp == NULL)
      return false;
    CueRecord rec;
    rec.timecode = point->GetTimeCode();
    rec.track = tp->m_track;
    rec.cluster_pos = tp->m_pos;
    rec.block_number = tp->m_block;
    records->push_back(rec);
    point = cues->GetNext(point);
  }
  (void)reader;
  return !records->empty();
}

long long MaxBlockTimeNs(const mkvparser::Segment* segment) {
  long long max_ns = -1;
  // GetNext() is non-const even though it only mutates internal parse state.
  mkvparser::Segment* mutable_segment =
      const_cast<mkvparser::Segment*>(segment);
  const mkvparser::Cluster* cluster = mutable_segment->GetFirst();
  while (cluster != NULL && !cluster->EOS()) {
    const mkvparser::BlockEntry* entry = NULL;
    if (cluster->GetFirst(entry) != 0)
      return -1;
    while (entry != NULL && !entry->EOS()) {
      const long long t = entry->GetBlock()->GetTime(cluster);
      if (t > max_ns)
        max_ns = t;
      const mkvparser::BlockEntry* next = NULL;
      if (cluster->GetNext(entry, next) != 0)
        return -1;
      entry = next;
    }
    cluster = mutable_segment->GetNext(cluster);
  }
  return max_ns;
}

int CountClusters(const mkvparser::Segment* segment) {
  int n = 0;
  mkvparser::Segment* mutable_segment =
      const_cast<mkvparser::Segment*>(segment);
  const mkvparser::Cluster* cluster = mutable_segment->GetFirst();
  while (cluster != NULL && !cluster->EOS()) {
    ++n;
    cluster = mutable_segment->GetNext(cluster);
  }
  return n;
}

// Reads the float Duration (scaled, timecode units) from the Info element.
double ReadDurationScaled(const std::vector<byte>& b,
                          const SegmentLayout& layout) {
  const EbmlElement* info = FindLevel1(layout, 0x1549A966);
  if (info == NULL)
    return -1.0;
  long long pos = info->payload;
  const long long stop = info->payload + info->size;
  while (pos < stop) {
    EbmlElement el;
    if (!ReadElement(b, pos, stop, &el))
      return -1.0;
    if (el.id == 0x4489) {  // Duration
      if (el.size != 4)
        return -1.0;
      uint32_t bits = static_cast<uint32_t>(
          ReadUIntBytes(b, el.payload, 4));
      float f;
      std::memcpy(&f, &bits, sizeof(f));
      return static_cast<double>(f);
    }
    pos = el.payload + el.size;
  }
  return -1.0;
}

uint64_t ReadTimecodeScale(const std::vector<byte>& b,
                           const SegmentLayout& layout) {
  const EbmlElement* info = FindLevel1(layout, 0x1549A966);
  long long pos = info->payload;
  const long long stop = info->payload + info->size;
  while (pos < stop) {
    EbmlElement el;
    if (!ReadElement(b, pos, stop, &el))
      return 0;
    if (el.id == 0x2AD7B1)  // TimecodeScale
      return ReadUIntBytes(b, el.payload, static_cast<int>(el.size));
    pos = el.payload + el.size;
  }
  return 0;
}

// --------------------------------------------------------------------------
// Fixture construction.
// --------------------------------------------------------------------------

struct FixtureConfig {
  uint64_t timecode_scale = 1000;
  bool include_audio = true;
  bool output_cues = true;
  bool use_vp8 = false;
  bool use_vorbis = false;
  int video_frames = 6;
};

std::vector<byte> MakeFrame(byte tag, int round, int index, size_t len) {
  std::vector<byte> data(len);
  for (size_t i = 0; i < len; ++i)
    data[i] = static_cast<byte>(tag + static_cast<byte>((i + index) & 0x0F));
  data[0] = tag;
  if (len > 1)
    data[1] = static_cast<byte>(round);
  if (len > 2)
    data[2] = static_cast<byte>(index);
  return data;
}

// Builds a finalized AV (or video-only) WebM using the ordinary public muxer
// API.
std::vector<byte> BuildInitialRecording(const FixtureConfig& cfg) {
  MemoryWriter writer;
  mkvmuxer::Segment segment;
  VCHECK(segment.Init(&writer));
  segment.SetChunking(false, NULL);
  segment.GetSegmentInfo()->set_timecode_scale(cfg.timecode_scale);
  segment.OutputCues(cfg.output_cues);

  const uint64_t video_track = segment.AddVideoTrack(32, 24, 1);
  VCHECK(video_track == 1);
  mkvmuxer::Track* video = segment.GetTrackByNumber(1);
  VCHECK(video != NULL);
  video->set_uid(0x1111111111111111ULL);
  video->set_codec_id(cfg.use_vp8 ? mkvmuxer::Tracks::kVp8CodecId
                                  : mkvmuxer::Tracks::kVp9CodecId);
  video->set_default_duration(40000000ULL);
  static const byte kVideoPrivate[] = {0x01, 0x02, 0x03, 0x04};
  VCHECK(video->SetCodecPrivate(kVideoPrivate,
                                    sizeof(kVideoPrivate)));

  uint64_t audio_track = 0;
  if (cfg.include_audio) {
    audio_track = segment.AddAudioTrack(48000, 2, 2);
    VCHECK(audio_track == 2);
    mkvmuxer::Track* audio = segment.GetTrackByNumber(2);
    VCHECK(audio != NULL);
    audio->set_uid(0x2222222222222222ULL);
    audio->set_codec_id(cfg.use_vorbis
                            ? mkvmuxer::Tracks::kVorbisCodecId
                            : mkvmuxer::Tracks::kOpusCodecId);
    audio->set_default_duration(20000000ULL);
    if (!cfg.use_vorbis) {
      audio->set_codec_delay(6500000ULL);
      audio->set_seek_pre_roll(80000000ULL);
    }
    static const byte kOpusHead[] = {0x4F, 0x70, 0x75, 0x73, 0x48,
                                     0x65, 0x61, 0x64, 0x00};
    VCHECK(audio->SetCodecPrivate(kOpusHead, sizeof(kOpusHead)));
  }
  segment.CuesTrack(video_track);

  // Interleave video (every 40ms, key every other frame) with audio (every
  // 20ms). Some frames carry a duration so the file contains BlockGroups.
  for (int i = 0; i < cfg.video_frames; ++i) {
    const uint64_t v_ts = static_cast<uint64_t>(i) * 40000000ULL;
    mkvmuxer::Frame vf;
    std::vector<byte> vb = MakeFrame(0x70, 0, i, 12 + i);
    VCHECK(vf.Init(vb.data(), vb.size()));
    vf.set_track_number(1);
    vf.set_timestamp(v_ts);
    vf.set_is_key((i % 2) == 0);
    vf.set_duration(40000000ULL);
    VCHECK(segment.AddGenericFrame(&vf));

    if (cfg.include_audio) {
      const uint64_t a_ts = v_ts + 10000000ULL;
      mkvmuxer::Frame af;
      std::vector<byte> ab = MakeFrame(0x60, 0, i, 8);
      VCHECK(af.Init(ab.data(), ab.size()));
      af.set_track_number(2);
      af.set_timestamp(a_ts);
      af.set_is_key(true);
      af.set_duration(20000000ULL);
      VCHECK(segment.AddGenericFrame(&af));
    }
  }
  VCHECK(segment.Finalize());
  return writer.bytes_;
}

// Appends one round of recognizable frames continuing the timeline. All
// frames carry a positive duration; the first is a video keyframe.
bool AppendRound(mkvmuxer::Segment* segment, int round,
                 uint64_t first_video_ts, bool with_audio, int frames) {
  for (int i = 0; i < frames; ++i) {
    const uint64_t v_ts = first_video_ts + static_cast<uint64_t>(i) * 40000000ULL;
    mkvmuxer::Frame vf;
    std::vector<byte> vb = MakeFrame(0x80, round, i, 14 + i);
    if (!vf.Init(vb.data(), vb.size()))
      return false;
    vf.set_track_number(1);
    vf.set_timestamp(v_ts);
    vf.set_is_key(i == 0);
    vf.set_duration(40000000ULL);
    if (!segment->AddGenericFrame(&vf))
      return false;

    if (with_audio) {
      const uint64_t a_ts = v_ts + 10000000ULL;
      mkvmuxer::Frame af;
      std::vector<byte> ab = MakeFrame(0x68, round, i, 9);
      if (!af.Init(ab.data(), ab.size()))
        return false;
      af.set_track_number(2);
      af.set_timestamp(a_ts);
      af.set_is_key(true);
      af.set_duration(20000000ULL);
      if (!segment->AddGenericFrame(&af))
        return false;
    }
  }
  return true;
}

// Reopens |bytes| for appending and returns the open writer. The reader is
// kept alive in |reader_keep| until the call completes.
bool ReopenForAppend(std::vector<byte>* bytes,
                     std::unique_ptr<mkvparser::IMkvReader, ReaderDeleter>* reader_keep,
                     std::unique_ptr<MemoryWriter>* writer_keep,
                     std::unique_ptr<mkvmuxer::Segment>* segment) {
  reader_keep->reset(new MemoryReader(*bytes));
  writer_keep->reset(new MemoryWriter(*bytes));
  segment->reset(new mkvmuxer::Segment());
  if (writer_keep->get()->Position() != static_cast<int64_t>(bytes->size()))
    return false;
  return segment->get()->InitAppend(reader_keep->get(), writer_keep->get());
}

// --------------------------------------------------------------------------
// Reopen group.
// --------------------------------------------------------------------------

int ReopenBasicTwoRounds() {
  FixtureConfig cfg;
  const std::vector<byte> original = BuildInitialRecording(cfg);

  SegmentLayout old_layout;
  TASK_CHECK(ParseLayout(original, &old_layout));
  const EbmlElement* old_cues = FindLevel1(old_layout, 0x1C53BB6B);
  TASK_CHECK(old_cues != NULL);
  const long long old_cues_start = old_cues->start;
  std::set<std::pair<long long, long long> > old_payloads;
  TASK_CHECK(CollectFramePayloadRanges(original, old_layout, &old_payloads));

  std::unique_ptr<mkvparser::IMkvReader, ReaderDeleter> reader;
  std::unique_ptr<MemoryWriter> writer;
  std::unique_ptr<mkvmuxer::Segment> segment;
  TASK_CHECK(ReopenForAppend(const_cast<std::vector<byte>*>(&original), &reader,
                             &writer, &segment));

  std::unique_ptr<mkvparser::Segment> old_parsed;
  TASK_CHECK(ParseWithMkvparser(original, &old_parsed));
  const long long old_max_ns = MaxBlockTimeNs(old_parsed.get());
  TASK_CHECK(old_max_ns > 0);
  std::vector<CueRecord> old_cues_records;
  TASK_CHECK(CollectCues(old_parsed.get(), reader.get(), 1, &old_cues_records));

  const uint64_t round1_ts = static_cast<uint64_t>(old_max_ns) + 60000000ULL;
  TASK_CHECK(AppendRound(segment.get(), 1, round1_ts, true, 4));
  TASK_CHECK(segment->Finalize());
  const std::vector<byte> once = writer->bytes_;

  // Reopen a second time and append again.
  std::unique_ptr<mkvparser::IMkvReader, ReaderDeleter> reader2;
  std::unique_ptr<MemoryWriter> writer2;
  std::unique_ptr<mkvmuxer::Segment> segment2;
  TASK_CHECK(ReopenForAppend(const_cast<std::vector<byte>*>(&once), &reader2,
                             &writer2, &segment2));
  std::unique_ptr<mkvparser::Segment> once_parsed;
  TASK_CHECK(ParseWithMkvparser(once, &once_parsed));
  const long long once_max_ns = MaxBlockTimeNs(once_parsed.get());
  const uint64_t round2_ts = static_cast<uint64_t>(once_max_ns) + 60000000ULL;
  TASK_CHECK(AppendRound(segment2.get(), 2, round2_ts, true, 3));
  TASK_CHECK(segment2->Finalize());
  const std::vector<byte>& final_bytes = writer2->bytes_;

  // Independent EBML verification.
  SegmentLayout final_layout;
  TASK_CHECK(ParseLayout(final_bytes, &final_layout));
  const EbmlElement* new_cues = FindLevel1(final_layout, 0x1C53BB6B);
  TASK_CHECK(new_cues != NULL);
  // Cues are the final element, reaching the true end of file.
  TASK_CHECK(new_cues->payload + new_cues->size ==
             static_cast<long long>(final_bytes.size()));
  // Segment size reaches EOF.
  const long long seg_size = static_cast<long long>(
      ReadUIntBytes(final_bytes, final_layout.segment.payload - 8, 8) &
      0x00FFFFFFFFFFFFFFULL);
  TASK_CHECK(final_layout.segment.payload + seg_size ==
             static_cast<long long>(final_bytes.size()));
  // The old cluster bodies and everything from the first old cluster up to
  // the old trailing Cues are byte-for-byte unchanged. Only the documented
  // mutable header fields (Segment size, Duration, SeekHead reserved area)
  // may change, so the byte-identity check starts at the first old cluster.
  TASK_CHECK(final_bytes.size() > once.size());
  long long first_old_cluster = -1;
  for (size_t i = 0; i < old_layout.level1.size(); ++i) {
    if (old_layout.level1[i].id == 0x1F43B675) {
      first_old_cluster = old_layout.level1[i].start;
      break;
    }
  }
  TASK_CHECK(first_old_cluster >= 0 &&
             first_old_cluster < old_cues_start);
  TASK_CHECK(std::memcmp(final_bytes.data() + first_old_cluster,
                        original.data() + first_old_cluster,
                        static_cast<size_t>(old_cues_start -
                                            first_old_cluster)) == 0);
  // The old Cues region was overwritten; no stale fragment can extend past the
  // new file (new Cues end exactly at EOF).
  TASK_CHECK(new_cues->start >= old_cues_start);

  // mkvparser verification.
  std::unique_ptr<mkvparser::Segment> final_parsed;
  TASK_CHECK(ParseWithMkvparser(final_bytes, &final_parsed));
  // Independent reader over the final bytes for raw cluster-ID lookups.
  MemoryReader final_reader(final_bytes);
  TASK_CHECK(CountClusters(final_parsed.get()) >
             CountClusters(old_parsed.get()));
  std::vector<CueRecord> final_cues;
  TASK_CHECK(
      CollectCues(final_parsed.get(), &final_reader, 1, &final_cues));
  // All old cue points survive, unchanged and first in order.
  TASK_CHECK(final_cues.size() >= old_cues_records.size());
  for (size_t i = 0; i < old_cues_records.size(); ++i) {
    TASK_CHECK(final_cues[i].timecode == old_cues_records[i].timecode);
    TASK_CHECK(final_cues[i].cluster_pos == old_cues_records[i].cluster_pos);
    TASK_CHECK(final_cues[i].block_number ==
               old_cues_records[i].block_number);
    // Each old cue still points at a real Cluster element.
    const long long abs_pos =
        final_parsed->m_start + final_cues[i].cluster_pos;
    long id_len = 0;
    TASK_CHECK(mkvparser::ReadID(&final_reader, abs_pos, id_len) ==
               0x1F43B675);
  }
  // New cue points point into new cluster territory. The first new cluster
  // begins exactly where the old trailing Cues used to start.
  bool first_new_cue_checked = false;
  for (size_t i = old_cues_records.size(); i < final_cues.size(); ++i) {
    const long long abs_pos =
        final_parsed->m_start + final_cues[i].cluster_pos;
    TASK_CHECK(abs_pos >= old_cues_start);
    if (!first_new_cue_checked) {
      TASK_CHECK(abs_pos == old_cues_start);
      first_new_cue_checked = true;
    }
    long id_len = 0;
    TASK_CHECK(mkvparser::ReadID(&final_reader, abs_pos, id_len) ==
               0x1F43B675);
  }
  TASK_CHECK(first_new_cue_checked);
  // Duration covers at least every block start and is no smaller than the old
  // duration. The precise frame-end accounting (including held-back audio) is
  // checked in TimelineTailAudioDrain.
  const uint64_t scale = ReadTimecodeScale(final_bytes, final_layout);
  TASK_CHECK(scale == cfg.timecode_scale);
  const double duration_scaled =
      ReadDurationScaled(final_bytes, final_layout);
  TASK_CHECK(duration_scaled > 0.0);
  const double old_duration_scaled =
      ReadDurationScaled(original, old_layout);
  TASK_CHECK(old_duration_scaled > 0.0);
  const long long final_max_ns = MaxBlockTimeNs(final_parsed.get());
  TASK_CHECK(duration_scaled * static_cast<double>(scale) + 1e6 >=
             static_cast<double>(final_max_ns));
  TASK_CHECK(duration_scaled + 1e-3 >= old_duration_scaled);
  (void)old_payloads;
  return 0;
}

int ReopenTrackConfig() {
  FixtureConfig cfg;
  const std::vector<byte> original = BuildInitialRecording(cfg);
  std::unique_ptr<mkvparser::IMkvReader, ReaderDeleter> reader;
  std::unique_ptr<MemoryWriter> writer;
  std::unique_ptr<mkvmuxer::Segment> segment;
  TASK_CHECK(ReopenForAppend(const_cast<std::vector<byte>*>(&original), &reader,
                             &writer, &segment));

  TASK_CHECK(segment->GetSegmentInfo()->timecode_scale() ==
             cfg.timecode_scale);
  const mkvmuxer::Track* video = segment->GetTrackByNumber(1);
  TASK_CHECK(video != NULL);
  TASK_CHECK(video->uid() == 0x1111111111111111ULL);
  TASK_CHECK(std::strcmp(video->codec_id(),
                         mkvmuxer::Tracks::kVp9CodecId) == 0);
  TASK_CHECK(video->default_duration() == 40000000ULL);
  TASK_CHECK(video->codec_private_length() == 4);
  TASK_CHECK(std::memcmp(video->codec_private(),
                         "\x01\x02\x03\x04", 4) == 0);
  const mkvmuxer::VideoTrack* vtrack =
      static_cast<const mkvmuxer::VideoTrack*>(video);
  TASK_CHECK(vtrack->width() == 32 && vtrack->height() == 24);

  const mkvmuxer::Track* audio = segment->GetTrackByNumber(2);
  TASK_CHECK(audio != NULL);
  TASK_CHECK(audio->uid() == 0x2222222222222222ULL);
  TASK_CHECK(std::strcmp(audio->codec_id(),
                         mkvmuxer::Tracks::kOpusCodecId) == 0);
  TASK_CHECK(audio->codec_delay() == 6500000ULL);
  TASK_CHECK(audio->seek_pre_roll() == 80000000ULL);
  TASK_CHECK(audio->codec_private_length() == 9);
  const mkvmuxer::AudioTrack* atrack =
      static_cast<const mkvmuxer::AudioTrack*>(audio);
  TASK_CHECK(atrack->channels() == 2);
  TASK_CHECK(atrack->sample_rate() == 48000.0);

  // No frames: finalizing must leave the file byte-for-byte identical.
  const size_t before = writer->bytes_.size();
  TASK_CHECK(segment->Finalize());
  TASK_CHECK(writer->bytes_.size() == before);
  TASK_CHECK(writer->bytes_ == original);
  return 0;
}

int ReopenNoPayloadReader() {
  FixtureConfig cfg;
  const std::vector<byte> original = BuildInitialRecording(cfg);
  SegmentLayout layout;
  TASK_CHECK(ParseLayout(original, &layout));
  std::set<std::pair<long long, long long> > payloads;
  TASK_CHECK(CollectFramePayloadRanges(original, layout, &payloads));
  TASK_CHECK(!payloads.empty());

  NoPayloadReader reader(original, payloads);
  MemoryWriter writer(original);
  mkvmuxer::Segment segment;
  TASK_CHECK(segment.InitAppend(&reader, &writer));
  TASK_CHECK(!reader.violation());

  std::unique_ptr<mkvparser::Segment> parsed;
  TASK_CHECK(ParseWithMkvparser(original, &parsed));
  const long long old_max_ns = MaxBlockTimeNs(parsed.get());
  TASK_CHECK(AppendRound(&segment, 1,
                         static_cast<uint64_t>(old_max_ns) + 60000000ULL, true,
                         3));
  TASK_CHECK(segment.Finalize());
  TASK_CHECK(!reader.violation());

  std::unique_ptr<mkvparser::Segment> final_parsed;
  TASK_CHECK(ParseWithMkvparser(writer.bytes_, &final_parsed));
  TASK_CHECK(CountClusters(final_parsed.get()) >
             CountClusters(parsed.get()));
  return 0;
}

// Exercises a non-default TimecodeScale, VP8/Vorbis codec IDs and the
// video-only layout, including reopening twice.
int ReopenOddTimecodeAndCodecs() {
  FixtureConfig cfg;
  cfg.timecode_scale = 12345;
  cfg.include_audio = true;
  cfg.use_vp8 = true;
  cfg.use_vorbis = true;
  cfg.video_frames = 5;
  std::vector<byte> original = BuildInitialRecording(cfg);

  // Confirm the recovered codec IDs and timecode scale match the fixture.
  {
    MemoryReader reader(original);
    std::unique_ptr<mkvparser::Segment> parsed;
    TASK_CHECK(ParseWithMkvparser(original, &parsed));
    TASK_CHECK(std::strcmp(
                    parsed->GetTracks()->GetTrackByNumber(1)->GetCodecId(),
                    mkvmuxer::Tracks::kVp8CodecId) == 0);
    TASK_CHECK(std::strcmp(
                    parsed->GetTracks()->GetTrackByNumber(2)->GetCodecId(),
                    mkvmuxer::Tracks::kVorbisCodecId) == 0);
  }

  // First append on the odd timecode scale / VP8+Vorbis file.
  {
    MemoryReader reader(original);
    MemoryWriter writer(original);
    mkvmuxer::Segment segment;
    TASK_CHECK(segment.InitAppend(&reader, &writer));
    TASK_CHECK(segment.GetSegmentInfo()->timecode_scale() == 12345);
    TASK_CHECK(std::strcmp(segment.GetTrackByNumber(1)->codec_id(),
                           mkvmuxer::Tracks::kVp8CodecId) == 0);
    TASK_CHECK(std::strcmp(segment.GetTrackByNumber(2)->codec_id(),
                           mkvmuxer::Tracks::kVorbisCodecId) == 0);
    TASK_CHECK(segment.GetTrackByNumber(2)->codec_delay() == 0);
    TASK_CHECK(segment.GetTrackByNumber(2)->seek_pre_roll() == 0);
    std::unique_ptr<mkvparser::Segment> parsed;
    TASK_CHECK(ParseWithMkvparser(original, &parsed));
    const uint64_t old_max =
        static_cast<uint64_t>(MaxBlockTimeNs(parsed.get()));
    TASK_CHECK(AppendRound(&segment, 7, old_max + 60000000ULL, true, 3));
    TASK_CHECK(segment.Finalize());
    original = writer.bytes_;
  }

  // Reopen the appended file a second time.
  {
    MemoryReader reader(original);
    MemoryWriter writer(original);
    mkvmuxer::Segment segment;
    TASK_CHECK(segment.InitAppend(&reader, &writer));
    TASK_CHECK(segment.GetSegmentInfo()->timecode_scale() == 12345);
    std::unique_ptr<mkvparser::Segment> parsed;
    TASK_CHECK(ParseWithMkvparser(original, &parsed));
    const uint64_t old_max =
        static_cast<uint64_t>(MaxBlockTimeNs(parsed.get()));
    TASK_CHECK(AppendRound(&segment, 8, old_max + 60000000ULL, true, 2));
    TASK_CHECK(segment.Finalize());

    SegmentLayout layout;
    TASK_CHECK(ParseLayout(writer.bytes_, &layout));
    TASK_CHECK(ReadTimecodeScale(writer.bytes_, layout) == 12345);
    std::unique_ptr<mkvparser::Segment> final_parsed;
    TASK_CHECK(ParseWithMkvparser(writer.bytes_, &final_parsed));
    TASK_CHECK(CountClusters(final_parsed.get()) > 0);
    TASK_CHECK(ReadDurationScaled(writer.bytes_, layout) > 0.0);
  }
  return 0;
}

int TimelineFirstFrameAndRejections() {
  FixtureConfig cfg;
  const std::vector<byte> original = BuildInitialRecording(cfg);
  std::unique_ptr<mkvparser::IMkvReader, ReaderDeleter> reader;
  std::unique_ptr<MemoryWriter> writer;
  std::unique_ptr<mkvmuxer::Segment> segment;
  TASK_CHECK(ReopenForAppend(const_cast<std::vector<byte>*>(&original), &reader,
                             &writer, &segment));
  std::unique_ptr<mkvparser::Segment> parsed;
  TASK_CHECK(ParseWithMkvparser(original, &parsed));
  const uint64_t old_max = static_cast<uint64_t>(MaxBlockTimeNs(parsed.get()));
  const size_t size_at_start = writer->bytes_.size();

  mkvmuxer::Frame f;
  std::vector<byte> payload = MakeFrame(0x81, 1, 0, 16);
  TASK_CHECK(f.Init(payload.data(), payload.size()));

  // First frame must be a video keyframe: audio is rejected.
  f.set_track_number(2);
  f.set_timestamp(old_max + 1000000ULL);
  f.set_is_key(true);
  f.set_duration(20000000ULL);
  TASK_CHECK(!segment->AddGenericFrame(&f));
  // Non-key video is rejected as the first frame.
  f.set_track_number(1);
  f.set_is_key(false);
  TASK_CHECK(!segment->AddGenericFrame(&f));
  // Unknown track rejected.
  f.set_track_number(99);
  f.set_is_key(true);
  TASK_CHECK(!segment->AddGenericFrame(&f));
  // Missing duration rejected.
  mkvmuxer::Frame no_dur;
  TASK_CHECK(no_dur.Init(payload.data(), payload.size()));
  no_dur.set_track_number(1);
  no_dur.set_timestamp(old_max + 1000000ULL);
  no_dur.set_is_key(true);
  TASK_CHECK(!segment->AddGenericFrame(&no_dur));
  // Timestamp not strictly greater than the old maximum is rejected.
  f.set_track_number(1);
  f.set_is_key(true);
  f.set_duration(40000000ULL);
  f.set_timestamp(old_max);
  TASK_CHECK(!segment->AddGenericFrame(&f));
  // timestamp + duration overflow rejected.
  f.set_timestamp(UINT64_MAX - 100ULL);
  TASK_CHECK(!segment->AddGenericFrame(&f));

  // Nothing rejected wrote a byte or advanced the state.
  TASK_CHECK(writer->bytes_.size() == size_at_start);
  TASK_CHECK(writer->Position() == static_cast<int64_t>(size_at_start));

  // A legal keyframe now succeeds, followed by a monotone delta frame.
  f.set_timestamp(old_max + 60000000ULL);
  f.set_is_key(true);
  TASK_CHECK(segment->AddGenericFrame(&f));
  mkvmuxer::Frame delta;
  TASK_CHECK(delta.Init(payload.data(), payload.size()));
  delta.set_track_number(1);
  delta.set_timestamp(old_max + 100000000ULL);
  delta.set_is_key(false);
  delta.set_duration(40000000ULL);
  TASK_CHECK(segment->AddGenericFrame(&delta));
  // A backwards timestamp is still rejected and does not advance state.
  delta.set_timestamp(old_max + 50000000ULL);
  TASK_CHECK(!segment->AddGenericFrame(&delta));
  TASK_CHECK(segment->Finalize());

  std::unique_ptr<mkvparser::Segment> final_parsed;
  TASK_CHECK(ParseWithMkvparser(writer->bytes_, &final_parsed));
  TASK_CHECK(CountClusters(final_parsed.get()) >
             CountClusters(parsed.get()));
  return 0;
}

int TimelineForceNewClusterAndThreshold() {
  FixtureConfig cfg;
  const std::vector<byte> original = BuildInitialRecording(cfg);
  std::unique_ptr<mkvparser::IMkvReader, ReaderDeleter> reader;
  std::unique_ptr<MemoryWriter> writer;
  std::unique_ptr<mkvmuxer::Segment> segment;
  TASK_CHECK(ReopenForAppend(const_cast<std::vector<byte>*>(&original), &reader,
                             &writer, &segment));
  std::unique_ptr<mkvparser::Segment> parsed;
  TASK_CHECK(ParseWithMkvparser(original, &parsed));
  const uint64_t old_max = static_cast<uint64_t>(MaxBlockTimeNs(parsed.get()));
  const int old_clusters = CountClusters(parsed.get());

  const uint64_t start = old_max + 60000000ULL;
  // Key frame opens the first new cluster.
  mkvmuxer::Frame key;
  std::vector<byte> payload = MakeFrame(0x82, 3, 0, 16);
  TASK_CHECK(key.Init(payload.data(), payload.size()));
  key.set_track_number(1);
  key.set_timestamp(start);
  key.set_is_key(true);
  key.set_duration(40000000ULL);
  TASK_CHECK(segment->AddGenericFrame(&key));

  segment->ForceNewClusterOnNextFrame();
  mkvmuxer::Frame forced;
  TASK_CHECK(forced.Init(payload.data(), payload.size()));
  forced.set_track_number(1);
  forced.set_timestamp(start + 40000000ULL);
  forced.set_is_key(true);
  forced.set_duration(40000000ULL);
  TASK_CHECK(segment->AddGenericFrame(&forced));

  // Cross the 30-second default cluster duration threshold to force another
  // cluster via the duration threshold path.
  mkvmuxer::Frame far;
  TASK_CHECK(far.Init(payload.data(), payload.size()));
  far.set_track_number(1);
  far.set_timestamp(start + 31000000000ULL);
  far.set_is_key(true);
  far.set_duration(40000000ULL);
  TASK_CHECK(segment->AddGenericFrame(&far));
  TASK_CHECK(segment->Finalize());

  std::unique_ptr<mkvparser::Segment> final_parsed;
  TASK_CHECK(ParseWithMkvparser(writer->bytes_, &final_parsed));
  // At least three new clusters were created beyond the old ones.
  TASK_CHECK(CountClusters(final_parsed.get()) >= old_clusters + 3);
  return 0;
}

int TimelineTailAudioDrain() {
  FixtureConfig cfg;
  const std::vector<byte> original = BuildInitialRecording(cfg);
  std::unique_ptr<mkvparser::IMkvReader, ReaderDeleter> reader;
  std::unique_ptr<MemoryWriter> writer;
  std::unique_ptr<mkvmuxer::Segment> segment;
  TASK_CHECK(ReopenForAppend(const_cast<std::vector<byte>*>(&original), &reader,
                             &writer, &segment));
  std::unique_ptr<mkvparser::Segment> parsed;
  TASK_CHECK(ParseWithMkvparser(original, &parsed));
  const uint64_t old_max = static_cast<uint64_t>(MaxBlockTimeNs(parsed.get()));

  const uint64_t v_ts = old_max + 60000000ULL;
  mkvmuxer::Frame vf;
  std::vector<byte> vb = MakeFrame(0x83, 4, 0, 16);
  TASK_CHECK(vf.Init(vb.data(), vb.size()));
  vf.set_track_number(1);
  vf.set_timestamp(v_ts);
  vf.set_is_key(true);
  vf.set_duration(40000000ULL);
  TASK_CHECK(segment->AddGenericFrame(&vf));

  // Audio frames after the video are held in the staging queue and only hit
  // the disk during Finalize(). The last one ends after the video frame, so
  // the duration must account for the drained audio.
  const uint64_t last_audio_ts = v_ts + 30000000ULL;
  for (int i = 0; i < 4; ++i) {
    mkvmuxer::Frame af;
    std::vector<byte> ab = MakeFrame(0x69, 4, i, 10);
    TASK_CHECK(af.Init(ab.data(), ab.size()));
    af.set_track_number(2);
    af.set_timestamp(v_ts + static_cast<uint64_t>(i) * 10000000ULL);
    af.set_is_key(true);
    af.set_duration(20000000ULL);
    TASK_CHECK(segment->AddGenericFrame(&af));
  }
  TASK_CHECK(segment->Finalize());

  std::unique_ptr<mkvparser::Segment> final_parsed;
  TASK_CHECK(ParseWithMkvparser(writer->bytes_, &final_parsed));
  // The last drained audio frame's end must be reflected in the duration.
  SegmentLayout layout;
  TASK_CHECK(ParseLayout(writer->bytes_, &layout));
  const uint64_t scale = ReadTimecodeScale(writer->bytes_, layout);
  const double duration_scaled = ReadDurationScaled(writer->bytes_, layout);
  const uint64_t expected_end_ns = last_audio_ts + 20000000ULL;
  TASK_CHECK(duration_scaled * static_cast<double>(scale) + 1e6 >=
             static_cast<double>(expected_end_ns));
  // The audio blocks are present in the parsed output.
  bool found_last_audio = false;
  const mkvparser::Cluster* cluster = final_parsed->GetFirst();
  while (cluster != NULL && !cluster->EOS()) {
    const mkvparser::BlockEntry* entry = NULL;
    TASK_CHECK(cluster->GetFirst(entry) == 0);
    while (entry != NULL && !entry->EOS()) {
      const mkvparser::Block* block = entry->GetBlock();
      if (block->GetTrackNumber() == 2 &&
          block->GetTime(cluster) ==
              static_cast<long long>(last_audio_ts)) {
        found_last_audio = true;
      }
      const mkvparser::BlockEntry* next = NULL;
      TASK_CHECK(cluster->GetNext(entry, next) == 0);
      entry = next;
    }
    cluster = final_parsed->GetNext(cluster);
  }
  TASK_CHECK(found_last_audio);
  return 0;
}

// --------------------------------------------------------------------------
// Failure group.
// --------------------------------------------------------------------------

int FailureReadAndWrite() {
  FixtureConfig cfg;
  const std::vector<byte> original = BuildInitialRecording(cfg);
  const size_t original_size = original.size();

  // Read failure during InitAppend().
  FailingReader failing_reader;
  MemoryWriter writer(original);
  mkvmuxer::Segment segment;
  TASK_CHECK(!segment.InitAppend(&failing_reader, &writer));
  TASK_CHECK(writer.Position() == static_cast<int64_t>(original_size));
  TASK_CHECK(writer.bytes_ == original);

  // Writer whose position cannot be determined.
  MemoryReader good_reader(original);
  MemoryWriter broken_writer(original);
  broken_writer.position_fails_ = true;
  mkvmuxer::Segment segment2;
  TASK_CHECK(!segment2.InitAppend(&good_reader, &broken_writer));
  TASK_CHECK(broken_writer.bytes_ == original);

  // Writer not parked at end of file.
  MemoryWriter short_writer(original);
  TASK_CHECK(short_writer.Position(original_size - 1) == 0);
  mkvmuxer::Segment segment3;
  TASK_CHECK(!segment3.InitAppend(&good_reader, &short_writer));

  // A Segment that is already initialized cannot be reused for append.
  MemoryWriter init_writer;
  mkvmuxer::Segment segment4;
  TASK_CHECK(segment4.Init(&init_writer));
  TASK_CHECK(!segment4.InitAppend(&good_reader, &init_writer));

  // Write failure after a successful InitAppend latches the session.
  MemoryWriter fail_writer(original);
  mkvmuxer::Segment segment5;
  MemoryReader reader5(original);
  TASK_CHECK(segment5.InitAppend(&reader5, &fail_writer));
  std::unique_ptr<mkvparser::Segment> parsed;
  TASK_CHECK(ParseWithMkvparser(original, &parsed));
  const uint64_t old_max =
      static_cast<uint64_t>(MaxBlockTimeNs(parsed.get()));
  fail_writer.fail_writes_ = true;
  mkvmuxer::Frame frame;
  std::vector<byte> payload = MakeFrame(0x84, 5, 0, 16);
  TASK_CHECK(frame.Init(payload.data(), payload.size()));
  frame.set_track_number(1);
  frame.set_timestamp(old_max + 60000000ULL);
  frame.set_is_key(true);
  frame.set_duration(40000000ULL);
  TASK_CHECK(!segment5.AddGenericFrame(&frame));
  // The session is now dead: further calls keep failing.
  TASK_CHECK(!segment5.AddGenericFrame(&frame));
  TASK_CHECK(!segment5.Finalize());
  return 0;
}

int FailureUnsupportedLayout() {
  FixtureConfig cfg;
  const std::vector<byte> original = BuildInitialRecording(cfg);
  MemoryReader reader(original);

  // Truncated file.
  {
    std::vector<byte> truncated = original;
    truncated.resize(original.size() * 3 / 4);
    MemoryReader trunc_reader(truncated);
    MemoryWriter trunc_writer(truncated);
    mkvmuxer::Segment segment;
    TASK_CHECK(!segment.InitAppend(&trunc_reader, &trunc_writer));
    TASK_CHECK(trunc_writer.bytes_ == truncated);
  }

  // Unknown (live) segment size.
  {
    std::vector<byte> live = original;
    SegmentLayout layout;
    TASK_CHECK(ParseLayout(live, &layout));
    for (int i = 0; i < 8; ++i)
      live[static_cast<size_t>(layout.segment.payload - 8 + i)] = 0xFF;
    MemoryReader live_reader(live);
    MemoryWriter live_writer(live);
    mkvmuxer::Segment segment;
    TASK_CHECK(!segment.InitAppend(&live_reader, &live_writer));
  }

  // No Cues element.
  {
    FixtureConfig no_cues_cfg = cfg;
    no_cues_cfg.output_cues = false;
    const std::vector<byte> no_cues = BuildInitialRecording(no_cues_cfg);
    MemoryReader nc_reader(no_cues);
    MemoryWriter nc_writer(no_cues);
    mkvmuxer::Segment segment;
    TASK_CHECK(!segment.InitAppend(&nc_reader, &nc_writer));
  }

  // Unsupported DocType.
  {
    std::vector<byte> doctype = original;
    SegmentLayout layout;
    TASK_CHECK(ParseLayout(doctype, &layout));
    const EbmlElement* info = FindLevel1(layout, 0x1549A966);
    (void)info;
    // Locate the DocType string inside the EBML header and corrupt it while
    // keeping the same length.
    const byte want[] = {'w', 'e', 'b', 'm'};
    bool patched = false;
    for (size_t i = 0; i + 4 <= doctype.size(); ++i) {
      if (std::memcmp(doctype.data() + i, want, 4) == 0) {
        doctype[i] = 'X';
        patched = true;
        break;
      }
    }
    TASK_CHECK(patched);
    MemoryReader dt_reader(doctype);
    MemoryWriter dt_writer(doctype);
    mkvmuxer::Segment segment;
    TASK_CHECK(!segment.InitAppend(&dt_reader, &dt_writer));
  }
  (void)reader;
  return 0;
}

int FailureNoAppendThenReappend() {
  FixtureConfig cfg;
  const std::vector<byte> original = BuildInitialRecording(cfg);

  // First session appends nothing: file stays identical.
  {
    MemoryReader reader(original);
    MemoryWriter writer(original);
    mkvmuxer::Segment segment;
    TASK_CHECK(segment.InitAppend(&reader, &writer));
    TASK_CHECK(segment.Finalize());
    TASK_CHECK(writer.bytes_ == original);
  }

  // A fresh session on the unchanged file can still append.
  std::unique_ptr<mkvparser::IMkvReader, ReaderDeleter> reader;
  std::unique_ptr<MemoryWriter> writer;
  std::unique_ptr<mkvmuxer::Segment> segment;
  TASK_CHECK(ReopenForAppend(const_cast<std::vector<byte>*>(&original), &reader,
                             &writer, &segment));
  std::unique_ptr<mkvparser::Segment> parsed;
  TASK_CHECK(ParseWithMkvparser(original, &parsed));
  const uint64_t old_max =
      static_cast<uint64_t>(MaxBlockTimeNs(parsed.get()));
  TASK_CHECK(AppendRound(segment.get(), 6, old_max + 60000000ULL, false, 2));
  TASK_CHECK(segment->Finalize());
  TASK_CHECK(writer->bytes_.size() > original.size());
  std::unique_ptr<mkvparser::Segment> final_parsed;
  TASK_CHECK(ParseWithMkvparser(writer->bytes_, &final_parsed));
  TASK_CHECK(CountClusters(final_parsed.get()) >
             CountClusters(parsed.get()));
  return 0;
}

}  // namespace

const struct task_case task_cases[] = {
    {"Reopen", "BasicTwoRounds", ReopenBasicTwoRounds},
    {"Reopen", "TrackConfig", ReopenTrackConfig},
    {"Reopen", "NoPayloadReader", ReopenNoPayloadReader},
    {"Reopen", "OddTimecodeAndCodecs", ReopenOddTimecodeAndCodecs},
    {"Timeline", "FirstFrameAndRejections", TimelineFirstFrameAndRejections},
    {"Timeline", "ForceNewClusterAndThreshold",
     TimelineForceNewClusterAndThreshold},
    {"Timeline", "TailAudioDrain", TimelineTailAudioDrain},
    {"Failure", "ReadAndWrite", FailureReadAndWrite},
    {"Failure", "UnsupportedLayout", FailureUnsupportedLayout},
    {"Failure", "NoAppendThenReappend", FailureNoAppendThenReappend},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
