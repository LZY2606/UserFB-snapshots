/*
 * Picture-level parallelism tests for libde265 (de265_set_picture_parallelism).
 *
 * This file defines the task_support test cases (task_cases/task_case_count)
 * and is linked with task_support/driver.c which provides main(). It does not
 * define main itself. Assertions use TASK_CHECK; cases are registered in the
 * dependency / lifetime / compat groups requested by task_support/run.sh.
 *
 * The scheduling handshakes use the bounded condition-variable observation
 * points in libde265/picture-scheduler.h. Parallelism is never judged with
 * sleeps or wall-clock timing: the tests wait for concrete hook arrival /
 * stage events and inspect the scheduler snapshot and decoded pixels.
 */

#include "task_support/check.h"

#include "libde265/de265.h"
#include "libde265/image.h"
#include "libde265/slice.h"
#include "libde265/picture-scheduler.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

using namespace de265_psched;

using Snapshot = PictureScheduler::Snapshot;

namespace {

const char* kStreamPath = "testdata/girlshy.h265";
constexpr int kExpectedFrames = 75;
constexpr uint64_t kBaselineFnv = 0x1b919cddc637ccacull; // mode1, workers 0/2

/* ----------------------------- input helpers ---------------------------- */

std::vector<unsigned char> load_file(const std::string& path)
{
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return {};
  }
  return std::vector<unsigned char>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

// Split a raw Annex-B bytestream into NAL payloads (start code removed, NAL
// header and stuffing retained).
std::vector<std::vector<unsigned char>> split_nals(const std::vector<unsigned char>& b)
{
  struct Sc { size_t sc; size_t payload; };
  std::vector<Sc> nals;
  for (size_t i = 0; i + 3 < b.size();) {
    if (b[i] == 0 && b[i + 1] == 0) {
      if (b[i + 2] == 1) { nals.push_back({i, i + 3}); i += 3; continue; }
      if (b[i + 2] == 0 && i + 4 < b.size() && b[i + 3] == 1) {
        nals.push_back({i, i + 4}); i += 4; continue;
      }
    }
    ++i;
  }

  std::vector<std::vector<unsigned char>> out;
  for (size_t k = 0; k < nals.size(); k++) {
    size_t end = (k + 1 < nals.size()) ? nals[k + 1].sc : b.size();
    out.emplace_back(b.begin() + nals[k].payload, b.begin() + end);
  }
  return out;
}

// Deterministic unequal chunk boundaries (sizes 1..199, walk the stream).
std::vector<std::vector<unsigned char>> uneven_chunks(const std::vector<unsigned char>& b)
{
  std::vector<std::vector<unsigned char>> chunks;
  size_t pos = 0;
  unsigned seed = 12345;
  while (pos < b.size()) {
    seed = seed * 1103515245u + 12345u;
    size_t len = 1 + (seed >> 16) % 199;
    if (len > b.size() - pos) len = b.size() - pos;
    chunks.emplace_back(b.begin() + pos, b.begin() + pos + len);
    pos += len;
  }
  return chunks;
}

/* ----------------------------- result model ----------------------------- */

struct FrameSig {
  uint64_t hash = 0;   // per-frame FNV-1a over the three visible planes
  long long pts = 0;
  int poc = -1;
  int slice_type = -1;
  int n_l0 = 0, n_l1 = 0;
  int tmvp = 0;
  int multi_ref = 0;
};

struct RunResult {
  int frames = 0;
  int fatal_error = 0;
  std::string fatal_text;
  bool saw_buffer_full = false;
  std::vector<FrameSig> frames_sig;
  int b_frames = 0;
  int tmvp_frames = 0;
  int multi_frames = 0;
  int max_active = 0;
  uint64_t aggregate_hash = 14695981039346656037ull;
};

uint64_t frame_fnv(const de265_image* im, uint64_t h)
{
  for (int c = 0; c < 3; c++) {
    int stride = 0;
    int w = de265_get_image_width(im, c);
    int hgt = de265_get_image_height(im, c);
    const unsigned char* plane = de265_get_image_plane(im, c, &stride);
    if (!plane || w <= 0 || hgt <= 0) continue;
    for (int y = 0; y < hgt; y++) {
      const unsigned char* row = plane + (size_t)y * stride;
      for (int x = 0; x < w; x++) {
        h ^= row[x];
        h *= 1099511628211ull;
      }
    }
  }
  return h;
}

void collect_frame(const de265_image* im, RunResult& r)
{
  FrameSig f;
  f.pts = de265_get_image_PTS(im);
  f.poc = im->PicOrderCntVal;
  f.hash = frame_fnv(im, 14695981039346656037ull);
  r.aggregate_hash = frame_fnv(im, r.aggregate_hash);

  bool isB = false, tmvp = false, multi = false;
  int st = -1, n0 = 0, n1 = 0;
  for (const slice_segment_header* sh : im->slices) {
    if (!sh) continue;
    st = sh->slice_type;
    n0 = std::max(n0, (int)sh->num_ref_idx_l0_active);
    n1 = std::max(n1, (int)sh->num_ref_idx_l1_active);
    if (sh->slice_type == SLICE_TYPE_B) isB = true;
    if (sh->slice_temporal_mvp_enabled_flag) tmvp = true;
    if (sh->num_ref_idx_l0_active > 1 || sh->num_ref_idx_l1_active > 1) multi = true;
  }
  f.slice_type = st; f.n_l0 = n0; f.n_l1 = n1; f.tmvp = tmvp ? 1 : 0; f.multi_ref = multi ? 1 : 0;

  r.b_frames += isB ? 1 : 0;
  r.tmvp_frames += tmvp ? 1 : 0;
  r.multi_frames += multi ? 1 : 0;
  r.frames_sig.push_back(f);
  ++r.frames;
}

enum Delivery { BLOCK = 0, FRAGMENTS = 1, NAL_UNITS = 2 };

static void push_delivery(de265_decoder_context* d,
                          const std::vector<unsigned char>& bytes,
                          Delivery delivery, int pts_mode)
{
  if (delivery == BLOCK) {
    de265_push_data(d, bytes.data(), (int)bytes.size(), 1234, nullptr);
    de265_flush_data(d);
  }
  else if (delivery == FRAGMENTS) {
    auto chunks = uneven_chunks(bytes);
    for (size_t i = 0; i < chunks.size(); i++) {
      de265_push_data(d, chunks[i].data(), (int)chunks[i].size(),
                       (de265_PTS)(pts_mode ? (long long)i * 1000 : 7), nullptr);
    }
    de265_flush_data(d);
  }
  else {
    auto nals = split_nals(bytes);
    for (size_t i = 0; i < nals.size(); i++) {
      de265_push_NAL(d, nals[i].data(), (int)nals[i].size(),
                     (de265_PTS)(pts_mode ? (long long)i : 0), nullptr);
    }
    de265_flush_data(d);
  }
}

// Run the decode loop on an already created/configured decoder, pushing the
// stream with the requested delivery and collecting all output signatures.
RunResult run_on_decoder(de265_decoder_context* d,
                         const std::vector<unsigned char>& bytes,
                         Delivery delivery, int pts_mode = 0,
                         int max_loops = 5000000)
{
  RunResult r;
  push_delivery(d, bytes, delivery, pts_mode);

  int more = 1;
  for (int loops = 0; loops < max_loops; ++loops) {
    de265_error e = de265_decode(d, &more);
    if (e == DE265_ERROR_IMAGE_BUFFER_FULL) r.saw_buffer_full = true;
    const de265_image* im;
    while ((im = de265_get_next_picture(d)) != nullptr) {
      collect_frame(im, r);
    }
    if (e == DE265_ERROR_WAITING_FOR_INPUT_DATA) break;
    if (e != DE265_OK && e != DE265_ERROR_IMAGE_BUFFER_FULL) {
      r.fatal_error = (int)e;
      r.fatal_text = de265_get_error_text(e);
      break;
    }
    if (r.frames >= kExpectedFrames) break;
    if (!more && r.frames > 0) {
      bool progressed = false;
      for (int k = 0; k < 64; k++) {
        int m2 = 0;
        de265_error e2 = de265_decode(d, &m2);
        while ((im = de265_get_next_picture(d)) != nullptr) { collect_frame(im, r); progressed = true; }
        if (e2 == DE265_ERROR_WAITING_FOR_INPUT_DATA) break;
        if (r.frames >= kExpectedFrames) break;
      }
      if (!progressed && r.frames < kExpectedFrames) break;
    }
  }

  if (de265_get_picture_parallelism(d) == 2) {
    r.max_active = snapshot(d).max_active_pictures;
  }
  return r;
}

// Create/configure a decoder, run the sequence and free it (unless out_d is
// provided, in which case the caller owns the returned context).
RunResult run_sequence(const std::vector<unsigned char>& bytes, int mode, int workers,
                       Delivery delivery, int pts_mode = 0,
                       de265_decoder_context** out_d = nullptr)
{
  RunResult r;
  de265_decoder_context* d = de265_new_decoder();
  if (!d) { r.fatal_error = -1; r.fatal_text = "new_decoder"; return r; }

  if (workers > 0) {
    de265_error e = de265_start_worker_threads(d, workers);
    if (e != DE265_OK) { r.fatal_error = (int)e; r.fatal_text = "start_threads"; de265_free_decoder(d); return r; }
  }
  de265_error se = de265_set_picture_parallelism(d, mode);
  if (se != DE265_OK) { r.fatal_error = (int)se; r.fatal_text = "set_parallelism"; de265_free_decoder(d); return r; }

  r = run_on_decoder(d, bytes, delivery, pts_mode);

  if (out_d) {
    *out_d = d; // caller frees
  }
  else {
    de265_free_decoder(d);
  }
  return r;
}

bool same_pixels(const RunResult& a, const RunResult& b)
{
  if (a.frames_sig.size() != b.frames_sig.size()) return false;
  for (size_t i = 0; i < a.frames_sig.size(); i++) {
    if (a.frames_sig[i].hash != b.frames_sig[i].hash) return false;
  }
  return true;
}

bool same_metadata(const RunResult& a, const RunResult& b)
{
  if (a.frames_sig.size() != b.frames_sig.size()) return false;
  for (size_t i = 0; i < a.frames_sig.size(); i++) {
    const FrameSig& x = a.frames_sig[i];
    const FrameSig& y = b.frames_sig[i];
    if (x.poc != y.poc || x.slice_type != y.slice_type ||
        x.n_l0 != y.n_l0 || x.n_l1 != y.n_l1 ||
        x.tmvp != y.tmvp || x.multi_ref != y.multi_ref) {
      return false;
    }
  }
  return true;
}

std::vector<long long> pts_vector(const RunResult& r)
{
  std::vector<long long> v;
  v.reserve(r.frames_sig.size());
  for (const auto& f : r.frames_sig) v.push_back(f.pts);
  return v;
}

/* Drive a decoder with an armed handshake while the caller polls. The loop
   runs on the test (owner) thread; worker tasks reach the barrier on pool
   threads. Returns the decoder with the barrier still parked/tripped and the
   snapshot at arrival via the out parameter. The caller must release the
   barrier (or reset/free the decoder, which releases it) before draining. */
de265_decoder_context* start_handshake(const std::vector<unsigned char>& bytes, int workers,
                                      const BarrierSpec& spec, Snapshot* snapAtArrival,
                                      int* framesAtArrival)
{
  TestControl::instance().reset();
  if (!TestControl::instance().arm_barrier(spec)) {
    return nullptr;
  }

  de265_decoder_context* d = de265_new_decoder();
  if (!d) return nullptr;
  de265_start_worker_threads(d, workers);
  de265_set_picture_parallelism(d, 2);
  de265_push_data(d, bytes.data(), (int)bytes.size(), 0, nullptr);
  de265_flush_data(d);

  int frames = 0;
  bool arrived = false;
  // Note: output pictures are intentionally NOT drained here. The handshake
  // window is early in the stream and draining would consume frames that the
  // final full-run collector must account for; the owner pump still advances
  // scheduling because de265_decode() runs the scheduler pump each call.
  for (int i = 0; i < 2000000 && !arrived; ++i) {
    int more = 0;
    de265_decode(d, &more);
    if (TestControl::instance().wait_barrier_arrived(50)) {
      arrived = true;
    }
  }
  (void)frames;
  if (!arrived) {
    TestControl::instance().release_all();
    de265_free_decoder(d);
    return nullptr;
  }
  if (snapAtArrival) *snapAtArrival = snapshot(d);
  if (framesAtArrival) *framesAtArrival = frames;
  return d;
}

// Simple completion loop collecting full signatures (used after handshakes).
RunResult drain_to_end(de265_decoder_context* d)
{
  RunResult r;
  for (int i = 0; i < 5000000; ++i) {
    int more = 0;
    de265_error e = de265_decode(d, &more);
    const de265_image* im;
    while ((im = de265_get_next_picture(d)) != nullptr) collect_frame(im, r);
    if (r.frames >= kExpectedFrames) break;
    if (e == DE265_ERROR_WAITING_FOR_INPUT_DATA) break;
    if (e != DE265_OK && e != DE265_ERROR_IMAGE_BUFFER_FULL) {
      r.fatal_error = (int)e; r.fatal_text = de265_get_error_text(e); break;
    }
  }
  return r;
}

// Driver-thread handshake harness: the de265 context is used only by the
// driver thread (the supported multi-threaded-owner pattern), while the test
// thread orchestrates the bounded CV handshakes and reads the thread-safe
// scheduler snapshot. A "sched-done" barrier parks the driver inside the
// scheduler's completion handoff, so no worker-pool thread is blocked.
struct HandshakeDriver {
  de265_decoder_context* d = nullptr;
  RunResult result;
  std::thread thread;
};

static HandshakeDriver* launch_handshake_driver(const std::vector<unsigned char>& bytes,
                                               int workers)
{
  auto* hd = new HandshakeDriver();
  hd->thread = std::thread([hd, bytes, workers]() {
    de265_decoder_context* d = de265_new_decoder();
    hd->d = d;
    if (d == nullptr) return;
    de265_start_worker_threads(d, workers);
    de265_set_picture_parallelism(d, 2);
    de265_push_data(d, bytes.data(), (int)bytes.size(), 0, nullptr);
    de265_flush_data(d);

    int more = 1;
    for (int i = 0; i < 5000000 && hd->result.frames < kExpectedFrames; ++i) {
      de265_error e = de265_decode(d, &more);
      const de265_image* im;
      while ((im = de265_get_next_picture(d)) != nullptr) {
        collect_frame(im, hd->result);
      }
      if (e == DE265_ERROR_WAITING_FOR_INPUT_DATA) break;
      if (e != DE265_OK && e != DE265_ERROR_IMAGE_BUFFER_FULL) {
        hd->result.fatal_error = (int)e;
        hd->result.fatal_text = de265_get_error_text(e);
        break;
      }
    }
  });
  return hd;
}

static void join_handshake_driver(HandshakeDriver* hd)
{
  hd->thread.join();
}

static void free_handshake_driver(HandshakeDriver* hd)
{
  if (hd->d != nullptr) de265_free_decoder(hd->d);
  delete hd;
}

} // namespace

