// Copyright (c) 2026 The WebM project authors. All Rights Reserved.
//
// Use of this source code is governed by a BSD-style license
// that can be found in the LICENSE file in the root of the source
// tree. An additional intellectual property rights grant can be found
// in the file PATENTS.  All contributing project authors may
// be found in the AUTHORS file in the root of the source tree.

// Append/resume tests for mkvmuxer::Segment::InitAppend.
//
// The cases build ordinary, valid local WebM records with the public muxer
// API (compressed payloads need not decode), destroy the muxer objects, then
// reopen the same bytes with InitAppend and append more frames. Verification
// uses both mkvparser and an independent, minimal EBML delimiter implemented
// in this file. No main() is defined here: task_support/driver.c provides it
// and runs the cases registered in task_cases.

#include "task_support/check.h"

#include <stdint.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "common/webmids.h"
#include "mkvmuxer/mkvmuxer.h"
#include "mkvmuxer/mkvwriter.h"
#include "mkvparser/mkvparser.h"
#include "mkvparser/mkvreader.h"

using mkvmuxer::AudioTrack;
using mkvmuxer::Frame;
using mkvmuxer::MkvWriter;
using mkvmuxer::Segment;
using mkvmuxer::Track;
using mkvmuxer::VideoTrack;

namespace {

const uint64_t kTickNs = 100000ULL;  // non-default timecode scale (0.1 ms)
const uint64_t kDefaultScale = 1000000ULL;

typedef std::vector<unsigned char> Bytes;

// ---------------------------------------------------------------------------
// Small file / byte helpers
// ---------------------------------------------------------------------------

std::string TempPath(const char* tag) {
  const char* dir = std::getenv("TMPDIR");
  if (!dir || !*dir)
    dir = "/tmp";
  std::string path(dir);
  if (path[path.size() - 1] != '/')
    path += '/';
  path += "libwebm_append_resume_";
  path += tag;
  path += ".webm";
  return path;
}

bool ReadFile(const std::string& path, Bytes* out) {
  FILE* fp = std::fopen(path.c_str(), "rb");
  if (!fp)
    return false;
  if (std::fseek(fp, 0, SEEK_END) != 0) {
    std::fclose(fp);
    return false;
  }
  long n = std::ftell(fp);
  if (n < 0 || std::fseek(fp, 0, SEEK_SET) != 0) {
    std::fclose(fp);
    return false;
  }
  out->resize(static_cast<size_t>(n));
  if (n > 0 && std::fread(out->data(), 1, static_cast<size_t>(n), fp) !=
                  static_cast<size_t>(n)) {
    std::fclose(fp);
    return false;
  }
  return std::fclose(fp) == 0;
}

bool WriteFile(const std::string& path, const Bytes& data) {
  FILE* fp = std::fopen(path.c_str(), "wb");
  if (!fp)
    return false;
  if (!data.empty() &&
      std::fwrite(data.data(), 1, data.size(), fp) != data.size()) {
    std::fclose(fp);
    return false;
  }
  return std::fclose(fp) == 0;
}

void RemoveFile(const std::string& path) { std::remove(path.c_str()); }

// ---------------------------------------------------------------------------
// Frame plans and record construction with the public muxer API
// ---------------------------------------------------------------------------

struct FramePlan {
  unsigned track;
  uint64_t tick;       // timestamp in timecode units (scale dependent)
  uint64_t dur_ticks;  // positive duration in timecode units
  bool key;
  unsigned char seed;
  size_t len;
  Bytes payload;

  uint64_t TimestampNs(uint64_t scale) const { return tick * scale; }
  uint64_t DurationNs(uint64_t scale) const { return dur_ticks * scale; }
};

Bytes MakePayload(unsigned track, unsigned char seed, size_t len) {
  Bytes p(len);
  for (size_t i = 0; i < len; ++i)
    p[i] = static_cast<unsigned char>(0x5A ^ seed ^ track ^ (i * 7 + 3));
  if (len >= 8) {
    p[0] = 0xDE;
    p[1] = 0xAD;
    p[2] = 0xBE;
    p[3] = 0xEF;
    p[4] = static_cast<unsigned char>(track);
    p[5] = seed;
    p[6] = static_cast<unsigned char>(len >> 8);
    p[7] = static_cast<unsigned char>(len & 0xFF);
  }
  return p;
}

FramePlan PlanFrame(unsigned track, uint64_t tick, uint64_t dur_ticks,
                    bool key, unsigned char seed, size_t len) {
  FramePlan f;
  f.track = track;
  f.tick = tick;
  f.dur_ticks = dur_ticks;
  f.key = key;
  f.seed = seed;
  f.len = len;
  f.payload = MakePayload(track, seed, len);
  return f;
}

bool AddPlanned(Segment* seg, uint64_t scale, const FramePlan& f) {
  Frame frame;
  if (!frame.Init(f.payload.data(), f.payload.size()))
    return false;
  frame.set_track_number(f.track);
  frame.set_timestamp(f.TimestampNs(scale));
  frame.set_duration(f.DurationNs(scale));  // every new frame has duration
  frame.set_is_key(f.key);
  return seg->AddGenericFrame(&frame);
}

struct MkConfig {
  uint64_t scale;
  bool with_audio;
  bool vp9;  // false => VP8 video
  uint64_t video_number;
  uint64_t audio_number;
  uint64_t video_uid;
  uint64_t audio_uid;
  uint64_t video_default_dur_ticks;
  uint64_t audio_default_dur_ticks;
  uint64_t video_delay_ticks;
  uint64_t video_preroll_ticks;
  uint64_t audio_delay_ticks;
  uint64_t audio_preroll_ticks;
  size_t video_private_len;
  size_t audio_private_len;
  int width;
  int height;
  int display_width;
  int display_height;
  double sample_rate;
  int channels;
  bool opus_audio;

  MkConfig()
      : scale(kTickNs),
        with_audio(true),
        vp9(true),
        video_number(2),
        audio_number(1),
        video_uid(0x9988776655443322ULL),
        audio_uid(0x1122334455667788ULL),
        video_default_dur_ticks(30),
        audio_default_dur_ticks(10),
        video_delay_ticks(5),
        video_preroll_ticks(7),
        audio_delay_ticks(2),
        audio_preroll_ticks(3),
        video_private_len(12),
        audio_private_len(8),
        width(320),
        height(240),
        display_width(640),
        display_height(480),
        sample_rate(48000.0),
        channels(2),
        opus_audio(false) {}
};

Bytes MakeCodecPrivate(unsigned char tag, size_t len) {
  Bytes p(len);
  for (size_t i = 0; i < len; ++i)
    p[i] = static_cast<unsigned char>(tag + static_cast<unsigned>(i));
  return p;
}

// Builds a complete, finalized file with the public muxer API.
bool BuildMkFile(const std::string& path, const MkConfig& cfg,
                 const std::vector<FramePlan>& frames) {
  FILE* fp = std::fopen(path.c_str(), "wb");
  if (!fp)
    return false;

  MkvWriter writer(fp);  // non-owning: caller closes fp
  Segment seg;
  if (!seg.Init(&writer)) {
    std::fclose(fp);
    return false;
  }
  seg.GetSegmentInfo()->set_timecode_scale(cfg.scale);

  const uint64_t video_track =
      seg.AddVideoTrack(cfg.width, cfg.height,
                        static_cast<int32_t>(cfg.video_number));
  if (video_track != cfg.video_number) {
    std::fclose(fp);
    return false;
  }
  VideoTrack* video =
      dynamic_cast<VideoTrack*>(seg.GetTrackByNumber(cfg.video_number));
  if (!video) {
    std::fclose(fp);
    return false;
  }
  video->set_codec_id(cfg.vp9 ? mkvmuxer::Tracks::kVp9CodecId
                              : mkvmuxer::Tracks::kVp8CodecId);
  video->set_uid(cfg.video_uid);
  video->set_default_duration(cfg.video_default_dur_ticks * cfg.scale);
  video->set_codec_delay(cfg.video_delay_ticks * cfg.scale);
  video->set_seek_pre_roll(cfg.video_preroll_ticks * cfg.scale);
  video->set_pixel_width(static_cast<uint64_t>(cfg.width));
  video->set_pixel_height(static_cast<uint64_t>(cfg.height));
  if (cfg.display_width > 0)
    video->set_display_width(static_cast<uint64_t>(cfg.display_width));
  if (cfg.display_height > 0)
    video->set_display_height(static_cast<uint64_t>(cfg.display_height));
  if (cfg.video_private_len > 0) {
    Bytes priv = MakeCodecPrivate(0x56, cfg.video_private_len);
    if (!video->SetCodecPrivate(priv.data(), priv.size())) {
      std::fclose(fp);
      return false;
    }
  }

  if (cfg.with_audio) {
    const uint64_t audio_track = seg.AddAudioTrack(
        static_cast<int32_t>(cfg.sample_rate), cfg.channels,
        static_cast<int32_t>(cfg.audio_number));
    if (audio_track != cfg.audio_number) {
      std::fclose(fp);
      return false;
    }
    AudioTrack* audio =
        dynamic_cast<AudioTrack*>(seg.GetTrackByNumber(cfg.audio_number));
    if (!audio) {
      std::fclose(fp);
      return false;
    }
    audio->set_codec_id(cfg.opus_audio ? mkvmuxer::Tracks::kOpusCodecId
                                       : mkvmuxer::Tracks::kVorbisCodecId);
    audio->set_uid(cfg.audio_uid);
    audio->set_default_duration(cfg.audio_default_dur_ticks * cfg.scale);
    audio->set_codec_delay(cfg.audio_delay_ticks * cfg.scale);
    audio->set_seek_pre_roll(cfg.audio_preroll_ticks * cfg.scale);
    audio->set_channels(static_cast<uint64_t>(cfg.channels));
    if (cfg.audio_private_len > 0) {
      Bytes priv;
      if (cfg.opus_audio && cfg.audio_private_len >= 8) {
        priv.assign(cfg.audio_private_len, 0);
        std::memcpy(priv.data(), "OpusHead", 8);
        for (size_t i = 8; i < priv.size(); ++i)
          priv[i] = static_cast<unsigned char>(0x40 + i);
      } else {
        priv = MakeCodecPrivate(0xAA, cfg.audio_private_len);
      }
      if (!audio->SetCodecPrivate(priv.data(), priv.size())) {
        std::fclose(fp);
        return false;
      }
    }
  }

  for (size_t i = 0; i < frames.size(); ++i) {
    if (!AddPlanned(&seg, cfg.scale, frames[i])) {
      std::fclose(fp);
      return false;
    }
  }

  const bool ok = seg.Finalize();
  std::fclose(fp);
  return ok;
}

// A resume session owning its file handles and default reader/writer.
class ResumeSession {
 public:
  ResumeSession() : rf_(NULL), wf_(NULL) {}
  ~ResumeSession() { Close(); }

