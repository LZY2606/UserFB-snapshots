/******************************************************************************
* Copyright (C) 2018, Divideon.
*
* This library is free software; you can redistribute it and/or
* modify it under the terms of the GNU Lesser General Public
* License as published by the Free Software Foundation; either
* version 2.1 of the License, or (at your option) any later version.
*
* This library is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
* Lesser General Public License for more details.
*
* You should have received a copy of the GNU Lesser General Public
* License along with this library; if not, write to the Free Software
* Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
*
* This library is also available under a commercial license.
* Please visit https://xvc.io/license/ for more information.
******************************************************************************/

// Range decoder acceptance tests.
//
// Every clip is produced in-process by the real xvc encoder (C API) with
// sub_gop_length=4 and a deterministic non-constant moving pattern. The
// reference trajectory is captured from the existing synchronous full
// decode path (xvc::Decoder, threads=0) through the read-only prepare trace
// hook, recording the exact ReferenceListSorter::Prepare slot identities.
// The range plan, closure, real PictureDecoder::Decode counts, YuvPicture
// allocations and peak resident slots are all cross checked against that
// trajectory and against per-pixel full reconstruction.

#include "check.h"

#include <atomic>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <thread>

#include "xvc_dec_lib/decoder.h"
#include "xvc_dec_lib/range_decoder.h"
#include "xvc_dec_lib/range_test_hook.h"
#include "xvc_enc_lib/xvcenc.h"

