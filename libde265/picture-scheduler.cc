/*
 * H.265 video codec.
 * Copyright (c) 2013-2026 struktur AG, Dirk Farin <farin@struktur.de>
 *
 * This file is part of libde265.
 *
 * libde265 is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Lesser General Public License as
 * published by the Free Software Foundation, either version 3 of
 * the License, or (at your option) any later version.
 *
 * libde265 is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with libde265.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "libde265/picture-scheduler.h"

#include "libde265/decctx.h"
#include "libde265/deblock.h"
#include "libde265/image.h"
#include "libde265/sao.h"
#include "libde265/sei.h"
#include "libde265/slice.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <utility>

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif


/* ======================================================================= */
/* TestControl                                                             */
/* ======================================================================= */

namespace de265_psched {

TestControl& TestControl::instance()
{
  static TestControl s_instance;
  return s_instance;
}

TestControl::TestControl() = default;

void TestControl::reset()
{
  std::lock_guard<std::mutex> lock(m_mutex);
  m_barrier.reset();
  m_events.clear();
  m_hook_counts.clear();
  m_event_seq = 0;
  m_cv.notify_all();
}

bool TestControl::arm_barrier(const BarrierSpec& spec)
{
  std::lock_guard<std::mutex> lock(m_mutex);
  if (m_barrier) {
    return false;
  }
  auto b = std::make_unique<Barrier>();
  b->spec = spec;
  m_barrier = std::move(b);
  m_cv.notify_all();
  return true;
}

bool TestControl::wait_barrier_arrived(int timeout_ms)
{
  std::unique_lock<std::mutex> lock(m_mutex);
  if (!m_barrier) {
    return false;
  }
  bool ok = m_cv.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                         [&] { return m_barrier && m_barrier->arrived; });
  return ok && m_barrier && m_barrier->arrived;
}

void TestControl::release_all()
{
  std::lock_guard<std::mutex> lock(m_mutex);
  if (m_barrier) {
    m_barrier->released = true;
  }
  m_cv.notify_all();
}

static bool barrier_matches(const TestControl::Barrier& b,
                           const char* point, int poc, int row)
{
  if (b.spec.point != point) {
    return false;
  }
  if (b.spec.poc >= 0 && b.spec.poc != poc) {
    return false;
  }
  if (b.spec.row >= 0 && b.spec.row != row) {
    return false;
  }
  return true;
}

void TestControl::enter_task_hook(const char* point, int poc, int row)
{
  std::unique_lock<std::mutex> lock(m_mutex);

  {
    std::string key = point ? point : "";
    ++m_hook_counts[key];
    ++m_hook_counts[key + "@" + std::to_string(poc)];
  }

  Barrier* b = m_barrier.get();
  if (!b || b->tripped || !barrier_matches(*b, point ? point : "", poc, row)) {
    return;
  }

  // Handshake point reached by a worker task: announce arrival and park this
  // single worker until the test releases the barrier or the bounded timeout
  // expires. The wait releases m_mutex so the test thread can acquire it.
  b->tripped = true;
  b->arrived = true;
  m_cv.notify_all();

  const int timeout_ms = b->spec.timeout_ms > 0 ? b->spec.timeout_ms : 10000;
  auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  m_cv.wait_until(lock, deadline, [&] { return b->released; });

  if (!b->released) {
    b->timed_out = true;
    std::fprintf(stderr,
                "picture-scheduler test barrier '%s' poc=%d row=%d timed out after %d ms\n",
                b->spec.point.c_str(), poc, row, timeout_ms);
  }
}

void TestControl::notify_job_stage(int order, int poc, int stage)
{
  std::lock_guard<std::mutex> lock(m_mutex);
  StageEvent ev{order, poc, stage, ++m_event_seq};
  m_events.push_back(ev);
  if (m_events.size() > 4096) {
    m_events.erase(m_events.begin(), m_events.begin() + (m_events.size()-4096));
  }
  m_cv.notify_all();
}