  bool OpenFile(const std::string& path) {
    path_ = path;
    rf_ = std::fopen(path.c_str(), "rb");
    wf_ = std::fopen(path.c_str(), "r+b");
    if (!rf_ || !wf_)
      return false;
    if (std::fseek(wf_, 0, SEEK_END) != 0)
      return false;
    reader_.reset(new mkvparser::MkvReader(rf_));
    writer_.reset(new MkvWriter(wf_));
    seg_.reset(new Segment());
    return seg_->InitAppend(reader_.get(), writer_.get());
  }

  // InitAppend with caller-supplied reader/writer (not owned here).
  bool OpenInject(mkvparser::IMkvReader* reader, mkvmuxer::IMkvWriter* writer) {
    seg_.reset(new Segment());
    return seg_->InitAppend(reader, writer);
  }

  void ReleaseReader() {
    reader_.reset();
    if (rf_) {
      std::fclose(rf_);
      rf_ = NULL;
    }
  }

  Segment* seg() { return seg_.get(); }
  MkvWriter* writer() { return writer_.get(); }

  bool Finalize() {
    if (!seg_)
      return false;
    const bool ok = seg_->Finalize();
    seg_.reset();
    return ok;
  }

  void Close() {
    seg_.reset();
    writer_.reset();
    reader_.reset();
    if (wf_) {
      std::fclose(wf_);
      wf_ = NULL;
    }
    if (rf_) {
      std::fclose(rf_);
      rf_ = NULL;
    }
  }

