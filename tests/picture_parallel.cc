/*
 * Picture-parallel scheduler tests.
 *
 * This file is linked with task_support/driver.c (which provides main() and
 * task_check()) and registers all cases through task_cases/task_case_count.
 * It intentionally defines no main().
 *
 * Coverage:
 *   dependency - reference gating, real overlap of independent pictures,
 *                out-of-order completion with ordered output handoff, using
 *                bounded condition-variable stage handshakes (never sleeps or
 *                wall-time timing to judge parallelism).
 *   lifetime   - API range/busy semantics, reset/free with in-flight tasks,
 *                dual-instance isolation (also on two threads), output
 *                backlog / recover / instance reuse.
 *   compat     - girlshy.h265 parity between modes 1/2, worker counts
 *                0/2/4 and whole vs uneven fragmentation, every picture's
 *                pixels and metadata; NAL-aligned PTS/user_data preservation.
 *
 * The deterministic scheduling handshakes use the observation hooks in
 * libde265/picture-scheduler.h, which are compiled into the production
 * library but stay inert unless a test arms a barrier.
 */

#include "task_support/check.h"

#include "libde265/de265.h"
#include "libde265/decctx.h"
#include "libde265/image.h"
#include "libde265/slice.h"
#include "libde265/picture-scheduler.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr uint64_t FNV_OFFSET = 14695981039346656037ULL;
constexpr uint64_t FNV_PRIME  = 1099511628211ULL;
// Pixel FNV of testdata/girlshy.h265 decoded by the original sequential path
// (see task_support/baseline.cpp).  Anchors every parity comparison.
constexpr uint64_t GIRLSHY_FNV = 0x1b919cddc637ccacULL;
constexpr int GIRLSHY_FRAMES = 75;
constexpr int GIRLSHY_B = 57;
constexpr int GIRLSHY_TMVP = 74;
constexpr int GIRLSHY_MULTI = 72;

using Bytes = std::vector<unsigned char>;