bool TestControl::wait_job_stage(int poc, int stage, int timeout_ms)
{
  std::unique_lock<std::mutex> lock(m_mutex);
  auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  for (;;) {
    for (const auto& ev : m_events) {
      if (ev.poc == poc && ev.stage == stage) {
        return true;
      }
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    m_cv.wait_for(lock, std::chrono::milliseconds(50));
  }
}

uint64_t TestControl::hook_count(const char* point, int poc) const
{
  std::lock_guard<std::mutex> lock(m_mutex);
  if (poc < 0) {
    auto it = m_hook_counts.find(point ? point : "");
    return it != m_hook_counts.end() ? it->second : 0;
  }
  auto it = m_hook_counts.find((point ? std::string(point) : std::string()) + "@" + std::to_string(poc));
  return it != m_hook_counts.end() ? it->second : 0;
}

std::vector<StageEvent> TestControl::stage_events() const
{
  std::lock_guard<std::mutex> lock(m_mutex);
  return m_events;
}

} // namespace de265_psched


/* ======================================================================= */
/* PictureScheduler                                                        */
/* ======================================================================= */

PictureScheduler::PictureScheduler(decoder_context* ctx)
  : m_ctx(ctx)
{
}

PictureScheduler::~PictureScheduler() = default;

bool PictureScheduler::is_driving() const
{
  return m_driving.load(std::memory_order_acquire);
}

void PictureScheduler::task_hook(const char* point, int poc, int row)
{
  de265_psched::TestControl::instance().enter_task_hook(point, poc, row);
}

void picture_sched_task_hook(decoder_context* ctx,
                             const char* point, int poc, int row)
{
  if (ctx == nullptr || ctx->picture_scheduler == nullptr) {
    return;
  }
  ctx->picture_scheduler->task_hook(point, poc, row);
}

void PictureScheduler::abort_inflight()
{
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    ++m_epoch;
  }
  // Release any test handshake so a parked worker cannot delay pool join.
  de265_psched::TestControl::instance().release_all();
}

void PictureScheduler::handle_reset()
{
  de265_psched::TestControl::instance().release_all();

  std::lock_guard<std::mutex> lock(m_mutex);
  m_jobs.clear();
  m_doneImgIds.clear();
  m_driving.store(true, std::memory_order_release);
  m_capabilityLocked = false;
  m_capWidth = m_capHeight = 0;
  m_capChroma = m_capBitDepth = -1;
  m_reserved = false;
  m_completed = 0;
  m_maxActive = 0;
  m_nextOrder = 0;
  ++m_epoch;
}

bool PictureScheduler::config_change_allowed() const
{
  std::lock_guard<std::mutex> lock(m_mutex);

  if (!m_jobs.empty()) {
    return false;
  }
  if (m_ctx->nal_parser.number_of_NAL_units_pending() != 0) {
    return false;
  }

  // No worker pool was ever started (or it was stopped with zero threads):
  // there cannot be pool tasks in flight.
  if (m_ctx->get_num_worker_threads() == 0) {
    return true;
  }

  thread_pool& pool = m_ctx->thread_pool_;
  std::lock_guard<std::mutex> plock(pool.mutex);
  if (!pool.tasks.empty() || pool.num_threads_working != 0) {
    return false;
  }
  return true;
}


/* ----------------------------------------------------------------------- */
/* Capability envelope                                                      */
/* ----------------------------------------------------------------------- */

bool PictureScheduler::check_capability(const seq_parameter_set& sps)
{
  // The supported milestone: fixed parameter sets and size, single-layer
  // (nuh_layer_id>0 NALs are discarded by decode_NAL), progressive 8-bit
  // 4:2:0 Main profile. Everything else transparently uses the legacy path.
  if (sps.BitDepth_Y != 8 || sps.BitDepth_C != 8 || sps.chroma_format_idc != 1) {
    return false;
  }

  if (!m_capabilityLocked) {
    m_capabilityLocked = true;
    m_capWidth = sps.pic_width_in_luma_samples;
    m_capHeight = sps.pic_height_in_luma_samples;
    m_capChroma = sps.chroma_format_idc;
    m_capBitDepth = sps.BitDepth_Y;
    return true;
  }

  return sps.pic_width_in_luma_samples == m_capWidth &&
         sps.pic_height_in_luma_samples == m_capHeight &&
         sps.chroma_format_idc == m_capChroma &&
         sps.BitDepth_Y == m_capBitDepth;
}