 private:
  std::string path_;
  FILE* rf_;
  FILE* wf_;
  std::unique_ptr<mkvparser::MkvReader> reader_;
  std::unique_ptr<MkvWriter> writer_;
  std::unique_ptr<Segment> seg_;
};

// ---------------------------------------------------------------------------
// Independent EBML delimiter (memory snapshot, no libwebm parser code)
// ---------------------------------------------------------------------------

struct WElement {
  uint64_t id;
  int id_len;
  int size_len;
  uint64_t size;
  long long start;
  long long size_pos;
  long long payload;
  long long end;
};

bool WReadId(const Bytes& d, long long pos, uint64_t* id, int* len) {
  if (pos < 0 || static_cast<size_t>(pos) >= d.size())
    return false;
  unsigned char first = d[static_cast<size_t>(pos)];
  int l = 1;
  unsigned char marker = 0x80;
  while ((first & marker) == 0) {
    ++l;
    marker = static_cast<unsigned char>(marker >> 1);
    if (l > 4 || marker == 0)
      return false;
  }
  if (pos + l > static_cast<long long>(d.size()))
    return false;
  uint64_t value = first;
  for (int i = 1; i < l; ++i)
    value = (value << 8) | d[static_cast<size_t>(pos + i)];
  *id = value;
  *len = l;
  return true;
}

bool WReadSize(const Bytes& d, long long pos, uint64_t* size, int* len,
               bool* unknown) {
  if (pos < 0 || static_cast<size_t>(pos) >= d.size())
    return false;
  unsigned char first = d[static_cast<size_t>(pos)];
  int l = 1;
  unsigned char marker = 0x80;
  while ((first & marker) == 0) {
    ++l;
    marker = static_cast<unsigned char>(marker >> 1);
    if (l > 8 || marker == 0)
      return false;
  }
  if (pos + l > static_cast<long long>(d.size()))
    return false;
  uint64_t coded = first;
  for (int i = 1; i < l; ++i)
    coded = (coded << 8) | d[static_cast<size_t>(pos + i)];
  const uint64_t mask = (UINT64_C(1) << (7 * l)) - 1;
  *size = coded & mask;
  *len = l;
  *unknown = (*size == mask);
  return true;
}

bool WNext(const Bytes& d, long long pos, long long stop, WElement* e) {
  if (pos < 0 || stop < pos || pos == stop)
    return false;
  uint64_t id = 0;
  int id_len = 0;
  if (!WReadId(d, pos, &id, &id_len))
    return false;
  const long long size_pos = pos + id_len;
  if (size_pos > stop)
    return false;
  uint64_t size = 0;
  int size_len = 0;
  bool unknown = false;
  if (!WReadSize(d, size_pos, &size, &size_len, &unknown))
    return false;
  if (unknown)
    return false;
  const long long payload = size_pos + size_len;
  if (payload < size_pos || size > static_cast<uint64_t>(stop - payload))
    return false;
  e->id = id;
  e->id_len = id_len;
  e->size_len = size_len;
  e->size = size;
  e->start = pos;
  e->size_pos = size_pos;
  e->payload = payload;
  e->end = payload + static_cast<long long>(size);
  return true;
}

uint64_t WUint(const Bytes& d, const WElement& e) {
  uint64_t v = 0;
  for (uint64_t i = 0; i < e.size; ++i)
    v = (v << 8) | d[static_cast<size_t>(e.payload + i)];
  return v;
}

double WFloat(const Bytes& d, const WElement& e) {
  if (e.size == 4) {
    uint32_t bits = 0;
    for (int i = 0; i < 4; ++i)
      bits = (bits << 8) | d[static_cast<size_t>(e.payload + i)];
    float f = 0.0f;
    std::memcpy(&f, &bits, sizeof(f));
    return static_cast<double>(f);
  }
  if (e.size == 8) {
    uint64_t bits = 0;
    for (int i = 0; i < 8; ++i)
      bits = (bits << 8) | d[static_cast<size_t>(e.payload + i)];
    double v = 0.0;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
  }
  return 0.0;
}

std::string WString(const Bytes& d, const WElement& e) {
  return std::string(
      reinterpret_cast<const char*>(d.data() + e.payload),
      static_cast<size_t>(e.size));
}

struct WBlock {
  uint64_t track;
  uint64_t abs_ns;
  long long payload_start;
  long long payload_end;
  bool key;
};

struct WCluster {
  long long start;
  long long end;
  uint64_t timecode;
  std::vector<WBlock> blocks;
};

struct WCue {
  uint64_t time_tc;
  uint64_t track;
  uint64_t cluster_pos;
  uint64_t block_number;
};

struct WLayout {
  long long file_size = 0;
  long long ebml_end = 0;
  uint64_t doc_type_version = 0;
  long long segment_payload = 0;
  long long segment_end = 0;
  long long segment_size_pos = 0;
  uint64_t scale = kDefaultScale;
  bool has_duration = false;
  double duration_tc = 0.0;
  long long duration_pos = -1;
  long long duration_end = -1;
  long long scale_elem_start = -1;
  long long scale_elem_end = -1;
  long long info_start = -1;
  long long tracks_start = -1;
  long long tracks_end = -1;
  long long seek_start = -1;
  long long seek_end = -1;
  long long seek_region_end = -1;
  std::vector<std::pair<uint32_t, uint64_t> > seek_entries;
  long long cues_start = -1;
  long long cues_end = -1;
  std::vector<WCluster> clusters;
  std::vector<WCue> cues;
  std::vector<WElement> top_elements;
};

bool WParseBlockHeader(const Bytes& d, const WElement& block, uint64_t scale,
                       uint64_t cluster_tc, WBlock* out) {
  uint64_t track = 0;
  int track_len = 0;
  bool unknown = false;
  if (!WReadSize(d, block.payload, &track, &track_len, &unknown))
    return false;
  if (unknown || track == 0 || track > 126)
    return false;
  const long long header = block.payload + track_len;
  if (header + 3 > block.end)
    return false;
  const unsigned char hi = d[static_cast<size_t>(header)];
  const unsigned char lo = d[static_cast<size_t>(header + 1)];
  const unsigned char flags = d[static_cast<size_t>(header + 2)];
  const int16_t rel = static_cast<int16_t>(
      static_cast<uint16_t>((static_cast<uint16_t>(hi) << 8) | lo));
  if ((flags & 0x06) != 0)
    return false;  // lacing not supported by the profile
  const int64_t abs_tc = static_cast<int64_t>(cluster_tc) + rel;
  if (abs_tc < 0 || scale == 0 ||
      static_cast<uint64_t>(abs_tc) > UINT64_MAX / scale)
    return false;
  out->track = track;
  out->abs_ns = static_cast<uint64_t>(abs_tc) * scale;
  out->payload_start = header + 3;
  out->payload_end = block.end;
  out->key = (flags & 0x80) != 0;
  return true;
}

bool WalkLayout(const Bytes& d, WLayout* L) {
  L->file_size = static_cast<long long>(d.size());

  WElement ebml;
  if (!WNext(d, 0, L->file_size, &ebml) || ebml.id != libwebm::kMkvEBML)
    return false;
  L->ebml_end = ebml.end;
  {
    long long p = ebml.payload;
    while (p < ebml.end) {
      WElement c;
      if (!WNext(d, p, ebml.end, &c))
        return false;
      if (c.id == libwebm::kMkvDocType) {
        if (WString(d, c) != "webm")
          return false;
      } else if (c.id == libwebm::kMkvDocTypeVersion) {
        L->doc_type_version = WUint(d, c);
      }
      p = c.end;
    }
  }

  WElement seg;
  if (!WNext(d, ebml.end, L->file_size, &seg) ||
      seg.id != libwebm::kMkvSegment || seg.end != L->file_size)
    return false;
  L->segment_payload = seg.payload;
  L->segment_end = seg.end;
  L->segment_size_pos = seg.size_pos;

  long long pos = seg.payload;
  while (pos < seg.end) {
    WElement e;
    if (!WNext(d, pos, seg.end, &e))
      return false;
    L->top_elements.push_back(e);

    switch (e.id) {
      case libwebm::kMkvSeekHead: {
        L->seek_start = e.start;
        L->seek_end = e.end;
        long long sp = e.payload;
        while (sp < e.end) {
          WElement seek;
          if (!WNext(d, sp, e.end, &seek) || seek.id != libwebm::kMkvSeek)
            return false;
          uint32_t sid = 0;
          uint64_t spos = 0;
          bool have_id = false, have_pos = false;
          long long cp = seek.payload;
          while (cp < seek.end) {
            WElement sc;
            if (!WNext(d, cp, seek.end, &sc))
              return false;
            if (sc.id == libwebm::kMkvSeekID) {
              sid = static_cast<uint32_t>(WUint(d, sc));
              have_id = true;
            } else if (sc.id == libwebm::kMkvSeekPosition) {
              spos = WUint(d, sc);
              have_pos = true;
            }
            cp = sc.end;
          }
          if (!have_id || !have_pos)
            return false;
          L->seek_entries.push_back(std::make_pair(sid, spos));
          sp = seek.end;
        }
        break;
      }
      case libwebm::kMkvInfo: {
        L->info_start = e.start;
        long long ip = e.payload;
        while (ip < e.end) {
          WElement ic;
          if (!WNext(d, ip, e.end, &ic))
            return false;
          if (ic.id == libwebm::kMkvTimecodeScale) {
            L->scale = WUint(d, ic);
            L->scale_elem_start = ic.start;
            L->scale_elem_end = ic.end;
          } else if (ic.id == libwebm::kMkvDuration) {
            L->duration_tc = WFloat(d, ic);
            L->has_duration = true;
            L->duration_pos = ic.start;
            L->duration_end = ic.end;
          }
          ip = ic.end;
        }
        break;
      }
      case libwebm::kMkvTracks:
        L->tracks_start = e.start;
        L->tracks_end = e.end;
        break;
      case libwebm::kMkvCluster: {
        WCluster cl;
        cl.start = e.start;
        cl.end = e.end;
        long long cp = e.payload;
        while (cp < e.end) {
          WElement ce;
          if (!WNext(d, cp, e.end, &ce))
            return false;
          if (ce.id == libwebm::kMkvTimecode) {
            cl.timecode = WUint(d, ce);
          } else if (ce.id == libwebm::kMkvSimpleBlock) {
            WBlock b;
            if (!WParseBlockHeader(d, ce, L->scale, cl.timecode, &b))
              return false;
            cl.blocks.push_back(b);
          } else if (ce.id == libwebm::kMkvBlockGroup) {
            long long bp = ce.payload;
            while (bp < ce.end) {
              WElement be;
              if (!WNext(d, bp, ce.end, &be))
                return false;
              if (be.id == libwebm::kMkvBlock) {
                WBlock b;
                if (!WParseBlockHeader(d, be, L->scale, cl.timecode, &b))
                  return false;
                cl.blocks.push_back(b);
              } else if (be.id == libwebm::kMkvBlockAdditions) {
                return false;
              }
              bp = be.end;
            }
          }
          cp = ce.end;
        }
        if (cl.blocks.empty())
          return false;
        L->clusters.push_back(cl);
        break;
      }
      case libwebm::kMkvCues: {
        L->cues_start = e.start;
        L->cues_end = e.end;
        long long cp = e.payload;
        while (cp < e.end) {
          WElement point;
          if (!WNext(d, cp, e.end, &point) ||
              point.id != libwebm::kMkvCuePoint)
            return false;
          WCue cue;
          cue.block_number = 1;
          int positions = 0;
          long long pp = point.payload;
          while (pp < point.end) {
            WElement pe;
            if (!WNext(d, pp, point.end, &pe))
              return false;
            if (pe.id == libwebm::kMkvCueTime) {
              cue.time_tc = WUint(d, pe);
            } else if (pe.id == libwebm::kMkvCueTrackPositions) {
              ++positions;
              long long tp = pe.payload;
              while (tp < pe.end) {
                WElement te;
                if (!WNext(d, tp, pe.end, &te))
                  return false;
                if (te.id == libwebm::kMkvCueTrack)
                  cue.track = WUint(d, te);
                else if (te.id == libwebm::kMkvCueClusterPosition)
                  cue.cluster_pos = WUint(d, te);
                else if (te.id == libwebm::kMkvCueBlockNumber)
                  cue.block_number = WUint(d, te);
                tp = te.end;
              }
            }
            pp = pe.end;
          }
          if (positions != 1 || cue.track == 0)
            return false;
          L->cues.push_back(cue);
          cp = point.end;
        }
        break;
      }
      default:
        break;  // walker is permissive; InitAppend is the strict gate
    }
    pos = e.end;
  }

  // SeekHead reservation span includes the trailing Void filler.
  for (size_t i = 0; i + 1 < L->top_elements.size(); ++i) {
    if (L->top_elements[i].id == libwebm::kMkvSeekHead &&
        L->top_elements[i + 1].id == libwebm::kMkvVoid) {
      L->seek_region_end = L->top_elements[i + 1].end;
      break;
    }
  }
  if (L->seek_region_end < 0)
    L->seek_region_end = L->seek_end;

  return L->cues_end == L->segment_end && !L->cues.empty() &&
         !L->clusters.empty();
}

// ---------------------------------------------------------------------------
// mkvparser cross-check
// ---------------------------------------------------------------------------

struct PBlock {
  uint64_t track;
  uint64_t ns;
  long long cluster_pos;
  Bytes payload;
};

struct PCue {
  long long time_tc;
  long long track;
  long long cpos;
  long long block;
};

struct PParse {
  bool ok = false;
  uint64_t scale = 0;
  long long duration_ns = 0;
  int clusters = 0;
  std::vector<PBlock> blocks;
  std::vector<PCue> cues;
};

bool ParseWithMkvParser(const std::string& path, uint64_t video_track,
                        PParse* out) {
  FILE* fp = std::fopen(path.c_str(), "rb");
  if (!fp)
    return false;
  mkvparser::MkvReader reader(fp);

  mkvparser::EBMLHeader header;
  long long parse_pos = 0;
  if (header.Parse(&reader, parse_pos) != 0) {
    std::fclose(fp);
    return false;
  }
  mkvparser::Segment* raw = NULL;
  if (mkvparser::Segment::CreateInstance(&reader, parse_pos, raw) != 0) {
    std::fclose(fp);
    return false;
  }
  std::unique_ptr<mkvparser::Segment> seg(raw);
  if (seg->Load() != 0) {
    std::fclose(fp);
    return false;
  }

  out->scale = static_cast<uint64_t>(seg->GetInfo()->GetTimeCodeScale());
  out->duration_ns = seg->GetDuration();

  for (const mkvparser::Cluster* c = seg->GetFirst(); c && !c->EOS();
       c = seg->GetNext(c)) {
    ++out->clusters;
    const mkvparser::BlockEntry* entry = NULL;
    if (c->GetFirst(entry) != 0) {
      std::fclose(fp);
      return false;
    }
    for (; entry && !entry->EOS();) {
      const mkvparser::Block* block = entry->GetBlock();
      if (!block || block->GetFrameCount() != 1 ||
          block->GetLacing() != mkvparser::Block::kLacingNone) {
        std::fclose(fp);
        return false;
      }
      const mkvparser::Block::Frame& frame = block->GetFrame(0);
      PBlock pb;
      pb.track = static_cast<uint64_t>(block->GetTrackNumber());
      pb.ns = static_cast<uint64_t>(block->GetTime(c));
      pb.cluster_pos = c->GetPosition();
      pb.payload.resize(static_cast<size_t>(frame.len));
      if (frame.Read(&reader, pb.payload.data()) != 0) {
        std::fclose(fp);
        return false;
      }
      out->blocks.push_back(std::move(pb));

      const mkvparser::BlockEntry* next = NULL;
      if (c->GetNext(entry, next) != 0) {
        std::fclose(fp);
        return false;
      }
      entry = next;
    }
  }

  const mkvparser::Cues* cues = seg->GetCues();
  if (cues) {
    while (!cues->DoneParsing()) {
      if (!cues->LoadCuePoint())
        break;
    }
    const mkvparser::Track* video =
        seg->GetTracks()->GetTrackByNumber(static_cast<long long>(video_track));
    for (const mkvparser::CuePoint* cp = cues->GetFirst(); cp;
         cp = cues->GetNext(cp)) {
      PCue pc;
      pc.time_tc = cp->GetTimeCode();
      pc.track = 0;
      pc.cpos = 0;
      pc.block = 1;
      const mkvparser::CuePoint::TrackPosition* tp =
          video ? cp->Find(video) : NULL;
      if (tp) {
        pc.track = tp->m_track;
        pc.cpos = tp->m_pos;
        pc.block = tp->m_block;
      }
      out->cues.push_back(pc);
    }
  }

  std::fclose(fp);
  out->ok = true;
  return true;
}

// Compares a mkvparser parse against the independent walk and the full
// expected (track, ns) -> payload plan. Also verifies that every parsed cue
// really addresses the block ordinal it names inside its cluster.
bool VerifyParse(const WLayout& w, const PParse& p, uint64_t scale,
                 uint64_t video_track, int expected_clusters,
                 size_t expected_blocks, size_t expected_cues,
                 const std::map<std::pair<uint64_t, uint64_t>, Bytes>& expected) {
  if (!p.ok || p.scale != scale || p.clusters != expected_clusters ||
      p.blocks.size() != expected_blocks || p.cues.size() != expected_cues) {
    std::fprintf(stderr,
                 "VerifyParse counts: ok=%d scale=%llu/%llu clusters=%d/%d "
                 "blocks=%zu/%zu cues=%zu/%zu\n",
                 p.ok ? 1 : 0,
                 (unsigned long long)p.scale, (unsigned long long)scale,
                 p.clusters, expected_clusters, p.blocks.size(),
                 expected_blocks, p.cues.size(), expected_cues);
    return false;
  }

  for (size_t i = 0; i < p.blocks.size(); ++i) {
    const PBlock& b = p.blocks[i];
    std::map<std::pair<uint64_t, uint64_t>, Bytes>::const_iterator it =
        expected.find(std::make_pair(b.track, b.ns));
    if (it == expected.end()) {
      std::fprintf(stderr, "unexpected parsed block track=%llu ns=%llu\n",
                   (unsigned long long)b.track,
                   (unsigned long long)b.ns);
      return false;
    }
    if (it->second != b.payload) {
      std::fprintf(stderr, "payload mismatch track=%llu ns=%llu\n",
                   (unsigned long long)b.track,
                   (unsigned long long)b.ns);
      return false;
    }
  }

  std::map<long long, std::vector<const PBlock*> > by_cluster;
  for (size_t i = 0; i < p.blocks.size(); ++i)
    by_cluster[p.blocks[i].cluster_pos].push_back(&p.blocks[i]);

  for (size_t i = 0; i < p.cues.size(); ++i) {
    const PCue& c = p.cues[i];
    if (static_cast<uint64_t>(c.track) != video_track)
      return false;
    std::map<long long, std::vector<const PBlock*> >::iterator it =
        by_cluster.find(c.cpos);
    if (it == by_cluster.end())
      return false;
    const std::vector<const PBlock*>& blocks = it->second;
    if (c.block < 1 || static_cast<size_t>(c.block) > blocks.size())
      return false;
    const PBlock* target = blocks[static_cast<size_t>(c.block) - 1];
    if (target->track != video_track ||
        target->ns != static_cast<uint64_t>(c.time_tc) * scale)
      return false;

    bool in_walk = false;
    for (size_t j = 0; j < w.cues.size(); ++j) {
      const WCue& q = w.cues[j];
      if (q.time_tc == static_cast<uint64_t>(c.time_tc) &&
          q.track == static_cast<uint64_t>(c.track) &&
          q.cluster_pos == static_cast<uint64_t>(c.cpos) &&
          q.block_number == static_cast<uint64_t>(c.block)) {
        in_walk = true;
        break;
      }
    }
    if (!in_walk)
      return false;
  }
  return true;
}

// ---------------------------------------------------------------------------
// Failure-injection readers/writers
// ---------------------------------------------------------------------------

// Reader backed by an in-memory snapshot; optionally rejects reads after a
// number of successful calls or makes Length fail.
class FailReader : public mkvparser::IMkvReader {
 public:
  FailReader(const Bytes& bytes, int fail_after_reads, bool fail_length)
      : bytes_(bytes),
        fail_after_(fail_after_reads),
        fail_length_(fail_length),
        calls_(0) {}

  int Read(long long pos, long len, unsigned char* out) override {
    ++calls_;
    if (fail_after_ >= 0 && calls_ > fail_after_)
      return -1;
    if (pos < 0 || len < 0 ||
        static_cast<uint64_t>(pos) + static_cast<uint64_t>(len) >
            static_cast<uint64_t>(bytes_.size()))
      return -1;
    if (len > 0)
      std::memcpy(out, bytes_.data() + static_cast<size_t>(pos),
                  static_cast<size_t>(len));
    return 0;
  }