/* ============================ dependency group ========================== */

// Scenario 1: hold the reference POC0 at its scheduler completion handoff
// (after its reconstruction/deblock/SAO tasks have run). The dependent POC4
// must not have launched any compute. The handshake is a bounded CV exchange
// between the test thread and the driver thread; no sleep/timing judgment.
static int case_dep_reference_blocks(void)
{
  auto bytes = load_file(kStreamPath);
  TASK_CHECK(!bytes.empty());

  TestControl& ctl = TestControl::instance();
  ctl.reset();
  TASK_CHECK(ctl.arm_barrier({"sched-done", 0, -1, 15000}));

  HandshakeDriver* hd = launch_handshake_driver(bytes, 6);
  TASK_CHECK(hd != nullptr);
  // hd->d is published by the driver thread before the barrier arrival handshake.

  TASK_CHECK(ctl.wait_barrier_arrived(15000));

  Snapshot snap = snapshot(hd->d);
  bool poc0AtCompletionGate = false;
  bool poc4Waiting = false;
  bool poc4NotLaunched = true;
  for (const auto& j : snap.jobs) {
    if (j.poc == 0) {
      // The hook runs before the stage flips to STAGE_DONE.
      poc0AtCompletionGate = (j.stage == STAGE_FILTER);
      // The reference's own post-processing tasks really executed.
      TASK_CHECK(ctl.hook_count("deblock-row", 0) >= 8);
      TASK_CHECK(ctl.hook_count("sao-row", 0) >= 4);
    }
    if (j.poc == 4) {
      poc4Waiting = (j.stage == STAGE_WAIT_DEPS || j.stage == STAGE_PARSE);
      if (j.slice_launched) poc4NotLaunched = false;
    }
  }
  TASK_CHECK(poc0AtCompletionGate);
  TASK_CHECK(poc4Waiting);
  TASK_CHECK(poc4NotLaunched);

  ctl.release_all();
  join_handshake_driver(hd);

  TASK_CHECK(hd->result.frames == kExpectedFrames);
  TASK_CHECK(hd->result.fatal_error == 0);
  TASK_CHECK(hd->result.aggregate_hash == kBaselineFnv);
  free_handshake_driver(hd);
  return 0;
}