namespace {

const int kWidth = 64;
const int kHeight = 48;
const int kSubGop = 4;
const int kKeyPicDist = 8;

// ---------------------------------------------------------------------------
// Test clip generation (real encoder)
// ---------------------------------------------------------------------------

struct Clip {
  std::vector<xvc::RangeNal> nals;
  int frames = 0;
  int width = kWidth;
  int height = kHeight;
  int bitdepth = 8;
  int sub_gop = kSubGop;
  int num_ref_pics = 1;  // speed_mode=2 (kFast) default
  bool open_gop = true;
};

static void FillPattern8(std::vector<uint8_t> &buf, int f) {
  const int w = kWidth, h = kHeight;
  const int cw = w / 2, ch = h / 2;
  buf.assign(static_cast<size_t>(w) * h + 2 * static_cast<size_t>(cw) * ch,
             0);
  uint8_t *y = &buf[0];
  for (int yy = 0; yy < h; ++yy) {
    for (int x = 0; x < w; ++x) {
      // Moving high-contrast block plus frame/pixel dependent gradient:
      // a wrong reference index always changes prediction here.
      int moving = ((x + f * 5) % w) < 10 ? 180 : 0;
      int v = (x * 11 + yy * 7 + f * 37 + ((x * yy + f * 13) % 23) + moving);
      y[static_cast<size_t>(yy) * w + x] = static_cast<uint8_t>(v & 255);
    }
  }
  uint8_t *u = y + static_cast<size_t>(w) * h;
  uint8_t *v = u + static_cast<size_t>(cw) * ch;
  for (int yy = 0; yy < ch; ++yy) {
    for (int x = 0; x < cw; ++x) {
      u[static_cast<size_t>(yy) * cw + x] =
        static_cast<uint8_t>(128 + ((x * 5 + yy * 9 + f * 19 +
                                      ((x * yy + f) % 11) * 7) % 64) - 32);
      v[static_cast<size_t>(yy) * cw + x] =
        static_cast<uint8_t>(128 + ((x * 7 + yy * 3 + f * 23 +
                                      ((x + yy * 3 + f) % 13) * 5) % 64) - 32);
    }
  }
}

static void FillPattern10(std::vector<uint8_t> &buf, int f) {
  const int w = kWidth, h = kHeight;
  const int cw = w / 2, ch = h / 2;
  const size_t samples = static_cast<size_t>(w) * h +
    2 * static_cast<size_t>(cw) * ch;
  buf.assign(samples * 2, 0);
  uint16_t *s = reinterpret_cast<uint16_t *>(&buf[0]);  // little-endian host
  for (int yy = 0; yy < h; ++yy) {
    for (int x = 0; x < w; ++x) {
      int moving = ((x + f * 5) % w) < 10 ? 400 : 0;
      int val = (x * 17 + yy * 13 + f * 53 + ((x * yy + f * 7) % 31) * 16 +
                  moving) & 1023;
      s[static_cast<size_t>(yy) * w + x] = static_cast<uint16_t>(val);
    }
  }
  uint16_t *u = s + static_cast<size_t>(w) * h;
  uint16_t *v = u + static_cast<size_t>(cw) * ch;
  for (int yy = 0; yy < ch; ++yy) {
    for (int x = 0; x < cw; ++x) {
      u[static_cast<size_t>(yy) * cw + x] =
        static_cast<uint16_t>(512 + ((x * 5 + yy * 9 + f * 19) % 120) - 60);
      v[static_cast<size_t>(yy) * cw + x] =
        static_cast<uint16_t>(512 + ((x * 7 + yy * 3 + f * 23) % 120) - 60);
    }
  }
}

static bool EncodeClip(int frames, int bitdepth, bool open_gop, Clip *out) {
  const xvc_encoder_api *ea = xvc_encoder_api_get();
  if (!ea) return false;
  xvc_encoder_parameters *p = ea->parameters_create();
  if (!p) return false;
  ea->parameters_set_default(p);
  p->width = kWidth;
  p->height = kHeight;
  p->chroma_format = XVC_ENC_CHROMA_FORMAT_420;
  p->color_matrix = XVC_ENC_COLOR_MATRIX_UNDEFINED;
  p->input_bitdepth = static_cast<uint32_t>(bitdepth);
  p->internal_bitdepth = static_cast<uint32_t>(bitdepth);
  p->framerate = 60.0;
  p->sub_gop_length = kSubGop;
  p->max_keypic_distance = kKeyPicDist;
  p->closed_gop = open_gop ? 0 : 1;
  p->qp = 32;
  p->speed_mode = 2;  // kFast
  p->threads = 0;
  p->simd_mask = static_cast<uint32_t>(-1);
  p->num_ref_pics = -1;
  if (ea->parameters_check(p) != XVC_ENC_OK) {
    ea->parameters_destroy(p);
    return false;
  }
  xvc_encoder *enc = ea->encoder_create(p);
  if (!enc) {
    ea->parameters_destroy(p);
    return false;
  }

  auto collect = [&](const xvc_enc_nal_unit *nus, int num) {
    for (int i = 0; i < num; ++i) {
      xvc::RangeNal rn;
      rn.bytes.assign(nus[i].bytes, nus[i].bytes + nus[i].size);
      rn.user_data = static_cast<int64_t>(out->nals.size());
      out->nals.push_back(std::move(rn));
    }
  };

  std::vector<uint8_t> picture;
  for (int f = 0; f < frames; ++f) {
    if (bitdepth == 8) {
      FillPattern8(picture, f);
    } else {
      FillPattern10(picture, f);
    }
    xvc_enc_nal_unit *nus = nullptr;
    int num = 0;
    xvc_enc_return_code ret =
      ea->encoder_encode(enc, picture.data(), &nus, &num, nullptr);
    if (ret != XVC_ENC_OK) {
      ea->encoder_destroy(enc);
      ea->parameters_destroy(p);
      return false;
    }
    collect(nus, num);
  }
  for (;;) {
    xvc_enc_nal_unit *nus = nullptr;
    int num = 0;
    xvc_enc_return_code ret = ea->encoder_flush(enc, &nus, &num, nullptr);
    collect(nus, num);
    if (ret != XVC_ENC_OK) break;
  }
  ea->encoder_destroy(enc);
  ea->parameters_destroy(p);

  out->frames = frames;
  out->bitdepth = bitdepth;
  out->open_gop = open_gop;
  out->sub_gop = kSubGop;
  out->num_ref_pics = 1;
  return !out->nals.empty();
}

// ---------------------------------------------------------------------------
// Full synchronous reference trajectory
// ---------------------------------------------------------------------------

struct TraceRef {
  int list;
  int slot;
  size_t nal;
  int poc;
  int soc;
  int tid;
};

struct TraceEvent {
  size_t nal;
  int64_t ud;
  int type;
  int poc;
  int doc;
  int soc;
  int tid;
  int buffer_flag;
  std::vector<TraceRef> refs;
};

struct RefPic {
  std::vector<uint8_t> bytes;
  uint32_t poc;
  uint32_t soc;
  int tid;
  int64_t ud;
  size_t nal;
};

struct FullTrace {
  std::vector<TraceEvent> events;  // decode (Prepare) order
  std::vector<RefPic> pics;        // display output order
  int corrupted = 0;
};

struct TraceObserver : xvc::DecoderTraceObserver {
  std::vector<TraceEvent> *events;
  explicit TraceObserver(std::vector<TraceEvent> *e) : events(e) {}
  void OnPrepareTrace(const xvc::DecoderPrepareTrace &t) override {
    TraceEvent ev;
    ev.nal = static_cast<size_t>(t.user_data);
    ev.ud = t.user_data;
    ev.type = static_cast<int>(t.nal_unit_type);
    ev.poc = static_cast<int>(t.poc);
    ev.doc = static_cast<int>(t.doc);
    ev.soc = static_cast<int>(t.soc);
    ev.tid = t.tid;
    ev.buffer_flag = t.buffer_flag;
    for (const xvc::DecoderPrepareTraceRef &r : t.refs) {
      TraceRef tr;
      tr.list = r.list;
      tr.slot = r.slot;
      tr.nal = static_cast<size_t>(r.ref_user_data);
      tr.poc = static_cast<int>(r.poc);
      tr.soc = static_cast<int>(r.soc);
      tr.tid = r.tid;
      ev.refs.push_back(tr);
    }
    events->push_back(std::move(ev));
  }
};

static bool BuildTrace(const Clip &clip, FullTrace *tr) {
  xvc::Decoder dec(0);
  TraceObserver obs(&tr->events);
  dec.SetTraceObserver(&obs);
  xvc_decoded_picture pic;
  for (size_t i = 0; i < clip.nals.size(); ++i) {
    const std::vector<uint8_t> &b = clip.nals[i].bytes;
    dec.DecodeNal(b.data(), b.size(), static_cast<int64_t>(i));
    if (dec.GetDecodedPicture(&pic)) {
      RefPic rp;
      rp.bytes.assign(pic.bytes, pic.bytes + pic.size);
      rp.poc = pic.stats.poc;
      rp.soc = pic.stats.soc;
      rp.tid = pic.stats.tid;
      rp.ud = pic.user_data;
      rp.nal = static_cast<size_t>(pic.user_data);
      tr->pics.push_back(std::move(rp));
    }
  }
  dec.FlushBufferedNalUnits();
  while (dec.GetDecodedPicture(&pic)) {
    RefPic rp;
    rp.bytes.assign(pic.bytes, pic.bytes + pic.size);
    rp.poc = pic.stats.poc;
    rp.soc = pic.stats.soc;
    rp.tid = pic.stats.tid;
    rp.ud = pic.user_data;
    rp.nal = static_cast<size_t>(pic.user_data);
    tr->pics.push_back(std::move(rp));
  }
  tr->corrupted = static_cast<int>(dec.GetNumCorruptedPics());
  return tr->pics.size() == static_cast<size_t>(clip.frames) &&
    tr->events.size() == static_cast<size_t>(clip.frames) &&
    tr->corrupted == 0;
}

// ---------------------------------------------------------------------------
// Execution counters hook (real Decode calls / YuvPicture slots / peak)
// ---------------------------------------------------------------------------

struct CountHook : xvc::RangeExecHook {
  std::atomic<size_t> decodes{0};
  std::atomic<size_t> allocs{0};
  std::atomic<size_t> peak{0};
  void OnPictureDecoderDecode() override { decodes.fetch_add(1); }
  void OnProductionSlotCreated() override { allocs.fetch_add(1); }
  void OnResidentSlots(size_t live) override {
    size_t p = peak.load();
    while (live > p && !peak.compare_exchange_weak(p, live)) {}
  }
};

static bool RunRange(const Clip &clip, uint64_t first, uint64_t last,
                     int threads, CountHook *hook, xvc::RangeResult *res) {
  xvc::SetRangeExecHook(hook);
  bool ok = xvc::DecodeRange(clip.nals, first, last, threads, res);
  xvc::SetRangeExecHook(nullptr);
  return ok;
}

// ---------------------------------------------------------------------------
// Fixtures (encoded once, shared by all cases)
// ---------------------------------------------------------------------------

struct Fixtures {
  Clip open25;
  Clip closed25;
  Clip ten25;
  Clip open257;
  FullTrace trOpen25;
  FullTrace trClosed25;
  FullTrace trTen25;
  FullTrace trOpen257;
  bool ready = false;
};

static Fixtures &FX() {
  static Fixtures f;
  return f;
}

static bool EnsureFixtures() {
  Fixtures &f = FX();
  if (f.ready) return true;
  if (!EncodeClip(25, 8, true, &f.open25)) return false;
  if (!EncodeClip(25, 8, false, &f.closed25)) return false;
  if (!EncodeClip(25, 10, true, &f.ten25)) return false;
  if (!EncodeClip(257, 8, true, &f.open257)) return false;
  if (!BuildTrace(f.open25, &f.trOpen25)) return false;
  if (!BuildTrace(f.closed25, &f.trClosed25)) return false;
  if (!BuildTrace(f.ten25, &f.trTen25)) return false;
  if (!BuildTrace(f.open257, &f.trOpen257)) return false;
  f.ready = true;
  std::printf("[INFO] fixtures ready: nals open25=%zu closed25=%zu ten25=%zu "
              "open257=%zu\n",
              f.open25.nals.size(), f.closed25.nals.size(),
              f.ten25.nals.size(), f.open257.nals.size());
  return true;
}

// ---------------------------------------------------------------------------
// Comparison helpers (plain bool; cases wrap with TASK_CHECK)
// ---------------------------------------------------------------------------

static bool PlanMatchesTrace(const xvc::RangeResult &res,
                             const FullTrace &tr) {
  if (res.plan.size() != tr.events.size()) return false;
  std::unordered_map<size_t, size_t> rank_of_nal;
  rank_of_nal.reserve(tr.pics.size() * 2 + 1);
  for (size_t i = 0; i < tr.pics.size(); ++i) {
    rank_of_nal[tr.pics[i].nal] = i;
  }
  for (size_t i = 0; i < res.plan.size(); ++i) {
    const xvc::RangeEntry &e = res.plan[i];
    const TraceEvent &ev = tr.events[i];
    if (e.nal_index != ev.nal) return false;
    if (static_cast<int32_t>(e.poc) != ev.poc) return false;
    if (static_cast<int>(e.soc) != ev.soc) return false;
    auto it = rank_of_nal.find(e.nal_index);
    if (it == rank_of_nal.end()) return false;
    if (e.display_index != static_cast<uint64_t>(it->second)) return false;
    if (e.references.size() != ev.refs.size()) return false;
    for (size_t j = 0; j < e.references.size(); ++j) {
      const xvc::RangeReference &rr = e.references[j];
      const TraceRef &trr = ev.refs[j];
      if (rr.list != trr.list || rr.slot != trr.slot ||
          rr.nal_index != trr.nal) {
        return false;
      }
    }
  }
  return true;
}

static std::unordered_set<size_t> TraceClosure(const FullTrace &tr,
                                              uint64_t first, uint64_t last) {
  std::unordered_map<size_t, const TraceEvent *> by_nal;
  by_nal.reserve(tr.events.size() * 2 + 1);
  for (const TraceEvent &e : tr.events) by_nal[e.nal] = &e;
  std::unordered_set<size_t> closed;
  std::deque<size_t> stack;
  for (uint64_t r = first; r < last; ++r) {
    stack.push_back(tr.pics[static_cast<size_t>(r)].nal);
  }
  while (!stack.empty()) {
    size_t nal = stack.back();
    stack.pop_back();
    if (!closed.insert(nal).second) continue;
    auto it = by_nal.find(nal);
    if (it == by_nal.end()) continue;
    for (const TraceRef &r : it->second->refs) stack.push_back(r.nal);
  }
  return closed;
}

static bool FlagsMatchClosure(const xvc::RangeResult &res,
                              const FullTrace &tr,
                              uint64_t first, uint64_t last) {
  std::unordered_set<size_t> closed = TraceClosure(tr, first, last);
  for (const xvc::RangeEntry &e : res.plan) {
    bool expected_required = closed.count(e.nal_index) != 0;
    bool expected_selected =
      e.display_index >= first && e.display_index < last;
    if (static_cast<bool>(e.required) != expected_required) return false;
    if (static_cast<bool>(e.selected) != expected_selected) return false;
  }
  return true;
}

static bool PicturesMatchReference(const xvc::RangeResult &res,
                                   const FullTrace &tr, uint64_t first,
                                   uint64_t last) {
  if (res.pictures.size() != static_cast<size_t>(last - first)) return false;
  for (size_t k = 0; k < res.pictures.size(); ++k) {
    const xvc::RangePicture &p = res.pictures[k];
    size_t rank = static_cast<size_t>(first) + k;
    if (rank >= tr.pics.size()) return false;
    const RefPic &r = tr.pics[rank];
    if (p.display_index != static_cast<uint64_t>(rank)) return false;
    if (p.poc != static_cast<int32_t>(r.poc)) return false;
    if (p.soc != r.soc) return false;
    if (p.user_data != r.ud) return false;
    if (p.samples.size() != r.bytes.size()) return false;
    if (std::memcmp(p.samples.data(), r.bytes.data(), p.samples.size()) != 0) {
      return false;
    }
  }
  return true;
}

static std::string PlanSignature(const xvc::RangeResult &res) {
  std::string s;
  char buf[160];
  for (const xvc::RangeEntry &e : res.plan) {
    std::snprintf(buf, sizeof(buf), "%zu:%llu:%u:%d:%d:%d[", e.nal_index,
                  static_cast<unsigned long long>(e.display_index), e.soc,
                  e.poc, e.selected ? 1 : 0, e.required ? 1 : 0);
    s += buf;
    for (const xvc::RangeReference &r : e.references) {
      std::snprintf(buf, sizeof(buf), "%d.%d->%zu;", r.list, r.slot,
                    r.nal_index);
      s += buf;
    }
    s += "]";
  }
  return s;
}

static bool PicturesIdentical(const xvc::RangeResult &a,
                              const xvc::RangeResult &b) {
  if (a.pictures.size() != b.pictures.size()) return false;
  for (size_t i = 0; i < a.pictures.size(); ++i) {
    const xvc::RangePicture &pa = a.pictures[i];
    const xvc::RangePicture &pb = b.pictures[i];
    if (pa.display_index != pb.display_index || pa.soc != pb.soc ||
        pa.poc != pb.poc || pa.user_data != pb.user_data ||
        pa.width != pb.width || pa.height != pb.height ||
        pa.bitdepth != pb.bitdepth || pa.samples.size() != pb.samples.size()) {
      return false;
    }
    if (std::memcmp(pa.samples.data(), pb.samples.data(),
                    pa.samples.size()) != 0) {
      return false;
    }
  }
  return true;
}

static size_t SlotBound(const Clip &c, int threads) {
  return static_cast<size_t>(c.sub_gop + 1 + (threads == 2 ? 1 : 0) +
                             c.num_ref_pics);
}

// ===========================================================================
// plan group
// ===========================================================================

static int case_plan_open25_full_trace(void) {
  TASK_CHECK(EnsureFixtures());
  Fixtures &f = FX();
  CountHook hook0, hook2;
  xvc::RangeResult r0, r2;
  TASK_CHECK(RunRange(f.open25, 0, 25, 0, &hook0, &r0));
  TASK_CHECK(RunRange(f.open25, 0, 25, 2, &hook2, &r2));
  TASK_CHECK(PlanMatchesTrace(r0, f.trOpen25));
  TASK_CHECK(PlanMatchesTrace(r2, f.trOpen25));
  TASK_CHECK(PlanSignature(r0) == PlanSignature(r2));
  TASK_CHECK(r0.plan.size() == 25);
  TASK_CHECK(r0.pictures.size() == 25 && r2.pictures.size() == 25);
  TASK_CHECK(PicturesIdentical(r0, r2));
  TASK_CHECK(r0.reconstructed_pictures == 25);
  TASK_CHECK(r2.reconstructed_pictures == 25);
  TASK_CHECK(hook0.decodes.load() == 25);
  TASK_CHECK(hook2.decodes.load() == 25);
  TASK_CHECK(r0.peak_reconstruction_slots <= SlotBound(f.open25, 0));
  TASK_CHECK(r2.peak_reconstruction_slots <= SlotBound(f.open25, 2));
  std::printf("[INFO] plan/open25-full th0 recon=%zu peak=%zu hookAlloc=%zu "
              "hookPeak=%zu th2 peak=%zu\n",
              r0.reconstructed_pictures, r0.peak_reconstruction_slots,
              hook0.allocs.load(), hook0.peak.load(),
              r2.peak_reconstruction_slots);
  return 0;
}

static int case_plan_closed25_trace(void) {
  TASK_CHECK(EnsureFixtures());
  Fixtures &f = FX();
  xvc::RangeResult r;
  CountHook hook;
  TASK_CHECK(RunRange(f.closed25, 0, 25, 0, &hook, &r));
  TASK_CHECK(PlanMatchesTrace(r, f.trClosed25));
  TASK_CHECK(r.plan.size() == 25);
  TASK_CHECK(r.reconstructed_pictures == 25);
  TASK_CHECK(hook.decodes.load() == 25);
  // Closed GOP: the open-GOP cross-segment higher-POC reference is disabled,
  // so every Prepare slot references a picture of the same segment SOC as the
  // picture being decoded (tail pictures carry their previous segment SOC).
  TASK_CHECK(!f.closed25.open_gop);
  for (const TraceEvent &ev : f.trClosed25.events) {
    for (const TraceRef &rr : ev.refs) {
      TASK_CHECK(rr.soc == ev.soc);
    }
  }
  return 0;
}

static int case_plan_ten25_trace(void) {
  TASK_CHECK(EnsureFixtures());
  Fixtures &f = FX();
  xvc::RangeResult r;
  CountHook hook;
  TASK_CHECK(RunRange(f.ten25, 0, 25, 0, &hook, &r));
  TASK_CHECK(PlanMatchesTrace(r, f.trTen25));
  TASK_CHECK(r.plan.size() == 25);
  TASK_CHECK(r.pictures.size() == 25);
  for (const xvc::RangePicture &p : r.pictures) {
    TASK_CHECK(p.bitdepth == 10);
    TASK_CHECK(p.width == 64 && p.height == 48);
    TASK_CHECK(p.samples.size() == 64u * 48u * 3u);  // 4:2:0, 2 bytes/sample
    // Little-endian 10-bit samples must stay within the low 10 bits.
    for (size_t i = 0; i + 1 < p.samples.size(); i += 2) {
      uint16_t s = static_cast<uint16_t>(p.samples[i]) |
        (static_cast<uint16_t>(p.samples[i + 1]) << 8);
      TASK_CHECK(s < 1024u);
    }
  }
  return 0;
}

static int case_plan_range_membership(void) {
  TASK_CHECK(EnsureFixtures());
  Fixtures &f = FX();
  struct Range { uint64_t a, b; };
  const Range ranges[] = {
    {9, 12},   // cross-segment display interval (example interval)
    {1, 2},    // exactly one non-zero-layer B picture (display rank 1 = TID 2)
    {2, 3},    // future anchor (POC 4) lies outside the interval
    {5, 8},    // open-GOP tail pictures of segment 0
    {24, 25},  // short final tail segment (single picture)
    {10, 10},  // empty interval
    {0, 0},    // empty interval at start
  };
  for (const Range &rg : ranges) {
    xvc::RangeResult r;
    TASK_CHECK(RunRange(f.open25, rg.a, rg.b, 0, nullptr, &r));
    TASK_CHECK(PlanMatchesTrace(r, f.trOpen25));
    TASK_CHECK(FlagsMatchClosure(r, f.trOpen25, rg.a, rg.b));
    TASK_CHECK(r.pictures.size() == rg.b - rg.a);
    if (rg.a == rg.b) {
      TASK_CHECK(r.plan.size() == 25);  // full plan still reported
      TASK_CHECK(r.reconstructed_pictures == 0);
      TASK_CHECK(r.peak_reconstruction_slots == 0);
      for (const xvc::RangeEntry &e : r.plan) {
        TASK_CHECK(!e.selected && !e.required);
      }
    }
  }
  return 0;
}

// ===========================================================================
// slots group
// ===========================================================================

static int case_slots_every_slot_matches_trace(void) {
  TASK_CHECK(EnsureFixtures());
  Fixtures &f = FX();
  CountHook hook;
  xvc::RangeResult r;
  TASK_CHECK(RunRange(f.open25, 0, 25, 0, &hook, &r));
  TASK_CHECK(PlanMatchesTrace(r, f.trOpen25));

  // The first sub-GOP anchor (nal 2, POC 4) references nal 1 in BOTH L0
  // and L1: duplicate image must be listed in each slot separately.
  const xvc::RangeEntry *anchor = nullptr;
  for (const xvc::RangeEntry &e : r.plan) {
    if (e.nal_index == 2) anchor = &e;
  }
  TASK_CHECK(anchor != nullptr);
  TASK_CHECK(anchor->references.size() == 2);
  TASK_CHECK(anchor->references[0].list == 0 &&
             anchor->references[0].slot == 0 &&
             anchor->references[0].nal_index == 1);
  TASK_CHECK(anchor->references[1].list == 1 &&
             anchor->references[1].slot == 0 &&
             anchor->references[1].nal_index == 1);

  // The single high-layer B at display rank 1 (nal 4, POC 1, TID 2) has
  // distinguishable L0/L1 identities: nal 1 (POC 0) vs nal 3 (POC 2).
  const xvc::RangeEntry *highb = nullptr;
  for (const xvc::RangeEntry &e : r.plan) {
    if (e.nal_index == 4) highb = &e;
  }
  TASK_CHECK(highb != nullptr);
  TASK_CHECK(highb->references.size() == 2);
  TASK_CHECK(highb->references[0].nal_index == 1);
  TASK_CHECK(highb->references[1].nal_index == 3);
  TASK_CHECK(highb->references[0].nal_index !=
             highb->references[1].nal_index);

  // Non-constant moving pattern: source frames differ substantially and
  // no frame is a flat constant.
  int differing = 0;
  const Clip &c = f.open25;
  std::vector<uint8_t> p0, p12;
  FillPattern8(p0, 0);
  FillPattern8(p12, 12);
  TASK_CHECK(p0.size() == p12.size());
  for (size_t i = 0; i < p0.size(); ++i) if (p0[i] != p12[i]) ++differing;
  TASK_CHECK(differing > 1000);
  bool flat = true;
  for (size_t i = 1; i < p0.size(); ++i) if (p0[i] != p0[0]) { flat = false; break; }
  TASK_CHECK(!flat);

  TASK_CHECK(hook.decodes.load() == r.reconstructed_pictures);
  TASK_CHECK(hook.allocs.load() == r.peak_reconstruction_slots);
  TASK_CHECK(hook.peak.load() == r.peak_reconstruction_slots);
  std::printf("[INFO] slots/full open25 hookDecodes=%zu yuvAllocs=%zu "
              "peakSlots=%zu\n", hook.decodes.load(), hook.allocs.load(),
              hook.peak.load());
  return 0;
}

static int case_slots_closure_and_real_counts(void) {
  TASK_CHECK(EnsureFixtures());
  Fixtures &f = FX();
  struct Range { uint64_t a, b; size_t expected_closure; };
  // Closure sizes derived independently from the trace graph below; the
  // expected numbers here are the ground-truth transitive closures of the
  // 25-frame open-GOP clip (verified against the Prepare trajectory).
  const Range ranges[] = {
    {9, 12, 5},   // nals 10,11,12,13,14
    {1, 2, 4},    // nals 1,2,3,4
    {2, 3, 3},    // nals 1,2,3
    {5, 8, 6},    // nals 1,2,6,7,8,10
    {24, 25, 1},  // nal 28
    {23, 25, 5},  // nals 19,20,24,26,28
  };
  for (const Range &rg : ranges) {
    CountHook hook;
    xvc::RangeResult r;
    TASK_CHECK(RunRange(f.open25, rg.a, rg.b, 0, &hook, &r));
    std::unordered_set<size_t> closed = TraceClosure(f.trOpen25, rg.a, rg.b);
    TASK_CHECK(closed.size() == rg.expected_closure);
    TASK_CHECK(r.reconstructed_pictures == rg.expected_closure);
    TASK_CHECK(hook.decodes.load() == rg.expected_closure);
    TASK_CHECK(r.reconstructed_pictures < f.open25.frames);  // real skips
    size_t required_entries = 0;
    for (const xvc::RangeEntry &e : r.plan) if (e.required) ++required_entries;
    TASK_CHECK(required_entries == rg.expected_closure);
    // Every executed picture is decoded exactly once: decode count equals
    // the closure and the plan lists each image once.
    TASK_CHECK(r.plan.size() == 25);
    std::printf("[INFO] slots/range [%llu,%llu) closure=%zu decodes=%zu "
                "peak=%zu skipped=%zu\n",
                static_cast<unsigned long long>(rg.a),
                static_cast<unsigned long long>(rg.b), closed.size(),
                r.reconstructed_pictures, r.peak_reconstruction_slots,
                static_cast<size_t>(25) - r.reconstructed_pictures);
  }
  return 0;
}

static int case_slots_257_bounded_growth(void) {
  TASK_CHECK(EnsureFixtures());
  Fixtures &f = FX();

  // The full 257-frame stream plan must match the synchronous trace slot
  // trajectory for every one of the 257 pictures.
  CountHook hookFull;
  xvc::RangeResult full;
  TASK_CHECK(RunRange(f.open257, 0, 257, 0, &hookFull, &full));
  TASK_CHECK(PlanMatchesTrace(full, f.trOpen257));
  TASK_CHECK(full.plan.size() == 257);
  TASK_CHECK(full.reconstructed_pictures == 257);
  TASK_CHECK(hookFull.decodes.load() == 257);

  // Same logical interval near the start of the identical segment structure
  // on 25 and 257 frames: resident slots must not grow with total frames.
  CountHook h25, h257;
  xvc::RangeResult r25, r257;
  TASK_CHECK(RunRange(f.open25, 9, 12, 0, &h25, &r25));
  TASK_CHECK(RunRange(f.open257, 9, 12, 0, &h257, &r257));
  TASK_CHECK(r25.peak_reconstruction_slots == r257.peak_reconstruction_slots);
  TASK_CHECK(h25.peak.load() == h257.peak.load());
  TASK_CHECK(r257.peak_reconstruction_slots <= SlotBound(f.open257, 0));

  // Late and tail intervals on the long clip, both thread modes.
  const uint64_t late[][2] = {{200, 203}, {254, 257}, {128, 132}};
  for (const auto &rg : late) {
    for (int th : {0, 2}) {
      CountHook h;
      xvc::RangeResult r;
      TASK_CHECK(RunRange(f.open257, rg[0], rg[1], th, &h, &r));
      TASK_CHECK(FlagsMatchClosure(r, f.trOpen257, rg[0], rg[1]));
      TASK_CHECK(PicturesMatchReference(r, f.trOpen257, rg[0], rg[1]));
      TASK_CHECK(r.peak_reconstruction_slots <= SlotBound(f.open257, th));
      TASK_CHECK(h.peak.load() <= SlotBound(f.open257, th));
      TASK_CHECK(h.decodes.load() == r.reconstructed_pictures);
      std::printf("[INFO] slots/257 [%llu,%llu) th=%d recon=%zu peak=%zu "
                  "bound=%zu\n",
                  static_cast<unsigned long long>(rg[0]),
                  static_cast<unsigned long long>(rg[1]), th,
                  r.reconstructed_pictures, r.peak_reconstruction_slots,
                  SlotBound(f.open257, th));
    }
  }
  std::printf("[INFO] slots/growth peak25=%zu peak257sameRange=%zu "
              "full257peak=%zu\n",
              r25.peak_reconstruction_slots, r257.peak_reconstruction_slots,
              full.peak_reconstruction_slots);
  return 0;
}

// ===========================================================================
// schedule group
// ===========================================================================

static int case_schedule_thread_parity(void) {
  TASK_CHECK(EnsureFixtures());
  Fixtures &f = FX();
  const uint64_t ranges[][2] = {{9, 12}, {1, 2}, {5, 8}, {24, 25}, {0, 25}};
  for (const auto &rg : ranges) {
    CountHook h0, h2;
    xvc::RangeResult r0, r2;
    TASK_CHECK(RunRange(f.open25, rg[0], rg[1], 0, &h0, &r0));
    TASK_CHECK(RunRange(f.open25, rg[0], rg[1], 2, &h2, &r2));
    TASK_CHECK(PlanSignature(r0) == PlanSignature(r2));
    TASK_CHECK(PicturesIdentical(r0, r2));
    TASK_CHECK(r0.reconstructed_pictures == r2.reconstructed_pictures);
    TASK_CHECK(h0.decodes.load() == h2.decodes.load());
    TASK_CHECK(r0.peak_reconstruction_slots == h0.peak.load());
    TASK_CHECK(r2.peak_reconstruction_slots == h2.peak.load());
  }
  return 0;
}

static int case_schedule_peak_bound_matrix(void) {
  TASK_CHECK(EnsureFixtures());
  Fixtures &f = FX();
  const Clip *clips[] = {&f.open25, &f.closed25, &f.ten25, &f.open257};
  const uint64_t ranges25[][2] = {{0, 1}, {1, 2}, {2, 3}, {5, 8},
                                   {9, 12}, {16, 25}, {24, 25}, {0, 25}};
  for (const Clip *c : clips) {
    const uint64_t (*ranges)[2] = ranges25;
    size_t nr = sizeof(ranges25) / sizeof(ranges25[0]);
    if (c->frames == 257) {
      // A representative subset for the long clip.
      const uint64_t long_ranges[][2] = {{9, 12}, {100, 104}, {200, 203},
                                         {254, 257}, {0, 257}};
      ranges = long_ranges;
      nr = sizeof(long_ranges) / sizeof(long_ranges[0]);
    }
    for (size_t i = 0; i < nr; ++i) {
      for (int th : {0, 2}) {
        CountHook h;
        xvc::RangeResult r;
        TASK_CHECK(RunRange(*c, ranges[i][0], ranges[i][1], th, &h, &r));
        size_t bound = SlotBound(*c, th);
        TASK_CHECK(r.peak_reconstruction_slots <= bound);
        TASK_CHECK(h.peak.load() <= bound);
        // Resident slots are a small fraction of the total frame count and
        // independent of the input length once the segment parameters fix
        // the DPB window.
        TASK_CHECK(r.peak_reconstruction_slots <= 16);
      }
    }
  }
  return 0;
}

struct WorkerArgs {
  const Clip *clip;
  uint64_t first;
  uint64_t last;
  int threads;
  CountHook hook;
  xvc::RangeResult result;
  bool ok = false;
};

static void RangeWorker(WorkerArgs *a) {
  xvc::SetRangeExecHook(&a->hook);
  a->ok = xvc::DecodeRange(a->clip->nals, a->first, a->last, a->threads,
                           &a->result);
  xvc::SetRangeExecHook(nullptr);
}

static int case_schedule_interleaved_instances(void) {
  TASK_CHECK(EnsureFixtures());
  Fixtures &f = FX();

  // Two independent range instances running concurrently on separate
  // threads, different intervals and different thread settings.
  WorkerArgs a;
  a.clip = &f.open25;
  a.first = 9;
  a.last = 12;
  a.threads = 0;
  WorkerArgs b;
  b.clip = &f.open25;
  b.first = 5;
  b.last = 8;
  b.threads = 2;
  std::thread ta(RangeWorker, &a);
  std::thread tb(RangeWorker, &b);
  ta.join();
  tb.join();
  TASK_CHECK(a.ok && b.ok);
  TASK_CHECK(PlanMatchesTrace(a.result, f.trOpen25));
  TASK_CHECK(PlanMatchesTrace(b.result, f.trOpen25));
  TASK_CHECK(FlagsMatchClosure(a.result, f.trOpen25, 9, 12));
  TASK_CHECK(FlagsMatchClosure(b.result, f.trOpen25, 5, 8));
  TASK_CHECK(PicturesMatchReference(a.result, f.trOpen25, 9, 12));
  TASK_CHECK(PicturesMatchReference(b.result, f.trOpen25, 5, 8));
  TASK_CHECK(a.hook.decodes.load() == 5);
  TASK_CHECK(b.hook.decodes.load() == 6);

  // Alternating sequential invocations must each see a fresh stream lifecycle.
  for (int round = 0; round < 3; ++round) {
    CountHook hA, hB;
    xvc::RangeResult rA, rB;
    TASK_CHECK(RunRange(f.open25, 9, 12, 0, &hA, &rA));
    TASK_CHECK(RunRange(f.open25, 5, 8, 2, &hB, &rB));
    TASK_CHECK(PicturesMatchReference(rA, f.trOpen25, 9, 12));
    TASK_CHECK(PicturesMatchReference(rB, f.trOpen25, 5, 8));
    TASK_CHECK(PlanSignature(rA) == PlanSignature(a.result));
    TASK_CHECK(PlanSignature(rB) == PlanSignature(b.result));
  }
  std::printf("[INFO] schedule/interleave concurrent A[9,12) decodes=%zu "
              "B[5,8) decodes=%zu OK\n",
              a.hook.decodes.load(), b.hook.decodes.load());
  return 0;
}

static int case_schedule_empty_invalid_lifecycle(void) {
  TASK_CHECK(EnsureFixtures());
  Fixtures &f = FX();

  // Null result pointer.
  TASK_CHECK(!xvc::DecodeRange(f.open25.nals, 0, 25, 0, nullptr));

  // Unsupported thread values.
  xvc::RangeResult sink;
  TASK_CHECK(!xvc::DecodeRange(f.open25.nals, 0, 25, 1, &sink));
  TASK_CHECK(!xvc::DecodeRange(f.open25.nals, 0, 25, 3, &sink));
  TASK_CHECK(!xvc::DecodeRange(f.open25.nals, 0, 25, -1, &sink));

  // Illegal ranges.
  TASK_CHECK(!xvc::DecodeRange(f.open25.nals, 12, 9, 0, &sink));
  TASK_CHECK(!xvc::DecodeRange(f.open25.nals, 0, 26, 0, &sink));
  TASK_CHECK(!xvc::DecodeRange(f.open25.nals, 30, 40, 0, &sink));
  TASK_CHECK(!xvc::DecodeRange(f.open25.nals, ~uint64_t(0), ~uint64_t(0), 0,
                               &sink));

  // A failed call must leave an existing result object untouched.
  xvc::RangeResult marker;
  xvc::RangeEntry me;
  me.nal_index = 999;
  me.display_index = 777;
  me.soc = 42;
  me.poc = 1234;
  me.selected = true;
  me.required = true;
  marker.plan.push_back(me);
  xvc::RangePicture mp;
  mp.display_index = 555;
  mp.samples.assign(8, 0xAB);
  marker.pictures.push_back(mp);
  marker.reconstructed_pictures = 123;
  marker.peak_reconstruction_slots = 7;
  xvc::RangeResult saved = marker;
  TASK_CHECK(!xvc::DecodeRange(f.open25.nals, 0, 999, 0, &marker));
  TASK_CHECK(marker.plan.size() == saved.plan.size());
  TASK_CHECK(marker.plan[0].nal_index == 999);
  TASK_CHECK(marker.plan[0].display_index == 777);
  TASK_CHECK(marker.pictures.size() == 1);
  TASK_CHECK(marker.pictures[0].samples.size() == 8);
  TASK_CHECK(marker.pictures[0].samples[0] == 0xAB);
  TASK_CHECK(marker.reconstructed_pictures == 123);
  TASK_CHECK(marker.peak_reconstruction_slots == 7);

  // Empty input is a legal empty stream lifecycle for an empty interval.
  std::vector<xvc::RangeNal> empty_nals;
  xvc::RangeResult er;
  TASK_CHECK(xvc::DecodeRange(empty_nals, 0, 0, 0, &er));
  TASK_CHECK(er.plan.empty() && er.pictures.empty());
  TASK_CHECK(er.reconstructed_pictures == 0 &&
             er.peak_reconstruction_slots == 0);
  return 0;
}

// ===========================================================================
// compat group
// ===========================================================================

static int case_compat_pixels_open25_matrix(void) {
  TASK_CHECK(EnsureFixtures());
  Fixtures &f = FX();
  const uint64_t ranges[][2] = {
    {0, 25}, {9, 12}, {1, 2}, {2, 3}, {5, 8}, {10, 11},
    {24, 25}, {23, 25}, {0, 8}, {8, 16}, {16, 25}, {3, 7},
  };
  for (const auto &rg : ranges) {
    for (int th : {0, 2}) {
      CountHook hook;
      xvc::RangeResult r;
      TASK_CHECK(RunRange(f.open25, rg[0], rg[1], th, &hook, &r));
      TASK_CHECK(r.pictures.size() == rg[1] - rg[0]);
      TASK_CHECK(PicturesMatchReference(r, f.trOpen25, rg[0], rg[1]));
      TASK_CHECK(hook.decodes.load() == r.reconstructed_pictures);
      // Compact I420 payload size for 64x48 8-bit.
      for (const xvc::RangePicture &p : r.pictures) {
        TASK_CHECK(p.samples.size() == 64u * 48u * 3u / 2u);
        TASK_CHECK(p.width == 64 && p.height == 48 && p.bitdepth == 8);
      }
    }
  }
  std::printf("[INFO] compat/open25 pixel matrix exact for %zu ranges x2 "
              "threads\n", sizeof(ranges) / sizeof(ranges[0]));
  return 0;
}

static int case_compat_closed_and_10bit_pixels(void) {
  TASK_CHECK(EnsureFixtures());
  Fixtures &f = FX();
  const uint64_t closed_ranges[][2] = {{0, 25}, {5, 8}, {9, 12}, {24, 25}};
  for (const auto &rg : closed_ranges) {
    xvc::RangeResult r0, r2;
    TASK_CHECK(RunRange(f.closed25, rg[0], rg[1], 0, nullptr, &r0));
    TASK_CHECK(RunRange(f.closed25, rg[0], rg[1], 2, nullptr, &r2));
    TASK_CHECK(PicturesMatchReference(r0, f.trClosed25, rg[0], rg[1]));
    TASK_CHECK(PicturesIdentical(r0, r2));
  }
  const uint64_t ten_ranges[][2] = {{0, 25}, {9, 12}, {5, 8}, {1, 2}};
  for (const auto &rg : ten_ranges) {
    xvc::RangeResult r;
    CountHook hook;
    TASK_CHECK(RunRange(f.ten25, rg[0], rg[1], 0, &hook, &r));
    TASK_CHECK(PicturesMatchReference(r, f.trTen25, rg[0], rg[1]));
    TASK_CHECK(hook.decodes.load() == r.reconstructed_pictures);
    for (const xvc::RangePicture &p : r.pictures) {
      TASK_CHECK(p.bitdepth == 10);
      TASK_CHECK(p.samples.size() == 64u * 48u * 3u);
    }
  }
  return 0;
}

static int case_compat_original_c_api(void) {
  TASK_CHECK(EnsureFixtures());
  Fixtures &f = FX();
  const xvc_decoder_api *api = xvc_decoder_api_get();
  TASK_CHECK(api != nullptr);
  xvc_decoder_parameters *params = api->parameters_create();
  TASK_CHECK(params != nullptr);
  api->parameters_set_default(params);
  params->threads = -1;  // default full decoder threading path
  TASK_CHECK(api->parameters_check(params) == XVC_DEC_OK);
  xvc_decoder *dec = api->decoder_create(params);
  TASK_CHECK(dec != nullptr);

  std::vector<std::vector<uint8_t>> capi_pics;
  xvc_decoded_picture pic;
  for (size_t i = 0; i < f.open25.nals.size(); ++i) {
    const std::vector<uint8_t> &b = f.open25.nals[i].bytes;
    xvc_dec_return_code rc =
      api->decoder_decode_nal(dec, b.data(), b.size(),
                              static_cast<int64_t>(i));
    TASK_CHECK(rc == XVC_DEC_OK);
    if (api->decoder_get_picture(dec, &pic) == XVC_DEC_OK) {
      capi_pics.emplace_back(pic.bytes, pic.bytes + pic.size);
    }
  }
  TASK_CHECK(api->decoder_flush(dec) == XVC_DEC_OK);
  while (api->decoder_get_picture(dec, &pic) == XVC_DEC_OK) {
    capi_pics.emplace_back(pic.bytes, pic.bytes + pic.size);
  }
  TASK_CHECK(capi_pics.size() == f.trOpen25.pics.size());
  for (size_t i = 0; i < capi_pics.size(); ++i) {
    TASK_CHECK(capi_pics[i].size() == f.trOpen25.pics[i].bytes.size());
    TASK_CHECK(std::memcmp(capi_pics[i].data(),
                           f.trOpen25.pics[i].bytes.data(),
                           capi_pics[i].size()) == 0);
  }
  int corrupted = 0;
  TASK_CHECK(api->decoder_check_conformance(dec, &corrupted) == XVC_DEC_OK);
  TASK_CHECK(corrupted == 0);
  api->decoder_destroy(dec);
  api->parameters_destroy(params);
  std::printf("[INFO] compat/original C API decoded %zu frames exact\n",
              capi_pics.size());
  return 0;
}

static int case_compat_result_contract(void) {
  TASK_CHECK(EnsureFixtures());
  Fixtures &f = FX();
  xvc::RangeResult r;
  TASK_CHECK(RunRange(f.open25, 9, 12, 0, nullptr, &r));
  // Pictures are delivered in display order with contiguous display indices.
  TASK_CHECK(r.pictures.size() == 3);
  TASK_CHECK(r.pictures[0].display_index == 9);
  TASK_CHECK(r.pictures[1].display_index == 10);
  TASK_CHECK(r.pictures[2].display_index == 11);
  // The plan is in decode order: display indices form a permutation of 0..24.
  std::vector<uint64_t> disp;
  for (const xvc::RangeEntry &e : r.plan) disp.push_back(e.display_index);
  std::sort(disp.begin(), disp.end());
  for (size_t i = 0; i < disp.size(); ++i) TASK_CHECK(disp[i] == i);
  // user_data propagates from the original NAL to delivered pictures.
  for (const xvc::RangePicture &p : r.pictures) {
    const RefPic *ref = nullptr;
    for (const RefPic &rp : f.trOpen25.pics) {
      if (rp.poc == static_cast<uint32_t>(p.poc)) { ref = &rp; break; }
    }
    TASK_CHECK(ref != nullptr);
    TASK_CHECK(p.user_data == ref->ud);
  }
  // Every plan reference uses list 0/1 and slots starting at 0 per list.
  for (const xvc::RangeEntry &e : r.plan) {
    int seen[2] = {0, 0};
    for (const xvc::RangeReference &rr : e.references) {
      TASK_CHECK(rr.list == 0 || rr.list == 1);
      TASK_CHECK(rr.slot == seen[rr.list]);
      ++seen[rr.list];
      TASK_CHECK(rr.nal_index < f.open25.nals.size());
    }
  }
  return 0;
}

}  // namespace