  int Length(long long* total, long long* available) override {
    if (fail_length_)
      return -1;
    if (total)
      *total = static_cast<long long>(bytes_.size());
    if (available)
      *available = static_cast<long long>(bytes_.size());
    return 0;
  }

  int calls() const { return calls_; }

 private:
  const Bytes& bytes_;
  int fail_after_;
  bool fail_length_;
  int calls_;
};

// Reader that fails any Read overlapping a forbidden byte interval (the old
// frame payload ranges). Used to prove InitAppend never reads payloads.
class GuardReader : public mkvparser::IMkvReader {
 public:
  GuardReader(const Bytes& bytes,
              const std::vector<std::pair<long long, long long> >& forbidden)
      : bytes_(bytes), forbidden_(forbidden), violations_(0) {}

  int Read(long long pos, long len, unsigned char* out) override {
    if (pos < 0 || len < 0 ||
        static_cast<uint64_t>(pos) + static_cast<uint64_t>(len) >
            static_cast<uint64_t>(bytes_.size()))
      return -1;
    for (size_t i = 0; i < forbidden_.size(); ++i) {
      const long long a = forbidden_[i].first;
      const long long b = forbidden_[i].second;
      if (pos < b && pos + len > a) {
        ++violations_;
        return -1;
      }
    }
    if (len > 0)
      std::memcpy(out, bytes_.data() + static_cast<size_t>(pos),
                  static_cast<size_t>(len));
    return 0;
  }

  int Length(long long* total, long long* available) override {
    if (total)
      *total = static_cast<long long>(bytes_.size());
    if (available)
      *available = static_cast<long long>(bytes_.size());
    return 0;
  }

  int violations() const { return violations_; }

 private:
  const Bytes& bytes_;
  const std::vector<std::pair<long long, long long> >& forbidden_;
  int violations_;
};

// File-backed writer with selective failure injection.
class FaultWriter : public mkvmuxer::IMkvWriter {
 public:
  explicit FaultWriter(FILE* fp)
      : fp_(fp), pos_(0), calls_(0), fail_all_(false), armed_len_(false),
        fail_seek_(false), fail_len_(0), fail_after_calls_(-1) {
    pos_ = std::ftell(fp_);
  }

  mkvmuxer::int32 Write(const void* buf, mkvmuxer::uint32 len) override {
    ++calls_;
    if (fail_all_)
      return -1;
    if (armed_len_ && len == fail_len_)
      return -1;
    if (fail_after_calls_ >= 0 &&
        static_cast<size_t>(calls_) > static_cast<size_t>(fail_after_calls_))
      return -1;
    if (len > 0 && std::fwrite(buf, 1, len, fp_) != len)
      return -1;
    pos_ += static_cast<mkvmuxer::int64>(len);
    return 0;
  }

  mkvmuxer::int64 Position() const override { return pos_; }

  mkvmuxer::int32 Position(mkvmuxer::int64 position) override {
    if (fail_seek_)
      return -1;
    if (std::fseek(fp_, static_cast<long>(position), SEEK_SET) != 0)
      return -1;
    pos_ = position;
    return 0;
  }

  bool Seekable() const override { return true; }
  void ElementStartNotify(mkvmuxer::uint64, mkvmuxer::int64) override {}

  void FailAll() { fail_all_ = true; }
  void ArmFailLength(mkvmuxer::uint32 len) {
    fail_len_ = len;
    armed_len_ = true;
  }
  void FailSeek() { fail_seek_ = true; }
  size_t calls() const { return calls_; }

 private:
  FILE* fp_;
  mkvmuxer::int64 pos_;
  size_t calls_;
  bool fail_all_;
  bool armed_len_;
  bool fail_seek_;
  mkvmuxer::uint32 fail_len_;
  int fail_after_calls_;
};

// ---------------------------------------------------------------------------
// Shared scenario frame plans
// ---------------------------------------------------------------------------

std::vector<FramePlan> MainOldFrames() {
  std::vector<FramePlan> f;
  f.push_back(PlanFrame(2, 0, 30, true, 0x10, 32));
  f.push_back(PlanFrame(1, 0, 10, false, 0x40, 128));
  f.push_back(PlanFrame(1, 10, 10, false, 0x41, 128));
  f.push_back(PlanFrame(1, 20, 10, false, 0x42, 128));
  f.push_back(PlanFrame(2, 30, 30, true, 0x20, 32));
  f.push_back(PlanFrame(1, 30, 10, false, 0x43, 128));
  f.push_back(PlanFrame(1, 40, 10, false, 0x44, 128));
  f.push_back(PlanFrame(1, 50, 10, false, 0x45, 128));
  f.push_back(PlanFrame(2, 60, 30, true, 0x30, 32));
  f.push_back(PlanFrame(1, 60, 10, false, 0x46, 128));
  f.push_back(PlanFrame(1, 70, 10, false, 0x47, 128));
  return f;
}

std::vector<FramePlan> MainRound1Frames() {
  std::vector<FramePlan> f;
  f.push_back(PlanFrame(2, 100, 20, true, 0x50, 32));
  f.push_back(PlanFrame(1, 100, 10, false, 0x60, 128));
  f.push_back(PlanFrame(1, 110, 10, false, 0x61, 128));
  f.push_back(PlanFrame(2, 120, 20, true, 0x51, 32));
  f.push_back(PlanFrame(1, 120, 10, false, 0x62, 128));
  f.push_back(PlanFrame(1, 130, 10, false, 0x63, 128));
  return f;
}

std::vector<FramePlan> MainRound2Frames() {
  std::vector<FramePlan> f;
  f.push_back(PlanFrame(2, 160, 20, true, 0x70, 32));
  f.push_back(PlanFrame(1, 160, 10, false, 0x80, 128));
  f.push_back(PlanFrame(1, 170, 10, false, 0x81, 128));
  f.push_back(PlanFrame(2, 180, 20, true, 0x71, 32));
  f.push_back(PlanFrame(1, 180, 10, false, 0x82, 128));
  f.push_back(PlanFrame(1, 190, 10, false, 0x83, 128));
  return f;
}

void AddPlanMap(std::map<std::pair<uint64_t, uint64_t>, Bytes>* map,
                const std::vector<FramePlan>& frames, uint64_t scale) {
  for (size_t i = 0; i < frames.size(); ++i) {
    const FramePlan& f = frames[i];
    (*map)[std::make_pair(static_cast<uint64_t>(f.track), f.TimestampNs(scale))] =
        f.payload;
  }
}

// Checks the restored in-memory track configuration after InitAppend.
bool CheckRestoredTracks(Segment* seg, const MkConfig& cfg) {
  Track* video = seg->GetTrackByNumber(cfg.video_number);
  if (!video)
    return false;
  if (std::strcmp(video->codec_id(),
                  cfg.vp9 ? mkvmuxer::Tracks::kVp9CodecId
                          : mkvmuxer::Tracks::kVp8CodecId) != 0)
    return false;
  if (video->uid() != cfg.video_uid)
    return false;
  if (video->default_duration() != cfg.video_default_dur_ticks * cfg.scale)
    return false;
  if (video->codec_delay() != cfg.video_delay_ticks * cfg.scale)
    return false;
  if (video->seek_pre_roll() != cfg.video_preroll_ticks * cfg.scale)
    return false;
  if (video->codec_private_length() != cfg.video_private_len)
    return false;
  const uint8_t* vp = video->codec_private();
  if (!vp)
    return false;
  Bytes expected_vpriv = MakeCodecPrivate(0x56, cfg.video_private_len);
  if (cfg.video_private_len > 0 &&
      std::memcmp(vp, expected_vpriv.data(), cfg.video_private_len) != 0)
    return false;
  VideoTrack* vt = dynamic_cast<VideoTrack*>(video);
  if (!vt || vt->width() != static_cast<uint64_t>(cfg.width) ||
      vt->height() != static_cast<uint64_t>(cfg.height) ||
      vt->display_width() != static_cast<uint64_t>(cfg.display_width) ||
      vt->display_height() != static_cast<uint64_t>(cfg.display_height))
    return false;

  if (cfg.with_audio) {
    Track* audio = seg->GetTrackByNumber(cfg.audio_number);
    if (!audio)
      return false;
    if (std::strcmp(audio->codec_id(),
                    cfg.opus_audio ? mkvmuxer::Tracks::kOpusCodecId
                                   : mkvmuxer::Tracks::kVorbisCodecId) != 0)
      return false;
    if (audio->uid() != cfg.audio_uid)
      return false;
    if (audio->default_duration() != cfg.audio_default_dur_ticks * cfg.scale)
      return false;
    if (audio->codec_delay() != cfg.audio_delay_ticks * cfg.scale)
      return false;
    if (audio->seek_pre_roll() != cfg.audio_preroll_ticks * cfg.scale)
      return false;
    if (audio->codec_private_length() != cfg.audio_private_len)
      return false;
    const uint8_t* ap = audio->codec_private();
    if (!ap)
      return false;
    if (cfg.opus_audio && cfg.audio_private_len >= 8) {
      if (std::memcmp(ap, "OpusHead", 8) != 0)
        return false;
    } else {
      Bytes expected_apriv = MakeCodecPrivate(0xAA, cfg.audio_private_len);
      if (cfg.audio_private_len > 0 &&
          std::memcmp(ap, expected_apriv.data(), cfg.audio_private_len) != 0)
        return false;
    }
    AudioTrack* at = dynamic_cast<AudioTrack*>(audio);
    if (!at || at->channels() != static_cast<uint64_t>(cfg.channels) ||
        at->sample_rate() != cfg.sample_rate)
      return false;
  }
  if (seg->GetSegmentInfo()->timecode_scale() != cfg.scale)
    return false;
  return true;
}

}  // namespace

// ===========================================================================
// Reopen group
// ===========================================================================