Bytes load_girlshy()
{
  const char* candidates[] = {
    "testdata/girlshy.h265",
    "../testdata/girlshy.h265",
    "../../testdata/girlshy.h265",
  };
  for (const char* path : candidates) {
    std::ifstream in(path, std::ios::binary);
    if (in) {
      Bytes b((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      if (!b.empty()) {
        std::printf("using test stream %s (%zu bytes)\n", path, b.size());
        return b;
      }
    }
  }
  std::fprintf(stderr, "cannot locate testdata/girlshy.h265\n");
  return Bytes{};
}

uint64_t fnv_bytes(uint64_t h, const unsigned char* p, size_t n)
{
  for (size_t i = 0; i < n; ++i) {
    h ^= p[i];
    h *= FNV_PRIME;
  }
  return h;
}

struct FrameRec {
  int64_t pts = 0;
  uintptr_t user = 0;
  int poc = -1;
  int nal_type = -1;
  int slice_type = -1;
  bool is_b = false;
  bool tmvp = false;
  bool multi = false;
  int w_y = 0, h_y = 0, w_c = 0, h_c = 0, bpp = 8;
  uint64_t hash_y = 0, hash_u = 0, hash_v = 0;
};

struct Summary {
  int frames = 0;
  int b = 0, tmvp = 0, multi = 0;
  uint64_t global_fnv = FNV_OFFSET;
  std::vector<FrameRec> recs;

  std::string pixel_canonical() const {
    std::string s;
    for (const FrameRec& r : recs) {
      char buf[256];
      std::snprintf(buf, sizeof(buf),
                    "%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%016llx|%016llx|%016llx;",
                    r.poc, r.nal_type, r.slice_type, (int)r.is_b, (int)r.tmvp,
                    (int)r.multi, r.w_y, r.h_y, r.w_c, r.h_c, r.bpp,
                    (unsigned long long)r.hash_y, (unsigned long long)r.hash_u,
                    (unsigned long long)r.hash_v);
      s += buf;
    }
    return s;
  }

  std::string canonical() const {
    std::string s;
    for (const FrameRec& r : recs) {
      char buf[256];
      std::snprintf(buf, sizeof(buf),
                    "%lld|%llu|",
                    (long long)r.pts, (unsigned long long)r.user);
      s += buf;
    }
    s += pixel_canonical();
    return s;
  }
};

void record_frame(const de265_image* im, Summary& out)
{
  FrameRec r;
  r.pts = de265_get_image_PTS(im);
  r.user = reinterpret_cast<uintptr_t>(de265_get_image_user_data(im));
  r.poc = im->PicOrderCntVal;

  int nal_type = -1, layer = 0, tid = 0;
  const char* name = nullptr;
  de265_get_image_NAL_header(im, &nal_type, &name, &layer, &tid);
  r.nal_type = nal_type;

  const slice_segment_header* first = im->slices.empty() ? nullptr : im->slices[0];
  r.slice_type = first ? first->slice_type : -1;

  for (const slice_segment_header* sh : im->slices) {
    r.is_b |= (sh->slice_type == SLICE_TYPE_B);
    r.tmvp |= (sh->slice_temporal_mvp_enabled_flag != 0);
    r.multi |= (sh->num_ref_idx_l0_active > 1 || sh->num_ref_idx_l1_active > 1);
  }

  r.w_y = de265_get_image_width(im, 0);
  r.h_y = de265_get_image_height(im, 0);
  r.w_c = de265_get_image_width(im, 1);
  r.h_c = de265_get_image_height(im, 1);
  r.bpp = de265_get_bits_per_pixel(im, 0);

  const int widths[3] = { r.w_y, r.w_c, r.w_c };
  const int heights[3] = { r.h_y, r.h_c, r.h_c };
  uint64_t plane_hash[3] = { FNV_OFFSET, FNV_OFFSET, FNV_OFFSET };

  for (int c = 0; c < 3; ++c) {
    int stride = 0;
    const unsigned char* plane = de265_get_image_plane(im, c, &stride);
    if (!plane || widths[c] <= 0 || heights[c] <= 0) continue;
    for (int y = 0; y < heights[c]; ++y) {
      const unsigned char* row = plane + (size_t)y * stride;
      plane_hash[c] = fnv_bytes(plane_hash[c], row, (size_t)widths[c]);
      // Baseline-compatible global hash: byte-by-byte in the same order.
      for (int x = 0; x < widths[c]; ++x) {
        out.global_fnv ^= row[x];
        out.global_fnv *= FNV_PRIME;
      }
    }
  }

  r.hash_y = plane_hash[0];
  r.hash_u = plane_hash[1];
  r.hash_v = plane_hash[2];

  out.frames++;
  out.b += (int)r.is_b;
  out.tmvp += (int)r.tmvp;
  out.multi += (int)r.multi;
  out.recs.push_back(r);
}

struct Decoder {
  de265_decoder_context* d = nullptr;
  Summary sum;

  Decoder(int mode, int workers) {
    d = de265_new_decoder();
    if (!d) return;
    de265_set_picture_parallelism(d, mode);
    if (workers > 0) de265_start_worker_threads(d, workers);
  }

  ~Decoder() { free_now(); }

  Decoder(const Decoder&) = delete;
  Decoder& operator=(const Decoder&) = delete;

  void free_now() {
    if (d) {
      de265_free_decoder(d);
      d = nullptr;
    }
  }

  void drain() {
    if (!d) return;
    const de265_image* im;
    while ((im = de265_get_next_picture(d)) != nullptr) {
      record_frame(im, sum);
    }
  }

  // One de265_decode() step plus output draining.  Returns the 'more' flag.
  int step() {
    int more = 0;
    if (!d) return 0;
    de265_decode(d, &more);
    drain();
    return more;
  }

  void run_to_end(int max_calls = 2000000, int timeout_ms = 180000) {
    int more = 1;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (int i = 0; i < max_calls && more; ++i) {
      int m = 0;
      de265_error e = de265_decode(d, &m);
      drain();
      more = m;
      if (e == DE265_ERROR_WAITING_FOR_INPUT_DATA) break;
      if (std::chrono::steady_clock::now() > deadline) break;
    }
  }

  // Pump until at least expected frames have been collected (or the bounded
  // deadline/call budget elapses).  Used by backlog/recovery cases where the
  // owner loop may spin through back-pressure gates while workers drain.
  bool run_until_frames(int expected, int max_calls = 5000000, int timeout_ms = 180000) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (int i = 0; i < max_calls; ++i) {
      drain();
      if (sum.frames >= expected) return true;
      int m = 0;
      de265_error e = de265_decode(d, &m);
      drain();
      if (e == DE265_ERROR_WAITING_FOR_INPUT_DATA) break;
      if (std::chrono::steady_clock::now() > deadline) break;
    }
    drain();
    return sum.frames >= expected;
  }

  decoder_context* ctx() const {
    return reinterpret_cast<decoder_context*>(d);
  }
};

void push_whole(Decoder& dec, const Bytes& b,
                 de265_PTS pts = 1234, void* user_data = nullptr)
{
  de265_push_data(dec.d, b.data(), (int)b.size(), pts, user_data);
  de265_flush_data(dec.d);
}

// Deterministic uneven fragment sizes: a fixed pattern of tiny chunks plus a
// seeded LCG tail, so start codes and NAL headers frequently straddle pushes.
std::vector<int> uneven_sizes(uint64_t seed)
{
  static const int pattern[] = {
    1, 2, 3, 1, 7, 2, 13, 1, 29, 3, 64, 1, 100, 7, 37, 2,
    257, 1, 11, 5, 83, 19, 41, 3, 4, 17, 2, 128, 9, 1
  };
  std::vector<int> sizes(pattern, pattern + sizeof(pattern) / sizeof(pattern[0]));
  uint64_t st = seed ? seed : 1ULL;
  for (int i = 0; i < 48; ++i) {
    st = st * 6364136223846793005ULL + 1442695040888963407ULL;
    sizes.push_back(1 + (int)(st % 300));
  }
  return sizes;
}

void push_fragments(Decoder& dec, const Bytes& b, const std::vector<int>& sizes)
{
  size_t off = 0;
  int idx = 0;
  for (int sz : sizes) {
    if (off >= b.size()) break;
    size_t n = std::min<size_t>((size_t)sz, b.size() - off);
    de265_push_data(dec.d, b.data() + off, (int)n,
                    (de265_PTS)idx, reinterpret_cast<void*>(static_cast<uintptr_t>(idx + 1)));
    off += n;
    ++idx;
    if (off == b.size()) break;
  }
  if (off < b.size()) {
    de265_push_data(dec.d, b.data() + off, (int)(b.size() - off),
                    (de265_PTS)idx, reinterpret_cast<void*>(static_cast<uintptr_t>(idx + 1)));
  }
  de265_flush_data(dec.d);
}

struct StartCode { size_t begin; int len; };

std::vector<std::vector<unsigned char>> split_nals(const Bytes& d)
{
  std::vector<StartCode> codes;
  for (size_t i = 0; i + 3 < d.size(); ) {
    if (i + 3 < d.size() && d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 0 &&
        i + 3 < d.size() && d[i + 3] == 1) {
      codes.push_back({i, 4});
      i += 4;
    }
    else if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) {
      codes.push_back({i, 3});
      i += 3;
    }
    else {
      ++i;
    }
  }

  std::vector<std::vector<unsigned char>> nals;
  for (size_t k = 0; k < codes.size(); ++k) {
    size_t begin = codes[k].begin + codes[k].len;
    size_t end = (k + 1 < codes.size()) ? codes[k + 1].begin : d.size();
    if (end > begin) {
      nals.emplace_back(d.begin() + begin, d.begin() + end);
    }
  }
  return nals;
}