void PictureScheduler::collect_refs(Job& j, const image_unit* unit)
{
  if (unit->slice_units.empty() || unit->slice_units[0]->shdr == nullptr) {
    return;
  }
  const slice_segment_header* sh = unit->slice_units[0]->shdr;

  auto collect = [&](int list, int n) {
    for (int i = 0; i < n; i++) {
      int idx = sh->RefPicList[list][i];
      if (idx < 0) {
        continue;
      }
      de265_image* ref = m_ctx->get_image(static_cast<uint16_t>(idx));
      if (ref == nullptr) {
        continue;
      }
      uint32_t id = ref->get_ID();
      bool dup = false;
      for (uint32_t existing : j.refIds) {
        if (existing == id) { dup = true; break; }
      }
      if (!dup) {
        j.refs.push_back(ref);
        j.refIds.push_back(id);
      }
    }
  };

  collect(0, sh->num_ref_idx_l0_active);
  if (sh->slice_type == SLICE_TYPE_B) {
    collect(1, sh->num_ref_idx_l1_active);
  }
}

void PictureScheduler::on_slice_attached(image_unit* unit)
{
  if (!is_driving() || unit == nullptr || unit->img == nullptr) {
    return;
  }

  std::lock_guard<std::mutex> lock(m_mutex);

  if (!check_capability(unit->img->get_sps())) {
    m_driving.store(false, std::memory_order_release);
    return;
  }

  if (m_jobs.find(unit) != m_jobs.end()) {
    return; // additional slice segment of an already known picture
  }

  Job j;
  j.order = m_nextOrder++;
  j.img = unit->img;
  j.imgId = unit->img->get_ID();
  j.poc = unit->img->PicOrderCntVal;
  j.stage = de265_psched::STAGE_PARSE;

  collect_refs(j, unit);

  m_jobs.emplace(unit, std::move(j));
  const Job& stored = m_jobs[unit];
  de265_psched::TestControl::instance().notify_job_stage(stored.order, stored.poc,
                                                        de265_psched::STAGE_PARSE);
}


/* ----------------------------------------------------------------------- */
/* Pump state machine                                                       */
/* ----------------------------------------------------------------------- */

bool PictureScheduler::slices_all_parsed(const image_unit* unit) const
{
  const std::vector<image_unit*>& units = m_ctx->image_units;
  size_t idx = 0;
  bool found = false;
  for (size_t i = 0; i < units.size(); i++) {
    if (units[i] == unit) { idx = i; found = true; break; }
  }
  if (!found) {
    return false;
  }

  // Slice NALs of one picture are contiguous in decode order; the first slice
  // of a later picture proves this picture's slice sequence is complete.
  if (idx + 1 < units.size()) {
    return true;
  }

  // For the current last picture, wait until all input NALs have been parsed
  // and the stream/frame was marked ended (the normal push+flush usage).
  const NAL_Parser& np = m_ctx->nal_parser;
  return np.number_of_NAL_units_pending() == 0 &&
         (np.is_end_of_stream() || np.is_end_of_frame());
}

bool PictureScheduler::dependencies_complete(const Job& j) const
{
  for (const de265_image* ref : j.refs) {
    if (ref == nullptr) {
      return false;
    }
    // Synthesized unavailable references are filled synchronously during
    // header processing and are immediately usable.
    if (ref->integrity == INTEGRITY_UNAVAILABLE_REFERENCE) {
      continue;
    }
    if (m_doneImgIds.find(ref->get_ID()) == m_doneImgIds.end()) {
      return false;
    }
  }
  return true;
}

void PictureScheduler::apply_holds(Job& j)
{
  auto hold = [](de265_image* img) {
    if (img != nullptr) {
      ++img->scheduler_hold_count;
    }
  };

  j.held.clear();
  hold(j.img);
  if (j.img) { j.held.push_back(j.img); }
  for (de265_image* ref : j.refs) {
    hold(ref);
    if (ref) { j.held.push_back(ref); }
  }
  j.holdsApplied = true;
}