// Full happy path: non-default timebase, VP9 + Vorbis with all metadata, two
// append rounds across two fresh resume sessions, then mkvparser + independent
// EBML verification of byte-preserved old clusters/Tracks, merged cues and
// header backfills.
static int CaseReopenTwoRounds(void) {
  const std::string path = TempPath("two_rounds");
  const MkConfig cfg;  // kTickNs scale, VP9 + Vorbis, explicit numbers/metadata
  std::vector<FramePlan> old_frames = MainOldFrames();
  std::vector<FramePlan> r1 = MainRound1Frames();
  std::vector<FramePlan> r2 = MainRound2Frames();

  TASK_CHECK(BuildMkFile(path, cfg, old_frames));

  Bytes old_bytes;
  TASK_CHECK(ReadFile(path, &old_bytes));
  WLayout w0;
  TASK_CHECK(WalkLayout(old_bytes, &w0));
  TASK_CHECK(w0.scale == kTickNs);
  TASK_CHECK(w0.cues.size() == 3);
  TASK_CHECK(w0.clusters.size() == 3);
  TASK_CHECK(w0.duration_tc > 99.0 && w0.duration_tc < 101.0);  // 100 tc

  std::map<std::pair<uint64_t, uint64_t>, Bytes> expected;
  AddPlanMap(&expected, old_frames, cfg.scale);
  AddPlanMap(&expected, r1, cfg.scale);
  AddPlanMap(&expected, r2, cfg.scale);

  // ---- Resume round 1 ----------------------------------------------------
  {
    ResumeSession resume;
    TASK_CHECK(resume.OpenFile(path));
    TASK_CHECK(resume.writer()->Position() ==
               static_cast<mkvmuxer::int64>(old_bytes.size()));
    TASK_CHECK(CheckRestoredTracks(resume.seg(), cfg));
    resume.ReleaseReader();  // reader must be releasable right after InitAppend

    for (size_t i = 0; i < r1.size(); ++i)
      TASK_CHECK(AddPlanned(resume.seg(), cfg.scale, r1[i]));
    TASK_CHECK(resume.Finalize());
  }

  Bytes after_r1;
  TASK_CHECK(ReadFile(path, &after_r1));
  WLayout w1;
  TASK_CHECK(WalkLayout(after_r1, &w1));
  TASK_CHECK(w1.cues.size() == 5);  // 3 old + 2 new keyframes
  TASK_CHECK(w1.clusters.size() == 5);
  TASK_CHECK(w1.duration_tc > 139.0 && w1.duration_tc < 141.0);

  // ---- Resume round 2 with a brand new reader/writer/Segment --------------
  {
    ResumeSession resume;
    TASK_CHECK(resume.OpenFile(path));
    TASK_CHECK(CheckRestoredTracks(resume.seg(), cfg));
    resume.ReleaseReader();

    for (size_t i = 0; i < r2.size(); ++i)
      TASK_CHECK(AddPlanned(resume.seg(), cfg.scale, r2[i]));
    TASK_CHECK(resume.Finalize());
  }

  // ---- Independent EBML verification of the final file -------------------
  Bytes final_bytes;
  TASK_CHECK(ReadFile(path, &final_bytes));
  WLayout wf;
  TASK_CHECK(WalkLayout(final_bytes, &wf));

  TASK_CHECK(static_cast<long long>(final_bytes.size()) == wf.file_size);
  TASK_CHECK(wf.segment_end == wf.file_size);
  TASK_CHECK(wf.cues_end == wf.file_size);  // Cues at the real EOF, no residue

  // EBML header and the TimecodeScale element are untouched.
  TASK_CHECK(std::memcmp(final_bytes.data(), old_bytes.data(),
                         static_cast<size_t>(w0.ebml_end)) == 0);
  TASK_CHECK(wf.scale_elem_start == w0.scale_elem_start);
  TASK_CHECK(wf.scale_elem_end == w0.scale_elem_end);
  TASK_CHECK(std::memcmp(final_bytes.data() + wf.scale_elem_start,
                         old_bytes.data() + w0.scale_elem_start,
                         static_cast<size_t>(w0.scale_elem_end -
                                             w0.scale_elem_start)) == 0);

  // Tracks element bytes are preserved in place.
  TASK_CHECK(wf.tracks_start == w0.tracks_start);
  TASK_CHECK(wf.tracks_end == w0.tracks_end);
  TASK_CHECK(std::memcmp(final_bytes.data() + wf.tracks_start,
                         old_bytes.data() + w0.tracks_start,
                         static_cast<size_t>(w0.tracks_end -
                                             w0.tracks_start)) == 0);

  // Every old cluster keeps its exact position and bytes.
  TASK_CHECK(wf.clusters.size() == 7);
  for (size_t i = 0; i < w0.clusters.size(); ++i) {
    const WCluster& old_c = w0.clusters[i];
    const WCluster& new_c = wf.clusters[i];
    TASK_CHECK(new_c.start == old_c.start);
    TASK_CHECK(new_c.end == old_c.end);
    TASK_CHECK(std::memcmp(final_bytes.data() + old_c.start,
                           old_bytes.data() + old_c.start,
                           static_cast<size_t>(old_c.end - old_c.start)) == 0);
  }

  // Old cue points survive with identical values and still name old clusters.
  for (size_t i = 0; i < w0.cues.size(); ++i) {
    bool found = false;
    for (size_t j = 0; j < wf.cues.size(); ++j) {
      const WCue& a = w0.cues[i];
      const WCue& b = wf.cues[j];
      if (a.time_tc == b.time_tc && a.track == b.track &&
          a.cluster_pos == b.cluster_pos && a.block_number == b.block_number) {
        found = true;
        break;
      }
    }
    TASK_CHECK(found);
  }
  // The first new cluster starts exactly where the old Cues element began.
  TASK_CHECK(static_cast<long long>(wf.clusters[3].start) == w0.cues_start);
  // New cue points all target clusters in the appended region.
  for (size_t i = w0.cues.size(); i < wf.cues.size(); ++i) {
    const WCue& cue = wf.cues[i];
    bool targets_new_cluster = false;
    for (size_t c = 3; c < wf.clusters.size(); ++c) {
      if (wf.clusters[c].start - wf.segment_payload == cue.cluster_pos) {
        targets_new_cluster = true;
        break;
      }
    }
    TASK_CHECK(targets_new_cluster);
  }

  // SeekHead: Info/Tracks/old-Cluster entries keep their positions; Cues points
  // at the new tail index; reservation span is unchanged.
  TASK_CHECK(wf.seek_entries.size() == 4);
  uint64_t seek_info = 0, seek_tracks = 0, seek_cluster = 0, seek_cues = 0;
  for (size_t i = 0; i < wf.seek_entries.size(); ++i) {
    if (wf.seek_entries[i].first == libwebm::kMkvInfo)
      seek_info = wf.seek_entries[i].second;
    else if (wf.seek_entries[i].first == libwebm::kMkvTracks)
      seek_tracks = wf.seek_entries[i].second;
    else if (wf.seek_entries[i].first == libwebm::kMkvCluster)
      seek_cluster = wf.seek_entries[i].second;
    else if (wf.seek_entries[i].first == libwebm::kMkvCues)
      seek_cues = wf.seek_entries[i].second;
  }
  TASK_CHECK(seek_info ==
             static_cast<uint64_t>(w0.info_start - w0.segment_payload));
  TASK_CHECK(seek_tracks ==
             static_cast<uint64_t>(w0.tracks_start - w0.segment_payload));
  TASK_CHECK(seek_cluster ==
             static_cast<uint64_t>(w0.clusters[0].start -
                                   w0.segment_payload));
  TASK_CHECK(seek_cues == static_cast<uint64_t>(wf.cues_start -
                                                 wf.segment_payload));
  TASK_CHECK(wf.seek_region_end - wf.seek_start ==
             w0.seek_region_end - w0.seek_start);

  // Final Duration is max(old 100 tc, appended endpoints up to 200 tc).
  TASK_CHECK(wf.has_duration);
  TASK_CHECK(wf.duration_tc > 199.5 && wf.duration_tc < 200.5);

  // Segment size field spans to the real EOF (8-byte coded size at size_pos).
  {
    bool unknown = false;
    int len = 0;
    uint64_t coded_size = 0;
    TASK_CHECK(WReadSize(final_bytes, wf.segment_size_pos, &coded_size, &len,
                         &unknown));
    TASK_CHECK(!unknown);
    TASK_CHECK(coded_size ==
               static_cast<uint64_t>(wf.file_size - wf.segment_payload));
  }

  // ---- mkvparser cross-check --------------------------------------------
  PParse parsed;
  TASK_CHECK(ParseWithMkvParser(path, cfg.video_number, &parsed));
  TASK_CHECK(VerifyParse(wf, parsed, cfg.scale, cfg.video_number,
                         /*expected_clusters=*/7,
                         /*expected_blocks=*/23,
                         /*expected_cues=*/7, expected));
  TASK_CHECK(parsed.duration_ns ==
             static_cast<long long>(200 * cfg.scale));

  RemoveFile(path);
  return 0;
}

// No new frames: Finalize on a resumed Segment must succeed and leave the file
// byte-for-byte identical. A further resume with frames still works.
static int CaseReopenNoAppendIdentical(void) {
  const std::string path = TempPath("no_append");
  MkConfig cfg;
  cfg.display_width = 0;
  cfg.display_height = 0;
  std::vector<FramePlan> frames;
  frames.push_back(PlanFrame(2, 0, 20, true, 0x10, 32));
  frames.push_back(PlanFrame(1, 0, 10, false, 0x40, 64));
  frames.push_back(PlanFrame(1, 10, 10, false, 0x41, 64));
  frames.push_back(PlanFrame(2, 20, 20, true, 0x20, 32));
  frames.push_back(PlanFrame(1, 20, 10, false, 0x42, 64));
  TASK_CHECK(BuildMkFile(path, cfg, frames));

  Bytes before;
  TASK_CHECK(ReadFile(path, &before));

  {
    ResumeSession resume;
    TASK_CHECK(resume.OpenFile(path));
    TASK_CHECK(resume.writer()->Position() ==
               static_cast<mkvmuxer::int64>(before.size()));
    TASK_CHECK(resume.seg() != NULL);
    TASK_CHECK(resume.Finalize());  // no AddGenericFrame calls
  }

  Bytes after;
  TASK_CHECK(ReadFile(path, &after));
  TASK_CHECK(after == before);  // file unchanged byte for byte

  // The no-op resume did not burn the file: another session can append.
  std::vector<FramePlan> extra;
  extra.push_back(PlanFrame(2, 100, 20, true, 0x90, 32));
  extra.push_back(PlanFrame(1, 100, 10, false, 0x91, 64));
  {
    ResumeSession resume;
    TASK_CHECK(resume.OpenFile(path));
    TASK_CHECK(CheckRestoredTracks(resume.seg(), cfg));
    for (size_t i = 0; i < extra.size(); ++i)
      TASK_CHECK(AddPlanned(resume.seg(), cfg.scale, extra[i]));
    TASK_CHECK(resume.Finalize());
  }
  Bytes final_bytes;
  TASK_CHECK(ReadFile(path, &final_bytes));
  WLayout w;
  TASK_CHECK(WalkLayout(final_bytes, &w));
  TASK_CHECK(w.cues.size() == 3);  // 2 old key cues + 1 new
  TASK_CHECK(w.clusters.size() == 3);
  PParse parsed;
  TASK_CHECK(ParseWithMkvParser(path, cfg.video_number, &parsed));
  std::map<std::pair<uint64_t, uint64_t>, Bytes> expected;
  AddPlanMap(&expected, frames, cfg.scale);
  AddPlanMap(&expected, extra, cfg.scale);
  TASK_CHECK(VerifyParse(w, parsed, cfg.scale, cfg.video_number, 3, 7, 3,
                        expected));

  RemoveFile(path);
  return 0;
}