// Scenario 2: hold the unrelated picture POC1 (decode order 3) at its
// completion gate. POC3 (decode order 4) shares predecessors but does not
// reference POC1; it must have launched and run its WPP/filter compute while
// POC1 is held.
static int case_dep_unrelated_overlap(void)
{
  auto bytes = load_file(kStreamPath);
  TASK_CHECK(!bytes.empty());

  TestControl& ctl = TestControl::instance();
  ctl.reset();
  TASK_CHECK(ctl.arm_barrier({"sched-done", 1, -1, 15000}));

  HandshakeDriver* hd = launch_handshake_driver(bytes, 6);
  TASK_CHECK(hd != nullptr);

  TASK_CHECK(ctl.wait_barrier_arrived(15000));

  Snapshot snap = snapshot(hd->d);
  bool poc1Held = false;
  bool poc3Launched = false;
  int activeAtSnapshot = 0;
  for (const auto& j : snap.jobs) {
    if (j.poc == 1) poc1Held = (j.stage == STAGE_FILTER);
    if (j.poc == 3) poc3Launched = j.slice_launched;
    if (j.stage == STAGE_SLICE || j.stage == STAGE_FILTER) ++activeAtSnapshot;
  }
  TASK_CHECK(poc1Held);
  TASK_CHECK(poc3Launched);
  // Two pictures were concurrently in compute at some point (cap is 2).
  TASK_CHECK(snap.max_active_pictures >= 2);
  // POC3's WPP rows executed on the shared pool while POC1 was held. The
  // filter-task counts are checked after the run drains (below), since at the
  // exact gate instant POC3's filter tasks may still be queued.
  TASK_CHECK(ctl.hook_count("wpp-row", 3) == 4);

  ctl.release_all();
  join_handshake_driver(hd);

  TASK_CHECK(hd->result.frames == kExpectedFrames);
  TASK_CHECK(hd->result.fatal_error == 0);
  TASK_CHECK(hd->result.aggregate_hash == kBaselineFnv);
  TASK_CHECK(hd->result.b_frames >= 50);
  // Full POC3 pipeline ran on the pool while the dual-picture schedule was on.
  TASK_CHECK(ctl.hook_count("wpp-row", 3) == 4);
  TASK_CHECK(ctl.hook_count("deblock-row", 3) == 8);
  TASK_CHECK(ctl.hook_count("sao-row", 3) == 4);
  free_handshake_driver(hd);
  return 0;
}