void PictureScheduler::release_holds(Job& j)
{
  for (de265_image* img : j.held) {
    if (img != nullptr && img->scheduler_hold_count > 0) {
      --img->scheduler_hold_count;
    }
  }
  j.held.clear();
  j.holdsApplied = false;
}

void PictureScheduler::start_postfilters(image_unit* unit, Job& j)
{
  decoder_context* ctx = m_ctx;
  de265_image* img = unit->img;

  int saoInputProgress = CTB_PROGRESS_PREFILTER;

  if (!ctx->param_disable_deblocking) {
    add_deblocking_tasks(unit);
    saoInputProgress = CTB_PROGRESS_DEBLK_H;
  }

  j.saoLaunched = false;
  if (!ctx->param_disable_sao) {
    j.saoLaunched = launch_sao_tasks(unit, saoInputProgress);
  }

  j.stage = de265_psched::STAGE_FILTER;
  de265_psched::TestControl::instance().notify_job_stage(j.order, j.poc,
                                                        de265_psched::STAGE_FILTER);
}

void PictureScheduler::advance_slice(image_unit* unit, Job& j)
{
  decoder_context* ctx = m_ctx;

  // Reap an asynchronously launched WPP/tile slice stage.
  if (j.slicePending) {
    if (!j.img->all_tasks_finished()) {
      return;
    }
    ctx->reap_slice_unit_async(unit, j.currentSlice);
    j.slicePending = false;
    j.currentSlice = nullptr;
  }

  // Launch every not-yet-processed slice segment of this picture. The common
  // case (one slice, WPP) launches a row-task set and returns with
  // slicePending; non-WPP/non-tile slices decode inline and are already
  // marked Decoded, so the loop continues.
  for (;;) {
    slice_unit* su = unit->get_next_unprocessed_slice_segment();
    if (su == nullptr) {
      break;
    }

    de265_error err = ctx->launch_slice_unit_async(unit, su);
    (void)err;

    if (su->state == slice_unit::Decoded) {
      continue;
    }

    // WPP/tile tasks are running in the shared pool; reap on later pumps.
    j.slicePending = true;
    j.currentSlice = su;
    return;
  }

  // All slice segments of the picture are decoded. Mark every CTB ready for
  // the filters (mirrors decoder_context::decode_some()).
  j.img->mark_all_CTB_progress(CTB_PROGRESS_PREFILTER);

  start_postfilters(unit, j);
}

void PictureScheduler::advance_filter(image_unit* unit, Job& j)
{
  if (!j.img->all_tasks_finished()) {
    return;
  }

  // SAO tasks write into unit->sao_output; swap the filtered result back into
  // the main image exactly like add_sao_tasks() does in the legacy path.
  if (j.saoLaunched) {
    j.img->exchange_pixel_data_with(unit->sao_output);
  }

  // Test observation seam: a test may arm a "sched-done" barrier for this POC.
  // The call runs on the thread driving de265_decode() (the test's driver
  // thread), so parking here freezes the scheduler's completion handoff without
  // occupying a worker-pool thread or risking pool exhaustion. Inert unless a
  // barrier is armed.
  de265_psched::TestControl::instance().enter_task_hook(
      "sched-done", j.poc, de265_psched::STAGE_DONE);

  release_holds(j);

  j.stage = de265_psched::STAGE_DONE;
  m_doneImgIds.insert(j.imgId);
  ++m_completed;

  de265_psched::TestControl::instance().notify_job_stage(j.order, j.poc,
                                                        de265_psched::STAGE_DONE);
}