// A reader that forbids reads inside old frame payload ranges must be usable
// by InitAppend: the implementation reads only metadata and block headers.
static int CaseReopenGuardReader(void) {
  const std::string path = TempPath("guard_reader");
  MkConfig cfg;
  cfg.display_width = 0;
  cfg.display_height = 0;
  std::vector<FramePlan> frames = MainOldFrames();
  TASK_CHECK(BuildMkFile(path, cfg, frames));

  Bytes bytes;
  TASK_CHECK(ReadFile(path, &bytes));
  WLayout w0;
  TASK_CHECK(WalkLayout(bytes, &w0));

  std::vector<std::pair<long long, long long> > forbidden;
  for (size_t c = 0; c < w0.clusters.size(); ++c) {
    for (size_t b = 0; b < w0.clusters[c].blocks.size(); ++b) {
      const WBlock& blk = w0.clusters[c].blocks[b];
      forbidden.push_back(std::make_pair(blk.payload_start, blk.payload_end));
    }
  }
  TASK_CHECK(!forbidden.empty());

  // The guard itself must actually reject a payload read.
  {
    GuardReader probe(bytes, forbidden);
    const WBlock& first = w0.clusters[0].blocks[0];
    unsigned char tmp[4] = {0};
    TASK_CHECK(probe.Read(first.payload_start, 4, tmp) == -1);
    TASK_CHECK(probe.violations() == 1);
  }

  FILE* wf = std::fopen(path.c_str(), "r+b");
  TASK_CHECK(wf != NULL);
  TASK_CHECK(std::fseek(wf, 0, SEEK_END) == 0);
  MkvWriter writer(wf);
  Segment seg;
  GuardReader guard(bytes, forbidden);
  TASK_CHECK(seg.InitAppend(&guard, &writer));
  TASK_CHECK(guard.violations() == 0);  // InitAppend never touched payloads

  std::vector<FramePlan> extra;
  extra.push_back(PlanFrame(2, 100, 20, true, 0xA0, 32));
  extra.push_back(PlanFrame(1, 100, 10, false, 0xA1, 128));
  extra.push_back(PlanFrame(1, 110, 10, false, 0xA2, 128));
  for (size_t i = 0; i < extra.size(); ++i)
    TASK_CHECK(AddPlanned(&seg, cfg.scale, extra[i]));
  TASK_CHECK(seg.Finalize());
  std::fclose(wf);

  Bytes final_bytes;
  TASK_CHECK(ReadFile(path, &final_bytes));
  WLayout wf_layout;
  TASK_CHECK(WalkLayout(final_bytes, &wf_layout));
  TASK_CHECK(wf_layout.cues.size() == 4);  // 3 old + 1 new key
  PParse parsed;
  TASK_CHECK(ParseWithMkvParser(path, cfg.video_number, &parsed));
  std::map<std::pair<uint64_t, uint64_t>, Bytes> expected;
  AddPlanMap(&expected, frames, cfg.scale);
  AddPlanMap(&expected, extra, cfg.scale);
  // 3 old clusters + one new cluster (single new video key; the two audio
  // frames are staged and drained into it at Finalize) = 4 clusters.
  TASK_CHECK(VerifyParse(wf_layout, parsed, cfg.scale, cfg.video_number, 4,
                        14, 4, expected));

  RemoveFile(path);
  return 0;
}

// VP8 + Opus with the default timecode scale, plus metadata restore and one
// resume round.
static int CaseReopenVp8OpusDefaultScale(void) {
  const std::string path = TempPath("vp8_opus");
  MkConfig cfg;
  cfg.scale = kDefaultScale;  // 1 ms ticks
  cfg.vp9 = false;
  cfg.opus_audio = true;
  cfg.audio_private_len = 19;  // "OpusHead" + extras
  cfg.video_default_dur_ticks = 40;
  cfg.audio_default_dur_ticks = 20;
  cfg.video_delay_ticks = 0;
  cfg.video_preroll_ticks = 0;
  cfg.audio_delay_ticks = 0;
  cfg.audio_preroll_ticks = 0;
  cfg.display_width = 0;
  cfg.display_height = 0;

  std::vector<FramePlan> old_frames;
  old_frames.push_back(PlanFrame(2, 0, 40, true, 0x10, 32));
  old_frames.push_back(PlanFrame(1, 0, 20, false, 0x40, 96));
  old_frames.push_back(PlanFrame(1, 20, 20, false, 0x41, 96));
  old_frames.push_back(PlanFrame(2, 40, 40, true, 0x20, 32));
  old_frames.push_back(PlanFrame(1, 40, 20, false, 0x42, 96));
  TASK_CHECK(BuildMkFile(path, cfg, old_frames));

  Bytes old_bytes;
  TASK_CHECK(ReadFile(path, &old_bytes));
  WLayout w0;
  TASK_CHECK(WalkLayout(old_bytes, &w0));
  TASK_CHECK(w0.scale == kDefaultScale);

  std::vector<FramePlan> extra;
  extra.push_back(PlanFrame(2, 100, 40, true, 0xB0, 32));
  extra.push_back(PlanFrame(1, 100, 20, false, 0xB1, 96));
  extra.push_back(PlanFrame(1, 120, 20, false, 0xB2, 96));

  {
    ResumeSession resume;
    TASK_CHECK(resume.OpenFile(path));
    TASK_CHECK(CheckRestoredTracks(resume.seg(), cfg));
    for (size_t i = 0; i < extra.size(); ++i)
      TASK_CHECK(AddPlanned(resume.seg(), cfg.scale, extra[i]));
    TASK_CHECK(resume.Finalize());
  }

  Bytes final_bytes;
  TASK_CHECK(ReadFile(path, &final_bytes));
  WLayout w;
  TASK_CHECK(WalkLayout(final_bytes, &w));
  TASK_CHECK(w.cues.size() == 3);
  TASK_CHECK(w.clusters.size() == 3);
  PParse parsed;
  TASK_CHECK(ParseWithMkvParser(path, cfg.video_number, &parsed));
  std::map<std::pair<uint64_t, uint64_t>, Bytes> expected;
  AddPlanMap(&expected, old_frames, cfg.scale);
  AddPlanMap(&expected, extra, cfg.scale);
  TASK_CHECK(VerifyParse(w, parsed, cfg.scale, cfg.video_number, 3, 8, 3,
                        expected));

  RemoveFile(path);
  return 0;
}

// ===========================================================================
// Timeline group
// ===========================================================================

// Every rejected first/late frame must fail without writing or advancing
// state; afterwards legal frames (including ForceNewClusterOnNextFrame and
// tail audio drain) commit and Finalize succeeds.
static int CaseTimelineRejectThenRecover(void) {
  const std::string path = TempPath("reject_recover");
  MkConfig cfg;
  cfg.display_width = 0;
  cfg.display_height = 0;
  std::vector<FramePlan> old_frames;
  old_frames.push_back(PlanFrame(2, 0, 20, true, 0x10, 32));
  old_frames.push_back(PlanFrame(1, 0, 10, false, 0x40, 128));
  old_frames.push_back(PlanFrame(1, 10, 10, false, 0x41, 128));
  old_frames.push_back(PlanFrame(2, 20, 20, true, 0x20, 32));
  old_frames.push_back(PlanFrame(1, 20, 10, false, 0x42, 128));
  old_frames.push_back(PlanFrame(1, 30, 10, false, 0x43, 128));
  TASK_CHECK(BuildMkFile(path, cfg, old_frames));

  Bytes snapshot;
  TASK_CHECK(ReadFile(path, &snapshot));
  WLayout w0;
  TASK_CHECK(WalkLayout(snapshot, &w0));
  const uint64_t old_max_tick = 30;  // last old audio at tick 30

  ResumeSession resume;
  TASK_CHECK(resume.OpenFile(path));
  TASK_CHECK(resume.writer()->Position() ==
             static_cast<mkvmuxer::int64>(snapshot.size()));

  // Helper that builds a fresh Frame with the given parameters.
  struct FSpec {
    unsigned track;
    uint64_t tick;
    uint64_t dur;
    bool key;
    bool set_dur;
    size_t len;
  };
  auto try_reject = [&](const FSpec& s) {
    Frame f;
    Bytes p = MakePayload(static_cast<unsigned char>(s.track), 0x77,
                          s.len ? s.len : 16);
    if (!f.Init(p.data(), p.size()))
      return false;
    f.set_track_number(s.track);
    f.set_timestamp(s.tick * cfg.scale);
    if (s.set_dur)
      f.set_duration(s.dur * cfg.scale);
    f.set_is_key(s.key);
    return resume.seg()->AddGenericFrame(&f);
  };

  // First frame must be a video key.
  TASK_CHECK(try_reject({1, 40, 10, false, true, 64}) == false);  // audio first
  TASK_CHECK(try_reject({2, 40, 10, false, true, 32}) == false);  // video P
  // Timestamp must be strictly greater than every old block timestamp.
  TASK_CHECK(try_reject({2, old_max_tick, 10, true, true, 32}) == false);
  TASK_CHECK(try_reject({2, old_max_tick - 1, 10, true, true, 32}) == false);
  // Duration must be set and positive.
  TASK_CHECK(try_reject({2, 40, 0, true, false, 32}) == false);  // missing
  TASK_CHECK(try_reject({2, 40, 0, true, true, 32}) == false);   // zero
  // Unknown track.
  TASK_CHECK(try_reject({99, 40, 10, true, true, 16}) == false);
  // timestamp + duration overflow.
  {
    Frame f;
    Bytes p = MakePayload(2, 0x78, 16);
    TASK_CHECK(f.Init(p.data(), p.size()));
    f.set_track_number(2);
    f.set_timestamp(UINT64_MAX);
    f.set_duration(1);
    f.set_is_key(true);
    TASK_CHECK(resume.seg()->AddGenericFrame(&f) == false);
  }

  // Rejected calls neither moved the writer nor changed the file.
  TASK_CHECK(resume.writer()->Position() ==
             static_cast<mkvmuxer::int64>(snapshot.size()));
  Bytes still;
  TASK_CHECK(ReadFile(path, &still));
  TASK_CHECK(still == snapshot);

  // The session is still healthy: the legal first video key commits.
  std::vector<FramePlan> committed;
  committed.push_back(PlanFrame(2, 40, 20, true, 0xC0, 32));
  TASK_CHECK(AddPlanned(resume.seg(), cfg.scale, committed.back()));

  // Global non-decreasing ordering among new frames: a regression is rejected
  // and does not advance the boundary.
  TASK_CHECK(try_reject({2, 39, 10, true, true, 32}) == false);
  // Equal timestamps are allowed (non-decreasing).
  committed.push_back(PlanFrame(1, 40, 10, false, 0xC1, 128));
  TASK_CHECK(AddPlanned(resume.seg(), cfg.scale, committed.back()));
  committed.push_back(PlanFrame(1, 41, 10, false, 0xC2, 128));
  TASK_CHECK(AddPlanned(resume.seg(), cfg.scale, committed.back()));

  // Explicit ForceNewClusterOnNextFrame path.
  resume.seg()->ForceNewClusterOnNextFrame();
  committed.push_back(PlanFrame(2, 50, 20, true, 0xC3, 32));
  TASK_CHECK(AddPlanned(resume.seg(), cfg.scale, committed.back()));
  committed.push_back(PlanFrame(1, 50, 10, false, 0xC4, 128));
  TASK_CHECK(AddPlanned(resume.seg(), cfg.scale, committed.back()));
  committed.push_back(PlanFrame(1, 60, 10, false, 0xC5, 128));  // tail drain
  TASK_CHECK(AddPlanned(resume.seg(), cfg.scale, committed.back()));

  TASK_CHECK(resume.Finalize());

  Bytes final_bytes;
  TASK_CHECK(ReadFile(path, &final_bytes));
  WLayout w;
  TASK_CHECK(WalkLayout(final_bytes, &w));
  // Old 2 clusters + the first new cluster (V@40) + forced cluster (V@50).
  TASK_CHECK(w.clusters.size() == 4);
  // Duration endpoint max: V@50+20 = 70 ticks (tail A@60+10 = 70).
  TASK_CHECK(w.duration_tc > 69.5 && w.duration_tc < 70.5);

  PParse parsed;
  TASK_CHECK(ParseWithMkvParser(path, cfg.video_number, &parsed));
  std::map<std::pair<uint64_t, uint64_t>, Bytes> expected;
  AddPlanMap(&expected, old_frames, cfg.scale);
  AddPlanMap(&expected, committed, cfg.scale);
  // old 6 frames + committed 6 frames = 12 blocks; cues: old 2 + new keys
  // V@40 and V@50 = 4.
  TASK_CHECK(VerifyParse(w, parsed, cfg.scale, cfg.video_number, 4, 12, 4,
                        expected));

  RemoveFile(path);
  return 0;
}