// Scenario 3: let the later decode-order picture POC3 reach its completion
// gate first; the output handed to the original DPB logic must stay in decode
// order and the final display sequence/PTS-equivalent POC order must be exact.
static int case_dep_late_finish_ordered(void)
{
  auto bytes = load_file(kStreamPath);
  TASK_CHECK(!bytes.empty());

  TestControl& ctl = TestControl::instance();
  ctl.reset();
  TASK_CHECK(ctl.arm_barrier({"sched-done", 3, -1, 15000}));

  HandshakeDriver* hd = launch_handshake_driver(bytes, 6);
  TASK_CHECK(hd != nullptr);

  TASK_CHECK(ctl.wait_barrier_arrived(15000));

  // The driver is parked at POC3's completion handoff. Everything the driver
  // has already drained into hd->result is an ordered output prefix.
  Snapshot snap = snapshot(hd->d);
  bool poc3AtGate = false;
  for (const auto& j : snap.jobs) {
    if (j.poc == 3) poc3AtGate = (j.stage == STAGE_FILTER);
  }
  TASK_CHECK(poc3AtGate);

  const auto& sig = hd->result.frames_sig;
  for (size_t i = 1; i < sig.size(); i++) {
    TASK_CHECK(sig[i].poc > sig[i - 1].poc); // DPB display order preserved
  }
  // POC3 itself must not have been output before the decode-order head ahead
  // of it was finalized.
  for (const FrameSig& f : sig) {
    TASK_CHECK(f.poc != 3);
  }

  ctl.release_all();
  join_handshake_driver(hd);

  TASK_CHECK(hd->result.frames == kExpectedFrames);
  TASK_CHECK(hd->result.fatal_error == 0);
  TASK_CHECK(hd->result.aggregate_hash == kBaselineFnv);
  for (size_t i = 0; i < hd->result.frames_sig.size(); i++) {
    TASK_CHECK(hd->result.frames_sig[i].poc == (int)i);
  }
  free_handshake_driver(hd);
  return 0;
}