void push_nals(Decoder& dec, const Bytes& b)
{
  std::vector<std::vector<unsigned char>> nals = split_nals(b);
  for (size_t i = 0; i < nals.size(); ++i) {
    de265_push_NAL(dec.d, nals[i].data(), (int)nals[i].size(),
                   (de265_PTS)i, reinterpret_cast<void*>(static_cast<uintptr_t>(i + 1)));
  }
  de265_flush_data(dec.d);
}

Summary run_whole(int mode, int workers, const Bytes& b)
{
  Decoder dec(mode, workers);
  push_whole(dec, b);
  dec.run_to_end();
  return std::move(dec.sum);
}

Summary run_fragments(int mode, int workers, const Bytes& b, uint64_t seed)
{
  Decoder dec(mode, workers);
  push_fragments(dec, b, uneven_sizes(seed));
  dec.run_to_end();
  return std::move(dec.sum);
}

Summary run_nals(int mode, int workers, const Bytes& b)
{
  Decoder dec(mode, workers);
  push_nals(dec, b);
  dec.run_to_end();
  return std::move(dec.sum);
}

template <class Pred>
bool pump_until(Decoder& dec, Pred pred, int max_calls = 300000, int timeout_ms = 60000)
{
  auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  for (int i = 0; i < max_calls; ++i) {
    if (pred()) return true;
    dec.step();
    if (std::chrono::steady_clock::now() > deadline) break;
  }
  return pred();
}

bool event_has_seq(int stage, uint64_t seq)
{
  for (const auto& rec : pp_test::event_records()) {
    if (rec.stage == stage && rec.seq == seq) return true;
  }
  return false;
}

} // namespace


// ===========================================================================
// dependency group
// ===========================================================================

// Handshake 1: stall a reference's post-processing; the picture depending on
// it must not be dispatched.  girlshy decode-order seq 2 is POC2 (referenced
// by seq 3/4); arm the BEFORE_POSTFILTER barrier on seq 2.
static int case_dep_gate_reference()
{
  pp_test::reset();
  Bytes b = load_girlshy();
  TASK_CHECK(!b.empty());

  Decoder dec(2, 2);
  TASK_CHECK(dec.d != nullptr);

  pp_test::arm_barrier(PP_EV_BEFORE_POSTFILTER, /*seq=*/2, 30000);
  push_whole(dec, b);

  TASK_CHECK(pump_until(dec, [] {
    return pp_test::barrier_arrived(PP_EV_BEFORE_POSTFILTER, 2);
  }));

  // The scheduler must evaluate seq 3 (POC1, references POC2) as dependency
  // blocked while seq 2 is held in post-processing.
  TASK_CHECK(pump_until(dec, [] {
    std::vector<uint64_t> waits = pp_test::dependency_waits();
    return std::find(waits.begin(), waits.end(), (uint64_t)3) != waits.end();
  }));

  // seq 3 must not have started its compute pipeline, and only seq 2 is active.
  TASK_CHECK(!event_has_seq(PP_EV_COMPUTE_BEGIN, 3));
  TASK_CHECK(dec.ctx()->picture_scheduler.debug_job_state(3) !=
             (int)PictureJob::Active);
  TASK_CHECK(dec.ctx()->picture_scheduler.debug_active_count() == 1);
  TASK_CHECK(pp_test::barrier_arrived(PP_EV_BEFORE_POSTFILTER, 2));

  pp_test::release_barrier();
  pp_test::disarm_barrier();

  dec.run_to_end();
  TASK_CHECK(dec.sum.frames == GIRLSHY_FRAMES);
  TASK_CHECK(dec.sum.b == GIRLSHY_B);
  TASK_CHECK(dec.sum.tmvp == GIRLSHY_TMVP);
  TASK_CHECK(dec.sum.multi == GIRLSHY_MULTI);
  TASK_CHECK(dec.sum.global_fnv == GIRLSHY_FNV);

  pp_test::reset();
  return 0;
}