// Duration merge must take the maximum of the old serialized Duration and the
// appended endpoints. Here the old Duration (570 tc) dominates the short
// append; the Duration element is rewritten with identical float bytes.
static int CaseTimelineOldDurationDominates(void) {
  const std::string path = TempPath("old_duration");
  MkConfig cfg;
  cfg.display_width = 0;
  cfg.display_height = 0;
  std::vector<FramePlan> old_frames;
  // One long-duration video key at tick 0; audio runs to tick 70. The muxer
  // computes the old Duration as last_timestamp(70) + last direct duration
  // (500) = 570 timecode units.
  old_frames.push_back(PlanFrame(2, 0, 500, true, 0x10, 32));
  for (unsigned t = 0; t <= 70; t += 10)
    old_frames.push_back(PlanFrame(1, t, 10, false,
                                  static_cast<unsigned char>(0x40 + t / 10), 96));
  TASK_CHECK(BuildMkFile(path, cfg, old_frames));

  Bytes old_bytes;
  TASK_CHECK(ReadFile(path, &old_bytes));
  WLayout w0;
  TASK_CHECK(WalkLayout(old_bytes, &w0));
  TASK_CHECK(w0.duration_tc > 569.5 && w0.duration_tc < 570.5);
  TASK_CHECK(w0.cues.size() == 1);  // only the single video key

  std::vector<FramePlan> extra;
  extra.push_back(PlanFrame(2, 100, 10, true, 0xD0, 32));
  extra.push_back(PlanFrame(1, 100, 10, false, 0xD1, 96));
  extra.push_back(PlanFrame(1, 110, 10, false, 0xD2, 96));  // tail endpoint 120

  {
    ResumeSession resume;
    TASK_CHECK(resume.OpenFile(path));
    TASK_CHECK(CheckRestoredTracks(resume.seg(), cfg));
    for (size_t i = 0; i < extra.size(); ++i)
      TASK_CHECK(AddPlanned(resume.seg(), cfg.scale, extra[i]));
    TASK_CHECK(resume.Finalize());
  }

  Bytes final_bytes;
  TASK_CHECK(ReadFile(path, &final_bytes));
  WLayout w;
  TASK_CHECK(WalkLayout(final_bytes, &w));
  TASK_CHECK(w.duration_tc > 569.5 && w.duration_tc < 570.5);
  // The in-place Duration element carries the same float bits.
  TASK_CHECK(w.duration_pos >= 0 && w.duration_end == w.duration_pos + 7);
  TASK_CHECK(std::memcmp(final_bytes.data() + w.duration_pos,
                        old_bytes.data() + w0.duration_pos,
                        static_cast<size_t>(w.duration_end - w.duration_pos)) == 0);

  PParse parsed;
  TASK_CHECK(ParseWithMkvParser(path, cfg.video_number, &parsed));
  TASK_CHECK(parsed.duration_ns == static_cast<long long>(570 * cfg.scale));
  std::map<std::pair<uint64_t, uint64_t>, Bytes> expected;
  AddPlanMap(&expected, old_frames, cfg.scale);
  AddPlanMap(&expected, extra, cfg.scale);
  // old 9 frames (1 video + 8 audio) + 3 new = 12 blocks; cues 1 old + 1 new.
  TASK_CHECK(VerifyParse(w, parsed, cfg.scale, cfg.video_number, 2, 12, 2,
                        expected));

  RemoveFile(path);
  return 0;
}

// ===========================================================================
// Failure group
// ===========================================================================

// Read failures during InitAppend must return false and leave the file bytes
// and the writer position untouched. A Length failure and a garbage file are
// rejected too.
static int CaseFailureInitReadError(void) {
  const std::string path = TempPath("init_read_error");
  MkConfig cfg;
  cfg.display_width = 0;
  cfg.display_height = 0;
  std::vector<FramePlan> frames;
  frames.push_back(PlanFrame(2, 0, 20, true, 0x10, 32));
  frames.push_back(PlanFrame(1, 0, 10, false, 0x40, 64));
  frames.push_back(PlanFrame(2, 20, 20, true, 0x20, 32));
  TASK_CHECK(BuildMkFile(path, cfg, frames));

  Bytes snapshot;
  TASK_CHECK(ReadFile(path, &snapshot));

  // Reader fails after a couple of header reads.
  {
    FILE* wf = std::fopen(path.c_str(), "r+b");
    TASK_CHECK(wf != NULL);
    TASK_CHECK(std::fseek(wf, 0, SEEK_END) == 0);
    MkvWriter writer(wf);
    Segment seg;
    FailReader reader(snapshot, /*fail_after_reads=*/2,
                      /*fail_length=*/false);
    TASK_CHECK(seg.InitAppend(&reader, &writer) == false);
    TASK_CHECK(reader.calls() > 2);
    TASK_CHECK(writer.Position() ==
               static_cast<mkvmuxer::int64>(snapshot.size()));
    std::fclose(wf);

    Bytes now;
    TASK_CHECK(ReadFile(path, &now));
    TASK_CHECK(now == snapshot);
  }

  // Reader whose Length call fails.
  {
    FILE* wf = std::fopen(path.c_str(), "r+b");
    TASK_CHECK(wf != NULL);
    MkvWriter writer(wf);
    Segment seg;
    FailReader reader(snapshot, /*fail_after_reads=*/-1,
                      /*fail_length=*/true);
    TASK_CHECK(seg.InitAppend(&reader, &writer) == false);
    std::fclose(wf);
  }

  // A garbage file is an unsupported layout.
  {
    const std::string bad = TempPath("garbage");
    Bytes junk(128, 0x7F);
    TASK_CHECK(WriteFile(bad, junk));
    ResumeSession resume;
    TASK_CHECK(resume.OpenFile(bad) == false);
    RemoveFile(bad);
  }

  RemoveFile(path);
  return 0;
}