static int case_dep_feature_coverage(void)
{
  auto bytes = load_file(kStreamPath);
  TASK_CHECK(!bytes.empty());
  TestControl::instance().reset();

  RunResult r = run_sequence(bytes, 2, 4, BLOCK);
  TASK_CHECK(r.frames == kExpectedFrames);
  TASK_CHECK(r.fatal_error == 0);
  TASK_CHECK(r.aggregate_hash == kBaselineFnv);
  // girlshy.h265: 57 B pictures with dual lists, 74 TMVP, 72 multi-ref.
  TASK_CHECK(r.b_frames >= 50);
  TASK_CHECK(r.tmvp_frames >= 70);
  TASK_CHECK(r.multi_frames >= 60);
  TASK_CHECK(r.max_active >= 2);

  // Every picture has 4 WPP rows and 8 deblock row tasks in this stream.
  TASK_CHECK(TestControl::instance().hook_count("wpp-row") == (uint64_t)kExpectedFrames * 4);
  TASK_CHECK(TestControl::instance().hook_count("deblock-row") >= (uint64_t)kExpectedFrames * 8);
  TASK_CHECK(TestControl::instance().hook_count("sao-row") == (uint64_t)kExpectedFrames * 4);
  return 0;
}

static int case_dep_rps_hold_lifetime(void)
{
  auto bytes = load_file(kStreamPath);
  TASK_CHECK(!bytes.empty());

  // Force DPB/output backpressure: do not drain while running batches, so RPS
  // revocation and slot pressure coincide with in-flight picture jobs. Output
  // is only collected afterwards, so all 75 frames are counted by the final
  // collector.
  de265_decoder_context* d = de265_new_decoder();
  TASK_CHECK(d != nullptr);
  de265_start_worker_threads(d, 4);
  TASK_CHECK(de265_set_picture_parallelism(d, 2) == DE265_OK);
  de265_push_data(d, bytes.data(), (int)bytes.size(), 7, nullptr);
  de265_flush_data(d);

  bool sawFull = false;
  int activeChecks = 0;
  for (int cycle = 0; cycle < 8; cycle++) {
    for (int i = 0; i < 300; i++) {
      int more = 0;
      de265_error e = de265_decode(d, &more);
      if (e == DE265_ERROR_IMAGE_BUFFER_FULL) sawFull = true;
    }
    Snapshot s = snapshot(d);
    for (const auto& j : s.jobs) {
      TASK_CHECK(j.own_holds >= 0);
      if (j.stage == STAGE_SLICE || j.stage == STAGE_FILTER) {
        // A computing job holds its own image; while its reference lists are
        // held, their slots cannot be recycled either (ref_count >= 1).
        TASK_CHECK(j.own_holds >= 1);
        TASK_CHECK(j.ref_count >= 1 || j.poc == 0);
        ++activeChecks;
      }
    }
  }
  TASK_CHECK(activeChecks > 0); // the batch window really caught computing jobs

  RunResult r = drain_to_end(d);
  de265_free_decoder(d);

  TASK_CHECK(r.frames == kExpectedFrames);
  TASK_CHECK(r.fatal_error == 0);
  TASK_CHECK(r.aggregate_hash == kBaselineFnv);
  TASK_CHECK(sawFull); // backpressure path was actually exercised
  return 0;
}