// ---------------------------------------------------------------------------
// task_support/check.h registration (driver.c iterates these)
// ---------------------------------------------------------------------------

const struct task_case task_cases[] = {
  {"plan", "open25_full_trace", case_plan_open25_full_trace},
  {"plan", "closed25_trace", case_plan_closed25_trace},
  {"plan", "ten25_trace", case_plan_ten25_trace},
  {"plan", "range_membership", case_plan_range_membership},

  {"slots", "every_slot_matches_trace", case_slots_every_slot_matches_trace},
  {"slots", "closure_and_real_counts", case_slots_closure_and_real_counts},
  {"slots", "257_bounded_growth", case_slots_257_bounded_growth},

  {"schedule", "thread_parity", case_schedule_thread_parity},
  {"schedule", "peak_bound_matrix", case_schedule_peak_bound_matrix},
  {"schedule", "interleaved_instances", case_schedule_interleaved_instances},
  {"schedule", "empty_invalid_lifecycle", case_schedule_empty_invalid_lifecycle},

  {"compat", "pixels_open25_matrix", case_compat_pixels_open25_matrix},
  {"compat", "closed_and_10bit_pixels", case_compat_closed_and_10bit_pixels},
  {"compat", "original_c_api", case_compat_original_c_api},
  {"compat", "result_contract", case_compat_result_contract},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