// Handshake 2: stall one independent picture at compute begin; the other ready
// picture must still start, on a different worker thread (real overlap).
// seq 3 (POC1) and seq 4 (POC3) are independent of each other once seq 2 is
// complete.
static int case_dep_independent_overlap()
{
  pp_test::reset();
  Bytes b = load_girlshy();
  TASK_CHECK(!b.empty());

  Decoder dec(2, 2); // exactly two pool workers -> two picture lanes
  TASK_CHECK(dec.d != nullptr);

  pp_test::arm_barrier(PP_EV_COMPUTE_BEGIN, /*seq=*/3, 30000);
  push_whole(dec, b);

  TASK_CHECK(pump_until(dec, [] {
    return pp_test::barrier_arrived(PP_EV_COMPUTE_BEGIN, 3);
  }));

  // seq 4 must reach compute begin while seq 3 is parked at its barrier.
  TASK_CHECK(pump_until(dec, [] {
    return event_has_seq(PP_EV_COMPUTE_BEGIN, 4);
  }));

  std::vector<PictureParallelEventRecord> recs = pp_test::event_records();
  const PictureParallelEventRecord* r3 = nullptr;
  const PictureParallelEventRecord* r4 = nullptr;
  for (const auto& r : recs) {
    if (r.stage == PP_EV_COMPUTE_BEGIN && r.seq == 3) r3 = &r;
    if (r.stage == PP_EV_COMPUTE_BEGIN && r.seq == 4) r4 = &r;
  }
  TASK_CHECK(r3 != nullptr && r4 != nullptr);
  TASK_CHECK(r3->thread_id != r4->thread_id); // genuinely concurrent on two threads
  TASK_CHECK(dec.ctx()->picture_scheduler.debug_active_count() == 2);

  // seq 3 is still parked at its COMPUTE_BEGIN barrier (we have not released
  // it), so seq 4 reaching compute begin on another thread while seq 3 is
  // held is the deterministic overlap proof.
  TASK_CHECK(pp_test::barrier_arrived(PP_EV_COMPUTE_BEGIN, 3));

  pp_test::release_barrier();
  pp_test::disarm_barrier();

  dec.run_to_end();
  TASK_CHECK(dec.sum.frames == GIRLSHY_FRAMES);
  TASK_CHECK(dec.sum.global_fnv == GIRLSHY_FNV);

  pp_test::reset();
  return 0;
}

// Handshake 3: let the later picture finish first; output retirement must still
// follow decode order (seq 0..74) and the pixels must match.
static int case_dep_out_of_order_ordered()
{
  pp_test::reset();
  Bytes b = load_girlshy();
  TASK_CHECK(!b.empty());

  Decoder dec(2, 2);
  TASK_CHECK(dec.d != nullptr);

  // Hold seq 3 at the very end of its pipeline (after filters, before marking
  // the job computed).  seq 4 runs to completion in the other lane.
  pp_test::arm_barrier(PP_EV_COMPUTE_END, /*seq=*/3, 30000);
  push_whole(dec, b);

  TASK_CHECK(pump_until(dec, [] {
    return pp_test::barrier_arrived(PP_EV_COMPUTE_END, 3);
  }));
  TASK_CHECK(pump_until(dec, [] {
    return event_has_seq(PP_EV_COMPUTE_END, 4);
  }));

  std::vector<uint64_t> retired = pp_test::retire_order();
  TASK_CHECK(std::find(retired.begin(), retired.end(), (uint64_t)3) == retired.end());
  TASK_CHECK(std::find(retired.begin(), retired.end(), (uint64_t)4) == retired.end());
  // The prefix already retired must be in strict decode order.
  for (size_t i = 0; i < retired.size(); ++i) {
    TASK_CHECK(retired[i] == (uint64_t)i);
  }

  pp_test::release_barrier();
  pp_test::disarm_barrier();

  TASK_CHECK(pump_until(dec, [] {
    return pp_test::retire_order().size() >= (size_t)GIRLSHY_FRAMES;
  }, 300000));

  retired = pp_test::retire_order();
  TASK_CHECK(retired.size() == (size_t)GIRLSHY_FRAMES);
  for (size_t i = 0; i < retired.size(); ++i) {
    TASK_CHECK(retired[i] == (uint64_t)i);
  }

  dec.run_to_end();
  TASK_CHECK(dec.sum.frames == GIRLSHY_FRAMES);
  TASK_CHECK(dec.sum.global_fnv == GIRLSHY_FNV);
  // Output (display) order metadata must equal the sequential reference.
  Summary ref = run_whole(1, 0, b);
  TASK_CHECK(dec.sum.pixel_canonical() == ref.pixel_canonical());

  pp_test::reset();
  return 0;
}