/* ============================= lifetime group =========================== */

static int case_life_api_rules(void)
{
  de265_decoder_context* d = de265_new_decoder();
  TASK_CHECK(d != nullptr);

  TASK_CHECK(de265_get_picture_parallelism(d) == 1);
  TASK_CHECK(de265_set_picture_parallelism(d, 2) == DE265_OK);
  TASK_CHECK(de265_get_picture_parallelism(d) == 2);

  // Out-of-range values are rejected and leave the configured value untouched.
  TASK_CHECK(de265_set_picture_parallelism(d, 3) == DE265_ERROR_CODED_PARAMETER_OUT_OF_RANGE);
  TASK_CHECK(de265_get_picture_parallelism(d) == 2);
  TASK_CHECK(de265_set_picture_parallelism(d, 0) == DE265_ERROR_CODED_PARAMETER_OUT_OF_RANGE);
  TASK_CHECK(de265_get_picture_parallelism(d) == 2);
  TASK_CHECK(de265_get_error_text(DE265_ERROR_PICTURE_PARALLELISM_BUSY) != nullptr);

  // Pushing input locks the configuration until reset.
  auto bytes = load_file(kStreamPath);
  TASK_CHECK(!bytes.empty());
  de265_push_data(d, bytes.data(), (int)bytes.size(), 0, nullptr);
  TASK_CHECK(de265_set_picture_parallelism(d, 1) == DE265_ERROR_PICTURE_PARALLELISM_BUSY);
  TASK_CHECK(de265_get_picture_parallelism(d) == 2);

  // reset preserves the mode and empties the input queue; configuration can
  // then be changed again.
  de265_reset(d);
  TASK_CHECK(de265_get_picture_parallelism(d) == 2);
  TASK_CHECK(de265_get_number_of_NAL_units_pending(d) == 0);
  TASK_CHECK(de265_get_next_picture(d) == nullptr);
  TASK_CHECK(de265_set_picture_parallelism(d, 1) == DE265_OK);
  TASK_CHECK(de265_get_picture_parallelism(d) == 1);
  TASK_CHECK(de265_set_picture_parallelism(d, 2) == DE265_OK);

  TASK_CHECK(de265_free_decoder(d) == DE265_OK);
  return 0;
}

static int case_life_reset_midflight(void)
{
  auto bytes = load_file(kStreamPath);
  TASK_CHECK(!bytes.empty());

  Snapshot snap;
  de265_decoder_context* d = start_handshake(bytes, 4, {"deblock-row", 0, -1, 10000},
                                             &snap, nullptr);
  TASK_CHECK(d != nullptr);
  bool poc0Filter = false;
  for (const auto& j : snap.jobs) if (j.poc == 0) poc0Filter = (j.stage == STAGE_FILTER);
  TASK_CHECK(poc0Filter);

  // Reset while pool tasks are in flight (one worker parked at the barrier).
  // reset() must release handshakes, join the pool, clear old tasks/output and
  // preserve the parallelism configuration.
  de265_reset(d);
  TASK_CHECK(de265_get_picture_parallelism(d) == 2);
  TASK_CHECK(de265_get_next_picture(d) == nullptr);
  TASK_CHECK(de265_get_number_of_NAL_units_pending(d) == 0);

  TestControl::instance().reset();

  // Reuse the same (reset) instance with a fresh stream; the mode and the
  // worker pool were preserved/restarted by de265_reset().
  RunResult r = run_on_decoder(d, bytes, BLOCK, 0);
  de265_free_decoder(d);

  TASK_CHECK(r.frames == kExpectedFrames);
  TASK_CHECK(r.fatal_error == 0);
  TASK_CHECK(r.aggregate_hash == kBaselineFnv);
  return 0;
}

static int case_life_free_midflight(void)
{
  auto bytes = load_file(kStreamPath);
  TASK_CHECK(!bytes.empty());

  Snapshot snap;
  de265_decoder_context* d = start_handshake(bytes, 4, {"deblock-row", 0, -1, 10000},
                                             &snap, nullptr);
  TASK_CHECK(d != nullptr);
  bool active = snap.active_pictures >= 1;
  TASK_CHECK(active);

  // Free with tasks (and a parked handshake worker) still in flight. The
  // teardown must unblock waits, join workers and release everything. This
  // case completing is the assertion; ASan/UBSan runs cover memory safety.
  de265_error fe = de265_free_decoder(d);
  TASK_CHECK(fe == DE265_OK);
  return 0;
}