void PictureScheduler::finalize_heads()
{
  decoder_context* ctx = m_ctx;

  // Hand completed pictures to the original DPB output logic strictly in
  // decoding order (image_units order). A later picture that finished early
  // waits in STAGE_DONE until its predecessors are finalized.
  while (!ctx->image_units.empty()) {
    image_unit* head = ctx->image_units[0];
    auto it = m_jobs.find(head);
    if (it == m_jobs.end() || it->second.stage != de265_psched::STAGE_DONE) {
      break;
    }

    Job& j = it->second;

    // Suffix SEIs are processed after filtering, as in decode_some().
    for (const sei_message& sei : head->suffix_SEIs) {
      de265_error err = process_sei(&sei, head->img);
      if (err != DE265_OK) {
        break;
      }
    }

    ctx->push_picture_to_output_queue(head);

    de265_psched::TestControl::instance().notify_job_stage(j.order, j.poc,
                                                          de265_psched::STAGE_FINALIZED);

    delete head;

    // pop_front on the image_unit vector (same shift as decctx.cc).
    std::vector<image_unit*>& units = ctx->image_units;
    for (size_t i = 1; i < units.size(); i++) {
      units[i-1] = units[i];
    }
    units.pop_back();

    m_jobs.erase(it);
  }
}

void PictureScheduler::launch_waiting()
{
  int active = 0;
  for (const auto& kv : m_jobs) {
    int st = kv.second.stage;
    if (st == de265_psched::STAGE_SLICE || st == de265_psched::STAGE_FILTER) {
      ++active;
    }
  }

  for (image_unit* unit : m_ctx->image_units) {
    auto it = m_jobs.find(unit);
    if (it == m_jobs.end()) {
      continue;
    }
    Job& j = it->second;

    if (j.stage == de265_psched::STAGE_PARSE) {
      if (!slices_all_parsed(unit)) {
        continue;
      }
      j.stage = de265_psched::STAGE_WAIT_DEPS;
      de265_psched::TestControl::instance().notify_job_stage(
          j.order, j.poc, de265_psched::STAGE_WAIT_DEPS);
    }

    if (j.stage == de265_psched::STAGE_WAIT_DEPS) {
      if (!dependencies_complete(j)) {
        continue;
      }
      j.stage = de265_psched::STAGE_READY;
    }

    if (j.stage != de265_psched::STAGE_READY) {
      continue;
    }

    // Hard cap: at most two pictures concurrently in computation.
    if (active >= 2) {
      break;
    }

    apply_holds(j);
    j.stage = de265_psched::STAGE_SLICE;
    ++active;

    de265_psched::TestControl::instance().notify_job_stage(
        j.order, j.poc, de265_psched::STAGE_SLICE);

    // Kick the first slice stage immediately. The call may inline-complete
    // the whole picture for non-WPP/non-tile streams.
    advance_slice(unit, j);
  }
}

void PictureScheduler::pump()
{
  if (!m_driving.load(std::memory_order_acquire)) {
    return;
  }

  if (!m_reserved) {
    m_ctx->reserve_dpb_capacity(128);
    m_reserved = true;
  }

  // 1. Reap and advance pictures already computing.
  for (auto& kv : m_jobs) {
    image_unit* unit = kv.first;
    Job& j = kv.second;
    if (j.stage == de265_psched::STAGE_SLICE) {
      advance_slice(unit, j);
    }
    else if (j.stage == de265_psched::STAGE_FILTER) {
      advance_filter(unit, j);
    }
  }

  // 2. Hand completed pictures to the DPB output logic in decode order.
  finalize_heads();

  // 3. Launch dependency-ready pictures up to the two-picture cap.
  launch_waiting();

  int active = 0;
  for (const auto& kv : m_jobs) {
    int st = kv.second.stage;
    if (st == de265_psched::STAGE_SLICE || st == de265_psched::STAGE_FILTER) {
      ++active;
    }
  }
  m_maxActive = std::max(m_maxActive, active);
}


/* ----------------------------------------------------------------------- */
/* decode() entry point (called from decoder_context::decode dispatcher)     */
/* ----------------------------------------------------------------------- */