// ===========================================================================
// lifetime group
// ===========================================================================

static int case_life_api_busy_reset()
{
  pp_test::reset();
  Bytes b = load_girlshy();
  TASK_CHECK(!b.empty());

  Decoder d(1, 0);
  TASK_CHECK(d.d != nullptr);
  TASK_CHECK(de265_get_picture_parallelism(d.d) == 1);

  TASK_CHECK(de265_set_picture_parallelism(d.d, 2) == DE265_OK);
  TASK_CHECK(de265_get_picture_parallelism(d.d) == 2);

  TASK_CHECK(de265_set_picture_parallelism(d.d, 3) == DE265_ERROR_CODED_PARAMETER_OUT_OF_RANGE);
  TASK_CHECK(de265_set_picture_parallelism(d.d, 0) == DE265_ERROR_CODED_PARAMETER_OUT_OF_RANGE);
  TASK_CHECK(de265_set_picture_parallelism(d.d, -1) == DE265_ERROR_CODED_PARAMETER_OUT_OF_RANGE);
  TASK_CHECK(de265_get_picture_parallelism(d.d) == 2); // unchanged after bad values

  // A partial push leaves NAL(s) in the input queues -> switch is busy.
  TASK_CHECK(b.size() > 64);
  de265_push_data(d.d, b.data(), 64, 0, nullptr);
  TASK_CHECK(de265_get_number_of_NAL_units_pending(d.d) > 0);
  TASK_CHECK(de265_set_picture_parallelism(d.d, 1) == DE265_ERROR_PICTURE_PARALLELISM_BUSY);
  TASK_CHECK(de265_get_picture_parallelism(d.d) == 2);

  de265_reset(d.d);
  TASK_CHECK(de265_get_picture_parallelism(d.d) == 2); // reset keeps config
  TASK_CHECK(de265_set_picture_parallelism(d.d, 1) == DE265_OK);
  TASK_CHECK(de265_get_picture_parallelism(d.d) == 1);

  d.free_now();

  // In-flight picture work also makes the switch busy (hook-pinned).
  pp_test::reset();
  Decoder d2(2, 2);
  TASK_CHECK(d2.d != nullptr);
  pp_test::arm_barrier(PP_EV_COMPUTE_BEGIN, 0, 30000);
  push_whole(d2, b);
  TASK_CHECK(pump_until(d2, [] {
    return pp_test::barrier_arrived(PP_EV_COMPUTE_BEGIN, 0);
  }));
  TASK_CHECK(de265_set_picture_parallelism(d2.d, 1) == DE265_ERROR_PICTURE_PARALLELISM_BUSY);
  pp_test::release_barrier();
  pp_test::disarm_barrier();
  d2.run_to_end();
  TASK_CHECK(d2.sum.frames == GIRLSHY_FRAMES);
  TASK_CHECK(d2.sum.global_fnv == GIRLSHY_FNV);

  pp_test::reset();
  return 0;
}

static int case_life_reset_with_inflight()
{
  pp_test::reset();
  Bytes b = load_girlshy();
  TASK_CHECK(!b.empty());

  Decoder dec(2, 2);
  TASK_CHECK(dec.d != nullptr);

  // Park a picture task in a worker; reset must drain it (the scheduler's
  // generation reset releases the barrier) and then reuse the instance with a
  // fresh stream, keeping mode 2 and the worker pool.
  pp_test::arm_barrier(PP_EV_COMPUTE_BEGIN, 2, 30000);
  push_whole(dec, b);
  TASK_CHECK(pump_until(dec, [] {
    return pp_test::barrier_arrived(PP_EV_COMPUTE_BEGIN, 2);
  }));

  de265_reset(dec.d);
  pp_test::reset();

  TASK_CHECK(de265_get_picture_parallelism(dec.d) == 2);

  // Reuse 1: uneven fragments.
  push_fragments(dec, b, uneven_sizes(4242));
  dec.run_to_end();
  TASK_CHECK(dec.sum.frames == GIRLSHY_FRAMES);
  TASK_CHECK(dec.sum.global_fnv == GIRLSHY_FNV);
  TASK_CHECK(dec.ctx()->picture_scheduler.debug_job_count() == 0);

  // Reuse 2: whole stream after another reset.
  dec.sum = Summary{};
  de265_reset(dec.d);
  push_whole(dec, b);
  dec.run_to_end();
  TASK_CHECK(dec.sum.frames == GIRLSHY_FRAMES);
  TASK_CHECK(dec.sum.global_fnv == GIRLSHY_FNV);

  pp_test::reset();
  return 0;
}