// Layouts outside the supported profile are rejected by InitAppend.
static int CaseFailureUnsupportedLayouts(void) {
  // File containing a Tags element.
  {
    const std::string path = TempPath("with_tags");
    FILE* fp = std::fopen(path.c_str(), "wb");
    TASK_CHECK(fp != NULL);
    MkvWriter writer(fp);
    Segment seg;
    TASK_CHECK(seg.Init(&writer));
    TASK_CHECK(seg.AddVideoTrack(16, 16, 1) == 1);
    mkvmuxer::Tag* tag = seg.AddTag();
    TASK_CHECK(tag != NULL);
    TASK_CHECK(tag->add_simple_tag("TITLE", "not supported"));
    uint8_t data[4] = {0x56, 0x50, 0x38, 0x00};
    TASK_CHECK(seg.AddFrame(data, sizeof(data), 1, 0, true));
    TASK_CHECK(seg.Finalize());
    std::fclose(fp);
    ResumeSession resume;
    TASK_CHECK(resume.OpenFile(path) == false);
    RemoveFile(path);
  }

  // File containing a Chapters element.
  {
    const std::string path = TempPath("with_chapters");
    FILE* fp = std::fopen(path.c_str(), "wb");
    TASK_CHECK(fp != NULL);
    MkvWriter writer(fp);
    Segment seg;
    TASK_CHECK(seg.Init(&writer));
    TASK_CHECK(seg.AddVideoTrack(16, 16, 1) == 1);
    mkvmuxer::Chapter* chapter = seg.AddChapter();
    TASK_CHECK(chapter != NULL);
    TASK_CHECK(chapter->set_id("chapter-1"));
    chapter->set_time(seg, 0, 1000000000ULL);
    TASK_CHECK(chapter->add_string("Chapter", NULL, NULL));
    uint8_t data[4] = {0x56, 0x50, 0x38, 0x00};
    TASK_CHECK(seg.AddFrame(data, sizeof(data), 1, 0, true));
    TASK_CHECK(seg.Finalize());
    std::fclose(fp);
    ResumeSession resume;
    TASK_CHECK(resume.OpenFile(path) == false);
    RemoveFile(path);
  }

  // AV1 track is outside the VP8/VP9 + Vorbis/Opus profile.
  {
    const std::string path = TempPath("av1_track");
    MkConfig cfg;
    cfg.vp9 = false;
    cfg.with_audio = false;
    cfg.video_number = 1;
    cfg.display_width = 0;
    cfg.display_height = 0;
    std::vector<FramePlan> frames;
    frames.push_back(PlanFrame(1, 0, 20, true, 0x10, 8));
    TASK_CHECK(BuildMkFile(path, cfg, frames));
    // Rewrite the codec id to AV1 with a CodecPrivate via a fresh mux? Easier:
    // build directly with the public track setter.
    const std::string path2 = TempPath("av1_track2");
    FILE* fp = std::fopen(path2.c_str(), "wb");
    TASK_CHECK(fp != NULL);
    MkvWriter writer(fp);
    Segment seg;
    TASK_CHECK(seg.Init(&writer));
    TASK_CHECK(seg.AddVideoTrack(16, 16, 1) == 1);
    Track* video = seg.GetTrackByNumber(1);
    TASK_CHECK(video != NULL);
    video->set_codec_id(mkvmuxer::Tracks::kAv1CodecId);
    Bytes priv = MakeCodecPrivate(0x0A, 16);
    TASK_CHECK(video->SetCodecPrivate(priv.data(), priv.size()));
    uint8_t data[8] = {0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    TASK_CHECK(seg.AddFrame(data, sizeof(data), 1, 0, true));
    TASK_CHECK(seg.Finalize());
    std::fclose(fp);
    ResumeSession resume;
    TASK_CHECK(resume.OpenFile(path2) == false);
    RemoveFile(path);
    RemoveFile(path2);
  }

  // Truncated file: element bounds run past EOF.
  {
    const std::string path = TempPath("truncated");
    MkConfig cfg;
    cfg.display_width = 0;
    cfg.display_height = 0;
    std::vector<FramePlan> frames = MainOldFrames();
    TASK_CHECK(BuildMkFile(path, cfg, frames));
    Bytes full;
    TASK_CHECK(ReadFile(path, &full));
    Bytes cut(full.data(), full.data() + full.size() - 120);
    TASK_CHECK(WriteFile(path, cut));
    ResumeSession resume;
    TASK_CHECK(resume.OpenFile(path) == false);
    RemoveFile(path);
  }

  return 0;
}

// A real write failure latches the session: later AddGenericFrame and Finalize
// keep returning false; destruction must be clean.
static int CaseFailureWriteErrorLatches(void) {
  const std::string path = TempPath("write_latch");
  MkConfig cfg;
  cfg.display_width = 0;
  cfg.display_height = 0;
  std::vector<FramePlan> old_frames;
  old_frames.push_back(PlanFrame(2, 0, 20, true, 0x10, 32));
  old_frames.push_back(PlanFrame(1, 0, 10, false, 0x40, 64));
  TASK_CHECK(BuildMkFile(path, cfg, old_frames));

  FILE* rf = std::fopen(path.c_str(), "rb");
  TASK_CHECK(rf != NULL);
  mkvparser::MkvReader reader(rf);

  FILE* wf = std::fopen(path.c_str(), "r+b");
  TASK_CHECK(wf != NULL);
  TASK_CHECK(std::fseek(wf, 0, SEEK_END) == 0);
  FaultWriter writer(wf);

  Segment seg;
  TASK_CHECK(seg.InitAppend(&reader, &writer));
  std::fclose(rf);  // reader released

  writer.FailAll();
  std::vector<FramePlan> first;
  first.push_back(PlanFrame(2, 100, 20, true, 0xE0, 32));
  TASK_CHECK(AddPlanned(&seg, cfg.scale, first[0]) == false);

  // Session is latched: every subsequent call fails.
  TASK_CHECK(AddPlanned(&seg, cfg.scale, first[0]) == false);
  Frame other;
  Bytes p = MakePayload(2, 0xE1, 32);
  TASK_CHECK(other.Init(p.data(), p.size()));
  other.set_track_number(2);
  other.set_timestamp(110 * cfg.scale);
  other.set_duration(20 * cfg.scale);
  other.set_is_key(true);
  TASK_CHECK(seg.AddGenericFrame(&other) == false);
  TASK_CHECK(seg.Finalize() == false);
  TASK_CHECK(seg.Finalize() == false);

  std::fclose(wf);
  RemoveFile(path);
  return 0;
}

// Errors from both audio drain paths (cluster-split flush and Finalize tail
// drain) must propagate as failure, not be swallowed into success.
static int CaseFailureAudioDrainPropagates(void) {
  // (a) Failure while WriteFramesLessThan/WriteFramesAll flushes staged audio
  //     during a keyframe-triggered cluster split.
  {
    const std::string path = TempPath("drain_split");
    MkConfig cfg;
    cfg.display_width = 0;
    cfg.display_height = 0;
    std::vector<FramePlan> old_frames;
    old_frames.push_back(PlanFrame(2, 0, 20, true, 0x10, 32));
    old_frames.push_back(PlanFrame(1, 0, 10, false, 0x40, 128));
    TASK_CHECK(BuildMkFile(path, cfg, old_frames));

    FILE* rf = std::fopen(path.c_str(), "rb");
    mkvparser::MkvReader reader(rf);
    FILE* wf = std::fopen(path.c_str(), "r+b");
    TASK_CHECK(rf && wf);
    TASK_CHECK(std::fseek(wf, 0, SEEK_END) == 0);
    FaultWriter writer(wf);
    Segment seg;
    TASK_CHECK(seg.InitAppend(&reader, &writer));
    std::fclose(rf);

    // First new video key writes successfully (payload length 32).
    Frame vkey;
    Bytes vp = MakePayload(2, 0xF0, 32);
    TASK_CHECK(vkey.Init(vp.data(), vp.size()));
    vkey.set_track_number(2);
    vkey.set_timestamp(100 * cfg.scale);
    vkey.set_duration(20 * cfg.scale);
    vkey.set_is_key(true);
    TASK_CHECK(seg.AddGenericFrame(&vkey));

    // Stage two audio frames with 128-byte payloads (no writes yet).
    Frame a1, a2;
    Bytes a1p = MakePayload(1, 0xF1, 128);
    Bytes a2p = MakePayload(1, 0xF2, 128);
    TASK_CHECK(a1.Init(a1p.data(), a1p.size()));
    TASK_CHECK(a2.Init(a2p.data(), a2p.size()));
    a1.set_track_number(1); a1.set_timestamp(100 * cfg.scale);
    a1.set_duration(10 * cfg.scale); a1.set_is_key(false);
    a2.set_track_number(1); a2.set_timestamp(110 * cfg.scale);
    a2.set_duration(10 * cfg.scale); a2.set_is_key(false);
    TASK_CHECK(seg.AddGenericFrame(&a1));
    TASK_CHECK(seg.AddGenericFrame(&a2));

    // The next video key triggers a cluster split and drains the audio; the
    // audio payload write (len 128) fails.
    writer.ArmFailLength(128);
    Frame vkey2;
    Bytes vp2 = MakePayload(2, 0xF3, 32);
    TASK_CHECK(vkey2.Init(vp2.data(), vp2.size()));
    vkey2.set_track_number(2);
    vkey2.set_timestamp(120 * cfg.scale);
    vkey2.set_duration(20 * cfg.scale);
    vkey2.set_is_key(true);
    TASK_CHECK(seg.AddGenericFrame(&vkey2) == false);
    TASK_CHECK(seg.AddGenericFrame(&vkey2) == false);  // latched
    TASK_CHECK(seg.Finalize() == false);

    std::fclose(wf);
    RemoveFile(path);
  }

  // (b) Failure during the Finalize tail drain of staged audio.
  {
    const std::string path = TempPath("drain_tail");
    MkConfig cfg;
    cfg.display_width = 0;
    cfg.display_height = 0;
    std::vector<FramePlan> old_frames;
    old_frames.push_back(PlanFrame(2, 0, 20, true, 0x10, 32));
    TASK_CHECK(BuildMkFile(path, cfg, old_frames));

    FILE* rf = std::fopen(path.c_str(), "rb");
    mkvparser::MkvReader reader(rf);
    FILE* wf = std::fopen(path.c_str(), "r+b");
    TASK_CHECK(rf && wf);
    TASK_CHECK(std::fseek(wf, 0, SEEK_END) == 0);
    FaultWriter writer(wf);
    Segment seg;
    TASK_CHECK(seg.InitAppend(&reader, &writer));
    std::fclose(rf);

    Frame vkey;
    Bytes vp = MakePayload(2, 0xF4, 32);
    TASK_CHECK(vkey.Init(vp.data(), vp.size()));
    vkey.set_track_number(2);
    vkey.set_timestamp(100 * cfg.scale);
    vkey.set_duration(20 * cfg.scale);
    vkey.set_is_key(true);
    TASK_CHECK(seg.AddGenericFrame(&vkey));

    Frame a1, a2;
    Bytes a1p = MakePayload(1, 0xF5, 128);
    Bytes a2p = MakePayload(1, 0xF6, 128);
    TASK_CHECK(a1.Init(a1p.data(), a1p.size()));
    TASK_CHECK(a2.Init(a2p.data(), a2p.size()));
    a1.set_track_number(1); a1.set_timestamp(100 * cfg.scale);
    a1.set_duration(10 * cfg.scale); a1.set_is_key(false);
    a2.set_track_number(1); a2.set_timestamp(110 * cfg.scale);
    a2.set_duration(10 * cfg.scale); a2.set_is_key(false);
    TASK_CHECK(seg.AddGenericFrame(&a1));
    TASK_CHECK(seg.AddGenericFrame(&a2));

    writer.ArmFailLength(128);  // fails the tail audio payload writes
    TASK_CHECK(seg.Finalize() == false);
    TASK_CHECK(seg.Finalize() == false);  // latched

    std::fclose(wf);
    RemoveFile(path);
  }

  return 0;
}

// Failure during a backfill seek at Finalize latches the session.
static int CaseFailureBackfillError(void) {
  const std::string path = TempPath("backfill_error");
  MkConfig cfg;
  cfg.display_width = 0;
  cfg.display_height = 0;
  std::vector<FramePlan> old_frames;
  old_frames.push_back(PlanFrame(2, 0, 20, true, 0x10, 32));
  TASK_CHECK(BuildMkFile(path, cfg, old_frames));

  FILE* rf = std::fopen(path.c_str(), "rb");
  mkvparser::MkvReader reader(rf);
  FILE* wf = std::fopen(path.c_str(), "r+b");
  TASK_CHECK(rf && wf);
  TASK_CHECK(std::fseek(wf, 0, SEEK_END) == 0);
  FaultWriter writer(wf);
  Segment seg;
  TASK_CHECK(seg.InitAppend(&reader, &writer));
  std::fclose(rf);

  std::vector<FramePlan> extra;
  extra.push_back(PlanFrame(2, 100, 20, true, 0xF7, 32));
  extra.push_back(PlanFrame(1, 100, 10, false, 0xF8, 64));
  TASK_CHECK(AddPlanned(&seg, cfg.scale, extra[0]));
  TASK_CHECK(AddPlanned(&seg, cfg.scale, extra[1]));

  writer.FailSeek();  // all backfill seeks now fail
  TASK_CHECK(seg.Finalize() == false);
  TASK_CHECK(AddPlanned(&seg, cfg.scale, extra[0]) == false);
  TASK_CHECK(seg.Finalize() == false);

  std::fclose(wf);
  RemoveFile(path);
  return 0;
}

// ---------------------------------------------------------------------------
// Registration consumed by task_support/driver.c
// ---------------------------------------------------------------------------

const struct task_case task_cases[] = {
    {"Reopen", "two_rounds_metadata_and_cues", CaseReopenTwoRounds},
    {"Reopen", "no_append_byte_identical", CaseReopenNoAppendIdentical},
    {"Reopen", "guard_reader_no_payload_read", CaseReopenGuardReader},
    {"Reopen", "vp8_opus_default_scale", CaseReopenVp8OpusDefaultScale},
    {"Timeline", "reject_bad_frames_then_recover", CaseTimelineRejectThenRecover},
    {"Timeline", "old_duration_dominates_merge", CaseTimelineOldDurationDominates},
    {"Failure", "init_read_error_unchanged", CaseFailureInitReadError},
    {"Failure", "unsupported_layouts_rejected", CaseFailureUnsupportedLayouts},
    {"Failure", "write_error_latches_session", CaseFailureWriteErrorLatches},
    {"Failure", "audio_drain_errors_propagate", CaseFailureAudioDrainPropagates},
    {"Failure", "backfill_error_latches", CaseFailureBackfillError},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