de265_error PictureScheduler::decode(int* more)
{
  decoder_context* ctx = m_ctx;
  NAL_Parser& np = ctx->nal_parser;

  // Stream ended and every parsed picture has been finalized: flush the
  // reorder buffer exactly like decoder_context::decode_original().
  if (np.get_NAL_queue_length() == 0 &&
      (np.is_end_of_stream() || np.is_end_of_frame()) &&
      ctx->image_units.empty()) {
    ctx->dpb.flush_reorder_buffer();
    if (more) {
      *more = ctx->dpb.num_pictures_in_output_queue();
    }
    return DE265_OK;
  }

  // No input available and no end marked: ask the caller for more data.
  if (!np.is_end_of_stream() && !np.is_end_of_frame() &&
      np.get_NAL_queue_length() == 0) {
    if (more) { *more = 1; }
    return DE265_ERROR_WAITING_FOR_INPUT_DATA;
  }

  // DPB/output backpressure: pump finished work first so completed pictures
  // can reach the output queue, then report IMAGE_BUFFER_FULL.
  bool dpbFull = !ctx->dpb.has_free_dpb_picture(false);

  de265_error err = DE265_OK;

  if (np.get_NAL_queue_length() > 0) {
    std::unique_ptr<NAL_unit> nal = np.pop_from_NAL_queue();
    if (nal) {
      err = ctx->decode_NAL(std::move(nal));
    }

    // Header processing may have discovered an unsupported stream shape and
    // switched the scheduler off; let the original loop handle this generation.
    if (!is_driving()) {
      return ctx->decode_original(more);
    }
  }
  else if (np.is_end_of_frame() && ctx->image_units.empty()) {
    if (more) { *more = 1; }
    return DE265_ERROR_WAITING_FOR_INPUT_DATA;
  }

  pump();

  if (dpbFull) {
    if (more) { *more = 1; }
    return DE265_ERROR_IMAGE_BUFFER_FULL;
  }

  if (more) {
    int pending = np.number_of_NAL_units_pending();
    bool workLeft = !ctx->image_units.empty() || pending > 0;
    int active = 0;
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      for (const auto& kv : m_jobs) {
        int st = kv.second.stage;
        if (st == de265_psched::STAGE_SLICE || st == de265_psched::STAGE_FILTER) {
          ++active;
        }
      }
    }
    *more = (workLeft || active > 0 || ctx->dpb.num_pictures_in_output_queue() > 0) ? 1 : 0;
  }

  return err;
}


/* ----------------------------------------------------------------------- */
/* Snapshot                                                                 */
/* ----------------------------------------------------------------------- */

PictureScheduler::Snapshot PictureScheduler::take_snapshot() const
{
  Snapshot s;
  s.mode = m_ctx->picture_parallelism;
  s.driving = m_driving.load(std::memory_order_acquire);
  s.worker_threads = m_ctx->get_num_worker_threads();

  std::lock_guard<std::mutex> lock(m_mutex);

  s.capability_locked = m_capabilityLocked;
  s.completed_pictures = m_completed;
  s.max_active_pictures = m_maxActive;

  int active = 0;
  for (const auto& kv : m_jobs) {
    const Job& j = kv.second;
    if (j.stage == de265_psched::STAGE_SLICE || j.stage == de265_psched::STAGE_FILTER) {
      ++active;
    }

    JobInfo ji;
    ji.order = j.order;
    ji.poc = j.poc;
    ji.image_id = j.imgId;
    ji.stage = j.stage;
    ji.ref_count = static_cast<int>(j.refIds.size());
    ji.own_holds = j.img ? j.img->scheduler_hold_count : 0;
    ji.slice_launched = (j.stage >= de265_psched::STAGE_SLICE);
    ji.filter_launched = (j.stage >= de265_psched::STAGE_FILTER);
    s.jobs.push_back(ji);
  }

  std::sort(s.jobs.begin(), s.jobs.end(),
            [](const JobInfo& a, const JobInfo& b) { return a.order < b.order; });

  s.active_pictures = active;
  return s;
}

namespace de265_psched {

PictureScheduler::Snapshot snapshot(de265_decoder_context* ctx)
{
  decoder_context* dc = reinterpret_cast<decoder_context*>(ctx);
  if (dc == nullptr || dc->picture_scheduler == nullptr) {
    PictureScheduler::Snapshot s;
    if (dc) {
      s.mode = dc->picture_parallelism;
      s.worker_threads = dc->get_num_worker_threads();
    }
    return s;
  }
  return dc->picture_scheduler->take_snapshot();
}

} // namespace de265_psched