static int case_life_free_with_inflight()
{
  pp_test::reset();
  Bytes b = load_girlshy();
  TASK_CHECK(!b.empty());

  de265_decoder_context* d = de265_new_decoder();
  TASK_CHECK(d != nullptr);
  TASK_CHECK(de265_set_picture_parallelism(d, 2) == DE265_OK);
  TASK_CHECK(de265_start_worker_threads(d, 2) == DE265_OK);

  pp_test::arm_barrier(PP_EV_COMPUTE_BEGIN, 3, 30000);

  de265_push_data(d, b.data(), (int)b.size(), 0, nullptr);
  de265_flush_data(d);

  // Drive until the parked task is observed, pumping decode and consuming
  // output on the owner thread.
  auto arrived = [&] { return pp_test::barrier_arrived(PP_EV_COMPUTE_BEGIN, 3); };
  for (int i = 0; i < 300000 && !arrived(); ++i) {
    int more = 0;
    de265_decode(d, &more);
    const de265_image* im;
    while ((im = de265_get_next_picture(d)) != nullptr) { (void)im; }
  }
  TASK_CHECK(arrived());

  // Free while the picture task is parked.  This must quiesce/drain and join
  // the pool without the old stream's tasks touching new/freed slots.
  TASK_CHECK(de265_free_decoder(d) == DE265_OK);

  pp_test::reset();
  return 0;
}

static int case_life_dual_instance()
{
  pp_test::reset();
  Bytes b = load_girlshy();
  TASK_CHECK(!b.empty());

  // Two independent contexts on two owner threads, each with its own pool and
  // mode-2 scheduler; different fragment scripts.
  Summary sa, sb;
  std::thread ta([&] {
    Decoder d(2, 2);
    push_whole(d, b);
    d.run_to_end();
    sa = std::move(d.sum);
  });
  std::thread tb([&] {
    Decoder d(2, 4);
    push_fragments(d, b, uneven_sizes(777));
    d.run_to_end();
    sb = std::move(d.sum);
  });
  ta.join();
  tb.join();

  TASK_CHECK(sa.frames == GIRLSHY_FRAMES);
  TASK_CHECK(sa.global_fnv == GIRLSHY_FNV);
  TASK_CHECK(sb.frames == GIRLSHY_FRAMES);
  TASK_CHECK(sb.global_fnv == GIRLSHY_FNV);
  TASK_CHECK(sa.pixel_canonical() == sb.pixel_canonical());

  // Same thread, two live contexts interleaved decode-call by decode-call.
  Decoder d1(2, 2);
  Decoder d2(1, 2);
  TASK_CHECK(d1.d && d2.d);
  push_fragments(d1, b, uneven_sizes(11));
  push_fragments(d2, b, uneven_sizes(23));

  int m1 = 1, m2 = 1;
  for (int i = 0; i < 300000 && (m1 || m2); ++i) {
    if (m1) m1 = d1.step();
    if (m2) m2 = d2.step();
  }
  TASK_CHECK(d1.sum.frames == GIRLSHY_FRAMES);
  TASK_CHECK(d2.sum.frames == GIRLSHY_FRAMES);
  TASK_CHECK(d1.sum.global_fnv == GIRLSHY_FNV);
  TASK_CHECK(d2.sum.global_fnv == GIRLSHY_FNV);
  TASK_CHECK(d1.sum.pixel_canonical() == d2.sum.pixel_canonical());

  pp_test::reset();
  return 0;
}