static int case_life_backlog_recover_reuse(void)
{
  auto bytes = load_file(kStreamPath);
  TASK_CHECK(!bytes.empty());

  // Phase 1: repeated output backlog cycles without draining inside the
  // batches, then recover by draining.
  de265_decoder_context* d = de265_new_decoder();
  TASK_CHECK(d != nullptr);
  de265_start_worker_threads(d, 4);
  de265_set_picture_parallelism(d, 2);
  de265_push_data(d, bytes.data(), (int)bytes.size(), 11, nullptr);
  de265_flush_data(d);

  bool sawFull = false;
  for (int cycle = 0; cycle < 8; cycle++) {
    for (int i = 0; i < 250; i++) {
      int more = 0;
      de265_error e = de265_decode(d, &more);
      if (e == DE265_ERROR_IMAGE_BUFFER_FULL) sawFull = true;
    }
    // Do not consume output between batches: the output/DPB backlog is what
    // this phase exercises. The single drain below recovers all frames.
  }
  RunResult r = drain_to_end(d);
  TASK_CHECK(r.frames == kExpectedFrames);
  TASK_CHECK(r.fatal_error == 0);
  TASK_CHECK(r.aggregate_hash == kBaselineFnv);
  TASK_CHECK(sawFull);

  // Reset and reuse the instance for a fragment-delivered run.
  de265_reset(d);
  TASK_CHECK(de265_get_picture_parallelism(d) == 2);
  TestControl::instance().reset();

  auto chunks = uneven_chunks(bytes);
  for (size_t i = 0; i < chunks.size(); i++) {
    de265_push_data(d, chunks[i].data(), (int)chunks[i].size(), (de265_PTS)i, nullptr);
  }
  de265_flush_data(d);
  RunResult r2 = drain_to_end(d);
  de265_free_decoder(d);

  TASK_CHECK(r2.frames == kExpectedFrames);
  TASK_CHECK(r2.aggregate_hash == kBaselineFnv);
  return 0;
}

static int case_life_dual_instance_isolation(void)
{
  auto bytesA = load_file(kStreamPath);
  auto bytesB = load_file(kStreamPath);
  TASK_CHECK(!bytesA.empty() && !bytesB.empty());
  TestControl::instance().reset();

  RunResult ra, rb;
  std::thread ta([&] { ra = run_sequence(bytesA, 2, 2, BLOCK); });
  std::thread tb([&] { rb = run_sequence(bytesB, 2, 2, BLOCK); });
  ta.join();
  tb.join();

  TASK_CHECK(ra.frames == kExpectedFrames);
  TASK_CHECK(rb.frames == kExpectedFrames);
  TASK_CHECK(ra.fatal_error == 0 && rb.fatal_error == 0);
  TASK_CHECK(ra.aggregate_hash == kBaselineFnv);
  TASK_CHECK(rb.aggregate_hash == kBaselineFnv);
  TASK_CHECK(same_pixels(ra, rb));
  TASK_CHECK(same_metadata(ra, rb));
  return 0;
}

static int case_life_reset_after_full_stream(void)
{
  auto bytes = load_file(kStreamPath);
  TASK_CHECK(!bytes.empty());

  RunResult r1 = run_sequence(bytes, 2, 4, NAL_UNITS, 1);
  TASK_CHECK(r1.frames == kExpectedFrames);
  TASK_CHECK(r1.aggregate_hash == kBaselineFnv);

  // Reuse a fresh context through reset after a complete stream (the setter
  // is still locked until reset).
  de265_decoder_context* d = de265_new_decoder();
  TASK_CHECK(d != nullptr);
  de265_start_worker_threads(d, 2);
  de265_set_picture_parallelism(d, 2);
  de265_push_data(d, bytes.data(), (int)bytes.size(), 0, nullptr);
  de265_flush_data(d);
  RunResult r2 = drain_to_end(d);
  TASK_CHECK(r2.frames == kExpectedFrames);
  de265_reset(d);
  TASK_CHECK(de265_get_picture_parallelism(d) == 2);
  TASK_CHECK(de265_get_next_picture(d) == nullptr);
  RunResult r3 = run_on_decoder(d, bytes, BLOCK, 0);
  de265_free_decoder(d);
  TASK_CHECK(r3.frames == kExpectedFrames);
  TASK_CHECK(r3.aggregate_hash == kBaselineFnv);
  return 0;
}

/* ============================== compat group ============================ */