static int case_life_backlog_recover_reuse()
{
  pp_test::reset();
  Bytes b = load_girlshy();
  TASK_CHECK(!b.empty());

  Decoder dec(2, 4);
  TASK_CHECK(dec.d != nullptr);

  for (int cycle = 0; cycle < 3; ++cycle) {
    if (cycle == 0) push_whole(dec, b);
    else if (cycle == 1) push_fragments(dec, b, uneven_sizes(100 + cycle));
    else push_nals(dec, b);

    // Phase A: pump without consuming output until IMAGE_BUFFER_FULL is
    // reported (DPB/output backlog) or the stream drains.
    bool saw_buffer_full = false;
    int more = 1;
    for (int i = 0; i < 300000 && more; ++i) {
      int m = 0;
      de265_error e = de265_decode(dec.d, &m);
      more = m;
      if (e == DE265_ERROR_IMAGE_BUFFER_FULL) {
        saw_buffer_full = true;
        break;
      }
      if (e == DE265_ERROR_WAITING_FOR_INPUT_DATA) break;
    }
    TASK_CHECK(saw_buffer_full);

    // Phase B: consume the backlog and run to completion.  No frame may be
    // lost or duplicated.  Use a bounded completion wait so scheduling
    // variance cannot exhaust a fixed call budget.
    dec.drain();
    TASK_CHECK(dec.run_until_frames(GIRLSHY_FRAMES));

    TASK_CHECK(dec.sum.frames == GIRLSHY_FRAMES);
    TASK_CHECK(dec.sum.b == GIRLSHY_B);
    TASK_CHECK(dec.sum.tmvp == GIRLSHY_TMVP);
    TASK_CHECK(dec.sum.multi == GIRLSHY_MULTI);
    TASK_CHECK(dec.sum.global_fnv == GIRLSHY_FNV);

    if (cycle < 2) {
      de265_reset(dec.d);
      dec.sum = Summary{};
    }
  }

  // One more clean reuse cycle after reset with uneven fragments.
  de265_reset(dec.d);
  dec.sum = Summary{};
  push_fragments(dec, b, uneven_sizes(909));
  dec.run_to_end();
  TASK_CHECK(dec.sum.frames == GIRLSHY_FRAMES);
  TASK_CHECK(dec.sum.global_fnv == GIRLSHY_FNV);

  pp_test::reset();
  return 0;
}


// RPS eviction while an in-flight picture still reads old references.
// girlshy continuously installs new RPS that revoke older POCs; park a
// multi-reference reader (decode seq 6 = POC7, which lists POCs 4/2/0 and 9)
// at compute begin, pump the owner forward so later RPS processing and the
// scheduler's deferred-removal/hold machinery exercise the window, then release
// and require a pixel-identical full decode.  A recycled/reclaimed reference
// would corrupt the output or crash; the hold accounting plus the parity hash
// is the deterministic safety check (TSan additionally verifies the races).
static int case_life_rps_eviction_with_readers()
{
  pp_test::reset();
  Bytes b = load_girlshy();
  TASK_CHECK(!b.empty());

  Decoder dec(2, 4);
  TASK_CHECK(dec.d != nullptr);

  pp_test::arm_barrier(PP_EV_COMPUTE_BEGIN, /*seq=*/6, 30000);
  push_whole(dec, b);

  TASK_CHECK(pump_until(dec, [] {
    return pp_test::barrier_arrived(PP_EV_COMPUTE_BEGIN, 6);
  }));

  // Let the owner pump parse/dispatch around the parked reader for a bounded
  // number of steps; the scheduler window and two lanes keep the pipeline
  // advancing for unrelated pictures.
  for (int i = 0; i < 200000; ++i) {
    dec.step();
    if (dec.ctx()->picture_scheduler.debug_active_count() >= 2) break;
  }
  TASK_CHECK(dec.ctx()->picture_scheduler.debug_job_state(6) ==
             (int)PictureJob::Active);

  pp_test::release_barrier();
  pp_test::disarm_barrier();

  TASK_CHECK(dec.run_until_frames(GIRLSHY_FRAMES));
  TASK_CHECK(dec.sum.frames == GIRLSHY_FRAMES);
  TASK_CHECK(dec.sum.global_fnv == GIRLSHY_FNV);
  // The deferred RPS reference-removal path ran for this stream (RPS sets are
  // revoked continuously in girlshy); with the reader parked above, the hold
  // accounting kept its references alive and the parity hash proves the
  // in-flight reader was not affected by the later RPS churn.
  TASK_CHECK(pp_test::deferred_removal_flushes() > 0);

  pp_test::reset();
  return 0;
}


// ===========================================================================
// compat group
// ===========================================================================

static int case_compat_matrix()
{
  pp_test::reset();
  Bytes b = load_girlshy();
  TASK_CHECK(!b.empty());

  Summary ref = run_whole(1, 0, b);
  TASK_CHECK(ref.frames == GIRLSHY_FRAMES);
  TASK_CHECK(ref.b == GIRLSHY_B);
  TASK_CHECK(ref.tmvp == GIRLSHY_TMVP);
  TASK_CHECK(ref.multi == GIRLSHY_MULTI);
  TASK_CHECK(ref.global_fnv == GIRLSHY_FNV);
  const std::string ref_pixels = ref.pixel_canonical();

  const int workers[3] = {0, 2, 4};

  // Whole-stream block: every mode/worker combination must reproduce every
  // pixel and metadata field (PTS/user are the same single-push tags).
  // girlshy.h265 carries a conformance window (conf_win_right_offset=2 in
  // 4:2:0 units), so the API-visible cropped size is 316x240 luma and
  // 158x120 chroma; the pixel hash covers exactly that window.
  TASK_CHECK(ref.recs.front().w_y == 316 && ref.recs.front().h_y == 240);
  TASK_CHECK(ref.recs.front().w_c == 158 && ref.recs.front().h_c == 120);
  TASK_CHECK(ref.recs.front().bpp == 8);

  for (int w : workers) {
    for (int mode = 1; mode <= 2; ++mode) {
      Summary s = run_whole(mode, w, b);
      TASK_CHECK(s.frames == GIRLSHY_FRAMES);
      TASK_CHECK(s.b == GIRLSHY_B);
      TASK_CHECK(s.tmvp == GIRLSHY_TMVP);
      TASK_CHECK(s.multi == GIRLSHY_MULTI);
      TASK_CHECK(s.global_fnv == GIRLSHY_FNV);
      TASK_CHECK(s.pixel_canonical() == ref_pixels);
      TASK_CHECK(s.canonical() == ref.canonical());
      for (const FrameRec& r : s.recs) {
        TASK_CHECK(r.w_y == ref.recs[0].w_y && r.h_y == ref.recs[0].h_y);
        TASK_CHECK(r.w_c == ref.recs[0].w_c && r.h_c == ref.recs[0].h_c);
        TASK_CHECK(r.bpp == 8);
      }
    }
  }

  // Uneven fragmentation: mode 1 vs mode 2 for each worker count, including
  // PTS and per-fragment user_data tags.  Pixel/metadata signature must match
  // the unfragmented reference as well.
  for (int w : workers) {
    Summary a = run_fragments(1, w, b, 20261207);
    Summary c = run_fragments(2, w, b, 20261207);
    TASK_CHECK(a.frames == GIRLSHY_FRAMES);
    TASK_CHECK(c.frames == GIRLSHY_FRAMES);
    TASK_CHECK(a.canonical() == c.canonical());
    TASK_CHECK(a.pixel_canonical() == ref_pixels);
    TASK_CHECK(c.pixel_canonical() == ref_pixels);
    TASK_CHECK(a.global_fnv == GIRLSHY_FNV);
    TASK_CHECK(c.global_fnv == GIRLSHY_FNV);
  }

  // A second, different fragmentation seed must also match across modes.
  {
    Summary a = run_fragments(1, 4, b, 123456789);
    Summary c = run_fragments(2, 4, b, 123456789);
    TASK_CHECK(a.canonical() == c.canonical());
    TASK_CHECK(c.pixel_canonical() == ref_pixels);
  }

  pp_test::reset();
  return 0;
}

static int case_compat_nal_pts()
{
  pp_test::reset();
  Bytes b = load_girlshy();
  TASK_CHECK(!b.empty());

  Summary a = run_nals(1, 2, b);
  Summary c = run_nals(2, 2, b);

  TASK_CHECK(a.frames == GIRLSHY_FRAMES);
  TASK_CHECK(c.frames == GIRLSHY_FRAMES);
  TASK_CHECK(a.global_fnv == GIRLSHY_FNV);
  TASK_CHECK(c.global_fnv == GIRLSHY_FNV);
  // PTS (NAL index of the first slice NAL) and user_data tags must survive
  // and be identical between modes.
  TASK_CHECK(a.canonical() == c.canonical());

  std::set<int64_t> pts;
  for (const FrameRec& r : c.recs) {
    TASK_CHECK(r.pts >= 0);
    pts.insert(r.pts);
  }
  TASK_CHECK((int)pts.size() == GIRLSHY_FRAMES);

  // Output is in display order: POC sequence must be the same as the
  // sequential reference and strictly match the known girlshy reordering
  // (first output POC is 0, then 1,2,3,4,...).
  Summary ref = run_whole(1, 0, b);
  TASK_CHECK(c.pixel_canonical() == ref.pixel_canonical());
  for (size_t i = 0; i < c.recs.size(); ++i) {
    TASK_CHECK(c.recs[i].poc == ref.recs[i].poc);
  }
  TASK_CHECK(c.recs.front().poc == 0);

  pp_test::reset();
  return 0;
}


// ===========================================================================
// Registration (consumed by task_support/driver.c)
// ===========================================================================

extern "C" const struct task_case task_cases[] = {
  { "dependency", "reference_postfilter_gating",   case_dep_gate_reference },
  { "dependency", "independent_pair_overlap",     case_dep_independent_overlap },
  { "dependency", "out_of_order_completion_ordered", case_dep_out_of_order_ordered },

  { "lifetime", "api_range_busy_reset",          case_life_api_busy_reset },
  { "lifetime", "reset_with_inflight_tasks",      case_life_reset_with_inflight },
  { "lifetime", "free_with_inflight_tasks",        case_life_free_with_inflight },
  { "lifetime", "dual_instance_isolation",        case_life_dual_instance },
  { "lifetime", "backlog_recover_reuse",          case_life_backlog_recover_reuse },
  { "lifetime", "rps_eviction_with_readers",     case_life_rps_eviction_with_readers },

  { "compat", "girlshy_matrix_modes_workers_fragments", case_compat_matrix },
  { "compat", "nal_aligned_pts_userdata",         case_compat_nal_pts },
};

extern "C" const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