static int case_compat_matrix(void)
{
  auto bytes = load_file(kStreamPath);
  TASK_CHECK(!bytes.empty());

  RunResult canonical = run_sequence(bytes, 1, 0, BLOCK);
  TASK_CHECK(canonical.frames == kExpectedFrames);
  TASK_CHECK(canonical.aggregate_hash == kBaselineFnv);

  RunResult fragRef = run_sequence(bytes, 1, 0, FRAGMENTS, 1);
  TASK_CHECK(fragRef.frames == kExpectedFrames);
  TASK_CHECK(fragRef.aggregate_hash == kBaselineFnv);
  std::vector<long long> fragPtsRef = pts_vector(fragRef);

  const int modes[2] = {1, 2};
  const int workers[3] = {0, 2, 4};
  const Delivery deliveries[2] = {BLOCK, FRAGMENTS};

  for (Delivery del : deliveries) {
    for (int mode : modes) {
      for (int w : workers) {
        RunResult r = run_sequence(bytes, mode, w, del, 1);
        TASK_CHECK(r.frames == kExpectedFrames);
        TASK_CHECK(r.fatal_error == 0);
        TASK_CHECK(r.aggregate_hash == kBaselineFnv);
        TASK_CHECK(same_pixels(r, canonical));
        TASK_CHECK(same_metadata(r, canonical));
        if (del == FRAGMENTS) {
          TASK_CHECK(pts_vector(r) == fragPtsRef);
        }
        else {
          for (const FrameSig& f : r.frames_sig) TASK_CHECK(f.pts == 1234);
        }
        if (mode == 2 && w > 0) {
          TASK_CHECK(r.max_active >= 2);
        }
        else {
          TASK_CHECK(r.max_active == 0 || mode == 1);
        }
      }
    }
  }
  return 0;
}

static int case_compat_nal_pts(void)
{
  auto bytes = load_file(kStreamPath);
  TASK_CHECK(!bytes.empty());

  auto nals = split_nals(bytes);
  TASK_CHECK(nals.size() == 78); // VPS/SPS/PPS + 75 slice NALs

  RunResult m1 = run_sequence(bytes, 1, 4, NAL_UNITS, 1);
  RunResult m2 = run_sequence(bytes, 2, 4, NAL_UNITS, 1);
  TASK_CHECK(m1.frames == kExpectedFrames && m2.frames == kExpectedFrames);
  TASK_CHECK(same_pixels(m1, m2));
  TASK_CHECK(pts_vector(m1) == pts_vector(m2));

  // Slice NALs are global NAL indices 3..77 (VPS=0,SPS=1,PPS=2); PTS is the
  // NAL index and travels with the picture through reordered output.
  std::vector<long long> pts = pts_vector(m2);
  std::vector<long long> sorted = pts;
  std::sort(sorted.begin(), sorted.end());
  for (int i = 0; i < kExpectedFrames; i++) {
    TASK_CHECK(sorted[i] == (long long)(i + 3));
  }
  for (size_t i = 0; i < m2.frames_sig.size(); i++) {
    TASK_CHECK(m2.frames_sig[i].poc == (int)i);
  }
  return 0;
}

static int case_compat_original_path_baseline(void)
{
  auto bytes = load_file(kStreamPath);
  TASK_CHECK(!bytes.empty());

  RunResult w0 = run_sequence(bytes, 1, 0, BLOCK);
  RunResult w2 = run_sequence(bytes, 1, 2, BLOCK);
  RunResult w4 = run_sequence(bytes, 1, 4, BLOCK);
  TASK_CHECK(w0.frames == kExpectedFrames);
  TASK_CHECK(w2.frames == kExpectedFrames);
  TASK_CHECK(w4.frames == kExpectedFrames);
  TASK_CHECK(w0.aggregate_hash == kBaselineFnv);
  TASK_CHECK(w2.aggregate_hash == kBaselineFnv);
  TASK_CHECK(w4.aggregate_hash == kBaselineFnv);
  TASK_CHECK(same_pixels(w0, w2));
  TASK_CHECK(same_pixels(w2, w4));
  TASK_CHECK(w0.b_frames == w4.b_frames);
  TASK_CHECK(w0.tmvp_frames == w4.tmvp_frames);
  TASK_CHECK(w0.multi_frames == w4.multi_frames);
  return 0;
}

/* ------------------------------ registration ---------------------------- */

const struct task_case task_cases[] = {
  {"dependency", "reference_blocks_dependent",      case_dep_reference_blocks},
  {"dependency", "unrelated_picture_overlap",      case_dep_unrelated_overlap},
  {"dependency", "late_finish_stays_ordered",      case_dep_late_finish_ordered},
  {"dependency", "feature_coverage_b_wpp_tmvp",    case_dep_feature_coverage},
  {"dependency", "rps_revoke_hold_keeps_readers",   case_dep_rps_hold_lifetime},

  {"lifetime",   "api_values_and_busy_rules",      case_life_api_rules},
  {"lifetime",   "reset_with_inflight_tasks",      case_life_reset_midflight},
  {"lifetime",   "free_with_inflight_tasks",       case_life_free_midflight},
  {"lifetime",   "backlog_recover_and_reuse",      case_life_backlog_recover_reuse},
  {"lifetime",   "dual_instance_isolation",       case_life_dual_instance_isolation},
  {"lifetime",   "reset_after_full_stream",        case_life_reset_after_full_stream},

  {"compat",     "matrix_mode_workers_delivery",   case_compat_matrix},
  {"compat",     "nal_pts_and_metadata",           case_compat_nal_pts},
  {"compat",     "original_path_baseline_hash",    case_compat_original_path_baseline},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
